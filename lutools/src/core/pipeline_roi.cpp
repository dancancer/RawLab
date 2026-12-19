#include "core/pipeline_viewport_cache.h"

#include "core/analog_internal.h"
#include "core/display_lens_correction.h"
#include "core/photo_pipeline_stages.h"
#include "core/pipeline_field_caches.h"
#include "core/pipeline_raw_cache.h"
#include "core/pipeline_state.h"
#include "core/processing_cancellation.h"
#include "gpu/compute_denoise.h"
#include "gpu/denoise.h"
#include "gpu/photo_gpu.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sony2fuji {

bool PipelineViewportCache::acquireViewportRawResize(
    const PageAlignedRgbBuffer& rawCache,
    int targetWidth,
    int targetHeight,
    PipelineRuntimeState* runtime
) {
    const uint64_t curRawRev = runtime ? runtime->rawRevision : 0;
    if (curRawRev == 0 || viewportRawSourceRev != curRawRev ||
        viewportRawCache.width != targetWidth || viewportRawCache.height != targetHeight ||
        viewportRawCache.empty()) {
        const ImageData resized = resizeBilinear(
            rawCache.data(),
            rawCache.width,
            rawCache.height,
            static_cast<uint32_t>(targetWidth),
            static_cast<uint32_t>(targetHeight));
        if (!viewportRawCache.assignCopy(resized)) {
            return false;
        }
        ++viewportResizeBuilds;
        viewportRawSourceRev = curRawRev;
        viewportRawRevision = runtime ? ++runtime->gpuRevision : 0;
    }
    return true;
}

void Pipeline::clearViewportRawCache() noexcept {
    viewportCache_->clearViewportRawCache();
}

void Pipeline::setInteractivePreview(bool enabled) noexcept {
    viewportCache_->interactivePreview = enabled;
}

void Pipeline::setViewportPreview(bool enabled) noexcept {
    viewportCache_->viewportPreview = enabled;
}

RenderStatus Pipeline::setViewportRoi(const ViewportRoiConfig& roi) noexcept {
    if (!roi.enabled) {
        viewportCache_->viewportRoi = {};
        return RenderStatus::Ok;
    }
    if (!std::isfinite(roi.normX0) || !std::isfinite(roi.normY0) ||
        !std::isfinite(roi.normX1) || !std::isfinite(roi.normY1) ||
        roi.normX0 < 0.0 || roi.normY0 < 0.0 ||
        roi.normX1 > 1.0 || roi.normY1 > 1.0 ||
        roi.normX0 >= roi.normX1 || roi.normY0 >= roi.normY1) {
        return RenderStatus::InvalidArgument;
    }
    viewportCache_->viewportRoi = roi;
    return RenderStatus::Ok;
}

Pipeline::ViewportRoiResult Pipeline::viewportRoiResult() const noexcept {
    return viewportCache_->viewportRoiResult;
}

uint64_t Pipeline::viewportResizeBuilds() const noexcept {
    return viewportCache_->viewportResizeBuilds;
}

