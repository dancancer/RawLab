#pragma once

#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"
#include "sony2fuji/color_converter.h"
#include "base/simd_float.h"
#include "domain/color/photo_gamut.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/tone/photo_tone_controls.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace sony2fuji {

struct BasicToneV3 {
    float highlights = 0;
    float shadows = 0;
    bool active() const { return highlights != 0 || shadows != 0; }
};

// Whole-image guide log2-luminance percentiles used for BasicV5 adaptive shadows/highlights.
// Stores the 5 linearly-interpolated guide percentiles for mS (44,47,50,53,56%) and mH
// (4,7,10,13,16%). For RAW (!displayInput), shifting by log2(exposure) is exact when an
// exposure-derived field reuses a unit-exposure base cache entry.
struct BasicToneGuideQuantiles {
    bool valid = false;
    float sGuides[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float hGuides[5] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};

    BasicToneGuideQuantiles shifted(float log2Exposure) const noexcept {
        BasicToneGuideQuantiles out = *this;
        if (valid && std::isfinite(log2Exposure)) {
            for (int i = 0; i < 5; ++i) {
                out.sGuides[i] += log2Exposure;
                out.hGuides[i] += log2Exposure;
            }
        }
        return out;
    }
    uint64_t hash() const noexcept {
        uint64_t h = valid ? 14695981039346656037ull : 1099511628211ull;
        if (!valid) return h;
        auto mix = [&](float f) noexcept {
            uint32_t b = 0; std::memcpy(&b, &f, sizeof(b));
            h = (h ^ b) * 1099511628211ull;
        };
        for (float v : sGuides) mix(v);
        for (float v : hGuides) mix(v);
        return h;
    }
};

struct BasicToneV5AdaptiveStats {
    bool valid = false;
    float mS = 0.0f; // clamped mean of display log-luma D at 44/47/50/53/56% in [-4, 1]
    float mH = 0.0f; // clamped mean of display log-luma D at 4/7/10/13/16% in [-6, 0]
};

inline bool basicToneV5UnrollsDisplayShoulder(ProcessingVersion version, bool rawDisplay) noexcept {
    return usesBasicV5Controls(version) && !rawDisplay;
}

inline float basicToneV5LogLuma(float y, bool unrollLuma) noexcept {
    constexpr float kGray = 0.1845f;
    constexpr float kMinLuma = 1e-7f;
    constexpr float kMinLog = -20.81518939f; // log2(1e-7 / 0.1845)
    const float safeY = (std::isfinite(y) && y > 0.0f) ? y : 0.0f;
    if (!unrollLuma) {
        return std::log2(std::max(safeY, kMinLuma) / kGray);
    }
    if (safeY <= 0.0f) return kMinLog;
    constexpr float kMaxLog = 6.43830728f; // log2(16.0 / 0.1845)
    if (safeY <= 1.0f) {
        constexpr float kK = (1.0f - kGray) / kGray;
        constexpr float kT = 0.994556582f; // neutralDisplayLinear(16.0)
        const float t = safeY * kT;
        const float v = (kK * t) / (1.0f - t);
        return std::clamp((2.0f / 3.0f) * std::log2(std::max(v, 1e-20f)), kMinLog, kMaxLog);
    }
    return std::log2(safeY) + kMaxLog;
}

inline float basicToneV5UnrollChannel(float y) noexcept {
    if (!std::isfinite(y) || y == 0.0f) return 0.0f;
    const float a = std::abs(y);
    float u = 0.0f;
    if (a <= 1.0f) {
        constexpr float kGray = 0.1845f;
        constexpr float kK = (1.0f - kGray) / kGray;
        constexpr float kT = 0.994556582f;
        const float t = a * kT;
        u = std::min(kGray * std::pow((kK * t) / (1.0f - t), 2.0f / 3.0f), 16.0f);
    } else {
        u = 16.0f * a;
    }
    return y < 0.0f ? -u : u;
}

inline float basicToneV5RecompressChannel(float y, float k, float k15) noexcept {
    if (!std::isfinite(y) || !std::isfinite(k) || y == 0.0f) return y;
    constexpr float kT = 0.994556582f; // neutralDisplayLinear(16.0)
    const float a = std::abs(y);
    float outMag = 0.0f;
    if (a <= 1.0f) {
        const float t = a * kT;
        outMag = (a * k15) / (1.0f - t + t * k15);
    } else {
        const float u = a * k;
        if (u <= 1.0f) {
            const float u15 = u * std::sqrt(u);
            outMag = u15 / (1.0f - kT + kT * u15);
        } else if (k <= 1.0f) {
            outMag = u;
        } else {
            const float u15 = u * std::sqrt(u);
            outMag = std::max(a, u15 / (1.0f - kT + kT * u15));
        }
    }
    return y < 0.0f ? -outMag : outMag;
}

