#include "domain/effects/photo_sharpen_v2.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include "base/simd_float.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace sony2fuji {
namespace {

inline float smoothstep01(float x) noexcept {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

inline float lumaAt(const RGB& p) noexcept {
    return 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
}

void buildGaussianWeights(float sigma, int maxRadius, int& outRadius, std::vector<float>& outWeights) {
    outRadius = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, maxRadius);
    outWeights.resize(static_cast<size_t>(2 * outRadius + 1));
    const float invTwoSigmaSq = 0.5f / (sigma * sigma);
    float sum = 0.0f;
    for (int k = -outRadius; k <= outRadius; ++k) {
        const float w = std::exp(-float(k * k) * invTwoSigmaSq);
        outWeights[static_cast<size_t>(k + outRadius)] = w;
        sum += w;
    }
    for (float& w : outWeights) w /= sum;
}

inline void extractClampedLumaRow(const RGB* src, float* dst, int width) noexcept {
    for (int x = 0; x < width; ++x) {
        const RGB& p = src[x];
        if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) {
            dst[x] = 0.0f;
            continue;
        }
        dst[x] = lumaAt(RGB(std::clamp(p.r, 0.0f, 1.0f),
                            std::clamp(p.g, 0.0f, 1.0f),
                            std::clamp(p.b, 0.0f, 1.0f)));
    }
}

} // namespace

bool SharpenV2Options::valid() const {
    if (!std::isfinite(radius) || radius < 0.5f || radius > 3.0f) return false;
    if (!std::isfinite(detail) || detail < 0.0f || detail > 100.0f) return false;
    if (!std::isfinite(masking) || masking < 0.0f || masking > 100.0f) return false;
    return true;
}

SharpenMaskRange sharpenMaskRange(float masking) {
    SharpenMaskRange range;
    if (std::isfinite(masking) && masking > 0.0f) {
        const float m = std::clamp(masking / 100.0f, 0.0f, 1.0f);
        range.low = 0.06f * m;
        range.span = 0.05f * m;
    }
    return range;
}

SharpenV2Coefficients sharpenV2Coefficients(float amount, const SharpenV2Options& options) {
    SharpenV2Coefficients c;
    const float strength = std::clamp(amount, 0.0f, 2.0f);
    const float detailNorm = std::clamp(options.detail / 100.0f, 0.0f, 1.0f);
    c.coring = 0.012f * (1.0f - detailNorm);
    c.detailGain = strength * (0.7f + 1.2f * detailNorm);
    const SharpenMaskRange mask = sharpenMaskRange(options.masking);
    c.maskLow = mask.low;
    c.maskSpan = mask.span;
    return c;
}

