#include "pipeline/sdr/photo_pipeline_stages_internal.h"

#include "base/parallel_pixels.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/color/photo_bw_mixer.h"
#include "domain/color/photo_color.h"
#include "backends/cpu_hwy/photo_color_hwy.h"
#include "domain/effects/photo_effects.h"
#include "domain/effects/photo_film_optics.h"
#include "domain/color/photo_point_color.h"
#include "domain/color/photo_selective_color.h"
#include "base/processing_cancellation.h"
#include "base/simd_float.h"
#include "domain/tone/photo_tone_curve_hue_preserving.h"
#include "domain/tone/photo_tone_curve_math.h"
#include "domain/tone/photo_tone_math.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace sony2fuji {
namespace {

using pipeline_stages_detail::ToneCurvePoints;
using pipeline_stages_detail::lerpFloat;
using pipeline_stages_detail::lerpRGB;

#define TCV_FN inline
#define TCV_RGB sony2fuji::RGB
#define TCV_RGB3(r, g, b) sony2fuji::RGB(static_cast<float>(r), static_cast<float>(g), static_cast<float>(b))
#define TCV_MAX(a, b) std::max<float>(static_cast<float>(a), static_cast<float>(b))
#define TCV_MIN(a, b) std::min<float>(static_cast<float>(a), static_cast<float>(b))
#define TCV_CLAMP01(x) std::max<float>(0.0f, std::min<float>(1.0f, static_cast<float>(x)))
#define TCV_SRGB_TO_LINEAR(x) sony2fuji::GammaConverter::removeSRGBGamma(static_cast<float>(x))
#define TCV_LINEAR_TO_SRGB(x) sony2fuji::GammaConverter::applySRGBGamma(static_cast<float>(x))
RAWLAB_TONE_CURVE_LUMINOSITY_BODY
#undef TCV_FN
#undef TCV_RGB
#undef TCV_RGB3
#undef TCV_MAX
#undef TCV_MIN
#undef TCV_CLAMP01
#undef TCV_SRGB_TO_LINEAR
#undef TCV_LINEAR_TO_SRGB

float signedPow(float value, float power) {
    float sign = value >= 0.0f ? 1.0f : -1.0f;
    return sign * std::pow(std::abs(value), power);
}

ToneCurvePoints buildToneCurve(float toneCurve) {
    float curveStrength = signedPow(toneCurve, 1.2f);
    float lift = curveStrength * 0.2f;
    float mid = curveStrength * 0.05f;

    ToneCurvePoints points;
    points.p1 = clamp01(0.25f - lift);
    points.p2 = clamp01(0.5f + mid);
    points.p3 = clamp01(0.75f + lift);
    return points;
}

float applyToneCurve(float x, const ToneCurvePoints& curve) {
    float value = clamp01(x);
    if (value <= 0.25f) {
        return lerpFloat(0.0f, curve.p1, value / 0.25f);
    }
    if (value <= 0.5f) {
        return lerpFloat(curve.p1, curve.p2, (value - 0.25f) / 0.25f);
    }
    if (value <= 0.75f) {
        return lerpFloat(curve.p2, curve.p3, (value - 0.5f) / 0.25f);
    }
    return lerpFloat(curve.p3, 1.0f, (value - 0.75f) / 0.25f);
}

template <typename Apply>
void applyBlurredDetail(ImageData& image, Apply apply) {
    static_assert(sizeof(RGB) == 3 * sizeof(float), "RGB must be 3 tightly packed floats");
    const int width = image.width, height = image.height;
    if (width <= 0 || height <= 0) return;
    const size_t rowStride = static_cast<size_t>(width);
    if (image.pixels.size() != static_cast<size_t>(height) * rowStride) return;

    const simd::RowPartitionPlan plan = simd::RowPartitionPlan::build(width, height, 1);
    std::vector<RGB> boundaryRows;
    if (plan.numPartitions > 1) {
        boundaryRows.resize(static_cast<size_t>(plan.numPartitions - 1) * 2u * rowStride);
        for (int b = 0; b < plan.numPartitions - 1; ++b) {
            const int cutRow = plan.starts[static_cast<size_t>(b + 1)];
            RGB* dstCut = boundaryRows.data() + static_cast<size_t>(b) * 2u * rowStride;
            std::memcpy(dstCut, image.pixels.data() + static_cast<size_t>(cutRow - 1) * rowStride,
                        2u * rowStride * sizeof(RGB));
        }
    }

    parallelRowRanges(plan.numPartitions, plan.colsPerPartition(width, height), [&](int firstPart, int lastPart) {
        const int yBegin = plan.starts[static_cast<size_t>(firstPart)];
        const int yEnd = plan.starts[static_cast<size_t>(lastPart)];

        std::vector<RGB> prevSum(rowStride), curSum(rowStride), nextSum(rowStride);

        auto boundaryRow = [&](int boundaryIdx, int slot) noexcept -> const RGB* {
            return boundaryRows.data() +
                (static_cast<size_t>(boundaryIdx) * 2u + static_cast<size_t>(slot)) * rowStride;
        };
        auto getSourceRow = [&](int rowIdx) noexcept -> const RGB* {
            const int sy = std::clamp(rowIdx, 0, height - 1);
            if (firstPart > 0 && sy < yBegin + 1) {
                return boundaryRow(firstPart - 1, sy - (yBegin - 1));
            }
            if (lastPart < plan.numPartitions && sy >= yEnd - 1) {
                return boundaryRow(lastPart - 1, sy - (yEnd - 1));
            }
            return image.pixels.data() + static_cast<size_t>(sy) * rowStride;
        };

        simd::sum3RowPackedRgb(&getSourceRow(yBegin - 1)[0].r, &prevSum[0].r, width);
        simd::sum3RowPackedRgb(&getSourceRow(yBegin)[0].r, &curSum[0].r, width);

        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            const RGB* nextSumPtr = curSum.data();
            if (y + 1 < height) {
                simd::sum3RowPackedRgb(&getSourceRow(y + 1)[0].r, &nextSum[0].r, width);
                nextSumPtr = nextSum.data();
            }

            RGB* destination = image.pixels.data() + static_cast<size_t>(y) * rowStride;
            for (int x = 0; x < width; ++x) {
                const RGB& top = prevSum[static_cast<size_t>(x)];
                const RGB& middle = curSum[static_cast<size_t>(x)];
                const RGB& bottom = nextSumPtr[static_cast<size_t>(x)];
                const float sumR = top.r + (middle.r + bottom.r);
                const float sumG = top.g + (middle.g + bottom.g);
                const float sumB = top.b + (middle.b + bottom.b);
                destination[x] = apply(destination[x], RGB(sumR / 9.0f, sumG / 9.0f, sumB / 9.0f));
            }

            prevSum.swap(curSum);
            curSum.swap(nextSum);
        }
    });
}

