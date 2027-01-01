#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "backends/cpu_hwy/photo_color_hwy.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>
#include <hwy/contrib/math/math-inl.h>

#include "backends/cpu_hwy/photo_color_hwy.h"
#include "domain/color/photo_rendering.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

HWY_BEFORE_NAMESPACE();
namespace sony2fuji::photo_color_hwy::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

template <class DF, class VF>
HWY_INLINE VF srgbEncodeVec(DF d, VF linear) {
    const auto vKnee = hn::Set(d, 0.0031308f);
    const auto v1292 = hn::Set(d, 12.92f);
    const auto v1055 = hn::Set(d, 1.055f);
    const auto v0055 = hn::Set(d, 0.055f);
    const auto vInv24 = hn::Set(d, 1.0f / 2.4f);
    const auto vMinSafe = hn::Set(d, 1e-12f);

    const auto low = hn::Mul(linear, v1292);
    const auto isHigh = hn::And(hn::Gt(linear, vKnee), hn::IsFinite(linear));
    const auto safeLin = hn::IfThenElse(isHigh, linear, vMinSafe);
    const auto powVal = hwy::HWY_NAMESPACE::Exp2(d, hn::Mul(hwy::HWY_NAMESPACE::Log2(d, safeLin), vInv24));
    const auto high = hn::MulSub(v1055, powVal, v0055);
    const auto encoded = hn::IfThenElse(hn::Le(linear, vKnee), low, high);
    return hn::IfThenElse(hn::IsFinite(linear), encoded, linear);
}

template <class DF, class VF>
HWY_INLINE VF srgbDecodeVec(DF d, VF encoded) {
    const auto vKnee = hn::Set(d, 0.04045f);
    const auto vInv1292 = hn::Set(d, 1.0f / 12.92f);
    const auto vInv1055 = hn::Set(d, 1.0f / 1.055f);
    const auto v0055 = hn::Set(d, 0.055f);
    const auto v24 = hn::Set(d, 2.4f);
    const auto vMinSafe = hn::Set(d, 1e-12f);
    const auto vMaxExpArg = hn::Set(d, 127.0f);
    const auto vOverflowExp = hn::Set(d, 128.0f);
    const auto vInf = hn::Set(d, std::numeric_limits<float>::infinity());

    const auto low = hn::Mul(encoded, vInv1292);
    const auto base = hn::Mul(hn::Add(encoded, v0055), vInv1055);
    const auto isHigh = hn::And(hn::Gt(encoded, vKnee), hn::IsFinite(encoded));
    const auto safeBase = hn::IfThenElse(isHigh, base, vMinSafe);
    const auto expArg = hn::Mul(hwy::HWY_NAMESPACE::Log2(d, safeBase), v24);
    const auto safeExpArg = hn::Min(expArg, vMaxExpArg);
    const auto powVal = hwy::HWY_NAMESPACE::Exp2(d, safeExpArg);
    const auto high = hn::IfThenElse(hn::Ge(expArg, vOverflowExp), vInf, powVal);
    const auto decoded = hn::IfThenElse(hn::Le(encoded, vKnee), low, high);
    return hn::IfThenElse(hn::IsFinite(encoded), decoded, encoded);
}

template <class DF, class VF>
HWY_INLINE VF neutralDisplayVec(DF d, VF linear) {
    constexpr float kGray = 0.1845f;
    constexpr float kFactor = (1.0f - kGray) / kGray;
    const auto vZero = hn::Zero(d);
    const auto vOne = hn::Set(d, 1.0f);
    const auto vGray = hn::Set(d, kGray);
    const auto vFactor = hn::Set(d, kFactor);

    const auto positive = hn::Gt(linear, vZero);
    const auto safeLin = hn::IfThenElse(positive, linear, vOne);
    const auto ratio = hn::Div(vGray, safeLin);
    const auto shoulder = hn::Mul(vFactor, hn::Mul(ratio, hn::Sqrt(ratio)));
    const auto linDisp = hn::IfThenElse(
        hn::Le(linear, vZero),
        vZero,
        hn::Div(vOne, hn::Add(vOne, shoulder)));
    const auto result = srgbEncodeVec(d, linDisp);
    return hn::IfThenElse(hn::IsNaN(linear), linear, result);
}

