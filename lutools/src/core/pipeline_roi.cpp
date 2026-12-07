#include "core/pipeline_viewport_cache.h"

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
    const bool localMasksNeedGuide = state_->localMasks.needsGuide();
    const bool needGuides = basicToneActive || state_->atmosphere.dehaze != 0.0f ||
        state_->atmosphere.clarity != 0.0f || state_->filmOptics.active() || localMasksNeedGuide;

    int halo = state_->geometry.active() ? 4 : 2;
    if (state_->defringe.active()) halo += 4;
    if (waveletActive) halo += 96;
    if (chromaMode != 0) halo += 32;
    if (local.noiseReduction > 0.0f || local.sharpening > 0.0f) halo += 16;
    if (state_->atmosphere.texture != 0.0f) halo += 14;
    if (state_->sharpenV2.luminanceV2 && local.sharpening > 0.0f) halo += 12;
    halo += computeLocalMaskRoiHalo(state_->localMasks, canvasW, canvasH);

    const auto srcRect = computeGeometrySourceBounds(canvasW, canvasH, state_->geometry,
        plan.ox0, plan.oy0, plan.ox1, plan.oy1, halo);
    if (srcRect.empty()) return RenderStatus::InvalidArgument;

    const bool needsFullDisplayLens = local.inputType == RenderInputType::DisplayBuffer &&
        state_->hasDisplayLensMetadata && state_->lensCorrection.active();

    if (local.inputType == RenderInputType::Raw) {
        image = extractImageSubRect(rawCache_->rawCache.data(), rawCache_->rawCache.width, rawCache_->rawCache.height, srcRect);
        if (image.width <= 0 || image.height <= 0) return RenderStatus::ProcessingError;
    } else if (needsFullDisplayLens) {
        RenderStatus status = loadBufferImage(local, image, &colorSpace, &isLinear);
        if (status != RenderStatus::Ok) return status;
        fieldCaches_->lastRenderRendered = true;
        fieldCaches_->lastRenderWasRaw = false;
        fieldCaches_->lastRenderWasNormalX3f = false;
        status = ensureLinear(image, colorSpace, &isLinear);
        if (status != RenderStatus::Ok) return status;
        ensureLensDatabase();
        fieldCaches_->lensReport = applyDisplayLensCorrection(image, state_->lensDatabase,
            state_->displayLensMetadata, state_->lensCorrection, state_->displayLensOrientation);
        if (needGuides) {
            const int longest = std::max(image.width, image.height);
            if (longest > 1024) {
                const double gs = 1024.0 / double(longest);
                guideSeed = resizeBilinear(image,
                    std::max(1u, static_cast<uint32_t>(std::lround(image.width * gs))),
                    std::max(1u, static_cast<uint32_t>(std::lround(image.height * gs))));
            } else {
                guideSeed = image;
            }
            ColorConverter().convertImage(guideSeed, colorSpace, ColorSpace::sRGB);
        }
        image = extractImageSubRect(image, srcRect);
    } else {
        RenderStatus status = loadBufferImageROI(local, srcRect, image, &colorSpace, &isLinear);
        if (status != RenderStatus::Ok) return status;
        fieldCaches_->lastRenderRendered = true;
        fieldCaches_->lastRenderWasRaw = false;
        fieldCaches_->lastRenderWasNormalX3f = false;
    }

    RenderStatus status = RenderStatus::Ok;
    const ColorSpace rawColorSpace = colorSpace;
    const bool rawIsLinear = isLinear;
    status = ensureLinear(image, colorSpace, &isLinear);
    if (status != RenderStatus::Ok) return status;
    checkProcessingCancellation();
    if (colorSpace == ColorSpace::SonyNative) return RenderStatus::Unsupported;
    const uint64_t sourceIdentityKey = computeSourceIdentityKey(local, colorSpace, isLinear);
    syncSourceIdentityKey(sourceIdentityKey);
    const uint64_t guideAppearanceKey = computeGuideAppearanceKey(local, wb, exposure);

    // Bound large intermediate ROI work patches (e.g. slight zoom on ultra-high-MP sensors)
    // while keeping strict 1:1 source pixels whenever close to or beyond 1:1 magnification.
    const double outScaleX = double(plan.outputWidth) / double(plan.nativeWidth());
    const double outScaleY = double(plan.outputHeight) / double(plan.nativeHeight());
    const double uniformOutScale = std::min(1.0, std::max(outScaleX, outScaleY));
    if (uint64_t(image.width) * uint64_t(image.height) > 6000000ULL && uniformOutScale < 0.999) {
        const double workScale = std::clamp(std::max(uniformOutScale * 1.15, 0.25), 0.25, 1.0);
        if (workScale < 0.999) {
            const uint32_t wW = std::max(1u, static_cast<uint32_t>(std::lround(image.width * workScale)));
            const uint32_t wH = std::max(1u, static_cast<uint32_t>(std::lround(image.height * workScale)));
            image = resizeBilinear(image, wW, wH);
        }
    }

    auto basicField = std::make_shared<BasicToneV3Field>();
    auto localMaskAnchors = std::make_shared<LocalMaskPreparedAnchors>();
    auto dehazeState = std::make_shared<DehazeAnalysis>();
    auto clarityField = std::make_shared<ClarityField>();
    auto opticsField = std::make_shared<FilmOpticsField>();
    local.lut = lut;
    local.dcp = dcp;
    local.relativeWB = wb;
    local.effects = state_->photoEffects;
    local.filmOptics = state_->filmOptics;
    local.atmosphere = state_->atmosphere;
    local.dehazeCache = &fieldCaches_->dehazeAnalysis;
    local.clarityCache = &fieldCaches_->clarityField;
    local.chromaDenoise = chromaMode;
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
        uint64_t sh = 14695981039346656037ULL;
        hashPod(sh, &local.spotHeal.items, 0);
        uint32_t sCount = static_cast<uint32_t>(local.spotHeal.items.size());
        hashPod(sh, &sCount, sizeof(sCount));
        for (const auto& it : local.spotHeal.items) {
            hashPod(sh, &it.mode, sizeof(it.mode));
            hashPod(sh, &it.shape, sizeof(it.shape));
            hashPod(sh, &it.enabled, sizeof(it.enabled));
            hashPod(sh, &it.radius, sizeof(it.radius));
            hashPod(sh, &it.feather, sizeof(it.feather));
            hashPod(sh, &it.opacity, sizeof(it.opacity));
            hashPod(sh, &it.target, sizeof(it.target));
            hashPod(sh, &it.source, sizeof(it.source));
            uint32_t pCount = static_cast<uint32_t>(it.points.size());
            hashPod(sh, &pCount, sizeof(pCount));
            if (pCount > 0u) {
                hashPod(sh, it.points.data(), pCount * sizeof(it.points[0]));
            }
        }
        k.spotHealHash = sh;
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
        return k;
    };

    if (needGuides) {
        const bool otherGuidesNeeded = basicToneActive || state_->atmosphere.dehaze != 0.0f ||
            state_->atmosphere.clarity != 0.0f || state_->filmOptics.active();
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
            guidePass.localMaskAnchorsOut = localMaskAnchors.get();
            const int guideW = guideImage.width;
            const int guideH = guideImage.height;
            status = runCpuStageChain(guideImage, guideParams, guidePass);
            if (status != RenderStatus::Ok) return status;
            if (localMasksNeedGuide) {
                fieldCaches_->localMaskCache.store(makeLocalMaskCacheKey(guideW, guideH), *localMaskAnchors);
            }
        }
        roiPass.localMaskAnchors = localMaskAnchors.get();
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
        ImageData rawNoiseCopy;
        if (local.inputType == RenderInputType::Raw && !rawCache_->rawCache.empty()) {
            rawNoiseCopy = rawCache_->rawCache.toImageData();
        }
        const ImageData* noiseSource = !rawNoiseCopy.pixels.empty() ? &rawNoiseCopy : nullptr;
        const auto mode = gpuPipeline ? GpuMode::Force : GpuMode::Off;
        lastGpuFilterOutcome() = {};
        auto wResult = applyWaveletDenoise(image, state_->waveletDenoise, &diagnostics,
            mode, nullptr, "", nullptr, colorSpace, noiseSource);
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
            wResult = applyWaveletDenoise(image, state_->waveletDenoise, &diagnostics,
                GpuMode::Off, nullptr, "", nullptr, colorSpace, noiseSource);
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
        if (needGuides && local.localMasks.active()) gpuLocal.precomputedLocalMaskAnchors = localMaskAnchors.get();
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
