#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/geometry/photo_geometry.h"
#include "base/parallel_pixels.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace sony2fuji {
namespace {

float smooth(float value) {
    value = std::clamp(value, 0.f, 1.f);
    return value * value * (3 - 2 * value);
}

float luminance(const RGB& pixel) {
    return pixel.g + .2126f * (pixel.r - pixel.g) + .0722f * (pixel.b - pixel.g);
}

std::vector<float> boxMean(const std::vector<float>& input, int width, int height, int radius) {
    std::vector<float> horizontal(input.size()), output(input.size());
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            double sum = 0;
            int left = 0, right = -1;
            const size_t rowBase = size_t(y) * width;
            for (int x = 0; x < width; ++x) {
                const int first = std::max(0, x - radius), last = std::min(width - 1, x + radius);
                while (right < last) sum += input[rowBase + ++right];
                while (left < first) sum -= input[rowBase + left++];
                horizontal[rowBase + x] = static_cast<float>(sum / (last - first + 1));
            }
        }
    });
    static constexpr int kColStrip = 32;
    const int strips = (width + kColStrip - 1) / kColStrip;
    parallelRowRanges(strips, height * kColStrip, [&](int firstStrip, int lastStrip) {
        for (int s = firstStrip; s < lastStrip; ++s) {
            const int x0 = s * kColStrip;
            const int count = std::min(kColStrip, width - x0);
            double sum[kColStrip]{};
            int top = 0, bottom = -1;
            for (int y = 0; y < height; ++y) {
                const int first = std::max(0, y - radius), last = std::min(height - 1, y + radius);
                while (bottom < last) {
                    const size_t rowBase = size_t(++bottom) * width + x0;
                    for (int dx = 0; dx < count; ++dx) sum[dx] += horizontal[rowBase + dx];
                }
                while (top < first) {
                    const size_t rowBase = size_t(top++) * width + x0;
                    for (int dx = 0; dx < count; ++dx) sum[dx] -= horizontal[rowBase + dx];
                }
                const double denom = double(last - first + 1);
                const size_t outBase = size_t(y) * width + x0;
                for (int dx = 0; dx < count; ++dx) output[outBase + dx] = static_cast<float>(sum[dx] / denom);
            }
        }
    });
    return output;
}

void partitionAtSortedIndices(
    std::vector<float>& values, size_t vBegin, size_t vEnd,
    const size_t* targets, size_t tBegin, size_t tEnd
) noexcept {
    if (tBegin >= tEnd || vBegin >= vEnd) return;
    const size_t tMid = tBegin + (tEnd - tBegin) / 2;
    const size_t idx = targets[tMid];
    std::nth_element(
        values.begin() + static_cast<ptrdiff_t>(vBegin),
        values.begin() + static_cast<ptrdiff_t>(idx),
        values.begin() + static_cast<ptrdiff_t>(vEnd));
    partitionAtSortedIndices(values, vBegin, idx, targets, tBegin, tMid);
    partitionAtSortedIndices(values, idx + 1, vEnd, targets, tMid + 1, tEnd);
}

BasicToneGuideQuantiles computeGuideQuantilesInPlace(std::vector<float>& values) noexcept {
    BasicToneGuideQuantiles q{};
    const size_t n = values.size();
    if (n == 0) return q;
    static constexpr double kHPcts[5] = {0.04, 0.07, 0.10, 0.13, 0.16};
    static constexpr double kSPcts[5] = {0.44, 0.47, 0.50, 0.53, 0.56};
    size_t targets[20];
    size_t tCount = 0;
    auto pushIdx = [&](size_t idx) {
        if (tCount == 0 || targets[tCount - 1] != idx) targets[tCount++] = idx;
    };
    auto collect = [&](const double pcts[5]) {
        for (int i = 0; i < 5; ++i) {
            const double pos = pcts[i] * static_cast<double>(n - 1);
            const size_t lo = static_cast<size_t>(std::floor(pos));
            const size_t hi = std::min(n - 1, lo + 1);
            pushIdx(lo);
            pushIdx(hi);
        }
    };
    collect(kHPcts);
    collect(kSPcts);
    std::sort(targets, targets + tCount);
    tCount = static_cast<size_t>(std::unique(targets, targets + tCount) - targets);
    partitionAtSortedIndices(values, 0, n, targets, 0, tCount);
    auto interp = [&](double pct) -> float {
        const double pos = pct * static_cast<double>(n - 1);
        const size_t lo = static_cast<size_t>(std::floor(pos));
        const size_t hi = std::min(n - 1, lo + 1);
        const float frac = static_cast<float>(pos - static_cast<double>(lo));
        return values[lo] + (values[hi] - values[lo]) * frac;
    };
    for (int i = 0; i < 5; ++i) {
        q.hGuides[i] = interp(kHPcts[i]);
        q.sGuides[i] = interp(kSPcts[i]);
    }
    q.valid = true;
    return q;
}

struct GuideXSpan {
    int ix0 = 0;
    int ix1 = 0;
    double wxLeft = 0.0;
    double wxRight = 0.0;
};

