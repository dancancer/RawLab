#pragma once

#include "sony2fuji/common.h"
#include "core/pixel_buffer.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace sony2fuji {

struct ImageStats {
    std::array<uint32_t, 768> histogram{};
    uint32_t shadows = 0;
    uint32_t highlights = 0;
    std::vector<uint8_t> clipping;
};

struct MetalImageStatsJob {
    struct Impl;
    std::shared_ptr<Impl> impl;
};

bool computeImageStatsCPU(const PixelBufferView& buffer, ImageStats& output, bool includeClipping = true);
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

} // namespace sony2fuji
