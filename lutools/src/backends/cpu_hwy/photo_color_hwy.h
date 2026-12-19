#pragma once

#include "domain/color/photo_gamut.h"
#include "sony2fuji/common.h"
#include <cstddef>

namespace sony2fuji::photo_color_hwy {

// Neutral log-logistic display curve + sRGB gamma encode (`neutralDisplay` in photo_rendering.h).
// When `sceneGamutCompress` is true (ProcessingVersion::FrontEndV4), applies ADR-2026-12-11 D-2 #1
// scene-side gamut compression before the per-channel display curve, parameterized by TargetGamut.
void applyNeutralDisplay(
    const RGB* src,
    RGB* dst,
    size_t count,
    bool sceneGamutCompress = false,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept;

// Display sRGB gamma encode (`GammaConverter::applySRGBGamma`).
void applySrgbEncode(const RGB* src, RGB* dst, size_t count) noexcept;

// Display sRGB gamma decode (`GammaConverter::removeSRGBGamma`).
void applySrgbDecode(const RGB* src, RGB* dst, size_t count) noexcept;

// 3x3 linear matrix multiply followed by F-Log2 or F-Log encoding (clamped [0, 1]).
void applyMatrixAndLogEncode(
    const RGB* src,
    RGB* dst,
    size_t count,
    const float matrix[9],
    bool isFLog
) noexcept;

// F-Log or F-Log2 decode followed by `neutralDisplay` (for explicit Log output LUTs).
void applyLogDecodeAndNeutralDisplay(
    RGB* pixels,
    size_t count,
    bool isFLog,
    bool sceneGamutCompress = false,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept;

// Linear blend `dst = base + (work - base) * strength`. `dst` may alias `base` or `work`.
void lerpRgb(const RGB* base, const RGB* work, RGB* dst, size_t count, float strength) noexcept;

// In-place contrast and saturation (`applyContrastSaturation` in photo_pipeline_stages.cpp).
void applyContrastSaturation(
    RGB* pixels,
    size_t count,
    float contrast,
    float saturation,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept;

} // namespace sony2fuji::photo_color_hwy
