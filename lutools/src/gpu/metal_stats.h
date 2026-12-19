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

// Runs stats on a GPU-resident MTLTexture using the caller's active MTLCommandQueue (if provided,
// otherwise the shared Metal stats queue). Skips allocating/writing the clipping mask buffer when
// includeClipping == false.
bool computeImageStatsMetalResident(
    void* mtlCommandQueue,
    void* mtlTexture,
    uint32_t width,
    uint32_t height,
    bool includeClipping,
    ImageStats& output
);

// Two-phase encoder/reader so callers (e.g. MetalPhotoRenderer) can encode stats directly onto an
// in-flight MTLCommandBuffer before commit/waitUntilCompleted.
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

} // namespace sony2fuji
