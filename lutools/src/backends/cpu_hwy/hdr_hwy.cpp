#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "backends/cpu_hwy/hdr_hwy.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>
#include <hwy/contrib/math/math-inl.h>

#include "backends/cpu_hwy/hdr_hwy.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

HWY_BEFORE_NAMESPACE();
namespace sony2fuji::hdr_hwy::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

constexpr size_t kMaxLanes = 64;

template <class D, class V>
HWY_INLINE V FastAccurateExp2(D d, V x) {
    // 1-ULP SIMD exp2(x) over [-126, 128) using extended-precision ln(2) split,
    // preserving overflow (+Inf for x >= 128), underflow (0 for x < -126), and NaN.
    const auto kMinExp = hn::Set(d, -126.0f);
    const auto kMaxSafeExp = hn::Set(d, 127.9f);
    const auto kOverflowExp = hn::Set(d, 128.0f);
    const auto kInf = hn::Set(d, std::numeric_limits<float>::infinity());

    const auto xClamped = hn::Min(hn::Max(x, kMinExp), kMaxSafeExp);
    const auto qf = hn::Round(xClamped);
    const hn::Rebind<int32_t, D> di32;
    const auto q = hn::ConvertTo(di32, qf);
    const auto xFrac = hn::Sub(xClamped, qf);
    const auto kLn2Hi = hn::Set(d, 0.693145751953125f);
    const auto kLn2Lo = hn::Set(d, 1.428606765330187045e-6f);
    const auto r = hn::MulAdd(xFrac, kLn2Lo, hn::Mul(xFrac, kLn2Hi));

    const auto c0 = hn::Set(d, +1.0f);
    const auto c1 = hn::Set(d, +0.5f);
    const auto c2 = hn::Set(d, +0.166666671633720397949219f);
    const auto c3 = hn::Set(d, +0.0416664853692054748535156f);
    const auto c4 = hn::Set(d, +0.00833336077630519866943359f);
    const auto c5 = hn::Set(d, +0.00139304355252534151077271f);
    const auto c6 = hn::Set(d, +0.000198527617612853646278381f);
    const auto inner = hn::MulAdd(hn::MulAdd(hn::MulAdd(hn::MulAdd(hn::MulAdd(
        hn::MulAdd(c6, r, c5), r, c4), r, c3), r, c2), r, c1), r, c0);
    const auto mant = hn::MulAdd(inner, r, c0);

    const auto halfQ = hn::ShiftRight<1>(q);
    const auto remQ = hn::Sub(q, halfQ);
    const auto kBias = hn::Set(di32, 0x7F);
    const auto pow1 = hn::BitCast(d, hn::ShiftLeft<23>(hn::Add(halfQ, kBias)));
    const auto pow2 = hn::BitCast(d, hn::ShiftLeft<23>(hn::Add(remQ, kBias)));
    const auto y = hn::Mul(hn::Mul(mant, pow1), pow2);

    auto res = hn::IfThenElseZero(hn::Ge(x, kMinExp), y);
    res = hn::IfThenElse(hn::Ge(x, kOverflowExp), kInf, res);
    return hn::IfThenElse(hn::IsNaN(x), x, res);
}

template <class D, class V>
HWY_INLINE V LuminanceVec(D d, V r, V g, V b) {
    // Non-FMA left-to-right addition matching `(.2126f * r + .7152f * g) + .0722f * b`.
    const auto kR = hn::Set(d, 0.2126f);
    const auto kG = hn::Set(d, 0.7152f);
    const auto kB = hn::Set(d, 0.0722f);
    return hn::Add(hn::Add(hn::Mul(kR, r), hn::Mul(kG, g)), hn::Mul(kB, b));
}

template <class D, class V>
HWY_INLINE V SmoothVec(D d, V value, float low, float high) {
    const auto vZero = hn::Zero(d);
    const auto vOne = hn::Set(d, 1.0f);
    const auto vTwo = hn::Set(d, 2.0f);
    const auto vThree = hn::Set(d, 3.0f);
    const auto vLow = hn::Set(d, low);
    const auto vInvSpan = hn::Set(d, 1.0f / (high - low));
    const auto rawT = hn::Mul(hn::Sub(value, vLow), vInvSpan);
    const auto t = hn::Min(hn::Max(rawT, vZero), vOne);
    return hn::Mul(hn::Mul(t, t), hn::Sub(vThree, hn::Mul(vTwo, t)));
}

