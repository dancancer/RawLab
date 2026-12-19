#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "backends/cpu_hwy/lut_hwy.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>

#include "backends/cpu_hwy/lut_hwy.h"
#include "domain/color/lut_interpolation.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

HWY_BEFORE_NAMESPACE();
namespace sony2fuji::lut_hwy::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

inline float vltCoordinateScalar(float x) noexcept {
    const float code = x * 4095.0f;
    return (code <= 3840.0f ? code / 256.0f : 15.0f + (code - 3840.0f) / 255.0f) / 16.0f;
}

template <class DF, class VF>
HWY_INLINE VF vltCoordinateVec(DF d, VF x) {
    const auto code = hn::Mul(x, hn::Set(d, 4095.0f));
    const auto k3840 = hn::Set(d, 3840.0f);
    const auto lowBranch = hn::Mul(code, hn::Set(d, 1.0f / 256.0f));
    const auto highBranch = hn::Add(
        hn::Set(d, 15.0f),
        hn::Mul(hn::Sub(code, k3840), hn::Set(d, 1.0f / 255.0f)));
    const auto mapped = hn::IfThenElse(hn::Le(code, k3840), lowBranch, highBranch);
    return hn::Mul(mapped, hn::Set(d, 1.0f / 16.0f));
}

void applyLutTrilinearImpl(
    const RGB* table,
    int lutSize,
    float lowR, float lowG, float lowB,
    float invSpanR, float invSpanG, float invSpanB,
    bool unitDomain,
    bool isVlt,
    const RGB* src,
    RGB* dst,
    size_t count
) {
    if (count == 0 || !table || lutSize < 2) return;

    using DF = hn::ScalableTag<float>;
    using DI = hn::Rebind<int32_t, DF>;
    const DF df;
    const DI di;
    const size_t lanes = hn::Lanes(df);
    constexpr size_t kMaxLanes = 64; // Supports up to 2048-bit float vectors cleanly.

    const auto vZero = hn::Zero(df);
    const auto vOne = hn::Set(df, 1.0f);
    const auto vLowR = hn::Set(df, lowR);
    const auto vLowG = hn::Set(df, lowG);
    const auto vLowB = hn::Set(df, lowB);
    const auto vInvR = hn::Set(df, invSpanR);
    const auto vInvG = hn::Set(df, invSpanG);
    const auto vInvB = hn::Set(df, invSpanB);
    const float maxCoord = static_cast<float>(lutSize - 1);
    const auto vMaxCoord = hn::Set(df, maxCoord);
    const auto vMaxIdx = hn::Set(di, lutSize - 1);
    const auto vOneIdx = hn::Set(di, 1);
    const auto vSizeIdx = hn::Set(di, lutSize);
    const auto vSizeSqIdx = hn::Set(di, lutSize * lutSize);

    auto normalizeClamp = [&](auto v, auto vLow, auto vInv) {
        auto u = unitDomain ? v : hn::Mul(hn::Sub(v, vLow), vInv);
        // Preserve NaN propagation while clamping finite values into [0, 1].
        const auto notLtZero = hn::Not(hn::Lt(u, vZero));
        const auto notGtOne = hn::Not(hn::Gt(u, vOne));
        u = hn::IfThenElse(notLtZero, u, vZero);
        u = hn::IfThenElse(notGtOne, u, vOne);
        return u;
    };

    HWY_ALIGN int32_t baseArr[kMaxLanes]{};
    HWY_ALIGN int32_t redArr[kMaxLanes]{};
    HWY_ALIGN int32_t greenArr[kMaxLanes]{};
    HWY_ALIGN int32_t blueArr[kMaxLanes]{};

    HWY_ALIGN float c000r[kMaxLanes]{}, c000g[kMaxLanes]{}, c000b[kMaxLanes]{};
    HWY_ALIGN float c001r[kMaxLanes]{}, c001g[kMaxLanes]{}, c001b[kMaxLanes]{};
    HWY_ALIGN float c010r[kMaxLanes]{}, c010g[kMaxLanes]{}, c010b[kMaxLanes]{};
    HWY_ALIGN float c011r[kMaxLanes]{}, c011g[kMaxLanes]{}, c011b[kMaxLanes]{};
    HWY_ALIGN float c100r[kMaxLanes]{}, c100g[kMaxLanes]{}, c100b[kMaxLanes]{};
    HWY_ALIGN float c101r[kMaxLanes]{}, c101g[kMaxLanes]{}, c101b[kMaxLanes]{};
    HWY_ALIGN float c110r[kMaxLanes]{}, c110g[kMaxLanes]{}, c110b[kMaxLanes]{};
    HWY_ALIGN float c111r[kMaxLanes]{}, c111g[kMaxLanes]{}, c111b[kMaxLanes]{};

    auto processSimdChunk = [&](const RGB* chunkSrc, RGB* chunkDst) {
        hn::Vec<DF> vr, vg, vb;
        hn::LoadInterleaved3(df, &chunkSrc[0].r, vr, vg, vb);

        vr = normalizeClamp(vr, vLowR, vInvR);
        vg = normalizeClamp(vg, vLowG, vInvG);
        vb = normalizeClamp(vb, vLowB, vInvB);
        if (isVlt) {
            vr = vltCoordinateVec(df, vr);
            vg = vltCoordinateVec(df, vg);
            vb = vltCoordinateVec(df, vb);
        }

        const auto fr = hn::Mul(vr, vMaxCoord);
        const auto fg = hn::Mul(vg, vMaxCoord);
        const auto fb = hn::Mul(vb, vMaxCoord);

        // Safe floor indices clamped to [0, lutSize - 1] (NaN -> 0 for safe table read; NaN survives in dr/dg/db).
        const auto safeFr = hn::IfThenElse(hn::Ge(fr, vZero), hn::Min(fr, vMaxCoord), vZero);
        const auto safeFg = hn::IfThenElse(hn::Ge(fg, vZero), hn::Min(fg, vMaxCoord), vZero);
        const auto safeFb = hn::IfThenElse(hn::Ge(fb, vZero), hn::Min(fb, vMaxCoord), vZero);

        const auto r0 = hn::ConvertTo(di, hn::Floor(safeFr));
        const auto g0 = hn::ConvertTo(di, hn::Floor(safeFg));
        const auto b0 = hn::ConvertTo(di, hn::Floor(safeFb));

        const auto r1 = hn::Min(hn::Add(r0, vOneIdx), vMaxIdx);
        const auto g1 = hn::Min(hn::Add(g0, vOneIdx), vMaxIdx);
        const auto b1 = hn::Min(hn::Add(b0, vOneIdx), vMaxIdx);

        const auto dr = hn::Sub(fr, hn::ConvertTo(df, r0));
        const auto dg = hn::Sub(fg, hn::ConvertTo(df, g0));
        const auto db = hn::Sub(fb, hn::ConvertTo(df, b0));

        const auto baseIdx = hn::Add(hn::Mul(hn::Add(hn::Mul(b0, vSizeIdx), g0), vSizeIdx), r0);
        const auto redOff = hn::Sub(r1, r0);
        const auto greenOff = hn::Mul(hn::Sub(g1, g0), vSizeIdx);
        const auto blueOff = hn::Mul(hn::Sub(b1, b0), vSizeSqIdx);

        hn::Store(baseIdx, di, baseArr);
        hn::Store(redOff, di, redArr);
        hn::Store(greenOff, di, greenArr);
        hn::Store(blueOff, di, blueArr);

        for (size_t k = 0; k < lanes; ++k) {
            const int bIdx = baseArr[k];
            const int rOff = redArr[k];
            const int gOff = greenArr[k];
            const int blOff = blueArr[k];
            const RGB& p000 = table[bIdx];
            const RGB& p001 = table[bIdx + blOff];
            const RGB& p010 = table[bIdx + gOff];
            const RGB& p011 = table[bIdx + gOff + blOff];
            const RGB& p100 = table[bIdx + rOff];
            const RGB& p101 = table[bIdx + rOff + blOff];
            const RGB& p110 = table[bIdx + rOff + gOff];
            const RGB& p111 = table[bIdx + rOff + gOff + blOff];
            c000r[k] = p000.r; c000g[k] = p000.g; c000b[k] = p000.b;
            c001r[k] = p001.r; c001g[k] = p001.g; c001b[k] = p001.b;
            c010r[k] = p010.r; c010g[k] = p010.g; c010b[k] = p010.b;
            c011r[k] = p011.r; c011g[k] = p011.g; c011b[k] = p011.b;
            c100r[k] = p100.r; c100g[k] = p100.g; c100b[k] = p100.b;
            c101r[k] = p101.r; c101g[k] = p101.g; c101b[k] = p101.b;
            c110r[k] = p110.r; c110g[k] = p110.g; c110b[k] = p110.b;
            c111r[k] = p111.r; c111g[k] = p111.g; c111b[k] = p111.b;
        }

        auto lerpV = [](auto a, auto b, auto t) {
            return hn::MulAdd(t, hn::Sub(b, a), a);
        };
        auto trilinearCh = [&](const float* p000, const float* p001, const float* p010, const float* p011,
                               const float* p100, const float* p101, const float* p110, const float* p111) {
            const auto c00 = lerpV(hn::Load(df, p000), hn::Load(df, p001), db);
            const auto c01 = lerpV(hn::Load(df, p010), hn::Load(df, p011), db);
            const auto c10 = lerpV(hn::Load(df, p100), hn::Load(df, p101), db);
            const auto c11 = lerpV(hn::Load(df, p110), hn::Load(df, p111), db);
            const auto c0 = lerpV(c00, c01, dg);
            const auto c1 = lerpV(c10, c11, dg);
            return lerpV(c0, c1, dr);
        };

        const auto outR = trilinearCh(c000r, c001r, c010r, c011r, c100r, c101r, c110r, c111r);
        const auto outG = trilinearCh(c000g, c001g, c010g, c011g, c100g, c101g, c110g, c111g);
        const auto outB = trilinearCh(c000b, c001b, c010b, c011b, c100b, c101b, c110b, c111b);
        hn::StoreInterleaved3(outR, outG, outB, df, &chunkDst[0].r);
    };

    size_t i = 0;
    if (lanes <= kMaxLanes) {
        for (; i + lanes <= count; i += lanes) {
            processSimdChunk(src + i, dst + i);
        }
        if (i < count) {
            // Pad trailing < lanes elements so every pixel executes identical SIMD/FMA math regardless of chunk size.
            const size_t rem = count - i;
            HWY_ALIGN RGB tmpSrc[kMaxLanes]{};
            HWY_ALIGN RGB tmpDst[kMaxLanes]{};
            std::copy_n(src + i, rem, tmpSrc);
            processSimdChunk(tmpSrc, tmpDst);
            std::copy_n(tmpDst, rem, dst + i);
            i = count;
        }
    }

    for (; i < count; ++i) {
        const RGB& input = src[i];
        float r = std::clamp(unitDomain ? input.r : (input.r - lowR) * invSpanR, 0.0f, 1.0f);
        float g = std::clamp(unitDomain ? input.g : (input.g - lowG) * invSpanG, 0.0f, 1.0f);
        float b = std::clamp(unitDomain ? input.b : (input.b - lowB) * invSpanB, 0.0f, 1.0f);
        if (isVlt) {
            r = vltCoordinateScalar(r);
            g = vltCoordinateScalar(g);
            b = vltCoordinateScalar(b);
        }
        dst[i] = detail::interpolateLUT(table, lutSize, r, g, b);
    }
}

