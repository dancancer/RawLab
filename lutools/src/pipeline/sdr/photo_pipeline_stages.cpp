#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/photo_pipeline_stages_internal.h"

#include "domain/recipe/analog_internal.h"
#include "domain/effects/chroma_denoise.h"
#include "base/parallel_pixels.h"
#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_texture_v5.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/color/photo_calibration.h"
#include "backends/cpu_hwy/photo_color_hwy.h"
#include "domain/effects/photo_defringe.h"
#include "domain/effects/photo_effects.h"
#include "domain/effects/photo_film_optics.h"
#include "base/processing_cancellation.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

namespace sony2fuji {
namespace {

using pipeline_stages_detail::PreparedPhotoLook;
using pipeline_stages_detail::PreparedPostLook;
using pipeline_stages_detail::applyFusedSpatialTail;
using pipeline_stages_detail::applyNoiseReduction;
using pipeline_stages_detail::lerpRGB;
using pipeline_stages_detail::logFLog2Diagnostics;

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

void applyPostLookWithMasksV5(
    ImageData& image, const RenderParams& params, const CpuStagePass& pass,
    const SubRectMap& maskRoi, bool guide, bool maskContrastV5, TargetGamut targetGamut,
    const PreparedPostLook& prepPostLook, const LocalMaskSavedWeights* savedWeights
) {
    if (!maskContrastV5) {
        if (prepPostLook.anyActive) {
            parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
                prepPostLook.applyChunk(image.pixels.data() + first, last - first);
            });
        }
        return;
    }
    if (prepPostLook.hasPreContrastOps()) {
        parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
            prepPostLook.applyPreContrastChunk(image.pixels.data() + first, last - first);
        });
    }
    const LocalMaskPreparedAnchors* anchors = (guide && pass.localMaskAnchorsOut) ? pass.localMaskAnchorsOut : pass.localMaskAnchors;
    applyLocalMasksPostLookContrastV5(image, params.localMasks, targetGamut, maskRoi, anchors, savedWeights);
    if (prepPostLook.hasPostContrastOps()) {
        parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
            prepPostLook.applyPostContrastChunk(image.pixels.data() + first, last - first);
        });
    }
}

void applyPostLookDehazeV5MasksAndStage(
    ImageData& image, RenderParams& params, const CpuStagePass& pass,
    const DehazeAnalysis& activeDehaze, const SubRectMap& dehazeRoi,
    bool guide, float dehaze, bool maskDehazeV5, bool maskContrastV5, TargetGamut targetGamut,
    const PreparedPostLook& prepPostLook, const LocalMaskSavedWeights* savedWeights
) {
    if (dehaze != 0.0f && !maskDehazeV5 && !maskContrastV5 && prepPostLook.anyActive) {
        const int width = image.width, height = image.height;
        parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
            constexpr size_t kBlock = 4096;
            for (int py = firstRow; py < lastRow; ++py) {
                RGB* row = image.pixels.data() + static_cast<size_t>(py) * static_cast<size_t>(width);
                for (int x0 = 0; x0 < width; x0 += static_cast<int>(kBlock)) {
                    const int count = std::min(static_cast<int>(kBlock), width - x0);
                    applyDehazeRowWithAnalysis(row + x0, count, x0, py, width, height, dehaze, activeDehaze, dehazeRoi);
                    prepPostLook.applyChunk(row + x0, static_cast<size_t>(count));
                }
            }
        });
        return;
    }
    if (dehaze != 0.0f) applyDehazeWithAnalysis(image, dehaze, activeDehaze, dehazeRoi);
    if (maskDehazeV5) {
        const LocalMaskPreparedAnchors* anchors = (guide && pass.localMaskAnchorsOut) ? pass.localMaskAnchorsOut : pass.localMaskAnchors;
        applyLocalMasksPostLookDehazeV5(image, params.localMasks, activeDehaze, dehazeRoi, anchors, savedWeights);
    }
    applyPostLookWithMasksV5(image, params, pass, dehazeRoi, guide, maskContrastV5, targetGamut, prepPostLook, savedWeights);
}

}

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

