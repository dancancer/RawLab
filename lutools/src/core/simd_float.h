#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#if defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(_M_ARM64)
#define RAWLAB_SIMD_NEON 1
#if defined(_MSC_VER)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#elif defined(__SSE2__) || (defined(_MSC_VER) && (defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)))
#define RAWLAB_SIMD_SSE2 1
#include <emmintrin.h>
#endif

namespace sony2fuji {
namespace simd {

// Non-negative cyclic ring buffer index for possibly negative warmup row coordinates.
inline int ringSlot(int index, int period) noexcept {
    const int m = index % period;
    return m < 0 ? m + period : m;
}

// Deterministic horizontal-strip partition plan for race-free in-place vertical-halo filters.
// Guarantees every partition has height >= 2 * halo whenever numPartitions > 1 so boundary halo
// zones [B - halo, B + halo) are strictly disjoint and never cross image extents [0, height).
struct RowPartitionPlan {
    static constexpr int kStripRows = 64;
    static constexpr int kMaxPartitions = 32;

    int numPartitions = 1;
    std::array<int, kMaxPartitions + 1> starts{};

    static RowPartitionPlan build(int width, int height, int halo) noexcept {
        RowPartitionPlan plan;
        plan.starts[0] = 0;
        if (width <= 0 || height <= 0) {
            plan.numPartitions = 0;
            return plan;
        }
        const int safeHalo = std::max(1, halo);
        const int minHaloRows = 2 * safeHalo;
        const int minStripRows = std::max(kStripRows, minHaloRows);
        const size_t totalPixels = static_cast<size_t>(width) * static_cast<size_t>(height);

        int count = 1;
        if (totalPixels >= 65536u) {
            if (height >= 4 * minStripRows) {
                count = std::min(kMaxPartitions, height / minStripRows);
            } else if (height >= 4 * minHaloRows) {
                count = std::min(kMaxPartitions, height / minHaloRows);
            }
        }
        plan.numPartitions = std::max(1, count);
        for (int p = 0; p <= plan.numPartitions; ++p) {
            plan.starts[static_cast<size_t>(p)] =
                static_cast<int>((static_cast<int64_t>(p) * static_cast<int64_t>(height)) / plan.numPartitions);
        }
        return plan;
    }

    int colsPerPartition(int width, int height) const noexcept {
        if (numPartitions <= 0 || width <= 0 || height <= 0) return 0;
        const int rowsPerPart = (height + numPartitions - 1) / numPartitions;
        const int64_t cols = static_cast<int64_t>(width) * static_cast<int64_t>(std::max(1, rowsPerPart));
        return static_cast<int>(std::min<int64_t>(cols, static_cast<int64_t>(std::numeric_limits<int>::max())));
    }
};

#if defined(RAWLAB_SIMD_NEON)
inline float32x4_t fmadd_f32(float32x4_t acc, float32x4_t a, float32x4_t b) noexcept {
#if defined(__ARM_FEATURE_FMA) || defined(__aarch64__) || defined(_M_ARM64)
    return vfmaq_f32(acc, a, b);
#else
    return vmlaq_f32(acc, a, b);
#endif
}
#endif

// 1D horizontal convolution with clamp-to-edge boundaries and exact tap accumulation order [-radius, +radius].
// Precondition: src != dst, width > 0, radius >= 0, weights has (2 * radius + 1) entries.
inline void convolveRowHorizontal(
    const float* src,
    float* dst,
    int width,
    const float* weights,
    int radius
) noexcept {
    if (width <= 0) return;
    if (radius <= 0) {
        const float w0 = weights[0];
        for (int x = 0; x < width; ++x) dst[x] = src[x] * w0;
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

#if defined(RAWLAB_SIMD_NEON)
    for (; x + 16 <= interiorEnd; x += 16) {
        const float* base = src + x - radius;
        const float32x4_t w0 = vdupq_n_f32(weights[0]);
        float32x4_t a0 = vmulq_f32(vld1q_f32(base + 0), w0);
        float32x4_t a1 = vmulq_f32(vld1q_f32(base + 4), w0);
        float32x4_t a2 = vmulq_f32(vld1q_f32(base + 8), w0);
        float32x4_t a3 = vmulq_f32(vld1q_f32(base + 12), w0);
        for (int t = 1; t < tapCount; ++t) {
            const float32x4_t wt = vdupq_n_f32(weights[t]);
            const float* p = base + t;
            a0 = fmadd_f32(a0, vld1q_f32(p + 0), wt);
            a1 = fmadd_f32(a1, vld1q_f32(p + 4), wt);
            a2 = fmadd_f32(a2, vld1q_f32(p + 8), wt);
            a3 = fmadd_f32(a3, vld1q_f32(p + 12), wt);
        }
        vst1q_f32(dst + x + 0, a0);
        vst1q_f32(dst + x + 4, a1);
        vst1q_f32(dst + x + 8, a2);
        vst1q_f32(dst + x + 12, a3);
    }
    for (; x + 4 <= interiorEnd; x += 4) {
        const float* base = src + x - radius;
        float32x4_t a0 = vmulq_f32(vld1q_f32(base), vdupq_n_f32(weights[0]));
        for (int t = 1; t < tapCount; ++t) {
            a0 = fmadd_f32(a0, vld1q_f32(base + t), vdupq_n_f32(weights[t]));
        }
        vst1q_f32(dst + x, a0);
    }
#elif defined(RAWLAB_SIMD_SSE2)
    for (; x + 8 <= interiorEnd; x += 8) {
        const float* base = src + x - radius;
        const __m128 w0 = _mm_set1_ps(weights[0]);
        __m128 a0 = _mm_mul_ps(_mm_loadu_ps(base + 0), w0);
        __m128 a1 = _mm_mul_ps(_mm_loadu_ps(base + 4), w0);
        for (int t = 1; t < tapCount; ++t) {
            const __m128 wt = _mm_set1_ps(weights[t]);
            const float* p = base + t;
            a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(p + 0), wt));
            a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(p + 4), wt));
        }
        _mm_storeu_ps(dst + x + 0, a0);
        _mm_storeu_ps(dst + x + 4, a1);
    }
    for (; x + 4 <= interiorEnd; x += 4) {
        const float* base = src + x - radius;
        __m128 a0 = _mm_mul_ps(_mm_loadu_ps(base), _mm_set1_ps(weights[0]));
        for (int t = 1; t < tapCount; ++t) {
            a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(base + t), _mm_set1_ps(weights[t])));
        }
        _mm_storeu_ps(dst + x, a0);
    }
