#include "backends/ai/subject/subject_mask_network.h"
#include "backends/ai/directml_device.h"
#include "backends/ai/dualdn_geometry.h"
#include "backends/ai/linux/linux_ai_device.h"
#include "backends/ai/onnx_graph.h"
#include "backends/ai/stop_watch.h"
#include "base/gpu_memory_budget.h"

#include <nlohmann/json.hpp>
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <new>

namespace sony2fuji::ai {
namespace {

#if defined(_WIN32)
constexpr Backend kBackend = Backend::DirectML;
#elif defined(__ANDROID__)
constexpr Backend kBackend = Backend::WebGpu;
#else
constexpr Backend kBackend = Backend::LinuxGpu;
#endif
// DirectML 上 GridSample 会让显卡挂起，所以 Windows 用另一份导出的模型。
constexpr const char* kModelRuntime = kBackend == Backend::DirectML ? "directml" : "webgpu";

DirectMLAdapter findAdapter(const std::string& device) {
    return kBackend == Backend::DirectML ? findDirectMLAdapter(device) : findLinuxAiAdapter(device);
}

}

bool subjectGpuAvailable() noexcept {
    try {
#if defined(_WIN32)
        (void)findDirectMLAdapter();
        return true;
#elif defined(__ANDROID__)
        const OrtApiBase* runtime = OrtGetApiBase();
        if (!runtime || !runtime->GetApi(ORT_API_VERSION)) return false;
        const auto devices = probeVulkanDevices();
        return std::any_of(devices.begin(), devices.end(), canRunSubjectModel);
#else
        return linuxAiHardwareAvailable();
#endif
    } catch (...) {
        return false;
    }
}

std::string subjectDeviceProblem(const std::string& device) {
    try {
        (void)findAdapter(device);
        return {};
    } catch (const std::exception& error) {
        return error.what();
    }
}

std::optional<uint64_t> subjectAvailableBytes(const std::string& device) noexcept {
    try {
#if defined(__ANDROID__)
        (void)device;
        const auto hinted = currentAndroidMemoryHeadroom();
        if (hinted.source == GpuBudgetSource::Unknown) return std::nullopt;
        return hinted.headroomBytes;
#else
        const auto adapter = findAdapter(device);
        if (adapter.memoryBudget > 0u)
            return adapter.memoryBudget > adapter.memoryUsage ? adapter.memoryBudget - adapter.memoryUsage : 0u;
        // Linux 只知道独立显卡的总显存；集成显卡用的是系统内存，这个数没有意义。
        if (!adapter.integrated && adapter.dedicatedMemory > 0u) return adapter.dedicatedMemory;
        return std::nullopt;
#endif
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<uint64_t> subjectLiveAvailableBytes() noexcept {
#if defined(__ANDROID__)
    const ProcMemInfo info = readProcMemInfo();
    if (info.valid) return procMemInfoAvailableHeadroomBytes(info);
#endif
    return std::nullopt;
}

std::string subjectModelPath(const std::string& directory, int inputSize) {
    namespace fs = std::filesystem;
    if (directory.empty()) return {};
    try {
        const fs::path root = fs::u8path(directory);
        std::ifstream stream(root / "manifest.json", std::ios::binary);
        const auto manifest = nlohmann::json::parse(stream);
        const auto& model = manifest.at("model");
        if (manifest.at("protocol") != "rawlab-subject-mask-v1" || manifest.at("runtime") != kModelRuntime ||
            manifest.at("input_size") != inputSize || model.at("file") != "model.onnx") return {};
        const fs::path file = root / "model.onnx";
        if (!fs::is_regular_file(file) || fs::file_size(file) != model.at("bytes").get<uint64_t>()) return {};
        return file.u8string();
    } catch (const std::exception&) {
        return {};
    }
}

SubjectRun runSubjectNetwork(const std::string& modelPath, int inputSize, const std::string& device,
                             const std::function<void(float*)>& fillInput,
                             const std::function<bool()>& shouldStop) {
    SubjectRun result;
    bool stopped = false;
    try {
        std::optional<DirectMLAdapter> chosen;
        if (!device.empty()) chosen = findAdapter(device);
        OnnxGraph graph(modelPath, GraphKind::SubjectMask, inputSize, kBackend, {chosen ? &*chosen : nullptr, nullptr, false, shouldStop});
        if (shouldStop()) {
            result.status = SubjectRunStatus::Stopped;
            return result;
        }
        fillInput(graph.inputSlotData(0, 0));
        StopWatch watch([&graph] { graph.terminate(); }, shouldStop);
        try {
            const float* output = graph.runSlot(0);
            result.mask.assign(output, output + graph.outputElementCount());
            result.status = SubjectRunStatus::Ok;
        } catch (...) {
            stopped = watch.finish();
            throw;
        }
        return result;
    } catch (const Cancelled&) {
        result.status = SubjectRunStatus::Stopped;
        result.message = "Stopped while waiting for the GPU";
    } catch (const std::bad_alloc&) {
        result.status = SubjectRunStatus::OutOfMemory;
        result.message = "Out of memory";
    } catch (const ModelContractError& error) {
        result.status = SubjectRunStatus::BadModel;
        result.message = error.what();
    } catch (const std::exception& error) {
        result.status = stopped ? SubjectRunStatus::Stopped : classifySubjectError(error.what());
        result.message = error.what();
    }
    return result;
}
}
