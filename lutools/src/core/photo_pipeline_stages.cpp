#include "core/photo_pipeline_stages.h"

#include "core/chroma_denoise.h"
#include "core/lut_compatibility.h"
#include "core/lut_hwy.h"
#include "core/lut_interpolation.h"
#include "core/parallel_pixels.h"
#include "core/photo_atmosphere.h"
#include "core/photo_basic_controls_v3.h"
#include "core/photo_bw_mixer.h"
#include "core/photo_calibration.h"
#include "core/photo_color.h"
#include "core/photo_color_grading.h"
#include "core/photo_color_hwy.h"
#include "core/photo_defringe.h"
#include "core/photo_effects.h"
#include "core/photo_film_optics.h"
#include "core/analog_internal.h"
#include "core/photo_lut.h"
#include "core/photo_lut_contract.h"
#include "core/photo_point_color.h"
#include "core/photo_rendering.h"
#include "core/photo_selective_color.h"
#include "core/processing_cancellation.h"
#include "core/simd_float.h"
#include "gpu/photo_tone_curve_shader.h"
#include "gpu/photo_tone_shader.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

namespace sony2fuji {
namespace {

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

float lerpFloat(float a, float b, float t) {
    return a + (b - a) * t;
}

RGB lerpRGB(const RGB& a, const RGB& b, float t) {
    return RGB(
        lerpFloat(a.r, b.r, t),
        lerpFloat(a.g, b.g, t),
        lerpFloat(a.b, b.b, t)
    );
}

struct ToneCurvePoints {
    float p1;
    float p2;
    float p3;
};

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

RGB normalizeWhiteBalance(float r, float g, float b) {
    float maxValue = std::max(r, std::max(g, b));
    if (maxValue <= 0.0f) {
        return RGB(1.0f, 1.0f, 1.0f);
    }
    return RGB(r / maxValue, g / maxValue, b / maxValue);
}

RGB temperatureToRGB(float temperature) {
    float temp = clampFloat(temperature, 1000.0f, 40000.0f) / 100.0f;
    float r;
    float g;
    float b;

    if (temp <= 66.0f) {
        r = 1.0f;
        g = clamp01(0.3900816f * std::log(temp) - 0.6318414f);
        if (temp <= 19.0f) {
            b = 0.0f;
        } else {
            b = clamp01(0.5432068f * std::log(temp - 10.0f) - 1.1962541f);
        }
    } else {
        r = clamp01(1.2929362f * std::pow(temp - 60.0f, -0.1332048f));
        g = clamp01(1.1298909f * std::pow(temp - 60.0f, -0.0755148f));
        b = 1.0f;
    }

    return normalizeWhiteBalance(r, g, b);
}

RGB applyTint(const RGB& base, float tint) {
    float t = clampFloat(tint / 100.0f, -1.0f, 1.0f);
    float g = base.g * (1.0f + t * 0.1f);
    return normalizeWhiteBalance(base.r, g, base.b);
}

// 按分区并行的 3x3 盒滤波，预存分区边界两行原像素避免写回竞争，滚动复用水平 3-tap 和实现逐位一致。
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

void applyNoiseReduction(ImageData& image, float amount) {
    const float strength = clampFloat(amount, 0.0f, 1.0f);
    if (strength <= 0.0f) return;
    applyBlurredDetail(image, [strength](const auto& current, const auto& blur) {
        return lerpRGB(current, blur, strength * 0.4f);
    });
}

void applySharpening(ImageData& image, float amount, bool unbounded = false) {
    const float strength = clampFloat(amount, 0.0f, 2.0f);
    if (strength <= 0.0f) return;
    applyBlurredDetail(image, [strength, unbounded](const auto& current, const auto& blur) {
        const float r = current.r + strength * (current.r - blur.r);
        const float g = current.g + strength * (current.g - blur.g);
        const float b = current.b + strength * (current.b - blur.b);
        return unbounded ? RGB(r, g, b) : RGB(clamp01(r), clamp01(g), clamp01(b));
    });
}

bool isLutDiagnosticsEnabled() {
    const char* value = std::getenv("SONY2FUJI_LUT_DIAG");
    return value != nullptr && value[0] != '\0';
}

void logFLog2Diagnostics(const GammaConverter::FLog2Diagnostics& diagnostics) {
    std::fprintf(stderr,
        "F-Log2 diagnostics: min=%f max=%f scale=%f offset=%f neg=%zu over=%zu\n",
        diagnostics.min_linear, diagnostics.max_linear, diagnostics.scale, diagnostics.offset,
        diagnostics.negative_pixels, diagnostics.over_pixels);
}

void applyFLog2Encoding(ImageData& image, bool clampOnly,
    GammaConverter::FLog2Diagnostics* total = nullptr) {
    GammaConverter::FLog2Options options;
    options.normalizeToRange = !clampOnly;
    options.clampOnly = clampOnly;
    options.enableDiagnostics = isLutDiagnosticsEnabled();

    GammaConverter::FLog2Diagnostics diagnostics =
        GammaConverter::applyFLog2ToImage(image, options);
    if (options.enableDiagnostics) {
        if (total) {
            total->min_linear = std::min(total->min_linear, diagnostics.min_linear);
            total->max_linear = std::max(total->max_linear, diagnostics.max_linear);
            total->negative_pixels += diagnostics.negative_pixels;
            total->over_pixels += diagnostics.over_pixels;
        } else logFLog2Diagnostics(diagnostics);
    }
}

struct PreparedPostLook {
    bool anyActive = false;
    bool bwMixerActive = false;
    bool bwV3Active = false;
    bool bwLegacyActive = false;
    bool toneActive = false;
    bool vibranceActive = false;
    bool hslActive = false;
    bool pointColorActive = false;
    bool selectiveColorActive = false;
    bool gradingActive = false;
    bool basicV3 = false;
    bool unbounded = false;
    bool useCurve = false;
    bool masterActive = false;
    bool channelsActive = false;
    bool curveApplyToLuminosity = false;

    float contrast = 1.0f;
    float saturation = 1.0f;
    float highlights = 0.0f;
    float shadows = 0.0f;
    float y0Linear = 0.0f;
    TargetGamut targetGamut = TargetGamut::sRGB;
    float lumaYr = 0.2126f;
    float lumaYb = 0.0722f;

    ToneCurvePoints curve{};
    BwMixerOptions bw{};
    ToneControlsOptions toneControls{};
    BasicBlackWhiteV3Prepared bwV3;
    BasicContrastV3Lut contrastLut;
    ToneCurveParametricLut paramLut;
    ToneCurveLut customLut;
    std::array<ToneCurveLut, 3> channelLuts{};
    HslOptions hsl{};
    PointColorOptions pointColor{};
    SelectiveColorOptions selectiveColor{};
    ColorGradingShaderParams gradingParams{};

