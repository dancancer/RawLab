#pragma once

#include "base/hdr_types.h"
#include "base/pixel_buffer.h"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace sony2fuji::hdr {

std::string formatMemoryUnit(uint64_t bytes, bool useGiB, int roundMode);
std::pair<std::string, std::string> formatMemoryPair(uint64_t neededBytes, uint64_t availableBytes);

class Error : public std::runtime_error {
public:
    RenderStatus status;
    uint32_t reason, field;
    uint64_t neededBytes = 0;
    uint64_t availableBytes = 0;
    bool hasMemoryBudget = false;
    Error(RenderStatus status, uint32_t reason, uint32_t field, const char* message)
        : std::runtime_error(message), status(status), reason(reason), field(field) {}
    Error(RenderStatus status, uint32_t reason, uint32_t field, const std::string& message,
          uint64_t needed, uint64_t available)
        : std::runtime_error(message), status(status), reason(reason), field(field),
          neededBytes(needed), availableBytes(available), hasMemoryBudget(true) {}
};

[[noreturn]] inline void throwOutOfMemory(const char* task, uint64_t neededBytes, uint64_t availableBytes) {
    const auto [needed, available] = formatMemoryPair(neededBytes, availableBytes);
    const std::string message = std::string(task) + " needs " + needed + " but only " + available +
        " is available; try SDR export or a smaller size";
    throw Error(RenderStatus::OutOfMemory, kHdrReasonOutOfMemory, kHdrFieldPath,
        message, neededBytes, availableBytes);
}

// 分阶段估算新增临时内存，当前工作图已计入进程占用；预算不足须在分配前返回。
void admitMemory(uint64_t additionalBytes);
// 流式导出按已释放解码器后的 codec 峰值估算，并保留进程/系统余量。
void admitStreamingMemory(uint64_t additionalBytes);

// 测试注入缝：非空时，覆盖 admitMemory / admitStreamingMemory 观察到的可用主机内存（字节），
// 用于在单元测试中稳定触发内存准入拒绝与流式回退，不改动生产准入规则。生产恒为空。
inline uint64_t (*availableMemoryTestOverride)() = nullptr;

} // namespace sony2fuji::hdr