inline RGB basicToneV5ApplyDisplayGain(const RGB& pixel, float k, float displayMix = 0.0f) noexcept {
    if (!std::isfinite(k) || k <= 0.0f) return pixel;
    const float k15 = k * std::sqrt(k);
    const RGB pp = applyGamutMat3(pixel, targetToProPhotoMatrix(TargetGamut::sRGB));
    const RGB ppOut(
        basicToneV5RecompressChannel(pp.r, k, k15),
        basicToneV5RecompressChannel(pp.g, k, k15),
        basicToneV5RecompressChannel(pp.b, k, k15));
    const RGB o = applyGamutMat3(ppOut, proPhotoToTargetMatrix(TargetGamut::sRGB));
    if (!(displayMix > 0.0f)) return o;
    const float lumIn = pixel.g + 0.2126f * (pixel.r - pixel.g) + 0.0722f * (pixel.b - pixel.g);
    if (!(lumIn > 0.0f) || !std::isfinite(lumIn)) return o;
    const float lumOut = o.g + 0.2126f * (o.r - o.g) + 0.0722f * (o.b - o.g);
    const float ratio = lumOut / lumIn;
    const float oneMinusM = 1.0f - displayMix;
    return RGB(
        o.r * oneMinusM + pixel.r * ratio * displayMix,
        o.g * oneMinusM + pixel.g * ratio * displayMix,
        o.b * oneMinusM + pixel.b * ratio * displayMix);
}

// Fast minimax 2^x for x <= 0 (used only for BasicV5 RAW negative-highlight decay); max rel err < 3e-7.
inline float basicToneV5FastExp2Neg(float x) noexcept {
    x = fmaxf(x, -126.0f);
    const float fl = std::floor(x);
    const int n = static_cast<int>(fl);
    const float f = x - fl;
    const float p = ((((1.8775767e-3f * f + 8.9893397e-3f) * f + 5.5826318e-2f) * f
                      + 2.4015361e-1f) * f + 6.9315308e-1f) * f + 9.9999994e-1f;
    const uint32_t bits = static_cast<uint32_t>(n + 127) << 23;
    float scale = 0.0f;
    std::memcpy(&scale, &bits, sizeof(scale));
    return scale * p;
}

// Fast division-free val^(-1/3): 1 cubic Householder step + 1 Newton step (full FP32 precision).
inline float basicToneV5InvCbrt(float val) noexcept {
    uint32_t u = 0;
    std::memcpy(&u, &val, sizeof(u));
    u = 0x54a2fa8cu - (u / 3u);
    float r = 0.0f;
    std::memcpy(&r, &u, sizeof(r));
    const float e = 1.0f - val * (r * r * r);
    r = r * (1.0f + e * (0.33333334f + e * 0.22222222f));
    const float v3 = val * 0.333333343f;
    r = r * (1.33333337f - v3 * (r * (r * r)));
    return r;
}

