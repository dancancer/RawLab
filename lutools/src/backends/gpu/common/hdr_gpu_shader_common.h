#pragma once

#include <string>

namespace sony2fuji::hdr {

// Cross-dialect compute shader math library shared by Metal, HLSL (cs_5_0), and GLSL 310 es.
inline const std::string& hdrCommonMathShaderBody() {
    static const std::string body = std::string(R"shader(
#ifndef HDR_LOOP
#define HDR_LOOP
#endif

bool hdrIsFinite1(float x) {
    return (HDR_F2U(x) & 0x7f800000u) != 0x7f800000u;
}

bool hdrIsFinite3(HDR_F3 p) {
    return hdrIsFinite1(p.x) && hdrIsFinite1(p.y) && hdrIsFinite1(p.z);
}

float hdrLuminance(HDR_F3 p) {
    return 0.2126 * p.x + 0.7152 * p.y + 0.0722 * p.z;
}

float hdrSmooth(float t) {
    float c = clamp(t, 0.0, 1.0);
    return c * c * (3.0 - 2.0 * c);
}

float hdrSmoothRange(float x, float a, float b) {
    return hdrSmooth((x - a) / (b - a));
}

float hdrSrgbToLinear1(float x) {
    return x <= 0.04045 ? (x / 12.92) : pow((x + 0.055) / 1.055, 2.4);
}

float hdrLinearToSrgb1(float x) {
    return x <= 0.0031308 ? (12.92 * x) : (1.055 * pow(x, 1.0 / 2.4) - 0.055);
}

HDR_F3 hdrSrgbToLinear3(HDR_F3 p) {
    return HDR_F3_C(hdrSrgbToLinear1(p.x), hdrSrgbToLinear1(p.y), hdrSrgbToLinear1(p.z));
}

HDR_F3 hdrLinearToSrgb3(HDR_F3 p) {
    return HDR_F3_C(hdrLinearToSrgb1(p.x), hdrLinearToSrgb1(p.y), hdrLinearToSrgb1(p.z));
}

float hdrEvaluatePchipExact(uint baseOffset, uint segCount, float x HDR_CURVE_CTX_DECL) {
    if (segCount == 0u) return x;
    HDR_F4 first = HDR_CURVE_RANGES(baseOffset);
    if (x <= first.x) return first.z;
    HDR_F4 last = HDR_CURVE_RANGES(baseOffset + segCount - 1u);
    if (x >= last.y) return last.w;
    float outVal = x;
    HDR_LOOP
    for (uint i = 0u; i < 32u; ++i) {
        if (i >= segCount) break;
        HDR_F4 r = HDR_CURVE_RANGES(baseOffset + i);
        if (x <= r.y || i + 1u == segCount) {
            HDR_F4 tg = HDR_CURVE_TANGENTS(baseOffset + i);
            float h = max(r.y - r.x, 1e-12);
            float t = clamp((x - r.x) / h, 0.0, 1.0);
            float u = 1.0 - t;
            float res = (1.0 + 2.0 * t) * u * u * r.z + t * u * u * tg.x
                      + t * t * (3.0 - 2.0 * t) * r.w - t * t * u * tg.y;
            float yMin = min(r.z, r.w);
            float yMax = max(r.z, r.w);
            outVal = clamp(res, yMin, yMax);
            break;
        }
    }
    return outVal;
}

float hdrEvaluatePchip(uint baseOffset, uint segCount, float x HDR_CURVE_CTX_DECL) {
    if (segCount == 0u) return x;
    HDR_F4 first = HDR_CURVE_RANGES(baseOffset);
    if (x <= first.x) return first.z;
    HDR_F4 last = HDR_CURVE_RANGES(baseOffset + segCount - 1u);
    if (x >= last.y) return last.w;
    float span = last.y - first.x;
    bool degenerate = (span <= 0.0);
    int idx = 0;
    float frac = 0.0;
    float xLo = x;
    float xHi = x;
    if (!degenerate) {
        float scaled = (x - first.x) * (4096.0 / span);
        idx = clamp(int(scaled), 0, 4095);
        frac = scaled - float(idx);
        xLo = first.x + (float(idx) / 4096.0) * span;
        xHi = first.x + (float(idx + 1) / 4096.0) * span;
    }
    float lo = first.z;
    float hi = last.w;
    uint evalCount = degenerate ? 1u : 2u;
    HDR_LOOP
    for (uint s = 0u; s < evalCount; ++s) {
        bool needEval = degenerate || (s == 0u ? (idx != 0) : ((idx + 1) != 4096));
        if (needEval) {
            float sx = (s == 0u) ? xLo : xHi;
            float sv = hdrEvaluatePchipExact(baseOffset, segCount, sx HDR_CURVE_CTX_ARG);
            if (s == 0u) lo = sv;
            else hi = sv;
        }
    }
    return degenerate ? lo : (lo + (hi - lo) * frac);
}

float hdrSmoothstepBump(float x, float left, float center, float right) {
    if (x <= left || x >= right) return 0.0;
    float t = x < center
        ? (x - left) / (center - left)
        : (right - x) / (right - center);
    return t * t * (3.0 - 2.0 * t);
}

float hdrEvaluateParametricExact(float x, HDR_F4 amps, HDR_F4 splits) {
    float c = clamp(x, 0.0, 1.0);
    float s0 = splits.x;
    float s1 = splits.y;
    float s2 = splits.z;
    float dx = amps.x * hdrSmoothstepBump(c, 0.0, 0.5 * s0, s1)
             + amps.y * hdrSmoothstepBump(c, 0.0, 0.5 * (s0 + s1), s2)
             + amps.z * hdrSmoothstepBump(c, s0, 0.5 * (s1 + s2), 1.0)
             + amps.w * hdrSmoothstepBump(c, s1, 0.5 * (s2 + 1.0), 1.0);
    return clamp(c + dx, 0.0, 1.0);
}

float hdrEvaluateParametric(float x, HDR_F4 amps, HDR_F4 splits) {
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    float scaled = x * 4096.0;
    int idx = clamp(int(scaled), 0, 4095);
    float frac = scaled - float(idx);
    float lo = idx == 0 ? 0.0 : hdrEvaluateParametricExact(float(idx) / 4096.0, amps, splits);
    float hi = (idx + 1) == 4096 ? 1.0 : hdrEvaluateParametricExact(float(idx + 1) / 4096.0, amps, splits);
    return lo + (hi - lo) * frac;
}

HDR_F3 hdrApplySdrToneAndSat(HDR_F3 pixel, float contrast, float highlights, float shadows, float saturation) {
    if (contrast == 0.0 && highlights == 0.0 && shadows == 0.0 && saturation == 0.0) {
        return pixel;
    }
    HDR_F3 s = hdrLinearToSrgb3(pixel);
    if (shadows != 0.0 || highlights != 0.0) {
        float y = hdrLuminance(s);
        if (y > 0.0) {
            float target = clamp(y, 0.0, 1.0);
            if (shadows != 0.0) {
                target = pow(target, 1.0 - 0.005 * shadows);
            }
            if (highlights != 0.0) {
                target = 1.0 - pow(1.0 - target, 1.0 + 0.005 * highlights);
            }
            s = s * (target / y);
        }
    }
    if (contrast != 0.0) {
        float factor = 1.0 + contrast / 100.0;
        s = (s - 0.5) * factor + 0.5;
    }
    if (saturation != 0.0) {
        float gray = hdrLuminance(s);
        float factor = 1.0 + saturation / 100.0;
        s = HDR_F3_C(gray, gray, gray) + (s - HDR_F3_C(gray, gray, gray)) * factor;
    }
    return hdrSrgbToLinear3(s);
}

HDR_F3 hdrApplyHdrToneAndSat(HDR_F3 pixel, float contrast, float highlights, float shadows, float saturation) {
    if (contrast != 0.0 || highlights != 0.0 || shadows != 0.0) {
        float y = hdrLuminance(pixel);
        if (y > 0.0) {
            float yc = y;
            if (contrast != 0.0) {
                yc = 0.18 * exp2(log2(y / 0.18) * exp2(contrast / 100.0));
            }
            float ye = yc;
            if (highlights != 0.0 || shadows != 0.0) {
                float ly = log2(yc);
                float h = hdrSmoothRange(ly, -2.0, 1.0);
                float s = 1.0 - hdrSmoothRange(ly, -5.0, -1.0);
                ye = yc * exp2((highlights * h + shadows * s) / 50.0);
            }
            pixel = pixel * (ye / y);
        }
    }
    if (saturation != 0.0) {
        float y = hdrLuminance(pixel);
        float k = 1.0 + saturation / 100.0;
        pixel = HDR_F3_C(y, y, y) + (pixel - HDR_F3_C(y, y, y)) * k;
    }
    return pixel;
}

HDR_F3 hdrApplyToneV2(
    HDR_F3 pixel,
    float blackPoint,
    float whitePoint,
    HDR_U4 curveCounts,
    HDR_U4 curveFlags,
    HDR_F4 paramAmps,
    HDR_F4 paramSplits
    HDR_CURVE_CTX_DECL
) {
    bool hasMaster = curveCounts.x > 0u || curveFlags.y != 0u;
    if (blackPoint != 0.0 || whitePoint != 0.0 || hasMaster) {
        float y = hdrLuminance(pixel);
        if (y > 0.0) {
            float s = log2(y);
            float target = s + (blackPoint * (1.0 - hdrSmoothRange(s, -7.0, -3.0))
                              + whitePoint * hdrSmoothRange(s, -1.0, 3.0)) / 50.0;
            if (hasMaster && target > -8.0 && target < 8.0) {
                float u = (target + 8.0) / 16.0;
                if (curveFlags.y != 0u) {
                    u = hdrEvaluateParametric(u, paramAmps, paramSplits);
                }
                if (curveCounts.x > 0u) {
                    u = hdrEvaluatePchip(0u, curveCounts.x, u HDR_CURVE_CTX_ARG);
                }
                target = u * 16.0 - 8.0;
            }
            if (target != s) {
                pixel = pixel * exp2(target - s);
            }
        }
    }
    if (curveCounts.y > 0u && pixel.x > 0.0) {
        float s = log2(pixel.x);
        if (s > -8.0 && s < 8.0) {
            float u = hdrEvaluatePchip(32u, curveCounts.y, (s + 8.0) / 16.0 HDR_CURVE_CTX_ARG);
            pixel.x = exp2(u * 16.0 - 8.0);
        }
    }
    if (curveCounts.z > 0u && pixel.y > 0.0) {
        float s = log2(pixel.y);
        if (s > -8.0 && s < 8.0) {
            float u = hdrEvaluatePchip(64u, curveCounts.z, (s + 8.0) / 16.0 HDR_CURVE_CTX_ARG);
            pixel.y = exp2(u * 16.0 - 8.0);
        }
    }
    if (curveCounts.w > 0u && pixel.z > 0.0) {
        float s = log2(pixel.z);
        if (s > -8.0 && s < 8.0) {
            float u = hdrEvaluatePchip(96u, curveCounts.w, (s + 8.0) / 16.0 HDR_CURVE_CTX_ARG);
            pixel.z = exp2(u * 16.0 - 8.0);
        }
    }
    return pixel;
}

float hdrHueAngle(HDR_F3 p, float mx, float chroma) {
    float hue = 0.0;
    if (mx == p.x) hue = (p.y - p.z) / chroma;
    else if (mx == p.y) hue = (p.z - p.x) / chroma + 2.0;
    else hue = (p.x - p.y) / chroma + 4.0;
    hue *= 60.0;
    if (hue < 0.0) hue += 360.0;
    return hue;
}

float hdrBandVal(HDR_F4 v0, HDR_F4 v1, uint idx) {
    HDR_F4 v = idx < 4u ? v0 : v1;
    uint lane = idx & 3u;
    return lane == 0u ? v.x : (lane == 1u ? v.y : (lane == 2u ? v.z : v.w));
}
)shader") + R"shader(
HDR_F3 hdrApplyVibrance(HDR_F3 p, float strength) {
    if (strength == 0.0) return p;
    float absMax = max(abs(p.x), max(abs(p.y), abs(p.z)));
    if (absMax == 0.0) return p;
    HDR_F3 n = p / absMax;
    float ny = hdrLuminance(n);
    if (ny <= 0.0) return p;
    float nmx = max(n.x, max(n.y, n.z));
    float nmn = min(n.x, min(n.y, n.z));
    float nSpread = nmx - nmn;
    if (nSpread <= 1e-6) return p;
    float sat = nSpread / (nSpread + ny);
    float hue = hdrHueAngle(n, nmx, nSpread);
    float skin = hdrSmoothRange(hue, 5.0, 20.0) * (1.0 - hdrSmoothRange(hue, 45.0, 70.0));
    float unsat = 1.0 - sat;
    float weight = strength > 0.0 ? (unsat * unsat * (1.0 - 0.5 * skin)) : 1.0;
    float factor = 1.0 + strength * weight / 100.0;
    if (factor == 1.0) return p;
    float y = hdrLuminance(p);
    return HDR_F3_C(y, y, y) + (p - HDR_F3_C(y, y, y)) * factor;
}

HDR_F3 hdrApplyHsl(
    HDR_F3 p,
    HDR_F4 hue0, HDR_F4 hue1,
    HDR_F4 sat0, HDR_F4 sat1,
    HDR_F4 light0, HDR_F4 light1
) {
    float absMax = max(abs(p.x), max(abs(p.y), abs(p.z)));
    if (absMax == 0.0) return p;
    HDR_F3 n = p / absMax;
    float ny = hdrLuminance(n);
    if (ny <= 0.0) return p;
    float nmx = max(n.x, max(n.y, n.z));
    float nmn = min(n.x, min(n.y, n.z));
    float nSpread = nmx - nmn;
    if (nSpread <= 1e-6) return p;
    float relSat = nSpread / (nSpread + ny);
    float hue = hdrHueAngle(n, nmx, nSpread);

    float center0 = 0.0; uint lowIdx = 0u; uint highIdx = 1u;
    if (hue < 30.0) { center0 = 0.0; lowIdx = 0u; highIdx = 1u; }
    else if (hue < 60.0) { center0 = 30.0; lowIdx = 1u; highIdx = 2u; }
    else if (hue < 120.0) { center0 = 60.0; lowIdx = 2u; highIdx = 3u; }
    else if (hue < 180.0) { center0 = 120.0; lowIdx = 3u; highIdx = 4u; }
    else if (hue < 240.0) { center0 = 180.0; lowIdx = 4u; highIdx = 5u; }
    else if (hue < 270.0) { center0 = 240.0; lowIdx = 5u; highIdx = 6u; }
    else if (hue < 300.0) { center0 = 270.0; lowIdx = 6u; highIdx = 7u; }
    else { center0 = 300.0; lowIdx = 7u; highIdx = 0u; }
    float span = (lowIdx == 0u || lowIdx == 1u || lowIdx == 5u || lowIdx == 6u) ? 30.0 : 60.0;
    float blend = hdrSmooth((hue - center0) / span);
    float dh = HDR_MIX(hdrBandVal(hue0, hue1, lowIdx), hdrBandVal(hue0, hue1, highIdx), blend);
    float ds = HDR_MIX(hdrBandVal(sat0, sat1, lowIdx), hdrBandVal(sat0, sat1, highIdx), blend);
    float dl = HDR_MIX(hdrBandVal(light0, light1, lowIdx), hdrBandVal(light0, light1, highIdx), blend)
             * hdrSmoothRange(relSat, 0.0005, 0.02);
    if (dh == 0.0 && ds == 0.0 && dl == 0.0) return p;

    float y = hdrLuminance(p);
    float chromaScale = 1.0 + ds / 100.0;
    float lightScale = exp2(dl / 100.0);
    if (dh == 0.0) {
        return (HDR_F3_C(y, y, y) + (p - HDR_F3_C(y, y, y)) * chromaScale) * lightScale;
    }

    float targetHue = HDR_MOD(hue + 0.3 * dh + 360.0, 360.0);
    float sector = targetHue / 60.0;
    float x = 1.0 - abs(HDR_MOD(sector, 2.0) - 1.0);
    int sIdx = int(floor(sector));
    HDR_F3 dir = HDR_F3_C(1.0, 0.0, x);
    if (sIdx == 0) dir = HDR_F3_C(1.0, x, 0.0);
    else if (sIdx == 1) dir = HDR_F3_C(x, 1.0, 0.0);
    else if (sIdx == 2) dir = HDR_F3_C(0.0, 1.0, x);
    else if (sIdx == 3) dir = HDR_F3_C(0.0, x, 1.0);
    else if (sIdx == 4) dir = HDR_F3_C(x, 0.0, 1.0);
    float dirY = hdrLuminance(dir);
    float spread = max(p.x, max(p.y, p.z)) - min(p.x, min(p.y, p.z));
    float chroma = spread * chromaScale;
    return (HDR_F3_C(y, y, y) + (dir - HDR_F3_C(dirY, dirY, dirY)) * chroma) * lightScale;
}

HDR_F3 hdrApplyColorGrading(
    HDR_F3 p,
    HDR_F3 cShadow, HDR_F3 cMid, HDR_F3 cHigh, HDR_F3 cGlobal,
    HDR_F4 lum,
    float blending, float balance,
    bool v2
) {
    float y = hdrLuminance(p);
    if (y <= 0.0) return p;
    float stops = log2(y);
    float shadows = 0.0;
    float middle = 0.0;
    float highlights = 0.0;
    if (blending == 50.0 && balance == 0.0) {
        shadows = 1.0 - hdrSmoothRange(stops, -5.0, -2.5);
        highlights = hdrSmoothRange(stops, -1.0, 1.0);
        middle = 1.0 - shadows - highlights;
    } else {
        float shift = 1.5 * (balance / 100.0);
        float scale = 0.10 + 1.80 * (blending / 100.0);
        float shLow = -3.75 - 1.25 * scale;
        float shHigh = -3.75 + 1.25 * scale;
        float hiLow = -1.0 * scale;
        float hiHigh = 1.0 * scale;
        float s = stops + shift;
        shadows = 1.0 - hdrSmoothRange(s, shLow, shHigh);
        highlights = hdrSmoothRange(s, hiLow, hiHigh);
        middle = max(0.0, 1.0 - shadows - highlights);
        float total = shadows + middle + highlights;
        if (total > 0.0) {
            shadows /= total;
            middle /= total;
            highlights /= total;
        }
    }
    float lumStops = 0.5 * (shadows * lum.x + middle * lum.y + highlights * lum.z + lum.w);
    float lumScale = (lumStops == 0.0) ? 1.0 : exp2(lumStops);
    float factor = 0.25 * (y * lumScale);
    HDR_F3 tint = cShadow * shadows + cMid * middle + cHigh * highlights + cGlobal;
    return p * lumScale + tint * factor;
}

HDR_F3 hdrApplyPeakLimit(HDR_F3 p, float peak) {
    if (peak <= 0.0) return p;
    float y = hdrLuminance(p);
    float knee = max(1.0, peak * 0.5);
    if (y <= knee || y <= 0.0) return p;
    float span = peak - knee;
    float over = y - knee;
    float ny = knee + span * over / (span + over);
    return p * (ny / y);
}

HDR_F3 hdrSampleLut3D(HDR_F3 normCoord HDR_LUT_CTX_DECL) {
    float s = float(HDR_LUT_SIZE - 1u);
    HDR_F3 pos = clamp(normCoord, 0.0, 1.0) * s;
    HDR_U3 lo = HDR_U3_C(
        uint(min(float(HDR_LUT_SIZE - 1u), floor(pos.x))),
        uint(min(float(HDR_LUT_SIZE - 1u), floor(pos.y))),
        uint(min(float(HDR_LUT_SIZE - 1u), floor(pos.z)))
    );
    HDR_U3 hi = HDR_U3_C(
        min(lo.x + 1u, HDR_LUT_SIZE - 1u),
        min(lo.y + 1u, HDR_LUT_SIZE - 1u),
        min(lo.z + 1u, HDR_LUT_SIZE - 1u)
    );
    HDR_F3 t = pos - HDR_F3_C(float(lo.x), float(lo.y), float(lo.z));
    uint N = HDR_LUT_SIZE;
    HDR_F3 c000 = HDR_LUT_SAMPLE((lo.z * N + lo.y) * N + lo.x);
    HDR_F3 c100 = HDR_LUT_SAMPLE((lo.z * N + lo.y) * N + hi.x);
    HDR_F3 c010 = HDR_LUT_SAMPLE((lo.z * N + hi.y) * N + lo.x);
    HDR_F3 c110 = HDR_LUT_SAMPLE((lo.z * N + hi.y) * N + hi.x);
    HDR_F3 c001 = HDR_LUT_SAMPLE((hi.z * N + lo.y) * N + lo.x);
    HDR_F3 c101 = HDR_LUT_SAMPLE((hi.z * N + lo.y) * N + hi.x);
    HDR_F3 c011 = HDR_LUT_SAMPLE((hi.z * N + hi.y) * N + lo.x);
    HDR_F3 c111 = HDR_LUT_SAMPLE((hi.z * N + hi.y) * N + hi.x);
    HDR_F3 c00 = HDR_MIX(c000, c100, t.x);
    HDR_F3 c10 = HDR_MIX(c010, c110, t.x);
    HDR_F3 c01 = HDR_MIX(c001, c101, t.x);
    HDR_F3 c11 = HDR_MIX(c011, c111, t.x);
    HDR_F3 c0 = HDR_MIX(c00, c10, t.y);
    HDR_F3 c1 = HDR_MIX(c01, c11, t.y);
    return HDR_MIX(c0, c1, t.z);
}

HDR_F3 hdrApplyLookExtrapolated(HDR_F3 p, float lowB, float highB, float str, HDR_F3 dMin, HDR_F3 dMax HDR_LUT_CTX_DECL) {
    if (str == 0.0 || HDR_LUT_SIZE < 2u) return p;
    HDR_F3 b = clamp(p, HDR_F3_C(lowB, lowB, lowB), HDR_F3_C(highB, highB, highB));
    HDR_F3 span = max(dMax - dMin, HDR_F3_C(1e-6, 1e-6, 1e-6));
    HDR_F3 mapped = hdrSampleLut3D((b - dMin) / span HDR_LUT_CTX_ARG);
    return p + (mapped - b) * str;
}

uint hdrFloatToHalf(float value) {
    uint bits = HDR_F2U(value);
    uint sign = (bits >> 16u) & 0x8000u;
    uint exponent = (bits >> 23u) & 255u;
    uint mantissa = bits & 0x7fffffu;
    if (exponent == 255u) return sign | (mantissa != 0u ? 0x7e00u : 0x7c00u);
    if (exponent > 142u) return sign | 0x7c00u;
    if (exponent < 102u) return sign;
    uint significant = exponent < 113u ? (mantissa | 0x800000u) : mantissa;
    uint shift = exponent < 113u ? (126u - exponent) : 13u;
    uint rounded = (significant + ((1u << (shift - 1u)) - 1u) + ((significant >> shift) & 1u)) >> shift;
    uint result = exponent < 113u ? rounded : (((exponent - 112u) << 10u) + rounded);
    return sign | result;
}

uint hdrLinearToSrgbUint8(float value) {
    float c = clamp(value, 0.0, 1.0);
    float s = c <= 0.0031308 ? (c * 12.92) : (1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055);
    return uint(clamp(floor(clamp(s, 0.0, 1.0) * 255.0 + 0.5), 0.0, 255.0));
}

HDR_F3 hdrToDisplayP3(HDR_F3 p) {
    return HDR_F3_C(
        0.8224619687143623 * p.x + 0.17753803128563775 * p.y,
        0.03319419885096156 * p.x + 0.9668058011490385 * p.y,
        0.01708263072112004 * p.x + 0.07239744066396347 * p.y + 0.9105199286149166 * p.z
    );
}

HDR_F3 hdrMapDisplayColor(
    HDR_F3 hdrPx,
    HDR_F3 sdrPx,
    uint flags,
    float displayHeadroom,
    float contentHeadroom,
    float shoulderA
) {
    bool falseColor = (flags & 2u) != 0u;
    bool toP3 = (flags & 4u) != 0u;
    bool clampSdr = (flags & 8u) != 0u;
    float h = max(displayHeadroom, 1.0);
    bool showHdr = ((flags & 1u) == 0u) && (h > 1.0);

    if (falseColor) {
        float y = hdrLuminance(hdrPx);
        if (y > h) return HDR_F3_C(1.0, 0.0, 0.35);
        if (y > 1.0) return HDR_F3_C(1.0, 0.6, 0.0);
        if (y <= 0.01) return HDR_F3_C(0.02, 0.15, 0.7);
        return HDR_F3_C(0.35, 0.35, 0.35);
    }

    if (!showHdr) {
        HDR_F3 v = sdrPx;
        if (toP3) v = hdrToDisplayP3(v);
        if (clampSdr) v = clamp(v, 0.0, 1.0);
        return v;
    }

    HDR_F3 v = hdrPx;
    float l = hdrLuminance(hdrPx);
    bool shoulder = contentHeadroom > h;
    if (shoulder && l > 1.0 && shoulderA > 0.0) {
        float d = l - 1.0;
        float mapped = 1.0 + d / (1.0 + shoulderA * d);
        v = v * (mapped / l);
    }
    return toP3 ? hdrToDisplayP3(v) : v;
}

uint hdrEffectHash(uint v) {
    v ^= v >> 16u; v *= 0x7feb352du;
    v ^= v >> 15u; v *= 0x846ca68bu;
    return v ^ (v >> 16u);
}

float hdrEffectSmooth(float v) {
    float c = clamp(v, 0.0, 1.0);
    return c * c * (3.0 - 2.0 * c);
}

float hdrGrainNormal(int x, int y, uint seed) {
    uint a = hdrEffectHash(uint(x) ^ hdrEffectHash(uint(y) + seed));
    uint b = hdrEffectHash(a ^ 0x9e3779b9u);
    return (float((a & 65535u) + (a >> 16) + (b & 65535u) + (b >> 16)) / 65535.0 - 2.0) * 1.7320508;
}

float hdrGrainNoise(float x, float y, uint seed) {
    int ix = int(floor(x));
    int iy = int(floor(y));
    float fx = hdrEffectSmooth(x - float(ix));
    float fy = hdrEffectSmooth(y - float(iy));
    float top = hdrGrainNormal(ix, iy, seed) * (1.0 - fx) + hdrGrainNormal(ix + 1, iy, seed) * fx;
    float bot = hdrGrainNormal(ix, iy + 1, seed) * (1.0 - fx) + hdrGrainNormal(ix + 1, iy + 1, seed) * fx;
    float var = ((1.0 - fx) * (1.0 - fx) + fx * fx) * ((1.0 - fy) * (1.0 - fy) + fy * fy);
    return (top * (1.0 - fy) + bot * fy) / sqrt(var);
}

HDR_F3 hdrApplyExtendedEffects(
    HDR_F3 pixel,
    uint lx, uint ly, uint width, uint height,
    uint fullW, uint fullH,
    float roiOffX, float roiOffY, float roiScaleX, float roiScaleY,
    HDR_F4 vignette, float vigHighlights,
    HDR_F4 grain, uint grainToneCurve,
    float peakLimit
) {
    uint effW = fullW > 0u ? fullW : width;
    uint effH = fullH > 0u ? fullH : height;
    uint x = lx;
    uint y = ly;
    if (fullW > 0u && fullH > 0u) {
        float u = roiOffX + ((float(lx) + 0.5) / float(width)) * roiScaleX;
        float v = roiOffY + ((float(ly) + 0.5) / float(height)) * roiScaleY;
        x = uint(clamp(int(floor(u * float(effW))), 0, int(effW) - 1));
        y = uint(clamp(int(floor(v * float(effH))), 0, int(effH) - 1));
    }
    if (vignette.x != 0.0) {
        float circle = max(0.0, vignette.z / 100.0);
        float shortSide = float(min(effW, effH));
        float axisX = (float(effW) * (1.0 - circle) + shortSide * circle) * 0.5;
        float axisY = (float(effH) * (1.0 - circle) + shortSide * circle) * 0.5;
        float power = 2.0 + max(0.0, -vignette.z / 100.0) * 6.0;
        float radius = 0.35 + vignette.y * 0.01;
        float feather = vignette.w / 100.0;
        float inner = radius * (1.0 - feather * 0.8);
        float outer = radius + feather * 0.4;
        float nx = abs((float(x) + 0.5 - float(effW) * 0.5) / axisX);
        float ny = abs((float(y) + 0.5 - float(effH) * 0.5) / axisY);
        float dist = power == 2.0 ? sqrt(nx * nx + ny * ny) : pow(pow(max(nx, 0.0), power) + pow(max(ny, 0.0), power), 1.0 / power);
        float mask = hdrEffectSmooth((dist - inner) / max(outer - inner, 2.0 / shortSide));
        float lum = hdrLuminance(pixel);
        float hiFade = hdrEffectSmooth((lum - 0.5) * 2.0);
        if (vignette.x < 0.0) {
            mask *= 1.0 - (vigHighlights / 100.0) * hiFade;
            float gain = exp2(-abs(vignette.x) * 0.03 * mask);
            pixel = pixel * gain;
        } else {
            float gain = exp2(-abs(vignette.x) * 0.03 * mask);
            float posMask = (1.0 - gain) * (1.0 - hiFade);
            pixel = pixel + (HDR_F3_C(1.0, 1.0, 1.0) - pixel) * posMask;
        }
    }
    if (grain.x > 0.0) {
        float scale = 0.7 + grain.y * 0.055;
        float rough = grain.z * 0.007;
        float u = (float(x) + 0.5) / scale;
        float v = (float(y) + 0.5) / scale;
        float fine = hdrGrainNoise(u, v, 0x243f6a88u);
        float coarse = hdrGrainNoise(u * 0.47 + 17.3, v * 0.47 + 31.7, 0x85a308d3u);
        float noise = ((1.0 - rough) * fine + rough * coarse) / sqrt((1.0 - rough) * (1.0 - rough) + rough * rough);
        float yLum = hdrLuminance(pixel);
        if (yLum > 0.0) {
            float weight = 2.0 * sqrt(yLum) / (1.0 + yLum);
            float scaleEV = noise * grain.x * 0.002 * weight;
            pixel = pixel * exp2(scaleEV);
        }
    }
    if (peakLimit > 0.0) {
        float yAfter = hdrLuminance(pixel);
        if (yAfter > peakLimit) {
            pixel = pixel * (peakLimit / yAfter);
        }
    }
    return pixel;
}
)shader";
    return body;
}

inline const std::string& hdrCommonSpatialShaderBody() {
    static const std::string body = R"shader(
HDR_F3 hdrSampleBilinearClamped(float sx, float sy, uint w, uint h HDR_SPATIAL_CTX_DECL) {
    float cx = clamp(sx, 0.0, float(int(w) - 1));
    float cy = clamp(sy, 0.0, float(int(h) - 1));
    int x0 = int(floor(cx));
    int y0 = int(floor(cy));
    int x1 = min(int(w) - 1, x0 + 1);
    int y1 = min(int(h) - 1, y0 + 1);
    float tx = cx - float(x0);
    float ty = cy - float(y0);
    HDR_F3 c00 = HDR_LOAD_RGB(uint(y0) * w + uint(x0));
    HDR_F3 c10 = HDR_LOAD_RGB(uint(y0) * w + uint(x1));
    HDR_F3 c01 = HDR_LOAD_RGB(uint(y1) * w + uint(x0));
    HDR_F3 c11 = HDR_LOAD_RGB(uint(y1) * w + uint(x1));
    HDR_F3 top = HDR_MIX(c00, c10, tx);
    HDR_F3 bot = HDR_MIX(c01, c11, tx);
    return HDR_MIX(top, bot, ty);
}

HDR_F3 hdrApplyGeometryAt(
    uint dx, uint dy,
    uint srcW, uint srcH,
    uint quarterTurns, uint flipH, uint flipV,
    float cropX, float cropY, float cw, float ch,
    float cosine, float sine, float perspH, float perspV,
    float rotW, float rotH
    HDR_SPATIAL_CTX_DECL
) {
    float fx = cropX + float(dx) - (cw - 1.0) * 0.5;
    float fy = cropY + float(dy) - (ch - 1.0) * 0.5;
    float rx = cosine * fx + sine * fy;
    float ry = -sine * fx + cosine * fy;
    float denom = 1.0 + 0.25 * perspH * (2.0 * rx / rotW) + 0.25 * perspV * (2.0 * ry / rotH);
    float px = (rotW - 1.0) * 0.5 + rx / denom;
    float py = (rotH - 1.0) * 0.5 + ry / denom;
    if (flipH != 0u) px = (rotW - 1.0) - px;
    if (flipV != 0u) py = (rotH - 1.0) - py;
    float sx = px;
    float sy = py;
    uint qt = quarterTurns & 3u;
    if (qt == 1u) {
        sx = py;
        sy = (float(srcH) - 1.0) - px;
    } else if (qt == 2u) {
        sx = (float(srcW) - 1.0) - px;
        sy = (float(srcH) - 1.0) - py;
    } else if (qt == 3u) {
        sx = (float(srcW) - 1.0) - py;
        sy = px;
    }
    return hdrSampleBilinearClamped(sx, sy, srcW, srcH HDR_SPATIAL_CTX_ARG);
}

HDR_F3 hdrResampleHorizontalAt(uint dx, uint dy, uint srcW, uint dstW HDR_SPATIAL_CTX_DECL) {
    uint rowOff = dy * srcW;
    if (dstW == srcW) {
        return HDR_LOAD_RGB(rowOff + dx);
    }
    if (dstW < srcW) {
        float scale = float(srcW) / float(dstW);
        float left = float(dx) * scale;
        float right = float(dx + 1u) * scale;
        int s0 = int(floor(left));
        int s1 = min(int(srcW) - 1, int(ceil(right)) - 1);
        HDR_F3 acc = HDR_F3_C(0.0, 0.0, 0.0);
        float wSum = 0.0;
        for (int sx = s0; sx <= s1; ++sx) {
            float w = max(0.0, min(right, float(sx + 1)) - max(left, float(sx)));
            acc += HDR_LOAD_RGB(rowOff + uint(sx)) * w;
            wSum += w;
        }
        return wSum > 0.0 ? (acc / wSum) : HDR_LOAD_RGB(rowOff + uint(clamp(s0, 0, int(srcW) - 1)));
    }
    float pos = (dstW == 1u || srcW == 1u)
        ? (0.5 * float(int(srcW) - 1))
        : (float(dx) * float(srcW - 1u) / float(dstW - 1u));
    int x0 = int(floor(pos));
    int x1 = min(int(srcW) - 1, x0 + 1);
    float tx = pos - float(x0);
    return HDR_MIX(HDR_LOAD_RGB(rowOff + uint(x0)), HDR_LOAD_RGB(rowOff + uint(x1)), tx);
}

HDR_F3 hdrResampleVerticalAt(uint dx, uint dy, uint srcW, uint srcH, uint dstH HDR_SPATIAL_CTX_DECL) {
    if (dstH == srcH) {
        return HDR_LOAD_RGB(dy * srcW + dx);
    }
    if (dstH < srcH) {
        float scale = float(srcH) / float(dstH);
        float top = float(dy) * scale;
        float bottom = float(dy + 1u) * scale;
        int s0 = int(floor(top));
        int s1 = min(int(srcH) - 1, int(ceil(bottom)) - 1);
        HDR_F3 acc = HDR_F3_C(0.0, 0.0, 0.0);
        float wSum = 0.0;
        for (int sy = s0; sy <= s1; ++sy) {
            float w = max(0.0, min(bottom, float(sy + 1)) - max(top, float(sy)));
            acc += HDR_LOAD_RGB(uint(sy) * srcW + dx) * w;
            wSum += w;
        }
        return wSum > 0.0 ? (acc / wSum) : HDR_LOAD_RGB(uint(clamp(s0, 0, int(srcH) - 1)) * srcW + dx);
    }
    float pos = (dstH == 1u || srcH == 1u)
        ? (0.5 * float(int(srcH) - 1))
        : (float(dy) * float(srcH - 1u) / float(dstH - 1u));
    int y0 = int(floor(pos));
    int y1 = min(int(srcH) - 1, y0 + 1);
    float ty = pos - float(y0);
    return HDR_MIX(HDR_LOAD_RGB(uint(y0) * srcW + dx), HDR_LOAD_RGB(uint(y1) * srcW + dx), ty);
}

float hdrDetailLogLuminance(HDR_F3 p) {
    return log2(max(hdrLuminance(p), 1.0 / 65536.0));
}

float hdrStops3x3Detail(int x, int y, int radius, uint width, uint height, float centerStop HDR_SPATIAL_CTX_DECL) {
    int xm = clamp(x - radius, 0, int(width) - 1);
    int xp = clamp(x + radius, 0, int(width) - 1);
    int ym = clamp(y - radius, 0, int(height) - 1);
    int yp = clamp(y + radius, 0, int(height) - 1);
    float s0 = HDR_LOAD_F1(uint(ym) * width + uint(xm))
             + HDR_LOAD_F1(uint(ym) * width + uint(x)) * 2.0
             + HDR_LOAD_F1(uint(ym) * width + uint(xp));
    float s1 = HDR_LOAD_F1(uint(y) * width + uint(xm))
             + HDR_LOAD_F1(uint(y) * width + uint(x)) * 2.0
             + HDR_LOAD_F1(uint(y) * width + uint(xp));
    float s2 = HDR_LOAD_F1(uint(yp) * width + uint(xm))
             + HDR_LOAD_F1(uint(yp) * width + uint(x)) * 2.0
             + HDR_LOAD_F1(uint(yp) * width + uint(xp));
    return centerStop - (s0 + s1 * 2.0 + s2) / 16.0;
}

HDR_F3 hdrApplyDetailPixel(
    int x, int y, uint width, uint height, int halo,
    float sharpening, float clarity, float dehaze, float denoise, float veil, float peakLimit
    HDR_SPATIAL_CTX_DECL
) {
    HDR_F3 pixel = HDR_LOAD_RGB(uint(y) * width + uint(x));
    if (hdrLuminance(pixel) <= 0.0) return pixel;
    float centerStop = HDR_LOAD_F1(uint(y) * width + uint(x));

    if (denoise > 0.0 && halo > 0) {
        float denoiseMix = 0.65 * denoise;
        HDR_F3 acc = HDR_F3_C(0.0, 0.0, 0.0);
        float total = 0.0;
        for (int dy = -1; dy <= 1; ++dy) {
            int ny = clamp(y + dy, 0, int(height) - 1);
            float wy = (dy == 0) ? 2.0 : 1.0;
            for (int dx = -1; dx <= 1; ++dx) {
                int nx = clamp(x + dx, 0, int(width) - 1);
                float wx = (dx == 0) ? 2.0 : 1.0;
                uint nIdx = uint(ny) * width + uint(nx);
                float ds = HDR_LOAD_F1(nIdx) - centerStop;
                float wt = (wx * wy) / (1.0 + 24.0 * ds * ds);
                acc += HDR_LOAD_RGB(nIdx) * wt;
                total += wt;
            }
        }
        HDR_F3 avg = acc / total;
        pixel = pixel + (avg - pixel) * denoiseMix;
    }

    float shift = 0.0;
    if (sharpening > 0.0 && halo > 0) {
        float det = hdrStops3x3Detail(x, y, 1, width, height, centerStop HDR_SPATIAL_CTX_ARG);
        float weight = clamp((abs(det) - 0.012) / 0.06, 0.0, 1.0);
        shift += clamp(det * weight * sharpening * 0.5, -0.45, 0.45);
    }
    if (clarity != 0.0 && halo > 0) {
        float det = hdrStops3x3Detail(x, y, halo, width, height, centerStop HDR_SPATIAL_CTX_ARG);
        shift += clamp(det * clarity * 0.7, -0.8, 0.8);
    }

    float luma = hdrLuminance(pixel);
    if (luma > 0.0 && (shift != 0.0 || dehaze != 0.0 || peakLimit > 0.0)) {
        float target = luma * exp2(shift);
        if (dehaze != 0.0) {
            float dehazeVeil = dehaze < 0.0 ? max(veil, 0.03) : veil;
            float pos = target / 0.7;
            float change = 0.45 * dehaze * dehazeVeil / (1.0 + pos * pos);
            target = max(target * 0.25, target - change);
        }
        if (peakLimit > 0.0) {
            target = min(target, peakLimit);
        }
        pixel = pixel * (target / luma);
    }
    return pixel;
}

HDR_F3 hdrApplyOutputSharpenPixel(int x, int y, uint width, uint height, float strength, float peakLimit HDR_SPATIAL_CTX_DECL) {
    HDR_F3 px = HDR_LOAD_RGB(uint(y) * width + uint(x));
    if (strength <= 0.0) return px;
    float luma = hdrLuminance(px);
    if (luma <= 0.0) return px;
    float centerStop = log2(max(luma, 1.0 / 65536.0));
    float sum = 0.0;
    for (int dy = -1; dy <= 1; ++dy) {
        int ny = clamp(y + dy, 0, int(height) - 1);
        float wy = (dy == 0) ? 2.0 : 1.0;
        for (int dx = -1; dx <= 1; ++dx) {
            int nx = clamp(x + dx, 0, int(width) - 1);
            float wx = (dx == 0) ? 2.0 : 1.0;
            float nl = hdrLuminance(HDR_LOAD_RGB(uint(ny) * width + uint(nx)));
            sum += (wx * wy) * log2(max(nl, 1.0 / 65536.0));
        }
    }
    float det = centerStop - sum / 16.0;
    float weight = clamp((abs(det) - 0.012) / 0.06, 0.0, 1.0);
    float shift = clamp(det * weight * strength, -0.45, 0.45);
    if (shift != 0.0) {
        float target = luma * exp2(shift);
        if (peakLimit > 0.0) target = min(target, peakLimit);
        px = px * (target / luma);
    }
    return px;
}
)shader";
    return body;
}

} // namespace sony2fuji::hdr
