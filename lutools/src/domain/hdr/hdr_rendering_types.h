#pragma once

#include "base/hdr_types.h"
#include "domain/color/photo_color.h"
#include "domain/color/photo_color_grading.h"
#include "domain/effects/photo_effects.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/hdr/hdr_detail.h"
#include "domain/recipe/render_params.h"
#include "domain/tone/photo_tone_curve.h"
#include "sony2fuji/common.h"

#include <array>
#include <cstdint>
#include <memory>

namespace sony2fuji {

class HDRLook;

struct HDRToneOptions {
    float blackPoint = 0, whitePoint = 0, curveStrength = 0;
    ToneCurveConfig curve{};
    std::array<ToneCurveConfig, 3> channels{};
    bool applyToLuminosity = false;
    ToneCurveParametricConfig parametric{};
};

struct HDRColorOptions {
    float vibrance = 0;
    HslOptions hsl;
    ColorGradingOptions grading;
};

struct HDRRenditionOptions {
    float peakLimitEV = 0;
    float sdrExposureEV = 0;
    float sdrContrast = 0;
    float sdrSaturation = 0;
};

struct HDRRenderOptions {
    uint32_t processingVersion = 1;
    float exposureEV = 0;
    float temperature = 6500;
    float tint = 0;
    float contrast = 0;
    float highlights = 0;
    float shadows = 0;
    float saturation = 0;
    GeometryOptions geometry;
    HDRQuality intent = HDRQuality::Final;
    uint32_t longEdge = 0;
    HDRToneOptions tone;
    HDRColorOptions color;
    HDRRenditionOptions rendition;
    PhotoEffectsOptions effects;
    HDRDetailOptions detail;
    std::shared_ptr<const HDRLook> look;
    float lookStrength = 0;
    OutputSharpening outputSharpening = OutputSharpening::Off;

    bool hasPhotoEffects() const { return processingVersion >= kHdrProcessingEffectsVersion && effects.active(); }
    bool hasDetail() const { return processingVersion >= kHdrProcessingDetailVersion && detail.active(); }
};

struct HDRRoiSpec {
    double normX0 = 0.0;
    double normY0 = 0.0;
    double normX1 = 1.0;
    double normY1 = 1.0;
    uint32_t maxOutputLongEdge = 0;
    float baseContentHeadroom = 0.0f;
    uint32_t sourceOffsetX = 0;
    uint32_t sourceOffsetY = 0;
    uint32_t fullSourceWidth = 0;
    uint32_t fullSourceHeight = 0;
};

struct HDRRoiSourceBounds {
    RoiSubRect sourceRect;
    OutputRoiPlan plan;
    int detailHalo = 0;
    int paddedOx0 = 0;
    int paddedOy0 = 0;
    int paddedOx1 = 0;
    int paddedOy1 = 0;
    int fullScaledWidth = 0;
    int fullScaledHeight = 0;
    int paddedOutWidth = 0;
    int paddedOutHeight = 0;
    int cropLeft = 0;
    int cropTop = 0;
};

void validateHDRRenderOptions(const HDRRenderOptions& options);
HslColor analyzeHDRColor(const RGB& pixel);

} // namespace sony2fuji
