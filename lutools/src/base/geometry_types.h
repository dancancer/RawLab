#pragma once

#include "base/pixel_buffer.h"

#include <cstdint>

namespace sony2fuji {

struct RoiSubRect {
    int x0 = 0;
    int y0 = 0;
    int x1 = 0;
    int y1 = 0;
    int width() const { return x1 > x0 ? x1 - x0 : 0; }
    int height() const { return y1 > y0 ? y1 - y0 : 0; }
    bool empty() const { return x1 <= x0 || y1 <= y0; }
};

bool applyExifOrientation(ImageData& image, uint32_t orientation);

} // namespace sony2fuji
