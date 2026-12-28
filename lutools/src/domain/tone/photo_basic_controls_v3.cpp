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

BasicToneGuideQuantiles computeGuideQuantilesInPlace(std::vector<float>& values) noexcept {
    BasicToneGuideQuantiles q{};
    const size_t n = values.size();
    if (n == 0) return q;
    auto pick = [&](double pct, size_t limit, float& outLo, float& outHi, float& outFrac) -> size_t {
        const double pos = pct * static_cast<double>(n - 1);
        const size_t lo = static_cast<size_t>(std::floor(pos));
        const size_t hi = std::min(n - 1, lo + 1);
        outFrac = static_cast<float>(pos - static_cast<double>(lo));
        std::nth_element(values.begin(), values.begin() + static_cast<ptrdiff_t>(lo),
            values.begin() + static_cast<ptrdiff_t>(limit));
        outLo = values[lo];
        if (hi == lo) {
            outHi = outLo;
        } else {
            outHi = *std::min_element(values.begin() + static_cast<ptrdiff_t>(lo + 1),
                values.begin() + static_cast<ptrdiff_t>(limit));
        }
        return lo;
    };
    const size_t lo50 = pick(0.50, n, q.g50Lo, q.g50Hi, q.g50Frac);
    const size_t hi10 = std::min(n - 1, static_cast<size_t>(std::ceil(0.10 * static_cast<double>(n - 1))));
    const size_t limit10 = (hi10 <= lo50 && lo50 + 1 < n) ? (lo50 + 1) : n;
    pick(0.10, limit10, q.g10Lo, q.g10Hi, q.g10Frac);
    q.valid = true;
    return q;
}

template <typename LumFn>
float sampleGuideCellLogLuma(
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
BasicToneV3Field buildBasicToneV3FieldImpl(const RGB* pixels, int imgW, int imgH, LumFn&& pixelLuminance,
    int sourceWidth, int sourceHeight, float varianceEps) {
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
    const double sx = double(imgW) / width, sy = double(imgH) / height;
    const double invArea = 1.0 / (sx * sy);
    std::vector<float> guide(size_t(width) * height);
    parallelPixelRanges(guide.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            const int x = int(i % width), y = int(i / width);
            guide[i] = sampleGuideCellLogLuma(pixels, imgW, imgH, pixelLuminance, x, y, sx, sy, invArea);
        }
    });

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
    bool rawDisplay,
    float highlights,
    float shadows,
    const BasicToneV5AdaptiveStats* stats
) noexcept {
    BasicToneV5GainParams out{};
    if (!usesBasicV5Controls(version)) return out;
    struct CurveConstants {
        float sLo, sSpan, sGainPos, sGainNeg, sShift, sScale, sRef;
        float hLo, hSpan, hGainPos, hGainNeg, hHi, hTaperNeg, hTaperPos, hTaperSpan, hShift, hScale, hRef;
    };
    // Single source of BasicV5 shadows/highlights constants (fitted from Lightroom Classic
    // measurements on ordinary images vs RAW neutralDisplay). All GPU backends consume the
    // precomputed BasicToneV5GainParams struct rather than duplicating constants in shaders.
    static constexpr CurveConstants kRaster{
        -7.34f,  9.114f, 2.673f, 2.905f, 0.666f,  0.0f,    0.03f,
        -4.382f, 15.716f, 1.117f, 1.33f,  2.266f, 0.737f, 0.796f, 2.701f, 0.871f, -0.308f, -2.87f
    };
    static constexpr CurveConstants kRaw{
        -4.959f,  6.708f, 1.935f, 1.952f, 0.781f,  0.034f,  0.28f,
        -2.607f, 13.107f, 3.291f, 3.188f, 0.456f, 0.004f, 0.011f, 1.879f, 0.479f, -0.073f, -4.12f
    };
    const CurveConstants& c = rawDisplay ? kRaw : kRaster;
    const float s = std::isfinite(shadows) ? std::clamp(shadows, -1.0f, 1.0f) : 0.0f;
    const float h = std::isfinite(highlights) ? std::clamp(highlights, -1.0f, 1.0f) : 0.0f;
    float dS = 0.0f;
    float dH = 0.0f;
    if (stats && stats->valid && std::isfinite(stats->mS) && std::isfinite(stats->mH)) {
        dS = std::clamp(stats->mS, -4.0f, 1.0f) - c.sRef;
        dH = std::clamp(stats->mH, -6.0f, 0.0f) - c.hRef;
    }
    out.active = true;
    out.sLo = c.sLo + c.sShift * dS;
    out.sSpan = c.sSpan;
    out.sCoeff = s * (s > 0.0f ? c.sGainPos : c.sGainNeg) * std::exp2(c.sScale * dS);
    out.hLo = c.hLo + c.hShift * dH;
    out.hSpan = c.hSpan;
    out.hCoeff = h * (h > 0.0f ? c.hGainPos : c.hGainNeg) * std::exp2(c.hScale * dH);
    out.hHi = c.hHi + c.hShift * dH;
    out.hTaperSpan = c.hTaperSpan;
    out.hTaper = h > 0.0f ? c.hTaperPos : c.hTaperNeg;
    return out;
}