template <class D, class V>
HWY_INLINE void ApplyDisplayP3Matrix(D d, V& r, V& g, V& b) {
    const auto r0 = hn::Mul(hn::Set(d, 0.8225929f), r);
    const auto r1 = hn::Mul(hn::Set(d, 0.1775339f), g);
    const auto g0 = hn::Mul(hn::Set(d, 0.0331995f), r);
    const auto g1 = hn::Mul(hn::Set(d, 0.9667835f), g);
    const auto b0 = hn::Mul(hn::Set(d, 0.0170854f), r);
    const auto b1 = hn::Mul(hn::Set(d, 0.0723957f), g);
    const auto b2 = hn::Mul(hn::Set(d, 0.9103015f), b);
    r = hn::Add(r0, r1);
    g = hn::Add(g0, g1);
    b = hn::Add(hn::Add(b0, b1), b2);
}

template <class D, class V>
HWY_INLINE hn::VFromD<hn::Rebind<uint8_t, D>> SrgbFloatToUInt8Vec(D d, V value) {
    const auto vZero = hn::Zero(d);
    const auto vOne = hn::Set(d, 1.0f);
    const auto vKnee = hn::Set(d, 0.0031308f);
    const auto v1292 = hn::Set(d, 12.92f);
    const auto v1055 = hn::Set(d, 1.055f);
    const auto v0055 = hn::Set(d, 0.055f);
    const auto vInv24 = hn::Set(d, 1.0f / 2.4f);
    const auto v255 = hn::Set(d, 255.0f);

    // Clamp NaN/<=0 to 0 and >=1 to 1 (`Gt(NaN, 0)` is false -> becomes 0).
    const auto clamped = hn::IfThenElse(hn::Gt(value, vZero), hn::Min(value, vOne), vZero);
    const auto low = hn::Mul(clamped, v1292);
    const auto safeLin = hn::Max(clamped, vKnee);
    const auto powVal = FastAccurateExp2(d, hn::Mul(hn::Log2(d, safeLin), vInv24));
    const auto high = hn::Sub(hn::Mul(v1055, powVal), v0055);
    const auto srgb = hn::IfThenElse(hn::Le(clamped, vKnee), low, high);
    const auto scaled = hn::Min(hn::Max(hn::Round(hn::Mul(srgb, v255)), vZero), v255);
    const hn::Rebind<int32_t, D> di32;
    const hn::Rebind<uint8_t, D> du8;
    return hn::DemoteTo(du8, hn::ConvertTo(di32, scaled));
}

bool AllFiniteRgbImpl(const RGB* pixels, size_t count) {
    if (!pixels || count == 0) return true;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    const DF df;
    const size_t N = hn::Lanes(df);
    const float* ptr = reinterpret_cast<const float*>(pixels);
    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, ptr + i * 3, r, g, b);
        const auto finiteMask = hn::And(hn::IsFinite(r), hn::And(hn::IsFinite(g), hn::IsFinite(b)));
        if (!hn::AllTrue(df, finiteMask)) return false;
    }
    for (; i < count; ++i) {
        const auto& p = pixels[i];
        if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) return false;
    }
    return true;
}

bool ValidateAndMaxLumaImpl(const RGB* pixels, size_t count, float& outMaxLuma) {
    if (!pixels || count == 0) return true;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    const DF df;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);
    const float* ptr = reinterpret_cast<const float*>(pixels);
    auto vMax = hn::Set(df, outMaxLuma);
    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, ptr + i * 3, r, g, b);
        const auto y = LuminanceVec(df, r, g, b);
        const auto ok = hn::And(
            hn::And(hn::IsFinite(r), hn::IsFinite(g)),
            hn::And(hn::IsFinite(b), hn::IsFinite(y)));
        if (!hn::AllTrue(df, ok)) return false;
        vMax = hn::Max(vMax, y);
    }
    float peak = std::max(outMaxLuma, hn::ReduceMax(df, vMax));
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmp[kMaxLanes]{};
        std::copy_n(pixels + i, rem, tmp);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmp), r, g, b);
        const auto y = LuminanceVec(df, r, g, b);
        alignas(64) float yBuf[kMaxLanes]{};
        hn::StoreU(y, df, yBuf);
        for (size_t k = 0; k < rem; ++k) {
            const auto& p = pixels[i + k];
            const float yk = yBuf[k];
            if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b) || !std::isfinite(yk)) {
                return false;
            }
            peak = std::max(peak, yk);
        }
    }
    outMaxLuma = peak;
    return true;
}

bool MaxRgbChannelImpl(const RGB* pixels, size_t count, float& outMax) {
    if (!pixels || count == 0) return true;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    const DF df;
    const size_t N = hn::Lanes(df);
    const float* ptr = reinterpret_cast<const float*>(pixels);
    auto vMax = hn::Set(df, outMax);
    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, ptr + i * 3, r, g, b);
        const auto ok = hn::And(hn::IsFinite(r), hn::And(hn::IsFinite(g), hn::IsFinite(b)));
        if (!hn::AllTrue(df, ok)) return false;
        vMax = hn::Max(vMax, hn::Max(r, hn::Max(g, b)));
    }
    float peak = std::max(outMax, hn::ReduceMax(df, vMax));
    for (; i < count; ++i) {
        const auto& p = pixels[i];
        if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) {
            return false;
        }
        peak = std::max({peak, p.r, p.g, p.b});
    }
    outMax = peak;
    return true;
}

