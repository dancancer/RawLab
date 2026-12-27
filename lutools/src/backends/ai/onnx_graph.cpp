#include "backends/ai/onnx_graph.h"
#include "base/cpu_executor.h"
#include "backends/ai/directml_device.h"
#include "backends/ai/dualdn_geometry.h"
#include "backends/ai/linux/linux_ai_device.h"
#include "backends/ai/subject/subject_mask_network.h"
#include "base/simulated_vram.h"
#include <onnxruntime_cxx_api.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <list>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#ifdef SONY2FUJI_ENABLE_DIRECTML
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <dml_provider_factory.h>
#endif

namespace sony2fuji::ai {
Ort::Env& sharedOrtEnvironment() {
    const auto create = []() {
        Ort::ThreadingOptions threadingOptions;
        const int threads = CpuExecutor::aiIntraOpThreads();
        threadingOptions.SetGlobalIntraOpNumThreads(threads);
        threadingOptions.SetGlobalInterOpNumThreads(1);
        return Ort::Env{threadingOptions, ORT_LOGGING_LEVEL_WARNING, "rawlab-dualdn"};
    };
#if defined(__linux__)
    // Never destroyed: at process exit the Vulkan driver is already unloaded when the environment would release its
    // GPU plugins, and their cleanup crashes in it.
    static Ort::Env& value = *new Ort::Env(create());
#else
    static Ort::Env value = create();
#endif
    return value;
}

namespace {
struct WebGpuQueue {
    std::mutex mutex;
    std::condition_variable moved;
    std::list<char> waiting;                       // 先来的在前
    std::vector<std::shared_ptr<void>> leftovers;  // 轮到的人走之前要销毁的网络
    // 下面三个只有轮到的人才能碰。
    std::vector<GpuNetwork*> sharing;              // 互相让显存的网络
    bool savesMemory = false;                      // 共用的上下文是不是省显存的跑法，由最先装进去的网络定，后来的跟着它
    uint64_t photoBytes = 0;                       // 一个网络都没装时 own 里已经有的：画照片占着的，不归网络
    bool busy = false;

