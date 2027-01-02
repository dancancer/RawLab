#pragma once

#include "base/simd_float.h"
#include "domain/color/photo_gamut.h"
#include "domain/tone/photo_tone_curve.h"
#include "sony2fuji/common.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace sony2fuji {

// 保持色相的一维曲线作用：最大与最小分量各过一次曲线，中间分量保持相对位置；曲线下降使 a < c 时不交换或排序
template <typename EvalFn>
inline RGB applyHuePreservingCurve1D(const RGB& d, EvalFn&& fn) noexcept {
    const float mx = std::max({d.r, d.g, d.b});
    const float mn = std::min({d.r, d.g, d.b});
    const float a = fn(mx);
    const float span = mx - mn;
    if (!(span > 1e-9f)) {
        return RGB(a, a, a);
    }
    const float c = fn(mn);
    const float scale = (a - c) / span;
    return RGB(
        c + (d.r - mn) * scale,
        c + (d.g - mn) * scale,
        c + (d.b - mn) * scale
    );
}

// 优化饱和度小于 100 时白色曲线使用的只改明度结果（权重 0.30 / 0.59 / 0.11 与 [0,1]^3 边界收缩）
inline RGB clipHuePreservingLumaColor(RGB c) noexcept {
    constexpr float kWr = 0.30f;
    constexpr float kWg = 0.59f;
    constexpr float kWb = 0.11f;
    const float l = kWr * c.r + kWg * c.g + kWb * c.b;
    const float n = std::min({c.r, c.g, c.b});
    if (n < 0.0f && (l - n) > 1e-12f) {
        const float k = l / (l - n);
        c.r = l + (c.r - l) * k;
        c.g = l + (c.g - l) * k;
        c.b = l + (c.b - l) * k;
    }
    const float x = std::max({c.r, c.g, c.b});
    if (x > 1.0f && (x - l) > 1e-12f) {
        const float k = (1.0f - l) / (x - l);
        c.r = l + (c.r - l) * k;
        c.g = l + (c.g - l) * k;
        c.b = l + (c.b - l) * k;
    }
    return RGB(
        std::clamp(c.r, 0.0f, 1.0f),
        std::clamp(c.g, 0.0f, 1.0f),
        std::clamp(c.b, 0.0f, 1.0f)
    );
}

template <typename EvalFn>
inline RGB applyHuePreservingMasterCurve(const RGB& d, EvalFn&& fn, float refineSaturation) noexcept {
    const float alpha = std::clamp(refineSaturation, 0.0f, 100.0f) * 0.01f;
    if (alpha >= 0.999999f) {
        return applyHuePreservingCurve1D(d, fn);
    }
    constexpr float kWr = 0.30f;
    constexpr float kWg = 0.59f;
    constexpr float kWb = 0.11f;
    const float dl = kWr * (fn(d.r) - d.r) + kWg * (fn(d.g) - d.g) + kWb * (fn(d.b) - d.b);
    const RGB dLum = clipHuePreservingLumaColor(RGB(d.r + dl, d.g + dl, d.b + dl));
    if (alpha <= 0.000001f) {
        return dLum;
    }
    const RGB dHue = applyHuePreservingCurve1D(d, fn);
    return RGB(
        dLum.r + (dHue.r - dLum.r) * alpha,
        dLum.g + (dHue.g - dLum.g) * alpha,
        dLum.b + (dHue.b - dLum.b) * alpha
    );
}

// 在 sRGB 编码的 ProPhoto 工作空间依次执行：参数曲线 -> 白色曲线（含优化饱和度）-> 红绿蓝分通道曲线
inline RGB applyHuePreservingCurvesInWorkingProPhoto(
    RGB d,
    const ToneCurveParametricLut& paramLut,
    const ToneCurveLut& masterLut,
    float refineSaturation,
    const std::array<ToneCurveLut, 3>& channelLuts
) noexcept {
    if (paramLut.active) {
        d = applyHuePreservingCurve1D(d, [&](float v) noexcept { return paramLut.apply(v); });
    }
    if (masterLut.active) {
        d = applyHuePreservingMasterCurve(d, [&](float v) noexcept { return masterLut.apply(v); }, refineSaturation);
    }
    if (channelLuts[0].active) d.r = channelLuts[0].apply(d.r);
    if (channelLuts[1].active) d.g = channelLuts[1].apply(d.g);
    if (channelLuts[2].active) d.b = channelLuts[2].apply(d.b);
    return d;
}

// 红绿蓝通道曲线均未开启时的中性灰一维短路：不做色域矩阵往返，直接返回三通道完全相等的值
inline float applyHuePreservingNeutralGray1D(
    float v,
    const ToneCurveParametricLut& paramLut,
    const ToneCurveLut& masterLut,
    bool clampOutput01
) noexcept {
    if (paramLut.active) v = paramLut.apply(v);
    if (masterLut.active) v = masterLut.apply(v);
    if (clampOutput01) v = std::clamp(v, 0.0f, 1.0f);
    return v;
}

