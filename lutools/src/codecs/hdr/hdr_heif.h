#pragma once
#include "codecs/hdr/hdr_image.h"
#include "sony2fuji/pixel_limits.h"
#include <optional>
#include <vector>

namespace sony2fuji::hdr {
HDRSourceInfo probeHEIF(const void* data,size_t size);
DecodedImage decodeHEIF(const void* data,size_t size,uint32_t longEdge);
HDRRowSource openHEIFRows(std::shared_ptr<std::vector<uint8_t>> bytes,
    std::function<void()> onFinish = {});
std::vector<uint8_t> heifExif(const void* data,size_t size);

struct DecodedSDRImage {
    uint32_t width = 0;
    uint32_t height = 0;
    uint8_t bitsPerComponent = 8;
    std::vector<uint8_t> pixels;
};

struct SDRHEIFLimits {
    uint64_t maxPixels = kMaxSourcePixels;
    // 设了以后，高位深图片超过这个像素数或内存不够出 16 位时，改出 8 位而不拒绝。
    std::optional<uint64_t> reduceDepthAbove;
};

DecodedSDRImage decodeSDRHEIFBytes(const void* data, size_t size);
// 默认拒绝带增益图的文件。传入 gainMap 时解码其中的 SDR 主图并报告是否带增益图；PQ/HLG 仍然拒绝。
DecodedSDRImage decodeSDRHEIFFile(const char* path, bool* gainMap = nullptr, const SDRHEIFLimits& limits = {});
// 解码自带缩略图里长边不小于 longEdge 的最小一张，没有合适的才解码主图；8 位，不缩放。
// 带增益图的文件给出其中的 SDR 画面。
DecodedSDRImage decodeSDRHEIFThumbnail(const char* path, uint32_t longEdge, const SDRHEIFLimits& limits = {});
// 只做解码前的检查；返回应用方向后的尺寸和源位深，不含像素。
DecodedSDRImage inspectSDRHEIFFile(const char* path, const SDRHEIFLimits& limits = {});
}