template <typename LumFn>
float sampleGuideCellLogLumaLegacy(
    const RGB* pixels, int imgW, int imgH, LumFn&& pixelLuminance,
    int gx, int gy, double sx, double sy, double invArea
) noexcept {
    const double left = gx * sx, right = (gx + 1) * sx, top = gy * sy, bottom = (gy + 1) * sy;
    const int iy0 = int(top), iy1 = std::min(imgH, int(std::ceil(bottom)));
    const int ix0 = int(left), ix1 = std::min(imgW, int(std::ceil(right)));
    double sum = 0;
    for (int iy = iy0; iy < iy1; ++iy) {
        const double wy = std::min(bottom, double(iy + 1)) - std::max(top, double(iy));
        const RGB* row = pixels + size_t(iy) * imgW;
        if (ix1 - ix0 >= 3) {
            const double wxLeft = std::min(right, double(ix0 + 1)) - std::max(left, double(ix0));
            const float lLeft = pixelLuminance(row[ix0]);
            sum += (wxLeft * wy) * std::log2(std::max(std::isfinite(lLeft) ? lLeft : 0.f, 1e-7f) / .1845f);
            double mid = 0;
            for (int ix = ix0 + 1; ix < ix1 - 1; ++ix) {
                const float light = pixelLuminance(row[ix]);
                mid += std::log2(std::max(std::isfinite(light) ? light : 0.f, 1e-7f) / .1845f);
            }
            sum += wy * mid;
            const double wxRight = std::min(right, double(ix1)) - std::max(left, double(ix1 - 1));
            const float lRight = pixelLuminance(row[ix1 - 1]);
            sum += (wxRight * wy) * std::log2(std::max(std::isfinite(lRight) ? lRight : 0.f, 1e-7f) / .1845f);
        } else {
            for (int ix = ix0; ix < ix1; ++ix) {
                const double weight = (std::min(right, double(ix + 1)) - std::max(left, double(ix))) * wy;
                const float light = pixelLuminance(row[ix]);
                sum += weight * std::log2(std::max(std::isfinite(light) ? light : 0.f, 1e-7f) / .1845f);
            }
        }
    }
    return static_cast<float>(sum * invArea);
}

template <typename LumFn>
std::vector<float> buildBasicToneGuideGrid(
    const RGB* pixels, int imgW, int imgH, int width, int height,
    bool unrollLuma, LumFn&& pixelLuminance
) {
    const double sx = double(imgW) / width, sy = double(imgH) / height;
    const double invArea = 1.0 / (sx * sy);
    std::vector<GuideXSpan> xSpans(static_cast<size_t>(width));
    for (int gx = 0; gx < width; ++gx) {
        const double left = gx * sx, right = (gx + 1) * sx;
        const int ix0 = int(left), ix1 = std::min(imgW, int(std::ceil(right)));
        GuideXSpan sp;
        sp.ix0 = ix0;
        sp.ix1 = ix1;
        sp.wxLeft = std::min(right, double(ix0 + 1)) - std::max(left, double(ix0));
        if (ix1 - ix0 >= 2) {
            sp.wxRight = std::min(right, double(ix1)) - std::max(left, double(ix1 - 1));
        }
        xSpans[static_cast<size_t>(gx)] = sp;
    }
    std::vector<float> guide(static_cast<size_t>(width) * static_cast<size_t>(height));
    const int workPerRow = std::max(1, imgW * std::max(1, static_cast<int>(std::ceil(sy))));
    parallelRowRanges(height, workPerRow, [&](int gyFirst, int gyLast) {
        const int stripH = gyLast - gyFirst;
        std::vector<double> accum(static_cast<size_t>(stripH) * static_cast<size_t>(width), 0.0);
        std::vector<float> rowLog(static_cast<size_t>(imgW));
        const int iyStart = int(gyFirst * sy);
        const int iyEnd = std::min(imgH, int(std::ceil(gyLast * sy)));
        int gyCursor = gyFirst;
        for (int iy = iyStart; iy < iyEnd; ++iy) {
            while (gyCursor < gyLast && (gyCursor + 1) * sy <= double(iy)) ++gyCursor;
            if (gyCursor >= gyLast) break;
            const RGB* srcRow = pixels + static_cast<size_t>(iy) * static_cast<size_t>(imgW);
            for (int ix = 0; ix < imgW; ++ix) {
                rowLog[static_cast<size_t>(ix)] = basicToneV5LogLuma(pixelLuminance(srcRow[ix]), unrollLuma);
            }
            const int gy0 = gyCursor;
            const double wy0 = std::min((gy0 + 1) * sy, double(iy + 1)) - std::max(gy0 * sy, double(iy));
            double* dst0 = accum.data() + static_cast<size_t>(gy0 - gyFirst) * static_cast<size_t>(width);
            const bool hasSecond = (gy0 + 1 < gyLast) && ((gy0 + 1) * sy < double(iy + 1));
            const double wy1 = hasSecond
                ? (std::min((gy0 + 2) * sy, double(iy + 1)) - std::max((gy0 + 1) * sy, double(iy)))
                : 0.0;
            double* dst1 = hasSecond ? (dst0 + width) : nullptr;
            for (int gx = 0; gx < width; ++gx) {
                const auto& sp = xSpans[static_cast<size_t>(gx)];
                double cellX = sp.wxLeft * rowLog[static_cast<size_t>(sp.ix0)];
                if (sp.ix1 - sp.ix0 >= 3) {
                    double mid = 0.0;
                    for (int ix = sp.ix0 + 1; ix < sp.ix1 - 1; ++ix) mid += rowLog[static_cast<size_t>(ix)];
                    cellX += mid + sp.wxRight * rowLog[static_cast<size_t>(sp.ix1 - 1)];
                } else if (sp.ix1 - sp.ix0 == 2) {
                    cellX += sp.wxRight * rowLog[static_cast<size_t>(sp.ix0 + 1)];
                }
                dst0[gx] += wy0 * cellX;
                if (dst1) dst1[gx] += wy1 * cellX;
            }
        }
        for (int gy = gyFirst; gy < gyLast; ++gy) {
            const double* srcAcc = accum.data() + static_cast<size_t>(gy - gyFirst) * static_cast<size_t>(width);
            float* outRow = guide.data() + static_cast<size_t>(gy) * static_cast<size_t>(width);
            for (int gx = 0; gx < width; ++gx) outRow[gx] = static_cast<float>(srcAcc[gx] * invArea);
        }
    });
    return guide;
}