inline RGB basicToneV5ApplyRawGain(const RGB& pixel, float k, float pull, bool onlyHighlightGain = false) noexcept {
    if (!std::isfinite(k) || k <= 0.0f) return pixel;
    RGB x(pixel.r * k, pixel.g * k, pixel.b * k);
    if (!(pull > 0.0f)) return x;
    const float maxIn = fmaxf(pixel.r, fmaxf(pixel.g, pixel.b));
    // 0.1845 * 2^3.0 = 1.476 (fade == 1 below); 0.1845 * 2^4.5 = 4.1747585 (fade == 0 above).
    if (!(maxIn > 0.0f) || maxIn >= 4.1747585f) return x;
    float fade = 1.0f;
    if (maxIn > 1.476f) {
        const float L = std::log2(maxIn * 5.420054201f);
        const float ft = fminf(fmaxf((L - 3.0f) * 0.666666667f, 0.0f), 1.0f);
        fade = 1.0f - ft * ft * (3.0f - 2.0f * ft);
    }
    const float decay = onlyHighlightGain ? (k * k * std::sqrt(k)) : basicToneV5FastExp2Neg(-2.5f * pull);
    const float a = 0.5f * (1.0f - decay) * fade;
    if (!(a > 0.0f)) return x;
    const float hi = fmaxf(x.r, fmaxf(x.g, x.b));
    const float loRaw = fminf(x.r, fminf(x.g, x.b));
    const float mdRaw = fminf(fmaxf(x.r, x.g), fminf(fmaxf(x.g, x.b), fmaxf(x.b, x.r)));
    const float md = fmaxf(mdRaw, 0.0f);
    const float lo = fmaxf(loRaw, 0.0f);
    const float span = hi - lo;
    if (md <= 0.0f || !(mdRaw > loRaw && mdRaw < hi) || !(span > 1e-6f * fmaxf(1.0f, hi))) return x;
    constexpr float kC = 0.3502847952f; // (1 - 0.1845) * sqrt(0.1845)
    const float uLo = lo * std::sqrt(lo);
    const float uMd = md * std::sqrt(md);
    const float uHi = hi * std::sqrt(hi);
    const float dLo = uLo + kC, dMd = uMd + kC, dHi = uHi + kC;
    float invSpan, rLo, rMd, rHi;
    if (dHi < 1e9f) {
        const float dLM = dLo * dMd;
        const float dHS = dHi * span;
        const float invAll = 1.0f / (dLM * dHS);
        invSpan = (dLM * dHi) * invAll;
        rLo = (dMd * dHS) * invAll;
        rMd = (dLo * dHS) * invAll;
        rHi = (dLM * span) * invAll;
    } else {
        invSpan = 1.0f / span;
        rLo = 1.0f / dLo; rMd = 1.0f / dMd; rHi = 1.0f / dHi;
    }
    const float t = (md - lo) * invSpan;
    const float omt = 1.0f - t;
    const float nLo = uLo * rLo, nMd = uMd * rMd, nHi = uHi * rHi;
    const float oma = 1.0f - a;
    const float tgt = oma * nMd + a * (omt * nLo + t * nHi);
    const float qS = oma * rMd + a * (omt * rLo + t * rHi);
    float newMd = lo;
    if (tgt > 0.0f && qS > 0.0f) {
        const float arg = tgt * (qS * qS);
        const float val = (arg > 1e-30f && arg < 1e30f)
            ? (tgt * basicToneV5InvCbrt(arg))
            : ((tgt / qS) * basicToneV5InvCbrt(tgt / qS));
        newMd = fminf(fmaxf(val, lo), hi);
    }
    x.r = (x.r == mdRaw) ? newMd : x.r;
    x.g = (x.g == mdRaw) ? newMd : x.g;
    x.b = (x.b == mdRaw) ? newMd : x.b;
    return x;
}

inline float basicToneGuideToDisplayLogLuma(float guideLog) noexcept {
    constexpr float kGray = 0.1845f;
    constexpr float kFloor = 1.0f / 1024.0f; // 2^-10
    constexpr float kFloorLog = -7.56169272f; // log2(2^-10 / 0.1845)
    if (!std::isfinite(guideLog) || guideLog <= -16.0f) return kFloorLog;
    constexpr float kShoulderK = (1.0f - kGray) / kGray;
    const float nd = 1.0f / (1.0f + kShoulderK * std::exp2(-1.5f * guideLog));
    return std::log2(std::max(nd, kFloor) / kGray);
}

inline BasicToneV5AdaptiveStats basicToneV5StatsFromQuantiles(
    const BasicToneGuideQuantiles& q
) noexcept {
    BasicToneV5AdaptiveStats out{};
    if (!q.valid) return out;
    float sumS = 0.0f;
    float sumH = 0.0f;
    for (int i = 0; i < 5; ++i) {
        if (!std::isfinite(q.sGuides[i]) || !std::isfinite(q.hGuides[i])) return out;
        sumS += basicToneGuideToDisplayLogLuma(q.sGuides[i]);
        sumH += basicToneGuideToDisplayLogLuma(q.hGuides[i]);
    }
    const float meanS = sumS * 0.2f;
    const float meanH = sumH * 0.2f;
    if (!std::isfinite(meanS) || !std::isfinite(meanH)) return out;
    out.valid = true;
    out.mS = std::clamp(meanS, -4.0f, 1.0f);
    out.mH = std::clamp(meanH, -6.0f, 0.0f);
    return out;
}

struct BasicToneV3Field {
    int width = 0;
    int height = 0;
    std::vector<float> slope;
    std::vector<float> intercept;
    BasicToneGuideQuantiles guideQuantiles{};
    bool empty() const { return width <= 0 || height <= 0 || slope.empty() || intercept.empty(); }
};

