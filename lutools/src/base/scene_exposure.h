#pragma once

#include "sony2fuji/color_converter.h"
#include <cmath>

namespace sony2fuji {

inline float sceneExposureEV(float cameraBaselineEV) {
    const float metadata = std::isfinite(cameraBaselineEV) && std::abs(cameraBaselineEV)<=8 ? cameraBaselineEV : 0;
    return .7f + metadata;
}

inline float neutralDisplayLinear(float linear) {
    if (linear <= 0) return 0;
    constexpr float gray = .1845f;
    const float shoulder = (1 - gray) / gray * std::pow(gray / linear, 1.5f);
    return 1 / (1 + shoulder);
}

inline float neutralDisplay(float linear) {
    return GammaConverter::applySRGBGamma(neutralDisplayLinear(linear));
}

}
