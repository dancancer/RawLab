#pragma once

#include "base/geometry_types.h"
#include "base/hdr_sdr_bridge.h"
#include "base/hdr_types.h"
#include "base/pinned_source_file.h"
#include "base/pixel_buffer.h"
#include "codecs/hdr/hdr_jpeg.h"
#include "codecs/hdr/hdr_row_source.h"
#include "platform/host_memory_budget.h"

#include <cstdint>
#include <vector>

namespace sony2fuji::hdr {

struct DecodedImage {
    HDRImagePair pixels;
    HDRSourceInfo info{};
};

HDRSourceInfo probeFile(const char* path);
DecodedImage decodeFile(const char* path, const HDRDecodeOptions& options);
DecodedImage decodeFileROI(const char* path, const RoiSubRect& rect);
void exportJPEG(const HDRImagePair& image, const HDRExportConfig& config, const char* path);
void exportJPEGPlanes(uint32_t width, uint32_t height, const JPEGPlaneProducer& produce,
    const HDRExportConfig& config, const char* path);
bool heifExportAvailable();
void exportHEIF(const HDRImagePair& image, const HDRExportConfig& config, const char* path);
void exportHEIFPlanes(uint32_t width, uint32_t height, const JPEGPlaneProducer& produce,
    const HDRExportConfig& config, const char* path);
void exportSDR(const HDRImagePair& image, const HDRSdrExportConfig& config, const char* path);
void exportSDRPlane(ImageData sdr, const HDRSdrExportConfig& config, const char* path);
struct StreamSourcePin {
    void* impl = nullptr;
    uint8_t digest[32]{};
    StreamSourcePin() = default;
    StreamSourcePin(const StreamSourcePin&) = delete;
    StreamSourcePin& operator=(const StreamSourcePin&) = delete;
    ~StreamSourcePin();
};
void validateStreamSource(const HDRExportConfig& config, uint32_t width, uint32_t height,
    const char* path, StreamSourcePin& pin);
JPEGTransformBase makeStreamBaseTransform(const HDRExportConfig& config, uint32_t width, uint32_t height,
    const char* path, const StreamSourcePin& pin);
void publishStreamJPEG(std::vector<uint8_t> data, uint32_t width, uint32_t height,
    const HDRExportConfig& config, bool hdr, const char* path, const StreamSourcePin& pin,
    bool baseMetadataApplied = false);
HDRRowSource openRasterRows(const char* path, const uint8_t expectedSHA[32], StreamSourcePin& pin, uint64_t& decodeRevision);

#if defined(__APPLE__)
inline constexpr uint64_t appleProRAWRevision = 1;
HDRSourceInfo probeAppleProRAW(const char* path);
HDRSourceInfo probeFileOrAppleProRAW(const char* path);
HDRRowSource openAppleProRAWRows(const char* path, const uint8_t expectedSHA[32], StreamSourcePin& pin, uint64_t& decodeRevision);
void freezeStreamSourceFile(const char* path, StreamSourcePin& pin);
void verifyStreamSource(const StreamSourcePin& pin);
void publishTiledHEIF(const HDRStreamFiles& image, const HDRExportConfig& config,
    const char* path, const StreamSourcePin& pin);
#endif

using sony2fuji::sourceHashPassCount;
using sony2fuji::resetSourceHashPassCount;

using sony2fuji::sourceReadTestHook;

}
