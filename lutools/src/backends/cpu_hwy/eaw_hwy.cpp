#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "backends/cpu_hwy/eaw_hwy.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>
#include <hwy/contrib/math/math-inl.h>

#include "backends/cpu_hwy/eaw_hwy.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

HWY_BEFORE_NAMESPACE();
namespace sony2fuji::eaw_hwy::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

template <class D, class V>
HWY_INLINE V FastAccurateExp2(D d, V x) {
    const auto kLowerBound = hn::Set(d, -126.0f);
    const auto qf = hn::Round(x);
    const hn::Rebind<int32_t, D> di32;
    const auto q = hn::ConvertTo(di32, qf);
    const auto xFrac = hn::Sub(x, qf);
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
    return hn::IfThenElseZero(hn::Ge(x, kLowerBound), y);
}

void filterScaleRowImpl(
    const float* const* coarseRows,
    const float* sourceRow,
    float* nextRow,
    float* detailRow,
    int width,
    int coarseCols,
    int offsetX,
    int step,
    const float invVar[3]
) {
    if (width <= 0 || coarseCols <= 0) return;
    constexpr float kTaps[5] = {1.0f, 4.0f, 6.0f, 4.0f, 1.0f};
    constexpr float kTapNorm = 1.0f / 256.0f;

    const float iv0 = invVar[0];
    const float iv1 = invVar[1];
    const float iv2 = invVar[2];

    auto scalarPixel = [&](int x) noexcept {
        const int sx = x + offsetX;
        const float* center = sourceRow + static_cast<size_t>(sx) * 3;
        const float c0 = center[0];
        const float c1 = center[1];
        const float c2 = center[2];
        float sum0 = 0.0f;
        float sum1 = 0.0f;
        float sum2 = 0.0f;
        float weightSum = 0.0f;
        for (int ky = 0; ky < 5; ++ky) {
            const float* row = coarseRows[ky];
            for (int kx = 0; kx < 5; ++kx) {
                const int nx = std::clamp(sx + (kx - 2) * step, 0, coarseCols - 1);
                const float* np = row + static_cast<size_t>(nx) * 3;
                const float n0 = np[0];
                const float n1 = np[1];
                const float n2 = np[2];
                const float d0 = c0 - n0;
                const float d1 = c1 - n1;
                const float d2 = c2 - n2;
                const float distance = (d0 * d0) * iv0 + (d1 * d1) * iv1 + (d2 * d2) * iv2;
                const float edgeArg = std::max(0.0f, 0.02f * distance - 9.0f);
                const float weight = kTaps[ky] * kTaps[kx] * (1.0f / 256.0f) * std::exp2(-edgeArg);
                const float p0 = n0 * weight;
                const float p1 = n1 * weight;
                const float p2 = n2 * weight;
                sum0 += p0;
                sum1 += p1;
                sum2 += p2;
                weightSum += weight;
            }
        }
        const float invW = 1.0f / weightSum;
        const float o0 = sum0 * invW;
        const float o1 = sum1 * invW;
        const float o2 = sum2 * invW;
        float* out = nextRow + static_cast<size_t>(x) * 3;
        float* det = detailRow + static_cast<size_t>(x) * 3;
        out[0] = o0;
        out[1] = o1;
        out[2] = o2;
        det[0] = c0 - o0;
        det[1] = c1 - o1;
        det[2] = c2 - o2;
    };

    const int interiorBegin = std::clamp(2 * step - offsetX, 0, width);
    const int interiorEnd = std::clamp(coarseCols - 2 * step - offsetX, interiorBegin, width);

    int x = 0;
    for (; x < interiorBegin; ++x) {
        scalarPixel(x);
    }

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const auto vIv0 = hn::Set(d, iv0);
    const auto vIv1 = hn::Set(d, iv1);
    const auto vIv2 = hn::Set(d, iv2);
    const auto vZero = hn::Zero(d);
    const auto v002 = hn::Set(d, 0.02f);
    const auto v9 = hn::Set(d, 9.0f);
    const auto vMinExp = hn::Set(d, -126.0f);

    for (; x + static_cast<int>(lanes) <= interiorEnd; x += static_cast<int>(lanes)) {
        const int sx = x + offsetX;
        hn::Vec<decltype(d)> v0, v1, v2;
        hn::LoadInterleaved3(d, sourceRow + static_cast<size_t>(sx) * 3, v0, v1, v2);

        auto sum0 = hn::Zero(d);
        auto sum1 = hn::Zero(d);
        auto sum2 = hn::Zero(d);
        auto weightSum = hn::Zero(d);

        for (int ky = 0; ky < 5; ++ky) {
            const float* row = coarseRows[ky];
            for (int kx = 0; kx < 5; ++kx) {
                const auto vTapW = hn::Set(d, kTaps[ky] * kTaps[kx] * kTapNorm);
                if (ky == 2 && kx == 2) {
                    sum0 = hn::Add(sum0, hn::Mul(v0, vTapW));
                    sum1 = hn::Add(sum1, hn::Mul(v1, vTapW));
                    sum2 = hn::Add(sum2, hn::Mul(v2, vTapW));
                    weightSum = hn::Add(weightSum, vTapW);
                    continue;
                }
                const int nx = sx + (kx - 2) * step;
                hn::Vec<decltype(d)> n0, n1, n2;
                hn::LoadInterleaved3(d, row + static_cast<size_t>(nx) * 3, n0, n1, n2);

                const auto d0 = hn::Sub(v0, n0);
                const auto d1 = hn::Sub(v1, n1);
                const auto d2 = hn::Sub(v2, n2);
                const auto dist = hn::Add(
                    hn::Add(hn::Mul(hn::Mul(d0, d0), vIv0), hn::Mul(hn::Mul(d1, d1), vIv1)),
                    hn::Mul(hn::Mul(d2, d2), vIv2));
                const auto excess = hn::Max(vZero, hn::Sub(hn::Mul(v002, dist), v9));
                auto w = vTapW;
                if (!hn::AllTrue(d, hn::Eq(excess, vZero))) {
                    const auto arg = hn::Max(vMinExp, hn::Neg(excess));
                    w = hn::Mul(vTapW, FastAccurateExp2(d, arg));
                }

                sum0 = hn::Add(sum0, hn::Mul(n0, w));
                sum1 = hn::Add(sum1, hn::Mul(n1, w));
                sum2 = hn::Add(sum2, hn::Mul(n2, w));
                weightSum = hn::Add(weightSum, w);
            }
        }

        const auto invW = hn::Div(hn::Set(d, 1.0f), weightSum);
        const auto o0 = hn::Mul(sum0, invW);
        const auto o1 = hn::Mul(sum1, invW);
        const auto o2 = hn::Mul(sum2, invW);
        const auto det0 = hn::Sub(v0, o0);
        const auto det1 = hn::Sub(v1, o1);
        const auto det2 = hn::Sub(v2, o2);
        hn::StoreInterleaved3(o0, o1, o2, d, nextRow + static_cast<size_t>(x) * 3);
        hn::StoreInterleaved3(det0, det1, det2, d, detailRow + static_cast<size_t>(x) * 3);
    }

    for (; x < width; ++x) {
        scalarPixel(x);
    }
}

