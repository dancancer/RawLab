#include "domain/effects/photo_defringe.h"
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

inline float luminanceLinear(const RGB& p) noexcept {
    return 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
}

inline float hueDistanceDeg(float a, float b) noexcept {
    const float d = std::abs(a - b);
    return std::min(d, 360.0f - d);
}

inline void extractPerceptualLumaRow(const RGB* src, float* dst, int width) noexcept {
    for (int x = 0; x < width; ++x) {
        const RGB& p = src[x];
        if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) {
            dst[x] = 0.0f;
            continue;
        }
        dst[x] = std::sqrt(std::clamp(luminanceLinear(p), 0.0f, 4.0f));
    }
}

} // namespace

bool DefringeOptions::valid() const {
    for (float v : {purpleAmount, greenAmount}) {
        if (!std::isfinite(v) || v < 0.0f || v > 20.0f) return false;
    }
    for (float v : {purpleHue, greenHue}) {
        if (!std::isfinite(v) || v < 0.0f || v > 100.0f) return false;
    }
    return true;
}

DefringeWeights defringeWeights(const DefringeOptions& options) {
    DefringeWeights weights;
    weights.purpleNorm = std::clamp(options.purpleAmount / 20.0f, 0.0f, 1.0f);
    weights.greenNorm = std::clamp(options.greenAmount / 20.0f, 0.0f, 1.0f);
    weights.purpleCenter = 270.0f + (std::clamp(options.purpleHue, 0.0f, 100.0f) / 100.0f) * 40.0f;
    weights.greenCenter = 95.0f + (std::clamp(options.greenHue, 0.0f, 100.0f) / 100.0f) * 50.0f;
    return weights;
}

