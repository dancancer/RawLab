#pragma once
#include "codecs/hdr/hdr_image.h"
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

DecodedSDRImage decodeSDRHEIFBytes(const void* data, size_t size);
// 默认拒绝带增益图的文件。传入 gainMap 时解码其中的 SDR 主图并报告是否带增益图；PQ/HLG 仍然拒绝。
DecodedSDRImage decodeSDRHEIFFile(const char* path, bool* gainMap = nullptr);
}