inline float basicToneFieldVarianceEps(ProcessingVersion version) noexcept {
    return usesBasicV5Controls(version) ? 1.0f : 0.25f;
}

// BasicV5 shadows/highlights gain parameters precomputed once on CPU and shared
// across CPU and all GPU backends (Metal, GLES, D3D11) for both ordinary images and RAW.
struct BasicToneV5GainParams {
    bool active = false;
    float sLo = 0.0f;
    float sSpan = 1.0f;
    float sCoeff = 0.0f;
    float hLo = 0.0f;
    float hSpan = 1.0f;
    float hCoeff = 0.0f;
    float displayMix = 0.0f;
};

BasicToneV5GainParams basicToneV5GainParams(
    ProcessingVersion version,
    float highlights,
    float shadows,
    const BasicToneV5AdaptiveStats* stats = nullptr
) noexcept;

inline float basicToneV5GainFromBase(float base, const BasicToneV5GainParams& params) noexcept {
    if (!params.active) return 1.0f;
    auto sm = [](float v) noexcept {
        v = std::clamp(v, 0.0f, 1.0f);
        return v * v * (3.0f - 2.0f * v);
    };
    const float wS = 1.0f - sm((base - params.sLo) / params.sSpan);
    const float wH = sm((base - params.hLo) / params.hSpan);
    return std::exp2(params.sCoeff * wS + params.hCoeff * wH);
}

BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    int sourceWidth = 0, int sourceHeight = 0, float varianceEps = 0.25f, bool unrollLuma = false);
BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    int sourceWidth = 0, int sourceHeight = 0, float varianceEps = 0.25f, bool unrollLuma = false);
using BasicTonePixelTransform = RGB (*)(const RGB& pixel, const void* ctx);
BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    int sourceWidth = 0, int sourceHeight = 0, float varianceEps = 0.25f, bool unrollLuma = false);
BasicToneV3Field buildBasicToneV3Field(const ImageData& image,
    int sourceWidth = 0, int sourceHeight = 0, float varianceEps = 0.25f, bool unrollLuma = false);
BasicToneV3Field buildBasicToneV3Field(const ImageData& image,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    int sourceWidth = 0, int sourceHeight = 0, float varianceEps = 0.25f, bool unrollLuma = false);
BasicToneV3Field buildBasicToneV3Field(const ImageData& image,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    int sourceWidth = 0, int sourceHeight = 0, float varianceEps = 0.25f, bool unrollLuma = false);
BasicToneGuideQuantiles estimateBasicToneGuideQuantiles(
    const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform = nullptr, const void* postTransformCtx = nullptr,
    int sourceWidth = 0, int sourceHeight = 0, bool unrollLuma = false);

BasicToneGuideQuantiles resolveGpuBasicToneGuideQuantiles(
    ProcessingVersion version, bool active, bool unrollLuma,
    const BasicToneV3Field* cpuField,
    const BasicToneGuideQuantiles& precomputedQuantiles,
    const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb,
    const RGB& relativeWB, float exposureEV, float brightness,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    uint64_t postTransformKey, uint64_t sourceRev,
    int sourceWidth, int sourceHeight,
    uint64_t* cacheKey, BasicToneGuideQuantiles* cacheQuantiles);

void applyBasicToneV3WithField(ImageData& image, const BasicToneV3& options,
    const BasicToneV3Field& field, const SubRectMap& roiMap = {},
    ProcessingVersion version = ProcessingVersion::BasicV3, bool rawDisplay = false);
void applyBasicToneV3(ImageData& image, const BasicToneV3& options,
    int sourceWidth = 0, int sourceHeight = 0,
    ProcessingVersion version = ProcessingVersion::BasicV3, bool rawDisplay = false);

struct BasicToneV3Prepared {
    bool active = false;
    bool unrollDisplay = false;
    float shadows = 0.0f;
    float highlights = 0.0f;
    BasicToneV5GainParams v5Params{};
    int fieldWidth = 0;
    int fieldHeight = 0;
    const float* slope = nullptr;
    const float* intercept = nullptr;
    int imageWidth = 0;
    int imageHeight = 0;
    bool hasRoi = false;
    SubRectMap roiMap{};