void applyNeutralDisplayImpl(const RGB* src, RGB* dst, size_t count, bool sceneGamutCompress, TargetGamut gamut) {
    using DF = hn::ScalableTag<float>;
    const DF d;
    const size_t lanes = hn::Lanes(d);
    auto runSimd = [&](const RGB* inPtr, RGB* outPtr, size_t n) {
        size_t i = 0;
        for (; i + lanes <= n; i += lanes) {
            hn::Vec<DF> r, g, b;
            hn::LoadInterleaved3(d, &inPtr[i].r, r, g, b);
            const auto orr = neutralDisplayVec(d, r);
            const auto og = neutralDisplayVec(d, g);
            const auto ob = neutralDisplayVec(d, b);
            hn::StoreInterleaved3(orr, og, ob, d, &outPtr[i].r);
        }
        if (i < n) {
            const size_t rem = n - i;
            alignas(64) RGB tmpIn[64]{};
            alignas(64) RGB tmpOut[64]{};
            if (lanes <= 64) {
                std::copy_n(inPtr + i, rem, tmpIn);
                hn::Vec<DF> r, g, b;
                hn::LoadInterleaved3(d, &tmpIn[0].r, r, g, b);
                hn::StoreInterleaved3(neutralDisplayVec(d, r), neutralDisplayVec(d, g), neutralDisplayVec(d, b), d, &tmpOut[0].r);
                std::copy_n(tmpOut, rem, outPtr + i);
            } else {
                for (; i < n; ++i) {
                    const RGB& p = inPtr[i];
                    outPtr[i] = RGB(neutralDisplay(p.r), neutralDisplay(p.g), neutralDisplay(p.b));
                }
            }
        }
    };

    if (!sceneGamutCompress && gamut == TargetGamut::sRGB) {
        runSimd(src, dst, count);
        return;
    }

    constexpr size_t kChunk = 256;
    alignas(64) RGB compBuf[kChunk]{};
    const bool convertTarget = (gamut != TargetGamut::sRGB);
    const auto& toTarget = srgbToTargetMatrix(gamut);
    for (size_t offset = 0; offset < count; offset += kChunk) {
        const size_t n = std::min(kChunk, count - offset);
        for (size_t j = 0; j < n; ++j) {
            RGB p = src[offset + j];
            if (convertTarget) {
                p = applyGamutMat3(p, toTarget);
            }
            compBuf[j] = sceneGamutCompress ? compressSceneGamut(p, gamut) : p;
        }
        runSimd(compBuf, dst + offset, n);
    }
}

void applySrgbEncodeImpl(const RGB* src, RGB* dst, size_t count) {
    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        hn::Vec<decltype(d)> r, g, b;
        hn::LoadInterleaved3(d, &src[i].r, r, g, b);
        const auto orr = srgbEncodeVec(d, r);
        const auto og = srgbEncodeVec(d, g);
        const auto ob = srgbEncodeVec(d, b);
        hn::StoreInterleaved3(orr, og, ob, d, &dst[i].r);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpIn[64]{};
        alignas(64) RGB tmpOut[64]{};
        if (lanes <= 64) {
            std::copy_n(src + i, rem, tmpIn);
            hn::Vec<decltype(d)> r, g, b;
            hn::LoadInterleaved3(d, &tmpIn[0].r, r, g, b);
            hn::StoreInterleaved3(srgbEncodeVec(d, r), srgbEncodeVec(d, g), srgbEncodeVec(d, b), d, &tmpOut[0].r);
            std::copy_n(tmpOut, rem, dst + i);
        } else {
            for (; i < count; ++i) {
                const RGB& p = src[i];
                dst[i] = RGB(
                    GammaConverter::applySRGBGamma(p.r),
                    GammaConverter::applySRGBGamma(p.g),
                    GammaConverter::applySRGBGamma(p.b));
            }
        }
    }
}

void applySrgbDecodeImpl(const RGB* src, RGB* dst, size_t count) {
    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        hn::Vec<decltype(d)> r, g, b;
        hn::LoadInterleaved3(d, &src[i].r, r, g, b);
        const auto orr = srgbDecodeVec(d, r);
        const auto og = srgbDecodeVec(d, g);
        const auto ob = srgbDecodeVec(d, b);
        hn::StoreInterleaved3(orr, og, ob, d, &dst[i].r);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpIn[64]{};
        alignas(64) RGB tmpOut[64]{};
        if (lanes <= 64) {
            std::copy_n(src + i, rem, tmpIn);
            hn::Vec<decltype(d)> r, g, b;
            hn::LoadInterleaved3(d, &tmpIn[0].r, r, g, b);
            hn::StoreInterleaved3(srgbDecodeVec(d, r), srgbDecodeVec(d, g), srgbDecodeVec(d, b), d, &tmpOut[0].r);
            std::copy_n(tmpOut, rem, dst + i);
        } else {
            for (; i < count; ++i) {
                const RGB& p = src[i];
                dst[i] = RGB(
                    GammaConverter::removeSRGBGamma(p.r),
                    GammaConverter::removeSRGBGamma(p.g),
                    GammaConverter::removeSRGBGamma(p.b));
            }
        }
    }
}

