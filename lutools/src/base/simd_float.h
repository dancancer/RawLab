#pragma once

#include "base/simd_ops.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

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

// 1D horizontal convolution with clamp-to-edge boundaries and exact tap accumulation order [-radius, +radius].
// Precondition: src != dst, width > 0, radius >= 0, weights has (2 * radius + 1) entries.
inline void convolveRowHorizontal(
    const float* src,
    float* dst,
    int width,
    const float* weights,
    int radius
) noexcept {
    simd_hwy::convolveRowHorizontal(src, dst, width, weights, radius);
}

// 1D vertical convolution across row pointers with sequential L1 reads across x.
inline void convolveRowVertical(
    const float* const* rowPtrs,
    float* dst,
    int width,
    const float* weights,
    int tapCount
) noexcept {
    simd_hwy::convolveRowVertical(rowPtrs, dst, width, weights, tapCount);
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
    simd_hwy::minMaxRowHorizontal(src, dstMin, dstMax, width, radius);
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
    simd_hwy::minMaxRowVertical(minRows, maxRows, dstMin, dstMax, width, tapCount);
}

// 3-tap horizontal maximum with clamped borders (src != dst).
// Precondition: src contains finite floats (NEON vmaxq_f32 and SSE2 _mm_max_ps differ on NaN order).
inline void max3RowHorizontal(const float* src, float* dst, int width) noexcept {
    simd_hwy::max3RowHorizontal(src, dst, width);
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
    simd_hwy::max3RowVertical(row0, row1, row2, dst, width);
}

// 3x3 normalized Sobel gradient magnitude: sqrt(gx^2 + gy^2) with clamped x borders.
inline void sobelMagnitudeRow(
    const float* r0,
    const float* r1,
    const float* r2,
    float* dst,
    int width
) noexcept {
    simd_hwy::sobelMagnitudeRow(r0, r1, r2, dst, width);
}

// 3-tap [1, 2, 1] * 0.25 horizontal blur with clamped borders (src != dst).
inline void blur121RowHorizontal(const float* src, float* dst, int width) noexcept {
    simd_hwy::blur121RowHorizontal(src, dst, width);
}

// 3-tap [1, 2, 1] * 0.25 vertical blur across row0, row1, row2.
inline void blur121RowVertical(
    const float* row0,
    const float* row1,
    const float* row2,
    float* dst,
    int width
) noexcept {
    simd_hwy::blur121RowVertical(row0, row1, row2, dst, width);
}

// Horizontal 3-pixel RGB sum on packed RGB float row (3 * width floats) with clamped borders.
// Computes dst[3*x + c] = src[3*clamp(x-1) + c] + src[3*x + c] + src[3*clamp(x+1) + c] bit-identically.
inline void sum3RowPackedRgb(const float* src, float* dst, int width) noexcept {
    simd_hwy::sum3RowPackedRgb(src, dst, width);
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