    void pass() {
        std::unique_lock<std::mutex> lock(mutex);
        while (!leftovers.empty()) {  // 会结束：没轮到就建不了新网络，留下的只会越来越少
            std::vector<std::shared_ptr<void>> networks;
            networks.swap(leftovers);
            lock.unlock();
            networks.clear();
            lock.lock();
        }
        busy = false;
        moved.notify_all();
    }
};
WebGpuQueue& webGpuQueue() {
    static WebGpuQueue& queue = *new WebGpuQueue;  // 不销毁：程序退出时，别的线程可能还在用
    return queue;
}
}

WebGpuTurn::WebGpuTurn(std::string_view provider, const std::function<bool()>& stopWaiting) : held_(needed(provider)) {
    if (!held_) return;
    auto& queue = webGpuQueue();
    std::unique_lock<std::mutex> lock(queue.mutex);
    const auto place = queue.waiting.insert(queue.waiting.end(), 0);
    const auto leave = [&] {
        queue.waiting.erase(place);
        queue.moved.notify_all();
    };
    while (!queue.moved.wait_for(lock, std::chrono::milliseconds(20), [&] { return !queue.busy && place == queue.waiting.begin(); })) {
        if (!stopWaiting) continue;
        lock.unlock();
        bool stop = false;
        try {
            stop = stopWaiting();
        } catch (...) {
            lock.lock();
            leave();
            throw;
        }
        lock.lock();
        if (!stop) continue;
        leave();
        throw Cancelled();
    }
    queue.waiting.erase(place);
    queue.busy = true;
}

WebGpuTurn::~WebGpuTurn() {
    if (held_) webGpuQueue().pass();
}

void WebGpuTurn::destroy(std::string_view provider, std::shared_ptr<void> network) {
    if (!needed(provider)) return;
    auto& queue = webGpuQueue();
    {
        std::lock_guard<std::mutex> lock(queue.mutex);
        queue.leftovers.push_back(std::move(network));
        if (queue.busy) return;
        queue.busy = true;
    }
    queue.pass();
}

GpuNetwork::GpuNetwork(std::string path, Ort::SessionOptions options, HardwareProvider provider, const GpuNetworkKind& kind,
                       const std::function<bool()>& stopWaiting, const Use& check)
    : path_(std::move(path)), provider_(std::move(provider)), options_(std::make_unique<Ort::SessionOptions>(std::move(options))), kind_(kind) {
    const WebGpuTurn turn(provider_.name, stopWaiting);
    try {
        runInTurn(check);
        if (provider_.sharesMemory) webGpuQueue().sharing.push_back(this);
        listed_ = provider_.sharesMemory;
    } catch (...) {
        session_.reset();  // 趁还轮到自己
        throw;
    }
}
GpuNetwork::~GpuNetwork() {
    if (!listed_) return;
    auto& sharing = webGpuQueue().sharing;
    sharing.erase(std::find(sharing.begin(), sharing.end(), this));
}
void GpuNetwork::run(const std::function<bool()>& stopWaiting, const Use& use) {
    const WebGpuTurn turn(provider_.name, stopWaiting);
    runInTurn(use);
    ran_ = true;
}
void GpuNetwork::unloadAll() {
    for (GpuNetwork* network : webGpuQueue().sharing) network->session_.reset();
    session_.reset();  // 正在建的还不在名单里
}
void GpuNetwork::makeRoom() {
    auto& queue = webGpuQueue();
    const auto need = [&](bool savingContext) { return linuxAiNeededBytes(kind_.name, kind_.size, savingContext, ran_); };
    std::optional<LinuxGpuMemory> memory;
    uint64_t needed = 0, usable = 0;
    const auto fits = [&] {
        const bool others = std::any_of(queue.sharing.begin(), queue.sharing.end(), [](const GpuNetwork* other) { return other->session_ != nullptr; });
        if (!others) queue.savesMemory = kind_.saveMemory;
        needed = need(queue.savesMemory);
        memory = linuxAiGpuMemory();
        if (!memory) return true;
        if (!others) queue.photoBytes = memory->own;
        // 别的网络占着的先当成能接着用：缓存是共用的，一起放得下的就不必卸。猜错了，跑的时候会报错，再全卸。
        // 画照片的不能算：算进去，驱动会把照片挤出显卡，重画就慢了。
        usable = memory->free + memory->own - std::min(memory->own, queue.photoBytes);
        return usable >= needed;
    };
    if (fits()) return;
    // 卸了也不够就谁也不卸。上下文自己占的一点不在 own 里，卸了才还，所以放宽一个余量。
    if (usable + kLinuxAiReserveBytes >= need(kind_.saveMemory)) {
        unloadAll();
        if (fits()) return;
    }
    throw Ort::Exception("Not enough memory on the GPU: " + std::to_string(needed >> 20) + " MB needed, " +
                             std::to_string(memory->free >> 20) + " MB free", ORT_EP_FAIL);
}
void GpuNetwork::loadAndUse(const Use& use) {
    if (!session_) session_ = std::make_unique<Ort::Session>(sharedOrtEnvironment(), std::filesystem::u8path(path_).c_str(), *options_);
    use(*session_);
}
void GpuNetwork::runInTurn(const Use& use) {
    if (!provider_.sharesMemory) return loadAndUse(use);
    for (bool again = false;; again = true) {
        if (!session_) makeRoom();
        try {
            return loadAndUse(use);
        } catch (const Ort::Exception& error) {
            if (classifySubjectError(error.what()) != SubjectRunStatus::OutOfMemory) throw;
            unloadAll();
            if (again) throw Ort::Exception(std::string("Out of memory on the GPU: ") + error.what(), error.GetOrtErrorCode());
        }
    }
}

namespace {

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
    auto* diagnostics = *static_cast<AIDiagnostics**>(context);
    if (!diagnostics) return;
    try { diagnostics->log(static_cast<int>(severity),category ? category : "ORT",message ? message : ""); }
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
    case GraphKind::SubjectMask: return "subject_mask";
    default: return "unknown";
    }
}

#ifdef SONY2FUJI_ENABLE_DIRECTML
using Microsoft::WRL::ComPtr;

bool parseAdapterLuid(const std::string& hexLuid, LUID& out) noexcept {
    if (hexLuid.empty()) return false;
    try {
        const uint64_t packed = std::stoull(hexLuid, nullptr, 16);
        out.LowPart = static_cast<DWORD>(packed & 0xffffffffull);
        out.HighPart = static_cast<LONG>(static_cast<uint32_t>(packed >> 32));
        return true;
    } catch (...) {
        return false;
    }
}