void applyMatrixAndLogEncodeImpl(
    const RGB* src,
    RGB* dst,
    size_t count,
    const float matrix[9],
    bool isFLog
) {
    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);

    const auto m00 = hn::Set(d, matrix[0]);
    const auto m01 = hn::Set(d, matrix[1]);
    const auto m02 = hn::Set(d, matrix[2]);
    const auto m10 = hn::Set(d, matrix[3]);
    const auto m11 = hn::Set(d, matrix[4]);
    const auto m12 = hn::Set(d, matrix[5]);
    const auto m20 = hn::Set(d, matrix[6]);
    const auto m21 = hn::Set(d, matrix[7]);
    const auto m22 = hn::Set(d, matrix[8]);

    const auto vZero = hn::Zero(d);
    const auto vOne = hn::Set(d, 1.0f);
    const auto vCut = hn::Set(d, isFLog ? 0.00089f : 0.00088899597f);
    const auto vLinScale = hn::Set(d, isFLog ? 8.735631f : 8.799461f);
    const auto vLinOff = hn::Set(d, 0.092864f);
    const auto vA = hn::Set(d, isFLog ? 0.555556f : 5.555556f);
    const auto vB = hn::Set(d, isFLog ? 0.009468f : 0.064829f);
    const auto vC = hn::Set(d, isFLog ? 0.344676f : 0.245281f);
    const auto vD = hn::Set(d, isFLog ? 0.790453f : 0.384316f);
    const auto vMinSafe = hn::Set(d, 1e-12f);

    auto encodeLogVec = [&](auto x) {
        const auto low = hn::MulAdd(vLinScale, x, vLinOff);
        const auto arg = hn::MulAdd(vA, x, vB);
        const auto safeArg = hn::IfThenElse(hn::And(hn::Ge(x, vCut), hn::IsFinite(arg)), arg, vMinSafe);
        const auto high = hn::MulAdd(vC, hwy::HWY_NAMESPACE::Log10(d, safeArg), vD);
        const auto raw = hn::IfThenElse(hn::Lt(x, vCut), low, high);
        const auto clamped = hn::Min(vOne, hn::Max(vZero, raw));
        const auto nonFiniteOrOverflow = hn::IfThenElse(
            hn::IsNaN(x), x, hn::IfThenElse(hn::Gt(x, vZero), vOne, vZero));
        return hn::IfThenElse(hn::And(hn::IsFinite(x), hn::IsFinite(arg)), clamped, nonFiniteOrOverflow);
    };

    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        hn::Vec<decltype(d)> r, g, b;
        hn::LoadInterleaved3(d, &src[i].r, r, g, b);
        const auto mr = hn::MulAdd(m00, r, hn::MulAdd(m01, g, hn::Mul(m02, b)));
        const auto mg = hn::MulAdd(m10, r, hn::MulAdd(m11, g, hn::Mul(m12, b)));
        const auto mb = hn::MulAdd(m20, r, hn::MulAdd(m21, g, hn::Mul(m22, b)));
        hn::StoreInterleaved3(encodeLogVec(mr), encodeLogVec(mg), encodeLogVec(mb), d, &dst[i].r);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpIn[64]{};
        alignas(64) RGB tmpOut[64]{};
        if (lanes <= 64) {
            std::copy_n(src + i, rem, tmpIn);
            hn::Vec<decltype(d)> r, g, b;
            hn::LoadInterleaved3(d, &tmpIn[0].r, r, g, b);
            const auto mr = hn::MulAdd(m00, r, hn::MulAdd(m01, g, hn::Mul(m02, b)));
            const auto mg = hn::MulAdd(m10, r, hn::MulAdd(m11, g, hn::Mul(m12, b)));
            const auto mb = hn::MulAdd(m20, r, hn::MulAdd(m21, g, hn::Mul(m22, b)));
            hn::StoreInterleaved3(encodeLogVec(mr), encodeLogVec(mg), encodeLogVec(mb), d, &tmpOut[0].r);
            std::copy_n(tmpOut, rem, dst + i);
        } else {
            for (; i < count; ++i) {
                const RGB& p = src[i];
                const float mr = matrix[0] * p.r + matrix[1] * p.g + matrix[2] * p.b;
                const float mg = matrix[3] * p.r + matrix[4] * p.g + matrix[5] * p.b;
                const float mb = matrix[6] * p.r + matrix[7] * p.g + matrix[8] * p.b;
                auto encScalar = [&](float v) {
                    if (std::isnan(v)) return v;
                    if (isFLog) {
                        const float rv = v < 0.00089f ? 8.735631f * v + 0.092864f
                            : 0.344676f * std::log10(0.555556f * v + 0.009468f) + 0.790453f;
                        return std::max(0.0f, std::min(1.0f, rv));
                    }
                    const float rv = v < 0.00088899597f ? 8.799461f * v + 0.092864f
                        : std::log10(v * 5.555556f + 0.064829f) * 0.245281f + 0.384316f;
                    return std::max(0.0f, std::min(1.0f, rv));
                };
                dst[i] = RGB(encScalar(mr), encScalar(mg), encScalar(mb));
            }
        }
    }
}