void applyDefringe(ImageData& image, const DefringeOptions& options) {
    // Exact zero-value bypass when both purple and green amounts are 0.
    if (!options.valid() || !options.active()) return;
    const int w = image.width;
    const int h = image.height;
    if (w <= 0 || h <= 0) return;
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (image.pixels.size() != count) return;

    // Separable 7x7 local min/max perceptual luminance detects high-contrast edges cleanly.
    static constexpr int kRadius = 3;
    static constexpr int kTaps = 2 * kRadius + 1;
    static constexpr int kBoundaryRowsPerCut = 2 * kRadius;
    static constexpr float kHueHalfWidth = 45.0f;

    const DefringeWeights weights = defringeWeights(options);
    const float purpleNorm = weights.purpleNorm;
    const float greenNorm = weights.greenNorm;
    const float purpleCenter = weights.purpleCenter;
    const float greenCenter = weights.greenCenter;
    const auto& srgbLut = simd::SrgbTransferLut::instance();

    const simd::RowPartitionPlan plan = simd::RowPartitionPlan::build(w, h, kRadius);
    const size_t rowStride = static_cast<size_t>(w);

    std::vector<float> boundaryPLuma;
    if (plan.numPartitions > 1) {
        const int numCuts = plan.numPartitions - 1;
        boundaryPLuma.resize(static_cast<size_t>(numCuts) *
                             static_cast<size_t>(kBoundaryRowsPerCut) * rowStride);
        parallelRowRanges(numCuts, w * kBoundaryRowsPerCut, [&](int firstCut, int lastCut) {
            for (int b = firstCut; b < lastCut; ++b) {
                const int cutRow = plan.starts[static_cast<size_t>(b + 1)];
                float* cutBase = boundaryPLuma.data() +
                    static_cast<size_t>(b) * static_cast<size_t>(kBoundaryRowsPerCut) * rowStride;
                for (int dy = -kRadius; dy < kRadius; ++dy) {
                    const int sy = cutRow + dy;
                    const RGB* srcRow = image.pixels.data() + static_cast<size_t>(sy) * rowStride;
                    extractPerceptualLumaRow(srcRow, cutBase + static_cast<size_t>(dy + kRadius) * rowStride, w);
                }
            }
        });
    }

    parallelRowRanges(plan.numPartitions, plan.colsPerPartition(w, h), [&](int firstPart, int lastPart) {
        static constexpr int kLocalTaps = 7;
        const int yBegin = plan.starts[static_cast<size_t>(firstPart)];
        const int yEnd = plan.starts[static_cast<size_t>(lastPart)];

        std::vector<float> minHRing(static_cast<size_t>(kTaps) * rowStride);
        std::vector<float> maxHRing(static_cast<size_t>(kTaps) * rowStride);
        std::vector<float> rowMin(rowStride);
        std::vector<float> rowMax(rowStride);
        std::vector<float> tmpPLuma(rowStride);

        auto minHSlot = [&](int rowIdx) noexcept -> float* {
            return minHRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, kTaps)) * rowStride;
        };
        auto maxHSlot = [&](int rowIdx) noexcept -> float* {
            return maxHRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, kTaps)) * rowStride;
        };
        auto boundaryRow = [&](int boundaryIdx, int slot) noexcept -> const float* {
            return boundaryPLuma.data() +
                (static_cast<size_t>(boundaryIdx) * static_cast<size_t>(kBoundaryRowsPerCut) +
                 static_cast<size_t>(slot)) * rowStride;
        };

        auto computeMinMaxH = [&](int rowIdx) noexcept {
            if (rowIdx >= h) {
                std::memcpy(minHSlot(rowIdx), minHSlot(h - 1), rowStride * sizeof(float));
                std::memcpy(maxHSlot(rowIdx), maxHSlot(h - 1), rowStride * sizeof(float));
                return;
            }
            const int sy = std::clamp(rowIdx, 0, h - 1);
            const float* pLumaPtr = nullptr;
            if (firstPart > 0 && sy < yBegin + kRadius) {
                pLumaPtr = boundaryRow(firstPart - 1, sy - (yBegin - kRadius));
            } else if (lastPart < plan.numPartitions && sy >= yEnd - kRadius) {
                pLumaPtr = boundaryRow(lastPart - 1, sy - (yEnd - kRadius));
            } else {
                const RGB* srcRow = image.pixels.data() + static_cast<size_t>(sy) * rowStride;
                extractPerceptualLumaRow(srcRow, tmpPLuma.data(), w);
                pLumaPtr = tmpPLuma.data();
            }
            simd::minMaxRowHorizontal(pLumaPtr, minHSlot(rowIdx), maxHSlot(rowIdx), w, kRadius);
        };

        for (int m = yBegin - kRadius; m < yBegin + kRadius; ++m) {
            computeMinMaxH(m);
        }

        const float* minPtrs[kLocalTaps];
        const float* maxPtrs[kLocalTaps];
        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            computeMinMaxH(y + kRadius);

            for (int k = -kRadius; k <= kRadius; ++k) {
                minPtrs[k + kRadius] = minHSlot(y + k);
                maxPtrs[k + kRadius] = maxHSlot(y + k);
            }
            simd::minMaxRowVertical(minPtrs, maxPtrs, rowMin.data(), rowMax.data(), w, kLocalTaps);

            RGB* dstRow = image.pixels.data() + static_cast<size_t>(y) * rowStride;
            for (int x = 0; x < w; ++x) {
                const float contrast = rowMax[static_cast<size_t>(x)] - rowMin[static_cast<size_t>(x)];
                const float edgeWeight = smoothstep01((contrast - 0.08f) / 0.18f);
                if (edgeWeight <= 0.0f) continue;

                RGB& p = dstRow[x];
                if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) continue;

                const float sr = srgbLut.encode(std::clamp(p.r, 0.0f, 1.0f));
                const float sg = srgbLut.encode(std::clamp(p.g, 0.0f, 1.0f));
                const float sb = srgbLut.encode(std::clamp(p.b, 0.0f, 1.0f));
                const float hi = std::max({sr, sg, sb});
                const float lo = std::min({sr, sg, sb});
                const float delta = hi - lo;
                if (delta <= 1e-4f || hi <= 1e-4f) continue;

                float hue = (hi == sr) ? 60.0f * (sg - sb) / delta
                          : (hi == sg) ? 60.0f * ((sb - sr) / delta + 2.0f)
                                       : 60.0f * ((sr - sg) / delta + 4.0f);
                if (hue < 0.0f) hue += 360.0f;

                const float sat = delta / hi;
                const float satWeight = smoothstep01((sat - 0.05f) / 0.15f);
                if (satWeight <= 0.0f) continue;

                const float wPurple = purpleNorm > 0.0f
                    ? purpleNorm * (1.0f - smoothstep01(hueDistanceDeg(hue, purpleCenter) / kHueHalfWidth))
                    : 0.0f;
                const float wGreen = greenNorm > 0.0f
                    ? greenNorm * (1.0f - smoothstep01(hueDistanceDeg(hue, greenCenter) / kHueHalfWidth))
                    : 0.0f;
                const float suppress = std::clamp(edgeWeight * satWeight * std::max(wPurple, wGreen), 0.0f, 1.0f);
                if (suppress <= 0.0f) continue;

                const float yLum = luminanceLinear(p);
                p.r += (yLum - p.r) * suppress;
                p.g += (yLum - p.g) * suppress;
                p.b += (yLum - p.b) * suppress;
            }
        }
    });
}

} // namespace sony2fuji
