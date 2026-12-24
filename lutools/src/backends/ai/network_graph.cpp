#include "backends/ai/network_graph.h"
#include "backends/ai/directml_device.h"
#include "backends/ai/linux/linux_ai_device.h"
#include <cstring>
#include <stdexcept>

namespace sony2fuji::ai {
namespace {
Backend preferred(Backend requested) {
    if (requested != Backend::Auto) return requested;
#ifdef _WIN32
    return Backend::DirectML;
#elif defined(__linux__) && !defined(__ANDROID__)
    return Backend::LinuxGpu;
#else
    return Backend::CoreML;
#endif
}

int tileSizeFor(const ModelPackage& package, GraphKind kind) {
    switch (kind) {
    case GraphKind::Raw: return package.rawTileSize > 0 ? package.rawTileSize : package.tileSize;
    case GraphKind::ISP:
    case GraphKind::RGB: return package.tileSize;
    case GraphKind::BlindRGB: return package.blindRGBTileSize > 0 ? package.blindRGBTileSize : package.tileSize;
    case GraphKind::AnselCoarseBayer: return package.anselCoarseBayerSize;
    case GraphKind::AnselCoarseXTrans: return package.anselCoarseXTransSize;
    case GraphKind::AnselFine: return package.anselTileSize;
    case GraphKind::SubjectMask: break;
    }
    throw std::invalid_argument("invalid AI graph kind");
}

const std::string& onnxPathFor(const ModelPackage& package, GraphKind kind) {
    switch (kind) {
    case GraphKind::Raw: return package.paths[0];
    case GraphKind::ISP: return package.paths[1];
    case GraphKind::RGB: return package.paths[2];
    case GraphKind::BlindRGB: return package.blindRGBPath;
    case GraphKind::AnselCoarseBayer: return package.anselCoarseBayerPath;
    case GraphKind::AnselCoarseXTrans: return package.anselCoarseXTransPath;
    case GraphKind::AnselFine: return package.anselFinePath;
    case GraphKind::SubjectMask: break;
    }
    throw std::invalid_argument("invalid AI graph kind");
}

const std::string& coreMLPathFor(const ModelPackage& package, GraphKind kind) {
    switch (kind) {
    case GraphKind::Raw: return package.coreMLPaths[0];
    case GraphKind::RGB: return package.coreMLPaths[1];
    case GraphKind::BlindRGB: return package.blindRGBCoreMLPath;
    case GraphKind::AnselCoarseBayer: return package.anselCoarseBayerCoreMLPath;
    case GraphKind::AnselCoarseXTrans: return package.anselCoarseXTransCoreMLPath;
    case GraphKind::AnselFine: return package.anselFineCoreMLPath;
    case GraphKind::ISP:
    case GraphKind::SubjectMask: break;
    }
    throw std::invalid_argument("invalid Core ML graph kind");
}
}
NetworkGraph::NetworkGraph(const ModelPackage& package, GraphKind kind, Backend requested, AIExecution execution) {
    if (requested != Backend::CoreML && requested != Backend::Auto &&
        requested != Backend::DirectML && requested != Backend::LinuxGpu)
        throw std::invalid_argument("CPU AI denoising is not supported; a hardware GPU is required");
#if defined(__linux__) && !defined(__ANDROID__)
    if (requested == Backend::CoreML || requested == Backend::DirectML)
        throw std::invalid_argument("Core ML and DirectML AI backends are unavailable on Linux; use Auto");
#endif
    const int size = tileSizeFor(package, kind);
    const Backend target = preferred(requested);
    if (kind == GraphKind::ISP) {
        const auto& onnxPath = onnxPathFor(package, kind);
        if (onnxPath.empty()) throw std::runtime_error("ISP AI model is not installed");
        onnx_ = std::make_unique<OnnxGraph>(onnxPath, kind, size, Backend::Cpu, execution);
    } else if (target == Backend::DirectML || target == Backend::LinuxGpu) {
        const auto& onnxPath = onnxPathFor(package, kind);
        if (onnxPath.empty()) throw std::runtime_error("ONNX AI model is not installed");
        onnx_ = std::make_unique<OnnxGraph>(onnxPath, kind, size, target, execution);
    } else {
        const auto& path = coreMLPathFor(package, kind);
        if (path.empty()) throw std::runtime_error("Native Core ML model is not installed");
        native_ = std::make_unique<CoreMLGraph>(path, kind, size);
    }
}
std::vector<float> NetworkGraph::run(const std::vector<std::vector<float>>& inputs) {
    return native_ ? native_->run(inputs) : onnx_->run(inputs);
}
float* NetworkGraph::inputSlotData(int slot, size_t inputIndex) {
    return native_ ? native_->inputSlotData(slot, inputIndex) : onnx_->inputSlotData(slot, inputIndex);
}
const float* NetworkGraph::runSlot(int slot, const std::vector<const float*>& externalInputs) {
    return native_ ? native_->runSlot(slot, externalInputs) : onnx_->runSlot(slot, externalInputs);
}
void NetworkGraph::runInto(const std::vector<const float*>& externalInputs, float* output, int slot) {
    if (native_) {
        const float* result = native_->runSlot(slot, externalInputs);
        const size_t count = native_->outputElementCount();
        if (result != output) std::memcpy(output, result, count * sizeof(float));
    } else {
        onnx_->runInto(externalInputs, output, slot);
    }
}
std::string NetworkGraph::runtimeVersion(Backend requested, const DirectMLAdapter* device) {
    if (requested == Backend::Cpu) return "gpu-only-v1:" + OnnxGraph::runtimeVersion();
    const Backend target = preferred(requested);
    const std::string detail =
        target == Backend::DirectML ? directMLRuntimeVersion(device) :
        target == Backend::LinuxGpu ? linuxAiRuntimeVersion(device) :
        CoreMLGraph::runtimeVersion();
    return "gpu-only-v1:" + OnnxGraph::runtimeVersion() + ":" + detail;
}
}