void applyLogDecodeAndNeutralDisplayImpl(RGB* pixels, size_t count, bool isFLog, bool sceneGamutCompress, TargetGamut gamut) {
    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const auto vCut = hn::Set(d, isFLog ? 0.100537775223865f : 0.100686685370811f);
    const auto vInvLinScale = hn::Set(d, 1.0f / (isFLog ? 8.735631f : 8.799461f));
    const auto vLinOff = hn::Set(d, 0.092864f);
    const auto vInvA = hn::Set(d, 1.0f / (isFLog ? 0.555556f : 5.555556f));
    const auto vB = hn::Set(d, isFLog ? 0.009468f : 0.064829f);
    const auto vInvC = hn::Set(d, 1.0f / (isFLog ? 0.344676f : 0.245281f));
    const auto vD = hn::Set(d, isFLog ? 0.790453f : 0.384316f);
    const auto vLog2Of10 = hn::Set(d, 3.3219280948873623f);
    const auto vMaxExpArg = hn::Set(d, 127.0f);

    auto decodeLogVec = [&](auto e) {
        const auto low = hn::Mul(hn::Sub(e, vLinOff), vInvLinScale);
        const auto expArg = hn::Mul(hn::Mul(hn::Sub(e, vD), vInvC), vLog2Of10);
        const auto safeExpArg = hn::IfThenElse(
            hn::And(hn::IsFinite(expArg), hn::Le(expArg, vMaxExpArg)),
            expArg,
            vMaxExpArg);
        const auto pow10 = hwy::HWY_NAMESPACE::Exp2(d, safeExpArg);
        const auto high = hn::Mul(hn::Sub(pow10, vB), vInvA);
        const auto decoded = hn::IfThenElse(hn::Lt(e, vCut), low, high);
        return hn::IfThenElse(hn::IsNaN(e), e, decoded);
    };

    if (sceneGamutCompress || gamut != TargetGamut::sRGB) {
        size_t i = 0;
        for (; i + lanes <= count; i += lanes) {
            hn::Vec<decltype(d)> r, g, b;
            hn::LoadInterleaved3(d, &pixels[i].r, r, g, b);
            hn::StoreInterleaved3(decodeLogVec(r), decodeLogVec(g), decodeLogVec(b), d, &pixels[i].r);
        }
        if (i < count) {
            const size_t rem = count - i;
            alignas(64) RGB tmp[64]{};
            if (lanes <= 64) {
                std::copy_n(pixels + i, rem, tmp);
                hn::Vec<decltype(d)> r, g, b;
                hn::LoadInterleaved3(d, &tmp[0].r, r, g, b);
                hn::StoreInterleaved3(decodeLogVec(r), decodeLogVec(g), decodeLogVec(b), d, &tmp[0].r);
                std::copy_n(tmp, rem, pixels + i);
            } else {
                for (; i < count; ++i) {
                    auto dec = [&](float e) {
                        if (isFLog) {
                            return e < 0.100537775223865f ? (e - 0.092864f) / 8.735631f
                                : (std::pow(10.0f, (e - 0.790453f) / 0.344676f) - 0.009468f) / 0.555556f;
                        }
                        return e < 0.100686685370811f ? (e - 0.092864f) / 8.799461f
                            : (std::pow(10.0f, (e - 0.384316f) / 0.245281f) - 0.064829f) / 5.555556f;
                    };
                    RGB& p = pixels[i];
                    p = RGB(dec(p.r), dec(p.g), dec(p.b));
                }
            }
        }
        applyNeutralDisplayImpl(pixels, pixels, count, sceneGamutCompress, gamut);
        return;
    }

    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        hn::Vec<decltype(d)> r, g, b;
        hn::LoadInterleaved3(d, &pixels[i].r, r, g, b);
        const auto lr = neutralDisplayVec(d, decodeLogVec(r));
        const auto lg = neutralDisplayVec(d, decodeLogVec(g));
        const auto lb = neutralDisplayVec(d, decodeLogVec(b));
        hn::StoreInterleaved3(lr, lg, lb, d, &pixels[i].r);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmp[64]{};
        if (lanes <= 64) {
            std::copy_n(pixels + i, rem, tmp);
            hn::Vec<decltype(d)> r, g, b;
            hn::LoadInterleaved3(d, &tmp[0].r, r, g, b);
            hn::StoreInterleaved3(
                neutralDisplayVec(d, decodeLogVec(r)),
                neutralDisplayVec(d, decodeLogVec(g)),
                neutralDisplayVec(d, decodeLogVec(b)),
                d, &tmp[0].r);
            std::copy_n(tmp, rem, pixels + i);
        } else {
            for (; i < count; ++i) {
                auto dec = [&](float e) {
                    if (isFLog) {
                        return e < 0.100537775223865f ? (e - 0.092864f) / 8.735631f
                            : (std::pow(10.0f, (e - 0.790453f) / 0.344676f) - 0.009468f) / 0.555556f;
                    }
                    return e < 0.100686685370811f ? (e - 0.092864f) / 8.799461f
                        : (std::pow(10.0f, (e - 0.384316f) / 0.245281f) - 0.064829f) / 5.555556f;
                };
                RGB& p = pixels[i];
                p = RGB(neutralDisplay(dec(p.r)), neutralDisplay(dec(p.g)), neutralDisplay(dec(p.b)));
            }
        }
    }
}