void accumulateThresholdedImpl(
    const float* HWY_RESTRICT detail,
    float* HWY_RESTRICT filtered,
    size_t pixelCount,
    const float thresholds[3]
) {
    const float t0 = thresholds[0];
    const float t1 = thresholds[1];
    const float t2 = thresholds[2];

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    if (t0 == 0.0f && t1 == 0.0f && t2 == 0.0f) {
        const size_t n = pixelCount * 3;
        size_t i = 0;
        for (; i + lanes <= n; i += lanes) {
            hn::StoreU(hn::Add(hn::LoadU(d, filtered + i), hn::LoadU(d, detail + i)), d, filtered + i);
        }
        for (; i < n; ++i) filtered[i] += detail[i];
        return;
    }

    const auto vt0 = hn::Set(d, t0);
    const auto vt1 = hn::Set(d, t1);
    const auto vt2 = hn::Set(d, t2);
    const auto vZero = hn::Zero(d);

    size_t i = 0;
    for (; i + lanes <= pixelCount; i += lanes) {
        hn::Vec<decltype(d)> d0, d1, d2;
        hn::Vec<decltype(d)> a0, a1, a2;
        hn::LoadInterleaved3(d, detail + i * 3, d0, d1, d2);
        hn::LoadInterleaved3(d, filtered + i * 3, a0, a1, a2);

        const auto s0 = (t0 == 0.0f) ? d0 : hn::CopySign(hn::Max(vZero, hn::Sub(hn::Abs(d0), vt0)), d0);
        const auto s1 = (t1 == 0.0f) ? d1 : hn::CopySign(hn::Max(vZero, hn::Sub(hn::Abs(d1), vt1)), d1);
        const auto s2 = (t2 == 0.0f) ? d2 : hn::CopySign(hn::Max(vZero, hn::Sub(hn::Abs(d2), vt2)), d2);

        hn::StoreInterleaved3(hn::Add(a0, s0), hn::Add(a1, s1), hn::Add(a2, s2), d, filtered + i * 3);
    }

    for (; i < pixelCount; ++i) {
        const float* in = detail + i * 3;
        float* out = filtered + i * 3;
        out[0] += (t0 == 0.0f) ? in[0] : std::copysign(std::max(0.0f, std::abs(in[0]) - t0), in[0]);
        out[1] += (t1 == 0.0f) ? in[1] : std::copysign(std::max(0.0f, std::abs(in[1]) - t1), in[1]);
        out[2] += (t2 == 0.0f) ? in[2] : std::copysign(std::max(0.0f, std::abs(in[2]) - t2), in[2]);
    }
}