void ApplyExposureWbImpl(
    const RGB* src,
    RGB* dst,
    size_t count,
    float scaleR,
    float scaleG,
    float scaleB
) {
    if (!src || !dst || count == 0) return;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    const DF df;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);
    const auto vSR = hn::Set(df, scaleR);
    const auto vSG = hn::Set(df, scaleG);
    const auto vSB = hn::Set(df, scaleB);
    const float* srcPtr = reinterpret_cast<const float*>(src);
    float* dstPtr = reinterpret_cast<float*>(dst);

    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, srcPtr + i * 3, r, g, b);
        r = hn::Mul(r, vSR);
        g = hn::Mul(g, vSG);
        b = hn::Mul(b, vSB);
        hn::StoreInterleaved3(r, g, b, df, dstPtr + i * 3);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmp[kMaxLanes]{};
        std::copy_n(src + i, rem, tmp);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmp), r, g, b);
        r = hn::Mul(r, vSR);
        g = hn::Mul(g, vSG);
        b = hn::Mul(b, vSB);
        hn::StoreInterleaved3(r, g, b, df, reinterpret_cast<float*>(tmp));
        std::copy_n(tmp, rem, dst + i);
    }
}

void ApplyToneHdrImpl(
    RGB* pixels,
    size_t count,
    float contrast,
    float highlights,
    float shadows,
    float saturation
) {
    if (!pixels || count == 0) return;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    const DF df;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);
    const bool hasTone = (contrast != 0.0f || highlights != 0.0f || shadows != 0.0f);
    const bool hasContrast = (contrast != 0.0f);
    const bool hasSat = (saturation != 0.0f);
    if (!hasTone && !hasSat) return;

    const auto vZero = hn::Zero(df);
    const auto vOne = hn::Set(df, 1.0f);
    const auto v018 = hn::Set(df, 0.18f);
    const auto vMinNorm = hn::Set(df, 1e-37f);
    const auto vNegBig = hn::Set(df, -1e9f);
    const auto vContrastPow = hn::Set(df, hasContrast ? std::exp2(contrast / 100.0f) : 1.0f);
    const auto v002 = hn::Set(df, 0.02f);
    const auto vHL = hn::Set(df, highlights);
    const auto vSH = hn::Set(df, shadows);
    const auto vSatFactor = hn::Set(df, 1.0f + saturation / 100.0f);

    auto processVec = [&](VF& r, VF& g, VF& b) {
        if (hasTone) {
            const auto y = LuminanceVec(df, r, g, b);
            const auto yPos = hn::Gt(y, vZero);
            const auto safeY = hn::IfThenElse(yPos, y, vOne);
            auto target = safeY;
            if (hasContrast) {
                const auto logRatio = hn::Log2(df, hn::Div(safeY, v018));
                target = hn::Mul(v018, FastAccurateExp2(df, hn::Mul(logRatio, vContrastPow)));
            }
            const auto targetPos = hn::Gt(target, vZero);
            const auto stops = hn::IfThenElse(
                targetPos,
                hn::Log2(df, hn::Max(target, vMinNorm)),
                vNegBig);
            const auto hlW = SmoothVec(df, stops, -2.0f, 1.0f);
            const auto shW = hn::Sub(vOne, SmoothVec(df, stops, -5.0f, -1.0f));
            const auto expArg = hn::Mul(v002, hn::Add(hn::Mul(vHL, hlW), hn::Mul(vSH, shW)));
            target = hn::Mul(target, FastAccurateExp2(df, expArg));
            const auto scale = hn::IfThenElse(yPos, hn::Div(target, safeY), vOne);
            r = hn::Mul(r, scale);
            g = hn::Mul(g, scale);
            b = hn::Mul(b, scale);
        }
        if (hasSat) {
            const auto gray = LuminanceVec(df, r, g, b);
            r = hn::Add(gray, hn::Mul(hn::Sub(r, gray), vSatFactor));
            g = hn::Add(gray, hn::Mul(hn::Sub(g, gray), vSatFactor));
            b = hn::Add(gray, hn::Mul(hn::Sub(b, gray), vSatFactor));
        }
    };

    float* ptr = reinterpret_cast<float*>(pixels);
    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, ptr + i * 3, r, g, b);
        processVec(r, g, b);
        hn::StoreInterleaved3(r, g, b, df, ptr + i * 3);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmp[kMaxLanes]{};
        std::copy_n(pixels + i, rem, tmp);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmp), r, g, b);
        processVec(r, g, b);
        hn::StoreInterleaved3(r, g, b, df, reinterpret_cast<float*>(tmp));
        std::copy_n(tmp, rem, pixels + i);
    }
}