void lerpRgbImpl(const RGB* base, const RGB* work, RGB* dst, size_t count, float strength) {
    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const auto vStrength = hn::Set(d, strength);

    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        hn::Vec<decltype(d)> br, bg, bb;
        hn::Vec<decltype(d)> wr, wg, wb;
        hn::LoadInterleaved3(d, &base[i].r, br, bg, bb);
        hn::LoadInterleaved3(d, &work[i].r, wr, wg, wb);
        const auto orr = hn::MulAdd(hn::Sub(wr, br), vStrength, br);
        const auto og = hn::MulAdd(hn::Sub(wg, bg), vStrength, bg);
        const auto ob = hn::MulAdd(hn::Sub(wb, bb), vStrength, bb);
        hn::StoreInterleaved3(orr, og, ob, d, &dst[i].r);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpBase[64]{};
        alignas(64) RGB tmpWork[64]{};
        alignas(64) RGB tmpOut[64]{};
        if (lanes <= 64) {
            std::copy_n(base + i, rem, tmpBase);
            std::copy_n(work + i, rem, tmpWork);
            hn::Vec<decltype(d)> br, bg, bb, wr, wg, wb;
            hn::LoadInterleaved3(d, &tmpBase[0].r, br, bg, bb);
            hn::LoadInterleaved3(d, &tmpWork[0].r, wr, wg, wb);
            hn::StoreInterleaved3(
                hn::MulAdd(hn::Sub(wr, br), vStrength, br),
                hn::MulAdd(hn::Sub(wg, bg), vStrength, bg),
                hn::MulAdd(hn::Sub(wb, bb), vStrength, bb),
                d, &tmpOut[0].r);
            std::copy_n(tmpOut, rem, dst + i);
        } else {
            for (; i < count; ++i) {
                const RGB& a = base[i];
                const RGB& b = work[i];
                dst[i] = RGB(
                    a.r + (b.r - a.r) * strength,
                    a.g + (b.g - a.g) * strength,
                    a.b + (b.b - a.b) * strength);
            }
        }
    }
}

