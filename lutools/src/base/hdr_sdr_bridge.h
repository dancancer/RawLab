#pragma once

#include "base/pixel_buffer.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace sony2fuji {

// Shared per-pixel camera RAW SDR base mapping (single source of math for on-demand derivation).
RGB cameraSdrPixel(const RGB& pixel) noexcept;
void deriveCameraSdrPixels(const RGB* hdr, RGB* sdr, size_t count);
void deriveCameraSdrInPlace(ImageData& image);
ImageData materializeCameraSdr(const ImageData& hdr);

RGB hdrRelativeWhiteBalance(float temperature, float tint);
std::pair<int, int> hdrResizeSize(int width, int height, uint32_t longEdge);

} // namespace sony2fuji