bool queryAdapterVram(const std::string& hexLuid, uint64_t& budgetBytes, uint64_t& usageBytes) noexcept {
    LUID luid{};
    if (!parseAdapterLuid(hexLuid, luid)) return false;
    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) return false;
    ComPtr<IDXGIAdapter3> adapter3;
    if (FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter3))) || !adapter3) return false;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return false;
    budgetBytes = effectiveVramBudget(info.Budget);
    usageBytes = info.CurrentUsage;
    return true;
}

using DmlCreateDeviceFn = HRESULT(WINAPI*)(ID3D12Device*, DML_CREATE_DEVICE_FLAGS, REFIID, void**);

DmlCreateDeviceFn resolveDmlCreateDevice() noexcept {
    HMODULE mod = GetModuleHandleW(L"DirectML.dll");
    if (!mod) {
        wchar_t ortPath[32768]{};
        const HMODULE ortMod = GetModuleHandleW(L"onnxruntime.dll");
        if (ortMod && GetModuleFileNameW(ortMod, ortPath, 32768)) {
            const auto dmlPath = std::filesystem::path(ortPath).parent_path() / L"DirectML.dll";
            mod = LoadLibraryExW(dmlPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        }
    }
    if (!mod) return nullptr;
    return reinterpret_cast<DmlCreateDeviceFn>(GetProcAddress(mod, "DMLCreateDevice"));
}

struct SharedDmlRuntime {
    std::string luidKey;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDMLDevice> dmlDevice;
};

std::shared_ptr<SharedDmlRuntime> acquireSharedDmlRuntime(const std::string& hexLuid) {
    static std::mutex cacheMutex;
    static std::unordered_map<std::string, std::weak_ptr<SharedDmlRuntime>> cache;

    LUID luid{};
    if (!parseAdapterLuid(hexLuid, luid)) return {};

    std::lock_guard<std::mutex> lock(cacheMutex);
    auto it = cache.find(hexLuid);
    if (it != cache.end()) {
        if (auto existing = it->second.lock()) {
            if (existing->device && SUCCEEDED(existing->device->GetDeviceRemovedReason())) {
                return existing;
            }
        }
        cache.erase(it);
    }

    auto createDml = resolveDmlCreateDevice();
    if (!createDml) return {};

    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) return {};
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))) || !adapter) return {};

    auto runtime = std::make_shared<SharedDmlRuntime>();
    runtime->luidKey = hexLuid;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&runtime->device))) || !runtime->device) {
        return {};
    }
    D3D12_COMMAND_QUEUE_DESC qdesc{};
    qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qdesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    if (FAILED(runtime->device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&runtime->queue))) || !runtime->queue) {
        return {};
    }
    if (FAILED(createDml(runtime->device.Get(), DML_CREATE_DEVICE_FLAG_NONE, IID_PPV_ARGS(&runtime->dmlDevice))) || !runtime->dmlDevice) {
        return {};
    }
    cache[hexLuid] = runtime;
    return runtime;
}
#endif
}

