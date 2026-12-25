#pragma once
#include "backends/ai/ai_errors.h"
#include "backends/ai/ai_diagnostics.h"

#include <memory>
#include <cstdint>
#include <string>
#include <vector>

namespace Ort {
struct Env;
struct SessionOptions;
}

namespace sony2fuji::ai {

// WebGpu 是编进 Android 运行库的提供者；Linux 的 WebGPU 是插件，走 LinuxGpu。
enum class Backend { Cpu = 0, CoreML = 1, Auto = 2, DirectML = 3, LinuxGpu = 4, WebGpu = 5 };
Ort::Env& sharedOrtEnvironment();
struct HardwareProvider {
    std::string name;                 // 出现在报错和诊断里
    std::string luid;                 // 只有 DirectML 有
    std::shared_ptr<void> keepAlive;  // 必须比用它的会话活得久
};
// 选显卡，并且不许退回处理器。CPU 后端什么都不做。中途失败时 provider 里已经填好的部分仍可用来报错。
void appendHardwareProvider(Ort::SessionOptions& options, Backend backend, const AIExecution& execution, HardwareProvider& provider);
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