void ApplyHdrGradeImpl(
    RGB* pixels,
    size_t count,
    float blending,
    float balance,
    const float lum[4],
    const float coeffR[4],
    const float coeffG[4],
    const float coeffB[4]
) {
    if (!pixels || count == 0) return;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    const DF df;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);

    const bool defaultCurve = (blending == 50.0f && balance == 0.0f);
    const float shift = 1.5f * (balance / 100.0f);
    const float scale = 0.10f + 1.80f * (blending / 100.0f);
    const float shLow = -3.75f - 1.25f * scale;
    const float shHigh = -3.75f + 1.25f * scale;
    const float hiLow = -1.0f * scale;
    const float hiHigh = 1.0f * scale;

    const auto vZero = hn::Zero(df);
    const auto vOne = hn::Set(df, 1.0f);
    const auto vHalf = hn::Set(df, 0.5f);
    const auto vQuarter = hn::Set(df, 0.25f);
    const auto vShift = hn::Set(df, shift);

    const auto vL0 = hn::Set(df, lum[0]);
    const auto vL1 = hn::Set(df, lum[1]);
    const auto vL2 = hn::Set(df, lum[2]);
    const auto vL3 = hn::Set(df, lum[3]);

    const auto vR0 = hn::Set(df, coeffR[0]);
    const auto vR1 = hn::Set(df, coeffR[1]);
    const auto vR2 = hn::Set(df, coeffR[2]);
    const auto vR3 = hn::Set(df, coeffR[3]);

    const auto vG0 = hn::Set(df, coeffG[0]);
    const auto vG1 = hn::Set(df, coeffG[1]);
    const auto vG2 = hn::Set(df, coeffG[2]);
    const auto vG3 = hn::Set(df, coeffG[3]);

    const auto vB0 = hn::Set(df, coeffB[0]);
    const auto vB1 = hn::Set(df, coeffB[1]);
    const auto vB2 = hn::Set(df, coeffB[2]);
    const auto vB3 = hn::Set(df, coeffB[3]);

    auto processVec = [&](VF& r, VF& g, VF& b) {
        const auto y = LuminanceVec(df, r, g, b);
        const auto yPos = hn::Gt(y, vZero);
        const auto safeY = hn::IfThenElse(yPos, y, vOne);
        const auto stops = hn::Log2(df, safeY);

        VF shadows, middle, highlights;
        if (defaultCurve) {
            shadows = hn::Sub(vOne, SmoothVec(df, stops, -5.0f, -2.5f));
            highlights = SmoothVec(df, stops, -1.0f, 1.0f);
            middle = hn::Sub(hn::Sub(vOne, shadows), highlights);
        } else {
            const auto s = hn::Add(stops, vShift);
            shadows = hn::Sub(vOne, SmoothVec(df, s, shLow, shHigh));
            highlights = SmoothVec(df, s, hiLow, hiHigh);
            middle = hn::Max(vZero, hn::Sub(hn::Sub(vOne, shadows), highlights));
            const auto total = hn::Add(hn::Add(shadows, middle), highlights);
            const auto totalPos = hn::Gt(total, vZero);
            const auto safeTotal = hn::IfThenElse(totalPos, total, vOne);
            shadows = hn::IfThenElse(totalPos, hn::Div(shadows, safeTotal), shadows);
            middle = hn::IfThenElse(totalPos, hn::Div(middle, safeTotal), middle);
            highlights = hn::IfThenElse(totalPos, hn::Div(highlights, safeTotal), highlights);
        }

        const auto lumStops = hn::Mul(
            vHalf,
            hn::Add(
                hn::Add(hn::Mul(shadows, vL0), hn::Mul(middle, vL1)),
                hn::Add(hn::Mul(highlights, vL2), vL3)));
        const auto lumScale = hn::IfThenElse(
            hn::Eq(lumStops, vZero),
            vOne,
            FastAccurateExp2(df, lumStops));
        const auto yScaled = hn::Mul(y, lumScale);
        const auto factor = hn::Mul(vQuarter, yScaled);

        const auto tintR = hn::Add(hn::Add(hn::Mul(shadows, vR0), hn::Mul(middle, vR1)),
                                   hn::Add(hn::Mul(highlights, vR2), vR3));
        const auto tintG = hn::Add(hn::Add(hn::Mul(shadows, vG0), hn::Mul(middle, vG1)),
                                   hn::Add(hn::Mul(highlights, vG2), vG3));
        const auto tintB = hn::Add(hn::Add(hn::Mul(shadows, vB0), hn::Mul(middle, vB1)),
                                   hn::Add(hn::Mul(highlights, vB2), vB3));

        const auto outR = hn::Add(hn::Mul(r, lumScale), hn::Mul(factor, tintR));
        const auto outG = hn::Add(hn::Mul(g, lumScale), hn::Mul(factor, tintG));
        const auto outB = hn::Add(hn::Mul(b, lumScale), hn::Mul(factor, tintB));
        r = hn::IfThenElse(yPos, outR, r);
        g = hn::IfThenElse(yPos, outG, g);
        b = hn::IfThenElse(yPos, outB, b);
    };

    float* ptr = reinterpret_cast<float*>(pixels);
    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, ptr + i * 3, r, g, b);
        processVec(r, g, b);
        hn::StoreInterleaved3(r, g, b, df, ptr + i * 3);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmp[kMaxLanes]{};
        std::copy_n(pixels + i, rem, tmp);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmp), r, g, b);
        processVec(r, g, b);
        hn::StoreInterleaved3(r, g, b, df, reinterpret_cast<float*>(tmp));
        std::copy_n(tmp, rem, pixels + i);
    }
}

