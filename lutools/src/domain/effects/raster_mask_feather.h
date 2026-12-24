#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sony2fuji {

struct RasterMaskRect {
    size_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // 右下不含
};

// 以选区边缘为中心向内外同时柔化；feather 为 0..100，100 对应的高斯 sigma 是蒙版长边的 3%。
// 画面边缘按最近像素延伸，贴边的主体不会在边上变淡。content 是非零像素的范围，之外不处理。
void featherRasterMask(std::vector<uint8_t>& pixels, uint32_t width, uint32_t height,
                       const RasterMaskRect& content, float feather);

}
