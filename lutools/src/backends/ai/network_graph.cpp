#include "backends/ai/network_graph.h"
#include "backends/ai/directml_device.h"
#include <cstring>
#include <stdexcept>

namespace sony2fuji::ai {
namespace {
Backend preferred(Backend requested) {
    if (requested != Backend::Auto) return requested;
#ifdef _WIN32
    return Backend::DirectML;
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
    case GraphKind::ISP: break;
    }
    throw std::invalid_argument("invalid Core ML graph kind");
}
}
NetworkGraph::NetworkGraph(const ModelPackage& package, GraphKind kind, Backend requested, AIExecution execution) {
    if (requested != Backend::CoreML && requested != Backend::Auto && requested != Backend::DirectML)
        throw std::invalid_argument("CPU AI denoising is not supported; a hardware GPU is required");
    const int size = tileSizeFor(package, kind);
    // 官方 ISP 是确定性的预处理，神经网络仅允许平台 GPU，不提供 CPU 推理或回退。
    if (kind == GraphKind::ISP) {
        const auto& onnxPath = onnxPathFor(package, kind);
        if (onnxPath.empty()) throw std::runtime_error("ISP AI model is not installed");
        onnx_ = std::make_unique<OnnxGraph>(onnxPath, kind, size, Backend::Cpu, execution);
    } else if (preferred(requested) == Backend::DirectML) {
        const auto& onnxPath = onnxPathFor(package, kind);
        if (onnxPath.empty()) throw std::runtime_error("ONNX AI model is not installed");
        onnx_ = std::make_unique<OnnxGraph>(onnxPath, kind, size, Backend::DirectML, execution);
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
    return "gpu-only-v1:" + OnnxGraph::runtimeVersion() + (requested == Backend::Cpu ? std::string() :
        ":" + (preferred(requested) == Backend::DirectML ? directMLRuntimeVersion(device) : CoreMLGraph::runtimeVersion()));
}
}
