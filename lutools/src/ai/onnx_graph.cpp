#include "onnx_graph.h"
#include "core/cpu_executor.h"
#include "directml_device.h"
#include <onnxruntime_cxx_api.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <numeric>
#include <stdexcept>
#ifdef SONY2FUJI_ENABLE_DIRECTML
#include <dml_provider_factory.h>
#endif

namespace sony2fuji::ai {
namespace {
Ort::Env& environment() {
    static Ort::Env value = []() {
        Ort::ThreadingOptions threadingOptions;
        const int threads = CpuExecutor::aiIntraOpThreads();
        threadingOptions.SetGlobalIntraOpNumThreads(threads);
        threadingOptions.SetGlobalInterOpNumThreads(1);
        return Ort::Env{threadingOptions, ORT_LOGGING_LEVEL_WARNING, "rawlab-dualdn"};
    }();
    return value;
}

size_t elements(const std::vector<int64_t>& shape) {
    return std::accumulate(shape.begin(), shape.end(), size_t(1), std::multiplies<size_t>());
}
bool allFiniteFloats(const float* data, size_t count) noexcept {
    uint32_t bad = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t bits = 0;
        std::memcpy(&bits, data + i, sizeof(bits));
        bad |= ((bits & 0x7f800000u) == 0x7f800000u) ? 1u : 0u;
    }
    return bad == 0;
}
void ORT_API_CALL logRuntime(void* context, OrtLoggingLevel severity, const char* category,
                            const char*, const char*, const char* message) {
    try { static_cast<AIDiagnostics*>(context)->log(static_cast<int>(severity),category ? category : "ORT",message ? message : ""); }
    catch (...) {}
}
const char* graphName(GraphKind kind) {
    switch (kind) {
    case GraphKind::Raw: return "raw";
    case GraphKind::ISP: return "isp";
    case GraphKind::RGB: return "rgb";
    case GraphKind::BlindRGB: return "blind_rgb";
    case GraphKind::AnselCoarseBayer: return "ansel_coarse_bayer";
    case GraphKind::AnselCoarseXTrans: return "ansel_coarse_xtrans";
    case GraphKind::AnselFine: return "ansel_fine";
    default: return "unknown";
    }
}
}

GraphSignature graphSignature(GraphKind kind, int size) {
    if (size < 16 || size > 2048 || size % 8) throw std::invalid_argument("invalid DualDn tile size");
    const std::vector<int64_t> raw{1, 4, size, size}, rgb{1, 3, size, size};
    switch (kind) {
    case GraphKind::Raw: return {{"packed_raw", "k", "b"}, "denoised_packed", {raw, {1}, {1}}, raw};
    case GraphKind::ISP: return {{"mosaic", "wb", "camera_to_xyz"}, "encoded_rgb", {{1, 1, size, size}, {1, 1, 1, 4}, {1, 1, 3, 3}}, rgb};
    case GraphKind::RGB: return {{"skip_rgb", "noise_rgb"}, "denoised_rgb", {rgb, rgb}, rgb};
    case GraphKind::BlindRGB: return {{"encoded_rgb"}, "denoised_rgb", {rgb}, rgb};
    case GraphKind::AnselCoarseBayer:
    case GraphKind::AnselCoarseXTrans:
        return {{"coarse_input"}, "coarse_rgb", {{1, 6, size, size}}, rgb};
    case GraphKind::AnselFine:
        return {{"fine_input"}, "denoised_mosaic", {{1, 8, size, size}}, {1, 1, size, size}};
    default: throw std::invalid_argument("invalid DualDn graph kind");
    }
}

struct OnnxGraph::Impl {
    struct Slot {
        bool initialized = false;
        std::vector<std::vector<float>> inputBuffers;
        std::vector<float> outputBuffer;
        std::vector<Ort::Value> inputTensors;
        Ort::Value outputTensor{nullptr};
        Ort::IoBinding ioBinding{nullptr};
    };

    Ort::Session session{nullptr};
    Ort::MemoryInfo cpuMemory{nullptr};
    std::vector<std::string> inputNames;
    std::string outputName;
    std::string backend;
    std::vector<std::vector<int64_t>> inputShapes;
    std::vector<int64_t> outputShape;
    std::vector<size_t> inputCounts;
    size_t outputCount = 0;
    std::array<Slot, OnnxGraph::kRingSlots> slots;
    std::mutex slotMutex;
    std::mutex runMutex;
    AIDiagnostics* diagnostics = nullptr;
    GraphKind kind;
    uint64_t runs = 0;