template <typename LumFn>
BasicToneV3Field buildBasicToneV3FieldImpl(const RGB* pixels, int imgW, int imgH, LumFn&& pixelLuminance,
    int sourceWidth, int sourceHeight, float varianceEps, bool unrollLuma) {
    BasicToneV3Field field;
    if (!pixels || imgW <= 0 || imgH <= 0) {
        return field;
    }
    if (sourceWidth <= 0 || sourceHeight <= 0) {
        sourceWidth = imgW;
        sourceHeight = imgH;
    }
    const double scale = std::min(1., 768. / std::max(sourceWidth, sourceHeight));
    const int width = std::max(1, std::min(imgW, int(std::lround(sourceWidth * scale))));
    const int height = std::max(1, std::min(imgH, int(std::lround(sourceHeight * scale))));
    std::vector<float> guide;
    if (varianceEps <= 0.5f && !unrollLuma) {
        const double sx = double(imgW) / width, sy = double(imgH) / height;
        const double invArea = 1.0 / (sx * sy);
        guide.resize(size_t(width) * height);
        parallelPixelRanges(guide.size(), [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) {
                const int x = int(i % width), y = int(i / width);
                guide[i] = sampleGuideCellLogLumaLegacy(
                    pixels, imgW, imgH, pixelLuminance, x, y, sx, sy, invArea);
            }
        });
    } else {
        guide = buildBasicToneGuideGrid(
            pixels, imgW, imgH, width, height, unrollLuma, std::forward<LumFn>(pixelLuminance));
    }

    const int radius = std::max(1, int(std::lround(std::max(width, height) * .025)));
    const auto mean = boxMean(guide, width, height, radius);
    std::vector<float> squared(guide.size()), slope(guide.size()), intercept(guide.size());
    for (size_t i = 0; i < guide.size(); ++i) squared[i] = guide[i] * guide[i];
    if (varianceEps > 0.5f) {
        field.guideQuantiles = computeGuideQuantilesInPlace(guide);
    }
    const auto meanSquared = boxMean(squared, width, height, radius);
    for (size_t i = 0; i < guide.size(); ++i) {
        const float variance = std::max(0.f, meanSquared[i] - mean[i] * mean[i]);
        slope[i] = variance / (variance + varianceEps);
        intercept[i] = mean[i] * (1 - slope[i]);
    }
    field.width = width;
    field.height = height;
    field.slope = boxMean(slope, width, height, radius);
    field.intercept = boxMean(intercept, width, height, radius);
    return field;
}

}

BasicToneV5GainParams basicToneV5GainParams(
    ProcessingVersion version,
    float highlights,
    float shadows,
    const BasicToneV5AdaptiveStats* stats
) noexcept {
    BasicToneV5GainParams out{};
    if (!usesBasicV5Controls(version)) return out;
    // Single source of BasicV5 shadows/highlights constants shared across ordinary images
    // (after ProPhoto shoulder unroll) and RAW (before neutralDisplay). All GPU backends
    // consume this precomputed struct rather than duplicating constants in shaders.
    constexpr float kSLo = -5.394f;
    constexpr float kSSpan = 7.078f;
    constexpr float kSGainPos = 2.076f;
    constexpr float kSGainNeg = 2.004f;
    constexpr float kSShift = 0.847f;
    constexpr float kSRef = 0.1f;
    constexpr float kHLo = -2.215f;
    constexpr float kHSpan = 13.419f;
    constexpr float kHGainPos = 3.578f;
    constexpr float kHGainNeg = 3.529f;
    constexpr float kHShift = 0.564f;
    constexpr float kHRef = -3.39f;

    const float s = std::isfinite(shadows) ? std::clamp(shadows, -1.0f, 1.0f) : 0.0f;
    const float h = std::isfinite(highlights) ? std::clamp(highlights, -1.0f, 1.0f) : 0.0f;
    float dS = 0.0f;
    float dH = 0.0f;
    if (stats && stats->valid && std::isfinite(stats->mS) && std::isfinite(stats->mH)) {
        dS = std::clamp(stats->mS, -4.0f, 1.0f) - kSRef;
        dH = std::clamp(stats->mH, -6.0f, 0.0f) - kHRef;
    }
    out.active = true;
    out.sLo = kSLo + kSShift * dS;
    out.sSpan = kSSpan;
    out.sCoeff = s * (s > 0.0f ? kSGainPos : kSGainNeg);
    out.hLo = kHLo + kHShift * dH;
    out.hSpan = kHSpan;
    out.hCoeff = h * (h > 0.0f ? kHGainPos : kHGainNeg);
    out.displayMix = (h < 0.0f) ? (0.25f * std::clamp(-4.0f * h, 0.0f, 1.0f)) : 0.0f;
    return out;
}