void applyContrastSaturationImpl(RGB* pixels, size_t count, float contrast, float saturation, TargetGamut gamut) {
    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const auto vHalf = hn::Set(d, 0.5f);
    const auto vContrast = hn::Set(d, contrast);
    const auto vSat = hn::Set(d, saturation);
    const auto luma = targetGamutLumaCoeffs(gamut);
    const auto vKr = hn::Set(d, luma[0]);
    const auto vKg = hn::Set(d, luma[1]);
    const auto vKb = hn::Set(d, luma[2]);

    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        hn::Vec<decltype(d)> r, g, b;
        hn::LoadInterleaved3(d, &pixels[i].r, r, g, b);
        r = hn::MulAdd(hn::Sub(r, vHalf), vContrast, vHalf);
        g = hn::MulAdd(hn::Sub(g, vHalf), vContrast, vHalf);
        b = hn::MulAdd(hn::Sub(b, vHalf), vContrast, vHalf);

        const auto lum = hn::MulAdd(vKr, r, hn::MulAdd(vKg, g, hn::Mul(vKb, b)));
        r = hn::MulAdd(hn::Sub(r, lum), vSat, lum);
        g = hn::MulAdd(hn::Sub(g, lum), vSat, lum);
        b = hn::MulAdd(hn::Sub(b, lum), vSat, lum);
        hn::StoreInterleaved3(r, g, b, d, &pixels[i].r);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmp[64]{};
        if (lanes <= 64) {
            std::copy_n(pixels + i, rem, tmp);
            hn::Vec<decltype(d)> r, g, b;
            hn::LoadInterleaved3(d, &tmp[0].r, r, g, b);
            r = hn::MulAdd(hn::Sub(r, vHalf), vContrast, vHalf);
            g = hn::MulAdd(hn::Sub(g, vHalf), vContrast, vHalf);
            b = hn::MulAdd(hn::Sub(b, vHalf), vContrast, vHalf);
            const auto lum = hn::MulAdd(vKr, r, hn::MulAdd(vKg, g, hn::Mul(vKb, b)));
            r = hn::MulAdd(hn::Sub(r, lum), vSat, lum);
            g = hn::MulAdd(hn::Sub(g, lum), vSat, lum);
            b = hn::MulAdd(hn::Sub(b, lum), vSat, lum);
            hn::StoreInterleaved3(r, g, b, d, &tmp[0].r);
            std::copy_n(tmp, rem, pixels + i);
        } else {
            for (; i < count; ++i) {
                RGB& p = pixels[i];
                p.r = (p.r - 0.5f) * contrast + 0.5f;
                p.g = (p.g - 0.5f) * contrast + 0.5f;
                p.b = (p.b - 0.5f) * contrast + 0.5f;
                const float l = luma[0] * p.r + luma[1] * p.g + luma[2] * p.b;
                p.r = l + (p.r - l) * saturation;
                p.g = l + (p.g - l) * saturation;
                p.b = l + (p.b - l) * saturation;
            }
        }
    }
}

template <class DF, class VF>
HWY_INLINE VF lookupSqrtLut4096Vec(DF d, const float* lut, VF unitVal) {
    const auto vZero = hn::Zero(d);
    const auto vOne = hn::Set(d, 1.0f);
    const auto vScale = hn::Set(d, 4096.0f);
    const auto clamped = hn::Min(hn::Max(unitVal, vZero), vOne);
    const auto f = hn::Mul(hn::Sqrt(clamped), vScale);
    const hn::Rebind<int32_t, DF> di;
    const auto idx = hn::ConvertTo(di, f);
    const auto t = hn::Sub(f, hn::ConvertTo(d, idx));
    const auto v0 = hn::GatherIndex(d, lut, idx);
    const auto v1 = hn::GatherIndex(d, lut + 1, idx);
    return hn::MulAdd(hn::Sub(v1, v0), t, v0);
}

template <class DF, class VF>
HWY_INLINE void applyHuePreserveVec(DF d, VF r, VF g, VF b, VF mx, VF mn, VF a, VF c, VF& outR, VF& outG, VF& outB) {
    const auto vEps = hn::Set(d, 1e-9f);
    const auto span = hn::Sub(mx, mn);
    const auto useLerp = hn::Gt(span, vEps);
    const auto sc = hn::Div(hn::Sub(a, c), hn::Max(span, vEps));
    outR = hn::IfThenElse(useLerp, hn::MulAdd(hn::Sub(r, mn), sc, c), a);
    outG = hn::IfThenElse(useLerp, hn::MulAdd(hn::Sub(g, mn), sc, c), a);
    outB = hn::IfThenElse(useLerp, hn::MulAdd(hn::Sub(b, mn), sc, c), a);
}

