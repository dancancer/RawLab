#pragma once

#include "codecs/hdr/hdr_jpeg.h"
#include "codecs/hdr/hdr_row_source.h"
#include "domain/hdr/hdr_rendering_types.h"

#include <filesystem>
#include <functional>

namespace sony2fuji::hdr {

HDRStreamFiles renderStreamFiles(const HDRRowSource& source, const HDRRenderOptions& options,
    bool includeHDR, const std::filesystem::path& temporaryRoot);
uint64_t streamScratchBytes(uint32_t width, uint32_t height, const HDRRenderOptions& options, bool hdr);
HDRStreamResult encodeStream(const HDRRowSource& source, const HDRRenderOptions& options,
    bool hdr, uint32_t quality, uint32_t baseColor, const std::filesystem::path& temporaryRoot,
    const std::function<JPEGTransformBase(uint32_t width, uint32_t height)>& makeTransformBase = {});

} // namespace sony2fuji::hdr