    Impl(const std::string& path, GraphKind graphKind, int size, Backend requested, AIExecution execution)
        : cpuMemory(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault)),
          diagnostics(execution.diagnostics), kind(graphKind) {
        if (requested == Backend::Cpu && kind != GraphKind::ISP)
            throw std::invalid_argument("CPU neural inference is not supported");
        if (requested != Backend::Cpu && requested != Backend::DirectML)
            throw std::invalid_argument("ONNX graph requires CPU or DirectML");
        const auto signature = graphSignature(kind, size);
        inputNames = signature.inputNames; outputName = signature.outputName;
        inputShapes = signature.inputShapes; outputShape = signature.outputShape;
        for (const auto& shape : inputShapes) inputCounts.push_back(elements(shape));
        outputCount = elements(outputShape);
        Ort::SessionOptions options;
        if (diagnostics) {
            diagnostics->field("graph_kind",graphName(kind)); diagnostics->field("stage","create_session");
            diagnostics->field("tile_size",static_cast<uint64_t>(size));
            Ort::ThrowOnError(Ort::GetApi().SetUserLoggingFunction(options,logRuntime,diagnostics));
        }
        options.DisablePerSessionThreads();
        options.SetIntraOpNumThreads(CpuExecutor::aiIntraOpThreads()).SetInterOpNumThreads(1);
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        backend = requested == Backend::DirectML ? "DirectML" : "CPU";
        try {
            if (requested == Backend::DirectML) {
                auto adapter = execution.device ? *execution.device : findDirectMLAdapter();
                if (execution.device) {
                    const auto current = enumerateDirectMLAdapters();
                    const auto found = std::find_if(current.begin(),current.end(),[&](const auto& value) {
                        return value.id == adapter.id && value.luid == adapter.luid && value.available;
                    });
                    if (found == current.end()) throw std::runtime_error("The selected AI GPU changed or became unavailable");
                    adapter = *found;
                }
                if (diagnostics) diagnostics->device(adapter);
#ifdef SONY2FUJI_ENABLE_DIRECTML
                options.DisableMemPattern().SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
                const OrtDmlApi* dml = nullptr;
                Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION, reinterpret_cast<const void**>(&dml)));
                Ort::ThrowOnError(dml->SessionOptionsAppendExecutionProvider_DML(options, adapter.index));
                options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
#endif
            }
            session = Ort::Session(environment(), std::filesystem::u8path(path).c_str(), options);
        } catch (const Ort::Exception& error) {
            const auto detail = nativeErrorText(error.what());
            if (diagnostics) diagnostics->field("ort_error_code",static_cast<uint64_t>(error.GetOrtErrorCode()));
            if (error.GetOrtErrorCode() == ORT_INVALID_PROTOBUF || error.GetOrtErrorCode() == ORT_INVALID_GRAPH ||
                error.GetOrtErrorCode() == ORT_NO_SUCHFILE)
                throw ModelContractError(std::string("Invalid AI graph: ") + detail);
            throw std::runtime_error(std::string("Cannot initialize ") + backend + " graph: " + detail);
        }
        if (session.GetInputCount() != inputNames.size() || session.GetOutputCount() != 1)
            throw ModelContractError("DualDn graph input/output count mismatch");
        Ort::AllocatorWithDefaultOptions allocator;
        for (size_t i = 0; i <= inputNames.size(); ++i) {
            const bool output = i == inputNames.size();
            const auto name = output ? session.GetOutputNameAllocated(0, allocator) :
                session.GetInputNameAllocated(i, allocator);
            const auto info = output ? session.GetOutputTypeInfo(0) : session.GetInputTypeInfo(i);
            const auto tensor = info.GetTensorTypeAndShapeInfo();
            if (name.get() != (output ? outputName : inputNames[i]) ||
                tensor.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
                tensor.GetShape() != (output ? outputShape : inputShapes[i]))
                throw ModelContractError("DualDn graph tensor contract mismatch");
        }
    }

    Slot& ensureSlot(int slotIndex) {
        if (slotIndex < 0 || slotIndex >= OnnxGraph::kRingSlots) {
            throw std::invalid_argument("DualDn ORT ring slot index out of range");
        }
        std::lock_guard<std::mutex> lock(slotMutex);
        Slot& slot = slots[static_cast<size_t>(slotIndex)];
        if (slot.initialized) return slot;
        slot.inputBuffers.resize(inputShapes.size());
        slot.inputTensors.reserve(inputShapes.size());
        slot.outputBuffer.resize(outputCount);
        slot.ioBinding = Ort::IoBinding(session);
        for (size_t i = 0; i < inputShapes.size(); ++i) {
            slot.inputBuffers[i].resize(inputCounts[i]);
            slot.inputTensors.push_back(Ort::Value::CreateTensor<float>(
                cpuMemory, slot.inputBuffers[i].data(), slot.inputBuffers[i].size(),
                inputShapes[i].data(), inputShapes[i].size()));
        }
        slot.outputTensor = Ort::Value::CreateTensor<float>(
            cpuMemory, slot.outputBuffer.data(), slot.outputBuffer.size(),
            outputShape.data(), outputShape.size());
        slot.initialized = true;
        return slot;
    }
};