    static BasicToneV3Prepared make(
        int width, int height, const BasicToneV3& options,
        const BasicToneV3Field* field, const SubRectMap& roi = {},
        ProcessingVersion version = ProcessingVersion::BasicV3,
        bool rawDisplay = false,
        const BasicToneV5AdaptiveStats* statsOverride = nullptr
    ) noexcept {
        BasicToneV3Prepared p;
        if (!options.active() || width <= 0 || height <= 0 || !field || field->empty()) return p;
        p.active = true;
        p.unrollDisplay = basicToneV5UnrollsDisplayShoulder(version, rawDisplay);
        p.shadows = std::clamp(options.shadows, -1.0f, 1.0f);
        p.highlights = std::clamp(options.highlights, -1.0f, 1.0f);
        BasicToneV5AdaptiveStats fieldStats{};
        const BasicToneV5AdaptiveStats* activeStats = statsOverride;
        if (!activeStats && field->guideQuantiles.valid) {
            fieldStats = basicToneV5StatsFromQuantiles(field->guideQuantiles);
            activeStats = &fieldStats;
        }
        p.v5Params = basicToneV5GainParams(version, p.highlights, p.shadows, activeStats);
        p.fieldWidth = field->width;
        p.fieldHeight = field->height;
        p.slope = field->slope.data();
        p.intercept = field->intercept.data();
        p.imageWidth = width;
        p.imageHeight = height;
        p.hasRoi = roi.active();
        p.roiMap = roi;
        return p;
    }

    struct RowState {
        const float* slope0 = nullptr;
        const float* slope1 = nullptr;
        const float* intercept0 = nullptr;
        const float* intercept1 = nullptr;
        float ty = 0.0f;
    };

    RowState prepareRow(int py) const noexcept {
        const float rawY = hasRoi
            ? float(roiMap.sourceY0 + (double(py) + 0.5) * roiMap.sourceSpanY / imageHeight) *
                fieldHeight / roiMap.fullHeight - 0.5f
            : (float(py) + 0.5f) * fieldHeight / imageHeight - 0.5f;
        const float cy = std::clamp(rawY, 0.0f, float(fieldHeight - 1));
        const int y0 = static_cast<int>(cy);
        const int y1 = std::min(y0 + 1, fieldHeight - 1);
        RowState rs;
        const size_t stride = static_cast<size_t>(fieldWidth);
        rs.slope0 = slope + static_cast<size_t>(y0) * stride;
        rs.slope1 = slope + static_cast<size_t>(y1) * stride;
        rs.intercept0 = intercept + static_cast<size_t>(y0) * stride;
        rs.intercept1 = intercept + static_cast<size_t>(y1) * stride;
        rs.ty = cy - static_cast<float>(y0);
        return rs;
    }

    inline RGB applyPixel(RGB pixel, int px, const RowState& rs) const noexcept {
        const float light = pixel.g + 0.2126f * (pixel.r - pixel.g) + 0.0722f * (pixel.b - pixel.g);
        if (!std::isfinite(light) || light <= 0.0f) return pixel;
        const float logLight = v5Params.active
            ? basicToneV5LogLuma(light, unrollDisplay)
            : std::log2(std::max(light, 1e-7f) / 0.1845f);
        const float rawX = hasRoi
            ? float(roiMap.sourceX0 + (double(px) + 0.5) * roiMap.sourceSpanX / imageWidth) *
                fieldWidth / roiMap.fullWidth - 0.5f
            : (float(px) + 0.5f) * fieldWidth / imageWidth - 0.5f;
        const float cx = std::clamp(rawX, 0.0f, float(fieldWidth - 1));
        const int x0 = static_cast<int>(cx);
        const int x1 = std::min(x0 + 1, fieldWidth - 1);
        const float tx = cx - static_cast<float>(x0);
        const float oneMinusTx = 1.0f - tx;
        const float oneMinusTy = 1.0f - rs.ty;
        const float s = (rs.slope0[x0] * oneMinusTx + rs.slope0[x1] * tx) * oneMinusTy +
                        (rs.slope1[x0] * oneMinusTx + rs.slope1[x1] * tx) * rs.ty;
        const float b = (rs.intercept0[x0] * oneMinusTx + rs.intercept0[x1] * tx) * oneMinusTy +
                        (rs.intercept1[x0] * oneMinusTx + rs.intercept1[x1] * tx) * rs.ty;
        const float base = s * logLight + b;
        float gain = 1.0f;
        if (v5Params.active) {
            auto sm = [](float v) noexcept {
                v = std::clamp(v, 0.0f, 1.0f);
                return v * v * (3.0f - 2.0f * v);
            };
            const float wS = 1.0f - sm((base - v5Params.sLo) / v5Params.sSpan);
            const float wH = sm((base - v5Params.hLo) / v5Params.hSpan);
            gain = std::exp2(v5Params.sCoeff * wS + v5Params.hCoeff * wH);
            if (unrollDisplay) {
                return basicToneV5ApplyDisplayGain(pixel, gain, v5Params.displayMix);
            }
            const float pull = std::max(0.0f, -v5Params.hCoeff * wH);
            return basicToneV5ApplyRawGain(pixel, gain, pull, wS == 0.0f || v5Params.sCoeff == 0.0f);
        } else {
            auto sm = [](float v) noexcept {
                v = std::clamp(v, 0.0f, 1.0f);
                return v * v * (3.0f - 2.0f * v);
            };
            const float shadowWeight = 1.0f - sm((base + 6.0f) / 7.0f);
            const float highlightWeight = sm((base + 1.0f) / 6.0f);
            gain = std::exp2(3.5f * shadows * shadowWeight + 3.0f * highlights * highlightWeight);
        }
        pixel.r *= gain;
        pixel.g *= gain;
        pixel.b *= gain;
        return pixel;
    }

