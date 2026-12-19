#pragma once

#include "platform/host_memory_budget.h"

#include <cstdint>
#include <limits>

namespace sony2fuji {

// 防止宽 * 高 * 像素字节数乘法溢出；溢出时返回最大值交由 admitMemory 拒绝。
inline uint64_t sdrFrameBytes(uint64_t width, uint64_t height, uint64_t bytesPerPixel) noexcept {
    if (width == 0 || height == 0 || bytesPerPixel == 0) return 0;
    if (width > std::numeric_limits<uint64_t>::max() / height) {
        return std::numeric_limits<uint64_t>::max();
    }
    const uint64_t pixels = width * height;
    if (pixels > std::numeric_limits<uint64_t>::max() / bytesPerPixel) {
        return std::numeric_limits<uint64_t>::max();
    }
    return pixels * bytesPerPixel;
}

using SdrMemoryAdmitFn = void (*)(uint64_t additionalBytes);

// 默认直接复用 HDR 的 hdr::admitMemory（不改变 Mac 物理内存一半 × 0.65 的公式）；
// 测试可通过 SdrMemoryAdmitScope 在当前线程注入上限，验证分配前拒绝路径。
void admitSdrMemory(uint64_t additionalBytes);

struct SdrMemoryAdmitScope {
    explicit SdrMemoryAdmitScope(SdrMemoryAdmitFn hook) noexcept;
    ~SdrMemoryAdmitScope() noexcept;
    SdrMemoryAdmitScope(const SdrMemoryAdmitScope&) = delete;
    SdrMemoryAdmitScope& operator=(const SdrMemoryAdmitScope&) = delete;

private:
    SdrMemoryAdmitFn previous_ = nullptr;
};

} // namespace sony2fuji