    PreparedPostLook(
        const RenderParams& params,
        const ToneControlsOptions& toneCtrls,
        const HslOptions& hslOpts,
        const ColorGradingOptions& cgOpts,
        const std::array<ToneCurve, 3>& channels,
        bool isBasicV3,
        bool applyHslAndGrading
    ) : basicV3(isBasicV3),
        unbounded(usesSceneGamutCompression(params.processingVersion)),
        useCurve(params.toneCurve != 0.0f),
        curveApplyToLuminosity(params.curveApplyToLuminosity),
        targetGamut(targetGamutFromExportColorSpace(params.exportColorSpace)),
        contrast(clampFloat(params.contrast, 0.0f, 2.0f)),
        saturation(clampFloat(params.saturation, 0.0f, 2.0f)),
        highlights(clampFloat(params.highlights, -1.0f, 1.0f)),
        shadows(clampFloat(params.shadows, -1.0f, 1.0f)),
        curve(buildToneCurve(params.toneCurve)),
        bw(params.bw),
        toneControls(toneCtrls),
        bwV3(isBasicV3 ? toneCtrls : ToneControlsOptions{}),
        contrastLut((isBasicV3 && (params.needsToneAdjustments() || params.parametricCurve.active() ||
            params.customCurve.active() || params.toneCurve != 0.0f ||
            std::any_of(channels.begin(), channels.end(), [](const auto& c) { return c.active(); })))
            ? (contrast - 1.0f) : 0.0f),
        paramLut(ToneCurveParametric(params.parametricCurve)),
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
        if (masterActive && curveApplyToLuminosity) {
            y0Linear = GammaConverter::removeSRGBGamma(evalMaster(0.0f));
        }
    }

    inline float evalMaster(float v) const noexcept {
        if (paramLut.active) v = paramLut.apply(v);
        if (customLut.active) return customLut.apply(v);
        if (useCurve) return applyToneCurve(v, curve);
        return v;
    }

    void applyChunk(RGB* block, size_t count) const noexcept {
        if (!anyActive || count == 0) return;
        const auto each = [&](auto&& stage) {
            for (size_t i = 0; i < count; ++i) stage(block[i]);
        };
        if (bwMixerActive) each([&](RGB& p) { p = applyBwMixerPixel(p, bw); });
        if (bwV3Active) {
            each([&](RGB& p) { p = bwV3.apply(p); });
        } else if (bwLegacyActive) {
            each([&](RGB& p) { p = applyBlackWhite(p, toneControls); });
        }
        if (toneActive) {
            const auto& srgbLut = simd::SrgbTransferLut::instance();
            const bool doHs = highlights != 0.0f || shadows != 0.0f;
            const bool doLumCurve = masterActive && curveApplyToLuminosity;
            const bool doRgbCurve = masterActive && !curveApplyToLuminosity;
            const bool doContrastV3 = basicV3 && contrastLut.active;
            const bool doCs = (!basicV3 && contrast != 1.0f) || saturation != 1.0f;
            if (doHs || doLumCurve || doRgbCurve || channelsActive || doContrastV3) {
                for (size_t i = 0; i < count; ++i) {
                    RGB pixel = block[i];
                    if (doHs) {
                        pixel = detail::hsApplyHighlightsShadows(pixel, highlights, shadows);
                    }
                    if (doLumCurve) {
                        const RGB pL(srgbLut.decode(pixel.r), srgbLut.decode(pixel.g), srgbLut.decode(pixel.b));
                        const float Y = tcLuminosityLinearYWithLuma(pL, lumaYr, lumaYb);
                        const float u = srgbLut.encode(std::max(0.0f, Y));
                        const float uPrime = evalMaster(u);
                        pixel = tcLuminosityFinish(pL, Y, uPrime, y0Linear);
                    } else if (doRgbCurve) {
                        pixel.r = evalMaster(pixel.r);
                        pixel.g = evalMaster(pixel.g);
                        pixel.b = evalMaster(pixel.b);
                    }
                    if (channelsActive) {
                        if (channelLuts[0].active) pixel.r = channelLuts[0].apply(pixel.r);
                        if (channelLuts[1].active) pixel.g = channelLuts[1].apply(pixel.g);
                        if (channelLuts[2].active) pixel.b = channelLuts[2].apply(pixel.b);
                    }
                    if (doContrastV3) {
                        pixel.r = contrastLut.apply(pixel.r);
                        pixel.g = contrastLut.apply(pixel.g);
                        pixel.b = contrastLut.apply(pixel.b);
                    }
                    block[i] = pixel;
                }
            }
            if (doCs) {
                photo_color_hwy::applyContrastSaturation(block, count, basicV3 ? 1.0f : contrast, saturation, targetGamut);
            }
        }
        if (vibranceActive) {
            if (basicV3) each([&](RGB& p) { p = basicVibranceV3(p, toneControls.vibrance); });
            else each([&](RGB& p) { p = applyVibrance(p, toneControls); });
        }
        if (hslActive) each([&](RGB& p) { p = applyHsl(p, hsl); });
        if (pointColorActive) each([&](RGB& p) { p = applyPointColorPixel(p, pointColor, unbounded); });
        if (selectiveColorActive) each([&](RGB& p) { p = applySelectiveColorPixel(p, selectiveColor, unbounded); });
        if (gradingActive) each([&](RGB& p) { p = applyColorGradingParameters(p, gradingParams); });
    }
};

struct PreparedPhotoLook {
    std::shared_ptr<LUT3D> lut;
    std::shared_ptr<const DcpLook> dcp;
    std::unique_ptr<ContractLUTEvaluator> contract;
    float strength = 1.0f;
    bool displayInput = false;
    bool sceneGamutCompress = false;
    TargetGamut targetGamut = TargetGamut::sRGB;
    bool gpuLookTransaction = false;
    bool srgbLookInput = false;
    bool diagnosticBlocks = false;
    bool isVlt = false;
    bool tetrahedral = false;
    int lutSize = 0;
    const RGB* table = nullptr;
    RGB low{};
    RGB high{1.0f, 1.0f, 1.0f};
    LUTTransfer inputTransfer = LUTTransfer::Display;
    LUTTransfer outputTransfer = LUTTransfer::Display;
    float inputMatrixFlat[9]{};

