#pragma once

#include "codecs/raster/icc_profiles.h"
#include "base/pixel_buffer.h"

#include <cstdint>

namespace sony2fuji {

struct JpegSizeEstimateConfig {
    uint32_t nativeWidth = 0;
    uint32_t nativeHeight = 0;
    uint32_t longEdge = 0;
    uint32_t jpegQuality = 95;
    ExportColorSpace colorSpace = ExportColorSpace::sRGB;
    bool isHdrJpeg = false;
};

struct JpegSizeEstimateResult {
    uint32_t outputWidth = 0;
    uint32_t outputHeight = 0;
    bool usedImageSample = false;
    uint64_t estimatedBytes = 0;
    uint64_t minBytes = 0;
    uint64_t maxBytes = 0;
};

// Computes post-LimitLongEdge output dimensions matching render_params.cpp (no upscaling).
bool computeJpegExportDimensions(
    uint32_t nativeWidth,
    uint32_t nativeHeight,
    uint32_t longEdge,
    uint32_t& outWidth,
    uint32_t& outHeight
) noexcept;

// Stateless, thread-safe JPEG export file size estimator.
// previewBuffer may be nullptr; when non-null, validates buffer geometry/format and falls back
// cleanly to the deterministic dimension/quality model if aspect ratio diverges > 5%.
RenderStatus estimateJpegFileSize(
    const PixelBufferView* previewBuffer,
    const JpegSizeEstimateConfig& config,
    JpegSizeEstimateResult& outResult
);

} // namespace sony2fuji
