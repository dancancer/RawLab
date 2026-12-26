#pragma once

#include "domain/effects/raster_mask.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace sony2fuji {

enum class RasterMaskEncodeStatus { Ok, InvalidArgument, TooLarge, Failed };

// 失败返回空指针，outError（可为空）指向静态说明文字。解压输出上限就是 width*height，
// 长度不符、流未结束、尾随数据、非规范 base64、羽化不在 0..100、rect 不在 0..1 或是空的都会失败。
std::shared_ptr<const RasterMaskImage> decodeRasterMask(
    uint32_t width, uint32_t height, std::string data, const char** outError = nullptr, float feather = 0.0f,
    const std::array<float, 4>& rect = kRasterMaskWholePhoto);

// rowBytes 可以大于 width（行尾填充被忽略）。编码后超过单个 data 上限时返回 TooLarge，由调用方降低分辨率重试。
RasterMaskEncodeStatus encodeRasterMask(
    const uint8_t* pixels, uint32_t width, uint32_t height, size_t rowBytes, std::string& outData);

struct RasterMaskDecodeCacheStats {
    size_t cachedBytes = 0u;
    size_t cachedEntries = 0u;
};

// 清空栅格蒙版解码复用缓存（照片切换或内存吃紧时调用）。
void clearRasterMaskDecodeCache() noexcept;
void retainRasterMaskInDecodeCache(const std::shared_ptr<const RasterMaskImage>& image) noexcept;
RasterMaskDecodeCacheStats getRasterMaskDecodeCacheStats() noexcept;

}