BasicToneGuideQuantiles estimateBasicToneGuideQuantiles(
    const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    int sourceWidth, int sourceHeight, bool unrollLuma
) {
    if (!pixels || imgWidth <= 0 || imgHeight <= 0) return {};
    if (sourceWidth <= 0 || sourceHeight <= 0) {
        sourceWidth = imgWidth;
        sourceHeight = imgHeight;
    }
    const double scale = std::min(1., 768. / std::max(sourceWidth, sourceHeight));
    const int gw = std::max(1, std::min(imgWidth, int(std::lround(sourceWidth * scale))));
    const int gh = std::max(1, std::min(imgHeight, int(std::lround(sourceHeight * scale))));
    std::vector<float> guide;
    if (!postTransform) {
        const float lr = static_cast<float>(
            0.2126 * double(toSrgb[0][0]) * double(exposureWB.r) +
            0.7152 * double(toSrgb[1][0]) * double(exposureWB.g) +
            0.0722 * double(toSrgb[2][0]) * double(exposureWB.b));
        const float lg = static_cast<float>(
            0.2126 * double(toSrgb[0][1]) * double(exposureWB.r) +
            0.7152 * double(toSrgb[1][1]) * double(exposureWB.g) +
            0.0722 * double(toSrgb[2][1]) * double(exposureWB.b));
        const float lb = static_cast<float>(
            0.2126 * double(toSrgb[0][2]) * double(exposureWB.r) +
            0.7152 * double(toSrgb[1][2]) * double(exposureWB.g) +
            0.0722 * double(toSrgb[2][2]) * double(exposureWB.b));
        guide = buildBasicToneGuideGrid(pixels, imgWidth, imgHeight, gw, gh, unrollLuma,
            [=](const RGB& raw) noexcept -> float { return lr * raw.r + lg * raw.g + lb * raw.b; });
    } else {
        guide = buildBasicToneGuideGrid(pixels, imgWidth, imgHeight, gw, gh, unrollLuma,
            [&](const RGB& raw) noexcept -> float {
                const RGB linear(
                    (toSrgb[0][0] * raw.r + toSrgb[0][1] * raw.g + toSrgb[0][2] * raw.b) * exposureWB.r,
                    (toSrgb[1][0] * raw.r + toSrgb[1][1] * raw.g + toSrgb[1][2] * raw.b) * exposureWB.g,
                    (toSrgb[2][0] * raw.r + toSrgb[2][1] * raw.g + toSrgb[2][2] * raw.b) * exposureWB.b);
                return luminance(postTransform(linear, postTransformCtx));
            });
    }
    return computeGuideQuantilesInPlace(guide);
}

BasicToneGuideQuantiles resolveGpuBasicToneGuideQuantiles(
    ProcessingVersion version, bool active, bool unrollLuma,
    const BasicToneV3Field* cpuField,
    const BasicToneGuideQuantiles& precomputedQuantiles,
    const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb,
    const RGB& relativeWB, float exposureEV, float brightness,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    uint64_t postTransformKey, uint64_t sourceRev,
    int sourceWidth, int sourceHeight,
    uint64_t* cacheKey, BasicToneGuideQuantiles* cacheQuantiles
) {
    if (!usesBasicV5Controls(version) || !active) return {};
    if (cpuField && !cpuField->empty() && cpuField->guideQuantiles.valid) {
        return cpuField->guideQuantiles;
    }
    if (precomputedQuantiles.valid) {
        return precomputedQuantiles;
    }
    if (!pixels || imgWidth <= 0 || imgHeight <= 0) return {};
    const float expScale = std::exp2(exposureEV) * brightness;
    const float wbScale = (relativeWB.g > 0.0f && std::isfinite(relativeWB.g)) ? relativeWB.g : 1.0f;
    const RGB unitWB(relativeWB.r / wbScale, relativeWB.g / wbScale, relativeWB.b / wbScale);
    const float scalarExp = expScale * wbScale;
    const bool scaleable = !postTransform && !unrollLuma && std::isfinite(scalarExp) && scalarExp > 0.0f;
    const RGB buildWB = scaleable ? unitWB : RGB(expScale * relativeWB.r, expScale * relativeWB.g, expScale * relativeWB.b);
    const float log2Exp = scaleable ? std::log2(std::max(scalarExp, 1e-7f)) : 0.0f;

    uint64_t key = 0;
    if (sourceRev != 0 && cacheKey && cacheQuantiles) {
        auto mix = [&](const void* data, size_t bytes) {
            const auto* p = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < bytes; ++i) { key ^= p[i]; key *= 1099511628211ull; }
        };
        const uint8_t unrollByte = unrollLuma ? 1u : 0u;
        key = 14695981039346656037ull;
        mix(&sourceRev, sizeof(sourceRev));
        mix(&imgWidth, sizeof(imgWidth));
        mix(&imgHeight, sizeof(imgHeight));
        mix(&sourceWidth, sizeof(sourceWidth));
        mix(&sourceHeight, sizeof(sourceHeight));
        mix(&toSrgb, sizeof(toSrgb));
        mix(&buildWB, sizeof(buildWB));
        mix(&postTransformKey, sizeof(postTransformKey));
        mix(&unrollByte, sizeof(unrollByte));
        if (*cacheKey == key && cacheQuantiles->valid) {
            return scaleable ? cacheQuantiles->shifted(log2Exp) : *cacheQuantiles;
        }
    }
    const BasicToneGuideQuantiles baseQ = estimateBasicToneGuideQuantiles(
        pixels, imgWidth, imgHeight, toSrgb, buildWB, postTransform, postTransformCtx,
        sourceWidth, sourceHeight, unrollLuma);
    if (key != 0 && cacheKey && cacheQuantiles) {
        *cacheKey = key;
        *cacheQuantiles = baseQ;
    }
    return scaleable ? baseQ.shifted(log2Exp) : baseQ;
}

BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    int sourceWidth, int sourceHeight, float varianceEps, bool unrollLuma) {
    return buildBasicToneV3FieldImpl(pixels, imgWidth, imgHeight, [](const RGB& pixel) {
        return luminance(pixel);
    }, sourceWidth, sourceHeight, varianceEps, unrollLuma);
}

BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    int sourceWidth, int sourceHeight, float varianceEps, bool unrollLuma) {
    if (varianceEps <= 0.5f && !unrollLuma) {
        return buildBasicToneV3FieldImpl(pixels, imgWidth, imgHeight, [&](const RGB& raw) {
            const float r = (toSrgb[0][0] * raw.r + toSrgb[0][1] * raw.g + toSrgb[0][2] * raw.b) * exposureWB.r;
            const float g = (toSrgb[1][0] * raw.r + toSrgb[1][1] * raw.g + toSrgb[1][2] * raw.b) * exposureWB.g;
            const float b = (toSrgb[2][0] * raw.r + toSrgb[2][1] * raw.g + toSrgb[2][2] * raw.b) * exposureWB.b;
            return g + .2126f * (r - g) + .0722f * (b - g);
        }, sourceWidth, sourceHeight, varianceEps, false);
    }
    const float lr = static_cast<float>(
        0.2126 * double(toSrgb[0][0]) * double(exposureWB.r) +
        0.7152 * double(toSrgb[1][0]) * double(exposureWB.g) +
        0.0722 * double(toSrgb[2][0]) * double(exposureWB.b));
    const float lg = static_cast<float>(
        0.2126 * double(toSrgb[0][1]) * double(exposureWB.r) +
        0.7152 * double(toSrgb[1][1]) * double(exposureWB.g) +
        0.0722 * double(toSrgb[2][1]) * double(exposureWB.b));
    const float lb = static_cast<float>(
        0.2126 * double(toSrgb[0][2]) * double(exposureWB.r) +
        0.7152 * double(toSrgb[1][2]) * double(exposureWB.g) +
        0.0722 * double(toSrgb[2][2]) * double(exposureWB.b));
    return buildBasicToneV3FieldImpl(pixels, imgWidth, imgHeight, [=](const RGB& raw) noexcept {
        return lr * raw.r + lg * raw.g + lb * raw.b;
    }, sourceWidth, sourceHeight, varianceEps, unrollLuma);
}

BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    int sourceWidth, int sourceHeight, float varianceEps, bool unrollLuma) {
    if (!postTransform) {
        return buildBasicToneV3Field(pixels, imgWidth, imgHeight, toSrgb, exposureWB,
            sourceWidth, sourceHeight, varianceEps, unrollLuma);
    }
    return buildBasicToneV3FieldImpl(pixels, imgWidth, imgHeight, [&](const RGB& raw) {
        const RGB linear(
            (toSrgb[0][0] * raw.r + toSrgb[0][1] * raw.g + toSrgb[0][2] * raw.b) * exposureWB.r,
            (toSrgb[1][0] * raw.r + toSrgb[1][1] * raw.g + toSrgb[1][2] * raw.b) * exposureWB.g,
            (toSrgb[2][0] * raw.r + toSrgb[2][1] * raw.g + toSrgb[2][2] * raw.b) * exposureWB.b);
        return luminance(postTransform(linear, postTransformCtx));
    }, sourceWidth, sourceHeight, varianceEps, unrollLuma);
}

BasicToneV3Field buildBasicToneV3Field(const ImageData& image, int sourceWidth, int sourceHeight,
    float varianceEps, bool unrollLuma) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return {};
    }
    return buildBasicToneV3Field(image.pixels.data(), image.width, image.height,
        sourceWidth, sourceHeight, varianceEps, unrollLuma);
}

BasicToneV3Field buildBasicToneV3Field(const ImageData& image,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    int sourceWidth, int sourceHeight, float varianceEps, bool unrollLuma) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return {};
    }
    return buildBasicToneV3Field(image.pixels.data(), image.width, image.height,
        toSrgb, exposureWB, sourceWidth, sourceHeight, varianceEps, unrollLuma);
}