void computeSharpenEdgeMask(
    const std::vector<float>& luma,
    int width,
    int height,
    float radius,
    float masking,
    std::vector<float>& outMask
) {
    outMask.clear();
    if (width <= 0 || height <= 0) return;
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    if (luma.size() != count) return;
    outMask.resize(count, 1.0f);

    if (!std::isfinite(masking) || masking <= 0.0f) return;
    const SharpenMaskRange maskRange = sharpenMaskRange(masking);
    const float clampedRadius = std::clamp(std::isfinite(radius) ? radius : 1.0f, 0.5f, 3.0f);

    int maskBlurRadius = 0;
    std::vector<float> maskWeights;
    buildGaussianWeights(0.5f * clampedRadius, 5, maskBlurRadius, maskWeights);
    const int maskTaps = 2 * maskBlurRadius + 1;
    const float low = maskRange.low;
    const float span = maskRange.span;

    const simd::RowPartitionPlan plan = simd::RowPartitionPlan::build(width, height, maskBlurRadius + 2);
    const size_t rowStride = static_cast<size_t>(width);

    parallelRowRanges(plan.numPartitions, plan.colsPerPartition(width, height), [&](int firstPart, int lastPart) {
        static constexpr int kMaxMaskTaps = 11;
        const int yBegin = plan.starts[static_cast<size_t>(firstPart)];
        const int yEnd = plan.starts[static_cast<size_t>(lastPart)];

        std::vector<float> lumaRing(3u * rowStride);
        std::vector<float> maxHRing(3u * rowStride);
        std::vector<float> maskHorizRing(static_cast<size_t>(maskTaps) * rowStride);
        std::vector<float> tmpSobel(rowStride);
        std::vector<float> tmpDilated(rowStride);
        std::vector<float> rowEdgeField(rowStride);

        auto lumaSlot = [&](int rowIdx) noexcept -> float* {
            return lumaRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, 3)) * rowStride;
        };
        auto maxHSlot = [&](int rowIdx) noexcept -> float* {
            return maxHRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, 3)) * rowStride;
        };
        auto maskHorizSlot = [&](int rowIdx) noexcept -> float* {
            return maskHorizRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, maskTaps)) * rowStride;
        };

        const int firstMaskRow = std::max(0, yBegin - maskBlurRadius);
        const int firstSobelRow = std::max(0, firstMaskRow - 1);
        int lumaLoadedUpTo = std::max(0, firstSobelRow - 1) - 1;
        int maxHUpTo = firstSobelRow - 1;
        int maskHUpTo = firstMaskRow - 1;

        auto ensureLumaLoaded = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, height - 1);
            while (lumaLoadedUpTo < clampedTarget) {
                ++lumaLoadedUpTo;
                const int sy = lumaLoadedUpTo;
                const float* src = luma.data() + static_cast<size_t>(sy) * rowStride;
                float* dst = lumaSlot(sy);
                for (int x = 0; x < width; ++x) {
                    const float v = src[x];
                    dst[x] = std::isfinite(v) ? v : 0.0f;
                }
            }
        };
        auto ensureMaxH = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, height - 1);
            while (maxHUpTo < clampedTarget) {
                ++maxHUpTo;
                const int r = maxHUpTo;
                ensureLumaLoaded(r + 1);
                simd::sobelMagnitudeRow(
                    lumaSlot(std::max(0, r - 1)),
                    lumaSlot(r),
                    lumaSlot(std::min(height - 1, r + 1)),
                    tmpSobel.data(), width);
                simd::max3RowHorizontal(tmpSobel.data(), maxHSlot(r), width);
            }
        };
        auto ensureMaskHoriz = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, height - 1);
            while (maskHUpTo < clampedTarget) {
                ++maskHUpTo;
                const int r = maskHUpTo;
                ensureMaxH(r + 1);
                simd::max3RowVertical(
                    maxHSlot(std::max(0, r - 1)),
                    maxHSlot(r),
                    maxHSlot(std::min(height - 1, r + 1)),
                    tmpDilated.data(), width);
                simd::convolveRowHorizontal(
                    tmpDilated.data(), maskHorizSlot(r), width, maskWeights.data(), maskBlurRadius);
            }
        };

        const float* maskPtrs[kMaxMaskTaps];
        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            ensureMaskHoriz(y + maskBlurRadius);
            for (int k = -maskBlurRadius; k <= maskBlurRadius; ++k) {
                maskPtrs[k + maskBlurRadius] = maskHorizSlot(std::clamp(y + k, 0, height - 1));
            }
            simd::convolveRowVertical(maskPtrs, rowEdgeField.data(), width, maskWeights.data(), maskTaps);

            float* dstRow = outMask.data() + static_cast<size_t>(y) * rowStride;
            for (int x = 0; x < width; ++x) {
                dstRow[x] = smoothstep01((rowEdgeField[static_cast<size_t>(x)] - low) / span);
            }
        }
    });
}

