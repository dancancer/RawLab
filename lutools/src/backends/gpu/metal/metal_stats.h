#pragma once

#include "base/image_stats.h"

#include <cstdint>
#include <memory>

namespace sony2fuji {

struct MetalImageStatsJob {
    struct Impl;
    std::shared_ptr<Impl> impl;
};

#if defined(SONY2FUJI_ENABLE_METAL)
bool computeImageStatsMetal(const PixelBufferView& buffer, ImageStats& output, bool includeClipping = true);

bool computeImageStatsMetalResident(
    void* mtlCommandQueue,
    void* mtlTexture,
    uint32_t width,
    uint32_t height,
    bool includeClipping,
    ImageStats& output
);

bool encodeImageStatsMetalTexture(
    void* mtlDevice,
    void* mtlCommandBuffer,
    void* mtlTexture,
    uint32_t width,
    uint32_t height,
    bool includeClipping,
    MetalImageStatsJob& outJob
);
bool readImageStatsMetalJob(const MetalImageStatsJob& job, ImageStats& output);
#else
inline bool computeImageStatsMetal(const PixelBufferView&, ImageStats&, bool = true) {
    return false;
}

inline bool computeImageStatsMetalResident(void*, void*, uint32_t, uint32_t, bool, ImageStats&) {
    return false;
}

inline bool encodeImageStatsMetalTexture(void*, void*, void*, uint32_t, uint32_t, bool, MetalImageStatsJob&) {
    return false;
}

inline bool readImageStatsMetalJob(const MetalImageStatsJob&, ImageStats&) {
    return false;
}
#endif

}