BasicToneV3Field buildBasicToneV3Field(const ImageData& image,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    int sourceWidth, int sourceHeight, float varianceEps, bool unrollLuma) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return {};
    }
    return buildBasicToneV3Field(image.pixels.data(), image.width, image.height,
        toSrgb, exposureWB, postTransform, postTransformCtx, sourceWidth, sourceHeight, varianceEps, unrollLuma);
}

void BasicToneV3Prepared::applyRowSpan(RGB* pixels, int count, int x0, const RowState& rs) const noexcept {
    if (!usesFastRawHighlightSpan()) {
        for (int i = 0; i < count; ++i) pixels[i] = applyPixel(pixels[i], x0 + i, rs);
        return;
    }
    constexpr int kB = 64;
    constexpr float kC = 0.3502847952f;
    float pr[kB], pg[kB], pb[kB], xr[kB], xg[kB], xb[kB], pa[kB], fade[kB], outR[kB], outG[kB], outB[kB];
    const float oneMinusTy = 1.0f - rs.ty;
    for (int off = 0; off < count; off += kB) {
        const int cnt = std::min(kB, count - off);
        bool anyPull = false, anySlowFade = false, anyExtreme = false;
        for (int i = 0; i < cnt; ++i) {
            const RGB pixel = pixels[off + i];
            const float light = pixel.g + 0.2126f * (pixel.r - pixel.g) + 0.0722f * (pixel.b - pixel.g);
            if (!std::isfinite(light) || light <= 0.0f) {
                pr[i] = pg[i] = pb[i] = 0.0f;
                xr[i] = pixel.r; xg[i] = pixel.g; xb[i] = pixel.b; pa[i] = 0.0f;
                continue;
            }
            const float logLight = basicToneV5LogLuma(light, false);
            const int px = x0 + off + i;
            const float rawX = hasRoi
                ? float(roiMap.sourceX0 + (double(px) + 0.5) * roiMap.sourceSpanX / imageWidth) *
                    fieldWidth / roiMap.fullWidth - 0.5f
                : (float(px) + 0.5f) * fieldWidth / imageWidth - 0.5f;
            const float cx = fminf(fmaxf(rawX, 0.0f), float(fieldWidth - 1));
            const int ix0 = static_cast<int>(cx), ix1 = std::min(ix0 + 1, fieldWidth - 1);
            const float tx = cx - static_cast<float>(ix0), omt = 1.0f - tx;
            const float s = (rs.slope0[ix0] * omt + rs.slope0[ix1] * tx) * oneMinusTy +
                            (rs.slope1[ix0] * omt + rs.slope1[ix1] * tx) * rs.ty;
            const float b = (rs.intercept0[ix0] * omt + rs.intercept0[ix1] * tx) * oneMinusTy +
                            (rs.intercept1[ix0] * omt + rs.intercept1[ix1] * tx) * rs.ty;
            const float base = s * logLight + b;
            const float ts = fminf(fmaxf((base - v5Params.sLo) / v5Params.sSpan, 0.0f), 1.0f);
            const float th = fminf(fmaxf((base - v5Params.hLo) / v5Params.hSpan, 0.0f), 1.0f);
            const float wS = 1.0f - ts * ts * (3.0f - 2.0f * ts);
            const float wH = th * th * (3.0f - 2.0f * th);
            const float gain = std::exp2(v5Params.sCoeff * wS + v5Params.hCoeff * wH);
            const float pull = fmaxf(0.0f, -v5Params.hCoeff * wH);
            pr[i] = pixel.r; pg[i] = pixel.g; pb[i] = pixel.b;
            xr[i] = pixel.r * gain; xg[i] = pixel.g * gain; xb[i] = pixel.b * gain;
            pa[i] = pull;
            const float mxIn = fmaxf(pixel.r, fmaxf(pixel.g, pixel.b));
            if (pull > 0.0f && mxIn > 0.0f && mxIn < 4.1747585f) anyPull = true;
            if (mxIn > 1.476f) anySlowFade = true;
            if (!std::isfinite(gain) || fmaxf(xr[i], fmaxf(xg[i], xb[i])) >= 1e6f) anyExtreme = true;
        }
        if (anyExtreme) {
            for (int i = 0; i < cnt; ++i) pixels[off + i] = applyPixel(pixels[off + i], x0 + off + i, rs);
            continue;
        }
        if (!anyPull) {
            for (int i = 0; i < cnt; ++i) pixels[off + i] = RGB(xr[i], xg[i], xb[i]);
            continue;
        }
        if (!anySlowFade) {
            for (int i = 0; i < cnt; ++i) fade[i] = 1.0f;
        } else {
            for (int i = 0; i < cnt; ++i) {
                const float mx = fmaxf(pr[i], fmaxf(pg[i], pb[i]));
                if (mx <= 1.476f) fade[i] = 1.0f;
                else if (mx >= 4.1747585f) fade[i] = 0.0f;
                else {
                    const float L = std::log2(mx * 5.420054201f);
                    const float ft = fminf(fmaxf((L - 3.0f) * 0.666666667f, 0.0f), 1.0f);
                    fade[i] = 1.0f - ft * ft * (3.0f - 2.0f * ft);
                }
            }
        }
        for (int i = 0; i < cnt; ++i) {
            const float r = xr[i], g = xg[i], b = xb[i], pull = pa[i];
            const float mxIn = fmaxf(pr[i], fmaxf(pg[i], pb[i]));
            const float a = (pull > 0.0f && mxIn > 0.0f) ? (0.5f * (1.0f - basicToneV5FastExp2Neg(-2.5f * pull)) * fade[i]) : 0.0f;
            const float hi = fmaxf(r, fmaxf(g, b)), loRaw = fminf(r, fminf(g, b));
            const float mdRaw = fminf(fmaxf(r, g), fminf(fmaxf(g, b), fmaxf(b, r)));
            const float md = fmaxf(mdRaw, 0.0f), lo = fmaxf(loRaw, 0.0f), span = hi - lo;
            const bool act = (a > 0.0f) && (md > 0.0f) && (mdRaw > loRaw) && (mdRaw < hi) && (span > 1e-6f * fmaxf(1.0f, hi));
            const float safeSpan = act ? span : 1.0f;
            const float uLo = lo * std::sqrt(lo), uMd = md * std::sqrt(md), uHi = hi * std::sqrt(hi);
            const float dLo = uLo + kC, dMd = uMd + kC, dHi = uHi + kC;
            const float dLM = dLo * dMd, dHS = dHi * safeSpan, invAll = 1.0f / (dLM * dHS);
            const float t = (md - lo) * ((dLM * dHi) * invAll), omt = 1.0f - t;
            const float rLo = (dMd * dHS) * invAll, rMd = (dLo * dHS) * invAll, rHi = (dLM * safeSpan) * invAll;
            const float oma = 1.0f - a;
            const float tgt = oma * (uMd * rMd) + a * (omt * (uLo * rLo) + t * (uHi * rHi));
            const float qS = oma * rMd + a * (omt * rLo + t * rHi);
            const float arg = fmaxf(tgt * (qS * qS), 1e-30f);
            const float rawMd = (tgt > 0.0f && qS > 0.0f) ? fminf(fmaxf(tgt * basicToneV5InvCbrt(arg), lo), hi) : lo;
            const float newMd = act ? rawMd : mdRaw;
            outR[i] = (r == mdRaw) ? newMd : r;
            outG[i] = (g == mdRaw) ? newMd : g;
            outB[i] = (b == mdRaw) ? newMd : b;
        }
        for (int i = 0; i < cnt; ++i) pixels[off + i] = RGB(outR[i], outG[i], outB[i]);
    }
}