void appendHardwareProvider(Ort::SessionOptions& options, Backend requested, const AIExecution& execution, HardwareProvider& provider) {
    auto* diagnostics = execution.diagnostics;
    if (requested == Backend::LinuxGpu) {
        auto adapter = execution.device ? *execution.device : findLinuxAiAdapter();
        if (execution.device) {
            const auto current = enumerateLinuxAiAdapters();
            const auto found = std::find_if(current.begin(), current.end(), [&](const auto& value) {
                return value.id == adapter.id && value.luid == adapter.luid &&
                       value.provider == adapter.provider && value.available;
            });
            if (found == current.end())
                throw std::runtime_error("The selected AI GPU changed or became unavailable");
            adapter = *found;
        }
        if (diagnostics) diagnostics->device(adapter);
        provider.name = adapter.provider.empty() ? "LinuxGPU" : adapter.provider;
        provider.sharesMemory = WebGpuTurn::needed(provider.name);
        appendLinuxAiExecutionProvider(sharedOrtEnvironment(), options, adapter, diagnostics, execution.saveMemory);
    } else if (requested == Backend::WebGpu) {
        (void)sharedOrtEnvironment();  // 这个提供者在登记时就要写日志，环境必须先建好
        options.AppendExecutionProvider("WebGPU", std::unordered_map<std::string, std::string>{});
        options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
    } else if (requested == Backend::DirectML) {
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
        provider.luid = adapter.luid;
        uint64_t vramBudget = adapter.memoryBudget;
        uint64_t vramUsage = adapter.memoryUsage;
        queryAdapterVram(provider.luid, vramBudget, vramUsage);
        if (diagnostics && vramBudget > 0u) {
            diagnostics->field("vram_budget_bytes", vramBudget);
            diagnostics->field("vram_usage_bytes", vramUsage);
            diagnostics->field("vram_available_bytes", vramBudget > vramUsage ? (vramBudget - vramUsage) : 0ull);
        }
        options.DisableMemPattern().DisableCpuMemArena().SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
        const OrtDmlApi* dml = nullptr;
        Ort::ThrowOnError(Ort::GetApi().GetExecutionProviderApi("DML", ORT_API_VERSION, reinterpret_cast<const void**>(&dml)));
        const auto runtime = acquireSharedDmlRuntime(provider.luid);
        provider.keepAlive = runtime;
        if (runtime && runtime->dmlDevice && runtime->queue) {
            Ort::ThrowOnError(dml->SessionOptionsAppendExecutionProvider_DML1(
                options, runtime->dmlDevice.Get(), runtime->queue.Get()));
        } else {
            Ort::ThrowOnError(dml->SessionOptionsAppendExecutionProvider_DML(options, adapter.index));
        }
        options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
#endif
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
    case GraphKind::SubjectMask: return {{"image"}, "mask", {rgb}, {1, 1, size, size}};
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
    };

    Ort::RunOptions runOptions;
    Ort::MemoryInfo cpuMemory{nullptr};
    std::vector<std::string> inputNames;
    std::string outputName;
    std::vector<std::vector<int64_t>> inputShapes;
    std::vector<int64_t> outputShape;
    std::vector<size_t> inputCounts;
    size_t outputCount = 0;
    std::array<Slot, OnnxGraph::kRingSlots> slots;
    std::mutex slotMutex;
    std::mutex runMutex;
    std::atomic<bool> terminated{false};
    std::function<bool()> stopWaiting;
    AIDiagnostics* diagnostics = nullptr;
    GraphKind kind;
    uint64_t runs = 0;
    std::optional<GpuNetwork> network;  // 排在 diagnostics 后面，先析构：会话销毁时还会写日志

    Impl(const std::string& path, GraphKind graphKind, int size, Backend requested, AIExecution execution)
        : cpuMemory(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault)),
          stopWaiting(execution.stopWaiting), diagnostics(execution.diagnostics), kind(graphKind) {
        if (requested == Backend::Cpu && kind != GraphKind::ISP)
            throw std::invalid_argument("CPU neural inference is not supported");
        if (requested != Backend::Cpu && requested != Backend::DirectML && requested != Backend::LinuxGpu &&
            requested != Backend::WebGpu)
            throw std::invalid_argument("ONNX graph requires CPU, DirectML, Linux hardware GPU, or WebGPU");
        const auto signature = graphSignature(kind, size);
        inputNames = signature.inputNames; outputName = signature.outputName;
        inputShapes = signature.inputShapes; outputShape = signature.outputShape;
        for (const auto& shape : inputShapes) inputCounts.push_back(elements(shape));
        outputCount = elements(outputShape);
        Ort::SessionOptions options;
        if (diagnostics) {
            diagnostics->field("graph_kind",graphName(kind)); diagnostics->field("stage","create_session");
            diagnostics->field("tile_size",static_cast<uint64_t>(size));
            Ort::ThrowOnError(Ort::GetApi().SetUserLoggingFunction(options,logRuntime,&diagnostics));
        }
        options.DisablePerSessionThreads();
        options.SetIntraOpNumThreads(CpuExecutor::aiIntraOpThreads()).SetInterOpNumThreads(1);
        options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        HardwareProvider provider;
        provider.name = requested == Backend::DirectML ? "DirectML" :
                        requested == Backend::LinuxGpu ? "LinuxGPU" :
                        requested == Backend::WebGpu ? "WebGPU" : "CPU";
        try {
            appendHardwareProvider(options, requested, execution, provider);
            // 不把整张图融合成一个节点：1024 档的显存从 8.8 GB 降到 3.6 GB，每张只多花约 0.1 秒。
            if (requested == Backend::DirectML && kind == GraphKind::SubjectMask)
                options.AddConfigEntry("ep.dml.disable_graph_fusion", "1");
            // 上面认显卡可能要试跑一个小网络，那一次自己排队，所以认完了才排。
            network.emplace(path, std::move(options), provider, GpuNetworkKind{graphName(kind), size, execution.saveMemory},
                            stopWaiting, [this](Ort::Session& loaded) { checkContract(loaded); });
        } catch (const Ort::Exception& error) {
            auto detail = nativeErrorText(error.what());
            if (diagnostics) diagnostics->field("ort_error_code",static_cast<uint64_t>(error.GetOrtErrorCode()));
            if (error.GetOrtErrorCode() == ORT_INVALID_PROTOBUF || error.GetOrtErrorCode() == ORT_INVALID_GRAPH ||
                error.GetOrtErrorCode() == ORT_NO_SUCHFILE)
                throw ModelContractError(std::string("Invalid AI graph: ") + detail);
#ifdef SONY2FUJI_ENABLE_DIRECTML
            if (requested == Backend::DirectML) {
                uint64_t vramBudget = 0, vramUsage = 0;
                queryAdapterVram(provider.luid, vramBudget, vramUsage);
                detail = enrichDirectMLMemoryError(
                    detail, kind == GraphKind::Raw || kind == GraphKind::RGB, vramBudget, vramUsage);
            }
#endif
            if (requested == Backend::LinuxGpu) {
                detail = enrichLinuxAiMemoryError(detail, kind == GraphKind::Raw || kind == GraphKind::RGB, 0, 0);
            }
            throw std::runtime_error(std::string("Cannot initialize ") + provider.name + " graph: " + detail);
        }
    }

    void checkContract(Ort::Session& loaded) const {
        if (loaded.GetInputCount() != inputNames.size() || loaded.GetOutputCount() != 1)
            throw ModelContractError("DualDn graph input/output count mismatch");
        Ort::AllocatorWithDefaultOptions allocator;
        for (size_t i = 0; i <= inputNames.size(); ++i) {
            const bool output = i == inputNames.size();
            const auto name = output ? loaded.GetOutputNameAllocated(0, allocator) :
                loaded.GetInputNameAllocated(i, allocator);
            const auto info = output ? loaded.GetOutputTypeInfo(0) : loaded.GetInputTypeInfo(i);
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
OnnxGraph::~OnnxGraph() {
    impl_->diagnostics = nullptr;  // 销毁可能要晚一点，那时它已经不在了
    const std::string provider = backend();
    WebGpuTurn::destroy(provider, std::move(impl_));
}
std::string OnnxGraph::backend() const { return impl_->network->provider().name; }
std::string OnnxGraph::runtimeVersion() { return OrtGetApiBase()->GetVersionString(); }
void OnnxGraph::terminate() noexcept {
    impl_->terminated = true;
    try { impl_->runOptions.SetTerminate(); } catch (...) {}
}
void OnnxGraph::resume() {
    impl_->runOptions.UnsetTerminate();
    impl_->terminated = false;
}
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
        const auto stop = [&] { return impl_->terminated || (impl_->stopWaiting && impl_->stopWaiting()); };
        impl_->network->run(stop, [&](Ort::Session& session) {
            Ort::IoBinding binding(session);
            binding.BindOutput(impl_->outputName.c_str(), slot.outputTensor);
            // GPU providers copy an input to the GPU when it is bound, not when the graph runs.
            for (size_t i = 0; i < slot.inputTensors.size(); ++i) {
                binding.BindInput(impl_->inputNames[i].c_str(), slot.inputTensors[i]);
            }
            binding.SynchronizeInputs();
            session.Run(impl_->runOptions, binding);
            binding.SynchronizeOutputs();
        });
    } catch (const Ort::Exception& error) {
        if (impl_->diagnostics) impl_->diagnostics->field("ort_error_code",static_cast<uint64_t>(error.GetOrtErrorCode()));
        auto detail = nativeErrorText(error.what());
#ifdef SONY2FUJI_ENABLE_DIRECTML
        if (backend() == "DirectML") {
            uint64_t vramBudget = 0, vramUsage = 0;
            queryAdapterVram(impl_->network->provider().luid, vramBudget, vramUsage);
            detail = enrichDirectMLMemoryError(
                detail, impl_->kind == GraphKind::Raw || impl_->kind == GraphKind::RGB, vramBudget, vramUsage);
        }
#endif
        if (isLinuxGpuProducerName(backend())) {
            detail = enrichLinuxAiMemoryError(
                detail, impl_->kind == GraphKind::Raw || impl_->kind == GraphKind::RGB, 0, 0);
        }
        throw std::runtime_error(std::string("DualDn inference failed: ") + detail);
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
}
