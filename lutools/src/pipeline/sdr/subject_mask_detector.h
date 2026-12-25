#pragma once

#include "backends/ai/subject/subject_mask_network.h"
#include "domain/effects/subject_mask_plan.h"

#include <array>
#include <functional>
#include <optional>
#include <string>

namespace sony2fuji::subject {

enum class Outcome : int32_t {
    Ok = 0,
    NoSubject = 1,
    Unsupported = 2,
    ModelMissing = 3,
    OutOfMemory = 4,
    Cancelled = 5,
    MaskTooLarge = 6,
    Failed = 7
};

struct DetectRequest {
    Picture picture;
    Level level = Level::Balanced;
    std::optional<Box> box;
    std::array<std::string, kLevelCount> modelDirectories;  // 空串表示这一档没有下载
    std::string device;                                     // 设置里选定的显卡，空串为自动
    std::function<bool()> cancelled;                        // 会在别的线程上调用
};

struct DetectResult {
    Outcome outcome = Outcome::Failed;
    Level level = Level::Fast;  // 实际使用的档位；ModelMissing 时是该下载的档位
    uint32_t width = 0, height = 0;
    std::string data;     // raster 组件的 data，已编码
    std::string message;  // 给日志看的英文细节；降过档时即使成功也有，写着每一档为什么没跑成
};

// 碰硬件的部分。测试用替身换掉，其余流程不变。device 就是 DetectRequest::device。
struct Runtime {
    std::function<bool()> gpuAvailable;
    std::function<std::string(const std::string& device)> deviceProblem;
    std::function<std::optional<uint64_t>(const std::string& device)> availableBytes;
    std::function<std::optional<uint64_t>()> liveAvailableBytes;
    std::function<std::string(const std::string& directory, int inputSize)> modelPath;
    std::function<ai::SubjectRun(const std::string& modelPath, int inputSize, const std::string& device,
                                 const std::function<void(float*)>& fillInput, const std::function<bool()>& shouldStop)> run;
};
// 没有编进推理运行库的平台返回“没有显卡”。
Runtime hardwareRuntime();

// 同步执行，几秒钟；同一时间只跑一个，后来的排队。显存在返回前全部释放。
DetectResult detect(const DetectRequest& request, const Runtime& runtime);

}