#endif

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

// 1D vertical convolution across row pointers with sequential L1 reads across x.
inline void convolveRowVertical(
    const float* const* rowPtrs,
    float* dst,
    int width,
    const float* weights,
    int tapCount
) noexcept {
    if (width <= 0 || tapCount <= 0) return;
    int x = 0;

#if defined(RAWLAB_SIMD_NEON)
    for (; x + 16 <= width; x += 16) {
        const float32x4_t w0 = vdupq_n_f32(weights[0]);
        const float* r0 = rowPtrs[0] + x;
        float32x4_t a0 = vmulq_f32(vld1q_f32(r0 + 0), w0);
        float32x4_t a1 = vmulq_f32(vld1q_f32(r0 + 4), w0);
        float32x4_t a2 = vmulq_f32(vld1q_f32(r0 + 8), w0);
        float32x4_t a3 = vmulq_f32(vld1q_f32(r0 + 12), w0);
        for (int t = 1; t < tapCount; ++t) {
            const float32x4_t wt = vdupq_n_f32(weights[t]);
            const float* rt = rowPtrs[t] + x;
            a0 = fmadd_f32(a0, vld1q_f32(rt + 0), wt);
            a1 = fmadd_f32(a1, vld1q_f32(rt + 4), wt);
            a2 = fmadd_f32(a2, vld1q_f32(rt + 8), wt);
            a3 = fmadd_f32(a3, vld1q_f32(rt + 12), wt);
        }
        vst1q_f32(dst + x + 0, a0);
        vst1q_f32(dst + x + 4, a1);
        vst1q_f32(dst + x + 8, a2);
        vst1q_f32(dst + x + 12, a3);
    }
    for (; x + 4 <= width; x += 4) {
        float32x4_t a0 = vmulq_f32(vld1q_f32(rowPtrs[0] + x), vdupq_n_f32(weights[0]));
        for (int t = 1; t < tapCount; ++t) {
            a0 = fmadd_f32(a0, vld1q_f32(rowPtrs[t] + x), vdupq_n_f32(weights[t]));
        }
        vst1q_f32(dst + x, a0);
    }
#elif defined(RAWLAB_SIMD_SSE2)
    for (; x + 8 <= width; x += 8) {
        const __m128 w0 = _mm_set1_ps(weights[0]);
        const float* r0 = rowPtrs[0] + x;
        __m128 a0 = _mm_mul_ps(_mm_loadu_ps(r0 + 0), w0);
        __m128 a1 = _mm_mul_ps(_mm_loadu_ps(r0 + 4), w0);
        for (int t = 1; t < tapCount; ++t) {
            const __m128 wt = _mm_set1_ps(weights[t]);
            const float* rt = rowPtrs[t] + x;
            a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(rt + 0), wt));
            a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(rt + 4), wt));
        }
        _mm_storeu_ps(dst + x + 0, a0);
        _mm_storeu_ps(dst + x + 4, a1);
    }
    for (; x + 4 <= width; x += 4) {
        __m128 a0 = _mm_mul_ps(_mm_loadu_ps(rowPtrs[0] + x), _mm_set1_ps(weights[0]));
        for (int t = 1; t < tapCount; ++t) {
            a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(rowPtrs[t] + x), _mm_set1_ps(weights[t])));
        }
        _mm_storeu_ps(dst + x, a0);
    }