void ApplyLimitHdrLuminanceImpl(RGB* pixels, size_t count, double knee, double span) {
    if (!pixels || count == 0) return;
#if HWY_HAVE_FLOAT64
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    using DFHalf = hn::Half<DF>;
    using VHalf = hn::VFromD<DFHalf>;
    using DD = hn::Rebind<double, DFHalf>;
    const DF df;
    const DFHalf dfHalf;
    const DD dd;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);

    const auto kR = hn::Set(dd, 0.2126);
    const auto kG = hn::Set(dd, 0.7152);
    const auto kB = hn::Set(dd, 0.0722);
    const auto vKnee = hn::Set(dd, knee);
    const auto vSpan = hn::Set(dd, span);
    const auto vOne = hn::Set(dd, 1.0);

    auto limitHalf = [&](VHalf rh,
                         VHalf gh,
                         VHalf bh,
                         VHalf& outR,
                         VHalf& outG,
                         VHalf& outB) {
        const auto rd = hn::PromoteTo(dd, rh);
        const auto gd = hn::PromoteTo(dd, gh);
        const auto bd = hn::PromoteTo(dd, bh);
        const auto y = hn::Add(hn::Add(hn::Mul(kR, rd), hn::Mul(kG, gd)), hn::Mul(kB, bd));
        const auto over = hn::Gt(y, vKnee);
        const auto above = hn::Sub(y, vKnee);
        const auto compressed = hn::Add(vKnee, hn::Div(hn::Mul(vSpan, above), hn::Add(vSpan, above)));
        const auto scale = hn::IfThenElse(over, hn::Div(compressed, y), vOne);
        outR = hn::DemoteTo(dfHalf, hn::Mul(rd, scale));
        outG = hn::DemoteTo(dfHalf, hn::Mul(gd, scale));
        outB = hn::DemoteTo(dfHalf, hn::Mul(bd, scale));
    };

    auto processVec = [&](VF& r, VF& g, VF& b) {
        VHalf rLo, gLo, bLo, rHi, gHi, bHi;
        limitHalf(hn::LowerHalf(dfHalf, r), hn::LowerHalf(dfHalf, g), hn::LowerHalf(dfHalf, b), rLo, gLo, bLo);
        limitHalf(hn::UpperHalf(dfHalf, r), hn::UpperHalf(dfHalf, g), hn::UpperHalf(dfHalf, b), rHi, gHi, bHi);
        r = hn::Combine(df, rHi, rLo);
        g = hn::Combine(df, gHi, gLo);
        b = hn::Combine(df, bHi, bLo);
    };

    float* ptr = reinterpret_cast<float*>(pixels);
    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, ptr + i * 3, r, g, b);
        processVec(r, g, b);
        hn::StoreInterleaved3(r, g, b, df, ptr + i * 3);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmp[kMaxLanes]{};
        std::copy_n(pixels + i, rem, tmp);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmp), r, g, b);
        processVec(r, g, b);
        hn::StoreInterleaved3(r, g, b, df, reinterpret_cast<float*>(tmp));
        std::copy_n(tmp, rem, pixels + i);
    }
#else
    for (size_t i = 0; i < count; ++i) {
        auto& pixel = pixels[i];
        const double y = .2126 * pixel.r + .7152 * pixel.g + .0722 * pixel.b;
        if (y <= knee) continue;
        const double above = y - knee;
        const double scale = (knee + span * above / (span + above)) / y;
        pixel = {float(pixel.r * scale), float(pixel.g * scale), float(pixel.b * scale)};
    }