    inline bool usesFastRawHighlightSpan() const noexcept {
        return active && v5Params.active && !unrollDisplay && v5Params.hCoeff < 0.0f;
    }

    void applyRowSpan(RGB* pixels, int count, int x0, const RowState& rs) const noexcept;
};

float basicContrastV3(float value, float amount);
// v5 contrast parameters precomputed once on CPU and shared by CPU LUT and all GPU backends.
// Slope 0.58 and fixed pivot p = 0.54 were fitted against Lightroom Classic across three
// synthetic charts and six contrast levels on both TIFF and RAW so matching slider values
// yield matching midtone pivot and contrast strength while keeping 0, p, and 1 invariant.
struct BasicContrastV5Params {
    bool active = false;
    float exponent = 1.0f;
    float pivotScale = 1.0f; // c = (p / (1 - p))^(e - 1), p = 0.54
};
BasicContrastV5Params basicContrastV5Params(float amount) noexcept;
float basicContrastV5WithParams(float value, const BasicContrastV5Params& params) noexcept;
float basicContrastV5(float value, float amount);
// Wide-gamut (ProPhoto D50) hue-preserving RGB contrast for v5: applies the scalar curve to
// max/min channels in sRGB-TRC-encoded ProPhoto RGB and interpolates the middle channel
// linearly (DNG hue-preserving tone-curve scaling), keeping neutral gray invariant to f(x).
RGB basicContrastV5ColorWithParams(
    const RGB& pixel,
    const BasicContrastV5Params& params,
    TargetGamut gamut = TargetGamut::sRGB
) noexcept;
RGB basicContrastV5Color(
    const RGB& pixel,
    float amount,
    TargetGamut gamut = TargetGamut::sRGB
);
RGB basicBlackWhiteV3(const RGB& pixel, const ToneControlsOptions& options);
RGB basicVibranceV3(const RGB& pixel, float amount);
void applyBasicBlackWhiteV3(ImageData& image, const ToneControlsOptions& options);
void applyBasicVibranceV3(ImageData& image, float amount);

struct BasicContrastV3Lut {
    static constexpr int kTableSize = 4096;
    static constexpr float kMin = 1.0f / 256.0f;
    static constexpr float kMax = 255.0f / 256.0f;
    static constexpr float kSpan = kMax - kMin;
    static constexpr float kScale = static_cast<float>(kTableSize) / kSpan;

    bool active = false;
    float exponent = 1.0f;
    std::array<float, kTableSize + 1> table{};

    explicit BasicContrastV3Lut(float amount) {
        if (amount == 0.0f) return;
        active = true;
        exponent = std::exp2(std::clamp(amount, -1.0f, 1.0f) * 0.75f);
        const double expD = static_cast<double>(exponent);
        for (int i = 0; i <= kTableSize; ++i) {
            const double v = static_cast<double>(kMin) + (static_cast<double>(i) / kTableSize) * kSpan;
            const double low = std::pow(v, expD);
            const double high = std::pow(1.0 - v, expD);
            table[i] = static_cast<float>(low / (low + high));
        }
    }

    inline float apply(float value) const noexcept {
        if (!active || value <= 0.0f || value >= 1.0f) return value;
        if (value >= kMin && value <= kMax) {
            const float scaled = (value - kMin) * kScale;
            const int idx = std::min(kTableSize - 1, static_cast<int>(scaled));
            const float frac = scaled - static_cast<float>(idx);
            return table[idx] + (table[idx + 1] - table[idx]) * frac;
        }
        const float low = std::pow(value, exponent);
        const float high = std::pow(1.0f - value, exponent);
        return low / (low + high);
    }
};

