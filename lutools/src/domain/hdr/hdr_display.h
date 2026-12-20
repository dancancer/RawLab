#pragma once

#include "sony2fuji/gpu/lut_gpu.h"

#include <cstddef>
#include <cstdint>

namespace sony2fuji::hdr {

constexpr uint32_t kLuminanceBins = 256;

struct LuminanceStatistics {
    uint32_t bins[kLuminanceBins] = {};
    uint32_t aboveWhite = 0;
    float peak = 1.0f;
};

bool analyzeLuminance(const float* rgb, uint32_t width, uint32_t height, size_t rowStride,
                      LuminanceStatistics& out);
bool analyzeLuminance(const float* rgb, uint32_t width, uint32_t height, size_t rowStride,
                      LuminanceStatistics& out, GpuMode gpuMode);

enum DisplayFlags : uint32_t {
    kDisplaySdr = 1u << 0,
    kDisplayFalseColor = 1u << 1,
    kDisplayP3 = 1u << 2,
    kDisplayClampSdr = 1u << 3,
    kDisplayBgra8Srgb = 1u << 4,
    kDisplayAllFlags = (1u << 5) - 1u,
};

enum class DisplayResult { Ok, NonFinite, Unrepresentable };

struct DisplayPlanes {
    const float* hdr = nullptr;
    size_t hdrStride = 0;
    const float* sdr = nullptr;
    size_t sdrStride = 0;
    uint8_t* dst = nullptr;
    size_t dstStride = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

DisplayResult mapDisplay(const DisplayPlanes& planes, float displayHeadroom, float contentHeadroom,
                         uint32_t flags);
DisplayResult mapDisplay(const DisplayPlanes& planes, float displayHeadroom, float contentHeadroom,
                         uint32_t flags, GpuMode gpuMode);

}
