#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// 选择主体的模型运行部分。头文件不依赖 ONNX Runtime；没有编进运行库的平台由调用方直接报告不支持。
namespace sony2fuji::ai {
struct LinuxVulkanDeviceInfo;

enum class SubjectRunStatus {
    Ok,
    Unsupported,
    OutOfMemory,
    Stopped,
    BadModel,  // 模型文件损坏，或与程序对不上
    Failed     // 其他推理失败；原因是报错文字里认不出来的，也可能是显存不够
};
struct SubjectRun {
    SubjectRunStatus status = SubjectRunStatus::Failed;
    std::vector<float> mask;  // inputSize×inputSize，0..1
    std::string message;
};

// 有没有能跑模型的实体显卡。第一次调用会加载运行库，不要放在界面线程。
bool subjectGpuAvailable() noexcept;
// 下面的 device 是设置里选定的显卡（sony2fuji_ai_get_devices 给的 ID），空串为自动。
// 选定的显卡为什么用不了，英文；能用时为空串。
std::string subjectDeviceProblem(const std::string& device);
// 桌面是显存余量；手机是应用上次登记的系统提示，只在读不到实时值时用。系统查不到时为空。
std::optional<uint64_t> subjectAvailableBytes(const std::string& device) noexcept;
// 整机此刻还能用多少内存：选档位时优先用它，运行中还会反复查询，必须很快。只有内存共用的手机有。
std::optional<uint64_t> subjectLiveAvailableBytes() noexcept;
// 目录里的清单与本机运行库、边长、文件大小都对得上时返回模型文件路径，否则为空串。
std::string subjectModelPath(const std::string& directory, int inputSize);
// 建会话、跑一次，返回前释放全部显存。fillInput 写入 3×边长×边长 的输入。
// shouldStop 会在另一个线程上反复调用，返回 true 就中断。
SubjectRun runSubjectNetwork(const std::string& modelPath, int inputSize, const std::string& device,
                             const std::function<void(float*)>& fillInput,
                             const std::function<bool()>& shouldStop);

// 手机上这块显卡能不能跑模型：必须是实体显卡并支持 16 位浮点。单独列出来便于测试。
bool canRunSubjectModel(const LinuxVulkanDeviceInfo& device) noexcept;

// 把运行库的报错归类，单独列出来便于测试。文字会随版本变化，所以认不出来（Failed）不等于与内存无关。
SubjectRunStatus classifySubjectError(const std::string& message);
}