inline void buildGaussianWeights(float sigma, int maxRadius, int& outRadius, std::vector<float>& outWeights) {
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

inline float smoothstep01(float x) noexcept {
    x = std::clamp(x, 0.0f, 1.0f);
    return x * x * (3.0f - 2.0f * x);
}

inline float lumaAt(const RGB& p) noexcept {
    return 0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b;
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

}

namespace pipeline_stages_detail {

PreparedPostLook::PreparedPostLook(
    const RenderParams& params,
    const ToneControlsOptions& toneCtrls,
    const HslOptions& hslOpts,
    const ColorGradingOptions& cgOpts,
    const std::array<ToneCurve, 3>& channels,
    bool isBasicV3,
    bool applyHslAndGrading
) : basicV3(isBasicV3),
    basicV5(usesBasicV5Controls(params.processingVersion)),
    unbounded(usesSceneGamutCompression(params.processingVersion)),
    useCurve(params.toneCurve != 0.0f),
    curveApplyToLuminosity(params.curveApplyToLuminosity),
    huePreservingCurve(params.curveAlgorithm == ToneCurveAlgorithm::HuePreserving),
    targetGamut(targetGamutFromExportColorSpace(params.exportColorSpace)),
    contrast(clampFloat(params.contrast, 0.0f, 2.0f)),
    saturation(clampFloat(params.saturation, 0.0f, 2.0f)),
    highlights(clampFloat(params.highlights, -1.0f, 1.0f)),
    shadows(clampFloat(params.shadows, -1.0f, 1.0f)),
    curveRefineSaturation(params.curveRefineSaturation),
    curve(buildToneCurve(params.toneCurve)),
    bw(params.bw),
    toneControls(toneCtrls),
    bwV3(isBasicV3 ? toneCtrls : ToneControlsOptions{}),
    contrastLut((isBasicV3 && !usesBasicV5Controls(params.processingVersion) && (params.needsToneAdjustments() || params.parametricCurve.active() ||
        params.customCurve.active() || params.toneCurve != 0.0f ||
        std::any_of(channels.begin(), channels.end(), [](const auto& c) { return c.active(); })))
        ? (contrast - 1.0f) : 0.0f),
    contrastV5Lut((usesBasicV5Controls(params.processingVersion) && (params.needsToneAdjustments() || params.parametricCurve.active() ||
        params.customCurve.active() || params.toneCurve != 0.0f ||
        std::any_of(channels.begin(), channels.end(), [](const auto& c) { return c.active(); })))
        ? (contrast - 1.0f) : 0.0f),
    paramLut(ToneCurveParametric(params.parametricCurve, params.curveAlgorithm)),
    customLut(params.customCurve),
    channelLuts{{ToneCurveLut(channels[0]), ToneCurveLut(channels[1]), ToneCurveLut(channels[2])}},
    hsl(hslOpts),
    pointColor(params.pointColor),
    selectiveColor(params.selectiveColor) {
    masterActive = paramLut.active || customLut.active || useCurve;
    channelsActive = channelLuts[0].active || channelLuts[1].active || channelLuts[2].active;
    toneActive = params.needsToneAdjustments() || masterActive || channelsActive;
    bwV3Active = basicV3 && bwV3.active;
    bwLegacyActive = !basicV3 && (toneControls.blackPoint != 0.0f || toneControls.whitePoint != 0.0f);
    bwMixerActive = bw.active();
    vibranceActive = toneControls.vibrance != 0.0f;
    if (basicV5 && vibranceActive) {
        vibranceV5 = basicVibranceV5Params(toneControls.vibrance);
    }
    hslActive = applyHslAndGrading && hsl.active();
    pointColorActive = applyHslAndGrading && pointColor.active();
    selectiveColorActive = applyHslAndGrading && selectiveColor.active();
    gradingActive = applyHslAndGrading && cgOpts.active();
    anyActive = bwMixerActive || bwV3Active || bwLegacyActive || toneActive || vibranceActive ||
        hslActive || pointColorActive || selectiveColorActive || gradingActive;
    const auto luma = targetGamutLumaCoeffs(targetGamut);
    lumaYr = luma[0];
    lumaYb = luma[2];
    if (gradingActive) {
        gradingParams = colorGradingParameters(cgOpts);
    }
    if (!huePreservingCurve && masterActive && curveApplyToLuminosity) {
        y0Linear = GammaConverter::removeSRGBGamma(evalMaster(0.0f));
    }
}

float PreparedPostLook::evalMaster(float v) const noexcept {
    if (paramLut.active) v = paramLut.apply(v);
    if (customLut.active) return customLut.apply(v);
    if (useCurve) return applyToneCurve(v, curve);
    return v;
}

void PreparedPostLook::applyPreContrastChunk(RGB* block, size_t count) const noexcept {
    if (!anyActive || count == 0) return;
    if (bwMixerActive) for (size_t i = 0; i < count; ++i) block[i] = applyBwMixerPixel(block[i], bw);
    if (bwV3Active) for (size_t i = 0; i < count; ++i) block[i] = bwV3.apply(block[i]);
    else if (bwLegacyActive) for (size_t i = 0; i < count; ++i) block[i] = applyBlackWhite(block[i], toneControls);
    if (toneActive) {
        const auto& srgbLut = simd::SrgbTransferLut::instance();
        const bool doHs = highlights != 0.0f || shadows != 0.0f;
        const bool doHpCurves = huePreservingCurve && (masterActive || channelsActive);
        const bool doLumCurve = !huePreservingCurve && masterActive && curveApplyToLuminosity, doRgbCurve = !huePreservingCurve && masterActive && !curveApplyToLuminosity;
        const bool doLegacyCh = !huePreservingCurve && channelsActive;
        const bool doContrastV3 = basicV3 && !basicV5 && contrastLut.active, doContrastV5 = basicV5 && contrastV5Lut.active;
        if (doHs || doLumCurve || doRgbCurve || doLegacyCh || doContrastV3 || doContrastV5 || doHpCurves) {
            for (size_t i = 0; i < count; ++i) {
                RGB pixel = block[i];
                if (doHs) pixel = detail::hsApplyHighlightsShadows(pixel, highlights, shadows);
                if (doLumCurve) {
                    const RGB pL(srgbLut.decode(pixel.r), srgbLut.decode(pixel.g), srgbLut.decode(pixel.b));
                    const float Y = tcLuminosityLinearYWithLuma(pL, lumaYr, lumaYb);
                    pixel = tcLuminosityFinish(pL, Y, evalMaster(srgbLut.encode(std::max(0.0f, Y))), y0Linear);
                } else if (doRgbCurve) {
                    pixel.r = evalMaster(pixel.r); pixel.g = evalMaster(pixel.g); pixel.b = evalMaster(pixel.b);
                }
                if (doLegacyCh) {
                    if (channelLuts[0].active) pixel.r = channelLuts[0].apply(pixel.r);
                    if (channelLuts[1].active) pixel.g = channelLuts[1].apply(pixel.g);
                    if (channelLuts[2].active) pixel.b = channelLuts[2].apply(pixel.b);
                }
                if (doContrastV5) pixel = contrastV5Lut.applyColor(pixel, srgbLut, targetGamut);
                else if (doContrastV3) { pixel.r = contrastLut.apply(pixel.r); pixel.g = contrastLut.apply(pixel.g); pixel.b = contrastLut.apply(pixel.b); }
                if (doHpCurves) pixel = applyHuePreservingToneCurvesPixel(pixel, paramLut, customLut, curveRefineSaturation, channelLuts, srgbLut, targetGamut, !unbounded);
                block[i] = pixel;
            }
        }
    }
}

void PreparedPostLook::applyPostContrastChunk(RGB* block, size_t count) const noexcept {
    if (!anyActive || count == 0) return;
    if (toneActive && ((!basicV3 && contrast != 1.0f) || saturation != 1.0f)) {
        photo_color_hwy::applyContrastSaturation(block, count, basicV3 ? 1.0f : contrast, saturation, targetGamut);
    }
    if (vibranceActive) {
        if (basicV5) for (size_t i = 0; i < count; ++i) block[i] = basicVibranceV5WithParams(block[i], vibranceV5, targetGamut);
        else if (basicV3) for (size_t i = 0; i < count; ++i) block[i] = basicVibranceV3(block[i], toneControls.vibrance);
        else for (size_t i = 0; i < count; ++i) block[i] = applyVibrance(block[i], toneControls);
    }
    if (hslActive) for (size_t i = 0; i < count; ++i) block[i] = applyHsl(block[i], hsl);
    if (pointColorActive) for (size_t i = 0; i < count; ++i) block[i] = applyPointColorPixel(block[i], pointColor, unbounded);
    if (selectiveColorActive) for (size_t i = 0; i < count; ++i) block[i] = applySelectiveColorPixel(block[i], selectiveColor, unbounded);
    if (gradingActive) for (size_t i = 0; i < count; ++i) block[i] = applyColorGradingParameters(block[i], gradingParams);
}

void applyNoiseReduction(ImageData& image, float amount) {
    const float strength = clampFloat(amount, 0.0f, 1.0f);
    if (strength <= 0.0f) return;
    applyBlurredDetail(image, [strength](const auto& current, const auto& blur) {
        return lerpRGB(current, blur, strength * 0.4f);
    });
}

void applySharpening(ImageData& image, float amount, bool unbounded) {
    const float strength = clampFloat(amount, 0.0f, 2.0f);
    if (strength <= 0.0f) return;
    applyBlurredDetail(image, [strength, unbounded](const auto& current, const auto& blur) {
        const float r = current.r + strength * (current.r - blur.r);
        const float g = current.g + strength * (current.g - blur.g);
        const float b = current.b + strength * (current.b - blur.b);
        return unbounded ? RGB(r, g, b) : RGB(clamp01(r), clamp01(g), clamp01(b));
    });
}

void applyFusedSpatialTail(
    ImageData& image,
    float clarity,
    const ClarityField* clarityField,
    float texture,
    int textureSourceWidth,
    int textureSourceHeight,
    float sharpening,
    const SharpenV2Options& sharpenV2,
    const PhotoEffectsOptions& effects,
    const SubRectMap& roiMap,
    bool unbounded
) {
    const int w = image.width;
    const int h = image.height;
    if (w <= 0 || h <= 0) return;
    const size_t rowStride = static_cast<size_t>(w);
    if (image.pixels.size() != rowStride * static_cast<size_t>(h)) return;

    const bool hasClarity = (clarity != 0.0f && clarityField && !clarityField->empty());
    const bool hasTexture = (std::isfinite(texture) && texture != 0.0f);
    const bool hasSharpenV2 = (std::isfinite(sharpening) && sharpening > 0.0f && sharpenV2.valid() && sharpenV2.active());
    const bool hasSharpen1 = (std::isfinite(sharpening) && sharpening > 0.0f && !sharpenV2.active());
    const bool hasEffects = effects.active();

    const int activeCount = (hasClarity ? 1 : 0) + (hasTexture ? 1 : 0) +
        ((hasSharpenV2 || hasSharpen1) ? 1 : 0) + (hasEffects ? 1 : 0);
    if (activeCount == 0) return;
    if (activeCount == 1) {
        if (hasClarity) applyClarityWithField(image, clarity, *clarityField, roiMap);
        else if (hasTexture) applyTexture(image, texture, textureSourceWidth, textureSourceHeight);
        else if (hasSharpenV2) applySharpenV2(image, sharpening, sharpenV2, unbounded);
        else if (hasSharpen1) applySharpening(image, sharpening, unbounded);
        else applyPhotoEffectsROI(image, effects, roiMap, unbounded);
        return;
    }

    const bool hasRoi = roiMap.active();
    const PhotoEffectSampler effectSampler(
        effects, hasRoi ? roiMap.fullWidth : w, hasRoi ? roiMap.fullHeight : h, unbounded);

    if (!hasTexture && !hasSharpenV2 && !hasSharpen1) {
        parallelRowRanges(h, w, [&](int firstRow, int lastRow) {
            std::vector<RGB> rowBuf(rowStride);
            for (int y = firstRow; y < lastRow; ++y) {
                RGB* dstRow = image.pixels.data() + static_cast<size_t>(y) * rowStride;
                applyClarityRowWithField(dstRow, rowBuf.data(), w, y, h, clarity, *clarityField, roiMap);
                if (hasEffects) {
                    if (hasRoi) {
                        const int gy = std::clamp(
                            int(std::lround(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / h - 0.5)),
                            0, roiMap.fullHeight - 1);
                        effectSampler.applySRGBRowROI(rowBuf.data(), w, gy, roiMap);
                    } else {
                        effectSampler.applySRGBRow(rowBuf.data(), w, y);
                    }
                }
                std::memcpy(dstRow, rowBuf.data(), rowStride * sizeof(RGB));
            }
        });
        return;
    }

    int texRadius = 0;
    int texTapCount = 0;
    std::vector<float> texWeights;
    float texAmount = 0.0f;
    if (hasTexture) {
        texAmount = std::clamp(texture, -1.0f, 1.0f);
        const int diagW = textureSourceWidth > 0 ? textureSourceWidth : w;
        const int diagH = textureSourceHeight > 0 ? textureSourceHeight : h;
        const float texSigma = textureBlurSigma(diagW, diagH);
        texRadius = std::clamp(static_cast<int>(std::ceil(3.0f * texSigma)), 2, 12);
        texTapCount = 2 * texRadius + 1;
        texWeights.resize(static_cast<size_t>(texTapCount));
        float wSum = 0.0f;
        const float invTwoSigmaSq = 0.5f / (texSigma * texSigma);
        for (int k = -texRadius; k <= texRadius; ++k) {
            const float wt = std::exp(-float(k * k) * invTwoSigmaSq);
            texWeights[static_cast<size_t>(k + texRadius)] = wt;
            wSum += wt;
        }
        for (float& wt : texWeights) wt /= wSum;
    }

    int shBlurRadius = 0;
    int shBlurTaps = 0;
    std::vector<float> shBlurWeights;
    bool shHasMask = false;
    int shMaskBlurRadius = 0;
    int shMaskTaps = 0;
    std::vector<float> shMaskWeights;
    int shTotalHalo = 0;
    SharpenV2Coefficients shCoeff{};
    const float sh1Strength = hasSharpen1 ? clampFloat(sharpening, 0.0f, 2.0f) : 0.0f;
    if (hasSharpenV2) {
        const float shRadius = std::clamp(sharpenV2.radius, 0.5f, 3.0f);
        shCoeff = sharpenV2Coefficients(sharpening, sharpenV2);
        buildGaussianWeights(shRadius, 9, shBlurRadius, shBlurWeights);
        shBlurTaps = 2 * shBlurRadius + 1;
        shHasMask = std::isfinite(sharpenV2.masking) && sharpenV2.masking > 0.0f;
        if (shHasMask) {
            buildGaussianWeights(0.5f * shRadius, 5, shMaskBlurRadius, shMaskWeights);
            shMaskTaps = 2 * shMaskBlurRadius + 1;
        }
        const int maskHalo = shHasMask ? (shMaskBlurRadius + 2) : 0;
        shTotalHalo = std::max(shBlurRadius, maskHalo);
    } else if (hasSharpen1) {
        shTotalHalo = 1;
    }

    const int combinedHalo = texRadius + shTotalHalo;
    simd::RowPartitionPlan plan = simd::RowPartitionPlan::build(w, h, combinedHalo);
    if (combinedHalo > 12 && plan.numPartitions > 8) {
        const int merged = (plan.numPartitions + 1) / 2;
        for (int p = 1; p < merged; ++p) {
            plan.starts[static_cast<size_t>(p)] = plan.starts[static_cast<size_t>(p * 2)];
        }
        plan.starts[static_cast<size_t>(merged)] = h;
        plan.numPartitions = merged;
    }
    const int boundaryRowsPerCut = 2 * combinedHalo;

    std::vector<RGB> boundaryRgb;
    if (plan.numPartitions > 1 && boundaryRowsPerCut > 0) {
        const int numCuts = plan.numPartitions - 1;
        boundaryRgb.resize(static_cast<size_t>(numCuts) *
                           static_cast<size_t>(boundaryRowsPerCut) * rowStride);
        parallelRowRanges(numCuts, w * boundaryRowsPerCut, [&](int firstCut, int lastCut) {
            for (int b = firstCut; b < lastCut; ++b) {
                const int cutRow = plan.starts[static_cast<size_t>(b + 1)];
                RGB* cutBase = boundaryRgb.data() +
                    static_cast<size_t>(b) * static_cast<size_t>(boundaryRowsPerCut) * rowStride;
                std::memcpy(cutBase,
                            image.pixels.data() + static_cast<size_t>(cutRow - combinedHalo) * rowStride,
                            static_cast<size_t>(boundaryRowsPerCut) * rowStride * sizeof(RGB));
            }
        });
    }

    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const bool needPostTexRing = (hasClarity || hasTexture) && (hasSharpenV2 || hasSharpen1);
    const int postTexRingSize = needPostTexRing ? (2 * shTotalHalo + 1) : 1;

    parallelRowRanges(plan.numPartitions, plan.colsPerPartition(w, h), [&](int firstPart, int lastPart) {
        static constexpr int kMaxTextureTaps = 25;
        static constexpr int kMaxBlurTaps = 19;
        static constexpr int kMaxMaskTaps = 11;

        const int yBegin = plan.starts[static_cast<size_t>(firstPart)];
        const int yEnd = plan.starts[static_cast<size_t>(lastPart)];

        std::vector<float> texRootRing, texHorizRing, texRowBlur;
        std::vector<RGB> tmpClarityRow, tmpTexClarityRow;
        if (hasTexture) {
            texRootRing.resize(static_cast<size_t>(texTapCount) * rowStride);
            texHorizRing.resize(static_cast<size_t>(texTapCount) * rowStride);
            texRowBlur.resize(rowStride);
        }
        if (hasClarity) {
            tmpClarityRow.resize(rowStride);
            if (hasTexture) {
                tmpTexClarityRow.resize(rowStride);
            }
        }

        std::vector<RGB> postTexRing;
        if (needPostTexRing) {
            postTexRing.resize(static_cast<size_t>(postTexRingSize) * rowStride);
        }

        std::vector<float> shLumaRing, shBlurHorizRing, shRowBlur;
        std::vector<float> shMaxHRing, shMaskHorizRing, shTmpSobel, shTmpDilated, shRowEdgeField;
        const int shLumaRingSize = hasSharpenV2 ? (2 * shTotalHalo + 1) : 0;
        if (hasSharpenV2) {
            shLumaRing.resize(static_cast<size_t>(shLumaRingSize) * rowStride);
            shBlurHorizRing.resize(static_cast<size_t>(shBlurTaps) * rowStride);
            shRowBlur.resize(rowStride);
            if (shHasMask) {
                shMaxHRing.resize(3u * rowStride);
                shMaskHorizRing.resize(static_cast<size_t>(shMaskTaps) * rowStride);
                shTmpSobel.resize(rowStride);
                shTmpDilated.resize(rowStride);
                shRowEdgeField.resize(rowStride);
            }
        }

        std::vector<RGB> sh1PrevSum, sh1CurSum, sh1NextSum;
        if (hasSharpen1) {
            sh1PrevSum.resize(rowStride);
            sh1CurSum.resize(rowStride);
            sh1NextSum.resize(rowStride);
        }

        std::vector<RGB> outRowBuf(rowStride);

        auto boundaryRow = [&](int boundaryIdx, int slot) noexcept -> const RGB* {
            return boundaryRgb.data() +
                (static_cast<size_t>(boundaryIdx) * static_cast<size_t>(boundaryRowsPerCut) +
                 static_cast<size_t>(slot)) * rowStride;
        };
        auto getSourceRgbRow = [&](int rowIdx) noexcept -> const RGB* {
            const int sy = std::clamp(rowIdx, 0, h - 1);
            if (firstPart > 0 && sy < yBegin + combinedHalo) {
                return boundaryRow(firstPart - 1, sy - (yBegin - combinedHalo));
            }
            if (lastPart < plan.numPartitions && sy >= yEnd - combinedHalo) {
                return boundaryRow(lastPart - 1, sy - (yEnd - combinedHalo));
            }
            return image.pixels.data() + static_cast<size_t>(sy) * rowStride;
        };

        auto texRootSlot = [&](int rowIdx) noexcept -> float* {
            return texRootRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, texTapCount)) * rowStride;
        };
        auto texHorizSlot = [&](int rowIdx) noexcept -> float* {
            return texHorizRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, texTapCount)) * rowStride;
        };
        auto postTexSlot = [&](int rowIdx) noexcept -> RGB* {
            return postTexRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, postTexRingSize)) * rowStride;
        };

        auto texExtractRow = [&](const RGB* srcRow, float* dstRoot) noexcept {
            for (int x = 0; x < w; ++x) {
                const RGB& enc = srcRow[x];
                if (!std::isfinite(enc.r) || !std::isfinite(enc.g) || !std::isfinite(enc.b)) {
                    dstRoot[x] = 0.0f;
                    continue;
                }
                const RGB p(srgbLut.decode(enc.r), srgbLut.decode(enc.g), srgbLut.decode(enc.b));
                const float lum = std::max(0.0f, p.g + 0.2126f * (p.r - p.g) + 0.0722f * (p.b - p.g));
                if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b) || !std::isfinite(lum)) {
                    dstRoot[x] = 0.0f;
                    continue;
                }
                dstRoot[x] = std::sqrt(lum);
            }
        };

        const int firstPostTexRow = std::max(0, yBegin - shTotalHalo);
        int texHorizUpTo = firstPostTexRow - texRadius - 1;
        auto ensureTexHoriz = [&](int targetRow) noexcept {
            while (texHorizUpTo < targetRow) {
                ++texHorizUpTo;
                const int m = texHorizUpTo;
                if (m >= h) {
                    std::memcpy(texRootSlot(m), texRootSlot(h - 1), rowStride * sizeof(float));
                    std::memcpy(texHorizSlot(m), texHorizSlot(h - 1), rowStride * sizeof(float));
                    continue;
                }
                const int sy = std::max(0, m);
                const RGB* srcRow = getSourceRgbRow(sy);
                if (hasClarity) {
                    applyClarityRowWithField(srcRow, tmpTexClarityRow.data(), w, sy, h, clarity, *clarityField, roiMap);
                    srcRow = tmpTexClarityRow.data();
                }
                texExtractRow(srcRow, texRootSlot(m));
                simd::convolveRowHorizontal(texRootSlot(m), texHorizSlot(m), w, texWeights.data(), texRadius);
            }
        };

        auto finishTextureRow = [&](int r, const RGB* clarityOrSrcRow, RGB* dstRow) noexcept {
            const float* horizPtrs[kMaxTextureTaps];
            ensureTexHoriz(r + texRadius);
            for (int k = -texRadius; k <= texRadius; ++k) {
                horizPtrs[k + texRadius] = texHorizSlot(r + k);
            }
            simd::convolveRowVertical(horizPtrs, texRowBlur.data(), w, texWeights.data(), texTapCount);

            const float* centerRoot = texRootSlot(r);
            for (int x = 0; x < w; ++x) {
                const RGB encodedPixel = clarityOrSrcRow[x];
                dstRow[x] = encodedPixel;
                if (!std::isfinite(encodedPixel.r) || !std::isfinite(encodedPixel.g) || !std::isfinite(encodedPixel.b)) {
                    continue;
                }
                const float root = centerRoot[x];
                if (root <= 0.0f) continue;

                const float detail = root - texRowBlur[static_cast<size_t>(x)];
                const float weight = smoothstep01(root / 0.08f) * (1.0f - 0.45f * smoothstep01((root - 0.85f) / 0.15f));
                const float delta = texAmount > 0.0f
                    ? 0.85f * texAmount * weight * (detail / (1.0f + (detail * detail) / 0.015f))
                    : 0.75f * texAmount * weight * detail;
                if (!std::isfinite(delta) || std::abs(delta) < 1e-8f) continue;

                const RGB p(srgbLut.decode(encodedPixel.r), srgbLut.decode(encodedPixel.g), srgbLut.decode(encodedPixel.b));
                if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) continue;
                const float luma = std::max(0.0f, p.g + 0.2126f * (p.r - p.g) + 0.0722f * (p.b - p.g));
                if (!std::isfinite(luma) || luma <= 0.0f) continue;

                const float adjusted = std::max(0.0f, root + delta);
                const float gain = adjusted * adjusted / luma - 1.0f;
                if (!std::isfinite(gain)) continue;
                const bool bounded = encodedPixel.r >= 0.0f && encodedPixel.r <= 1.0f &&
                    encodedPixel.g >= 0.0f && encodedPixel.g <= 1.0f &&
                    encodedPixel.b >= 0.0f && encodedPixel.b <= 1.0f;
                if (bounded) {
                    float effGain = gain;
                    if (effGain > 0.0f) {
                        const float maxC = std::max({p.r, p.g, p.b});
                        if (maxC > 0.0f) {
                            const float maxGain = (1.0f - maxC) / maxC;
                            if (effGain > maxGain) effGain = maxGain;
                        }
                    }
                    const float factor = 1.0f + effGain;
                    dstRow[x] = RGB(
                        srgbLut.encode(std::clamp(p.r * factor, 0.0f, 1.0f)),
                        srgbLut.encode(std::clamp(p.g * factor, 0.0f, 1.0f)),
                        srgbLut.encode(std::clamp(p.b * factor, 0.0f, 1.0f)));
                } else if (gain < 0.0f) {
                    const float factor = 1.0f + gain;
                    dstRow[x] = RGB(
                        srgbLut.encode(p.r * factor),
                        srgbLut.encode(p.g * factor),
                        srgbLut.encode(p.b * factor));
                }
            }
        };

        int postTexUpTo = firstPostTexRow - 1;
        auto computePostTexInto = [&](int r, RGB* dst) noexcept {
            const RGB* srcRow = getSourceRgbRow(r);
            if (hasClarity && !hasTexture) {
                applyClarityRowWithField(srcRow, dst, w, r, h, clarity, *clarityField, roiMap);
            } else if (hasClarity && hasTexture) {
                applyClarityRowWithField(srcRow, tmpClarityRow.data(), w, r, h, clarity, *clarityField, roiMap);
                finishTextureRow(r, tmpClarityRow.data(), dst);
            } else if (hasTexture) {
                finishTextureRow(r, srcRow, dst);
            } else if (srcRow != dst) {
                std::memcpy(dst, srcRow, rowStride * sizeof(RGB));
            }
        };

        auto ensurePostTexRow = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (postTexUpTo < clampedTarget) {
                ++postTexUpTo;
                computePostTexInto(postTexUpTo, postTexSlot(postTexUpTo));
            }
        };

        auto getStageBInputRow = [&](int rowIdx) noexcept -> const RGB* {
            const int sy = std::clamp(rowIdx, 0, h - 1);
            if (needPostTexRing) {
                ensurePostTexRow(sy);
                return postTexSlot(sy);
            }
            return getSourceRgbRow(sy);
        };

        auto shLumaSlot = [&](int rowIdx) noexcept -> float* {
            return shLumaRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, shLumaRingSize)) * rowStride;
        };
        auto shBlurHorizSlot = [&](int rowIdx) noexcept -> float* {
            return shBlurHorizRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, shBlurTaps)) * rowStride;
        };
        auto shMaxHSlot = [&](int rowIdx) noexcept -> float* {
            return shMaxHRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, 3)) * rowStride;
        };
        auto shMaskHorizSlot = [&](int rowIdx) noexcept -> float* {
            return shMaskHorizRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, shMaskTaps)) * rowStride;
        };

        int shLoadedUpTo = firstPostTexRow - 1;
        auto shEnsureLumaLoaded = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (shLoadedUpTo < clampedTarget) {
                ++shLoadedUpTo;
                const int sy = shLoadedUpTo;
                extractClampedLumaRow(getStageBInputRow(sy), shLumaSlot(sy), w);
            }
        };

        const int firstBlurRow = std::max(0, yBegin - shBlurRadius);
        int shBlurHUpTo = firstBlurRow - 1;
        auto shEnsureBlurHoriz = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (shBlurHUpTo < clampedTarget) {
                ++shBlurHUpTo;
                shEnsureLumaLoaded(shBlurHUpTo);
                simd::convolveRowHorizontal(
                    shLumaSlot(shBlurHUpTo), shBlurHorizSlot(shBlurHUpTo), w, shBlurWeights.data(), shBlurRadius);
            }
        };

        const int firstMaskRow = std::max(0, yBegin - shMaskBlurRadius);
        int shMaxHUpTo = std::max(0, firstMaskRow - 1) - 1;
        int shMaskHUpTo = firstMaskRow - 1;
        auto shEnsureMaxH = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (shMaxHUpTo < clampedTarget) {
                ++shMaxHUpTo;
                const int r = shMaxHUpTo;
                shEnsureLumaLoaded(r + 1);
                simd::sobelMagnitudeRow(
                    shLumaSlot(std::max(0, r - 1)),
                    shLumaSlot(r),
                    shLumaSlot(std::min(h - 1, r + 1)),
                    shTmpSobel.data(), w);
                simd::max3RowHorizontal(shTmpSobel.data(), shMaxHSlot(r), w);
            }
        };
        auto shEnsureMaskHoriz = [&](int targetRow) noexcept {
            const int clampedTarget = std::min(targetRow, h - 1);
            while (shMaskHUpTo < clampedTarget) {
                ++shMaskHUpTo;
                const int r = shMaskHUpTo;
                shEnsureMaxH(r + 1);
                simd::max3RowVertical(
                    shMaxHSlot(std::max(0, r - 1)),
                    shMaxHSlot(r),
                    shMaxHSlot(std::min(h - 1, r + 1)),
                    shTmpDilated.data(), w);
                simd::convolveRowHorizontal(
                    shTmpDilated.data(), shMaskHorizSlot(r), w, shMaskWeights.data(), shMaskBlurRadius);
            }
        };

        if (hasSharpen1) {
            simd::sum3RowPackedRgb(&getStageBInputRow(yBegin - 1)[0].r, &sh1PrevSum[0].r, w);
            simd::sum3RowPackedRgb(&getStageBInputRow(yBegin)[0].r, &sh1CurSum[0].r, w);
        }

        const float* shBlurPtrs[kMaxBlurTaps];
        const float* shMaskPtrs[kMaxMaskTaps];
        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            if (hasSharpenV2) {
                shEnsureLumaLoaded(y + shTotalHalo);
                shEnsureBlurHoriz(y + shBlurRadius);
                for (int k = -shBlurRadius; k <= shBlurRadius; ++k) {
                    shBlurPtrs[k + shBlurRadius] = shBlurHorizSlot(std::clamp(y + k, 0, h - 1));
                }
                simd::convolveRowVertical(shBlurPtrs, shRowBlur.data(), w, shBlurWeights.data(), shBlurTaps);
                if (shHasMask) {
                    shEnsureMaskHoriz(y + shMaskBlurRadius);
                    for (int k = -shMaskBlurRadius; k <= shMaskBlurRadius; ++k) {
                        shMaskPtrs[k + shMaskBlurRadius] = shMaskHorizSlot(std::clamp(y + k, 0, h - 1));
                    }
                    simd::convolveRowVertical(shMaskPtrs, shRowEdgeField.data(), w, shMaskWeights.data(), shMaskTaps);
                }

                const float* centerLuma = shLumaSlot(y);
                const RGB* inRow = getStageBInputRow(y);
                std::memcpy(outRowBuf.data(), inRow, rowStride * sizeof(RGB));
                for (int x = 0; x < w; ++x) {
                    RGB& p = outRowBuf[static_cast<size_t>(x)];
                    if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) continue;
                    const float mask = shHasMask
                        ? smoothstep01((shRowEdgeField[static_cast<size_t>(x)] - shCoeff.maskLow) / shCoeff.maskSpan)
                        : 1.0f;
                    if (mask <= 0.0f) continue;

                    const float diff = centerLuma[x] - shRowBlur[static_cast<size_t>(x)];
                    const float detailWeight = shCoeff.coring <= 1e-4f
                        ? 1.0f
                        : smoothstep01(std::abs(diff) / shCoeff.coring);
                    float delta = std::clamp(mask * detailWeight * shCoeff.detailGain * diff, -0.35f, 0.35f);
                    if (delta == 0.0f) continue;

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
            } else if (hasSharpen1) {
                const RGB* nextSumPtr = sh1CurSum.data();
                if (y + 1 < h) {
                    simd::sum3RowPackedRgb(&getStageBInputRow(y + 1)[0].r, &sh1NextSum[0].r, w);
                    nextSumPtr = sh1NextSum.data();
                }
                const RGB* inRow = getStageBInputRow(y);
                for (int x = 0; x < w; ++x) {
                    const RGB& top = sh1PrevSum[static_cast<size_t>(x)];
                    const RGB& middle = sh1CurSum[static_cast<size_t>(x)];
                    const RGB& bottom = nextSumPtr[static_cast<size_t>(x)];
                    const float blurR = (top.r + (middle.r + bottom.r)) / 9.0f;
                    const float blurG = (top.g + (middle.g + bottom.g)) / 9.0f;
                    const float blurB = (top.b + (middle.b + bottom.b)) / 9.0f;
                    const RGB& cur = inRow[x];
                    const float sr = cur.r + sh1Strength * (cur.r - blurR);
                    const float sg = cur.g + sh1Strength * (cur.g - blurG);
                    const float sb = cur.b + sh1Strength * (cur.b - blurB);
                    outRowBuf[static_cast<size_t>(x)] = unbounded
                        ? RGB(sr, sg, sb)
                        : RGB(clamp01(sr), clamp01(sg), clamp01(sb));
                }
                sh1PrevSum.swap(sh1CurSum);
                sh1CurSum.swap(sh1NextSum);
            } else {
                computePostTexInto(y, outRowBuf.data());
            }

            if (hasEffects) {
                if (hasRoi) {
                    const int gy = std::clamp(
                        int(std::lround(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / h - 0.5)),
                        0, roiMap.fullHeight - 1);
                    effectSampler.applySRGBRowROI(outRowBuf.data(), w, gy, roiMap);
                } else {
                    effectSampler.applySRGBRow(outRowBuf.data(), w, y);
                }
            }

            RGB* dstRow = image.pixels.data() + static_cast<size_t>(y) * rowStride;
            std::memcpy(dstRow, outRowBuf.data(), rowStride * sizeof(RGB));
        }
    });
}

}