    static RenderStatus create(
        const std::shared_ptr<LUT3D>& inLut,
        const std::shared_ptr<const DcpLook>& inDcp,
        float inStrength,
        bool inDisplayInput,
        const GpuConfig& config,
        PreparedPhotoLook& out,
        bool inSceneGamutCompress = false,
        TargetGamut inTargetGamut = TargetGamut::sRGB
    ) {
        out.lut = inLut;
        out.dcp = inDcp;
        out.strength = inStrength;
        out.displayInput = inDisplayInput;
        out.sceneGamutCompress = inSceneGamutCompress;
        out.targetGamut = inTargetGamut;
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES)
        out.gpuLookTransaction = config.mode != GpuMode::Off && inLut && !inDcp && !inLut->requiresCPU();
#else
        (void)config;
        out.gpuLookTransaction = false;
#endif
        if (inLut && inLut->hasColorContract()) {
            out.contract = std::make_unique<ContractLUTEvaluator>(inLut, inSceneGamutCompress, inTargetGamut);
            if (!out.contract->supportsInput(inDisplayInput)) return RenderStatus::Unsupported;
        }
        out.srgbLookInput = inLut && !inDcp && !out.contract &&
            inLut->inputTransfer() == LUTTransfer::SRGB;
        out.diagnosticBlocks = !out.gpuLookTransaction && inLut && !inDcp && !out.contract &&
            inLut->inputTransfer() == LUTTransfer::FLog2 && isLutDiagnosticsEnabled();
        if (inLut && !inDcp && !out.contract) {
            out.isVlt = inLut->isVLT();
            out.tetrahedral = inLut->hasColorContract() &&
                inLut->colorContract().interpolation == LUTInterpolation::Tetrahedral;
            out.lutSize = inLut->getSize();
            out.table = lutTableData(*inLut);
            out.low = inLut->domainMin();
            out.high = inLut->domainMax();
            out.inputTransfer = inLut->inputTransfer();
            out.outputTransfer = inLut->outputTransfer();
            if (!out.srgbLookInput) {
                const auto m = photoLUTInputMatrix(out.inputTransfer);
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) {
                        out.inputMatrixFlat[r * 3 + c] = m[r][c];
                    }
                }
            }
        }
        return RenderStatus::Ok;
    }

    inline void convertDisplaySrgbBufferToTarget(RGB* buf, size_t count) const noexcept {
        if (targetGamut == TargetGamut::sRGB) return;
        const auto& toTarget = srgbToTargetMatrix(targetGamut);
        for (size_t i = 0; i < count; ++i) {
            const RGB lin(
                decodeSrgbWorkingTrc(buf[i].r),
                decodeSrgbWorkingTrc(buf[i].g),
                decodeSrgbWorkingTrc(buf[i].b));
            const RGB mapped = preEncodeGamutMap(applyGamutMat3(lin, toTarget), targetGamut);
            buf[i] = RGB(
                encodeSrgbWorkingTrc(mapped.r),
                encodeSrgbWorkingTrc(mapped.g),
                encodeSrgbWorkingTrc(mapped.b));
        }
    }

    inline void encodeDisplaySrgbOnly(const RGB* src, RGB* dst, size_t count) const noexcept {
        if (displayInput) {
            photo_color_hwy::applySrgbEncode(src, dst, count);
        } else {
            photo_color_hwy::applyNeutralDisplay(src, dst, count, sceneGamutCompress, TargetGamut::sRGB);
        }
    }

    inline void encodeDisplay(const RGB* src, RGB* dst, size_t count) const noexcept {
        if (displayInput) {
            if (targetGamut == TargetGamut::sRGB) {
                photo_color_hwy::applySrgbEncode(src, dst, count);
            } else {
                const auto& toTarget = srgbToTargetMatrix(targetGamut);
                for (size_t i = 0; i < count; ++i) {
                    const RGB tgt = applyGamutMat3(src[i], toTarget);
                    dst[i] = RGB(
                        GammaConverter::applySRGBGamma(tgt.r),
                        GammaConverter::applySRGBGamma(tgt.g),
                        GammaConverter::applySRGBGamma(tgt.b));
                }
            }
        } else {
            photo_color_hwy::applyNeutralDisplay(src, dst, count, sceneGamutCompress, targetGamut);
        }
    }

    void applyCpuChunk(
        const RGB* src,
        RGB* dst,
        size_t count,
        RGB* workBuf,
        RGB* baseBuf,
        GammaConverter::FLog2Diagnostics* localDiag,
        std::atomic<bool>& nonFinite
    ) const noexcept {
        if (count == 0) return;
        if (!lut && !dcp) {
            encodeDisplay(src, dst, count);
            return;
        }
        const bool exactOne = (strength == 1.0f);
        if (srgbLookInput && !contract && !dcp && outputTransfer == LUTTransfer::Display) {
            if (targetGamut == TargetGamut::sRGB) {
                encodeDisplay(src, baseBuf, count);
                if (exactOne) {
                    lut_hwy::applyLutBuffer(table, lutSize, low, high, isVlt, tetrahedral, baseBuf, dst, count);
                } else {
                    lut_hwy::applyLutBuffer(table, lutSize, low, high, isVlt, tetrahedral, baseBuf, workBuf, count);
                    photo_color_hwy::lerpRgb(baseBuf, workBuf, dst, count, strength);
                }
                return;
            }
            encodeDisplaySrgbOnly(src, workBuf, count);
            lut_hwy::applyLutBuffer(table, lutSize, low, high, isVlt, tetrahedral, workBuf, workBuf, count);
            convertDisplaySrgbBufferToTarget(workBuf, count);
            if (exactOne) {
                if (workBuf != dst) std::memcpy(dst, workBuf, count * sizeof(RGB));
            } else {
                encodeDisplay(src, baseBuf, count);
                photo_color_hwy::lerpRgb(baseBuf, workBuf, dst, count, strength);
            }
            return;
        }
        if (!exactOne) {
            encodeDisplay(src, baseBuf, count);
        }
        if (dcp) {
            for (size_t i = 0; i < count; ++i) {
                workBuf[i] = dcp->apply(src[i], targetGamut);
            }
        } else if (contract) {
            if (nonFinite.load(std::memory_order_acquire)) return;
            for (size_t i = 0; i < count; ++i) {
                const RGB out = contract->apply(src[i]);
                if (!std::isfinite(out.r) || !std::isfinite(out.g) || !std::isfinite(out.b)) {
                    nonFinite.store(true, std::memory_order_release);
                    return;
                }
                workBuf[i] = out;
            }
        } else {
            if (srgbLookInput) {
                if (targetGamut == TargetGamut::sRGB && !exactOne) {
                    std::memcpy(workBuf, baseBuf, count * sizeof(RGB));
                } else {
                    encodeDisplaySrgbOnly(src, workBuf, count);
                }
            } else {
                if (localDiag) {
                    const auto fgMat = ColorConverter::getConversionMatrix(
                        ColorSpace::sRGB, ColorSpace::FujiFilm_FGamut);
                    for (size_t i = 0; i < count; ++i) {
                        const RGB fg = ColorConverter::applyMatrix(src[i], fgMat);
                        const float lowVal = std::min({fg.r, fg.g, fg.b});
                        const float highVal = std::max({fg.r, fg.g, fg.b});
                        localDiag->min_linear = std::min(localDiag->min_linear, lowVal);
                        localDiag->max_linear = std::max(localDiag->max_linear, highVal);
                        localDiag->negative_pixels += lowVal < 0;
                        localDiag->over_pixels += highVal > 1;
                    }
                }
                photo_color_hwy::applyMatrixAndLogEncode(
                    src, workBuf, count, inputMatrixFlat, inputTransfer == LUTTransfer::FLog);
            }
            lut_hwy::applyLutBuffer(table, lutSize, low, high, isVlt, tetrahedral, workBuf, workBuf, count);
            if (outputTransfer != LUTTransfer::Display) {
                photo_color_hwy::applyLogDecodeAndNeutralDisplay(
                    workBuf, count, outputTransfer == LUTTransfer::FLog, sceneGamutCompress, targetGamut);
            } else if (targetGamut != TargetGamut::sRGB) {
                convertDisplaySrgbBufferToTarget(workBuf, count);
            }
        }
        if (exactOne) {
            if (workBuf != dst) std::memcpy(dst, workBuf, count * sizeof(RGB));
        } else {
            photo_color_hwy::lerpRgb(baseBuf, workBuf, dst, count, strength);
        }
    }
};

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
    bool unbounded = false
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

    // Zero-halo pointwise case: Clarity + Effects only.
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

    // Texture parameters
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

    // Sharpen parameters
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

        // Texture buffers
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

        // Intermediate post-(Clarity+Texture) ring feeding Sharpen
        std::vector<RGB> postTexRing;
        if (needPostTexRing) {
            postTexRing.resize(static_cast<size_t>(postTexRingSize) * rowStride);
        }

        // SharpenV2 buffers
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

        // Sharpen1 buffers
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

        // SharpenV2 state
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

} // namespace

