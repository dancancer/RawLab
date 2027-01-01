#pragma once

#include "domain/color/photo_gamut.h"
#include "sony2fuji/common.h"
#include <cstddef>

namespace sony2fuji::photo_color_hwy {

void applyNeutralDisplay(
    const RGB* src,
    RGB* dst,
    size_t count,
    bool sceneGamutCompress = false,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept;

void applySrgbEncode(const RGB* src, RGB* dst, size_t count) noexcept;

void applySrgbDecode(const RGB* src, RGB* dst, size_t count) noexcept;

void applyMatrixAndLogEncode(
    const RGB* src,
    RGB* dst,
    size_t count,
    const float matrix[9],
    bool isFLog
) noexcept;

void applyLogDecodeAndNeutralDisplay(
    RGB* pixels,
    size_t count,
    bool isFLog,
    bool sceneGamutCompress = false,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept;

void lerpRgb(const RGB* base, const RGB* work, RGB* dst, size_t count, float strength) noexcept;

void applyContrastSaturation(
    RGB* pixels,
    size_t count,
    float contrast,
    float saturation,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept;

void applyDisplayV5ExposureWb(
    const RGB* src,
    RGB* dst,
    size_t count,
    const float proPhotoMatrix[9],
    const float* unESqrtLut,
    const float* reESqrtLut,
    float invXiMax
) noexcept;

}
