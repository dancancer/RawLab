#pragma once

// This product includes DNG technology under license by Adobe Systems
// Incorporated. See third_party/Adobe-DNG-SDK-LICENSE.txt.

#include "sony2fuji/common.h"

#include <cstdint>
#include <functional>
#include <string>

namespace sony2fuji {

bool exceedsRenderedDngCapacity(uint32_t width, uint32_t height,
                                uint64_t* remainingPreviewBytes = nullptr);

ErrorCode saveRenderedDNG(const ImageData& image, const std::string& filepath);

struct RenderedDNGRows {
    uint32_t width = 0, height = 0;
    std::function<const RGB*(uint32_t)> read;
};
ErrorCode saveRenderedDNGRows(const RenderedDNGRows& image, const std::string& filepath,
    const std::function<void()>& beforePublish = {});

}
