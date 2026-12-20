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

ErrorCode applyCameraAIHighlightProtectionROI(
    RAWProcessor& processor,
    const RAWProcessOptions& optionsWithOverride,
    ImageData& hdrOutput,
    const std::function<void(uint64_t)>& admitBytes,
    BayerHighlightProtectionStats* stats = nullptr);

BayerHighlightProtectionStats lastCameraAIHighlightProtectionStats();

}