struct BasicContrastV5Lut {
    static constexpr int kTableSize = 4096;
    static constexpr float kMin = 1.0f / 256.0f;
    static constexpr float kMax = 255.0f / 256.0f;
    static constexpr float kSpan = kMax - kMin;
    static constexpr float kScale = static_cast<float>(kTableSize) / kSpan;

    bool active = false;
    BasicContrastV5Params params{};
    std::array<float, kTableSize + 1> table{};

    explicit BasicContrastV5Lut(float amount) {
        params = basicContrastV5Params(amount);
        if (!params.active) return;
        active = true;
        const double expD = static_cast<double>(params.exponent);
        const double cD = static_cast<double>(params.pivotScale);
        for (int i = 0; i <= kTableSize; ++i) {
            const double v = static_cast<double>(kMin) + (static_cast<double>(i) / kTableSize) * kSpan;
            const double low = std::pow(v, expD);
            const double high = cD * std::pow(1.0 - v, expD);
            table[i] = static_cast<float>(low / (low + high));
        }
    }

    inline float apply(float value) const noexcept {
        if (!active || value <= 0.0f || value >= 1.0f) return value;
        if (value >= kMin && value <= kMax) {
            const float scaled = (value - kMin) * kScale;
            const int idx = std::min(kTableSize - 1, static_cast<int>(scaled));
            const float frac = scaled - static_cast<float>(idx);
            return table[idx] + (table[idx + 1] - table[idx]) * frac;
        }
        return basicContrastV5WithParams(value, params);
    }

    inline RGB applyColor(
        const RGB& pixel,
        const simd::SrgbTransferLut& srgbLut = simd::SrgbTransferLut::instance(),
        TargetGamut gamut = TargetGamut::sRGB
    ) const noexcept {
        if (!active) return pixel;
        if (pixel.r == pixel.g && pixel.g == pixel.b) {
            const float v = apply(pixel.r);
            return RGB(v, v, v);
        }
        if (gamut == TargetGamut::ProPhotoRGB) {
            const float mx = std::max({pixel.r, pixel.g, pixel.b});
            const float mn = std::min({pixel.r, pixel.g, pixel.b});
            const float a = apply(mx);
            const float b = apply(mn);
            const float span = mx - mn;
            if (!(span > 0.0f)) return RGB(a, a, a);
            const float scale = (a - b) / span;
            return RGB(b + (pixel.r - mn) * scale, b + (pixel.g - mn) * scale, b + (pixel.b - mn) * scale);
        }
        // DisplayP3 -> ProPhoto has a small negative entry (fwd[2][0] ~= -0.00127), so saturated
        // P3 reds can produce slightly negative ProPhoto blue; route DisplayP3 and out-of-[0,1]
        // pixels through the exact signed-TRC path. sRGB and AdobeRGB have strictly non-negative
        // forward matrices with row sums 1, so [0,1] inputs stay in [0,1] for the LUT fast path.
        if (gamut == TargetGamut::DisplayP3 ||
            !(pixel.r >= 0.0f && pixel.r <= 1.0f &&
              pixel.g >= 0.0f && pixel.g <= 1.0f &&
              pixel.b >= 0.0f && pixel.b <= 1.0f)) {
            return basicContrastV5ColorWithParams(pixel, params, gamut);
        }
        auto dec01 = [&](float x) noexcept -> float {
            if (x <= simd::SrgbTransferLut::kDecodeKnee) return x * (1.0f / 12.92f);
            const float s = (x - simd::SrgbTransferLut::kDecodeKnee) * simd::SrgbTransferLut::kDecodeScale;
            const int i = std::min(simd::SrgbTransferLut::kSize - 1, static_cast<int>(s));
            const float lo = srgbLut.decodeTable[static_cast<size_t>(i)];
            return lo + (srgbLut.decodeTable[static_cast<size_t>(i + 1)] - lo) * (s - static_cast<float>(i));
        };
        auto enc01 = [&](float x) noexcept -> float {
            if (x <= simd::SrgbTransferLut::kEncodeKnee) return x * 12.92f;
            const float s = (std::sqrt(x) - simd::SrgbTransferLut::kEncodeSqrtMin) * simd::SrgbTransferLut::kEncodeSqrtScale;
            const int i = std::clamp(static_cast<int>(s), 0, simd::SrgbTransferLut::kSize - 1);
            const float lo = srgbLut.encodeSqrtTable[static_cast<size_t>(i)];
            return lo + (srgbLut.encodeSqrtTable[static_cast<size_t>(i + 1)] - lo) * (s - static_cast<float>(i));
        };
        auto encSigned = [&](float x) noexcept -> float {
            const float a = std::abs(x);
            const float enc = (a <= 1.0f) ? enc01(a) : encodeSrgbWorkingTrc(a);
            return x < 0.0f ? -enc : enc;
        };
        const auto& fwd = targetToProPhotoMatrix(gamut);
        const auto& inv = proPhotoToTargetMatrix(gamut);
        const RGB lin(dec01(pixel.r), dec01(pixel.g), dec01(pixel.b));
        const RGB ppRaw = applyGamutMat3(lin, fwd);
        const RGB d(enc01(std::min(1.0f, ppRaw.r)), enc01(std::min(1.0f, ppRaw.g)), enc01(std::min(1.0f, ppRaw.b)));
        const float mx = std::max({d.r, d.g, d.b});
        const float mn = std::min({d.r, d.g, d.b});
        const float a = apply(mx);
        const float b = apply(mn);
        RGB dp(a, a, a);
        const float span = mx - mn;
        if (span > 0.0f) {
            const float scale = (a - b) / span;
            dp = RGB(b + (d.r - mn) * scale, b + (d.g - mn) * scale, b + (d.b - mn) * scale);
        }
        const RGB ppOut(dec01(dp.r), dec01(dp.g), dec01(dp.b));
        const RGB linOut = applyGamutMat3(ppOut, inv);
        return RGB(encSigned(linOut.r), encSigned(linOut.g), encSigned(linOut.b));
    }
};

