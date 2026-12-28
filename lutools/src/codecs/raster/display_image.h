#pragma once

#include "base/pixel_buffer.h"
#include "sony2fuji/pixel_limits.h"
#include <cstdint>

namespace sony2fuji {

constexpr uint64_t displayImagePixelLimit(bool mobileHost) {
    return mobileHost ? kMaxMobileRasterPixels : kMaxSourcePixels;
}

RenderStatus loadDisplayImage(const char* path, OwnedPixelBuffer& output);
RenderStatus loadDisplayPreview(const char* path,
                                uint32_t edge,
                                OwnedPixelBuffer& output,
                                uint32_t* orientedSourceWidth = nullptr,
                                uint32_t* orientedSourceHeight = nullptr);

// Same pixels as loadDisplayImage (edge == 0) or loadDisplayPreview (edge > 0), but a gain-map HDR
// JPEG/HEIF yields its SDR primary image. Portable decoder only; Apple and Windows return Unsupported.
RenderStatus loadDisplaySdrBase(const char* path,
                                uint32_t edge,
                                OwnedPixelBuffer& output,
                                uint32_t* orientedSourceWidth,
                                uint32_t* orientedSourceHeight,
                                bool& hasGainMap);

uint64_t displayImageDecodeCount();
void resetDisplayImageDecodeCount();

}
