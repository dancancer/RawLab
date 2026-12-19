#pragma once

#include "base/hdr_sdr_bridge.h"
#include "domain/hdr/hdr_rendering_types.h"
#include "sony2fuji/gpu/lut_gpu.h"

#include <utility>

namespace sony2fuji {

// 来源为已定向、显示参考的扩展线性 sRGB。非法输入抛 invalid_argument，
// 数值溢出抛 overflow_error，分配失败保留 bad_alloc；来源始终不变。
HDRImagePair renderHDRPair(const HDRImagePair& source, const HDRRenderOptions& options);
HDRImagePair renderHDRPair(const HDRImagePair& source, const HDRRenderOptions& options, GpuMode gpuMode);
// A uniquely owned source may transfer its two pixel vectors into the result.
// Callers that need the source after rendering must use the const& overload.
HDRImagePair renderHDRPair(HDRImagePair&& source, const HDRRenderOptions& options);
HDRImagePair renderHDRPair(HDRImagePair&& source, const HDRRenderOptions& options, GpuMode gpuMode);

// Renders a single plane (HDR or SDR) with the same CPU/GPU math as renderHDRPair.
// When hdr==false and source.sdr is empty with source.derivedSdr==true, derives SDR on demand from source.hdr.
ImageData renderHDRPlane(const HDRImagePair& source, const HDRRenderOptions& options, bool hdr,
    GpuMode gpuMode, float* outContentPeak = nullptr, bool* outRan = nullptr, bool* outInertLater = nullptr);

HDRRoiSourceBounds computeHDRRoiSourceBounds(uint32_t fullSourceWidth, uint32_t fullSourceHeight,
    const HDRRenderOptions& options, const HDRRoiSpec& roi);

HDRImagePair renderHDRPairROI(const HDRImagePair& source, const HDRRenderOptions& options,
    const HDRRoiSpec& roi, HDRRoiSourceBounds* outBounds = nullptr);

ImageData extractHDRPlaneForROI(const ImageData& src, uint32_t fullWidth, uint32_t fullHeight,
    const RoiSubRect& rect, uint32_t offsetX = 0, uint32_t offsetY = 0, bool isPreCropped = false);

// Shared entry when caller already extracted/resampled sub-rectangles covering bounds.sourceRect.
HDRImagePair renderHDRSubRectROI(ImageData subHdr, ImageData subSdr,
    uint32_t fullSourceWidth, uint32_t fullSourceHeight,
    float sourceHeadroom, uint64_t decodeRevision, HDRQuality sourceQuality,
    const HDRRenderOptions& options, const HDRRoiSpec& roi,
    const HDRRoiSourceBounds& bounds,
    const ImageData* veilSourceHdr = nullptr, const ImageData* veilSourceSdr = nullptr);

ImageData renderHDRHslProbe(ImageData image, const HDRRenderOptions& options);

// 供流式导出复用逐像素颜色算法；这里只处理一个行块，不声明 FINAL 图像来源。
bool editHDRPixels(ImageData& image, const HDRRenderOptions& options, bool hdr, float* contentMax = nullptr);
RGB sampleHDRResize(int x, int y, int width, int height, int outputWidth, int outputHeight,
    const GeometryPixelReader& read);

} // namespace sony2fuji
