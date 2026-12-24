#include "backends/ai/subject/subject_mask_network.h"
#include "backends/ai/directml_device.h"
#include "backends/ai/linux/linux_ai_device.h"
#include "base/gpu_software_filter.h"

namespace sony2fuji::ai {
SubjectRunStatus classifySubjectError(const std::string& message) {
    if (isLinuxAiOutOfMemoryMessage(message) || isDirectMLOutOfMemoryMessage(message))
        return SubjectRunStatus::OutOfMemory;
    const std::string lower = asciiLowerString(message);
    const auto mentions = [&](const char* text) { return lower.find(text) != std::string::npos; };
    // 单个缓冲区超过显卡上限：低一档的图更小，同样靠降档解决。
    if (mentions("exceeds the max buffer size") || mentions("exceeds device limit")) return SubjectRunStatus::OutOfMemory;
    // 依次是：有算子落到处理器、显卡不支持 16 位浮点、找不到显卡。
    if (mentions("fallback to cpu ep") || mentions("requires f16") || mentions("failed to get a webgpu adapter"))
        return SubjectRunStatus::Unsupported;
    return SubjectRunStatus::Failed;
}
}