#endif

    for (; x < width; ++x) {
        float sum = rowPtrs[0][x] * weights[0];
        for (int t = 1; t < tapCount; ++t) {
            sum += rowPtrs[t][x] * weights[t];
        }
        dst[x] = sum;
    }
}

// 1D horizontal sliding min & max over [x - radius, x + radius] with clamped borders.
// Precondition: src contains finite floats (NEON vmin/vmax and SSE2 min/max differ on NaN order).
inline void minMaxRowHorizontal(
    const float* src,
    float* dstMin,
    float* dstMax,
    int width,
    int radius
) noexcept {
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

#if defined(RAWLAB_SIMD_NEON)
    for (; x + 8 <= interiorEnd; x += 8) {
        const float* base = src + x - radius;
        float32x4_t lo0 = vld1q_f32(base + 0);
        float32x4_t hi0 = lo0;
        float32x4_t lo1 = vld1q_f32(base + 4);
        float32x4_t hi1 = lo1;
        for (int t = 1; t < tapCount; ++t) {
            const float32x4_t v0 = vld1q_f32(base + t);
            const float32x4_t v1 = vld1q_f32(base + t + 4);
            lo0 = vminq_f32(lo0, v0);
            hi0 = vmaxq_f32(hi0, v0);
            lo1 = vminq_f32(lo1, v1);
            hi1 = vmaxq_f32(hi1, v1);
        }
        vst1q_f32(dstMin + x + 0, lo0);
        vst1q_f32(dstMax + x + 0, hi0);
        vst1q_f32(dstMin + x + 4, lo1);
        vst1q_f32(dstMax + x + 4, hi1);
    }
    for (; x + 4 <= interiorEnd; x += 4) {
        const float* base = src + x - radius;
        float32x4_t lo0 = vld1q_f32(base);
        float32x4_t hi0 = lo0;
        for (int t = 1; t < tapCount; ++t) {
            const float32x4_t v0 = vld1q_f32(base + t);
            lo0 = vminq_f32(lo0, v0);
            hi0 = vmaxq_f32(hi0, v0);
        }
        vst1q_f32(dstMin + x, lo0);
        vst1q_f32(dstMax + x, hi0);
    }
#elif defined(RAWLAB_SIMD_SSE2)
    for (; x + 8 <= interiorEnd; x += 8) {
        const float* base = src + x - radius;
        __m128 lo0 = _mm_loadu_ps(base + 0);
        __m128 hi0 = lo0;
        __m128 lo1 = _mm_loadu_ps(base + 4);
        __m128 hi1 = lo1;
        for (int t = 1; t < tapCount; ++t) {
            const __m128 v0 = _mm_loadu_ps(base + t);
            const __m128 v1 = _mm_loadu_ps(base + t + 4);
            lo0 = _mm_min_ps(lo0, v0);
            hi0 = _mm_max_ps(hi0, v0);
            lo1 = _mm_min_ps(lo1, v1);
            hi1 = _mm_max_ps(hi1, v1);
        }
        _mm_storeu_ps(dstMin + x + 0, lo0);
        _mm_storeu_ps(dstMax + x + 0, hi0);
        _mm_storeu_ps(dstMin + x + 4, lo1);
        _mm_storeu_ps(dstMax + x + 4, hi1);
    }
    for (; x + 4 <= interiorEnd; x += 4) {
        const float* base = src + x - radius;
        __m128 lo0 = _mm_loadu_ps(base);
        __m128 hi0 = lo0;
        for (int t = 1; t < tapCount; ++t) {
            const __m128 v0 = _mm_loadu_ps(base + t);
            lo0 = _mm_min_ps(lo0, v0);
            hi0 = _mm_max_ps(hi0, v0);
        }
        _mm_storeu_ps(dstMin + x, lo0);
        _mm_storeu_ps(dstMax + x, hi0);
    }
#endif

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

// 1D vertical min & max reduction across row pointers.
// Precondition: minRows and maxRows contain finite floats.
inline void minMaxRowVertical(
    const float* const* minRows,
    const float* const* maxRows,
    float* dstMin,
    float* dstMax,
    int width,
    int tapCount
) noexcept {
    if (width <= 0 || tapCount <= 0) return;
    int x = 0;

#if defined(RAWLAB_SIMD_NEON)
    for (; x + 8 <= width; x += 8) {
        float32x4_t lo0 = vld1q_f32(minRows[0] + x + 0);
        float32x4_t lo1 = vld1q_f32(minRows[0] + x + 4);
        float32x4_t hi0 = vld1q_f32(maxRows[0] + x + 0);
        float32x4_t hi1 = vld1q_f32(maxRows[0] + x + 4);
        for (int t = 1; t < tapCount; ++t) {
            lo0 = vminq_f32(lo0, vld1q_f32(minRows[t] + x + 0));
            lo1 = vminq_f32(lo1, vld1q_f32(minRows[t] + x + 4));
            hi0 = vmaxq_f32(hi0, vld1q_f32(maxRows[t] + x + 0));
            hi1 = vmaxq_f32(hi1, vld1q_f32(maxRows[t] + x + 4));
        }
        vst1q_f32(dstMin + x + 0, lo0);
        vst1q_f32(dstMin + x + 4, lo1);
        vst1q_f32(dstMax + x + 0, hi0);
        vst1q_f32(dstMax + x + 4, hi1);
    }
    for (; x + 4 <= width; x += 4) {
        float32x4_t lo0 = vld1q_f32(minRows[0] + x);
        float32x4_t hi0 = vld1q_f32(maxRows[0] + x);
        for (int t = 1; t < tapCount; ++t) {
            lo0 = vminq_f32(lo0, vld1q_f32(minRows[t] + x));
            hi0 = vmaxq_f32(hi0, vld1q_f32(maxRows[t] + x));
        }
        vst1q_f32(dstMin + x, lo0);
        vst1q_f32(dstMax + x, hi0);
    }
#elif defined(RAWLAB_SIMD_SSE2)
    for (; x + 8 <= width; x += 8) {
        __m128 lo0 = _mm_loadu_ps(minRows[0] + x + 0);
        __m128 lo1 = _mm_loadu_ps(minRows[0] + x + 4);
        __m128 hi0 = _mm_loadu_ps(maxRows[0] + x + 0);
        __m128 hi1 = _mm_loadu_ps(maxRows[0] + x + 4);
        for (int t = 1; t < tapCount; ++t) {
            lo0 = _mm_min_ps(lo0, _mm_loadu_ps(minRows[t] + x + 0));
            lo1 = _mm_min_ps(lo1, _mm_loadu_ps(minRows[t] + x + 4));
            hi0 = _mm_max_ps(hi0, _mm_loadu_ps(maxRows[t] + x + 0));
            hi1 = _mm_max_ps(hi1, _mm_loadu_ps(maxRows[t] + x + 4));
        }
        _mm_storeu_ps(dstMin + x + 0, lo0);
        _mm_storeu_ps(dstMin + x + 4, lo1);
        _mm_storeu_ps(dstMax + x + 0, hi0);
        _mm_storeu_ps(dstMax + x + 4, hi1);
    }
    for (; x + 4 <= width; x += 4) {
        __m128 lo0 = _mm_loadu_ps(minRows[0] + x);
        __m128 hi0 = _mm_loadu_ps(maxRows[0] + x);
        for (int t = 1; t < tapCount; ++t) {
            lo0 = _mm_min_ps(lo0, _mm_loadu_ps(minRows[t] + x));
            hi0 = _mm_max_ps(hi0, _mm_loadu_ps(maxRows[t] + x));
        }
        _mm_storeu_ps(dstMin + x, lo0);
        _mm_storeu_ps(dstMax + x, hi0);
    }
#endif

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

// 3-tap horizontal maximum with clamped borders (src != dst).
// Precondition: src contains finite floats (NEON vmaxq_f32 and SSE2 _mm_max_ps differ on NaN order).
inline void max3RowHorizontal(const float* src, float* dst, int width) noexcept {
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

#if defined(RAWLAB_SIMD_NEON)
    for (; x + 8 <= interiorEnd; x += 8) {
        const float32x4_t m0 = vmaxq_f32(
            vmaxq_f32(vld1q_f32(src + x - 1), vld1q_f32(src + x)),
            vld1q_f32(src + x + 1));
        const float32x4_t m1 = vmaxq_f32(
            vmaxq_f32(vld1q_f32(src + x + 3), vld1q_f32(src + x + 4)),
            vld1q_f32(src + x + 5));
        vst1q_f32(dst + x + 0, m0);
        vst1q_f32(dst + x + 4, m1);
    }
    for (; x + 4 <= interiorEnd; x += 4) {
        const float32x4_t m0 = vmaxq_f32(
            vmaxq_f32(vld1q_f32(src + x - 1), vld1q_f32(src + x)),
            vld1q_f32(src + x + 1));
        vst1q_f32(dst + x, m0);
    }
#elif defined(RAWLAB_SIMD_SSE2)
    for (; x + 8 <= interiorEnd; x += 8) {
        const __m128 m0 = _mm_max_ps(
            _mm_max_ps(_mm_loadu_ps(src + x - 1), _mm_loadu_ps(src + x)),
            _mm_loadu_ps(src + x + 1));
        const __m128 m1 = _mm_max_ps(
            _mm_max_ps(_mm_loadu_ps(src + x + 3), _mm_loadu_ps(src + x + 4)),
            _mm_loadu_ps(src + x + 5));
        _mm_storeu_ps(dst + x + 0, m0);
        _mm_storeu_ps(dst + x + 4, m1);
    }
    for (; x + 4 <= interiorEnd; x += 4) {
        const __m128 m0 = _mm_max_ps(
            _mm_max_ps(_mm_loadu_ps(src + x - 1), _mm_loadu_ps(src + x)),
            _mm_loadu_ps(src + x + 1));
        _mm_storeu_ps(dst + x, m0);
    }
#endif

    for (; x < interiorEnd; ++x) {
        dst[x] = std::max(std::max(src[x - 1], src[x]), src[x + 1]);
    }
    dst[width - 1] = std::max(src[width - 2], src[width - 1]);
}

// 3-tap vertical maximum across row0, row1, row2.
// Precondition: input rows contain finite floats.
inline void max3RowVertical(
    const float* row0,
    const float* row1,
    const float* row2,
    float* dst,
    int width
) noexcept {
    if (width <= 0) return;
    int x = 0;

#if defined(RAWLAB_SIMD_NEON)
    for (; x + 16 <= width; x += 16) {
        vst1q_f32(dst + x + 0, vmaxq_f32(vmaxq_f32(vld1q_f32(row0 + x + 0), vld1q_f32(row1 + x + 0)), vld1q_f32(row2 + x + 0)));
        vst1q_f32(dst + x + 4, vmaxq_f32(vmaxq_f32(vld1q_f32(row0 + x + 4), vld1q_f32(row1 + x + 4)), vld1q_f32(row2 + x + 4)));
        vst1q_f32(dst + x + 8, vmaxq_f32(vmaxq_f32(vld1q_f32(row0 + x + 8), vld1q_f32(row1 + x + 8)), vld1q_f32(row2 + x + 8)));
        vst1q_f32(dst + x + 12, vmaxq_f32(vmaxq_f32(vld1q_f32(row0 + x + 12), vld1q_f32(row1 + x + 12)), vld1q_f32(row2 + x + 12)));
    }
    for (; x + 4 <= width; x += 4) {
        vst1q_f32(dst + x, vmaxq_f32(vmaxq_f32(vld1q_f32(row0 + x), vld1q_f32(row1 + x)), vld1q_f32(row2 + x)));
    }
#elif defined(RAWLAB_SIMD_SSE2)
    for (; x + 8 <= width; x += 8) {
        _mm_storeu_ps(dst + x + 0, _mm_max_ps(_mm_max_ps(_mm_loadu_ps(row0 + x + 0), _mm_loadu_ps(row1 + x + 0)), _mm_loadu_ps(row2 + x + 0)));
        _mm_storeu_ps(dst + x + 4, _mm_max_ps(_mm_max_ps(_mm_loadu_ps(row0 + x + 4), _mm_loadu_ps(row1 + x + 4)), _mm_loadu_ps(row2 + x + 4)));
    }
    for (; x + 4 <= width; x += 4) {
        _mm_storeu_ps(dst + x, _mm_max_ps(_mm_max_ps(_mm_loadu_ps(row0 + x), _mm_loadu_ps(row1 + x)), _mm_loadu_ps(row2 + x)));
    }
#endif

    for (; x < width; ++x) {
        dst[x] = std::max(std::max(row0[x], row1[x]), row2[x]);
    }
}

// 3x3 normalized Sobel gradient magnitude: sqrt(gx^2 + gy^2) with clamped x borders.
inline void sobelMagnitudeRow(
    const float* r0,
    const float* r1,
    const float* r2,
    float* dst,
    int width
) noexcept {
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

#if defined(RAWLAB_SIMD_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
    const float32x4_t kTwo = vdupq_n_f32(2.0f);
    const float32x4_t kScale = vdupq_n_f32(0.125f);
    for (; x + 4 <= interiorEnd; x += 4) {
        const float32x4_t t0 = vld1q_f32(r0 + x - 1);
        const float32x4_t t1 = vld1q_f32(r0 + x);
        const float32x4_t t2 = vld1q_f32(r0 + x + 1);
        const float32x4_t m0 = vld1q_f32(r1 + x - 1);
        const float32x4_t m2 = vld1q_f32(r1 + x + 1);
        const float32x4_t b0 = vld1q_f32(r2 + x - 1);
        const float32x4_t b1 = vld1q_f32(r2 + x);
        const float32x4_t b2 = vld1q_f32(r2 + x + 1);

        const float32x4_t right = vaddq_f32(fmadd_f32(t2, kTwo, m2), b2);
        const float32x4_t left = vaddq_f32(fmadd_f32(t0, kTwo, m0), b0);
        const float32x4_t gx = vmulq_f32(vsubq_f32(right, left), kScale);

        const float32x4_t bot = vaddq_f32(fmadd_f32(b0, kTwo, b1), b2);
        const float32x4_t top = vaddq_f32(fmadd_f32(t0, kTwo, t1), t2);
        const float32x4_t gy = vmulq_f32(vsubq_f32(bot, top), kScale);

        const float32x4_t magSq = fmadd_f32(vmulq_f32(gx, gx), gy, gy);
        vst1q_f32(dst + x, vsqrtq_f32(magSq));
    }
#elif defined(RAWLAB_SIMD_SSE2)
    const __m128 kTwo = _mm_set1_ps(2.0f);
    const __m128 kScale = _mm_set1_ps(0.125f);
    for (; x + 4 <= interiorEnd; x += 4) {
        const __m128 t0 = _mm_loadu_ps(r0 + x - 1);
        const __m128 t1 = _mm_loadu_ps(r0 + x);
        const __m128 t2 = _mm_loadu_ps(r0 + x + 1);
        const __m128 m0 = _mm_loadu_ps(r1 + x - 1);
        const __m128 m2 = _mm_loadu_ps(r1 + x + 1);
        const __m128 b0 = _mm_loadu_ps(r2 + x - 1);
        const __m128 b1 = _mm_loadu_ps(r2 + x);
        const __m128 b2 = _mm_loadu_ps(r2 + x + 1);

        const __m128 right = _mm_add_ps(_mm_add_ps(t2, _mm_mul_ps(kTwo, m2)), b2);
        const __m128 left = _mm_add_ps(_mm_add_ps(t0, _mm_mul_ps(kTwo, m0)), b0);
        const __m128 gx = _mm_mul_ps(_mm_sub_ps(right, left), kScale);

        const __m128 bot = _mm_add_ps(_mm_add_ps(b0, _mm_mul_ps(kTwo, b1)), b2);
        const __m128 top = _mm_add_ps(_mm_add_ps(t0, _mm_mul_ps(kTwo, t1)), t2);
        const __m128 gy = _mm_mul_ps(_mm_sub_ps(bot, top), kScale);

        const __m128 magSq = _mm_add_ps(_mm_mul_ps(gx, gx), _mm_mul_ps(gy, gy));
        _mm_storeu_ps(dst + x, _mm_sqrt_ps(magSq));
    }
#endif

    for (; x < interiorEnd; ++x) {
        const float gx = ((r0[x + 1] + 2.0f * r1[x + 1] + r2[x + 1]) -
                          (r0[x - 1] + 2.0f * r1[x - 1] + r2[x - 1])) * 0.125f;
        const float gy = ((r2[x - 1] + 2.0f * r2[x] + r2[x + 1]) -
                          (r0[x - 1] + 2.0f * r0[x] + r0[x + 1])) * 0.125f;
        dst[x] = std::sqrt(gx * gx + gy * gy);
    }
    dst[width - 1] = evalClamped(width - 1);
}

// 3-tap [1, 2, 1] * 0.25 horizontal blur with clamped borders (src != dst).
inline void blur121RowHorizontal(const float* src, float* dst, int width) noexcept {
    if (width <= 0) return;
    if (width == 1) {
        dst[0] = src[0];
        return;
    }
    dst[0] = (src[0] + 2.0f * src[0] + src[1]) * 0.25f;
    const int interiorEnd = width - 1;
    int x = 1;

#if defined(RAWLAB_SIMD_NEON)
    const float32x4_t kQuarter = vdupq_n_f32(0.25f);
    for (; x + 8 <= interiorEnd; x += 8) {
        const float32x4_t l0 = vld1q_f32(src + x - 1);
        const float32x4_t c0 = vld1q_f32(src + x + 0);
        const float32x4_t r0 = vld1q_f32(src + x + 1);
        const float32x4_t l1 = vld1q_f32(src + x + 3);
        const float32x4_t c1 = vld1q_f32(src + x + 4);
        const float32x4_t r1 = vld1q_f32(src + x + 5);
        vst1q_f32(dst + x + 0, vmulq_f32(vaddq_f32(vaddq_f32(l0, vaddq_f32(c0, c0)), r0), kQuarter));
        vst1q_f32(dst + x + 4, vmulq_f32(vaddq_f32(vaddq_f32(l1, vaddq_f32(c1, c1)), r1), kQuarter));
    }
    for (; x + 4 <= interiorEnd; x += 4) {
        const float32x4_t l0 = vld1q_f32(src + x - 1);
        const float32x4_t c0 = vld1q_f32(src + x + 0);
        const float32x4_t r0 = vld1q_f32(src + x + 1);
        vst1q_f32(dst + x, vmulq_f32(vaddq_f32(vaddq_f32(l0, vaddq_f32(c0, c0)), r0), kQuarter));
    }
#elif defined(RAWLAB_SIMD_SSE2)
    const __m128 kQuarter = _mm_set1_ps(0.25f);
    for (; x + 8 <= interiorEnd; x += 8) {
        const __m128 l0 = _mm_loadu_ps(src + x - 1);
        const __m128 c0 = _mm_loadu_ps(src + x + 0);
        const __m128 r0 = _mm_loadu_ps(src + x + 1);
        const __m128 l1 = _mm_loadu_ps(src + x + 3);
        const __m128 c1 = _mm_loadu_ps(src + x + 4);
        const __m128 r1 = _mm_loadu_ps(src + x + 5);
        _mm_storeu_ps(dst + x + 0, _mm_mul_ps(_mm_add_ps(_mm_add_ps(l0, _mm_add_ps(c0, c0)), r0), kQuarter));
        _mm_storeu_ps(dst + x + 4, _mm_mul_ps(_mm_add_ps(_mm_add_ps(l1, _mm_add_ps(c1, c1)), r1), kQuarter));
    }
    for (; x + 4 <= interiorEnd; x += 4) {
        const __m128 l0 = _mm_loadu_ps(src + x - 1);
        const __m128 c0 = _mm_loadu_ps(src + x + 0);
        const __m128 r0 = _mm_loadu_ps(src + x + 1);
        _mm_storeu_ps(dst + x, _mm_mul_ps(_mm_add_ps(_mm_add_ps(l0, _mm_add_ps(c0, c0)), r0), kQuarter));
    }
#endif

    for (; x < interiorEnd; ++x) {
        dst[x] = (src[x - 1] + 2.0f * src[x] + src[x + 1]) * 0.25f;
    }
    dst[width - 1] = (src[width - 2] + 2.0f * src[width - 1] + src[width - 1]) * 0.25f;
}

// 3-tap [1, 2, 1] * 0.25 vertical blur across row0, row1, row2.
inline void blur121RowVertical(
    const float* row0,
    const float* row1,
    const float* row2,
    float* dst,
    int width
) noexcept {
    if (width <= 0) return;
    int x = 0;

#if defined(RAWLAB_SIMD_NEON)
    const float32x4_t kQuarter = vdupq_n_f32(0.25f);
    for (; x + 8 <= width; x += 8) {
        const float32x4_t t0 = vld1q_f32(row0 + x + 0);
        const float32x4_t c0 = vld1q_f32(row1 + x + 0);
        const float32x4_t b0 = vld1q_f32(row2 + x + 0);
        const float32x4_t t1 = vld1q_f32(row0 + x + 4);
        const float32x4_t c1 = vld1q_f32(row1 + x + 4);
        const float32x4_t b1 = vld1q_f32(row2 + x + 4);
        vst1q_f32(dst + x + 0, vmulq_f32(vaddq_f32(vaddq_f32(t0, vaddq_f32(c0, c0)), b0), kQuarter));
        vst1q_f32(dst + x + 4, vmulq_f32(vaddq_f32(vaddq_f32(t1, vaddq_f32(c1, c1)), b1), kQuarter));
    }
    for (; x + 4 <= width; x += 4) {
        const float32x4_t t0 = vld1q_f32(row0 + x);
        const float32x4_t c0 = vld1q_f32(row1 + x);
        const float32x4_t b0 = vld1q_f32(row2 + x);
        vst1q_f32(dst + x, vmulq_f32(vaddq_f32(vaddq_f32(t0, vaddq_f32(c0, c0)), b0), kQuarter));
    }
#elif defined(RAWLAB_SIMD_SSE2)
    const __m128 kQuarter = _mm_set1_ps(0.25f);
    for (; x + 8 <= width; x += 8) {
        const __m128 t0 = _mm_loadu_ps(row0 + x + 0);
        const __m128 c0 = _mm_loadu_ps(row1 + x + 0);
        const __m128 b0 = _mm_loadu_ps(row2 + x + 0);
        const __m128 t1 = _mm_loadu_ps(row0 + x + 4);
        const __m128 c1 = _mm_loadu_ps(row1 + x + 4);
        const __m128 b1 = _mm_loadu_ps(row2 + x + 4);
        _mm_storeu_ps(dst + x + 0, _mm_mul_ps(_mm_add_ps(_mm_add_ps(t0, _mm_add_ps(c0, c0)), b0), kQuarter));
        _mm_storeu_ps(dst + x + 4, _mm_mul_ps(_mm_add_ps(_mm_add_ps(t1, _mm_add_ps(c1, c1)), b1), kQuarter));
    }
    for (; x + 4 <= width; x += 4) {
        const __m128 t0 = _mm_loadu_ps(row0 + x);
        const __m128 c0 = _mm_loadu_ps(row1 + x);
        const __m128 b0 = _mm_loadu_ps(row2 + x);
        _mm_storeu_ps(dst + x, _mm_mul_ps(_mm_add_ps(_mm_add_ps(t0, _mm_add_ps(c0, c0)), b0), kQuarter));
    }
#endif

    for (; x < width; ++x) {
        dst[x] = (row0[x] + 2.0f * row1[x] + row2[x]) * 0.25f;
    }
}

// Horizontal 3-pixel RGB sum on packed RGB float row (3 * width floats) with clamped borders.
// Computes dst[3*x + c] = src[3*clamp(x-1) + c] + src[3*x + c] + src[3*clamp(x+1) + c] bit-identically.
inline void sum3RowPackedRgb(const float* src, float* dst, int width) noexcept {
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

#if defined(RAWLAB_SIMD_NEON)
    for (; i + 8 <= interiorFloatsEnd; i += 8) {
        const float32x4_t s0 = vaddq_f32(
            vaddq_f32(vld1q_f32(src + i - 3), vld1q_f32(src + i + 0)),
            vld1q_f32(src + i + 3));
        const float32x4_t s1 = vaddq_f32(
            vaddq_f32(vld1q_f32(src + i + 1), vld1q_f32(src + i + 4)),
            vld1q_f32(src + i + 7));
        vst1q_f32(dst + i + 0, s0);
        vst1q_f32(dst + i + 4, s1);
    }
    for (; i + 4 <= interiorFloatsEnd; i += 4) {
        const float32x4_t s0 = vaddq_f32(
            vaddq_f32(vld1q_f32(src + i - 3), vld1q_f32(src + i)),
            vld1q_f32(src + i + 3));
        vst1q_f32(dst + i, s0);
    }
#elif defined(RAWLAB_SIMD_SSE2)
    for (; i + 8 <= interiorFloatsEnd; i += 8) {
        const __m128 s0 = _mm_add_ps(
            _mm_add_ps(_mm_loadu_ps(src + i - 3), _mm_loadu_ps(src + i + 0)),
            _mm_loadu_ps(src + i + 3));
        const __m128 s1 = _mm_add_ps(
            _mm_add_ps(_mm_loadu_ps(src + i + 1), _mm_loadu_ps(src + i + 4)),
            _mm_loadu_ps(src + i + 7));
        _mm_storeu_ps(dst + i + 0, s0);
        _mm_storeu_ps(dst + i + 4, s1);
    }
    for (; i + 4 <= interiorFloatsEnd; i += 4) {
        const __m128 s0 = _mm_add_ps(
            _mm_add_ps(_mm_loadu_ps(src + i - 3), _mm_loadu_ps(src + i)),
            _mm_loadu_ps(src + i + 3));
        _mm_storeu_ps(dst + i, s0);
    }
#endif

    for (; i < interiorFloatsEnd; ++i) {
        dst[i] = (src[i - 3] + src[i]) + src[i + 3];
    }

    const int last = (width - 1) * 3;
    for (int c = 0; c < 3; ++c) {
        dst[last + c] = (src[last - 3 + c] + src[last + c]) + src[last + c];
    }
}

// Fast exact-endpoint sRGB transfer LUTs for [0, 1] (< 5e-8 max absolute error vs std::pow).
// Values outside (knee, 1] fall back to exact linear segment (<= knee) or std::pow (> 1).
struct SrgbTransferLut {
    static constexpr int kSize = 4096;
    static constexpr float kDecodeKnee = 0.04045f;
    static constexpr float kDecodeScale = static_cast<float>(kSize) / (1.0f - kDecodeKnee);
    static constexpr float kEncodeKnee = 0.0031308f;
    static constexpr float kEncodeSqrtMin = 0.05595355216606f; // sqrt(0.0031308)
    static constexpr float kEncodeSqrtScale = static_cast<float>(kSize) / (1.0f - kEncodeSqrtMin);

    std::array<float, kSize + 1> decodeTable{};
    std::array<float, kSize + 1> encodeSqrtTable{};

    SrgbTransferLut() {
        for (int i = 0; i <= kSize; ++i) {
            const double frac = static_cast<double>(i) / static_cast<double>(kSize);
            const double x = static_cast<double>(kDecodeKnee) + frac * (1.0 - static_cast<double>(kDecodeKnee));
            decodeTable[static_cast<size_t>(i)] = static_cast<float>(std::pow((x + 0.055) / 1.055, 2.4));

            const double s = static_cast<double>(kEncodeSqrtMin) + frac * (1.0 - static_cast<double>(kEncodeSqrtMin));
            encodeSqrtTable[static_cast<size_t>(i)] = static_cast<float>(1.055 * std::pow(s, 2.0 / 2.4) - 0.055);
        }
        decodeTable[kSize] = 1.0f;
        encodeSqrtTable[kSize] = 1.0f;
    }

    static const SrgbTransferLut& instance() {
        static const SrgbTransferLut kLut;
        return kLut;
    }

    inline float decode(float x) const noexcept {
        if (!(x > kDecodeKnee)) return x / 12.92f;
        if (x >= 1.0f) return x == 1.0f ? 1.0f : std::pow((x + 0.055f) / 1.055f, 2.4f);
        const float scaled = std::clamp((x - kDecodeKnee) * kDecodeScale, 0.0f, static_cast<float>(kSize));
        const int idx = std::clamp(static_cast<int>(scaled), 0, kSize - 1);
        const float t = scaled - static_cast<float>(idx);
        const float lo = decodeTable[static_cast<size_t>(idx)];
        const float hi = decodeTable[static_cast<size_t>(idx + 1)];
        return lo + (hi - lo) * t;
    }

    inline float encode(float x) const noexcept {
        if (!(x > kEncodeKnee)) return 12.92f * x;
        if (x >= 1.0f) return x == 1.0f ? 1.0f : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
        const float s = std::sqrt(x);
        const float scaled = std::clamp((s - kEncodeSqrtMin) * kEncodeSqrtScale, 0.0f, static_cast<float>(kSize));
        const int idx = std::clamp(static_cast<int>(scaled), 0, kSize - 1);
        const float t = scaled - static_cast<float>(idx);
        const float lo = encodeSqrtTable[static_cast<size_t>(idx)];
        const float hi = encodeSqrtTable[static_cast<size_t>(idx + 1)];
        return lo + (hi - lo) * t;
    }
};

} // namespace simd
} // namespace sony2fuji