// 精确有符号工作 TRC 路径（覆盖 DisplayP3、越界无界像素与独立校验）
inline RGB applyHuePreservingToneCurvesExact(
    const RGB& pixel,
    const ToneCurveParametricLut& paramLut,
    const ToneCurveLut& masterLut,
    float refineSaturation,
    const std::array<ToneCurveLut, 3>& channelLuts,
    TargetGamut gamut,
    bool clampOutput01 = false
) noexcept {
    const bool anyActive = paramLut.active || masterLut.active ||
        channelLuts[0].active || channelLuts[1].active || channelLuts[2].active;
    if (!anyActive) return pixel;
    if (!channelLuts[0].active && !channelLuts[1].active && !channelLuts[2].active &&
        std::isfinite(pixel.r) && pixel.r == pixel.g && pixel.g == pixel.b) {
        const float v = applyHuePreservingNeutralGray1D(pixel.r, paramLut, masterLut, clampOutput01);
        return RGB(v, v, v);
    }

    RGB out = pixel;
    if (gamut == TargetGamut::ProPhotoRGB) {
        out = applyHuePreservingCurvesInWorkingProPhoto(
            pixel, paramLut, masterLut, refineSaturation, channelLuts);
    } else {
        const auto& fwd = targetToProPhotoMatrix(gamut);
        const auto& inv = proPhotoToTargetMatrix(gamut);
        const RGB lin(
            decodeSrgbWorkingTrc(pixel.r),
            decodeSrgbWorkingTrc(pixel.g),
            decodeSrgbWorkingTrc(pixel.b));
        const RGB pp = applyGamutMat3(lin, fwd);
        const RGB d(
            encodeSrgbWorkingTrc(pp.r),
            encodeSrgbWorkingTrc(pp.g),
            encodeSrgbWorkingTrc(pp.b));
        const RGB dp = applyHuePreservingCurvesInWorkingProPhoto(
            d, paramLut, masterLut, refineSaturation, channelLuts);
        const RGB ppOut(
            decodeSrgbWorkingTrc(dp.r),
            decodeSrgbWorkingTrc(dp.g),
            decodeSrgbWorkingTrc(dp.b));
        const RGB linOut = applyGamutMat3(ppOut, inv);
        out = RGB(
            encodeSrgbWorkingTrc(linOut.r),
            encodeSrgbWorkingTrc(linOut.g),
            encodeSrgbWorkingTrc(linOut.b));
    }
    if (clampOutput01) {
        out.r = std::clamp(out.r, 0.0f, 1.0f);
        out.g = std::clamp(out.g, 0.0f, 1.0f);
        out.b = std::clamp(out.b, 0.0f, 1.0f);
    }
    return out;
}

// 像素循环查表快速路径（与 BasicContrastV5Lut::applyColor 对齐，非活跃时逐字节保持不变）
inline RGB applyHuePreservingToneCurvesPixel(
    const RGB& pixel,
    const ToneCurveParametricLut& paramLut,
    const ToneCurveLut& masterLut,
    float refineSaturation,
    const std::array<ToneCurveLut, 3>& channelLuts,
    const simd::SrgbTransferLut& srgbLut,
    TargetGamut gamut,
    bool clampOutput01 = false
) noexcept {
    const bool anyActive = paramLut.active || masterLut.active ||
        channelLuts[0].active || channelLuts[1].active || channelLuts[2].active;
    if (!anyActive) return pixel;
    if (!channelLuts[0].active && !channelLuts[1].active && !channelLuts[2].active &&
        std::isfinite(pixel.r) && pixel.r == pixel.g && pixel.g == pixel.b) {
        const float v = applyHuePreservingNeutralGray1D(pixel.r, paramLut, masterLut, clampOutput01);
        return RGB(v, v, v);
    }

    if (gamut == TargetGamut::ProPhotoRGB ||
        gamut == TargetGamut::DisplayP3 ||
        !(pixel.r >= 0.0f && pixel.r <= 1.0f &&
          pixel.g >= 0.0f && pixel.g <= 1.0f &&
          pixel.b >= 0.0f && pixel.b <= 1.0f)) {
        return applyHuePreservingToneCurvesExact(
            pixel, paramLut, masterLut, refineSaturation, channelLuts, gamut, clampOutput01);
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
    const RGB d(
        enc01(std::min(1.0f, ppRaw.r)),
        enc01(std::min(1.0f, ppRaw.g)),
        enc01(std::min(1.0f, ppRaw.b)));
    const RGB dp = applyHuePreservingCurvesInWorkingProPhoto(
        d, paramLut, masterLut, refineSaturation, channelLuts);
    const RGB ppOut(dec01(dp.r), dec01(dp.g), dec01(dp.b));
    const RGB linOut = applyGamutMat3(ppOut, inv);
    RGB out(encSigned(linOut.r), encSigned(linOut.g), encSigned(linOut.b));
    if (clampOutput01) {
        out.r = std::clamp(out.r, 0.0f, 1.0f);
        out.g = std::clamp(out.g, 0.0f, 1.0f);
        out.b = std::clamp(out.b, 0.0f, 1.0f);
    }
    return out;
}

}