BasicToneGuideQuantiles estimateBasicToneGuideQuantiles(
    const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    int sourceWidth, int sourceHeight
) {
    if (!pixels || imgWidth <= 0 || imgHeight <= 0) return {};
    if (sourceWidth <= 0 || sourceHeight <= 0) {
        sourceWidth = imgWidth;
        sourceHeight = imgHeight;
    }
    const double scale = std::min(1., 768. / std::max(sourceWidth, sourceHeight));
    const int gw = std::max(1, std::min(imgWidth, int(std::lround(sourceWidth * scale))));
    const int gh = std::max(1, std::min(imgHeight, int(std::lround(sourceHeight * scale))));
    const double sx = double(imgWidth) / gw, sy = double(imgHeight) / gh;
    const double invArea = 1.0 / (sx * sy);
    const int subStep = std::max(gw, gh) > 256 ? 3 : 1;
    const int sw = subStep == 1 ? gw : std::max(1, (gw + subStep - 1) / subStep);
    const int sh = subStep == 1 ? gh : std::max(1, (gh + subStep - 1) / subStep);
    std::vector<float> samples(size_t(sw) * sh);
    auto pixelLuma = [&](const RGB& raw) noexcept -> float {
        const RGB linear(
            (toSrgb[0][0] * raw.r + toSrgb[0][1] * raw.g + toSrgb[0][2] * raw.b) * exposureWB.r,
            (toSrgb[1][0] * raw.r + toSrgb[1][1] * raw.g + toSrgb[1][2] * raw.b) * exposureWB.g,
            (toSrgb[2][0] * raw.r + toSrgb[2][1] * raw.g + toSrgb[2][2] * raw.b) * exposureWB.b);
        return luminance(postTransform ? postTransform(linear, postTransformCtx) : linear);
    };
    const int workPerRow = sw * std::max(1, static_cast<int>(std::ceil(sx * sy)));
    parallelRowRanges(sh, workPerRow, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            const int gy = subStep == 1 ? y : std::min(gh - 1, ((2 * y + 1) * gh) / (2 * sh));
            float* outRow = samples.data() + static_cast<size_t>(y) * static_cast<size_t>(sw);
            for (int x = 0; x < sw; ++x) {
                const int gx = subStep == 1 ? x : std::min(gw - 1, ((2 * x + 1) * gw) / (2 * sw));
                outRow[x] = sampleGuideCellLogLuma(pixels, imgWidth, imgHeight, pixelLuma, gx, gy, sx, sy, invArea);
            }
        }
    });
    return computeGuideQuantilesInPlace(samples);
}

BasicToneGuideQuantiles resolveGpuBasicToneGuideQuantiles(
    ProcessingVersion version, bool active,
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
    const bool scaleable = !postTransform && std::isfinite(scalarExp) && scalarExp > 0.0f;
    const RGB buildWB = scaleable ? unitWB : RGB(expScale * relativeWB.r, expScale * relativeWB.g, expScale * relativeWB.b);
    const float log2Exp = scaleable ? std::log2(std::max(scalarExp, 1e-7f)) : 0.0f;

    uint64_t key = 0;
    if (sourceRev != 0 && cacheKey && cacheQuantiles) {
        auto mix = [&](const void* data, size_t bytes) {
            const auto* p = static_cast<const uint8_t*>(data);
            for (size_t i = 0; i < bytes; ++i) { key ^= p[i]; key *= 1099511628211ull; }
        };
        key = 14695981039346656037ull;
        mix(&sourceRev, sizeof(sourceRev));
        mix(&imgWidth, sizeof(imgWidth));
        mix(&imgHeight, sizeof(imgHeight));
        mix(&sourceWidth, sizeof(sourceWidth));
        mix(&sourceHeight, sizeof(sourceHeight));
        mix(&toSrgb, sizeof(toSrgb));
        mix(&buildWB, sizeof(buildWB));
        mix(&postTransformKey, sizeof(postTransformKey));
        if (*cacheKey == key && cacheQuantiles->valid) {
            return scaleable ? cacheQuantiles->shifted(log2Exp) : *cacheQuantiles;
        }
    }
    const BasicToneGuideQuantiles baseQ = estimateBasicToneGuideQuantiles(
        pixels, imgWidth, imgHeight, toSrgb, buildWB, postTransform, postTransformCtx, sourceWidth, sourceHeight);
    if (key != 0 && cacheKey && cacheQuantiles) {
        *cacheKey = key;
        *cacheQuantiles = baseQ;
    }
    return scaleable ? baseQ.shifted(log2Exp) : baseQ;
}

BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    int sourceWidth, int sourceHeight, float varianceEps) {
    return buildBasicToneV3FieldImpl(pixels, imgWidth, imgHeight, [](const RGB& pixel) {
        return luminance(pixel);
    }, sourceWidth, sourceHeight, varianceEps);
}

BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    int sourceWidth, int sourceHeight, float varianceEps) {
    return buildBasicToneV3FieldImpl(pixels, imgWidth, imgHeight, [&](const RGB& raw) {
        const float r = (toSrgb[0][0] * raw.r + toSrgb[0][1] * raw.g + toSrgb[0][2] * raw.b) * exposureWB.r;
        const float g = (toSrgb[1][0] * raw.r + toSrgb[1][1] * raw.g + toSrgb[1][2] * raw.b) * exposureWB.g;
        const float b = (toSrgb[2][0] * raw.r + toSrgb[2][1] * raw.g + toSrgb[2][2] * raw.b) * exposureWB.b;
        return g + .2126f * (r - g) + .0722f * (b - g);
    }, sourceWidth, sourceHeight, varianceEps);
}

BasicToneV3Field buildBasicToneV3Field(const RGB* pixels, int imgWidth, int imgHeight,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    int sourceWidth, int sourceHeight, float varianceEps) {
    if (!postTransform) {
        return buildBasicToneV3Field(pixels, imgWidth, imgHeight, toSrgb, exposureWB,
            sourceWidth, sourceHeight, varianceEps);
    }
    return buildBasicToneV3FieldImpl(pixels, imgWidth, imgHeight, [&](const RGB& raw) {
        const RGB linear(
            (toSrgb[0][0] * raw.r + toSrgb[0][1] * raw.g + toSrgb[0][2] * raw.b) * exposureWB.r,
            (toSrgb[1][0] * raw.r + toSrgb[1][1] * raw.g + toSrgb[1][2] * raw.b) * exposureWB.g,
            (toSrgb[2][0] * raw.r + toSrgb[2][1] * raw.g + toSrgb[2][2] * raw.b) * exposureWB.b);
        return luminance(postTransform(linear, postTransformCtx));
    }, sourceWidth, sourceHeight, varianceEps);
}

BasicToneV3Field buildBasicToneV3Field(const ImageData& image, int sourceWidth, int sourceHeight, float varianceEps) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return {};
    }
    return buildBasicToneV3Field(image.pixels.data(), image.width, image.height,
        sourceWidth, sourceHeight, varianceEps);
}

BasicToneV3Field buildBasicToneV3Field(const ImageData& image,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    int sourceWidth, int sourceHeight, float varianceEps) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return {};
    }
    return buildBasicToneV3Field(image.pixels.data(), image.width, image.height,
        toSrgb, exposureWB, sourceWidth, sourceHeight, varianceEps);
}

BasicToneV3Field buildBasicToneV3Field(const ImageData& image,
    const ColorConverter::Matrix3x3& toSrgb, const RGB& exposureWB,
    BasicTonePixelTransform postTransform, const void* postTransformCtx,
    int sourceWidth, int sourceHeight, float varianceEps) {
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return {};
    }
    return buildBasicToneV3Field(image.pixels.data(), image.width, image.height,
        toSrgb, exposureWB, postTransform, postTransformCtx, sourceWidth, sourceHeight, varianceEps);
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
            for (int px = 0; px < width; ++px) {
                row[px] = prepared.applyPixel(row[px], px, rowState);
            }
        }
    });
}

void applyBasicToneV3(ImageData& image, const BasicToneV3& options, int sourceWidth, int sourceHeight,
    ProcessingVersion version, bool rawDisplay) {
    if (!options.active() || image.width <= 0 || image.height <= 0) return;
    const auto field = buildBasicToneV3Field(image, sourceWidth, sourceHeight, basicToneFieldVarianceEps(version));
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
