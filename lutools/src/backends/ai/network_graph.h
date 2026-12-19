#pragma once
#include "backends/ai/coreml_graph.h"
#include "backends/ai/model_package.h"

namespace sony2fuji::ai {
class NetworkGraph {
public:
    static constexpr int kRingSlots = CoreMLGraph::kRingSlots;

    NetworkGraph(const ModelPackage& package, GraphKind kind, Backend requested, AIExecution execution = {});
    std::vector<float> run(const std::vector<std::vector<float>>& inputs);
    float* inputSlotData(int slot, size_t inputIndex);
    const float* runSlot(int slot, const std::vector<const float*>& externalInputs = {});
    void runInto(const std::vector<const float*>& externalInputs, float* output, int slot = 0);
    std::string backend() const { return native_ ? "CoreML" : onnx_->backend(); }
    std::string fallbackReason() const { return fallback_; }
    static std::string runtimeVersion(Backend requested, const DirectMLAdapter* device = nullptr);
private:
    std::unique_ptr<CoreMLGraph> native_;
    std::unique_ptr<OnnxGraph> onnx_;
    std::string fallback_;
};
}
