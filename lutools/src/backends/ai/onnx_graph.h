#pragma once
#include "backends/ai/ai_errors.h"
#include "backends/ai/ai_diagnostics.h"

#include <memory>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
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
// 运行库让进程里所有的 WebGPU 会话共用一个显卡上下文：同一个正在录的命令编码器，同一套显存和着色器缓存，都没有锁；
// 它只保证同一个会话的 run 不同时跑。两个网络一起用，就会提交掉对方录到一半的命令，或者弄坏缓存：轻则两边都报错，
// 重则崩溃。所以建网络、跑一次、销毁，凡是碰到它的都要先轮到自己。
// 一次只管一次 run，不管整个任务，而且先来先得：换成普通的锁，降噪跑完一块马上又抢到，等着的“选择主体”要等整张降完。
// 轮到的时候不能再去拿别的锁，也不能再排一次。CUDA 和 DirectML 的命令是每个会话自己录的，Core ML 由系统管，都不排队。
class WebGpuTurn {
public:
    // provider 不是 WebGPU 就什么都不做。要等的时候反复问 stopWaiting，返回真就抛 Cancelled。
    explicit WebGpuTurn(std::string_view provider, const std::function<bool()>& stopWaiting = {});
    ~WebGpuTurn();
    WebGpuTurn(const WebGpuTurn&) = delete;
    WebGpuTurn& operator=(const WebGpuTurn&) = delete;
    static bool needed(std::string_view provider) noexcept { return provider == "WebGPU"; }
    // 析构没法取消，在那里等别人跑完会拖慢取消和关闭。所以眼下轮不到时，留给正在用的那一个在交出去之前销毁；
    // 排在后面的网络开始建的时候，显存已经还了。
    static void destroy(std::string_view provider, std::shared_ptr<void> network);
private:
    const bool held_;
};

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
    // 叫停过的网络还要接着用时调用。这时不能有线程在跑它，也不能还有线程会叫停它。
    void resume();
    size_t outputElementCount() const noexcept;
    std::string backend() const;
    static std::string runtimeVersion();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