struct BasicBlackWhiteV3Prepared {
    bool active = false;
    bool blackNeg = false;
    bool blackPos = false;
    bool whiteNeg = false;
    bool whitePos = false;
    float blackNegVal = 0.0f;
    float blackNegScale = 1.0f;
    float blackPosPow = 0.0f;
    float whitePoint = 0.0f;
    float whitePosGain = 0.0f;

    explicit BasicBlackWhiteV3Prepared(const ToneControlsOptions& options) {
        if (options.blackPoint == 0.0f && options.whitePoint == 0.0f) return;
        active = true;
        if (options.blackPoint < 0.0f) {
            blackNeg = true;
            blackNegVal = 0.24f * options.blackPoint * options.blackPoint;
            blackNegScale = 1.0f / (1.0f - blackNegVal);
        } else if (options.blackPoint > 0.0f) {
            blackPos = true;
            blackPosPow = std::pow(options.blackPoint, 1.4f);
        }
        if (options.whitePoint < 0.0f) {
            whiteNeg = true;
            whitePoint = options.whitePoint;
        } else if (options.whitePoint > 0.0f) {
            whitePos = true;
            whitePosGain = 0.18f * std::pow(options.whitePoint, 1.4f);
        }
    }

    inline RGB apply(const RGB& pixel) const noexcept {
        if (!active) return pixel;
        auto lum = [](const RGB& p) {
            return p.g + 0.2126f * (p.r - p.g) + 0.0722f * (p.b - p.g);
        };
        RGB result = pixel;
        if (blackNeg) {
            result = RGB(
                (result.r - blackNegVal) * blackNegScale,
                (result.g - blackNegVal) * blackNegScale,
                (result.b - blackNegVal) * blackNegScale);
        } else if (blackPos) {
            const float y = std::clamp(lum(result), 0.0f, 1.0f);
            const float o = 1.0f - y;
            const float o2 = o * o;
            const float o7 = o2 * o2 * o2 * o;
            const float black = blackPosPow * (0.15f * (1.0f - std::exp(-y / 0.06f)) + 0.01f * o7);
            result = RGB(
                result.r * (1.0f - black) + black,
                result.g * (1.0f - black) + black,
                result.b * (1.0f - black) + black);
        }
        if (whiteNeg) {
            const float y = std::max(0.0f, lum(result));
            const float scale = 1.0f / (1.0f - 0.18f * whitePoint * y);
            result.r *= scale;
            result.g *= scale;
            result.b *= scale;
        } else if (whitePos) {
            const float y = std::max(0.0f, lum(result));
            if (y > 0.0f) {
                const float t = std::clamp(y / 0.8f, 0.0f, 1.0f);
                const float scale = 1.0f + whitePosGain * (t * t * (3.0f - 2.0f * t)) / y;
                result.r *= scale;
                result.g *= scale;
                result.b *= scale;
            }
        }
        return result;
    }
};

}