#endif
}

void ComputeStopsRowImpl(const RGB* src, float* dst, int width) {
    if (!src || !dst || width <= 0) return;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    const DF df;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);
    const auto vMin = hn::Set(df, 1.0f / 65536.0f);
    const float* ptr = reinterpret_cast<const float*>(src);

    auto computeVec = [&](VF r, VF g, VF b) {
        const auto y = LuminanceVec(df, r, g, b);
        const auto clamped = hn::IfThenElse(hn::Ge(y, vMin), y, hn::IfThenElse(hn::IsFinite(y), vMin, y));
        return hn::Log2(df, clamped);
    };

    const size_t count = static_cast<size_t>(width);
    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, ptr + i * 3, r, g, b);
        hn::StoreU(computeVec(r, g, b), df, dst + i);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpIn[kMaxLanes]{};
        alignas(64) float tmpOut[kMaxLanes]{};
        std::copy_n(src + i, rem, tmpIn);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmpIn), r, g, b);
        hn::StoreU(computeVec(r, g, b), df, tmpOut);
        std::copy_n(tmpOut, rem, dst + i);
    }
}

void AccumulateDownsampleBoxRowImpl(
    const RGB* srcRow,
    int dstWidth,
    const uint64_t* lefts,
    const uint64_t* rights,
    const int* firstXs,
    const int* endXs,
    double wy,
    double* rowScratch,
    double* dstAccum
) {
    if (!srcRow || dstWidth <= 0 || !lefts || !rights || !firstXs || !endXs || !rowScratch || !dstAccum) return;
    const uint64_t uDstWidth = static_cast<uint64_t>(dstWidth);
    for (int x = 0; x < dstWidth; ++x) {
        const uint64_t left = lefts[x];
        const uint64_t right = rights[x];
        const int firstX = firstXs[x];
        const int endX = endXs[x];
        double rr = 0.0, gg = 0.0, bb = 0.0;
        for (int sx = firstX; sx < endX; ++sx) {
            const uint64_t wx = std::min(right, static_cast<uint64_t>(sx + 1) * uDstWidth) -
                std::max(left, static_cast<uint64_t>(sx) * uDstWidth);
            const RGB p = srcRow[sx];
            const double w = static_cast<double>(wx);
            rr += static_cast<double>(p.r) * w;
            gg += static_cast<double>(p.g) * w;
            bb += static_cast<double>(p.b) * w;
        }
        const size_t idx = static_cast<size_t>(x) * 3;
        rowScratch[idx + 0] = rr;
        rowScratch[idx + 1] = gg;
        rowScratch[idx + 2] = bb;
    }

    const size_t total = static_cast<size_t>(dstWidth) * 3;
#if HWY_HAVE_FLOAT64
    const hn::ScalableTag<double> dd;
    const size_t ND = hn::Lanes(dd);
    const auto vWy = hn::Set(dd, wy);
    size_t i = 0;
    for (; i + ND <= total; i += ND) {
        const auto cur = hn::LoadU(dd, dstAccum + i);
        const auto rowV = hn::LoadU(dd, rowScratch + i);
        hn::StoreU(hn::Add(cur, hn::Mul(rowV, vWy)), dd, dstAccum + i);
    }
    for (; i < total; ++i) {
        dstAccum[i] += rowScratch[i] * wy;
    }
#else
    for (size_t i = 0; i < total; ++i) {
        dstAccum[i] += rowScratch[i] * wy;
    }
#endif
}

