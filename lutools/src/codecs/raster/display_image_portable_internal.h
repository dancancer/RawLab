#pragma once

#include "codecs/raster/display_image.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sony2fuji::portable_raster {

constexpr size_t kMetadataChunkLimit = 16u * 1024u * 1024u;

#if defined(__ANDROID__)
constexpr bool kMobileRasterHost = true;
#else
constexpr bool kMobileRasterHost = false;
#endif
constexpr uint64_t kMaxDisplayPixels = sony2fuji::displayImagePixelLimit(kMobileRasterHost);

enum class CicpColorSpace {
    None,
    Srgb,
    DisplayP3,
    Rec709,
};

struct PortableDecodeResult {
    OwnedPixelBuffer buffer;
    uint32_t orientedSourceWidth = 0;
    uint32_t orientedSourceHeight = 0;
};

void incrementDisplayImageDecodeCount() noexcept;

void previewTargetSize(uint32_t orientedWidth,
                       uint32_t orientedHeight,
                       uint32_t edge,
                       uint32_t& outWidth,
                       uint32_t& outHeight) noexcept;

bool equalBytes(const uint8_t* data, size_t size, const char* value, size_t length) noexcept;
bool containsInsensitive(const uint8_t* data, size_t size, const char* needle) noexcept;
bool hasGainMapXmpMarker(const uint8_t* data, size_t size) noexcept;

RenderStatus parseExifOrientation(const uint8_t* data, size_t size, uint32_t& outOrientation, bool& outSpecified) noexcept;
RenderStatus parseExifMetadata(const uint8_t* data, size_t size, uint32_t& outOrientation,
                               bool& outOrientationSpecified, std::vector<uint8_t>& outFallbackIcc) noexcept;
RenderStatus validateIccProfileStatus(const uint8_t* iccData, size_t iccSize) noexcept;
RenderStatus convertRgba8ToSrgbStatus(uint8_t* pixels, uint32_t width, uint32_t height,
                                      size_t strideBytes, const uint8_t* iccData, size_t iccSize) noexcept;
RenderStatus convertRgba16ToSrgbStatus(uint16_t* pixels, size_t pixelCount,
                                       const uint8_t* iccData, size_t iccSize) noexcept;
std::vector<uint8_t> buildCicpIccProfile(CicpColorSpace space);

RenderStatus allocatePixelBuffer(uint32_t width, uint32_t height, PixelBufferFormat format,
                                 OwnedPixelBuffer& out) noexcept;
RenderStatus orientRgba8(const uint8_t* src, uint32_t width, uint32_t height,
                         uint32_t orientation, OwnedPixelBuffer& out) noexcept;
RenderStatus orientRgba16(const uint16_t* src, uint32_t width, uint32_t height,
                          uint32_t orientation, OwnedPixelBuffer& out) noexcept;
RenderStatus downsampleRgba8(const OwnedPixelBuffer& src, uint32_t dstWidth, uint32_t dstHeight,
                             OwnedPixelBuffer& out) noexcept;

// gainMap 为空时拒绝带增益图的 JPEG/HEIF；非空时解码 SDR 主图，并报告是否带增益图。
RenderStatus decodeJpegPortable(const char* path, bool isPreview, uint32_t previewEdge,
                                PortableDecodeResult& out, bool* gainMap);
RenderStatus decodePngPortable(const char* path, bool isPreview, uint32_t previewEdge,
                               PortableDecodeResult& out);
RenderStatus decodeTiffPortable(const char* path, bool isPreview, uint32_t previewEdge,
                                PortableDecodeResult& out);
RenderStatus decodeHeifPortable(const char* path, bool isPreview, uint32_t previewEdge,
                                PortableDecodeResult& out, bool* gainMap);

}