void transform3x3Impl(
    const float* HWY_RESTRICT src,
    float* HWY_RESTRICT dst,
    size_t pixelCount,
    const float matrix[9]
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

    size_t i = 0;
    for (; i + lanes <= pixelCount; i += lanes) {
        hn::Vec<decltype(d)> r, g, b;
        hn::LoadInterleaved3(d, src + i * 3, r, g, b);
        const auto o0 = hn::MulAdd(m00, r, hn::MulAdd(m01, g, hn::Mul(m02, b)));
        const auto o1 = hn::MulAdd(m10, r, hn::MulAdd(m11, g, hn::Mul(m12, b)));
        const auto o2 = hn::MulAdd(m20, r, hn::MulAdd(m21, g, hn::Mul(m22, b)));
        hn::StoreInterleaved3(o0, o1, o2, d, dst + i * 3);
    }
    for (; i < pixelCount; ++i) {
        const float r = src[i * 3 + 0];
        const float g = src[i * 3 + 1];
        const float b = src[i * 3 + 2];
        dst[i * 3 + 0] = matrix[0] * r + matrix[1] * g + matrix[2] * b;
        dst[i * 3 + 1] = matrix[3] * r + matrix[4] * g + matrix[5] * b;
        dst[i * 3 + 2] = matrix[6] * r + matrix[7] * g + matrix[8] * b;
    }
}

}
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace sony2fuji::eaw_hwy {
HWY_EXPORT(filterScaleRowImpl);
HWY_EXPORT(accumulateThresholdedImpl);
HWY_EXPORT(transform3x3Impl);

void filterScaleRow(
    const float* const* coarseRows,
    const float* sourceRow,
    float* nextRow,
    float* detailRow,
    int width,
    int coarseCols,
    int offsetX,
    int step,
    const float invVar[3]
) noexcept {
    HWY_DYNAMIC_DISPATCH(filterScaleRowImpl)(
        coarseRows, sourceRow, nextRow, detailRow, width, coarseCols, offsetX, step, invVar);
}

void accumulateThresholded(
    const float* detail,
    float* filtered,
    size_t pixelCount,
    const float thresholds[3]
) noexcept {
    HWY_DYNAMIC_DISPATCH(accumulateThresholdedImpl)(detail, filtered, pixelCount, thresholds);
}

void sumEnergy(
    const float* detail,
    size_t pixelCount,
    double outEnergy[3]
) noexcept {
    double e0 = 0.0;
    double e1 = 0.0;
    double e2 = 0.0;
    for (size_t i = 0; i < pixelCount; ++i) {
        const double d0 = static_cast<double>(detail[i * 3 + 0]);
        const double d1 = static_cast<double>(detail[i * 3 + 1]);
        const double d2 = static_cast<double>(detail[i * 3 + 2]);
        e0 += d0 * d0;
        e1 += d1 * d1;
        e2 += d2 * d2;
    }
    outEnergy[0] = e0;
    outEnergy[1] = e1;
    outEnergy[2] = e2;
}

void transform3x3(
    const float* src,
    float* dst,
    size_t pixelCount,
    const float matrix[9]
) noexcept {
    HWY_DYNAMIC_DISPATCH(transform3x3Impl)(src, dst, pixelCount, matrix);
}

}
#endif
