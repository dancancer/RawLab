#pragma once

#include "platform/host_memory_budget.h"

#include <cstdint>
#include <limits>

namespace sony2fuji {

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

void admitSdrMemory(uint64_t additionalBytes);

struct SdrMemoryAdmitScope {
    explicit SdrMemoryAdmitScope(SdrMemoryAdmitFn hook) noexcept;
    ~SdrMemoryAdmitScope() noexcept;
    SdrMemoryAdmitScope(const SdrMemoryAdmitScope&) = delete;
    SdrMemoryAdmitScope& operator=(const SdrMemoryAdmitScope&) = delete;

private:
    SdrMemoryAdmitFn previous_ = nullptr;
};

}