RGB whiteBalanceForTempTint(float temperature, float tint) {
    if (temperature <= 0.0f) {
        return RGB(1.0f, 1.0f, 1.0f);
    }
    return applyTint(temperatureToRGB(temperature), tint);
}

void applyExposureAndWhiteBalance(RGB& pixel, float exposureScale, const RGB& wb) {
    pixel.r *= exposureScale * wb.r;
    pixel.g *= exposureScale * wb.g;
    pixel.b *= exposureScale * wb.b;
}

RGB sampleBilinear(const ImageData& image, double x, double y) {
    const double clampedX = std::clamp(x, 0.0, static_cast<double>(image.width - 1));
    const double clampedY = std::clamp(y, 0.0, static_cast<double>(image.height - 1));
    const int x0 = std::clamp(static_cast<int>(std::floor(clampedX)), 0, image.width - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(clampedY)), 0, image.height - 1);
    const int x1 = x0 < image.width - 1 ? x0 + 1 : image.width - 1;
    const int y1 = y0 < image.height - 1 ? y0 + 1 : image.height - 1;

    const float tx = static_cast<float>(clampedX - static_cast<double>(x0));
    const float ty = static_cast<float>(clampedY - static_cast<double>(y0));

    const RGB& c00 = image.at(x0, y0);
    const RGB& c10 = image.at(x1, y0);
    const RGB& c01 = image.at(x0, y1);
    const RGB& c11 = image.at(x1, y1);

    RGB cx0 = lerpRGB(c00, c10, tx);
    RGB cx1 = lerpRGB(c01, c11, tx);

    return lerpRGB(cx0, cx1, ty);
}

ImageData resizeBilinear(
    const RGB* srcPixels,
    int srcW,
    int srcH,
    uint32_t targetWidth,
    uint32_t targetHeight
) {
    ImageData output(static_cast<int>(targetWidth), static_cast<int>(targetHeight));

    if (!srcPixels || srcW <= 0 || srcH <= 0 || output.width <= 0 || output.height <= 0) {
        return output;
    }
    const size_t srcWidth = static_cast<size_t>(srcW);

    const int maxSrcX = srcW - 1;
    const int maxSrcY = srcH - 1;
    const double maxSrcXd = static_cast<double>(maxSrcX);
    const double maxSrcYd = static_cast<double>(maxSrcY);
    const double scaleX = (targetWidth == 1)
        ? 0.0
        : maxSrcXd / static_cast<double>(targetWidth - 1);
    const double scaleY = (targetHeight == 1)
        ? 0.0
        : maxSrcYd / static_cast<double>(targetHeight - 1);

    struct BilinearXTap {
        int x0;
        int x1;
        float tx;
    };
    const bool useXTaps = (targetHeight >= 4u && targetWidth <= 65536u);
    std::vector<BilinearXTap> xTaps;
    if (useXTaps) {
        xTaps.resize(targetWidth);
        for (uint32_t x = 0; x < targetWidth; ++x) {
            const double clampedX = std::clamp(static_cast<double>(x) * scaleX, 0.0, maxSrcXd);
            const int x0 = std::clamp(static_cast<int>(std::floor(clampedX)), 0, maxSrcX);
            const int x1 = x0 < maxSrcX ? x0 + 1 : maxSrcX;
            xTaps[x] = {x0, x1, static_cast<float>(clampedX - static_cast<double>(x0))};
        }
    }

    parallelRowRanges(static_cast<int>(targetHeight), static_cast<int>(targetWidth),
        [&](int firstRow, int lastRow) {
            for (int y = firstRow; y < lastRow; ++y) {
                const double clampedY = std::clamp(static_cast<double>(y) * scaleY, 0.0, maxSrcYd);
                const int y0 = std::clamp(static_cast<int>(std::floor(clampedY)), 0, maxSrcY);
                const int y1 = y0 < maxSrcY ? y0 + 1 : maxSrcY;
                const float ty = static_cast<float>(clampedY - static_cast<double>(y0));
                const RGB* const row0 = srcPixels + static_cast<size_t>(y0) * srcWidth;
                const RGB* const row1 = srcPixels + static_cast<size_t>(y1) * srcWidth;
                RGB* const dstRow = output.pixels.data() + static_cast<size_t>(y) * targetWidth;

                if (useXTaps) {
                    const BilinearXTap* const taps = xTaps.data();
                    for (uint32_t x = 0; x < targetWidth; ++x) {
                        const BilinearXTap& tap = taps[x];
                        const RGB cx0 = lerpRGB(row0[tap.x0], row0[tap.x1], tap.tx);
                        const RGB cx1 = lerpRGB(row1[tap.x0], row1[tap.x1], tap.tx);
                        dstRow[x] = lerpRGB(cx0, cx1, ty);
                    }
                } else {
                    for (uint32_t x = 0; x < targetWidth; ++x) {
                        const double clampedX = std::clamp(static_cast<double>(x) * scaleX, 0.0, maxSrcXd);
                        const int x0 = std::clamp(static_cast<int>(std::floor(clampedX)), 0, maxSrcX);
                        const int x1 = x0 < maxSrcX ? x0 + 1 : maxSrcX;
                        const float tx = static_cast<float>(clampedX - static_cast<double>(x0));
                        const RGB cx0 = lerpRGB(row0[x0], row0[x1], tx);
                        const RGB cx1 = lerpRGB(row1[x0], row1[x1], tx);
                        dstRow[x] = lerpRGB(cx0, cx1, ty);
                    }
                }
            }
        });

    return output;
}

ImageData resizeBilinear(
    const ImageData& source,
    uint32_t targetWidth,
    uint32_t targetHeight
) {
    if (source.width <= 0 || source.height <= 0 ||
        source.pixels.size() < static_cast<size_t>(source.width) * static_cast<size_t>(source.height)) {
        return ImageData(static_cast<int>(targetWidth), static_cast<int>(targetHeight));
    }
    return resizeBilinear(source.pixels.data(), source.width, source.height, targetWidth, targetHeight);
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
    const PreparedPostLook prep(params, toneControls, hsl, colorGrading, channels, basicV3, applyHslAndGrading);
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
    // 引导图只为 ROI 瓦片构建分析场，不做降噪和锐化。
    if (noiseReduction > 0.0f && !guideFields) {
        applyNoiseReduction(image, noiseReduction);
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
            applySharpening(image, sharpening, unbounded);
        }
    }
}

