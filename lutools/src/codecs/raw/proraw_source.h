#pragma once

#include "codecs/hdr/hdr_row_source.h"
#include "codecs/hdr/hdr_image.h"
#include <memory>

namespace sony2fuji::hdr {
constexpr uint64_t portableProRAWRevision = 2;
constexpr uint64_t proRAWStageBytes(uint64_t pixels) { return pixels * 88 + (128ull << 20); }
HDRSourceInfo probeProRAW(const char* path);
DecodedImage decodeProRAW(const char* path, const HDRDecodeOptions& options,
    const std::filesystem::path& temporaryRoot);
HDRRowSource openProRAW(const char* path, const std::filesystem::path& temporaryRoot, const uint8_t precomputedSha256[32]);
}