void applyPostLookStages(
    ImageData& image,
    const RenderParams& params,
    const ToneControlsOptions& toneControls,
    const HslOptions& hsl,
    const ColorGradingOptions& colorGrading,
    const std::array<ToneCurve, 3>& channels,
    bool basicV3,
    bool applyHslAndGrading
) {
    const pipeline_stages_detail::PreparedPostLook prep(
        params, toneControls, hsl, colorGrading, channels, basicV3, applyHslAndGrading);
    if (!prep.anyActive) return;

    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        constexpr size_t kBlock = 4096;
        for (size_t begin = first; begin < last; begin += kBlock) {
            RGB* const block = image.pixels.data() + begin;
            const size_t count = std::min(kBlock, last - begin);
            prep.applyChunk(block, count);
        }
    });
}

void applyDetailAdjustments(
    ImageData& image,
    float noiseReduction,
    float sharpening,
    float clarity,
    int sourceWidth,
    int sourceHeight,
    ProcessingVersion version,
    const ClarityField* clarityField,
    const SubRectMap& roiMap,
    float texture,
    const SharpenV2Options& sharpenV2,
    int textureSourceWidth,
    int textureSourceHeight,
    const FilmOpticsOptions& filmOptics,
    const FilmOpticsField* filmOpticsField,
    const DetailGuideFields* guideFields
) {
    if (noiseReduction > 0.0f && !guideFields) {
        pipeline_stages_detail::applyNoiseReduction(image, noiseReduction);
    }
    if (guideFields) {
        if (clarity != 0.0f) {
            *guideFields->clarity = buildClarityField(image, sourceWidth, sourceHeight, version);
        }
        if (!filmOptics.active()) return;
        if (clarity != 0.0f) {
            applyClarityWithField(image, clarity, *guideFields->clarity);
        }
    } else if (clarityField && !clarityField->empty() && roiMap.active()) {
        applyClarityWithField(image, clarity, *clarityField, roiMap);
    } else {
        applyClarity(image, clarity, sourceWidth, sourceHeight, version);
    }
    if (texture != 0.0f) {
        applyTexture(image, texture, textureSourceWidth, textureSourceHeight);
    }
    const bool unbounded = usesSceneGamutCompression(version);
    if (filmOptics.active()) {
        if (guideFields) {
            *guideFields->filmOptics = buildFilmOpticsField(image, sourceWidth, sourceHeight, filmOptics);
            return;
        }
        if (filmOpticsField && !filmOpticsField->empty() && roiMap.active()) {
            applyFilmOpticsWithField(image, *filmOpticsField, filmOptics, roiMap, unbounded);
        } else {
            applyFilmOptics(image, filmOptics, unbounded);
        }
    }
    if (sharpening > 0.0f) {
        if (sharpenV2.luminanceV2) {
            applySharpenV2(image, sharpening, sharpenV2, unbounded);
        } else {
            pipeline_stages_detail::applySharpening(image, sharpening, unbounded);
        }
    }
}