RenderStatus runCpuStageChain(ImageData& image, RenderParams& params, const CpuStagePass& pass) {
    using Kind = CpuStagePass::Kind;
    const bool guide = pass.kind == Kind::RoiGuide;
    const bool tile = pass.kind == Kind::RoiTile;
    const float dehaze = params.atmosphere.dehaze;
    const float clarity = params.atmosphere.clarity;
    const bool filmOptics = params.filmOptics.active();
    // 引导图依次产出 Basic、去雾、清晰度和胶片光学场；最后一个所需场之后的阶段不必运行。
    const bool guideNeedsLook = dehaze != 0.0f || clarity != 0.0f || filmOptics;
    const bool guideNeedsPostLook = clarity != 0.0f || filmOptics;

    // Basic v3 分析场的取样位置见 color-contract「Rendering Order」：RAW 与线性缓冲取矩阵与曝光/白平衡
    // 之后、相机校准之前的亮度，与 processImpl 预建、GPU 着色器读取的场同一函数；显示参考缓冲
    // 从不预建场、只走 CPU，沿用校准之后的像素。
    const bool spotHealActive = params.spotHeal.active();
    const bool hasPreLook = params.hasPreLookLinearStages();
    const bool preLookDefersBasicTone = spotHealActive;
    const bool basicToneActive = pass.basicV3 && pass.basicTone.active();
    const bool fieldAfterCalibration = params.inputType == RenderInputType::DisplayBuffer;
    BasicToneV3Field chainField;
    const BasicToneV3Field* basicField = pass.basicField;
    const bool buildField = basicToneActive && (guide || !basicField);
    BasicToneV3Field& ownField = guide ? *pass.basicFieldOut : chainField;
    if (buildField && !fieldAfterCalibration && !preLookDefersBasicTone) {
        // 链条不套矩阵时按单位阵取亮度，与下面进入校准的像素逐位一致。
        static const ColorConverter::Matrix3x3 identity{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        ownField = buildBasicToneV3Field(image, pass.applyMatrix ? pass.toSrgb : identity, pass.exposureWB,
            pass.analysisWidth, pass.analysisHeight);
        basicField = &ownField;
    }

    const PreparedCameraCalibration prepCal = prepareCameraCalibration(params.calibration);
    const bool applyBasicToneInChain = basicToneActive && (!guide || guideNeedsLook || params.localMasks.active());
    const bool deferBasicTone = buildField && (fieldAfterCalibration || preLookDefersBasicTone);
    const BasicToneV3Prepared prepBasicTone = (applyBasicToneInChain && !deferBasicTone)
        ? BasicToneV3Prepared::make(image.width, image.height, pass.basicTone, basicField,
                                    guide ? SubRectMap{} : pass.roiMap)
        : BasicToneV3Prepared{};

    const bool fullPixelGrid = image.width > 0 && image.height > 0 &&
        image.pixels.size() == static_cast<size_t>(image.width) * static_cast<size_t>(image.height);

    const bool sceneGamutCompress = usesSceneGamutCompression(params.processingVersion);
    const TargetGamut targetGamut = targetGamutFromExportColorSpace(params.exportColorSpace);
    PreparedPhotoLook prepLook;
    const RenderStatus lookPrepStatus = params.analog.filmEnabled
        ? RenderStatus::Ok
        : PreparedPhotoLook::create(
            params.lut, params.dcp, params.lutStrength, pass.displayInput, pass.lookConfig, prepLook,
            sceneGamutCompress, targetGamut);
    const bool canFuseLook = fullPixelGrid && !deferBasicTone && !params.defringe.active() &&
        !params.analog.active() && !hasPreLook && !prepLook.gpuLookTransaction && !(guide && !guideNeedsLook);

    if (canFuseLook) {
        if (lookPrepStatus != RenderStatus::Ok) return lookPrepStatus;
        if (basicToneActive) {
            params.highlights = params.shadows = 0.0f;
        }
        const bool dehazeZeroOrTile = (dehaze == 0.0f) || tile;
        const bool runPostLookNow = dehazeZeroOrTile && !(guide && !guideNeedsPostLook);
        const PreparedPostLook prepPostLook(params, params.toneControls, params.hsl, params.colorGrading,
            params.channelCurves, pass.basicV3, !pass.stopBeforeHsl);

        const int width = image.width;
        const int height = image.height;
        std::atomic<bool> nonFinite{false};
        GammaConverter::FLog2Diagnostics diagnostics;
        diagnostics.min_linear = std::numeric_limits<float>::max();
        diagnostics.max_linear = std::numeric_limits<float>::lowest();
        std::mutex diagMutex;

        parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
            constexpr size_t kBlock = 4096;
            std::vector<RGB> chunkBuf(kBlock);
            std::vector<RGB> workBuf(kBlock);
            std::vector<RGB> baseBuf(kBlock);
            GammaConverter::FLog2Diagnostics localDiag;
            localDiag.min_linear = std::numeric_limits<float>::max();
            localDiag.max_linear = std::numeric_limits<float>::lowest();

            for (int py = firstRow; py < lastRow; ++py) {
                if (nonFinite.load(std::memory_order_acquire)) return;
                const auto rowState = prepBasicTone.active ? prepBasicTone.prepareRow(py) : BasicToneV3Prepared::RowState{};
                RGB* row = image.pixels.data() + static_cast<size_t>(py) * static_cast<size_t>(width);
                for (int x0 = 0; x0 < width; x0 += static_cast<int>(kBlock)) {
                    const int count = std::min(static_cast<int>(kBlock), width - x0);
                    for (int i = 0; i < count; ++i) {
                        RGB p = pass.applyMatrix ? ColorConverter::applyMatrix(row[x0 + i], pass.toSrgb) : row[x0 + i];
                        p.r *= pass.exposureWB.r;
                        p.g *= pass.exposureWB.g;
                        p.b *= pass.exposureWB.b;
                        if (prepCal.active) {
                            p = applyCameraCalibrationPixel(p, prepCal);
                        }
                        if (prepBasicTone.active) {
                            p = prepBasicTone.applyPixel(p, x0 + i, rowState);
                        }
                        chunkBuf[static_cast<size_t>(i)] = p;
                    }
                    prepLook.applyCpuChunk(
                        chunkBuf.data(),
                        chunkBuf.data(),
                        static_cast<size_t>(count),
                        workBuf.data(),
                        baseBuf.data(),
                        prepLook.diagnosticBlocks ? &localDiag : nullptr,
                        nonFinite);
                    if (nonFinite.load(std::memory_order_acquire)) return;
                    if (tile && dehaze != 0.0f) {
                        applyDehazeRowWithAnalysis(
                            chunkBuf.data(), count, x0, py, width, height, dehaze, *pass.dehaze, pass.roiMap);
                    }
                    if (runPostLookNow && prepPostLook.anyActive) {
                        prepPostLook.applyChunk(chunkBuf.data(), static_cast<size_t>(count));
                    }
                    std::memcpy(row + x0, chunkBuf.data(), static_cast<size_t>(count) * sizeof(RGB));
                }
            }

            if (prepLook.diagnosticBlocks) {
                std::lock_guard<std::mutex> lock(diagMutex);
                diagnostics.min_linear = std::min(diagnostics.min_linear, localDiag.min_linear);
                diagnostics.max_linear = std::max(diagnostics.max_linear, localDiag.max_linear);
                diagnostics.negative_pixels += localDiag.negative_pixels;
                diagnostics.over_pixels += localDiag.over_pixels;
            }
        });
        if (nonFinite.load(std::memory_order_acquire)) return RenderStatus::ProcessingError;
        if (prepLook.diagnosticBlocks) logFLog2Diagnostics(diagnostics);
        checkProcessingCancellation();

        if (!dehazeZeroOrTile) {
            DehazeAnalysis localDehaze;
            const DehazeAnalysis* activeDehaze = nullptr;
            if (guide) {
                *pass.dehaze = buildDehazeAnalysis(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion);
                activeDehaze = pass.dehaze;
            } else {
                activeDehaze = &resolveDehazeAnalysis(
                    image, pass.dehaze, pass.analysisWidth, pass.analysisHeight, params.processingVersion, localDehaze);
            }
            if (guide && !guideNeedsPostLook) return RenderStatus::Ok;
            if (prepPostLook.anyActive) {
                parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
                    constexpr size_t kBlock = 4096;
                    for (int py = firstRow; py < lastRow; ++py) {
                        RGB* row = image.pixels.data() + static_cast<size_t>(py) * static_cast<size_t>(width);
                        for (int x0 = 0; x0 < width; x0 += static_cast<int>(kBlock)) {
                            const int count = std::min(static_cast<int>(kBlock), width - x0);
                            applyDehazeRowWithAnalysis(
                                row + x0, count, x0, py, width, height, dehaze, *activeDehaze, {});
                            prepPostLook.applyChunk(row + x0, static_cast<size_t>(count));
                        }
                    }
                });
            } else {
                applyDehazeWithAnalysis(image, dehaze, *activeDehaze, {});
            }
        }
        if (guide && !guideNeedsPostLook) return RenderStatus::Ok;
        if (pass.stopBeforeHsl) return RenderStatus::Ok;
    } else {
        if (prepBasicTone.active && fullPixelGrid && !hasPreLook) {
            const int width = image.width;
            parallelRowRanges(image.height, width, [&](int firstRow, int lastRow) {
                for (int py = firstRow; py < lastRow; ++py) {
                    const auto rowState = prepBasicTone.prepareRow(py);
                    RGB* row = image.pixels.data() + static_cast<size_t>(py) * static_cast<size_t>(width);
                    for (int px = 0; px < width; ++px) {
                        RGB p = pass.applyMatrix ? ColorConverter::applyMatrix(row[px], pass.toSrgb) : row[px];
                        p.r *= pass.exposureWB.r;
                        p.g *= pass.exposureWB.g;
                        p.b *= pass.exposureWB.b;
                        if (prepCal.active) {
                            p = applyCameraCalibrationPixel(p, prepCal);
                        }
                        row[px] = prepBasicTone.applyPixel(p, px, rowState);
                    }
                }
            });
        } else {
            parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i) {
                    RGB p = pass.applyMatrix ? ColorConverter::applyMatrix(image.pixels[i], pass.toSrgb) : image.pixels[i];
                    p.r *= pass.exposureWB.r;
                    p.g *= pass.exposureWB.g;
                    p.b *= pass.exposureWB.b;
                    if (!hasPreLook && prepCal.active) {
                        p = applyCameraCalibrationPixel(p, prepCal);
                    }
                    image.pixels[i] = p;
                }
            });
            if (spotHealActive) {
                if (guide && pass.resolvedSpotHealOut != nullptr) {
                    resolveSpotHealSources(image, params.spotHeal, SubRectMap{}, *pass.resolvedSpotHealOut);
                    if (!basicToneActive && !guideNeedsLook &&
                        !params.localMasks.needsGuide() && pass.localMaskAnchorsOut == nullptr) {
                        return RenderStatus::Ok;
                    }
                    applySpotHeal(image, params.spotHeal, SubRectMap{}, pass.resolvedSpotHealOut, nullptr,
                        usesSceneGamutCompression(params.processingVersion));
                } else {
                    applySpotHeal(image, params.spotHeal, guide ? SubRectMap{} : pass.roiMap,
                        pass.resolvedSpotHeal, tile ? pass.spotHealAuxPatches : nullptr,
                        usesSceneGamutCompression(params.processingVersion));
                }
            }
            if (deferBasicTone && !fieldAfterCalibration) {
                ownField = buildBasicToneV3Field(image, pass.analysisWidth, pass.analysisHeight);
                basicField = &ownField;
            }
            if (hasPreLook && prepCal.active) {
                parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
                    for (size_t i = first; i < last; ++i) {
                        image.pixels[i] = applyCameraCalibrationPixel(image.pixels[i], prepCal);
                    }
                });
            }
            if (deferBasicTone && fieldAfterCalibration) {
                ownField = buildBasicToneV3Field(image, pass.analysisWidth, pass.analysisHeight);
                basicField = &ownField;
            }
            if (applyBasicToneInChain && basicField && !basicField->empty()) {
                applyBasicToneV3WithField(image, pass.basicTone, *basicField, guide ? SubRectMap{} : pass.roiMap);
            }
        }
        if (basicToneActive) {
            params.highlights = params.shadows = 0.0f;
        }
        if (guide && !guideNeedsLook && !params.localMasks.active()) return RenderStatus::Ok;
        const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
            ? RAWLAB_ANALOG_PURPOSE_PREVIEW
            : RAWLAB_ANALOG_PURPOSE_EXPORT;
        // Scheme A physical order: RAW Exposure/WB + SpotHeal + Calibration/BasicToneV3 -> Hook 1 Optical Diffusion -> Defringe -> LocalMasks -> Hook 2 Film Emulsion.
        const int analogFullW = tile ? pass.roiMap.fullWidth : (pass.analysisWidth > 0 ? pass.analysisWidth : image.width);
        const int analogFullH = tile ? pass.roiMap.fullHeight : (pass.analysisHeight > 0 ? pass.analysisHeight : image.height);
        if (params.analog.diffusionEnabled) {
            const RenderStatus diffStatus = runAnalogDiffusionCpu(
                image, params.analog,
                analogFullW,
                analogFullH,
                guide ? SubRectMap{} : pass.roiMap,
                params.exifFocal35mm, pass.displayInput, analogPurpose);
            if (diffStatus != RenderStatus::Ok) return diffStatus;
            checkProcessingCancellation();
        }
        if (params.defringe.active()) {
            applyDefringe(image, params.defringe);
        }
        if (params.localMasks.active()) {
            const LocalMaskPreparedAnchors* anchors = pass.localMaskAnchors;
            if (guide && pass.localMaskAnchorsOut != nullptr) {
                *pass.localMaskAnchorsOut = prepareLocalMaskAnchors(image, params.localMasks);
                anchors = pass.localMaskAnchorsOut;
            }
            if (!guide || guideNeedsLook) {
                applyLocalMasks(
                    image,
                    params.localMasks,
                    guide ? SubRectMap{} : pass.roiMap,
                    anchors,
                    usesSceneGamutCompression(params.processingVersion));
            }
        }
        if (guide && !guideNeedsLook) return RenderStatus::Ok;

        RenderStatus status = RenderStatus::Ok;
        if (params.analog.filmEnabled) {
            status = runAnalogFilmCpu(
                image, params.analog,
                analogFullW,
                analogFullH,
                guide ? SubRectMap{} : pass.roiMap,
                pass.displayInput, analogPurpose, /*seed=*/0u);
            if (status == RenderStatus::Ok && targetGamut != TargetGamut::sRGB) {
                const auto& toTarget = srgbToTargetMatrix(targetGamut);
                parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
                    for (size_t i = first; i < last; ++i) {
                        RGB& p = image.pixels[i];
                        const RGB lin(decodeSrgbWorkingTrc(p.r), decodeSrgbWorkingTrc(p.g), decodeSrgbWorkingTrc(p.b));
                        const RGB mapped = preEncodeGamutMap(applyGamutMat3(lin, toTarget), targetGamut);
                        p = RGB(encodeSrgbWorkingTrc(mapped.r), encodeSrgbWorkingTrc(mapped.g), encodeSrgbWorkingTrc(mapped.b));
                    }
                });
            }
        } else {
            status = applyPhotoLook(image, params.lut, params.dcp, params.lutStrength,
                pass.displayInput, pass.lookConfig, sceneGamutCompress, targetGamut);
        }
        if (status != RenderStatus::Ok) return status;
        checkProcessingCancellation();
        const PreparedPostLook prepPostLook(params, params.toneControls, params.hsl, params.colorGrading,
            params.channelCurves, pass.basicV3, !pass.stopBeforeHsl);
        if (dehaze != 0.0f && fullPixelGrid) {
            DehazeAnalysis localDehaze;
            const DehazeAnalysis* activeDehaze = nullptr;
            SubRectMap dehazeRoi{};
            if (guide) {
                *pass.dehaze = buildDehazeAnalysis(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion);
                activeDehaze = pass.dehaze;
            } else if (tile) {
                activeDehaze = pass.dehaze;
                dehazeRoi = pass.roiMap;
            } else {
                activeDehaze = &resolveDehazeAnalysis(
                    image, pass.dehaze, pass.analysisWidth, pass.analysisHeight, params.processingVersion, localDehaze);
            }
            if (guide && !guideNeedsPostLook) return RenderStatus::Ok;
            if (prepPostLook.anyActive) {
                const int width = image.width;
                const int height = image.height;
                parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
                    constexpr size_t kBlock = 4096;
                    for (int py = firstRow; py < lastRow; ++py) {
                        RGB* row = image.pixels.data() + static_cast<size_t>(py) * static_cast<size_t>(width);
                        for (int x0 = 0; x0 < width; x0 += static_cast<int>(kBlock)) {
                            const int count = std::min(static_cast<int>(kBlock), width - x0);
                            applyDehazeRowWithAnalysis(
                                row + x0, count, x0, py, width, height, dehaze, *activeDehaze, dehazeRoi);
                            prepPostLook.applyChunk(row + x0, static_cast<size_t>(count));
                        }
                    }
                });
            } else {
                applyDehazeWithAnalysis(image, dehaze, *activeDehaze, dehazeRoi);
            }
        } else {
            if (dehaze != 0.0f) {
                if (guide) {
                    *pass.dehaze = buildDehazeAnalysis(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion);
                    if (guideNeedsPostLook) applyDehazeWithAnalysis(image, dehaze, *pass.dehaze, {});
                } else if (tile) {
                    applyDehazeWithAnalysis(image, dehaze, *pass.dehaze, pass.roiMap);
                } else {
                    applyDehaze(image, dehaze, pass.dehaze, pass.analysisWidth, pass.analysisHeight, params.processingVersion);
                }
            }
            if (guide && !guideNeedsPostLook) return RenderStatus::Ok;
            applyPostLookStages(image, params, params.toneControls, params.hsl, params.colorGrading,
                params.channelCurves, pass.basicV3, !pass.stopBeforeHsl);
        }
        if (guide && !guideNeedsPostLook) return RenderStatus::Ok;
        if (pass.stopBeforeHsl) return RenderStatus::Ok;
    }

    if (!guide) {
        const bool allowUnboundedChroma = sceneGamutCompress || (targetGamut != TargetGamut::sRGB);
        const auto chromaResult = applyChromaDenoiseWorking(
            image, params.chromaDenoise, nullptr, GpuMode::Off, params.exportColorSpace, allowUnboundedChroma);
        checkProcessingCancellation();
        if (chromaResult != ErrorCode::Success) return mapErrorCode(chromaResult);
    }
    // 纹理半径按整图对角线换算：整图用当前尺寸，瓦片按 roiMap 折算到整图，引导图用画布尺寸。
    int textureWidth = image.width;
    int textureHeight = image.height;
    if (tile) {
        textureWidth = std::max(1, static_cast<int>(std::lround(
            pass.roiMap.fullWidth * double(image.width) / std::max(1.0, pass.roiMap.sourceSpanX))));
        textureHeight = std::max(1, static_cast<int>(std::lround(
            pass.roiMap.fullHeight * double(image.height) / std::max(1.0, pass.roiMap.sourceSpanY))));
    } else if (guide) {
        textureWidth = pass.analysisWidth;
        textureHeight = pass.analysisHeight;
    }
    const DetailGuideFields guideFields{pass.clarity, pass.filmOptics};
    if (guide || !fullPixelGrid) {
        applyDetailAdjustments(image, params.noiseReduction, params.sharpening, clarity,
            pass.analysisWidth, pass.analysisHeight, params.processingVersion,
            tile && clarity != 0.0f ? pass.clarity : nullptr, pass.roiMap,
            params.atmosphere.texture, params.sharpenV2, textureWidth, textureHeight,
            params.filmOptics, tile && filmOptics ? pass.filmOptics : nullptr,
            guide ? &guideFields : nullptr);
        if (guide) return RenderStatus::Ok;
        checkProcessingCancellation();
        applyPhotoEffectsROI(image, params.effects, pass.roiMap, usesSceneGamutCompression(params.processingVersion));
        return RenderStatus::Ok;
    }

    if (params.noiseReduction > 0.0f) {
        applyNoiseReduction(image, params.noiseReduction);
    }
    ClarityField localClarity;
    const ClarityField* activeClarity = nullptr;
    if (clarity != 0.0f) {
        if (tile && pass.clarity && !pass.clarity->empty() && pass.roiMap.active()) {
            activeClarity = pass.clarity;
        } else {
            activeClarity = &resolveClarityField(
                image, pass.clarity, pass.analysisWidth, pass.analysisHeight, params.processingVersion, localClarity);
        }
    }
    const bool unbounded = usesSceneGamutCompression(params.processingVersion);
    if (filmOptics) {
        applyFusedSpatialTail(image, clarity, activeClarity, params.atmosphere.texture,
            textureWidth, textureHeight, 0.0f, {}, {}, pass.roiMap, unbounded);
        if (tile && pass.filmOptics && !pass.filmOptics->empty() && pass.roiMap.active()) {
            applyFilmOpticsWithField(image, *pass.filmOptics, params.filmOptics, pass.roiMap, unbounded);
        } else {
            applyFilmOptics(image, params.filmOptics, unbounded);
        }
        applyFusedSpatialTail(image, 0.0f, nullptr, 0.0f, 0, 0,
            params.sharpening, params.sharpenV2, params.effects, pass.roiMap, unbounded);
    } else {
        applyFusedSpatialTail(image, clarity, activeClarity, params.atmosphere.texture,
            textureWidth, textureHeight, params.sharpening, params.sharpenV2, params.effects, pass.roiMap, unbounded);
    }
    checkProcessingCancellation();
    return RenderStatus::Ok;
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