void applyBasicToneV3WithField(ImageData& image, const BasicToneV3& options,
    const BasicToneV3Field& field, const SubRectMap& roiMap,
    ProcessingVersion version, bool rawDisplay) {
    const BasicToneV3Prepared prepared =
        BasicToneV3Prepared::make(image.width, image.height, options, &field, roiMap, version, rawDisplay);
    if (!prepared.active) return;
    if (image.pixels.size() != static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) return;
    const int width = image.width;
    parallelRowRanges(image.height, width, [&](int firstRow, int lastRow) {
        for (int py = firstRow; py < lastRow; ++py) {
            const auto rowState = prepared.prepareRow(py);
            RGB* row = image.pixels.data() + static_cast<size_t>(py) * static_cast<size_t>(width);
            prepared.applyRowSpan(row, width, 0, rowState);
        }
    });
}

void applyBasicToneV3(ImageData& image, const BasicToneV3& options, int sourceWidth, int sourceHeight,
    ProcessingVersion version, bool rawDisplay) {
    if (!options.active() || image.width <= 0 || image.height <= 0) return;
    const auto field = buildBasicToneV3Field(image, sourceWidth, sourceHeight,
        basicToneFieldVarianceEps(version), basicToneV5UnrollsDisplayShoulder(version, rawDisplay));
    applyBasicToneV3WithField(image, options, field, {}, version, rawDisplay);
}

float basicContrastV3(float value, float amount) {
    if (amount == 0 || value <= 0 || value >= 1) return value;
    const float exponent = std::exp2(std::clamp(amount, -1.f, 1.f) * .75f);
    const float low = std::pow(value, exponent), high = std::pow(1 - value, exponent);
    return low / (low + high);
}

BasicContrastV5Params basicContrastV5Params(float amount) noexcept {
    BasicContrastV5Params out{};
    if (!std::isfinite(amount) || amount == 0.0f) return out;
    // Fitted to Lightroom Classic across three synthetic charts (TIFF and RAW, 6 levels each):
    // exponent slope 0.58 matches LR contrast strength (v3's 0.75 was ~25% steeper), and pivot
    // p = 0.54 tracks LR's slightly above-midpoint inflection while keeping x = p fixed.
    constexpr double kContrastV5Slope = 0.58;
    constexpr double kContrastV5Pivot = 0.54;
    const double a = static_cast<double>(std::clamp(amount, -1.0f, 1.0f));
    const double e = std::exp2(kContrastV5Slope * a);
    const double c = std::pow(kContrastV5Pivot / (1.0 - kContrastV5Pivot), e - 1.0);
    out.active = true;
    out.exponent = static_cast<float>(e);
    out.pivotScale = static_cast<float>(c);
    return out;
}