bool PackJpegHdrHalfImpl(
    const RGB* src,
    size_t count,
    bool displayP3,
    uint16_t* dstRgba16,
    float& outHeadroom
) {
    if (!src || !dstRgba16 || count == 0) {
        outHeadroom = 1.0f;
        return true;
    }
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    using DF16 = hn::Rebind<hwy::float16_t, DF>;
    using DU16 = hn::Rebind<uint16_t, DF>;
    const DF df;
    const DF16 df16;
    const DU16 du16;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);

    const auto vZero = hn::Zero(df);
    const auto vLimit = hn::Set(df, 65504.0f);
    const auto vAlpha = hn::Set(du16, uint16_t{0x3c00});
    auto vHeadroom = hn::Set(df, 1.0f);
    const float* srcPtr = reinterpret_cast<const float*>(src);

    auto packChunk = [&](VF r,
                         VF g,
                         VF b,
                         uint16_t* outPtr) -> bool {
        if (displayP3) {
            ApplyDisplayP3Matrix(df, r, g, b);
        }
        const auto fin = hn::And(hn::IsFinite(r), hn::And(hn::IsFinite(g), hn::IsFinite(b)));
        const auto rng = hn::And(
            hn::Le(hn::Abs(r), vLimit),
            hn::And(hn::Le(hn::Abs(g), vLimit), hn::Le(hn::Abs(b), vLimit)));
        if (!hn::AllTrue(df, hn::And(fin, rng))) {
            return false;
        }
        vHeadroom = hn::Max(vHeadroom, hn::Max(r, hn::Max(g, b)));
        const auto hR = hn::BitCast(du16, hn::DemoteTo(df16, hn::Max(vZero, r)));
        const auto hG = hn::BitCast(du16, hn::DemoteTo(df16, hn::Max(vZero, g)));
        const auto hB = hn::BitCast(du16, hn::DemoteTo(df16, hn::Max(vZero, b)));
        hn::StoreInterleaved4(hR, hG, hB, vAlpha, du16, outPtr);
        return true;
    };

    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, srcPtr + i * 3, r, g, b);
        if (!packChunk(r, g, b, dstRgba16 + i * 4)) return false;
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpIn[kMaxLanes]{};
        alignas(64) uint16_t tmpOut[kMaxLanes * 4]{};
        std::copy_n(src + i, rem, tmpIn);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmpIn), r, g, b);
        if (!packChunk(r, g, b, tmpOut)) return false;
        std::copy_n(tmpOut, rem * 4, dstRgba16 + i * 4);
    }
    outHeadroom = std::max(1.0f, hn::ReduceMax(df, vHeadroom));
    return true;
}

bool PackJpegSdrRgba8Impl(
    const RGB* src,
    size_t count,
    bool displayP3,
    uint8_t* dstRgba8
) {
    if (!src || !dstRgba8 || count == 0) return true;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    using DU8 = hn::Rebind<uint8_t, DF>;
    const DF df;
    const DU8 du8;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);

    const auto vAlpha = hn::Set(du8, uint8_t{255});
    const float* srcPtr = reinterpret_cast<const float*>(src);

    auto packChunk = [&](VF r,
                         VF g,
                         VF b,
                         uint8_t* outPtr) -> bool {
        if (displayP3) {
            ApplyDisplayP3Matrix(df, r, g, b);
        }
        const auto fin = hn::And(hn::IsFinite(r), hn::And(hn::IsFinite(g), hn::IsFinite(b)));
        if (!hn::AllTrue(df, fin)) {
            return false;
        }
        const auto uR = SrgbFloatToUInt8Vec(df, r);
        const auto uG = SrgbFloatToUInt8Vec(df, g);
        const auto uB = SrgbFloatToUInt8Vec(df, b);
        hn::StoreInterleaved4(uR, uG, uB, vAlpha, du8, outPtr);
        return true;
    };

    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, srcPtr + i * 3, r, g, b);
        if (!packChunk(r, g, b, dstRgba8 + i * 4)) return false;
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpIn[kMaxLanes]{};
        alignas(64) uint8_t tmpOut[kMaxLanes * 4]{};
        std::copy_n(src + i, rem, tmpIn);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmpIn), r, g, b);
        if (!packChunk(r, g, b, tmpOut)) return false;
        std::copy_n(tmpOut, rem * 4, dstRgba8 + i * 4);
    }
    return true;
}

void EncodeSdrRowRgb8Impl(const RGB* src, uint8_t* dstRgb8, int width) {
    if (!src || !dstRgb8 || width <= 0) return;
    using DF = hn::ScalableTag<float>;
    using VF = hn::VFromD<DF>;
    using DU8 = hn::Rebind<uint8_t, DF>;
    const DF df;
    const DU8 du8;
    const size_t N = hn::Lanes(df);
    assert(N <= kMaxLanes);

    const float* srcPtr = reinterpret_cast<const float*>(src);
    const size_t count = static_cast<size_t>(width);
    size_t i = 0;
    for (; i + N <= count; i += N) {
        VF r, g, b;
        hn::LoadInterleaved3(df, srcPtr + i * 3, r, g, b);
        const auto uR = SrgbFloatToUInt8Vec(df, r);
        const auto uG = SrgbFloatToUInt8Vec(df, g);
        const auto uB = SrgbFloatToUInt8Vec(df, b);
        hn::StoreInterleaved3(uR, uG, uB, du8, dstRgb8 + i * 3);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpIn[kMaxLanes]{};
        alignas(64) uint8_t tmpOut[kMaxLanes * 3]{};
        std::copy_n(src + i, rem, tmpIn);
        VF r, g, b;
        hn::LoadInterleaved3(df, reinterpret_cast<const float*>(tmpIn), r, g, b);
        const auto uR = SrgbFloatToUInt8Vec(df, r);
        const auto uG = SrgbFloatToUInt8Vec(df, g);
        const auto uB = SrgbFloatToUInt8Vec(df, b);
        hn::StoreInterleaved3(uR, uG, uB, du8, tmpOut);
        std::copy_n(tmpOut, rem * 3, dstRgb8 + i * 3);
    }
}

} // namespace sony2fuji::hdr_hwy::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace sony2fuji::hdr_hwy {