namespace {

void applyBasicV5TextureTailCpu(
    ImageData& image, const RenderParams& params, const CpuStagePass& pass,
    TargetGamut targetGamut, bool guide, bool tile, bool fullPixelGrid,
    float clarity, const ClarityField* activeClarity, bool maskClarityV5, bool maskTextureV5,
    bool filmOptics, const LocalMaskSavedWeights* savedWeightsPtr,
    const DetailGuideFields& guideFields
) {
    const bool unbounded = usesSceneGamutCompression(params.processingVersion);
    const LocalMaskPreparedAnchors* anchors = guide ? pass.localMaskAnchorsOut : pass.localMaskAnchors;
    const SubRectMap maskRoi = guide ? SubRectMap{} : pass.roiMap;
    if (guide || !fullPixelGrid) {
        if (params.noiseReduction > 0.0f && !guide) pipeline_stages_detail::applyNoiseReduction(image, params.noiseReduction);
        if (guide) {
            if (clarity != 0.0f) {
                *pass.clarity = buildClarityField(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion, targetGamut);
                if (maskClarityV5 || filmOptics) applyClarityWithField(image, clarity, *pass.clarity);
                if (maskClarityV5 && pass.maskClarity) {
                    *pass.maskClarity = buildClarityField(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion, targetGamut);
                    if (filmOptics) applyLocalMasksPostLookClarityV5(image, params.localMasks, *pass.maskClarity, {}, anchors, savedWeightsPtr);
                }
            } else if (maskClarityV5) {
                *pass.clarity = buildClarityField(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion, targetGamut);
                if (filmOptics) applyLocalMasksPostLookClarityV5(image, params.localMasks, *pass.clarity, {}, anchors, savedWeightsPtr);
            }
            if (!filmOptics) return;
        } else if (tile) {
            if (clarity != 0.0f && pass.clarity && !pass.clarity->empty()) applyClarityWithField(image, clarity, *pass.clarity, pass.roiMap);
            if (maskClarityV5) {
                const ClarityField* mc = (clarity != 0.0f) ? pass.maskClarity : pass.clarity;
                if (mc && !mc->empty()) applyLocalMasksPostLookClarityV5(image, params.localMasks, *mc, pass.roiMap, anchors, savedWeightsPtr);
            }
        } else {
            if (clarity != 0.0f) applyClarity(image, clarity, pass.analysisWidth, pass.analysisHeight, params.processingVersion, targetGamut);
            if (maskClarityV5) {
                const auto mc = buildClarityField(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion, targetGamut);
                applyLocalMasksPostLookClarityV5(image, params.localMasks, mc, pass.roiMap, anchors, savedWeightsPtr);
            }
        }
        if (params.atmosphere.texture != 0.0f) {
            applyTextureV5(image, params.atmosphere.texture, pass.analysisWidth, pass.analysisHeight, pass.roiMap, targetGamut, nullptr);
        }
        if (maskTextureV5) {
            applyLocalMasksPostLookTextureV5(image, params.localMasks, pass.analysisWidth, pass.analysisHeight, targetGamut,
                maskRoi, anchors, savedWeightsPtr, nullptr);
        }
        applyDetailAdjustments(image, 0.0f, params.sharpening, 0.0f, pass.analysisWidth, pass.analysisHeight, params.processingVersion,
            nullptr, pass.roiMap, 0.0f, params.sharpenV2, 0, 0, params.filmOptics, tile && filmOptics ? pass.filmOptics : nullptr, guide ? &guideFields : nullptr);
        return;
    }
    if (clarity != 0.0f && activeClarity) applyClarityWithField(image, clarity, *activeClarity, pass.roiMap);
    if (maskClarityV5) {
        ClarityField localMaskClarity;
        const ClarityField* mc = nullptr;
        if (tile) {
            mc = (clarity != 0.0f) ? pass.maskClarity : pass.clarity;
        } else if (clarity == 0.0f && activeClarity) {
            mc = activeClarity;
        } else {
            mc = &resolveClarityField(image, (clarity == 0.0f) ? pass.clarity : pass.maskClarity,
                pass.analysisWidth, pass.analysisHeight, params.processingVersion, localMaskClarity, targetGamut);
        }
        if (mc && !mc->empty()) applyLocalMasksPostLookClarityV5(image, params.localMasks, *mc, pass.roiMap, anchors, savedWeightsPtr);
    }
    if (params.atmosphere.texture != 0.0f) {
        applyTextureV5(image, params.atmosphere.texture, pass.analysisWidth, pass.analysisHeight, pass.roiMap, targetGamut, tile ? nullptr : pass.textureV5);
    }
    if (maskTextureV5) {
        applyLocalMasksPostLookTextureV5(image, params.localMasks, pass.analysisWidth, pass.analysisHeight, targetGamut,
            pass.roiMap, anchors, savedWeightsPtr, (params.atmosphere.texture == 0.0f && !tile) ? pass.textureV5 : nullptr);
    }
    if (filmOptics) {
        if (tile && pass.filmOptics && !pass.filmOptics->empty() && pass.roiMap.active()) {
            applyFilmOpticsWithField(image, *pass.filmOptics, params.filmOptics, pass.roiMap, unbounded);
        } else {
            applyFilmOptics(image, params.filmOptics, unbounded);
        }
    }
    applyFusedSpatialTail(image, 0.0f, nullptr, 0.0f, 0, 0, params.sharpening, params.sharpenV2, params.effects, pass.roiMap, unbounded);
}

inline RGB applyStage2ExposureWb(const RGB& px, const CpuStagePass& pass) noexcept {
    RGB p = pass.applyMatrix ? ColorConverter::applyMatrix(px, pass.toSrgb) : px;
    if (pass.displayV5ExpWb.active) return applyDisplayV5ExposureWb(p, pass.displayV5ExpWb);
    return RGB(p.r * pass.exposureWB.r, p.g * pass.exposureWB.g, p.b * pass.exposureWB.b);
}

inline void applyStage2PreLookChunk(
    const RGB* src, RGB* dst, int count, int x0, const CpuStagePass& pass,
    const PreparedCameraCalibration& prepCal, const BasicToneV3Prepared& prepBasicTone,
    const BasicToneV3Prepared::RowState& rowState, bool fastToneSpan
) noexcept {
    if (pass.displayV5ExpWb.active && !pass.applyMatrix) {
        const auto& c = displayV5CurveData();
        photo_color_hwy::applyDisplayV5ExposureWb(
            src, dst, static_cast<size_t>(count), pass.displayV5ExpWb.proPhotoMatrix.data(),
            c.unESqrtLut.data(), c.reESqrtLut.data(), c.invXiMaxF);
        if (!prepCal.active && (!prepBasicTone.active || fastToneSpan)) return;
        for (int i = 0; i < count; ++i) {
            RGB p = dst[i];
            if (prepCal.active) p = applyCameraCalibrationPixel(p, prepCal);
            if (prepBasicTone.active && !fastToneSpan) p = prepBasicTone.applyPixel(p, x0 + i, rowState);
            dst[i] = p;
        }
        return;
    }
    for (int i = 0; i < count; ++i) {
        RGB p = applyStage2ExposureWb(src[i], pass);
        if (prepCal.active) p = applyCameraCalibrationPixel(p, prepCal);
        if (prepBasicTone.active && !fastToneSpan) p = prepBasicTone.applyPixel(p, x0 + i, rowState);
        dst[i] = p;
    }
}

} // namespace