void applyLutTetrahedralImpl(
    const RGB* table,
    int lutSize,
    float lowR, float lowG, float lowB,
    float invSpanR, float invSpanG, float invSpanB,
    bool unitDomain,
    bool isVlt,
    const RGB* src,
    RGB* dst,
    size_t count
) {
    if (count == 0 || !table || lutSize < 2) return;

    using DF = hn::ScalableTag<float>;
    using DI = hn::Rebind<int32_t, DF>;
    const DF df;
    const DI di;
    const size_t lanes = hn::Lanes(df);
    constexpr size_t kMaxLanes = 64;

    const auto vZero = hn::Zero(df);
    const auto vOne = hn::Set(df, 1.0f);
    const auto vNan = hn::Set(df, std::numeric_limits<float>::quiet_NaN());
    const auto vLowR = hn::Set(df, lowR);
    const auto vLowG = hn::Set(df, lowG);
    const auto vLowB = hn::Set(df, lowB);
    const auto vInvR = hn::Set(df, invSpanR);
    const auto vInvG = hn::Set(df, invSpanG);
    const auto vInvB = hn::Set(df, invSpanB);
    const auto vMaxCoord = hn::Set(df, static_cast<float>(lutSize - 1));
    const auto vMaxIdx = hn::Set(di, lutSize - 1);
    const auto vOneIdx = hn::Set(di, 1);
    const auto vSizeIdx = hn::Set(di, lutSize);
    const auto vSizeSqIdx = hn::Set(di, lutSize * lutSize);

    auto normalizeClamp = [&](auto v, auto vLow, auto vInv) {
        auto u = unitDomain ? v : hn::Mul(hn::Sub(v, vLow), vInv);
        // Preserve NaN propagation while clamping finite values and +/-Inf into [0, 1].
        const auto notLtZero = hn::Not(hn::Lt(u, vZero));
        const auto notGtOne = hn::Not(hn::Gt(u, vOne));
        u = hn::IfThenElse(notLtZero, u, vZero);
        u = hn::IfThenElse(notGtOne, u, vOne);
        return u;
    };

    HWY_ALIGN int32_t idx0Arr[kMaxLanes]{};
    HWY_ALIGN int32_t idx1Arr[kMaxLanes]{};
    HWY_ALIGN int32_t idx2Arr[kMaxLanes]{};
    HWY_ALIGN int32_t idx3Arr[kMaxLanes]{};
    HWY_ALIGN float c0r[kMaxLanes]{}, c0g[kMaxLanes]{}, c0b[kMaxLanes]{};
    HWY_ALIGN float c1r[kMaxLanes]{}, c1g[kMaxLanes]{}, c1b[kMaxLanes]{};
    HWY_ALIGN float c2r[kMaxLanes]{}, c2g[kMaxLanes]{}, c2b[kMaxLanes]{};
    HWY_ALIGN float c3r[kMaxLanes]{}, c3g[kMaxLanes]{}, c3b[kMaxLanes]{};

    auto processSimdChunk = [&](const RGB* chunkSrc, RGB* chunkDst) {
        hn::Vec<DF> vr, vg, vb;
        hn::LoadInterleaved3(df, &chunkSrc[0].r, vr, vg, vb);

        vr = normalizeClamp(vr, vLowR, vInvR);
        vg = normalizeClamp(vg, vLowG, vInvG);
        vb = normalizeClamp(vb, vLowB, vInvB);
        if (isVlt) {
            vr = vltCoordinateVec(df, vr);
            vg = vltCoordinateVec(df, vg);
            vb = vltCoordinateVec(df, vb);
        }

        const auto anyNaN = hn::Or(hn::Or(hn::IsNaN(vr), hn::IsNaN(vg)), hn::IsNaN(vb));

        const auto frCoord = hn::Mul(vr, vMaxCoord);
        const auto fgCoord = hn::Mul(vg, vMaxCoord);
        const auto fbCoord = hn::Mul(vb, vMaxCoord);

        // Safe floor indices clamped to [0, lutSize - 1] so NaN lanes read valid table[0] without UB.
        const auto safeFr = hn::IfThenElse(hn::Ge(frCoord, vZero), hn::Min(frCoord, vMaxCoord), vZero);
        const auto safeFg = hn::IfThenElse(hn::Ge(fgCoord, vZero), hn::Min(fgCoord, vMaxCoord), vZero);
        const auto safeFb = hn::IfThenElse(hn::Ge(fbCoord, vZero), hn::Min(fbCoord, vMaxCoord), vZero);

        const auto r0 = hn::ConvertTo(di, hn::Floor(safeFr));
        const auto g0 = hn::ConvertTo(di, hn::Floor(safeFg));
        const auto b0 = hn::ConvertTo(di, hn::Floor(safeFb));

        const auto dr = hn::Sub(frCoord, hn::ConvertTo(df, r0));
        const auto dg = hn::Sub(fgCoord, hn::ConvertTo(df, g0));
        const auto db = hn::Sub(fbCoord, hn::ConvertTo(df, b0));

        const auto sr = hn::Sub(hn::Min(hn::Add(r0, vOneIdx), vMaxIdx), r0);
        const auto sg = hn::Mul(hn::Sub(hn::Min(hn::Add(g0, vOneIdx), vMaxIdx), g0), vSizeIdx);
        const auto sb = hn::Mul(hn::Sub(hn::Min(hn::Add(b0, vOneIdx), vMaxIdx), b0), vSizeSqIdx);

        const auto idx0 = hn::Add(hn::Mul(hn::Add(hn::Mul(b0, vSizeIdx), g0), vSizeIdx), r0);

        // Branchless sort network for (dr, dg, db) -> (wMax, wMid, wMin) and step offsets (s0, s1, s2).
        const auto rg = hn::Gt(dr, dg);
        const auto abMax = hn::IfThenElse(rg, dr, dg);
        const auto abMin = hn::IfThenElse(rg, dg, dr);
        const auto sAbMax = hn::IfThenElse(hn::RebindMask(di, rg), sr, sg);
        const auto sAbMin = hn::IfThenElse(hn::RebindMask(di, rg), sg, sr);

        const auto maxIsB = hn::Gt(db, abMax);
        const auto w0 = hn::IfThenElse(maxIsB, db, abMax);
        const auto s0 = hn::IfThenElse(hn::RebindMask(di, maxIsB), sb, sAbMax);
        const auto rem = hn::IfThenElse(maxIsB, abMax, db);
        const auto sRem = hn::IfThenElse(hn::RebindMask(di, maxIsB), sAbMax, sb);

        const auto midIsRem = hn::Ge(rem, abMin);
        const auto w1 = hn::IfThenElse(midIsRem, rem, abMin);
        const auto w2 = hn::IfThenElse(midIsRem, abMin, rem);
        const auto s1 = hn::IfThenElse(hn::RebindMask(di, midIsRem), sRem, sAbMin);
        const auto s2 = hn::IfThenElse(hn::RebindMask(di, midIsRem), sAbMin, sRem);

        const auto idx1 = hn::Add(idx0, s0);
        const auto idx2 = hn::Add(idx1, s1);
        const auto idx3 = hn::Add(idx2, s2);

        hn::Store(idx0, di, idx0Arr);
        hn::Store(idx1, di, idx1Arr);
        hn::Store(idx2, di, idx2Arr);
        hn::Store(idx3, di, idx3Arr);

        for (size_t k = 0; k < lanes; ++k) {
            const RGB& p0 = table[idx0Arr[k]];
            const RGB& p1 = table[idx1Arr[k]];
            const RGB& p2 = table[idx2Arr[k]];
            const RGB& p3 = table[idx3Arr[k]];
            c0r[k] = p0.r; c0g[k] = p0.g; c0b[k] = p0.b;
            c1r[k] = p1.r; c1g[k] = p1.g; c1b[k] = p1.b;
            c2r[k] = p2.r; c2g[k] = p2.g; c2b[k] = p2.b;
            c3r[k] = p3.r; c3g[k] = p3.g; c3b[k] = p3.b;
        }

        auto evalCh = [&](const float* p0, const float* p1, const float* p2, const float* p3) {
            const auto v0 = hn::Load(df, p0);
            const auto v1 = hn::Load(df, p1);
            const auto v2 = hn::Load(df, p2);
            const auto v3 = hn::Load(df, p3);
            auto res = hn::MulAdd(hn::Sub(v1, v0), w0, v0);
            res = hn::MulAdd(hn::Sub(v2, v1), w1, res);
            res = hn::MulAdd(hn::Sub(v3, v2), w2, res);
            return hn::IfThenElse(anyNaN, vNan, res);
        };

        const auto outR = evalCh(c0r, c1r, c2r, c3r);
        const auto outG = evalCh(c0g, c1g, c2g, c3g);
        const auto outB = evalCh(c0b, c1b, c2b, c3b);
        hn::StoreInterleaved3(outR, outG, outB, df, &chunkDst[0].r);
    };

    size_t i = 0;
    if (lanes <= kMaxLanes) {
        for (; i + lanes <= count; i += lanes) {
            processSimdChunk(src + i, dst + i);
        }
        if (i < count) {
            // Pad trailing < lanes elements so every pixel executes identical SIMD/FMA math regardless of chunk size.
            const size_t rem = count - i;
            HWY_ALIGN RGB tmpSrc[kMaxLanes]{};
            HWY_ALIGN RGB tmpDst[kMaxLanes]{};
            std::copy_n(src + i, rem, tmpSrc);
            processSimdChunk(tmpSrc, tmpDst);
            std::copy_n(tmpDst, rem, dst + i);
            i = count;
        }
    }

    for (; i < count; ++i) {
        const RGB& input = src[i];
        float r = std::clamp(unitDomain ? input.r : (input.r - lowR) * invSpanR, 0.0f, 1.0f);
        float g = std::clamp(unitDomain ? input.g : (input.g - lowG) * invSpanG, 0.0f, 1.0f);
        float b = std::clamp(unitDomain ? input.b : (input.b - lowB) * invSpanB, 0.0f, 1.0f);
        if (isVlt) {
            r = vltCoordinateScalar(r);
            g = vltCoordinateScalar(g);
            b = vltCoordinateScalar(b);
        }
        dst[i] = detail::tetrahedralLUT(table, lutSize, r, g, b);
    }
}

} // namespace sony2fuji::lut_hwy::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace sony2fuji::lut_hwy {
HWY_EXPORT(applyLutTrilinearImpl);
HWY_EXPORT(applyLutTetrahedralImpl);