HWY_EXPORT(AllFiniteRgbImpl);
HWY_EXPORT(ValidateAndMaxLumaImpl);
HWY_EXPORT(MaxRgbChannelImpl);
HWY_EXPORT(ApplyExposureWbImpl);
HWY_EXPORT(ApplyToneHdrImpl);
HWY_EXPORT(ApplyHdrGradeImpl);
HWY_EXPORT(ApplyLimitHdrLuminanceImpl);
HWY_EXPORT(ComputeStopsRowImpl);
HWY_EXPORT(AccumulateDownsampleBoxRowImpl);
HWY_EXPORT(PackJpegHdrHalfImpl);
HWY_EXPORT(PackJpegSdrRgba8Impl);
HWY_EXPORT(EncodeSdrRowRgb8Impl);

bool allFiniteRgb(const RGB* pixels, size_t count) noexcept {
    return HWY_DYNAMIC_DISPATCH(AllFiniteRgbImpl)(pixels, count);
}

bool validateAndMaxLuma(const RGB* pixels, size_t count, float& outMaxLuma) noexcept {
    return HWY_DYNAMIC_DISPATCH(ValidateAndMaxLumaImpl)(pixels, count, outMaxLuma);
}

bool maxRgbChannel(const RGB* pixels, size_t count, float& outMax) noexcept {
    return HWY_DYNAMIC_DISPATCH(MaxRgbChannelImpl)(pixels, count, outMax);
}

void applyExposureWb(
    const RGB* src,
    RGB* dst,
    size_t count,
    float scaleR,
    float scaleG,
    float scaleB
) noexcept {
    HWY_DYNAMIC_DISPATCH(ApplyExposureWbImpl)(src, dst, count, scaleR, scaleG, scaleB);
}

void applyToneHdr(
    RGB* pixels,
    size_t count,
    float contrast,
    float highlights,
    float shadows,
    float saturation
) noexcept {
    HWY_DYNAMIC_DISPATCH(ApplyToneHdrImpl)(pixels, count, contrast, highlights, shadows, saturation);
}

void applyHdrGrade(
    RGB* pixels,
    size_t count,
    float blending,
    float balance,
    const float lum[4],
    const float coeffR[4],
    const float coeffG[4],
    const float coeffB[4]
) noexcept {
    HWY_DYNAMIC_DISPATCH(ApplyHdrGradeImpl)(pixels, count, blending, balance, lum, coeffR, coeffG, coeffB);
}

void applyLimitHdrLuminance(RGB* pixels, size_t count, double knee, double span) noexcept {
    HWY_DYNAMIC_DISPATCH(ApplyLimitHdrLuminanceImpl)(pixels, count, knee, span);
}

void computeStopsRow(const RGB* src, float* dst, int width) noexcept {
    HWY_DYNAMIC_DISPATCH(ComputeStopsRowImpl)(src, dst, width);
}

void accumulateDownsampleBoxRow(
    const RGB* srcRow,
    int dstWidth,
    const uint64_t* lefts,
    const uint64_t* rights,
    const int* firstXs,
    const int* endXs,
    double wy,
    double* rowScratch,
    double* dstAccum
) noexcept {
    HWY_DYNAMIC_DISPATCH(AccumulateDownsampleBoxRowImpl)(
        srcRow, dstWidth, lefts, rights, firstXs, endXs, wy, rowScratch, dstAccum);
}

bool packJpegHdrHalf(
    const RGB* src,
    size_t count,
    bool displayP3,
    uint16_t* dstRgba16,
    float& outHeadroom
) noexcept {
    return HWY_DYNAMIC_DISPATCH(PackJpegHdrHalfImpl)(src, count, displayP3, dstRgba16, outHeadroom);
}

bool packJpegSdrRgba8(
    const RGB* src,
    size_t count,
    bool displayP3,
    uint8_t* dstRgba8
) noexcept {
    return HWY_DYNAMIC_DISPATCH(PackJpegSdrRgba8Impl)(src, count, displayP3, dstRgba8);
}

void encodeSdrRowRgb8(const RGB* src, uint8_t* dstRgb8, int width) noexcept {
    HWY_DYNAMIC_DISPATCH(EncodeSdrRowRgb8Impl)(src, dstRgb8, width);
}

} // namespace sony2fuji::hdr_hwy
#endif