void applyDisplayV5ExposureWbImpl(
    const RGB* src, RGB* dst, size_t count,
    const float m[9], const float* unELut, const float* reELut, float invXiMax
) {
    using DF = hn::ScalableTag<float>;
    const DF d;
    const size_t lanes = hn::Lanes(d);
    const auto& s2p = targetToProPhotoMatrix(TargetGamut::sRGB);
    const auto& p2s = proPhotoToTargetMatrix(TargetGamut::sRGB);
    const auto s00 = hn::Set(d, s2p[0][0]), s01 = hn::Set(d, s2p[0][1]), s02 = hn::Set(d, s2p[0][2]);
    const auto s10 = hn::Set(d, s2p[1][0]), s11 = hn::Set(d, s2p[1][1]), s12 = hn::Set(d, s2p[1][2]);
    const auto s20 = hn::Set(d, s2p[2][0]), s21 = hn::Set(d, s2p[2][1]), s22 = hn::Set(d, s2p[2][2]);
    const auto p00 = hn::Set(d, p2s[0][0]), p01 = hn::Set(d, p2s[0][1]), p02 = hn::Set(d, p2s[0][2]);
    const auto p10 = hn::Set(d, p2s[1][0]), p11 = hn::Set(d, p2s[1][1]), p12 = hn::Set(d, p2s[1][2]);
    const auto p20 = hn::Set(d, p2s[2][0]), p21 = hn::Set(d, p2s[2][1]), p22 = hn::Set(d, p2s[2][2]);
    const auto m00 = hn::Set(d, m[0]), m01 = hn::Set(d, m[1]), m02 = hn::Set(d, m[2]);
    const auto m10 = hn::Set(d, m[3]), m11 = hn::Set(d, m[4]), m12 = hn::Set(d, m[5]);
    const auto m20 = hn::Set(d, m[6]), m21 = hn::Set(d, m[7]), m22 = hn::Set(d, m[8]);
    const auto vZero = hn::Zero(d);
    const auto vInvXi = hn::Set(d, invXiMax);
    const bool scalarEvOnly = (m[1] == 0.0f && m[2] == 0.0f && m[3] == 0.0f &&
                               m[5] == 0.0f && m[6] == 0.0f && m[7] == 0.0f &&
                               m[0] == m[4] && m[4] == m[8] && m[0] > 0.0f);
    const auto vEvInv = hn::Set(d, m[0] * invXiMax);

    auto processChunk = [&](const RGB* inPtr, RGB* outPtr) {
        hn::Vec<DF> r, g, b;
        hn::LoadInterleaved3(d, &inPtr[0].r, r, g, b);
        const auto pr = hn::Max(vZero, hn::MulAdd(s02, b, hn::MulAdd(s01, g, hn::Mul(s00, r))));
        const auto pg = hn::Max(vZero, hn::MulAdd(s12, b, hn::MulAdd(s11, g, hn::Mul(s10, r))));
        const auto pb = hn::Max(vZero, hn::MulAdd(s22, b, hn::MulAdd(s21, g, hn::Mul(s20, r))));
        const auto mx = hn::Max(hn::Max(pr, pg), pb);
        const auto mn = hn::Min(hn::Min(pr, pg), pb);
        const auto a1 = lookupSqrtLut4096Vec(d, unELut, mx);
        const auto c1 = lookupSqrtLut4096Vec(d, unELut, mn);
        hn::Vec<DF> orr, org, orb;
        if (scalarEvOnly) {
            const auto a2 = lookupSqrtLut4096Vec(d, reELut, hn::Mul(a1, vEvInv));
            const auto c2 = lookupSqrtLut4096Vec(d, reELut, hn::Mul(c1, vEvInv));
            applyHuePreserveVec(d, pr, pg, pb, mx, mn, a2, c2, orr, org, orb);
        } else {
            hn::Vec<DF> sr, sg, sb;
            applyHuePreserveVec(d, pr, pg, pb, mx, mn, a1, c1, sr, sg, sb);
            const auto ar = hn::Max(vZero, hn::MulAdd(m02, sb, hn::MulAdd(m01, sg, hn::Mul(m00, sr))));
            const auto ag = hn::Max(vZero, hn::MulAdd(m12, sb, hn::MulAdd(m11, sg, hn::Mul(m10, sr))));
            const auto ab = hn::Max(vZero, hn::MulAdd(m22, sb, hn::MulAdd(m21, sg, hn::Mul(m20, sr))));
            const auto mx2 = hn::Max(hn::Max(ar, ag), ab);
            const auto mn2 = hn::Min(hn::Min(ar, ag), ab);
            const auto a2 = lookupSqrtLut4096Vec(d, reELut, hn::Mul(mx2, vInvXi));
            const auto c2 = lookupSqrtLut4096Vec(d, reELut, hn::Mul(mn2, vInvXi));
            applyHuePreserveVec(d, ar, ag, ab, mx2, mn2, a2, c2, orr, org, orb);
        }
        const auto outR = hn::MulAdd(p02, orb, hn::MulAdd(p01, org, hn::Mul(p00, orr)));
        const auto outG = hn::MulAdd(p12, orb, hn::MulAdd(p11, org, hn::Mul(p10, orr)));
        const auto outB = hn::MulAdd(p22, orb, hn::MulAdd(p21, org, hn::Mul(p20, orr)));
        hn::StoreInterleaved3(outR, outG, outB, d, &outPtr[0].r);
    };

    size_t i = 0;
    for (; i + lanes <= count; i += lanes) {
        processChunk(src + i, dst + i);
    }
    if (i < count) {
        const size_t rem = count - i;
        alignas(64) RGB tmpIn[64]{};
        alignas(64) RGB tmpOut[64]{};
        std::copy_n(src + i, rem, tmpIn);
        processChunk(tmpIn, tmpOut);
        std::copy_n(tmpOut, rem, dst + i);
    }
}

}
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace sony2fuji::photo_color_hwy {
HWY_EXPORT(applyNeutralDisplayImpl);
HWY_EXPORT(applySrgbEncodeImpl);
HWY_EXPORT(applySrgbDecodeImpl);
HWY_EXPORT(applyMatrixAndLogEncodeImpl);
HWY_EXPORT(applyLogDecodeAndNeutralDisplayImpl);
HWY_EXPORT(lerpRgbImpl);
HWY_EXPORT(applyContrastSaturationImpl);
HWY_EXPORT(applyDisplayV5ExposureWbImpl);

void applyNeutralDisplay(
    const RGB* src, RGB* dst, size_t count, bool sceneGamutCompress, TargetGamut gamut) noexcept {
    if (!src || !dst || count == 0) return;
    HWY_DYNAMIC_DISPATCH(applyNeutralDisplayImpl)(src, dst, count, sceneGamutCompress, gamut);
}

void applySrgbEncode(const RGB* src, RGB* dst, size_t count) noexcept {
    if (!src || !dst || count == 0) return;
    HWY_DYNAMIC_DISPATCH(applySrgbEncodeImpl)(src, dst, count);
}

void applySrgbDecode(const RGB* src, RGB* dst, size_t count) noexcept {
    if (!src || !dst || count == 0) return;
    HWY_DYNAMIC_DISPATCH(applySrgbDecodeImpl)(src, dst, count);
}

void applyMatrixAndLogEncode(
    const RGB* src, RGB* dst, size_t count, const float matrix[9], bool isFLog) noexcept {
    if (!src || !dst || !matrix || count == 0) return;
    HWY_DYNAMIC_DISPATCH(applyMatrixAndLogEncodeImpl)(src, dst, count, matrix, isFLog);
}

void applyLogDecodeAndNeutralDisplay(
    RGB* pixels, size_t count, bool isFLog, bool sceneGamutCompress, TargetGamut gamut) noexcept {
    if (!pixels || count == 0) return;
    HWY_DYNAMIC_DISPATCH(applyLogDecodeAndNeutralDisplayImpl)(pixels, count, isFLog, sceneGamutCompress, gamut);
}

void lerpRgb(const RGB* base, const RGB* work, RGB* dst, size_t count, float strength) noexcept {
    if (!base || !work || !dst || count == 0) return;
    HWY_DYNAMIC_DISPATCH(lerpRgbImpl)(base, work, dst, count, strength);
}

void applyContrastSaturation(
    RGB* pixels, size_t count, float contrast, float saturation, TargetGamut gamut) noexcept {
    if (!pixels || count == 0) return;
    HWY_DYNAMIC_DISPATCH(applyContrastSaturationImpl)(pixels, count, contrast, saturation, gamut);
}

void applyDisplayV5ExposureWb(
    const RGB* src, RGB* dst, size_t count,
    const float proPhotoMatrix[9], const float* unESqrtLut, const float* reESqrtLut, float invXiMax) noexcept {
    if (!src || !dst || !proPhotoMatrix || !unESqrtLut || !reESqrtLut || count == 0) return;
    HWY_DYNAMIC_DISPATCH(applyDisplayV5ExposureWbImpl)(src, dst, count, proPhotoMatrix, unESqrtLut, reESqrtLut, invXiMax);
}

}
#endif
