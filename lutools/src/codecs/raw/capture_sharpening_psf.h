#pragma once

#include "base/luma_noise_model.h"
#include "codecs/raw/capture_sharpening.h"
#include "sony2fuji/raw_processor.h"
#include <cstdint>

namespace sony2fuji {

struct CaptureSharpeningExifHint {
    float aperture = 0.0f;
    float pixelPitchUm = 0.0f;
    bool isXTrans = false;
};

struct CaptureSharpeningPsfEstimate {
    float sigma = 0.80f;
    float diffractionSigma = 0.0f;
    float imageSigma = 0.0f;
    float pixelPitchUm = 0.0f;
    float aperture = 0.0f;
    int sharpTiles = 0;
    CaptureSharpeningAutoSource source = CaptureSharpeningAutoSource::FallbackBaseline;
};

void mapCaptureSharpeningThreshold(
    CaptureSharpeningThresholdMode mode,
    float threshold,
    float& outLow,
    float& outHigh) noexcept;

CaptureSharpeningPsfEstimate estimateCaptureSharpeningPsf(
    const uint16_t (*image)[4],
    int width,
    int height,
    const float cameraToRgb[3][4],
    const CaptureClipMask* clip,
    const noise_model::LumaNoiseFit& noise,
    const CaptureSharpeningExifHint& exif);

CaptureSharpeningParams resolveCaptureSharpeningParams(
    const CaptureSharpeningConfig& cfg,
    const CaptureSharpeningPsfEstimate* autoEstimate) noexcept;

inline uint64_t estimateCaptureSharpeningWorkBytes(int width, int height, const CaptureSharpeningConfig& cfg) noexcept {
    if (width <= 0 || height <= 0) return 0u;
    const uint64_t clipMaskBytes = ((uint64_t(width) + 7u) / 8u) * uint64_t(height);
    CaptureSharpeningConfig worstCfg = cfg;
    if (worstCfg.radiusMode == CaptureSharpeningRadiusMode::Auto) {
        worstCfg.radiusMode = CaptureSharpeningRadiusMode::Manual;
        worstCfg.radius = 1.50f;
    }
    const CaptureSharpeningParams p = resolveCaptureSharpeningParams(worstCfg, nullptr);
    const float maxSigma = p.sigma + (p.cornerBoost > 0.0f ? p.cornerBoost : 0.0f);
    const uint64_t psfRadius = static_cast<uint64_t>(maxSigma > 0.34f ? int(3.0f * maxSigma + 0.999f) : 1);
    uint64_t halo = 32u;
    if (2u * uint64_t(p.iterations) * psfRadius > halo) halo = 2u * uint64_t(p.iterations) * psfRadius;
    if (uint64_t(p.clipGuardRadius) + 8u > halo) halo = uint64_t(p.clipGuardRadius) + 8u;
    const uint64_t bpp = p.cornerBoost > 1e-4f ? 28u : 20u;
    const int fit = int((40.0 * 1024.0 * 1024.0) / (double(bpp) * double(width))) - int(2u * halo);
    const uint64_t bandRows = uint64_t(fit < 64 ? 64 : (fit > 256 ? 256 : fit));
    const uint64_t totalRows = (bandRows + 2u * halo) < uint64_t(height) ? (bandRows + 2u * halo) : uint64_t(height);
    return clipMaskBytes + totalRows * uint64_t(width) * bpp + halo * uint64_t(width) * 4u +
           (totalRows + 6u) * uint64_t(width) * 4u;
}

}
