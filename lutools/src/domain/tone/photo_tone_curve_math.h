#pragma once

#include "domain/tone/photo_tone_curve.h"

#include <cstddef>
#include <cstdint>

namespace sony2fuji {

struct ToneCurveGpuParameters {
    uint32_t count = 0;
    float ranges[32][4]{};
    float tangents[32][4]{};
};

struct ToneCurveParametricGpuParameters {
    uint32_t active = 0;
    float amps[4]{};
    float splits[4]{0.25f, 0.50f, 0.75f, 0.0f};
};

inline ToneCurveGpuParameters toneCurveGpuParameters(const ToneCurve& curve) {
    ToneCurveGpuParameters result;
    if (!curve.active()) return result;
    result.count = curve.count();
    for (uint32_t i = 0; i < result.count; ++i) {
        const auto& s = curve.segment(i);
        result.ranges[i][0] = static_cast<float>(s.x0); result.ranges[i][1] = static_cast<float>(s.x1);
        result.ranges[i][2] = static_cast<float>(s.y0); result.ranges[i][3] = static_cast<float>(s.y1);
        result.tangents[i][0] = static_cast<float>(s.tangent0); result.tangents[i][1] = static_cast<float>(s.tangent1);
    }
    return result;
}

inline ToneCurveParametricGpuParameters toneCurveParametricGpuParameters(
    const ToneCurveParametricConfig& config
) {
    ToneCurveParametricGpuParameters result;
    if (!config.valid() || !config.active()) return result;
    const ToneCurveParametric parametric(config);
    if (!parametric.active()) return result;
    result.active = 1u;
    const auto& amps = parametric.amplitudes();
    const auto& splits = parametric.splits();
    for (size_t i = 0; i < 4; ++i) result.amps[i] = static_cast<float>(amps[i]);
    for (size_t i = 0; i < 3; ++i) result.splits[i] = static_cast<float>(splits[i]);
    return result;
}

#define RAWLAB_TONE_CURVE_LUMINOSITY_BODY \
TCV_FN float tcLuminosityLinearYWithLuma(TCV_RGB pL, float yr, float yb) { \
    return pL.g + yr * (pL.r - pL.g) + yb * (pL.b - pL.g); \
} \
TCV_FN float tcLuminosityLinearY(TCV_RGB pL) { \
    return tcLuminosityLinearYWithLuma(pL, 0.2126, 0.0722); \
} \
TCV_FN TCV_RGB tcLuminosityFinish(TCV_RGB pL, float Y, float uPrime, float Y0) { \
    float Yp = TCV_SRGB_TO_LINEAR(uPrime); \
    if (Yp <= 0.0) return TCV_RGB3(0.0, 0.0, 0.0); \
    if (Yp >= 1.0) return TCV_RGB3(1.0, 1.0, 1.0); \
    if (Y <= 1e-7) return TCV_RGB3(uPrime, uPrime, uPrime); \
    float s = TCV_MAX(0.0, Yp - Y0) / Y; \
    TCV_RGB delta = TCV_RGB3((pL.r - Y) * s, (pL.g - Y) * s, (pL.b - Y) * s); \
    float t = 1.0; \
    if (delta.r > 0.0) t = TCV_MIN(t, (1.0 - Yp) / delta.r); \
    else if (delta.r < 0.0) t = TCV_MIN(t, -Yp / delta.r); \
    if (delta.g > 0.0) t = TCV_MIN(t, (1.0 - Yp) / delta.g); \
    else if (delta.g < 0.0) t = TCV_MIN(t, -Yp / delta.g); \
    if (delta.b > 0.0) t = TCV_MIN(t, (1.0 - Yp) / delta.b); \
    else if (delta.b < 0.0) t = TCV_MIN(t, -Yp / delta.b); \
    TCV_RGB outL = TCV_RGB3( \
        TCV_CLAMP01(Yp + delta.r * t), \
        TCV_CLAMP01(Yp + delta.g * t), \
        TCV_CLAMP01(Yp + delta.b * t)); \
    return TCV_RGB3(TCV_LINEAR_TO_SRGB(outL.r), TCV_LINEAR_TO_SRGB(outL.g), TCV_LINEAR_TO_SRGB(outL.b)); \
}

} // namespace sony2fuji