RenderStatus Pipeline::processPreviewRoi(
    const RenderParams& params,
    OwnedPixelBuffer* outBuffer,
    std::shared_ptr<LUT3D> lut,
    std::shared_ptr<const DcpLook> dcp,
    bool displayInput,
    bool normalX3f,
    bool waveletActive,
    bool c5Wavelet,
    bool gpuPipeline,
    int chromaMode,
    bool basicV3,
    float exposure,
    const RGB& wb
) {
    if (!outBuffer) return RenderStatus::InvalidArgument;
    RenderParams local = params;
    ImageData image;
    ImageData guideSeed;
    ColorSpace colorSpace = ColorSpace::sRGB;
    bool isLinear = false;
    int canvasW = 0;
    int canvasH = 0;

    if (local.inputType == RenderInputType::Raw) {
        RenderStatus status = loadRawImage(local, image, &colorSpace, &isLinear, false, true, true);
        if (status != RenderStatus::Ok) return status;
        if (rawCache_->rawCache.width <= 0 || rawCache_->rawCache.height <= 0 || rawCache_->rawCache.empty()) {
            return RenderStatus::ProcessingError;
        }
        canvasW = rawCache_->rawCache.width;
        canvasH = rawCache_->rawCache.height;
        fieldCaches_->lastRenderRendered = true;
        fieldCaches_->lastRenderWasRaw = true;
        fieldCaches_->lastRenderWasNormalX3f = normalX3f;
    } else {
        canvasW = static_cast<int>(local.inputWidth);
        canvasH = static_cast<int>(local.inputHeight);
        if (canvasW <= 0 || canvasH <= 0 || !local.inputPixels ||
            exceedsOutputPixelCap(local.inputWidth, local.inputHeight)) {
            return RenderStatus::InvalidArgument;
        }
        colorSpace = local.inputColorSpace;
        isLinear = local.inputIsLinear;
    }

    const uint64_t sourceIdentityKey = computeSourceIdentityKey(local, colorSpace, isLinear);
    syncSourceIdentityKey(sourceIdentityKey);
    const uint64_t guideAppearanceKey = computeGuideAppearanceKey(local, wb, exposure);

    const auto native = geometryOutputSize(canvasW, canvasH, state_->geometry);
    if (native.first <= 0 || native.second <= 0) return RenderStatus::InvalidArgument;
    const uint32_t nativeWidth = static_cast<uint32_t>(native.first);
    const uint32_t nativeHeight = static_cast<uint32_t>(native.second);
    const auto plan = computeOutputRoiPlan(native.first, native.second,
        viewportCache_->viewportRoi.normX0, viewportCache_->viewportRoi.normY0,
        viewportCache_->viewportRoi.normX1, viewportCache_->viewportRoi.normY1,
        viewportCache_->viewportRoi.maxOutputLongEdge);
    if (!plan.valid()) return RenderStatus::InvalidArgument;

    const BasicToneV3 basicTone{-local.highlights, local.shadows};
    const bool basicToneActive = basicV3 && basicTone.active();
    const bool spotHealActive = state_->spotHeal.active();
    bool spotHealHasAuto = false;
    if (spotHealActive) {
        for (const auto& item : state_->spotHeal.items) {
            if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
                spotHealHasAuto = true;
                break;
            }
        }
    }
    const bool localMasksNeedGuide = state_->localMasks.needsGuide();
    const bool needGuides = basicToneActive || state_->atmosphere.dehaze != 0.0f ||
        state_->atmosphere.clarity != 0.0f || state_->filmOptics.active() ||
        spotHealHasAuto || localMasksNeedGuide;

    const double outScaleX = double(plan.outputWidth) / double(plan.nativeWidth());
    const double outScaleY = double(plan.outputHeight) / double(plan.nativeHeight());
    const double uniformOutScale = std::min(1.0, std::max(outScaleX, outScaleY));
    const double candidateDownsampledScale = uniformOutScale < 0.999
        ? std::clamp(std::max(uniformOutScale * 1.15, 0.25), 0.25, 1.0)
        : 1.0;
    auto computeWorkScale = [&](const RoiSubRect& rect) -> double {
        if (uint64_t(rect.width()) * uint64_t(rect.height()) > 6000000ULL && candidateDownsampledScale < 0.999) {
            return candidateDownsampledScale;
        }
        return 1.0;
    };

    const int waveletHalo = c5Wavelet ? 140
        : ((state_->waveletDenoise.chroma > 0.0f && state_->waveletDenoise.coarse > 0.0f) ? 268 : 108);
    int nonWaveletHalo = state_->geometry.active() ? 4 : 2;
    if (state_->defringe.active()) nonWaveletHalo += 4;
    if (chromaMode != 0) nonWaveletHalo += 32;
    if (local.noiseReduction > 0.0f || local.sharpening > 0.0f) nonWaveletHalo += 16;
    if (state_->atmosphere.texture != 0.0f) nonWaveletHalo += 14;
    if (state_->sharpenV2.luminanceV2 && local.sharpening > 0.0f) nonWaveletHalo += 12;
    if (spotHealActive) {
        const float refDimCanvas = static_cast<float>(std::max(1, std::max(canvasW, canvasH)));
        int spotHalo = 0;
        for (const auto& item : state_->spotHeal.items) {
            if (!item.active()) continue;
            const float rPx = std::max(1.0f, item.radius * refDimCanvas);
            const int rBg = static_cast<int>(std::ceil(std::clamp(1.5f * rPx, 6.0f, 64.0f)));
            spotHalo = std::max(spotHalo, rBg + 4);
        }
        nonWaveletHalo += spotHalo;
    }
    nonWaveletHalo += computeLocalMaskRoiHalo(state_->localMasks, canvasW, canvasH);
    // 渲染时生效的 Analog 选项（没有引擎时两个阶段已按未启用处理）。Hook 1/2 的大半径柔光、光晕
    // 会读到视口外，按引擎报告的支撑半径多留一圈。引擎按查询给出的全画幅尺寸报告渲染像素：
    // 块按画布像素 1:1 渲染时传画布尺寸，结果直接就是画布像素；块要缩小时见下方的换算。
    const AnalogOptions roiAnalog = analogOptionsForRender(
        (state_->hasCommittedEditState || !state_->analog.isDefault() || local.analog.isDefault())
            ? state_->analog : local.analog);
    const float roiFocal35mm = (local.inputType == RenderInputType::Raw)
        ? rawCache_->rawFocal35mm
        : state_->displayFocal35mm();
    const uint32_t analogPurpose = (local.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW
        : RAWLAB_ANALOG_PURPOSE_EXPORT;
    if (roiAnalog.active()) {
        nonWaveletHalo = std::max(nonWaveletHalo,
            analogRoiHaloPx(roiAnalog, canvasW, canvasH, roiFocal35mm, analogPurpose));
    }

    int halo = nonWaveletHalo + (waveletActive ? waveletHalo : 0);
    auto srcRect = computeGeometrySourceBounds(canvasW, canvasH, state_->geometry,
        plan.ox0, plan.oy0, plan.ox1, plan.oy1, halo);
    if (srcRect.empty()) return RenderStatus::InvalidArgument;
    // When a large (>6 MP) ROI will be downsampled by candidateDownsampledScale before running
    // working-space wavelet and spatial filters, inflate the source-pixel halo by 1/workScale so
    // the post-resize working patch retains the full wavelet support radius without edge bleed.
    if (waveletActive && candidateDownsampledScale < 0.999 &&
        uint64_t(srcRect.width()) * uint64_t(srcRect.height()) > 6000000ULL) {
        const int scaledHalo = static_cast<int>(std::ceil(
            static_cast<double>(nonWaveletHalo + waveletHalo) / candidateDownsampledScale));
        if (scaledHalo > halo) {
            halo = scaledHalo;
            srcRect = computeGeometrySourceBounds(canvasW, canvasH, state_->geometry,
                plan.ox0, plan.oy0, plan.ox1, plan.oy1, halo);
            if (srcRect.empty()) return RenderStatus::InvalidArgument;
        }
    }
    // 块超过 6 MP 时会先按 candidateDownsampledScale 缩小，Hook 1/2 跑在缩小后的块上（CPU 链和 GPU 后端都是）。
    // 引擎里以渲染像素计的项（高光恢复半径、锐度半径等）要按缩小后的全画幅尺寸查询，再按 1/比例 换回画布像素，
    // 与画布尺度的结果取大。判定与下方 tileWorkScale 相同；污点修复合并源区域时只接受不超过 6 MP 的矩形，
    // 不会让块跨过这个阈值。
    if (roiAnalog.active() && computeWorkScale(srcRect) < 0.999) {
        const double workScale = candidateDownsampledScale;
        const int workW = std::max(1, static_cast<int>(std::lround(static_cast<double>(canvasW) * workScale)));
        const int workH = std::max(1, static_cast<int>(std::lround(static_cast<double>(canvasH) * workScale)));
        const int workHalo = analogRoiHaloPx(roiAnalog, workW, workH, roiFocal35mm, analogPurpose);
        const int analogCanvasHalo = static_cast<int>(std::ceil(static_cast<double>(workHalo) / workScale));
        const int neededHalo = std::max(nonWaveletHalo, analogCanvasHalo) + (waveletActive ? waveletHalo : 0);
        if (neededHalo > halo) {
            halo = neededHalo;
            srcRect = computeGeometrySourceBounds(canvasW, canvasH, state_->geometry,
                plan.ox0, plan.oy0, plan.ox1, plan.oy1, halo);
            if (srcRect.empty()) return RenderStatus::InvalidArgument;
        }
    }

    const bool needsFullDisplayLens = local.inputType == RenderInputType::DisplayBuffer &&
        state_->hasDisplayLensMetadata && state_->lensCorrection.active();

    RenderStatus status = RenderStatus::Ok;
    ImageData fullDisplayImage;
    if (needsFullDisplayLens) {
        status = loadBufferImage(local, fullDisplayImage, &colorSpace, &isLinear);
        if (status != RenderStatus::Ok) return status;
        fieldCaches_->lastRenderRendered = true;
        fieldCaches_->lastRenderWasRaw = false;
        fieldCaches_->lastRenderWasNormalX3f = false;
        status = ensureLinear(fullDisplayImage, colorSpace, &isLinear);
        if (status != RenderStatus::Ok) return status;
        ensureLensDatabase();
        fieldCaches_->lensReport = applyDisplayLensCorrection(fullDisplayImage, state_->lensDatabase,
            state_->displayLensMetadata, state_->lensCorrection, state_->displayLensOrientation);
        if (needGuides) {
            const int longest = std::max(fullDisplayImage.width, fullDisplayImage.height);
            if (longest > 1024) {
                const double gs = 1024.0 / double(longest);
                guideSeed = resizeBilinear(fullDisplayImage,
                    std::max(1u, static_cast<uint32_t>(std::lround(fullDisplayImage.width * gs))),
                    std::max(1u, static_cast<uint32_t>(std::lround(fullDisplayImage.height * gs))));
            } else {
                guideSeed = fullDisplayImage;
            }
            ColorConverter().convertImage(guideSeed, colorSpace, ColorSpace::sRGB);
        }
    }

    const ColorSpace rawColorSpace = colorSpace;
    const bool rawIsLinear = isLinear;

    auto basicField = std::make_shared<BasicToneV3Field>();
    auto localMaskAnchors = std::make_shared<LocalMaskPreparedAnchors>();
    auto dehazeState = std::make_shared<DehazeAnalysis>();
    auto clarityField = std::make_shared<ClarityField>();
    auto opticsField = std::make_shared<FilmOpticsField>();
    auto resolvedSpotHeal = std::make_shared<std::vector<ResolvedSpotHealItem>>();
    auto auxPatchSet = std::make_shared<SpotHealAuxPatchSet>();
    local.lut = lut;
    local.dcp = dcp;
    local.relativeWB = wb;
    local.effects = state_->photoEffects;
    local.filmOptics = state_->filmOptics;
    local.analog = roiAnalog;
    if (local.inputType == RenderInputType::Raw && !displayInput &&
        rawCache_->calibratedWb && std::isfinite(rawCache_->asShotTemperature) &&
        rawCache_->asShotTemperature > 0.0f && std::isfinite(rawCache_->asShotTint)) {
        local.analog.hasRawShootingWb = true;
        local.analog.rawShootingTemp = rawCache_->asShotTemperature;
        local.analog.rawShootingTint = rawCache_->asShotTint;
    } else {
        local.analog.hasRawShootingWb = false;
    }
    local.exifFocal35mm = roiFocal35mm;
    local.atmosphere = state_->atmosphere;
    local.dehazeCache = &fieldCaches_->dehazeAnalysis;
    local.clarityCache = &fieldCaches_->clarityField;
    local.chromaDenoise = chromaMode;
    local.waveletActive = waveletActive;
    local.preserveSourceResolution = waveletActive || state_->geometry.active();
    local.hsl = state_->hsl;
    local.toneControls = state_->toneControls;
    local.colorGrading = state_->colorGrading;
    local.calibration = state_->cameraCalibration;
    local.pointColor = state_->pointColor;
    local.selectiveColor = state_->selectiveColor;
    local.bw = state_->bwMixer;
    local.sharpenV2 = state_->sharpenV2;
    local.defringe = state_->defringe;
    local.localMasks = state_->localMasks;
    local.spotHeal = state_->spotHeal;
    local.atmosphereSourceWidth = canvasW;
    local.atmosphereSourceHeight = canvasH;
    local.processingVersion = state_->processingVersion;
    local.customCurve = state_->toneCurve;
    local.channelCurves = state_->channelCurves;
    local.curveApplyToLuminosity = state_->curveApplyToLuminosity;
    local.parametricCurve = state_->parametricCurve;
    local.aiDenoiseBlend = state_->aiDenoiseBlend;
    local.outputSharpening = state_->outputSharpening;
    local.basicV3 = basicV3;
    local.basicTone = basicV3 ? basicTone : BasicToneV3{};
    local.displayInput = displayInput;

    CpuStagePass roiPass;
    roiPass.kind = CpuStagePass::Kind::RoiTile;
    roiPass.basicV3 = basicV3;
    roiPass.basicTone = basicTone;
    roiPass.exposureWB = RGB(exposure * wb.r, exposure * wb.g, exposure * wb.b);
    roiPass.displayInput = displayInput;
    roiPass.lookConfig = gpuConfig_;
    roiPass.lookConfig.mode = GpuMode::Off;
    roiPass.analysisWidth = canvasW;
    roiPass.analysisHeight = canvasH;
    roiPass.basicField = basicField.get();
    roiPass.dehaze = dehazeState.get();
    roiPass.clarity = clarityField.get();
    roiPass.filmOptics = opticsField.get();
    if (spotHealActive && !spotHealHasAuto) {
        resolveSpotHealSources(ImageData{}, state_->spotHeal, SubRectMap{}, *resolvedSpotHeal);
    }

    auto hashPod = [](uint64_t& h, const void* ptr, size_t bytes) {
        const auto* p = static_cast<const uint8_t*>(ptr);
        for (size_t i = 0; i < bytes; ++i) {
            h ^= p[i];
            h *= 1099511628211ULL;
        }
    };
    auto makeLocalMaskCacheKey = [&](int gW, int gH) -> LocalMaskPreparedCacheKey {
        LocalMaskPreparedCacheKey k{};
        k.sourceIdentityKey = sourceIdentityKey;
        k.targetKind = LocalMaskCacheTargetKind::RoiGuide;
        k.workingWidth = gW;
        k.workingHeight = gH;
        k.appearanceKey = guideAppearanceKey;
        k.spotHealHash = fnvHashSpotHeal(local.spotHeal);
        k.localMasksHash = hashLocalMaskStack(local.localMasks);
        uint64_t ch = 14695981039346656037ULL;
        hashPod(ch, &local.calibration, sizeof(local.calibration));
        k.calibHash = ch;
        uint64_t bh = 14695981039346656037ULL;
        hashPod(bh, &basicTone, sizeof(basicTone));
        k.basicToneHash = bh;
        uint64_t dh = 14695981039346656037ULL;
        hashPod(dh, &local.defringe, sizeof(local.defringe));
        k.defringeHash = dh;
        k.analogDiffusionHash = computeAnalogDiffusionCacheKey(local.analog, local.exifFocal35mm);
        return k;
    };

    if (needGuides) {
        const bool otherGuidesNeeded = basicToneActive || state_->atmosphere.dehaze != 0.0f ||
            state_->atmosphere.clarity != 0.0f || state_->filmOptics.active() || spotHealHasAuto;
        bool localMaskGuideHit = false;
        if (localMasksNeedGuide && !otherGuidesNeeded) {
            const int longest = std::max(canvasW, canvasH);
            int expectedW = canvasW;
            int expectedH = canvasH;
            if (longest > 1024) {
                const double gs = 1024.0 / double(longest);
                expectedW = static_cast<int>(std::max(1u, static_cast<uint32_t>(std::lround(canvasW * gs))));
                expectedH = static_cast<int>(std::max(1u, static_cast<uint32_t>(std::lround(canvasH * gs))));
            }
            const auto cacheKey = makeLocalMaskCacheKey(expectedW, expectedH);
            if (const auto* cached = fieldCaches_->localMaskCache.find(cacheKey)) {
                *localMaskAnchors = *cached;
                localMaskGuideHit = true;
            }
        }
        if (!localMaskGuideHit) {
            ImageData guideImage;
            if (local.inputType == RenderInputType::Raw) {
                uint32_t baselineBits = 0;
                static_assert(sizeof(baselineBits) == sizeof(rawCache_->baselineEv));
                std::memcpy(&baselineBits, &rawCache_->baselineEv, sizeof(baselineBits));
                const std::string cacheKey = rawCache_->rawKey + ":baseline:" + std::to_string(baselineBits);
                auto& roiGuideCache = viewportCache_->roiGuideCache;
                if (roiGuideCache.key != cacheKey || roiGuideCache.linearSrgb.pixels.empty()) {
                    const int longest = std::max(canvasW, canvasH);
                    if (longest > 1024) {
                        const double gs = 1024.0 / double(longest);
                        roiGuideCache.linearSrgb = resizeBilinear(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height,
                            std::max(1u, static_cast<uint32_t>(std::lround(canvasW * gs))),
                            std::max(1u, static_cast<uint32_t>(std::lround(canvasH * gs))));
                    } else {
                        roiGuideCache.linearSrgb = rawCache_->rawCache.toImageData();
                    }
                    ColorSpace gSpace = rawColorSpace;
                    bool gLinear = rawIsLinear;
                    status = ensureLinear(roiGuideCache.linearSrgb, gSpace, &gLinear);
                    if (status != RenderStatus::Ok) return status;
                    ColorConverter().convertImage(roiGuideCache.linearSrgb, gSpace, ColorSpace::sRGB);
                    roiGuideCache.key = cacheKey;
                }
                guideImage = roiGuideCache.linearSrgb;
            } else if (!guideSeed.pixels.empty()) {
                guideImage = std::move(guideSeed);
            } else {
                ColorSpace gSpace = ColorSpace::sRGB;
                bool gLinear = false;
                status = loadBufferImageDownsampled(local, 1024, guideImage, &gSpace, &gLinear);
                if (status != RenderStatus::Ok) return status;
                status = ensureLinear(guideImage, gSpace, &gLinear);
                if (status != RenderStatus::Ok) return status;
                ColorConverter().convertImage(guideImage, gSpace, ColorSpace::sRGB);
            }

            // 链条会改写传入的参数（Basic 影调后归零高光/阴影），引导图用副本运行。
            RenderParams guideParams = local;
            CpuStagePass guidePass = roiPass;
            guidePass.kind = CpuStagePass::Kind::RoiGuide;
            guidePass.basicField = nullptr;
            guidePass.basicFieldOut = basicField.get();
            guidePass.resolvedSpotHealOut = spotHealActive ? resolvedSpotHeal.get() : nullptr;
            guidePass.localMaskAnchorsOut = localMasksNeedGuide ? localMaskAnchors.get() : nullptr;
            const int guideW = guideImage.width;
            const int guideH = guideImage.height;
            status = runCpuStageChain(guideImage, guideParams, guidePass);
            if (status != RenderStatus::Ok) return status;

            if (spotHealHasAuto) {
                uint64_t spotBaseKey = sourceIdentityKey;
                detail_source_identity::fnvMixPod(spotBaseKey, guideAppearanceKey);
                const uint64_t appearanceKey = computeSpotHealGuideAppearanceKey(
                    spotBaseKey, wb, exposure, state_->waveletDenoise, state_->processingVersion,
                    local.hasCustomToSrgb, local.hasCustomToSrgb ? &local.customToSrgb : nullptr);
                fieldCaches_->spotHealCache.valid = true;
                fieldCaches_->spotHealCache.sourceIdentityKey = appearanceKey;
                fieldCaches_->spotHealCache.targetKind = SpotHealTargetKind::RoiGuide;
                fieldCaches_->spotHealCache.workingWidth = guideW;
                fieldCaches_->spotHealCache.workingHeight = guideH;
                fieldCaches_->spotHealCache.spotHealHash = fnvHashSpotHeal(state_->spotHeal);
                fieldCaches_->spotHealCache.resolved = resolvedSpotHeal;
            }
            if (localMasksNeedGuide) {
                fieldCaches_->localMaskCache.store(makeLocalMaskCacheKey(guideW, guideH), *localMaskAnchors);
            }
        }
        if (localMasksNeedGuide) {
            roiPass.localMaskAnchors = localMaskAnchors.get();
        }
    }

    std::string roiWaveletBaseKey;
    RenderStatus waveletRectLoadStatus = RenderStatus::Ok;
    WaveletLinearSrgbRectLoader loadNativeLinearSrgbRect;
    if (waveletActive) {
        roiWaveletBaseKey = std::to_string(sourceIdentityKey);
        if (local.inputType == RenderInputType::Raw) {
            uint32_t baselineBits = 0;
            static_assert(sizeof(baselineBits) == sizeof(rawCache_->baselineEv));
            std::memcpy(&baselineBits, &rawCache_->baselineEv, sizeof(baselineBits));
            roiWaveletBaseKey += ":raw:" + rawCache_->rawKey + ":baseline:" + std::to_string(baselineBits);
        } else if (needsFullDisplayLens) {
            uint64_t lensKey = 14695981039346656037ULL;
            detail_source_identity::fnvMixPod(lensKey, state_->lensCorrection.distortion);
            detail_source_identity::fnvMixPod(lensKey, state_->lensCorrection.vignetting);
            detail_source_identity::fnvMixPod(lensKey, state_->lensCorrection.tca);
            detail_source_identity::fnvMixPod(lensKey, state_->lensCorrection.autoCrop);
            detail_source_identity::fnvMixStr(lensKey, state_->lensCorrection.profileID);
            detail_source_identity::fnvMixPod(lensKey, state_->displayLensOrientation);
            detail_source_identity::fnvMixStr(lensKey, state_->displayLensMetadata.cameraMake);
            detail_source_identity::fnvMixStr(lensKey, state_->displayLensMetadata.cameraModel);
            detail_source_identity::fnvMixStr(lensKey, state_->displayLensMetadata.lensMake);
            detail_source_identity::fnvMixStr(lensKey, state_->displayLensMetadata.lensModel);
            detail_source_identity::fnvMixPod(lensKey, state_->displayLensMetadata.focalLength);
            detail_source_identity::fnvMixPod(lensKey, state_->displayLensMetadata.aperture);
            detail_source_identity::fnvMixPod(lensKey, state_->displayLensMetadata.cropFactor);
            roiWaveletBaseKey += ":dlens:" + std::to_string(lensKey);
        }
        loadNativeLinearSrgbRect = [&](int x0, int y0, int x1, int y1, ImageData& outPatch) -> ErrorCode {
            const RoiSubRect r{x0, y0, x1, y1};
            ColorSpace pSpace = rawColorSpace;
            bool pLinear = rawIsLinear;
            if (local.inputType == RenderInputType::Raw) {
                outPatch = extractImageSubRect(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, r);
                if (outPatch.width <= 0 || outPatch.height <= 0) {
                    waveletRectLoadStatus = RenderStatus::ProcessingError;
                    return ErrorCode::ProcessingError;
                }
                const RenderStatus pSt = ensureLinear(outPatch, pSpace, &pLinear);
                if (pSt != RenderStatus::Ok) {
                    waveletRectLoadStatus = pSt;
                    return pSt == RenderStatus::OutOfMemory ? ErrorCode::OutOfMemory
                        : (pSt == RenderStatus::Unsupported ? ErrorCode::Unsupported : ErrorCode::InvalidFormat);
                }
            } else if (needsFullDisplayLens) {
                outPatch = extractImageSubRect(fullDisplayImage, r);
                if (outPatch.width <= 0 || outPatch.height <= 0) {
                    waveletRectLoadStatus = RenderStatus::ProcessingError;
                    return ErrorCode::ProcessingError;
                }
            } else {
                RenderStatus pSt = loadBufferImageROI(local, r, outPatch, &pSpace, &pLinear);
                if (pSt != RenderStatus::Ok) {
                    waveletRectLoadStatus = pSt;
                    return pSt == RenderStatus::OutOfMemory ? ErrorCode::OutOfMemory
                        : (pSt == RenderStatus::Unsupported ? ErrorCode::Unsupported : ErrorCode::InvalidFormat);
                }
                pSt = ensureLinear(outPatch, pSpace, &pLinear);
                if (pSt != RenderStatus::Ok) {
                    waveletRectLoadStatus = pSt;
                    return pSt == RenderStatus::OutOfMemory ? ErrorCode::OutOfMemory
                        : (pSt == RenderStatus::Unsupported ? ErrorCode::Unsupported : ErrorCode::InvalidFormat);
                }
            }
            if (pSpace == ColorSpace::SonyNative) {
                waveletRectLoadStatus = RenderStatus::Unsupported;
                return ErrorCode::Unsupported;
            }
            return ColorConverter().convertImage(outPatch, pSpace, ColorSpace::sRGB);
        };
    }
    auto ensureRoiWaveletAnalysis = [&](double targetWorkScale, WaveletDenoiseAnalysisCache*& outAnalysis) -> RenderStatus {
        const bool isScaled = targetWorkScale < 0.999;
        const int scaledW = isScaled
            ? std::max(1, static_cast<int>(std::lround(static_cast<double>(canvasW) * targetWorkScale)))
            : canvasW;
        const int scaledH = isScaled
            ? std::max(1, static_cast<int>(std::lround(static_cast<double>(canvasH) * targetWorkScale)))
            : canvasH;
        const std::string key = roiWaveletBaseKey + ":work:" + std::to_string(scaledW) + "x" + std::to_string(scaledH);
        auto& slot = isScaled ? viewportCache_->roiWaveletScaledAnalysis : viewportCache_->roiWaveletNativeAnalysis;
        waveletRectLoadStatus = RenderStatus::Ok;
        WaveletDenoiseDiagnostics prepDiag;
        const ErrorCode ec = prepareWaveletRoiAnalysis(
            canvasW, canvasH, isScaled ? targetWorkScale : 1.0,
            state_->waveletDenoise, key, loadNativeLinearSrgbRect, slot, &prepDiag);
        if (ec != ErrorCode::Success) {
            return waveletRectLoadStatus != RenderStatus::Ok ? waveletRectLoadStatus : mapErrorCode(ec);
        }
        outAnalysis = &slot;
        return RenderStatus::Ok;
    };

    if (spotHealActive && resolvedSpotHeal->size() == state_->spotHeal.items.size()) {
        const float refDimCanvas = static_cast<float>(std::max(1, std::max(canvasW, canvasH)));
        auto rectsOverlap = [](const RoiSubRect& a, const RoiSubRect& b) noexcept {
            return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
        };
        auto rectContains = [](const RoiSubRect& outer, const RoiSubRect& inner) noexcept {
            return inner.x0 >= outer.x0 && inner.y0 >= outer.y0 && inner.x1 <= outer.x1 && inner.y1 <= outer.y1;
        };
        auto itemNormBounds = [](const SpotHealItem& item, float& minU, float& maxU, float& minV, float& maxV) {
            minU = maxU = item.target.x;
            minV = maxV = item.target.y;
            if (item.shape == SpotHealShape::Stroke && !item.points.empty()) {
                minU = maxU = item.points[0].x;
                minV = maxV = item.points[0].y;
                for (const auto& pt : item.points) {
                    minU = std::min(minU, pt.x);
                    maxU = std::max(maxU, pt.x);
                    minV = std::min(minV, pt.y);
                    maxV = std::max(maxV, pt.y);
                }
            }
        };
        auto itemTargetRect = [&](const SpotHealItem& item, int extraPad) -> RoiSubRect {
            float minU = 0.0f, maxU = 0.0f, minV = 0.0f, maxV = 0.0f;
            itemNormBounds(item, minU, maxU, minV, maxV);
            const int pad = static_cast<int>(std::ceil(std::max(1.0f, item.radius * refDimCanvas))) + extraPad;
            RoiSubRect r;
            r.x0 = std::max(0, static_cast<int>(std::floor(minU * canvasW)) - pad);
            r.y0 = std::max(0, static_cast<int>(std::floor(minV * canvasH)) - pad);
            r.x1 = std::min(canvasW, static_cast<int>(std::ceil(maxU * canvasW)) + pad);
            r.y1 = std::min(canvasH, static_cast<int>(std::ceil(maxV * canvasH)) + pad);
            return r;
        };
        auto itemSourceRect = [&](const SpotHealItem& item, const ResolvedSpotHealItem& res, double curWorkScale) -> RoiSubRect {
            float minU = 0.0f, maxU = 0.0f, minV = 0.0f, maxV = 0.0f;
            itemNormBounds(item, minU, maxU, minV, maxV);
            const float workW = std::max(1.0f, static_cast<float>(std::lround(canvasW * curWorkScale)));
            const float workH = std::max(1.0f, static_cast<float>(std::lround(canvasH * curWorkScale)));
            const float refDimWork = std::max(workW, workH);
            const float rPxWork = std::max(1.0f, item.radius * refDimWork);
            const float rBgWork = std::clamp(1.5f * rPxWork, 6.0f, 64.0f);
            const int padWork = static_cast<int>(std::ceil(rPxWork + rBgWork)) + 4;
            const int padNative = static_cast<int>(std::ceil(static_cast<double>(padWork) / std::max(curWorkScale, 1e-6)));
            const float sMinU = std::clamp(minU + res.du, 0.0f, 1.0f);
            const float sMaxU = std::clamp(maxU + res.du, 0.0f, 1.0f);
            const float sMinV = std::clamp(minV + res.dv, 0.0f, 1.0f);
            const float sMaxV = std::clamp(maxV + res.dv, 0.0f, 1.0f);
            RoiSubRect r;
            r.x0 = std::max(0, static_cast<int>(std::floor(sMinU * canvasW)) - padNative);
            r.y0 = std::max(0, static_cast<int>(std::floor(sMinV * canvasH)) - padNative);
            r.x1 = std::min(canvasW, static_cast<int>(std::ceil(sMaxU * canvasW)) + padNative);
            r.y1 = std::min(canvasH, static_cast<int>(std::ceil(sMaxV * canvasH)) + padNative);
            return r;
        };

        const double initialWorkScale = computeWorkScale(srcRect);
        for (size_t i = 0; i < state_->spotHeal.items.size(); ++i) {
            const auto& item = state_->spotHeal.items[i];
            const auto& res = (*resolvedSpotHeal)[i];
            if (!item.active() || !res.active) continue;
            const RoiSubRect tRect = itemTargetRect(item, 4);
            if (tRect.empty() || !rectsOverlap(tRect, srcRect)) continue;
            const RoiSubRect sRect = itemSourceRect(item, res, initialWorkScale);
            if (sRect.empty() || rectContains(srcRect, sRect)) continue;
            RoiSubRect merged{
                std::min(srcRect.x0, sRect.x0),
                std::min(srcRect.y0, sRect.y0),
                std::max(srcRect.x1, sRect.x1),
                std::max(srcRect.y1, sRect.y1)
            };
            const int expandW = merged.width() - srcRect.width();
            const int expandH = merged.height() - srcRect.height();
            const uint64_t mergedPixels = static_cast<uint64_t>(merged.width()) * static_cast<uint64_t>(merged.height());
            if (expandW <= 512 && expandH <= 512 && mergedPixels <= 6000000ULL) {
                srcRect = merged;
            }
        }

        const double finalWorkScale = computeWorkScale(srcRect);
        WaveletDenoiseAnalysisCache* spotWaveletAnalysis = nullptr;
        if (waveletActive) {
            status = ensureRoiWaveletAnalysis(finalWorkScale, spotWaveletAnalysis);
            if (status != RenderStatus::Ok) return status;
        }

        auto extractPreparedPatch = [&](const RoiSubRect& patchRect, ImageData& outPatch) -> RenderStatus {
            const bool scaledPatch = finalWorkScale < 0.999;
            const int wavePad = waveletActive
                ? (scaledPatch
                    ? static_cast<int>(std::ceil(static_cast<double>(waveletHalo) / std::max(finalWorkScale, 0.25)))
                    : waveletHalo)
                : 0;
            const RoiSubRect paddedRect{
                std::max(0, patchRect.x0 - wavePad),
                std::max(0, patchRect.y0 - wavePad),
                std::min(canvasW, patchRect.x1 + wavePad),
                std::min(canvasH, patchRect.y1 + wavePad)
            };
            ColorSpace patchSpace = rawColorSpace;
            bool patchLinear = rawIsLinear;
            if (local.inputType == RenderInputType::Raw) {
                outPatch = extractImageSubRect(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, paddedRect);
                if (outPatch.width <= 0 || outPatch.height <= 0) return RenderStatus::ProcessingError;
                RenderStatus pStatus = ensureLinear(outPatch, patchSpace, &patchLinear);
                if (pStatus != RenderStatus::Ok) return pStatus;
            } else if (needsFullDisplayLens) {
                outPatch = extractImageSubRect(fullDisplayImage, paddedRect);
                if (outPatch.width <= 0 || outPatch.height <= 0) return RenderStatus::ProcessingError;
            } else {
                RenderStatus pStatus = loadBufferImageROI(local, paddedRect, outPatch, &patchSpace, &patchLinear);
                if (pStatus != RenderStatus::Ok) return pStatus;
                pStatus = ensureLinear(outPatch, patchSpace, &patchLinear);
                if (pStatus != RenderStatus::Ok) return pStatus;
            }

            ColorConverter converter;
            converter.convertImage(outPatch, patchSpace, ColorSpace::sRGB);

            const int targetW = scaledPatch
                ? std::max(1, static_cast<int>(std::lround(patchRect.width() * finalWorkScale)))
                : patchRect.width();
            const int targetH = scaledPatch
                ? std::max(1, static_cast<int>(std::lround(patchRect.height() * finalWorkScale)))
                : patchRect.height();
            const int padL = scaledPatch
                ? static_cast<int>(std::lround((patchRect.x0 - paddedRect.x0) * finalWorkScale))
                : (patchRect.x0 - paddedRect.x0);
            const int padT = scaledPatch
                ? static_cast<int>(std::lround((patchRect.y0 - paddedRect.y0) * finalWorkScale))
                : (patchRect.y0 - paddedRect.y0);
            const int padR = scaledPatch
                ? static_cast<int>(std::lround((paddedRect.x1 - patchRect.x1) * finalWorkScale))
                : (paddedRect.x1 - patchRect.x1);
            const int padB = scaledPatch
                ? static_cast<int>(std::lround((paddedRect.y1 - patchRect.y1) * finalWorkScale))
                : (paddedRect.y1 - patchRect.y1);

            if (scaledPatch) {
                const uint32_t pw = static_cast<uint32_t>(std::max(1, padL + targetW + padR));
                const uint32_t ph = static_cast<uint32_t>(std::max(1, padT + targetH + padB));
                outPatch = resizeBilinear(outPatch, pw, ph);
            }

            if (waveletActive) {
                WaveletDenoiseDiagnostics diagnostics;
                const auto wMode = gpuPipeline ? GpuMode::Force : GpuMode::Off;
                auto wRes = applyWaveletDenoiseRoi(outPatch, state_->waveletDenoise, *spotWaveletAnalysis,
                    &diagnostics, wMode);
                if (wRes != ErrorCode::Success && wRes != ErrorCode::OutOfMemory && gpuConfig_.mode == GpuMode::Auto) {
                    wRes = applyWaveletDenoiseRoi(outPatch, state_->waveletDenoise, *spotWaveletAnalysis,
                        &diagnostics, GpuMode::Off);
                }
                if (wRes != ErrorCode::Success) return mapErrorCode(wRes);
                if (padL > 0 || padT > 0 || padR > 0 || padB > 0) {
                    const RoiSubRect localCrop{
                        padL,
                        padT,
                        padL + targetW,
                        padT + targetH
                    };
                    outPatch = extractImageSubRect(outPatch, localCrop);
                }
            }

            const RGB expWB(exposure * wb.r, exposure * wb.g, exposure * wb.b);
            for (auto& px : outPatch.pixels) {
                px.r *= expWB.r;
                px.g *= expWB.g;
                px.b *= expWB.b;
            }
            return RenderStatus::Ok;
        };

        auto buildPatchForItem = [&](auto& self, size_t itemIdx, const RoiSubRect& patchRect, int depth, SpotHealAuxPatch& outAux) -> RenderStatus {
            ImageData patchImg;
            RenderStatus pStatus = extractPreparedPatch(patchRect, patchImg);
            if (pStatus != RenderStatus::Ok) return pStatus;

            if (depth < 8 && itemIdx > 0) {
                SpotHealOptions priorOpts;
                std::vector<ResolvedSpotHealItem> priorResolved;
                SpotHealAuxPatchSet nestedAux;
                for (size_t j = 0; j < itemIdx; ++j) {
                    const auto& prevItem = state_->spotHeal.items[j];
                    const auto& prevRes = (*resolvedSpotHeal)[j];
                    if (!prevItem.active() || !prevRes.active) continue;
                    const RoiSubRect prevT = itemTargetRect(prevItem, 4);
                    if (prevT.empty() || !rectsOverlap(prevT, patchRect)) continue;
                    if (rectContains(srcRect, prevT)) continue;
                    const RoiSubRect prevS = itemSourceRect(prevItem, prevRes, finalWorkScale);
                    if (!prevS.empty() && !rectContains(patchRect, prevS)) {
                        SpotHealAuxPatch childAux;
                        pStatus = self(self, j, prevS, depth + 1, childAux);
                        if (pStatus != RenderStatus::Ok) return pStatus;
                        nestedAux.patches.push_back(std::move(childAux));
                    }
                    priorOpts.items.push_back(prevItem);
                    priorResolved.push_back(prevRes);
                }
                if (!priorOpts.items.empty()) {
                    const SubRectMap patchRoiMap{
                        canvasW, canvasH,
                        double(patchRect.x0), double(patchRect.y0),
                        double(patchRect.width()), double(patchRect.height())
                    };
                    applySpotHeal(patchImg, priorOpts, patchRoiMap, &priorResolved,
                        nestedAux.empty() ? nullptr : &nestedAux,
                        usesSceneGamutCompression(state_->processingVersion));
                }
            }

            outAux.normX0 = static_cast<float>(double(patchRect.x0) / double(canvasW));
            outAux.normY0 = static_cast<float>(double(patchRect.y0) / double(canvasH));
            outAux.normX1 = static_cast<float>(double(patchRect.x1) / double(canvasW));
            outAux.normY1 = static_cast<float>(double(patchRect.y1) / double(canvasH));
            outAux.width = patchImg.width;
            outAux.height = patchImg.height;
            outAux.pixels = std::move(patchImg.pixels);
            return RenderStatus::Ok;
        };

        for (size_t i = 0; i < state_->spotHeal.items.size(); ++i) {
            const auto& item = state_->spotHeal.items[i];
            const auto& res = (*resolvedSpotHeal)[i];
            if (!item.active() || !res.active) continue;
            const RoiSubRect tRect = itemTargetRect(item, 4);
            if (tRect.empty() || !rectsOverlap(tRect, srcRect)) continue;
            const RoiSubRect sRect = itemSourceRect(item, res, finalWorkScale);
            if (sRect.empty() || rectContains(srcRect, sRect)) continue;
            SpotHealAuxPatch aux;
            status = buildPatchForItem(buildPatchForItem, i, sRect, 0, aux);
            if (status != RenderStatus::Ok) return status;
            auxPatchSet->patches.push_back(std::move(aux));
        }
    }

    if (local.inputType == RenderInputType::Raw) {
        image = extractImageSubRect(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, srcRect);
        if (image.width <= 0 || image.height <= 0) return RenderStatus::ProcessingError;
    } else if (needsFullDisplayLens) {
        image = extractImageSubRect(fullDisplayImage, srcRect);
    } else {
        status = loadBufferImageROI(local, srcRect, image, &colorSpace, &isLinear);
        if (status != RenderStatus::Ok) return status;
        fieldCaches_->lastRenderRendered = true;
        fieldCaches_->lastRenderWasRaw = false;
        fieldCaches_->lastRenderWasNormalX3f = false;
    }

    status = ensureLinear(image, colorSpace, &isLinear);
    if (status != RenderStatus::Ok) return status;
    checkProcessingCancellation();
    if (colorSpace == ColorSpace::SonyNative) return RenderStatus::Unsupported;

    const double tileWorkScale = computeWorkScale(srcRect);
    WaveletDenoiseAnalysisCache* tileWaveletAnalysis = nullptr;
    if (waveletActive) {
        status = ensureRoiWaveletAnalysis(tileWorkScale, tileWaveletAnalysis);
        if (status != RenderStatus::Ok) return status;
    }
    if (needsFullDisplayLens) {
        fullDisplayImage = ImageData{};
    }

    // Bound large intermediate ROI work patches (e.g. slight zoom on ultra-high-MP sensors)
    // while keeping strict 1:1 source pixels whenever close to or beyond 1:1 magnification.
    if (tileWorkScale < 0.999) {
        const uint32_t wW = std::max(1u, static_cast<uint32_t>(std::lround(image.width * tileWorkScale)));
        const uint32_t wH = std::max(1u, static_cast<uint32_t>(std::lround(image.height * tileWorkScale)));
        image = resizeBilinear(image, wW, wH);
    }

    const SubRectMap roiMap{
        canvasW, canvasH,
        double(srcRect.x0), double(srcRect.y0),
        double(srcRect.width()), double(srcRect.height())
    };

    if (waveletActive) {
        (void)c5Wavelet;
#if defined(SONY2FUJI_ENABLE_GLES)
        if (runtime_ && runtime_->filterContext && runtime_->glesRenderer) {
            void* dpy = runtime_->glesRenderer->glesDisplayHandle();
            void* ctx = runtime_->glesRenderer->glesContextHandle();
            void* surf = runtime_->glesRenderer->glesSurfaceHandle();
            if (dpy && ctx && surf &&
                (runtime_->filterContext->nativeDevice != dpy ||
                 runtime_->filterContext->nativeQueue != ctx ||
                 runtime_->filterContext->nativeSurface != surf)) {
                runtime_->filterContext->device.reset();
                runtime_->filterContext->eawDevice.reset();
                runtime_->filterContext->nativeDevice = dpy;
                runtime_->filterContext->nativeQueue = ctx;
                runtime_->filterContext->nativeSurface = surf;
            }
        }
#elif defined(SONY2FUJI_ENABLE_D3D11)
        if (runtime_ && runtime_->filterContext && runtime_->d3dRenderer) {
            void* dev = runtime_->d3dRenderer->d3d11DeviceHandle();
            void* ctx = runtime_->d3dRenderer->d3d11ContextHandle();
            if (dev && ctx &&
                (runtime_->filterContext->nativeDevice != dev ||
                 runtime_->filterContext->nativeQueue != ctx)) {
                runtime_->filterContext->device.reset();
                runtime_->filterContext->eawDevice.reset();
                runtime_->filterContext->nativeDevice = dev;
                runtime_->filterContext->nativeQueue = ctx;
            }
        }
#endif
        ScopedFilterContext filterScope(runtime_ ? runtime_->filterContext.get() : nullptr);
        checkProcessingCancellation();
        ColorConverter converter;
        converter.convertImage(image, colorSpace, ColorSpace::sRGB);
        WaveletDenoiseDiagnostics diagnostics;
        const auto mode = gpuPipeline ? GpuMode::Force : GpuMode::Off;
        lastGpuFilterOutcome() = {};
        auto wResult = applyWaveletDenoiseRoi(image, state_->waveletDenoise, *tileWaveletAnalysis,
            &diagnostics, mode);
        checkProcessingCancellation();
        if (wResult != ErrorCode::Success && mode == GpuMode::Force && gpuConfig_.mode != GpuMode::Off) {
            const auto filterOutcome = lastGpuFilterOutcome();
            fieldCaches_->gpuFallbackReason = fallbackReasonFromFault(
                filterOutcome.fault != GpuBackendFault::None
                    ? filterOutcome.fault
                    : GpuBackendFault::FilterError);
            fieldCaches_->gpuErrorDetail = filterOutcome.message;
        }
        const bool fallback = wResult != ErrorCode::Success &&
            wResult != ErrorCode::OutOfMemory &&
            gpuConfig_.mode == GpuMode::Auto;
        if (fallback) {
            gpuPipeline = false;
            wResult = applyWaveletDenoiseRoi(image, state_->waveletDenoise, *tileWaveletAnalysis,
                &diagnostics, GpuMode::Off);
            checkProcessingCancellation();
        }
        if (wResult != ErrorCode::Success) {
            if (wResult == ErrorCode::Unsupported && mode == GpuMode::Force) {
                fieldCaches_->unsupportedReason = UnsupportedReason::ForceGpu;
            }
            return mapErrorCode(wResult);
        }
        colorSpace = ColorSpace::sRGB;
    }

    RenderBackend renderedBackend = RenderBackend::Cpu;
    bool ranGpu = false;
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    if (gpuPipeline) {
        checkProcessingCancellation();
        RenderParams gpuLocal = local;
        gpuLocal.preserveSourceResolution = true;
        gpuLocal.roiMap = roiMap;
        if (basicToneActive) gpuLocal.basicToneField = basicField;
        if (state_->atmosphere.dehaze != 0.0f) gpuLocal.precomputedDehaze = dehazeState;
        if (state_->atmosphere.clarity != 0.0f) gpuLocal.precomputedClarity = clarityField;
        if (state_->filmOptics.active()) gpuLocal.precomputedFilmOptics = opticsField;
        if (spotHealActive) {
            gpuLocal.resolvedSpotHeal = resolvedSpotHeal;
            gpuLocal.spotHealAuxPatches = auxPatchSet;
        }
        if (localMasksNeedGuide && local.localMasks.active()) {
            gpuLocal.precomputedLocalMaskAnchors = localMaskAnchors.get();
        }
        const uint32_t tileW = static_cast<uint32_t>(image.width);
        const uint32_t tileH = static_cast<uint32_t>(image.height);
        ImageData rendered;
        GpuRenderOutcome outcome;
        RenderBackend candidateBackend = RenderBackend::Cpu;
#if defined(SONY2FUJI_ENABLE_METAL)
        candidateBackend = RenderBackend::Metal;
        outcome = renderPhotoMetalWithOutcome(image, colorSpace, gpuLocal, tileW, tileH, rendered);
#elif defined(SONY2FUJI_ENABLE_GLES)
        candidateBackend = RenderBackend::Gles;
        if (!runtime_->glesRenderer) runtime_->glesRenderer = std::make_unique<GlesPhotoRenderer>();
        auto syncGlesFilterCtx = [&]() {
            if (!runtime_->filterContext) return;
            void* dpy = runtime_->glesRenderer->glesDisplayHandle();
            void* ctx = runtime_->glesRenderer->glesContextHandle();
            void* surf = runtime_->glesRenderer->glesSurfaceHandle();
            if (dpy && ctx && surf &&
                (runtime_->filterContext->nativeDevice != dpy ||
                 runtime_->filterContext->nativeQueue != ctx ||
                 runtime_->filterContext->nativeSurface != surf)) {
                runtime_->filterContext->device.reset();
                runtime_->filterContext->eawDevice.reset();
                runtime_->filterContext->nativeDevice = dpy;
                runtime_->filterContext->nativeQueue = ctx;
                runtime_->filterContext->nativeSurface = surf;
            }
        };
        syncGlesFilterCtx();
        outcome = runtime_->glesRenderer->renderWithOutcome(image, colorSpace, gpuLocal, tileW, tileH, 0, rendered);
        syncGlesFilterCtx();
#elif defined(SONY2FUJI_ENABLE_D3D11)
        candidateBackend = RenderBackend::D3d11;
        if (!runtime_->d3dRenderer) runtime_->d3dRenderer = std::make_unique<D3D11PhotoRenderer>();
        outcome = runtime_->d3dRenderer->renderWithOutcome(image, colorSpace, gpuLocal, tileW, tileH, 0, rendered);
#endif
        if (outcome.succeeded()) {
            image = std::move(rendered);
            renderedBackend = candidateBackend;
            fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
            fieldCaches_->gpuErrorDetail.clear();
            ranGpu = true;
        } else {
            fieldCaches_->gpuFallbackReason = fallbackReasonFromFault(outcome.fault);
            fieldCaches_->gpuErrorDetail = outcome.message;
            if (outcome.failure == GpuFailureKind::OutOfMemory) return RenderStatus::OutOfMemory;
            if (outcome.failure == GpuFailureKind::LicenseRequired) return RenderStatus::LicenseRequired;
            if (outcome.failure == GpuFailureKind::Cancelled) return RenderStatus::Cancelled;
            if (gpuConfig_.mode == GpuMode::Force) {
                if (outcome.failure == GpuFailureKind::Unsupported) {
                    fieldCaches_->unsupportedReason = UnsupportedReason::ForceGpu;
                    return RenderStatus::Unsupported;
                }
                return RenderStatus::ProcessingError;
            }
        }
    }
#endif
    if (!ranGpu) {
        roiPass.roiMap = roiMap;
        roiPass.applyMatrix = colorSpace != ColorSpace::sRGB;
        roiPass.toSrgb = ColorConverter::getConversionMatrix(colorSpace, ColorSpace::sRGB);
        if (spotHealActive) {
            roiPass.resolvedSpotHeal = resolvedSpotHeal.get();
            roiPass.spotHealAuxPatches = auxPatchSet.get();
        }
        colorSpace = ColorSpace::sRGB;
        status = runCpuStageChain(image, local, roiPass);
        if (status != RenderStatus::Ok) return status;
    }

    image = applyGeometryROI(image, srcRect, canvasW, canvasH, state_->geometry, plan);
    if (image.width <= 0 || image.height <= 0) return RenderStatus::ProcessingError;
    checkProcessingCancellation();
    fieldCaches_->lastBackend = state_->geometry.active() ? RenderBackend::Cpu : renderedBackend;
    status = writeOutputBuffer(local, image, outBuffer);
    if (status == RenderStatus::Ok) {
        fieldCaches_->geometryWidth = nativeWidth;
        fieldCaches_->geometryHeight = nativeHeight;
        viewportCache_->viewportRoiResult.active = true;
        viewportCache_->viewportRoiResult.nativeX0 = static_cast<uint32_t>(plan.ox0);
        viewportCache_->viewportRoiResult.nativeY0 = static_cast<uint32_t>(plan.oy0);
        viewportCache_->viewportRoiResult.nativeX1 = static_cast<uint32_t>(plan.ox1);
        viewportCache_->viewportRoiResult.nativeY1 = static_cast<uint32_t>(plan.oy1);
        viewportCache_->viewportRoiResult.fullNativeWidth = nativeWidth;
        viewportCache_->viewportRoiResult.fullNativeHeight = nativeHeight;
    }
    return status;
}

} // namespace sony2fuji
