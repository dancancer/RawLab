#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/raw_processor.h"
#include "base/luma_noise_model.h"
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sony2fuji {

struct CaptureSharpeningParams {
    float sigma = 0.8f;
    int iterations = 3;
    float maskLow = 2, maskHigh = 4;
    float rangeTolerance = 0;
    int clipGuardRadius = 3;
    int bandRows = 0;
    float cornerBoost = 0.0f;
    bool useSimd = true;
};

struct CaptureSharpeningStats {
    bool applied = false;
    float aY = 0, bY = 0;
    int noiseTiles = 0;
    bool constantNoiseFallback = false;
    double meanMask = 0;
    int bands = 0;
    size_t clippedPixels = 0;
};

struct CaptureClipMask {
    int width = 0, height = 0;
    size_t rowBytes = 0;
    std::vector<uint8_t> bits;

    void reset(int w, int h) {
        width = w;
        height = h;
        rowBytes = (size_t(w) + 7) / 8;
        bits.assign(rowBytes * size_t(h), 0);
    }
    bool test(int x, int y) const { return (bits[size_t(y) * rowBytes + size_t(x >> 3)] >> (x & 7)) & 1u; }
    void set(int x, int y) { bits[size_t(y) * rowBytes + size_t(x >> 3)] |= uint8_t(1u << (x & 7)); }
};

noise_model::LumaNoiseFit estimateCaptureSharpeningNoise(
    const uint16_t (*image)[4],
    int width,
    int height,
    const float cameraToRgb[3][4]);

noise_model::LumaNoiseFit estimateCaptureSharpeningNoisePacked(
    const uint16_t* packedRgb3,
    int width,
    int height,
    const float cameraToRgb[3][4]);

const uint16_t* tryPackCaptureFallback(const uint16_t (*image)[4], int width, int height,
                                       std::vector<uint16_t>& out) noexcept;

ErrorCode applyCaptureSharpening(uint16_t (*image)[4], int width, int height, int channels,
                                 const float cameraToRgb[3][4], const CaptureClipMask* clip,
                                 const CaptureSharpeningParams& params, CaptureSharpeningStats* stats = nullptr,
                                 const noise_model::LumaNoiseFit* precomputedNoise = nullptr,
                                 CaptureSharpeningGpuFn gpuFn = nullptr,
                                 void* gpuContext = nullptr,
                                 bool forceGpu = false,
                                 const uint16_t* cleanPackedRgb3 = nullptr);

ErrorCode renderCaptureSharpeningMaskPreview(
    const uint16_t (*image)[4],
    int width,
    int height,
    int channels,
    const float cameraToRgb[3][4],
    const CaptureClipMask* clip,
    const CaptureSharpeningParams& params,
    const noise_model::LumaNoiseFit* precomputedNoise,
    int roiX,
    int roiY,
    int roiW,
    int roiH,
    uint8_t* outRgba8);

ErrorCode renderCaptureSharpeningMaskPreviewPacked(
    const uint16_t* packedRgb3,
    int width,
    int height,
    int channels,
    const float cameraToRgb[3][4],
    const CaptureClipMask* clip,
    const CaptureSharpeningParams& params,
    const noise_model::LumaNoiseFit* precomputedNoise,
    int roiX,
    int roiY,
    int roiW,
    int roiH,
    uint8_t* outRgba8);

}
