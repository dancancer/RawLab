#pragma once
#include "backends/ai/onnx_graph.h"

namespace sony2fuji::ai {
// RAW/RGB 原生 float32 MLProgram。Core ML 可调度 CPU/GPU；ISP 不经过此类。
class CoreMLGraph {
public:
    static constexpr int kRingSlots = 4;

    CoreMLGraph(const std::string& compiledPath, GraphKind kind, int tileSize);
    ~CoreMLGraph();
    CoreMLGraph(const CoreMLGraph&) = delete;
    CoreMLGraph& operator=(const CoreMLGraph&) = delete;
    std::vector<float> run(const std::vector<std::vector<float>>& inputs);
    float* inputSlotData(int slot, size_t inputIndex);
    const float* runSlot(int slot, const std::vector<const float*>& externalInputs = {});
    const GraphSignature& signature() const noexcept;
    size_t outputElementCount() const noexcept;
    bool lastOutputZeroCopy() const noexcept;
    static bool available();
    static bool gpuPlanAvailable();
    static void verifyGPUPlacement(const std::string& compiledPath, GraphKind kind);
    static void verifyRawGPUPlacement(const std::string& compiledPath);
    static std::string runtimeVersion();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
