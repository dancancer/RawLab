#pragma once

#include "sony2fuji/raw_processor.h"
#include <cstdint>
#include <functional>

namespace sony2fuji::detail {

struct BayerHighlightProtectionStats {
    bool ranReference = false;
    size_t activeBlocks = 0;
    size_t totalBlocks = 0;
    uint64_t roiPixels = 0;
};

// Applies highlight protection on `hdrOutput` (already demosaiced with `optionsWithOverride`)
// against the undenoised Bayer mosaic held in `processor`, demosaicing ONLY padded highlight ROIs
// (or skipping the reference demosaic entirely when no pixel can reach peak > 0.5f and
// no denoised pixel exceeds 1.0f).
ErrorCode applyCameraAIHighlightProtectionROI(
    RAWProcessor& processor,
    const RAWProcessOptions& optionsWithOverride,
    ImageData& hdrOutput,
    const std::function<void(uint64_t)>& admitBytes,
    BayerHighlightProtectionStats* stats = nullptr);

// Test/diagnostic hook: returns the stats of the most recent call on the current thread.
BayerHighlightProtectionStats lastCameraAIHighlightProtectionStats();

} // namespace sony2fuji::detail
