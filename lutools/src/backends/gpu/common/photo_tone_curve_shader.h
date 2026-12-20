#pragma once

#include "domain/tone/photo_tone_curve_math.h"

#include <string>

namespace sony2fuji {

#define RAWLAB_TC_SHADER_STR(...) #__VA_ARGS__
#define RAWLAB_TC_SHADER_TEXT(body) RAWLAB_TC_SHADER_STR(body)

// 三个 shader 后端共用同一个归一化 Hermite、参数化平滑阶梯与亮度模式色域保护公式。
inline const std::string kToneCurveShader = R"shader(
float pchipSegment(float x, float x0, float x1, float y0, float y1, float m0, float m1) {
    float t = clamp((x - x0) / (x1 - x0), 0.0, 1.0), u = 1.0 - t;
    float y = (1.0 + 2.0 * t) * u * u * y0 + t * u * u * m0
        + t * t * (3.0 - 2.0 * t) * y1 - t * t * u * m1;
    return clamp(y, y0, y1);
}
float tcBump(float x, float left, float center, float right) {
    if (x <= left || x >= right) return 0.0;
    float t = x < center ? (x - left) / (center - left) : (right - x) / (right - center);
    return t * t * (3.0 - 2.0 * t);
}
float tcParametric(float x, float a0, float a1, float a2, float a3, float s0, float s1, float s2) {
    x = clamp(x, 0.0, 1.0);
    float dx = a0 * tcBump(x, 0.0, 0.5 * s0, s1)
             + a1 * tcBump(x, 0.0, 0.5 * (s0 + s1), s2)
             + a2 * tcBump(x, s0, 0.5 * (s1 + s2), 1.0)
             + a3 * tcBump(x, s1, 0.5 * (s2 + 1.0), 1.0);
    return clamp(x + dx, 0.0, 1.0);
}
float tcSrgbToLinear(float v) {
    return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
}
float tcLinearToSrgb(float v) {
    return v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1.0 / 2.4) - 0.055;
}
)shader";

inline std::string toneCurveShader(const char* vectorType) {
    return kToneCurveShader + std::string("\n#define TCV_FN\n#define TCV_RGB ") + vectorType + R"shader(
#define TCV_RGB3(r, g, b) TCV_RGB((r), (g), (b))
#define TCV_MAX(a, b) max((a), (b))
#define TCV_MIN(a, b) min((a), (b))
#define TCV_CLAMP01(x) clamp((x), 0.0, 1.0)
#define TCV_SRGB_TO_LINEAR(x) tcSrgbToLinear((x))
#define TCV_LINEAR_TO_SRGB(x) tcLinearToSrgb((x))
)shader" + RAWLAB_TC_SHADER_TEXT(RAWLAB_TONE_CURVE_LUMINOSITY_BODY) + R"shader(
#undef TCV_FN
#undef TCV_RGB
#undef TCV_RGB3
#undef TCV_MAX
#undef TCV_MIN
#undef TCV_CLAMP01
#undef TCV_SRGB_TO_LINEAR
#undef TCV_LINEAR_TO_SRGB
)shader";
}

#undef RAWLAB_TC_SHADER_TEXT
#undef RAWLAB_TC_SHADER_STR

} // namespace sony2fuji