void applyOutputSharpening(ImageData& image, OutputSharpening level, bool unbounded, ExportColorSpace exportColorSpace) {
    if (level == OutputSharpening::Off || image.width <= 1 || image.height <= 1 || image.pixels.empty()) {
        return;
    }
    float strength = 0.0f;
    switch (level) {
        case OutputSharpening::Low: strength = 0.20f; break;
        case OutputSharpening::Standard: strength = 0.40f; break;
        case OutputSharpening::High: strength = 0.70f; break;
        case OutputSharpening::Off: return;
    }
    const int width = image.width;
    const int height = image.height;
    const size_t rowStride = static_cast<size_t>(width);
    const size_t pixelCount = rowStride * static_cast<size_t>(height);
    if (image.pixels.size() != pixelCount) {
        return;
    }
    const auto lumaCoeffs = targetGamutLumaCoeffs(targetGamutFromExportColorSpace(exportColorSpace));

    auto extractLumaRow = [&](const RGB* srcRow, float* dstRow) noexcept {
        for (int x = 0; x < width; ++x) {
            const RGB& p = srcRow[x];
            dstRow[x] = lumaCoeffs[0] * p.r + lumaCoeffs[1] * p.g + lumaCoeffs[2] * p.b;
        }
    };

    const simd::RowPartitionPlan plan = simd::RowPartitionPlan::build(width, height, 1);
    std::vector<float> boundaryLuma;
    if (plan.numPartitions > 1) {
        boundaryLuma.resize(static_cast<size_t>(plan.numPartitions - 1) * 2u * rowStride);
        for (int b = 0; b < plan.numPartitions - 1; ++b) {
            const int cutRow = plan.starts[static_cast<size_t>(b + 1)];
            float* dstCut = boundaryLuma.data() + static_cast<size_t>(b) * 2u * rowStride;
            extractLumaRow(image.pixels.data() + static_cast<size_t>(cutRow - 1) * rowStride, dstCut);
            extractLumaRow(image.pixels.data() + static_cast<size_t>(cutRow) * rowStride, dstCut + rowStride);
        }
    }

    parallelRowRanges(plan.numPartitions, plan.colsPerPartition(width, height), [&](int firstPart, int lastPart) {
        const int yBegin = plan.starts[static_cast<size_t>(firstPart)];
        const int yEnd = plan.starts[static_cast<size_t>(lastPart)];

        std::vector<float> prevH(rowStride), curH(rowStride), nextH(rowStride);
        std::vector<float> curLuma(rowStride), nextLuma(rowStride), tmpLuma(rowStride), rowBlur(rowStride);

        auto boundaryRow = [&](int boundaryIdx, int slot) noexcept -> const float* {
            return boundaryLuma.data() +
                (static_cast<size_t>(boundaryIdx) * 2u + static_cast<size_t>(slot)) * rowStride;
        };
        auto loadLumaRow = [&](int rowIdx, float* dstRow) noexcept {
            const int sy = std::clamp(rowIdx, 0, height - 1);
            if (firstPart > 0 && sy < yBegin + 1) {
                std::memcpy(dstRow, boundaryRow(firstPart - 1, sy - (yBegin - 1)), rowStride * sizeof(float));
                return;
            }
            if (lastPart < plan.numPartitions && sy >= yEnd - 1) {
                std::memcpy(dstRow, boundaryRow(lastPart - 1, sy - (yEnd - 1)), rowStride * sizeof(float));
                return;
            }
            extractLumaRow(image.pixels.data() + static_cast<size_t>(sy) * rowStride, dstRow);
        };

        loadLumaRow(yBegin - 1, tmpLuma.data());
        simd::blur121RowHorizontal(tmpLuma.data(), prevH.data(), width);
        loadLumaRow(yBegin, curLuma.data());
        simd::blur121RowHorizontal(curLuma.data(), curH.data(), width);

        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            const float* nextHPtr = curH.data();
            if (y + 1 < height) {
                loadLumaRow(y + 1, nextLuma.data());
                simd::blur121RowHorizontal(nextLuma.data(), nextH.data(), width);
                nextHPtr = nextH.data();
            }
            simd::blur121RowVertical(prevH.data(), curH.data(), nextHPtr, rowBlur.data(), width);

            RGB* dstRow = image.pixels.data() + static_cast<size_t>(y) * rowStride;
            for (int x = 0; x < width; ++x) {
                const float detail = curLuma[static_cast<size_t>(x)] - rowBlur[static_cast<size_t>(x)];
                const float weight = clamp01((std::abs(detail) - 0.008f) / 0.032f);
                const float delta = clampFloat(detail * weight * strength, -0.15f, 0.15f);
                RGB& pixel = dstRow[x];
                if (unbounded) {
                    pixel.r += delta;
                    pixel.g += delta;
                    pixel.b += delta;
                } else {
                    pixel.r = clamp01(pixel.r + delta);
                    pixel.g = clamp01(pixel.g + delta);
                    pixel.b = clamp01(pixel.b + delta);
                }
            }

            prevH.swap(curH);
            curH.swap(nextH);
            curLuma.swap(nextLuma);
        }
    });
}

}
