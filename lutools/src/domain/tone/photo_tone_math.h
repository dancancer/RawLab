#pragma once

#include "sony2fuji/common.h"

#include <algorithm>
#include <cmath>

namespace sony2fuji {

#define RAWLAB_HIGHLIGHTS_SHADOWS_BODY \
RAWLAB_HS_FN float hsLuminance(RAWLAB_HS_RGB pixel) { \
    return 0.2126f * pixel.r + 0.7152f * pixel.g + 0.0722f * pixel.b; \
} \
RAWLAB_HS_FN float hsShadows(float value, float shadows) { \
    if (shadows == 0.0f) { \
        return value; \
    } \
    float t = RAWLAB_HS_CLAMP(shadows, -1.0f, 1.0f); \
    float gamma = t > 0.0f ? (1.0f - t * 0.5f) : (1.0f + (-t) * 0.5f); \
    return RAWLAB_HS_POW(RAWLAB_HS_CLAMP01(value), gamma); \
} \
RAWLAB_HS_FN float hsHighlights(float value, float highlights) { \
    if (highlights == 0.0f) { \
        return value; \
    } \
    float t = RAWLAB_HS_CLAMP(highlights, -1.0f, 1.0f); \
    float inv = 1.0f - RAWLAB_HS_CLAMP01(value); \
    float gamma = t > 0.0f ? (1.0f - t * 0.5f) : (1.0f + (-t) * 0.5f); \
    return 1.0f - RAWLAB_HS_POW(inv, gamma); \
} \
RAWLAB_HS_FN RAWLAB_HS_RGB hsApplyHighlightsShadows(RAWLAB_HS_RGB pixel, float highlights, float shadows) { \
    if (highlights == 0.0f && shadows == 0.0f) { \
        return pixel; \
    } \
    float luminance = hsLuminance(pixel); \
    float adjusted = hsHighlights(hsShadows(luminance, shadows), highlights); \
    if (luminance > 0.0f) { \
        float ratio = adjusted / luminance; \
        return RAWLAB_HS_RGB3(pixel.r * ratio, pixel.g * ratio, pixel.b * ratio); \
    } \
    return RAWLAB_HS_RGB3(adjusted, adjusted, adjusted); \
}

#define RAWLAB_HS_FN inline
#define RAWLAB_HS_RGB sony2fuji::RGB
#define RAWLAB_HS_RGB3(r, g, b) sony2fuji::RGB((r), (g), (b))
#define RAWLAB_HS_CLAMP(x, low, high) std::max((low), std::min((high), (x)))
#define RAWLAB_HS_CLAMP01(x) std::max(0.0f, std::min(1.0f, (x)))
#define RAWLAB_HS_POW(x, y) std::pow((x), (y))

namespace detail {
RAWLAB_HIGHLIGHTS_SHADOWS_BODY
} // namespace detail

#undef RAWLAB_HS_FN
#undef RAWLAB_HS_RGB
#undef RAWLAB_HS_RGB3
#undef RAWLAB_HS_CLAMP
#undef RAWLAB_HS_CLAMP01
#undef RAWLAB_HS_POW

} // namespace sony2fuji
