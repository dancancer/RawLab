#pragma once

#include "core/pixel_buffer.h"
#include "sony2fuji/pixel_limits.h"
#include <cstdint>

namespace sony2fuji {

// 显示图解码的像素上限。iOS（不含 Mac Catalyst）解码前没有内存准入，保持移动端上限；
// Mac 跟随源图上限。写成函数是为了在 Mac 构建的测试里也能核对 iOS 分支的取值。
constexpr uint64_t displayImagePixelLimit(bool mobileHost) {
    return mobileHost ? kMaxMobileRasterPixels : kMaxSourcePixels;
}

RenderStatus loadDisplayImage(const char* path, OwnedPixelBuffer& output);
RenderStatus loadDisplayPreview(const char* path,
                                uint32_t edge,
                                OwnedPixelBuffer& output,
                                uint32_t* orientedSourceWidth = nullptr,
                                uint32_t* orientedSourceHeight = nullptr);

// Cumulative ImageIO decode calls in display_image (process-wide test counter).
uint64_t displayImageDecodeCount();
void resetDisplayImageDecodeCount();

} // namespace sony2fuji
