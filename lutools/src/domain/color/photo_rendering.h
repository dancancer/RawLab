#pragma once

#include "base/scene_exposure.h"
#include "domain/color/photo_gamut.h"
#include "sony2fuji/color_converter.h"
#include <algorithm>
#include <cmath>

namespace sony2fuji {

inline RGB neutralDisplayRgb(
    const RGB& linear,
    bool sceneGamutCompress,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept {
    if (sceneGamutCompress) {
        const RGB c = compressSceneGamut(linear, gamut);
        return RGB(neutralDisplay(c.r), neutralDisplay(c.g), neutralDisplay(c.b));
    }
    return RGB(neutralDisplay(linear.r), neutralDisplay(linear.g), neutralDisplay(linear.b));
}

inline RGB neutralDisplayFromLinearSrgb(
    const RGB& linearSrgb,
    bool sceneGamutCompress,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept {
    const RGB targetLinear = (gamut == TargetGamut::sRGB)
        ? linearSrgb
        : applyGamutMat3(linearSrgb, srgbToTargetMatrix(gamut));
    return neutralDisplayRgb(targetLinear, sceneGamutCompress, gamut);
}

} // namespace sony2fuji