float basicContrastV5WithParams(float value, const BasicContrastV5Params& params) noexcept {
    if (!params.active || value <= 0.0f || value >= 1.0f) return value;
    const float low = std::pow(value, params.exponent);
    const float high = params.pivotScale * std::pow(1.0f - value, params.exponent);
    return low / (low + high);
}

float basicContrastV5(float value, float amount) {
    if (amount == 0.0f || value <= 0.0f || value >= 1.0f) return value;
    return basicContrastV5WithParams(value, basicContrastV5Params(amount));
}

RGB basicContrastV5ColorWithParams(
    const RGB& pixel,
    const BasicContrastV5Params& params,
    TargetGamut gamut
) noexcept {
    if (!params.active) return pixel;
    if (pixel.r == pixel.g && pixel.g == pixel.b) {
        const float v = basicContrastV5WithParams(pixel.r, params);
        return RGB(v, v, v);
    }
    if (gamut == TargetGamut::ProPhotoRGB) {
        const float mx = std::max({pixel.r, pixel.g, pixel.b});
        const float mn = std::min({pixel.r, pixel.g, pixel.b});
        const float a = basicContrastV5WithParams(mx, params);
        const float b = basicContrastV5WithParams(mn, params);
        const float span = mx - mn;
        if (!(span > 0.0f)) return RGB(a, a, a);
        const float scale = (a - b) / span;
        return RGB(b + (pixel.r - mn) * scale, b + (pixel.g - mn) * scale, b + (pixel.b - mn) * scale);
    }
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
    const float mx = std::max({d.r, d.g, d.b});
    const float mn = std::min({d.r, d.g, d.b});
    const float a = basicContrastV5WithParams(mx, params);
    const float b = basicContrastV5WithParams(mn, params);
    RGB dp(a, a, a);
    const float span = mx - mn;
    if (span > 0.0f) {
        const float scale = (a - b) / span;
        dp = RGB(b + (d.r - mn) * scale, b + (d.g - mn) * scale, b + (d.b - mn) * scale);
    }
    const RGB ppOut(
        decodeSrgbWorkingTrc(dp.r),
        decodeSrgbWorkingTrc(dp.g),
        decodeSrgbWorkingTrc(dp.b));
    const RGB linOut = applyGamutMat3(ppOut, inv);
    return RGB(
        encodeSrgbWorkingTrc(linOut.r),
        encodeSrgbWorkingTrc(linOut.g),
        encodeSrgbWorkingTrc(linOut.b));
}

RGB basicContrastV5Color(const RGB& pixel, float amount, TargetGamut gamut) {
    if (amount == 0.0f) return pixel;
    return basicContrastV5ColorWithParams(pixel, basicContrastV5Params(amount), gamut);
}

RGB basicBlackWhiteV3(const RGB& pixel, const ToneControlsOptions& options) {
    return BasicBlackWhiteV3Prepared(options).apply(pixel);
}

RGB basicVibranceV3(const RGB& pixel, float amount) {
    if (amount == 0) return pixel;
    const float maximum = std::max({pixel.r, pixel.g, pixel.b});
    const float minimum = std::min({pixel.r, pixel.g, pixel.b});
    const float chroma = maximum - minimum;
    if (chroma <= 0 || maximum <= 0) return pixel;
    const float saturation = std::clamp(chroma / maximum, 0.f, 1.f);
    const float y = luminance(pixel);
    float gain;
    if (amount < 0) {
        gain = 1 + amount * (.95f - .45f * saturation * saturation);
    } else {
        if (minimum < 0 || maximum > 1) return pixel;
        float hue;
        if (maximum == pixel.r) hue = 60 * std::fmod((pixel.g - pixel.b) / chroma, 6);
        else if (maximum == pixel.g) hue = 60 * ((pixel.b - pixel.r) / chroma + 2);
        else hue = 60 * ((pixel.r - pixel.g) / chroma + 4);
        if (hue < 0) hue += 360;
        const float distance = std::min(std::abs(hue - 35), 360 - std::abs(hue - 35));
        const float skin = (1 - smooth(distance / 45)) * smooth((y - .08f) / .12f) *
            (1 - smooth((y - .75f) / .2f)) * smooth((chroma - .02f) / .08f);
        gain = 1 + 2 * amount * (1 - saturation) * (1 - .6f * skin);
        for (float channel : {pixel.r, pixel.g, pixel.b}) {
            const float difference = channel - y;
            if (difference > 0) gain = std::min(gain, (1 - y) / difference);
            else if (difference < 0) gain = std::min(gain, -y / difference);
        }
    }
    return RGB(y + (pixel.r - y) * gain, y + (pixel.g - y) * gain, y + (pixel.b - y) * gain);
}

void applyBasicBlackWhiteV3(ImageData& image, const ToneControlsOptions& options) {
    const BasicBlackWhiteV3Prepared prepared(options);
    if (!prepared.active) return;
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) image.pixels[i] = prepared.apply(image.pixels[i]);
    });
}

void applyBasicVibranceV3(ImageData& image, float amount) {
    if (amount == 0) return;
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) image.pixels[i] = basicVibranceV3(image.pixels[i], amount);
    });
}

}
