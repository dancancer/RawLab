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

}
