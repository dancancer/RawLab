#pragma once

#include "domain/effects/raster_mask.h"

#include <cstddef>

namespace sony2fuji {

struct RasterMaskRect {
    size_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // 右下不含
};

// 以选区边缘为中心向内外同时柔化；feather 为 0..100，100 对应的高斯 sigma 是整张照片长边的 3%。
// 照片边缘按最近像素延伸，贴边的主体不会在边上变淡。content 是非零像素的范围，之外不处理。
// 只存了一块的蒙版会在四周补 0，pixels、origin 和 area 随之变大。
void featherRasterMask(RasterMaskImage& image, RasterMaskRect content);

}
