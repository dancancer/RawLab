#pragma once
#include "backends/ai/ai_errors.h"
#include "backends/ai/ai_diagnostics.h"

#include <memory>
#include <cstdint>
#include <string>
#include <vector>

namespace Ort {
struct Env;
}

namespace sony2fuji::ai {

// WebGpu 是编进 Android 运行库的提供者；Linux 的 WebGPU 是插件，走 LinuxGpu。
enum class Backend { Cpu = 0, CoreML = 1, Auto = 2, DirectML = 3, LinuxGpu = 4, WebGpu = 5 };
Ort::Env& sharedOrtEnvironment();
enum class GraphKind { Raw, ISP, RGB, BlindRGB, AnselCoarseBayer, AnselCoarseXTrans, AnselFine, SubjectMask };
struct GraphSignature {
    std::vector<std::string> inputNames;
    std::string outputName;
    std::vector<std::vector<int64_t>> inputShapes;
    std::vector<int64_t> outputShape;
};
GraphSignature graphSignature(GraphKind kind, int tileSize);

class OnnxGraph {
public:
    static constexpr int kRingSlots = 4;

    OnnxGraph(const std::string& path, GraphKind kind, int tileSize, Backend backend = Backend::Cpu, AIExecution execution = {});
    ~OnnxGraph();
    OnnxGraph(const OnnxGraph&) = delete;
    OnnxGraph& operator=(const OnnxGraph&) = delete;
    std::vector<float> run(const std::vector<std::vector<float>>& inputs);
    float* inputSlotData(int slot, size_t inputIndex);
    const float* runSlot(int slot, const std::vector<const float*>& externalInputs = {});
    void runInto(const std::vector<const float*>& externalInputs, float* output, int slot = 0);
    // 可在其他线程调用：正在跑的和之后的 run 都会尽快以异常结束。
    void terminate() noexcept;
    size_t outputElementCount() const noexcept;
    std::string backend() const;
    static std::string runtimeVersion();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