RenderStatus applyPhotoLook(
    ImageData& image,
    const std::shared_ptr<LUT3D>& lut,
    const std::shared_ptr<const DcpLook>& dcp,
    float strength,
    bool displayInput,
    const GpuConfig& config,
    bool sceneGamutCompress,
    TargetGamut targetGamut
) {
    PreparedPhotoLook prep;
    const RenderStatus prepStatus = PreparedPhotoLook::create(
        lut, dcp, strength, displayInput, config, prep, sceneGamutCompress, targetGamut);
    if (prepStatus != RenderStatus::Ok) return prepStatus;

    if (!prep.gpuLookTransaction) {
        checkProcessingCancellation();
        std::atomic<bool> nonFinite{false};
        GammaConverter::FLog2Diagnostics diagnostics;
        diagnostics.min_linear = std::numeric_limits<float>::max();
        diagnostics.max_linear = std::numeric_limits<float>::lowest();
        std::mutex diagMutex;

        parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
            constexpr size_t kBlock = 4096;
            std::vector<RGB> workBuf;
            std::vector<RGB> baseBuf;
            if (lut || dcp) {
                workBuf.resize(kBlock);
                baseBuf.resize(kBlock);
            }
            GammaConverter::FLog2Diagnostics localDiag;
            localDiag.min_linear = std::numeric_limits<float>::max();
            localDiag.max_linear = std::numeric_limits<float>::lowest();

            for (size_t begin = first; begin < last; begin += kBlock) {
                if (nonFinite.load(std::memory_order_acquire)) return;
                const size_t count = std::min(kBlock, last - begin);
                RGB* chunk = image.pixels.data() + begin;
                prep.applyCpuChunk(
                    chunk,
                    chunk,
                    count,
                    workBuf.data(),
                    baseBuf.data(),
                    prep.diagnosticBlocks ? &localDiag : nullptr,
                    nonFinite);
            }
            if (prep.diagnosticBlocks) {
                std::lock_guard<std::mutex> lock(diagMutex);
                diagnostics.min_linear = std::min(diagnostics.min_linear, localDiag.min_linear);
                diagnostics.max_linear = std::max(diagnostics.max_linear, localDiag.max_linear);
                diagnostics.negative_pixels += localDiag.negative_pixels;
                diagnostics.over_pixels += localDiag.over_pixels;
            }
        });
        if (nonFinite.load(std::memory_order_acquire)) return RenderStatus::ProcessingError;
        if (prep.diagnosticBlocks) logFLog2Diagnostics(diagnostics);
        return RenderStatus::Ok;
    }

    const bool srgbLookInput = prep.srgbLookInput;
    const auto& contract = prep.contract;
    const bool diagnosticBlocks = prep.diagnosticBlocks;
    const auto toTarget = srgbToTargetMatrix(targetGamut);
    GammaConverter::FLog2Diagnostics diagnostics;
    diagnostics.min_linear = std::numeric_limits<float>::max();
    diagnostics.max_linear = std::numeric_limits<float>::lowest();

    auto convertWorkingSrgbToTarget = [&](ImageData& buf) {
        if (targetGamut == TargetGamut::sRGB) return;
        parallelPixelRanges(buf.pixels.size(), [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) {
                RGB& p = buf.pixels[i];
                const RGB lin(decodeSrgbWorkingTrc(p.r), decodeSrgbWorkingTrc(p.g), decodeSrgbWorkingTrc(p.b));
                const RGB mapped = preEncodeGamutMap(applyGamutMat3(lin, toTarget), targetGamut);
                p = RGB(encodeSrgbWorkingTrc(mapped.r), encodeSrgbWorkingTrc(mapped.g), encodeSrgbWorkingTrc(mapped.b));
            }
        });
    };

    auto render = [&](ImageData& working) {
        checkProcessingCancellation();
        auto encodeInPlace = [&](std::vector<RGB>& pixels, TargetGamut encGamut) {
            const auto& encMat = srgbToTargetMatrix(encGamut);
            parallelPixelRanges(pixels.size(), [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i) {
                    auto& p = pixels[i];
                    if (displayInput) {
                        const RGB tgt = (encGamut == TargetGamut::sRGB) ? p : applyGamutMat3(p, encMat);
                        p = RGB(
                            GammaConverter::applySRGBGamma(tgt.r),
                            GammaConverter::applySRGBGamma(tgt.g),
                            GammaConverter::applySRGBGamma(tgt.b));
                    } else {
                        p = (encGamut == TargetGamut::sRGB)
                            ? neutralDisplayRgb(p, sceneGamutCompress)
                            : neutralDisplayFromLinearSrgb(p, sceneGamutCompress, encGamut);
                    }
                }
            });
        };
        ImageData base;
        if (srgbLookInput) {
            if (targetGamut == TargetGamut::sRGB) {
                // sRGB 输入 LUT 直接编码工作像素，编码后再取混合基准，省一次整幅回拷。
                encodeInPlace(working.pixels, TargetGamut::sRGB);
                base = working;
            } else {
                base = working;
                encodeInPlace(base.pixels, targetGamut);
                encodeInPlace(working.pixels, TargetGamut::sRGB);
            }
        } else {
            base = working;
            encodeInPlace(base.pixels, targetGamut);
        }
        if (dcp) {
            parallelPixelRanges(working.pixels.size(), [&](size_t first, size_t last) {
                for (size_t i = first; i < last; ++i) {
                    working.pixels[i] = dcp->apply(working.pixels[i], targetGamut);
                }
            });
        } else if (contract) {
            std::atomic<bool> nonFinite{false};
            parallelPixelRanges(working.pixels.size(), [&](size_t first, size_t last) {
                if (nonFinite.load(std::memory_order_acquire)) return;
                for (size_t i = first; i < last; ++i) {
                    auto& pixel = working.pixels[i];
                    pixel = contract->apply(pixel);
                    if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) || !std::isfinite(pixel.b)) {
                        nonFinite.store(true, std::memory_order_release);
                        return;
                    }
                }
            });
            if (nonFinite.load(std::memory_order_acquire)) return RenderStatus::ProcessingError;
        } else {
            if (!srgbLookInput) {
                if (lut->inputTransfer() == LUTTransfer::FLog2) {
                    ColorConverter().convertImage(working, ColorSpace::sRGB, ColorSpace::FujiFilm_FGamut);
                    applyFLog2Encoding(working, false, diagnosticBlocks ? &diagnostics : nullptr);
                } else {
                    encodePhotoLUTInput(working, lut->inputTransfer());
                }
            }
            const auto result = applyLUTWithConfig(lut, working, config);
            checkProcessingCancellation();
            if (result != ErrorCode::Success) return mapErrorCode(result);
            if (lut->outputTransfer() != LUTTransfer::Display) {
                renderPhotoLUTOutput(working, lut->outputTransfer(), sceneGamutCompress, targetGamut);
            } else {
                convertWorkingSrgbToTarget(working);
            }
        }
        parallelPixelRanges(working.pixels.size(), [&](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) {
                working.pixels[i] = lerpRGB(base.pixels[i], working.pixels[i], strength);
            }
        });
        return RenderStatus::Ok;
    };
    return render(image);
}

RenderStatus ensureLinear(
    ImageData& image,
    ColorSpace space,
    bool* isLinear
) {
    if (!isLinear || *isLinear) {
        return RenderStatus::Ok;
    }

    if (space != ColorSpace::sRGB) {
        return RenderStatus::Unsupported;
    }

    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        RGB* ptr = image.pixels.data() + first;
        photo_color_hwy::applySrgbDecode(ptr, ptr, last - first);
    });

    *isLinear = true;
    return RenderStatus::Ok;
}

RenderStatus loadLUT(
    const char* lutPath,
    std::shared_ptr<LUT3D>* outLut
) {
    if (!outLut || lutPath == nullptr || lutPath[0] == '\0') {
        return RenderStatus::InvalidArgument;
    }

    auto lut = LUTParser::loadLUTCached(lutPath);
    if (!lut) {
        return RenderStatus::Unsupported;
    }

    *outLut = lut;
    return RenderStatus::Ok;
}

} // namespace sony2fuji
