#pragma once

#include "base/hdr_sdr_bridge.h"
#include "domain/hdr/hdr_rendering_types.h"
#include "sony2fuji/gpu/lut_gpu.h"

#include <utility>

namespace sony2fuji {

HDRImagePair renderHDRPair(const HDRImagePair& source, const HDRRenderOptions& options);
HDRImagePair renderHDRPair(const HDRImagePair& source, const HDRRenderOptions& options, GpuMode gpuMode);
HDRImagePair renderHDRPair(HDRImagePair&& source, const HDRRenderOptions& options);
HDRImagePair renderHDRPair(HDRImagePair&& source, const HDRRenderOptions& options, GpuMode gpuMode);

ImageData renderHDRPlane(const HDRImagePair& source, const HDRRenderOptions& options, bool hdr,
    GpuMode gpuMode, float* outContentPeak = nullptr, bool* outRan = nullptr, bool* outInertLater = nullptr);

HDRRoiSourceBounds computeHDRRoiSourceBounds(uint32_t fullSourceWidth, uint32_t fullSourceHeight,
    const HDRRenderOptions& options, const HDRRoiSpec& roi);

HDRImagePair renderHDRPairROI(const HDRImagePair& source, const HDRRenderOptions& options,
    const HDRRoiSpec& roi, HDRRoiSourceBounds* outBounds = nullptr);

ImageData extractHDRPlaneForROI(const ImageData& src, uint32_t fullWidth, uint32_t fullHeight,
    const RoiSubRect& rect, uint32_t offsetX = 0, uint32_t offsetY = 0, bool isPreCropped = false);

HDRImagePair renderHDRSubRectROI(ImageData subHdr, ImageData subSdr,
    uint32_t fullSourceWidth, uint32_t fullSourceHeight,
    float sourceHeadroom, uint64_t decodeRevision, HDRQuality sourceQuality,
    const HDRRenderOptions& options, const HDRRoiSpec& roi,
    const HDRRoiSourceBounds& bounds,
    const ImageData* veilSourceHdr = nullptr, const ImageData* veilSourceSdr = nullptr);

ImageData renderHDRHslProbe(ImageData image, const HDRRenderOptions& options);

bool editHDRPixels(ImageData& image, const HDRRenderOptions& options, bool hdr, float* contentMax = nullptr);
RGB sampleHDRResize(int x, int y, int width, int height, int outputWidth, int outputHeight,
    const GeometryPixelReader& read);

}