RenderStatus runCpuStageChain(ImageData& image, RenderParams& params, const CpuStagePass& pass) {
    using Kind = CpuStagePass::Kind;
    const bool guide = pass.kind == Kind::RoiGuide;
    const bool tile = pass.kind == Kind::RoiTile;
    const float dehaze = params.atmosphere.dehaze;
    const float clarity = params.atmosphere.clarity;
    const bool maskDehazeV5 = localMasksNeedBasicV5Dehaze(params.processingVersion, params.localMasks);
    const bool maskContrastV5 = localMasksNeedBasicV5Contrast(params.processingVersion, params.localMasks);
    const bool maskClarityV5 = localMasksNeedBasicV5Clarity(params.processingVersion, params.localMasks);
    const bool savePreLookWeights = localMasksPostLookV5ReadsColor(params.processingVersion, params.localMasks, pass.displayInput);
    const bool anyDehaze = (dehaze != 0.0f) || maskDehazeV5, anyClarity = (clarity != 0.0f) || maskClarityV5, filmOptics = params.filmOptics.active();
    const bool guideNeedsLook = anyDehaze || anyClarity || filmOptics, guideNeedsPostLook = anyClarity || filmOptics;

    const bool spotHealActive = params.spotHeal.active();
    const bool hasPreLook = params.hasPreLookLinearStages();
    const bool preLookDefersBasicTone = spotHealActive;
    const bool basicToneActive = pass.basicV3 && pass.basicTone.active();
    const bool needBasicField = basicToneActive || localMasksNeedBasicV5Field(params.processingVersion, params.localMasks);
    const float basicFieldEps = basicToneFieldVarianceEps(params.processingVersion);
    const bool rawDisplayTone = !pass.displayInput;
    const bool unrollBasicField = basicToneV5UnrollsDisplayShoulder(params.processingVersion, rawDisplayTone);
    const bool fieldAfterCalibration = params.inputType == RenderInputType::DisplayBuffer;
    const bool fieldAfterExposure = fieldAfterCalibration || pass.displayV5ExpWb.active;
    BasicToneV3Field chainField;
    const BasicToneV3Field* basicField = pass.basicField;
    const bool buildField = needBasicField && (guide || !basicField || basicField->empty());
    BasicToneV3Field& ownField = (guide && pass.basicFieldOut != nullptr) ? *pass.basicFieldOut : chainField;
    if (buildField && !fieldAfterExposure && !preLookDefersBasicTone) {
        static const ColorConverter::Matrix3x3 identity{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        ownField = buildBasicToneV3Field(image, pass.applyMatrix ? pass.toSrgb : identity, pass.exposureWB,
            pass.analysisWidth, pass.analysisHeight, basicFieldEps, unrollBasicField);
        basicField = &ownField;
    }

    const PreparedCameraCalibration prepCal = prepareCameraCalibration(params.calibration);
    const bool applyBasicToneInChain = basicToneActive && (!guide || guideNeedsLook || params.localMasks.active());
    const bool deferBasicTone = buildField && (fieldAfterExposure || preLookDefersBasicTone);
    const BasicToneV3Prepared prepBasicTone = (applyBasicToneInChain && !deferBasicTone)
        ? BasicToneV3Prepared::make(image.width, image.height, pass.basicTone, basicField,
                                    guide ? SubRectMap{} : pass.roiMap, params.processingVersion, rawDisplayTone)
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
    LocalMaskSavedWeights savedMaskWeights;
    const LocalMaskSavedWeights* savedWeightsPtr = nullptr;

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
                    const bool fastToneSpan = prepBasicTone.usesFastRawHighlightSpan();
                    applyStage2PreLookChunk(row + x0, chunkBuf.data(), count, x0, pass, prepCal, prepBasicTone, rowState, fastToneSpan);
                    if (fastToneSpan) prepBasicTone.applyRowSpan(chunkBuf.data(), count, x0, rowState);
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
                *pass.dehaze = buildDehazeAnalysis(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion, targetGamut);
                activeDehaze = pass.dehaze;
            } else {
                activeDehaze = &resolveDehazeAnalysis(
                    image, pass.dehaze, pass.analysisWidth, pass.analysisHeight, params.processingVersion, localDehaze, targetGamut);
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
                    const bool fastToneSpan = prepBasicTone.usesFastRawHighlightSpan();
                    applyStage2PreLookChunk(row, row, width, 0, pass, prepCal, prepBasicTone, rowState, fastToneSpan);
                    if (fastToneSpan) prepBasicTone.applyRowSpan(row, width, 0, rowState);
                }
            });
        } else {
            const BasicToneV3Prepared emptyBasic{};
            const BasicToneV3Prepared::RowState emptyRow{};
            const PreparedCameraCalibration preCal = hasPreLook ? PreparedCameraCalibration{} : prepCal;
            parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
                RGB* ptr = image.pixels.data() + first;
                applyStage2PreLookChunk(ptr, ptr, static_cast<int>(last - first), 0, pass, preCal, emptyBasic, emptyRow, false);
            });
            if (spotHealActive) {
                if (guide && pass.resolvedSpotHealOut != nullptr) {
                    resolveSpotHealSources(image, params.spotHeal, SubRectMap{}, *pass.resolvedSpotHealOut);
                    if (!needBasicField && !guideNeedsLook &&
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
                ownField = buildBasicToneV3Field(image, pass.analysisWidth, pass.analysisHeight, basicFieldEps, unrollBasicField);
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
                ownField = buildBasicToneV3Field(image, pass.analysisWidth, pass.analysisHeight, basicFieldEps, unrollBasicField);
                basicField = &ownField;
            }
            if (applyBasicToneInChain && basicField && !basicField->empty()) {
                applyBasicToneV3WithField(image, pass.basicTone, *basicField, guide ? SubRectMap{} : pass.roiMap,
                    params.processingVersion, rawDisplayTone);
            }
        }
        if (basicToneActive) {
            params.highlights = params.shadows = 0.0f;
        }
        if (guide && !guideNeedsLook && !params.localMasks.active()) return RenderStatus::Ok;
        const uint32_t analogPurpose = (params.intent == RenderIntent::Preview)
            ? RAWLAB_ANALOG_PURPOSE_PREVIEW
            : RAWLAB_ANALOG_PURPOSE_EXPORT;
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
            if ((!guide || guideNeedsLook) && localMasksHavePreLookWork(params.processingVersion, params.localMasks)) {
                applyLocalMasks(image, params.localMasks, guide ? SubRectMap{} : pass.roiMap, anchors,
                    usesSceneGamutCompression(params.processingVersion),
                    usesBasicV5Controls(params.processingVersion), basicField, pass.displayInput,
                    (savePreLookWeights && (!guide || guideNeedsPostLook)) ? &savedMaskWeights : nullptr);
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
                pass.displayInput, analogPurpose, 0u);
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
        savedWeightsPtr = savedMaskWeights.empty() ? nullptr : &savedMaskWeights;
        const SubRectMap postMaskRoi = tile ? pass.roiMap : SubRectMap{};
        if (anyDehaze && fullPixelGrid) {
            DehazeAnalysis localDehaze;
            const DehazeAnalysis* activeDehaze = nullptr;
            if (guide) {
                *pass.dehaze = buildDehazeAnalysis(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion, targetGamut);
                activeDehaze = pass.dehaze;
            } else if (tile) {
                activeDehaze = pass.dehaze;
            } else {
                activeDehaze = &resolveDehazeAnalysis(
                    image, pass.dehaze, pass.analysisWidth, pass.analysisHeight, params.processingVersion, localDehaze, targetGamut);
            }
            if (guide && !guideNeedsPostLook) return RenderStatus::Ok;
            applyPostLookDehazeV5MasksAndStage(
                image, params, pass, *activeDehaze, postMaskRoi, guide, dehaze, maskDehazeV5, maskContrastV5,
                targetGamut, prepPostLook, savedWeightsPtr);
        } else {
            if (anyDehaze) {
                if (guide) {
                    *pass.dehaze = buildDehazeAnalysis(image, pass.analysisWidth, pass.analysisHeight, params.processingVersion, targetGamut);
                    if (guideNeedsPostLook) {
                        if (dehaze != 0.0f) applyDehazeWithAnalysis(image, dehaze, *pass.dehaze, {});
                        if (maskDehazeV5) applyLocalMasksPostLookDehazeV5(image, params.localMasks, *pass.dehaze, {}, pass.localMaskAnchorsOut, savedWeightsPtr);
                    }
                } else if (tile) {
                    if (dehaze != 0.0f) applyDehazeWithAnalysis(image, dehaze, *pass.dehaze, pass.roiMap);
                    if (maskDehazeV5) applyLocalMasksPostLookDehazeV5(image, params.localMasks, *pass.dehaze, pass.roiMap, pass.localMaskAnchors, savedWeightsPtr);
                } else {
                    DehazeAnalysis localDehaze;
                    const auto& activeDehaze = resolveDehazeAnalysis(
                        image, pass.dehaze, pass.analysisWidth, pass.analysisHeight, params.processingVersion, localDehaze, targetGamut);
                    if (dehaze != 0.0f) applyDehazeWithAnalysis(image, dehaze, activeDehaze, {});
                    if (maskDehazeV5) applyLocalMasksPostLookDehazeV5(image, params.localMasks, activeDehaze, {}, pass.localMaskAnchors, savedWeightsPtr);
                }
            }
            if (guide && !guideNeedsPostLook) return RenderStatus::Ok;
            applyPostLookWithMasksV5(
                image, params, pass, postMaskRoi, guide, maskContrastV5, targetGamut, prepPostLook, savedWeightsPtr);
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
    const bool basicV5Tex = usesBasicV5Controls(params.processingVersion);
    const bool maskTextureV5 = localMasksNeedBasicV5Texture(params.processingVersion, params.localMasks);
    const bool useBasicV5Tail = basicV5Tex && (anyClarity || params.atmosphere.texture != 0.0f || maskTextureV5);
    if (guide || !fullPixelGrid) {
        if (useBasicV5Tail) {
            applyBasicV5TextureTailCpu(image, params, pass, targetGamut, guide, tile, fullPixelGrid,
                clarity, nullptr, maskClarityV5, maskTextureV5, filmOptics, savedWeightsPtr, guideFields);
        } else {
            applyDetailAdjustments(image, params.noiseReduction, params.sharpening, clarity,
                pass.analysisWidth, pass.analysisHeight, params.processingVersion,
                tile && clarity != 0.0f ? pass.clarity : nullptr, pass.roiMap,
                params.atmosphere.texture, params.sharpenV2, textureWidth, textureHeight,
                params.filmOptics, tile && filmOptics ? pass.filmOptics : nullptr,
                guide ? &guideFields : nullptr);
        }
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
    if (anyClarity) {
        if (tile && pass.clarity && !pass.clarity->empty() && pass.roiMap.active()) {
            activeClarity = pass.clarity;
        } else {
            activeClarity = &resolveClarityField(
                image, pass.clarity, pass.analysisWidth, pass.analysisHeight, params.processingVersion, localClarity, targetGamut);
        }
    }
    const bool unbounded = usesSceneGamutCompression(params.processingVersion);
    if (useBasicV5Tail) {
        applyBasicV5TextureTailCpu(image, params, pass, targetGamut, false, tile, true,
            clarity, activeClarity, maskClarityV5, maskTextureV5, filmOptics, savedWeightsPtr, guideFields);
    } else if (filmOptics) {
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

RenderStatus ensureLinear(ImageData& image, ColorSpace space, bool* isLinear) {
    if (!isLinear || *isLinear) return RenderStatus::Ok;
    if (space != ColorSpace::sRGB) return RenderStatus::Unsupported;
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        RGB* ptr = image.pixels.data() + first;
        photo_color_hwy::applySrgbDecode(ptr, ptr, last - first);
    });
    *isLinear = true;
    return RenderStatus::Ok;
}

RenderStatus loadLUT(const char* lutPath, std::shared_ptr<LUT3D>* outLut) {
    if (!outLut || lutPath == nullptr || lutPath[0] == '\0') return RenderStatus::InvalidArgument;
    auto lut = LUTParser::loadLUTCached(lutPath);
    if (!lut) return RenderStatus::Unsupported;
    *outLut = lut;
    return RenderStatus::Ok;
}

}
