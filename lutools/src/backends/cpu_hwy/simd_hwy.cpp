#undef HWY_TARGET_INCLUDE
#define HWY_TARGET_INCLUDE "backends/cpu_hwy/simd_hwy.cpp"
#include <hwy/foreach_target.h>
#include <hwy/highway.h>

#include "backends/cpu_hwy/simd_hwy.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

HWY_BEFORE_NAMESPACE();
namespace sony2fuji::simd_hwy::HWY_NAMESPACE {
namespace hn = hwy::HWY_NAMESPACE;

void convolveRowHorizontalImpl(
    const float* HWY_RESTRICT src,
    float* HWY_RESTRICT dst,
    int width,
    const float* HWY_RESTRICT weights,
    int radius
) {
    if (width <= 0) return;
    if (radius <= 0) {
        const float w0 = weights[0];
        const hn::ScalableTag<float> d;
        const size_t lanes = hn::Lanes(d);
        const auto vw0 = hn::Set(d, w0);
        int x = 0;
        for (; x + static_cast<int>(lanes) <= width; x += static_cast<int>(lanes)) {
            hn::StoreU(hn::Mul(hn::LoadU(d, src + x), vw0), d, dst + x);
        }
        for (; x < width; ++x) dst[x] = src[x] * w0;
        return;
    }

    const int tapCount = 2 * radius + 1;
    auto evalClamped = [&](int x) noexcept -> float {
        float sum = 0.0f;
        for (int k = -radius; k <= radius; ++k) {
            const int sx = std::clamp(x + k, 0, width - 1);
            sum += src[sx] * weights[k + radius];
        }
        return sum;
    };

    if (width <= 2 * radius) {
        for (int x = 0; x < width; ++x) dst[x] = evalClamped(x);
        return;
    }

    for (int x = 0; x < radius; ++x) dst[x] = evalClamped(x);

    const int interiorEnd = width - radius;
    int x = radius;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;
    const auto vw0 = hn::Set(d, weights[0]);

    for (; x + static_cast<int>(lanes2) <= interiorEnd; x += static_cast<int>(lanes2)) {
        const float* base = src + x - radius;
        auto a0 = hn::Mul(hn::LoadU(d, base), vw0);
        auto a1 = hn::Mul(hn::LoadU(d, base + lanes), vw0);
        for (int t = 1; t < tapCount; ++t) {
            const auto wt = hn::Set(d, weights[t]);
            const float* p = base + t;
            a0 = hn::MulAdd(hn::LoadU(d, p), wt, a0);
            a1 = hn::MulAdd(hn::LoadU(d, p + lanes), wt, a1);
        }
        hn::StoreU(a0, d, dst + x);
        hn::StoreU(a1, d, dst + x + lanes);
    }
    for (; x + static_cast<int>(lanes) <= interiorEnd; x += static_cast<int>(lanes)) {
        const float* base = src + x - radius;
        auto a0 = hn::Mul(hn::LoadU(d, base), vw0);
        for (int t = 1; t < tapCount; ++t) {
            a0 = hn::MulAdd(hn::LoadU(d, base + t), hn::Set(d, weights[t]), a0);
        }
        hn::StoreU(a0, d, dst + x);
    }

    for (; x < interiorEnd; ++x) {
        const float* base = src + x - radius;
        float sum = base[0] * weights[0];
        for (int t = 1; t < tapCount; ++t) {
            sum += base[t] * weights[t];
        }
        dst[x] = sum;
    }

    for (int rx = interiorEnd; rx < width; ++rx) dst[rx] = evalClamped(rx);
}

void convolveRowVerticalImpl(
    const float* const* HWY_RESTRICT rowPtrs,
    float* HWY_RESTRICT dst,
    int width,
    const float* HWY_RESTRICT weights,
    int tapCount
) {
    if (width <= 0 || tapCount <= 0) return;
    int x = 0;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;
    const auto vw0 = hn::Set(d, weights[0]);
    const float* r0 = rowPtrs[0];

    for (; x + static_cast<int>(lanes2) <= width; x += static_cast<int>(lanes2)) {
        auto a0 = hn::Mul(hn::LoadU(d, r0 + x), vw0);
        auto a1 = hn::Mul(hn::LoadU(d, r0 + x + lanes), vw0);
        for (int t = 1; t < tapCount; ++t) {
            const auto wt = hn::Set(d, weights[t]);
            const float* rt = rowPtrs[t] + x;
            a0 = hn::MulAdd(hn::LoadU(d, rt), wt, a0);
            a1 = hn::MulAdd(hn::LoadU(d, rt + lanes), wt, a1);
        }
        hn::StoreU(a0, d, dst + x);
        hn::StoreU(a1, d, dst + x + lanes);
    }
    for (; x + static_cast<int>(lanes) <= width; x += static_cast<int>(lanes)) {
        auto a0 = hn::Mul(hn::LoadU(d, r0 + x), vw0);
        for (int t = 1; t < tapCount; ++t) {
            a0 = hn::MulAdd(hn::LoadU(d, rowPtrs[t] + x), hn::Set(d, weights[t]), a0);
        }
        hn::StoreU(a0, d, dst + x);
    }

    for (; x < width; ++x) {
        float sum = r0[x] * weights[0];
        for (int t = 1; t < tapCount; ++t) {
            sum += rowPtrs[t][x] * weights[t];
        }
        dst[x] = sum;
    }
}

void minMaxRowHorizontalImpl(
    const float* HWY_RESTRICT src,
    float* HWY_RESTRICT dstMin,
    float* HWY_RESTRICT dstMax,
    int width,
    int radius
) {
    if (width <= 0) return;
    if (radius <= 0) {
        for (int x = 0; x < width; ++x) dstMin[x] = dstMax[x] = src[x];
        return;
    }

    const int tapCount = 2 * radius + 1;
    auto evalClamped = [&](int x) noexcept {
        float lo = src[x];
        float hi = lo;
        for (int k = -radius; k <= radius; ++k) {
            const float v = src[std::clamp(x + k, 0, width - 1)];
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        dstMin[x] = lo;
        dstMax[x] = hi;
    };

    if (width <= 2 * radius) {
        for (int x = 0; x < width; ++x) evalClamped(x);
        return;
    }

    for (int x = 0; x < radius; ++x) evalClamped(x);

    const int interiorEnd = width - radius;
    int x = radius;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;

    for (; x + static_cast<int>(lanes2) <= interiorEnd; x += static_cast<int>(lanes2)) {
        const float* base = src + x - radius;
        auto lo0 = hn::LoadU(d, base);
        auto hi0 = lo0;
        auto lo1 = hn::LoadU(d, base + lanes);
        auto hi1 = lo1;
        for (int t = 1; t < tapCount; ++t) {
            const auto v0 = hn::LoadU(d, base + t);
            const auto v1 = hn::LoadU(d, base + t + lanes);
            lo0 = hn::Min(lo0, v0);
            hi0 = hn::Max(hi0, v0);
            lo1 = hn::Min(lo1, v1);
            hi1 = hn::Max(hi1, v1);
        }
        hn::StoreU(lo0, d, dstMin + x);
        hn::StoreU(hi0, d, dstMax + x);
        hn::StoreU(lo1, d, dstMin + x + lanes);
        hn::StoreU(hi1, d, dstMax + x + lanes);
    }
    for (; x + static_cast<int>(lanes) <= interiorEnd; x += static_cast<int>(lanes)) {
        const float* base = src + x - radius;
        auto lo0 = hn::LoadU(d, base);
        auto hi0 = lo0;
        for (int t = 1; t < tapCount; ++t) {
            const auto v0 = hn::LoadU(d, base + t);
            lo0 = hn::Min(lo0, v0);
            hi0 = hn::Max(hi0, v0);
        }
        hn::StoreU(lo0, d, dstMin + x);
        hn::StoreU(hi0, d, dstMax + x);
    }

    for (; x < interiorEnd; ++x) {
        const float* base = src + x - radius;
        float lo = base[0];
        float hi = lo;
        for (int t = 1; t < tapCount; ++t) {
            lo = std::min(lo, base[t]);
            hi = std::max(hi, base[t]);
        }
        dstMin[x] = lo;
        dstMax[x] = hi;
    }

    for (int rx = interiorEnd; rx < width; ++rx) evalClamped(rx);
}

void minMaxRowVerticalImpl(
    const float* const* HWY_RESTRICT minRows,
    const float* const* HWY_RESTRICT maxRows,
    float* HWY_RESTRICT dstMin,
    float* HWY_RESTRICT dstMax,
    int width,
    int tapCount
) {
    if (width <= 0 || tapCount <= 0) return;
    int x = 0;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;

    for (; x + static_cast<int>(lanes2) <= width; x += static_cast<int>(lanes2)) {
        auto lo0 = hn::LoadU(d, minRows[0] + x);
        auto lo1 = hn::LoadU(d, minRows[0] + x + lanes);
        auto hi0 = hn::LoadU(d, maxRows[0] + x);
        auto hi1 = hn::LoadU(d, maxRows[0] + x + lanes);
        for (int t = 1; t < tapCount; ++t) {
            lo0 = hn::Min(lo0, hn::LoadU(d, minRows[t] + x));
            lo1 = hn::Min(lo1, hn::LoadU(d, minRows[t] + x + lanes));
            hi0 = hn::Max(hi0, hn::LoadU(d, maxRows[t] + x));
            hi1 = hn::Max(hi1, hn::LoadU(d, maxRows[t] + x + lanes));
        }
        hn::StoreU(lo0, d, dstMin + x);
        hn::StoreU(lo1, d, dstMin + x + lanes);
        hn::StoreU(hi0, d, dstMax + x);
        hn::StoreU(hi1, d, dstMax + x + lanes);
    }
    for (; x + static_cast<int>(lanes) <= width; x += static_cast<int>(lanes)) {
        auto lo0 = hn::LoadU(d, minRows[0] + x);
        auto hi0 = hn::LoadU(d, maxRows[0] + x);
        for (int t = 1; t < tapCount; ++t) {
            lo0 = hn::Min(lo0, hn::LoadU(d, minRows[t] + x));
            hi0 = hn::Max(hi0, hn::LoadU(d, maxRows[t] + x));
        }
        hn::StoreU(lo0, d, dstMin + x);
        hn::StoreU(hi0, d, dstMax + x);
    }

    for (; x < width; ++x) {
        float lo = minRows[0][x];
        float hi = maxRows[0][x];
        for (int t = 1; t < tapCount; ++t) {
            lo = std::min(lo, minRows[t][x]);
            hi = std::max(hi, maxRows[t][x]);
        }
        dstMin[x] = lo;
        dstMax[x] = hi;
    }
}

void max3RowHorizontalImpl(const float* HWY_RESTRICT src, float* HWY_RESTRICT dst, int width) {
    if (width <= 0) return;
    if (width == 1) {
        dst[0] = src[0];
        return;
    }
    if (width == 2) {
        const float m = std::max(src[0], src[1]);
        dst[0] = m;
        dst[1] = m;
        return;
    }

    dst[0] = std::max(src[0], src[1]);
    const int interiorEnd = width - 1;
    int x = 1;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;

    for (; x + static_cast<int>(lanes2) <= interiorEnd; x += static_cast<int>(lanes2)) {
        const auto m0 = hn::Max(
            hn::Max(hn::LoadU(d, src + x - 1), hn::LoadU(d, src + x)),
            hn::LoadU(d, src + x + 1));
        const auto m1 = hn::Max(
            hn::Max(hn::LoadU(d, src + x + lanes - 1), hn::LoadU(d, src + x + lanes)),
            hn::LoadU(d, src + x + lanes + 1));
        hn::StoreU(m0, d, dst + x);
        hn::StoreU(m1, d, dst + x + lanes);
    }
    for (; x + static_cast<int>(lanes) <= interiorEnd; x += static_cast<int>(lanes)) {
        const auto m0 = hn::Max(
            hn::Max(hn::LoadU(d, src + x - 1), hn::LoadU(d, src + x)),
            hn::LoadU(d, src + x + 1));
        hn::StoreU(m0, d, dst + x);
    }

    for (; x < interiorEnd; ++x) {
        dst[x] = std::max(std::max(src[x - 1], src[x]), src[x + 1]);
    }
    dst[width - 1] = std::max(src[width - 2], src[width - 1]);
}

void max3RowVerticalImpl(
    const float* HWY_RESTRICT row0,
    const float* HWY_RESTRICT row1,
    const float* HWY_RESTRICT row2,
    float* HWY_RESTRICT dst,
    int width
) {
    if (width <= 0) return;
    int x = 0;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;

    for (; x + static_cast<int>(lanes2) <= width; x += static_cast<int>(lanes2)) {
        const auto m0 = hn::Max(hn::Max(hn::LoadU(d, row0 + x), hn::LoadU(d, row1 + x)), hn::LoadU(d, row2 + x));
        const auto m1 = hn::Max(hn::Max(hn::LoadU(d, row0 + x + lanes), hn::LoadU(d, row1 + x + lanes)),
            hn::LoadU(d, row2 + x + lanes));
        hn::StoreU(m0, d, dst + x);
        hn::StoreU(m1, d, dst + x + lanes);
    }
    for (; x + static_cast<int>(lanes) <= width; x += static_cast<int>(lanes)) {
        hn::StoreU(
            hn::Max(hn::Max(hn::LoadU(d, row0 + x), hn::LoadU(d, row1 + x)), hn::LoadU(d, row2 + x)),
            d, dst + x);
    }

    for (; x < width; ++x) {
        dst[x] = std::max(std::max(row0[x], row1[x]), row2[x]);
    }
}

void sobelMagnitudeRowImpl(
    const float* HWY_RESTRICT r0,
    const float* HWY_RESTRICT r1,
    const float* HWY_RESTRICT r2,
    float* HWY_RESTRICT dst,
    int width
) {
    if (width <= 0) return;
    auto evalClamped = [&](int x) noexcept -> float {
        const int x0 = std::max(0, x - 1);
        const int x2 = std::min(width - 1, x + 1);
        const float gx = ((r0[x2] + 2.0f * r1[x2] + r2[x2]) -
                          (r0[x0] + 2.0f * r1[x0] + r2[x0])) * 0.125f;
        const float gy = ((r2[x0] + 2.0f * r2[x] + r2[x2]) -
                          (r0[x0] + 2.0f * r0[x] + r0[x2])) * 0.125f;
        return std::sqrt(gx * gx + gy * gy);
    };

    if (width <= 2) {
        for (int x = 0; x < width; ++x) dst[x] = evalClamped(x);
        return;
    }

    dst[0] = evalClamped(0);
    const int interiorEnd = width - 1;
    int x = 1;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const auto kTwo = hn::Set(d, 2.0f);
    const auto kScale = hn::Set(d, 0.125f);

    for (; x + static_cast<int>(lanes) <= interiorEnd; x += static_cast<int>(lanes)) {
        const auto t0 = hn::LoadU(d, r0 + x - 1);
        const auto t1 = hn::LoadU(d, r0 + x);
        const auto t2 = hn::LoadU(d, r0 + x + 1);
        const auto m0 = hn::LoadU(d, r1 + x - 1);
        const auto m2 = hn::LoadU(d, r1 + x + 1);
        const auto b0 = hn::LoadU(d, r2 + x - 1);
        const auto b1 = hn::LoadU(d, r2 + x);
        const auto b2 = hn::LoadU(d, r2 + x + 1);

        const auto right = hn::Add(hn::MulAdd(m2, kTwo, t2), b2);
        const auto left = hn::Add(hn::MulAdd(m0, kTwo, t0), b0);
        const auto gx = hn::Mul(hn::Sub(right, left), kScale);

        const auto bot = hn::Add(hn::MulAdd(b1, kTwo, b0), b2);
        const auto top = hn::Add(hn::MulAdd(t1, kTwo, t0), t2);
        const auto gy = hn::Mul(hn::Sub(bot, top), kScale);

        const auto magSq = hn::MulAdd(gx, gx, hn::Mul(gy, gy));
        hn::StoreU(hn::Sqrt(magSq), d, dst + x);
    }

    for (; x < interiorEnd; ++x) {
        const float gx = ((r0[x + 1] + 2.0f * r1[x + 1] + r2[x + 1]) -
                          (r0[x - 1] + 2.0f * r1[x - 1] + r2[x - 1])) * 0.125f;
        const float gy = ((r2[x - 1] + 2.0f * r2[x] + r2[x + 1]) -
                          (r0[x - 1] + 2.0f * r0[x] + r0[x + 1])) * 0.125f;
        dst[x] = std::sqrt(gx * gx + gy * gy);
    }
    dst[width - 1] = evalClamped(width - 1);
}

void blur121RowHorizontalImpl(const float* HWY_RESTRICT src, float* HWY_RESTRICT dst, int width) {
    if (width <= 0) return;
    if (width == 1) {
        dst[0] = src[0];
        return;
    }
    dst[0] = (src[0] + 2.0f * src[0] + src[1]) * 0.25f;
    const int interiorEnd = width - 1;
    int x = 1;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;
    const auto kQuarter = hn::Set(d, 0.25f);

    for (; x + static_cast<int>(lanes2) <= interiorEnd; x += static_cast<int>(lanes2)) {
        const auto l0 = hn::LoadU(d, src + x - 1);
        const auto c0 = hn::LoadU(d, src + x);
        const auto r0 = hn::LoadU(d, src + x + 1);
        const auto l1 = hn::LoadU(d, src + x + lanes - 1);
        const auto c1 = hn::LoadU(d, src + x + lanes);
        const auto r1 = hn::LoadU(d, src + x + lanes + 1);
        hn::StoreU(hn::Mul(hn::Add(hn::Add(l0, hn::Add(c0, c0)), r0), kQuarter), d, dst + x);
        hn::StoreU(hn::Mul(hn::Add(hn::Add(l1, hn::Add(c1, c1)), r1), kQuarter), d, dst + x + lanes);
    }
    for (; x + static_cast<int>(lanes) <= interiorEnd; x += static_cast<int>(lanes)) {
        const auto l0 = hn::LoadU(d, src + x - 1);
        const auto c0 = hn::LoadU(d, src + x);
        const auto r0 = hn::LoadU(d, src + x + 1);
        hn::StoreU(hn::Mul(hn::Add(hn::Add(l0, hn::Add(c0, c0)), r0), kQuarter), d, dst + x);
    }

    for (; x < interiorEnd; ++x) {
        dst[x] = (src[x - 1] + 2.0f * src[x] + src[x + 1]) * 0.25f;
    }
    dst[width - 1] = (src[width - 2] + 2.0f * src[width - 1] + src[width - 1]) * 0.25f;
}

void blur121RowVerticalImpl(
    const float* HWY_RESTRICT row0,
    const float* HWY_RESTRICT row1,
    const float* HWY_RESTRICT row2,
    float* HWY_RESTRICT dst,
    int width
) {
    if (width <= 0) return;
    int x = 0;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;
    const auto kQuarter = hn::Set(d, 0.25f);

    for (; x + static_cast<int>(lanes2) <= width; x += static_cast<int>(lanes2)) {
        const auto t0 = hn::LoadU(d, row0 + x);
        const auto c0 = hn::LoadU(d, row1 + x);
        const auto b0 = hn::LoadU(d, row2 + x);
        const auto t1 = hn::LoadU(d, row0 + x + lanes);
        const auto c1 = hn::LoadU(d, row1 + x + lanes);
        const auto b1 = hn::LoadU(d, row2 + x + lanes);
        hn::StoreU(hn::Mul(hn::Add(hn::Add(t0, hn::Add(c0, c0)), b0), kQuarter), d, dst + x);
        hn::StoreU(hn::Mul(hn::Add(hn::Add(t1, hn::Add(c1, c1)), b1), kQuarter), d, dst + x + lanes);
    }
    for (; x + static_cast<int>(lanes) <= width; x += static_cast<int>(lanes)) {
        const auto t0 = hn::LoadU(d, row0 + x);
        const auto c0 = hn::LoadU(d, row1 + x);
        const auto b0 = hn::LoadU(d, row2 + x);
        hn::StoreU(hn::Mul(hn::Add(hn::Add(t0, hn::Add(c0, c0)), b0), kQuarter), d, dst + x);
    }

    for (; x < width; ++x) {
        dst[x] = (row0[x] + 2.0f * row1[x] + row2[x]) * 0.25f;
    }
}

void sum3RowPackedRgbImpl(const float* HWY_RESTRICT src, float* HWY_RESTRICT dst, int width) {
    if (width <= 0) return;
    if (width == 1) {
        for (int c = 0; c < 3; ++c) dst[c] = (src[c] + src[c]) + src[c];
        return;
    }
    for (int c = 0; c < 3; ++c) {
        dst[c] = (src[c] + src[c]) + src[3 + c];
    }

    const int interiorFloatsEnd = (width - 1) * 3;
    int i = 3;

    const hn::ScalableTag<float> d;
    const size_t lanes = hn::Lanes(d);
    const size_t lanes2 = 2 * lanes;

    for (; i + static_cast<int>(lanes2) <= interiorFloatsEnd; i += static_cast<int>(lanes2)) {
        const auto s0 = hn::Add(
            hn::Add(hn::LoadU(d, src + i - 3), hn::LoadU(d, src + i)),
            hn::LoadU(d, src + i + 3));
        const auto s1 = hn::Add(
            hn::Add(hn::LoadU(d, src + i + lanes - 3), hn::LoadU(d, src + i + lanes)),
            hn::LoadU(d, src + i + lanes + 3));
        hn::StoreU(s0, d, dst + i);
        hn::StoreU(s1, d, dst + i + lanes);
    }
    for (; i + static_cast<int>(lanes) <= interiorFloatsEnd; i += static_cast<int>(lanes)) {
        const auto s0 = hn::Add(
            hn::Add(hn::LoadU(d, src + i - 3), hn::LoadU(d, src + i)),
            hn::LoadU(d, src + i + 3));
        hn::StoreU(s0, d, dst + i);
    }

    for (; i < interiorFloatsEnd; ++i) {
        dst[i] = (src[i - 3] + src[i]) + src[i + 3];
    }

    const int last = (width - 1) * 3;
    for (int c = 0; c < 3; ++c) {
        dst[last + c] = (src[last - 3 + c] + src[last + c]) + src[last + c];
    }
}

} // namespace sony2fuji::simd_hwy::HWY_NAMESPACE
HWY_AFTER_NAMESPACE();

#if HWY_ONCE
namespace sony2fuji::simd_hwy {
HWY_EXPORT(convolveRowHorizontalImpl);
HWY_EXPORT(convolveRowVerticalImpl);
HWY_EXPORT(minMaxRowHorizontalImpl);
HWY_EXPORT(minMaxRowVerticalImpl);
HWY_EXPORT(max3RowHorizontalImpl);
HWY_EXPORT(max3RowVerticalImpl);
HWY_EXPORT(sobelMagnitudeRowImpl);
HWY_EXPORT(blur121RowHorizontalImpl);
HWY_EXPORT(blur121RowVerticalImpl);
HWY_EXPORT(sum3RowPackedRgbImpl);

void convolveRowHorizontal(
    const float* src, float* dst, int width, const float* weights, int radius) noexcept {
    HWY_DYNAMIC_DISPATCH(convolveRowHorizontalImpl)(src, dst, width, weights, radius);
}

void convolveRowVertical(
    const float* const* rowPtrs, float* dst, int width, const float* weights, int tapCount) noexcept {
    HWY_DYNAMIC_DISPATCH(convolveRowVerticalImpl)(rowPtrs, dst, width, weights, tapCount);
}

void minMaxRowHorizontal(
    const float* src, float* dstMin, float* dstMax, int width, int radius) noexcept {
    HWY_DYNAMIC_DISPATCH(minMaxRowHorizontalImpl)(src, dstMin, dstMax, width, radius);
}

void minMaxRowVertical(
    const float* const* minRows, const float* const* maxRows,
    float* dstMin, float* dstMax, int width, int tapCount) noexcept {
    HWY_DYNAMIC_DISPATCH(minMaxRowVerticalImpl)(minRows, maxRows, dstMin, dstMax, width, tapCount);
}

void max3RowHorizontal(const float* src, float* dst, int width) noexcept {
    HWY_DYNAMIC_DISPATCH(max3RowHorizontalImpl)(src, dst, width);
}

void max3RowVertical(
    const float* row0, const float* row1, const float* row2, float* dst, int width) noexcept {
    HWY_DYNAMIC_DISPATCH(max3RowVerticalImpl)(row0, row1, row2, dst, width);
}

void sobelMagnitudeRow(
    const float* r0, const float* r1, const float* r2, float* dst, int width) noexcept {
    HWY_DYNAMIC_DISPATCH(sobelMagnitudeRowImpl)(r0, r1, r2, dst, width);
}

void blur121RowHorizontal(const float* src, float* dst, int width) noexcept {
    HWY_DYNAMIC_DISPATCH(blur121RowHorizontalImpl)(src, dst, width);
}

void blur121RowVertical(
    const float* row0, const float* row1, const float* row2, float* dst, int width) noexcept {
    HWY_DYNAMIC_DISPATCH(blur121RowVerticalImpl)(row0, row1, row2, dst, width);
}

void sum3RowPackedRgb(const float* src, float* dst, int width) noexcept {
    HWY_DYNAMIC_DISPATCH(sum3RowPackedRgbImpl)(src, dst, width);
}

} // namespace sony2fuji::simd_hwy
#endif