void applyLutBuffer(
    const RGB* table,
    int lutSize,
    const RGB& low,
    const RGB& high,
    bool isVlt,
    bool tetrahedral,
    const RGB* src,
    RGB* dst,
    size_t count
) noexcept {
    if (!table || lutSize < 2 || !src || !dst || count == 0) return;
    const float spanR = high.r - low.r;
    const float spanG = high.g - low.g;
    const float spanB = high.b - low.b;
    const float invSpanR = 1.0f / spanR;
    const float invSpanG = 1.0f / spanG;
    const float invSpanB = 1.0f / spanB;
    const bool unitDomain = low.r == 0.0f && low.g == 0.0f && low.b == 0.0f &&
        high.r == 1.0f && high.g == 1.0f && high.b == 1.0f;

    if (tetrahedral) {
        HWY_DYNAMIC_DISPATCH(applyLutTetrahedralImpl)(
            table, lutSize, low.r, low.g, low.b, invSpanR, invSpanG, invSpanB, unitDomain, isVlt, src, dst, count);
    } else {
        HWY_DYNAMIC_DISPATCH(applyLutTrilinearImpl)(
            table, lutSize, low.r, low.g, low.b, invSpanR, invSpanG, invSpanB, unitDomain, isVlt, src, dst, count);
    }
}

} // namespace sony2fuji::lut_hwy
#endif
