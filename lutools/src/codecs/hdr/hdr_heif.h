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
    std::vector<uint8_t> pixels;
};

// Decodes a single opaque, non-gain-map HEIF into oriented display-sRGB RGBA8.
// HDR gain-map containers are rejected instead of silently downgrading to the
// SDR base image.
DecodedSDRImage decodeSDRHEIFBytes(const void* data, size_t size);
DecodedSDRImage decodeSDRHEIFFile(const char* path);
}