void applySharpenV2(ImageData& image, float amount, const SharpenV2Options& options, bool unbounded) {
    // Exact zero-value bypass when luminanceV2 is off or amount == 0.
    if (!options.valid() || !options.active() || !std::isfinite(amount) || amount <= 0.0f) return;
    const int w = image.width;
    const int h = image.height;
    if (w <= 0 || h <= 0) return;
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (image.pixels.size() != count) return;

    const float radius = std::clamp(options.radius, 0.5f, 3.0f);
    const SharpenV2Coefficients coefficients = sharpenV2Coefficients(amount, options);

    int blurRadius = 0;
    std::vector<float> blurWeights;
    buildGaussianWeights(radius, 9, blurRadius, blurWeights);
    const int blurTaps = 2 * blurRadius + 1;

    const bool hasMask = std::isfinite(options.masking) && options.masking > 0.0f;
    int maskBlurRadius = 0;
    std::vector<float> maskWeights;
    if (hasMask) {
        buildGaussianWeights(0.5f * radius, 5, maskBlurRadius, maskWeights);
    }
    const int maskTaps = hasMask ? (2 * maskBlurRadius + 1) : 0;
    const int maskHalo = hasMask ? (maskBlurRadius + 2) : 0; // +1 for 3x3 Sobel, +1 for 3x3 max dilation
    const int totalHalo = std::max(blurRadius, maskHalo);

    const float coring = coefficients.coring;
    const float detailGain = coefficients.detailGain;
    const float maskLow = coefficients.maskLow;
    const float maskSpan = coefficients.maskSpan;

    const simd::RowPartitionPlan plan = simd::RowPartitionPlan::build(w, h, totalHalo);
    const size_t rowStride = static_cast<size_t>(w);
    const int boundaryRowsPerCut = 2 * totalHalo;

    // Pre-snapshot only the 2*totalHalo luma rows straddling each inter-partition boundary so
    // parallel workers writing image.pixels in-place never race with neighbor halo reads.
    std::vector<float> boundaryLuma;
    if (plan.numPartitions > 1) {
        const int numCuts = plan.numPartitions - 1;
        boundaryLuma.resize(static_cast<size_t>(numCuts) *
                            static_cast<size_t>(boundaryRowsPerCut) * rowStride);
        parallelRowRanges(numCuts, w * boundaryRowsPerCut, [&](int firstCut, int lastCut) {
            for (int b = firstCut; b < lastCut; ++b) {
                const int cutRow = plan.starts[static_cast<size_t>(b + 1)];
                float* cutBase = boundaryLuma.data() +
                    static_cast<size_t>(b) * static_cast<size_t>(boundaryRowsPerCut) * rowStride;
                for (int dy = -totalHalo; dy < totalHalo; ++dy) {
                    const int sy = cutRow + dy;
                    const RGB* srcRow = image.pixels.data() + static_cast<size_t>(sy) * rowStride;
                    extractClampedLumaRow(srcRow, cutBase + static_cast<size_t>(dy + totalHalo) * rowStride, w);
                }
            }
        });
    }

    parallelRowRanges(plan.numPartitions, plan.colsPerPartition(w, h), [&](int firstPart, int lastPart) {
        static constexpr int kMaxBlurTaps = 19;
        static constexpr int kMaxMaskTaps = 11;

        const int yBegin = plan.starts[static_cast<size_t>(firstPart)];
        const int yEnd = plan.starts[static_cast<size_t>(lastPart)];
        const int lumaRingSize = 2 * totalHalo + 1;

        std::vector<float> lumaRing(static_cast<size_t>(lumaRingSize) * rowStride);
        std::vector<float> blurHorizRing(static_cast<size_t>(blurTaps) * rowStride);
        std::vector<float> rowBlur(rowStride);

        std::vector<float> maxHRing;
        std::vector<float> maskHorizRing;
        std::vector<float> tmpSobel;
        std::vector<float> tmpDilated;
        std::vector<float> rowEdgeField;
        if (hasMask) {
            maxHRing.resize(3u * rowStride);
            maskHorizRing.resize(static_cast<size_t>(maskTaps) * rowStride);
            tmpSobel.resize(rowStride);
            tmpDilated.resize(rowStride);
            rowEdgeField.resize(rowStride);
        }

        auto lumaSlot = [&](int rowIdx) noexcept -> float* {
            return lumaRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, lumaRingSize)) * rowStride;
        };
        auto blurHorizSlot = [&](int rowIdx) noexcept -> float* {
            return blurHorizRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, blurTaps)) * rowStride;
        };
        auto maxHSlot = [&](int rowIdx) noexcept -> float* {
            return maxHRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, 3)) * rowStride;
        };
        auto maskHorizSlot = [&](int rowIdx) noexcept -> float* {
            return maskHorizRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, maskTaps)) * rowStride;
        };

        auto boundaryRow = [&](int boundaryIdx, int slot) noexcept -> const float* {
            return boundaryLuma.data() +
                (static_cast<size_t>(boundaryIdx) * static_cast<size_t>(boundaryRowsPerCut) +
                 static_cast<size_t>(slot)) * rowStride;
        };

        const int firstLumaRow = std::max(0, yBegin - totalHalo);
        int loadedUpTo = firstLumaRow - 1;
        auto ensureLumaLoaded = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (loadedUpTo < clampedTarget) {
                ++loadedUpTo;
                const int sy = loadedUpTo;
                float* dst = lumaSlot(sy);
                if (firstPart > 0 && sy < yBegin + totalHalo) {
                    std::memcpy(dst, boundaryRow(firstPart - 1, sy - (yBegin - totalHalo)),
                                rowStride * sizeof(float));
                } else if (lastPart < plan.numPartitions && sy >= yEnd - totalHalo) {
                    std::memcpy(dst, boundaryRow(lastPart - 1, sy - (yEnd - totalHalo)),
                                rowStride * sizeof(float));
                } else {
                    const RGB* srcRow = image.pixels.data() + static_cast<size_t>(sy) * rowStride;
                    extractClampedLumaRow(srcRow, dst, w);
                }
            }
        };

        const int firstBlurRow = std::max(0, yBegin - blurRadius);
        int blurHUpTo = firstBlurRow - 1;
        auto ensureBlurHoriz = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (blurHUpTo < clampedTarget) {
                ++blurHUpTo;
                ensureLumaLoaded(blurHUpTo);
                simd::convolveRowHorizontal(
                    lumaSlot(blurHUpTo), blurHorizSlot(blurHUpTo), w, blurWeights.data(), blurRadius);
            }
        };

        const int firstMaskRow = std::max(0, yBegin - maskBlurRadius);
        int maxHUpTo = std::max(0, firstMaskRow - 1) - 1;
        int maskHUpTo = firstMaskRow - 1;
        auto ensureMaxH = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (maxHUpTo < clampedTarget) {
                ++maxHUpTo;
                const int r = maxHUpTo;
                ensureLumaLoaded(r + 1);
                simd::sobelMagnitudeRow(
                    lumaSlot(std::max(0, r - 1)),
                    lumaSlot(r),
                    lumaSlot(std::min(h - 1, r + 1)),
                    tmpSobel.data(), w);
                simd::max3RowHorizontal(tmpSobel.data(), maxHSlot(r), w);
            }
        };
        auto ensureMaskHoriz = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (maskHUpTo < clampedTarget) {
                ++maskHUpTo;
                const int r = maskHUpTo;
                ensureMaxH(r + 1);
                simd::max3RowVertical(
                    maxHSlot(std::max(0, r - 1)),
                    maxHSlot(r),
                    maxHSlot(std::min(h - 1, r + 1)),
                    tmpDilated.data(), w);
                simd::convolveRowHorizontal(
                    tmpDilated.data(), maskHorizSlot(r), w, maskWeights.data(), maskBlurRadius);
            }
        };

        const float* blurPtrs[kMaxBlurTaps];
        const float* maskPtrs[kMaxMaskTaps];
        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            // Load luma ahead to y + totalHalo before overwriting image.pixels[y].
            ensureLumaLoaded(y + totalHalo);
            ensureBlurHoriz(y + blurRadius);
            for (int k = -blurRadius; k <= blurRadius; ++k) {
                blurPtrs[k + blurRadius] = blurHorizSlot(std::clamp(y + k, 0, h - 1));
            }
            simd::convolveRowVertical(blurPtrs, rowBlur.data(), w, blurWeights.data(), blurTaps);

            if (hasMask) {
                ensureMaskHoriz(y + maskBlurRadius);
                for (int k = -maskBlurRadius; k <= maskBlurRadius; ++k) {
                    maskPtrs[k + maskBlurRadius] = maskHorizSlot(std::clamp(y + k, 0, h - 1));
                }
                simd::convolveRowVertical(maskPtrs, rowEdgeField.data(), w, maskWeights.data(), maskTaps);
            }

            const float* centerLuma = lumaSlot(y);
            RGB* dstRow = image.pixels.data() + static_cast<size_t>(y) * rowStride;
            for (int x = 0; x < w; ++x) {
                RGB& p = dstRow[x];
                if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) continue;
                const float mask = hasMask
                    ? smoothstep01((rowEdgeField[static_cast<size_t>(x)] - maskLow) / maskSpan)
                    : 1.0f;
                if (mask <= 0.0f) continue;

                const float diff = centerLuma[x] - rowBlur[static_cast<size_t>(x)];
                const float detailWeight = coring <= 1e-4f
                    ? 1.0f
                    : smoothstep01(std::abs(diff) / coring);
                float delta = std::clamp(mask * detailWeight * detailGain * diff, -0.35f, 0.35f);
                if (delta == 0.0f) continue;

                // Clamp delta within neutral channel headroom when in-gamut to prevent chromatic clipping halos.
                const float minC = std::min({p.r, p.g, p.b});
                const float maxC = std::max({p.r, p.g, p.b});
                if (minC >= 0.0f && maxC <= 1.0f) {
                    delta = std::clamp(delta, -minC, 1.0f - maxC);
                }
                if (unbounded) {
                    p.r += delta;
                    p.g += delta;
                    p.b += delta;
                } else {
                    p.r = std::clamp(p.r + delta, 0.0f, 1.0f);
                    p.g = std::clamp(p.g + delta, 0.0f, 1.0f);
                    p.b = std::clamp(p.b + delta, 0.0f, 1.0f);
                }
            }
        }
    });
}

} // namespace sony2fuji