OnnxGraph::OnnxGraph(const std::string& path, GraphKind kind, int size, Backend backend, AIExecution execution)
    : impl_(std::make_unique<Impl>(path, kind, size, backend, execution)) {}
OnnxGraph::~OnnxGraph() = default;
std::string OnnxGraph::backend() const { return impl_->backend; }
std::string OnnxGraph::runtimeVersion() { return OrtGetApiBase()->GetVersionString(); }
size_t OnnxGraph::outputElementCount() const noexcept { return impl_->outputCount; }

float* OnnxGraph::inputSlotData(int slotIndex, size_t inputIndex) {
    auto& slot = impl_->ensureSlot(slotIndex);
    if (inputIndex >= slot.inputBuffers.size()) {
        throw std::invalid_argument("DualDn input index out of range");
    }
    return slot.inputBuffers[inputIndex].data();
}

const float* OnnxGraph::runSlot(int slotIndex, const std::vector<const float*>& externalInputs) {
    auto& slot = impl_->ensureSlot(slotIndex);
    if (!externalInputs.empty()) {
        if (externalInputs.size() != impl_->inputCounts.size()) {
            throw std::invalid_argument("DualDn input count mismatch");
        }
        for (size_t i = 0; i < externalInputs.size(); ++i) {
            if (!externalInputs[i]) {
                throw std::invalid_argument("DualDn input pointer is null");
            }
            if (externalInputs[i] != slot.inputBuffers[i].data()) {
                std::memcpy(slot.inputBuffers[i].data(), externalInputs[i], impl_->inputCounts[i] * sizeof(float));
            }
        }
    }
    for (size_t i = 0; i < slot.inputBuffers.size(); ++i) {
        if (!allFiniteFloats(slot.inputBuffers[i].data(), impl_->inputCounts[i])) {
            throw std::invalid_argument("DualDn input is nonfinite or has the wrong shape");
        }
    }
    std::lock_guard<std::mutex> runLock(impl_->runMutex);
    if (impl_->diagnostics) {
        impl_->diagnostics->field("graph_kind",graphName(impl_->kind));
        impl_->diagnostics->field("stage","run"); impl_->diagnostics->field("graph_run",++impl_->runs);
    }
    try {
        slot.ioBinding.ClearBoundInputs();
        slot.ioBinding.ClearBoundOutputs();
        for (size_t i = 0; i < impl_->inputNames.size(); ++i) {
            slot.ioBinding.BindInput(impl_->inputNames[i].c_str(), slot.inputTensors[i]);
        }
        slot.ioBinding.BindOutput(impl_->outputName.c_str(), slot.outputTensor);
        slot.ioBinding.SynchronizeInputs();
        impl_->session.Run(Ort::RunOptions{nullptr}, slot.ioBinding);
        slot.ioBinding.SynchronizeOutputs();
    } catch (const Ort::Exception& error) {
        if (impl_->diagnostics) impl_->diagnostics->field("ort_error_code",static_cast<uint64_t>(error.GetOrtErrorCode()));
        throw std::runtime_error(std::string("DualDn inference failed: ") + nativeErrorText(error.what()));
    }
    if (!allFiniteFloats(slot.outputBuffer.data(), impl_->outputCount))
        throw ModelContractError("DualDn returned nonfinite pixels");
    return slot.outputBuffer.data();
}

void OnnxGraph::runInto(const std::vector<const float*>& externalInputs, float* output, int slotIndex) {
    if (!output) throw std::invalid_argument("DualDn output pointer is null");
    const float* outPtr = runSlot(slotIndex, externalInputs);
    if (outPtr != output) {
        std::memcpy(output, outPtr, impl_->outputCount * sizeof(float));
    }
}

std::vector<float> OnnxGraph::run(const std::vector<std::vector<float>>& inputs) {
    if (inputs.size() != impl_->inputCounts.size())
        throw std::invalid_argument("DualDn input count mismatch");
    std::vector<const float*> ptrs(inputs.size());
    for (size_t i = 0; i < inputs.size(); ++i) {
        if (inputs[i].size() != impl_->inputCounts[i])
            throw std::invalid_argument("DualDn input is nonfinite or has the wrong shape");
        ptrs[i] = inputs[i].data();
    }
    const float* outPtr = runSlot(0, ptrs);
    return {outPtr, outPtr + impl_->outputCount};
}
} // namespace sony2fuji::ai
