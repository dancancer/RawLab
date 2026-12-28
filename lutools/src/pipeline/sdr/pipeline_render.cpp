#include "pipeline/sdr/pipeline_field_caches.h"
#include "domain/geometry/display_lens_correction.h"
#include "codecs/raster/image_header_probe.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "base/hdr_sdr_bridge.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_state.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"
#include "codecs/raw/white_balance.h"
#include "sony2fuji/dcp_look.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace sony2fuji {
namespace {

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
constexpr bool kGpuBackendCompiled = true;
#else
constexpr bool kGpuBackendCompiled = false;
#endif
#if defined(SONY2FUJI_ENABLE_METAL)
constexpr bool kMetalGeometrySupported = true;
#else
constexpr bool kMetalGeometrySupported = false;
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
constexpr bool kD3D11GeometrySupported = true;
#else
constexpr bool kD3D11GeometrySupported = false;
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
constexpr bool kGlesGeometrySupported = true;
#else
constexpr bool kGlesGeometrySupported = false;
#endif

void computeEffectiveWbAndExposure(
    const RenderParams& local,
    bool displayInput,
    RGB& wb,
    float& exposure
) {
    exposure = std::pow(2.0f, local.exposureEV) * local.brightness;
    wb = RGB(1.0f, 1.0f, 1.0f);
    if (local.wbMode == RenderWhiteBalanceMode::Relative) {
        wb = hdrRelativeWhiteBalance(local.temperature, local.tint);
    } else if (local.wbMode != RenderWhiteBalanceMode::Temperature || displayInput) {
        const auto reference = whiteBalanceForTempTint(6500.0f, 0.0f);
        const auto selected = whiteBalanceForTempTint(local.temperature, local.tint);
        wb = RGB(
            reference.r / std::max(selected.r, 1e-4f),
            reference.g / std::max(selected.g, 1e-4f),
            reference.b / std::max(selected.b, 1e-4f)
        );
        wb.r /= wb.g;
        wb.b /= wb.g;
        wb.g = 1.0f;
    }
    if ((local.inputType == RenderInputType::Buffer || displayInput) &&
        local.wbMode == RenderWhiteBalanceMode::Custom) {
        wb.r *= local.wbMul[0] / local.wbMul[1];
        wb.b *= local.wbMul[2] / local.wbMul[1];
    }
}

}

PipelineRenderEngine::PipelineRenderEngine(
    Pipeline& pipeline,
    const RenderParams& params,
    OwnedPixelBuffer* outBuffer,
    ImageData* preHsl,
    std::shared_ptr<LUT3D> previewLut,
    MigrationFrame* migrationFrame,
    ImageData* outImage
)
    : pipeline_(pipeline),
      params_(params),
      outBuffer_(outBuffer),
      preHsl_(preHsl),
      previewLut_(std::move(previewLut)),
      migrationFrame_(migrationFrame),
      outImage_(outImage) {}

RenderStatus PipelineRenderEngine::preflightAndResolveSource() {
    auto& state = *pipeline_.state_;
    auto& rawCache = *pipeline_.rawCache_;
    auto& viewport = *pipeline_.viewportCache_;
    auto& caches = *pipeline_.fieldCaches_;

    caches.x3fError.clear();
    caches.unsupportedReason = UnsupportedReason::None;
    caches.gpuFallbackReason = GpuFallbackReason::None;
    caches.gpuExecution = {};
    caches.gpuErrorDetail.clear(); caches.processingErrorDetail.clear();
    checkProcessingCancellation();
    if (state.hasCommittedEditState && state.committedEditState.isHdr) {
        return RenderStatus::InvalidArgument;
    }
    caches.geometryWidth = caches.geometryHeight = 0;
    viewport.viewportRoiResult = {};

    RenderStatus status = validateRenderParams(params_, outBuffer_ != nullptr || outImage_ != nullptr);
    if (status != RenderStatus::Ok) return status;

    status = validateRenderParamsSize(params_);
    if (status != RenderStatus::Ok) return status;

    status = validateRenderOutputFormat(params_);
    if (status != RenderStatus::Ok) return status;

    local_ = params_;
    if (local_.inputType == RenderInputType::DisplayBuffer &&
        local_.wbMode == RenderWhiteBalanceMode::Camera &&
        local_.temperature == 6500.0f &&
        local_.tint == 0.0f &&
        state.rasterRelativeWbActive) {
        local_.wbMode = RenderWhiteBalanceMode::Relative;
        local_.temperature = state.rasterRelativeTemp;
        local_.tint = state.rasterRelativeTint;
    }
    if (state.toneCurve.custom() && local_.toneCurve != 0.0f) return RenderStatus::InvalidArgument;

    cpuAnalysis_ = preHsl_ != nullptr;
    effectiveGpuMode_ = cpuAnalysis_ ? GpuMode::Off : pipeline_.gpuConfig_.mode;
    normalX3f_ = local_.inputType == RenderInputType::Raw &&
        Pipeline::isNormalX3f(local_.inputPath.c_str(), state.x3fMode);
    displayInput_ = local_.inputType == RenderInputType::DisplayBuffer || normalX3f_;
    useAI_ = pipeline_.aiEnabled();
    if (useAI_ && local_.inputType != RenderInputType::Raw) return RenderStatus::Unsupported;
    if (local_.inputType != RenderInputType::Raw) {
        caches.lensReport = {};
        if (state.lensCorrection.active()) caches.lensReport.state = LensCorrectionState::UnsupportedInput;
    }
    const bool unsupportedDisplayLens = state.lensCorrection.active() &&
        (normalX3f_ || !state.hasDisplayLensMetadata);
    chromaMode_ = useAI_ ? 0 : state.chromaDenoise;
    effectiveFilmOptics_ =
        (state.hasCommittedEditState || !state.filmOptics.isDefault() || local_.filmOptics.isDefault())
            ? state.filmOptics : local_.filmOptics;
    effectiveAnalog_ = analogOptionsForRender(
        (state.hasCommittedEditState || !state.analog.isDefault() || local_.analog.isDefault())
            ? state.analog : local_.analog);
    basicV3_ = usesBasicV3Controls(state.processingVersion);
    basicTone_ = BasicToneV3{-local_.highlights, local_.shadows};

    features_.wavelet = !useAI_ && state.waveletDenoise.active();
    features_.chromaDenoise = chromaMode_ != 0;
    features_.effects = state.photoEffects.active();
    features_.filmOptics = effectiveFilmOptics_.active();
    features_.analog = effectiveAnalog_.active();
    features_.hsl = state.hsl.active();
    features_.toneControls = state.toneControls.active();
    features_.atmosphere = state.atmosphere.active();
    features_.basicTone = basicV3_ && basicTone_.active();
    features_.basicControls = basicV3_ && (basicTone_.active() || local_.contrast != 1.0f || features_.toneControls);
    features_.colorGrading = state.colorGrading.active();
    features_.calibration = state.cameraCalibration.active();
    features_.bwMixer = state.bwMixer.active();
    features_.pointColor = state.pointColor.active();
    features_.selectiveColor = state.selectiveColor.active();
    features_.geometry = state.geometry.active();
    features_.masterCurve = state.toneCurve.active();
    features_.channelCurves = std::any_of(state.channelCurves.begin(), state.channelCurves.end(),
        [](const auto& curve) { return curve.active(); });
    features_.defringe = state.defringe.active();
    features_.sharpenV2Luminance = state.sharpenV2.luminanceV2 && local_.sharpening > 0.0f;
    features_.spotHeal = state.spotHeal.active();
    features_.localMasks = state.localMasks.active();

    previewToBuffer_ = local_.intent == RenderIntent::Preview &&
        (local_.outputTarget == RenderOutputTarget::Buffer ||
         local_.outputTarget == RenderOutputTarget::GpuSurface);
    if (viewport.viewportRoi.enabled && local_.outputTarget == RenderOutputTarget::GpuSurface &&
        !preHsl_ && !migrationFrame_) {
        if (pipeline_.gpuConfig_.mode == GpuMode::Force) {
            caches.unsupportedReason = UnsupportedReason::ForceGpu;
        } else {
            caches.gpuFallbackReason = GpuFallbackReason::UnsupportedCapability;
        }
        caches.gpuErrorDetail = "Viewport ROI tiling is not supported for direct GPU surface output";
        return RenderStatus::Unsupported;
    }
    roiActive_ = viewport.viewportRoi.enabled && local_.outputTarget == RenderOutputTarget::Buffer &&
        previewToBuffer_ && !preHsl_ && !migrationFrame_;
    c5Wavelet_ = features_.wavelet && usesC5Denoise(state.waveletDenoise.processingVersion);

    admissionFacts_.gpuMode = pipeline_.gpuConfig_.mode;
    admissionFacts_.cpuAnalysis = cpuAnalysis_;
    admissionFacts_.gpuBackendCompiled = kGpuBackendCompiled;
#if defined(SONY2FUJI_ENABLE_METAL)
    admissionFacts_.analogGpuSupported = analogSupportsMetalGpu();
#elif defined(SONY2FUJI_ENABLE_GLES)
    admissionFacts_.analogGpuSupported = analogSupportsGlesGpu();
#elif defined(SONY2FUJI_ENABLE_D3D11)
    admissionFacts_.analogGpuSupported = analogSupportsD3d11Gpu();
#else
    admissionFacts_.analogGpuSupported = false;
#endif
    admissionFacts_.displayInput = displayInput_;
    admissionFacts_.normalX3f = normalX3f_;
    admissionFacts_.rawNoiseReduction = state.rawNoiseReduction != 0;
    admissionFacts_.unsupportedDisplayLens = unsupportedDisplayLens;
    admissionFacts_.features = features_;
    admissionFacts_.masterCurveGpuSupported = state.toneCurve.gpuSupported();
    admissionFacts_.channelCurvesGpuSupported = std::all_of(state.channelCurves.begin(), state.channelCurves.end(),
        [](const auto& curve) { return curve.gpuSupported(); });
    admissionFacts_.localMaskCurveGpuSupported = state.localMasks.gpuSupported();
    admissionFacts_.c5Wavelet = c5Wavelet_;
    admissionFacts_.c5WaveletGpuSupported = kGpuBackendCompiled && waveletDenoiseAvailable();
    admissionFacts_.roiActive = roiActive_;
    admissionFacts_.geometryGpuSupported =
        (kMetalGeometrySupported || kD3D11GeometrySupported || kGlesGeometrySupported) && !roiActive_;

    admission_ = admitGpuBeforeLook(admissionFacts_);
    caches.gpuFallbackReason = admission_.fallbackReason;
    if (admission_.unsupported) {
        caches.unsupportedReason = admission_.unsupportedReason;
        if (admission_.x3fError != X3fAdmissionError::None) caches.x3fError = x3fAdmissionErrorText(admission_.x3fError);
        if (!admission_.rejectedAtInput) caches.lastBackend = RenderBackend::Cpu;
        return RenderStatus::Unsupported;
    }

    local_.lutStrength = clampFloat(local_.lutStrength, 0.0f, 2.0f);
    caches.lastBackend = RenderBackend::Cpu;
    viewportPreview_ = viewport.viewportPreview && previewToBuffer_ && !roiActive_;
    fastWavelet_ = !features_.neighborhood() && !features_.geometry && features_.wavelet && !features_.effects &&
        !features_.filmOptics && !features_.analog && chromaMode_ == 0 && viewport.interactivePreview &&
        local_.intent == RenderIntent::Preview &&
        (local_.outputTarget == RenderOutputTarget::Buffer ||
         local_.outputTarget == RenderOutputTarget::GpuSurface);

    if (needsSourceSizePreflight(local_)) {
        uint32_t sourceWidth = local_.inputWidth;
        uint32_t sourceHeight = local_.inputHeight;
        bool hasSourceSize = local_.inputType != RenderInputType::Raw;
        if (!hasSourceSize) {
            const bool legacySonyCrop = sony2fuji::usesLegacySonyCrop(state.processingVersion);
            std::string baseSourceKey;
            if (buildRawSourceIdentityKey(local_.inputPath.c_str(), legacySonyCrop, baseSourceKey)) {
                const std::string probeKey = baseSourceKey + ":x3f:" + std::to_string(static_cast<int>(state.x3fMode));
                if (rawCache.probedHeaderKey != probeKey) {
                    uint32_t probedW = 0, probedH = 0;
                    const auto probeRes = probeInputHeaderSize(
                        local_.inputPath.c_str(), legacySonyCrop, state.x3fMode, probedW, probedH);
                    if (probeRes != ProbeSizeResult::OpenFailed) {
                        rawCache.probedHeaderKey = probeKey;
                        rawCache.probedHeaderResult = probeRes;
                        rawCache.probedHeaderWidth = probedW;
                        rawCache.probedHeaderHeight = probedH;
                    }
                }
                if (rawCache.probedHeaderKey == probeKey && rawCache.probedHeaderResult == ProbeSizeResult::Probed) {
                    sourceWidth = rawCache.probedHeaderWidth;
                    sourceHeight = rawCache.probedHeaderHeight;
                    hasSourceSize = true;
                }
            }
        }
        if (hasSourceSize) {
            if (sourceWidth > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
                sourceHeight > static_cast<uint32_t>(std::numeric_limits<int32_t>::max())) {
                return RenderStatus::InvalidArgument;
            }
            const auto native = geometryOutputSize(
                static_cast<int>(sourceWidth), static_cast<int>(sourceHeight), state.geometry);
            uint32_t targetWidth = 0, targetHeight = 0;
            status = computeTargetSize(local_, static_cast<uint32_t>(native.first), static_cast<uint32_t>(native.second),
                &targetWidth, &targetHeight);
            if (status != RenderStatus::Ok) return status;
        }
    }

    return RenderStatus::Ok;
}

RenderStatus PipelineRenderEngine::loadLookAndAdmitGpu() {
    auto& caches = *pipeline_.fieldCaches_;

    const bool useLut = !effectiveAnalog_.filmEnabled && !local_.lutPath.empty() && local_.lutStrength > 0.0f;
    if (useLut) {
        if (previewLut_) {
            lut_ = std::move(previewLut_);
        } else if (LUTParser::detectFormat(local_.lutPath) == "rlook") {
            dcp_ = DcpLook::loadCached(local_.lutPath);
            if (!dcp_) return RenderStatus::Unsupported;
        } else {
            const RenderStatus status = loadLUT(local_.lutPath.c_str(), &lut_);
            if (status != RenderStatus::Ok) return status;
            if (!lut_->isPhotoLUT()) return RenderStatus::Unsupported;
        }
    }

    contractCPU_ = lut_ && lut_->requiresCPU();
    GpuLookTraits lookTraits;
    lookTraits.dcpLook = dcp_ != nullptr;
    lookTraits.lutRequiresCpu = contractCPU_;
    admission_ = admitGpuAfterLook(admissionFacts_, admission_, lookTraits);
    caches.gpuFallbackReason = admission_.fallbackReason;
    if (admission_.unsupported) {
        caches.unsupportedReason = admission_.unsupportedReason;
        return RenderStatus::Unsupported;
    }
    sessionGpuPipeline_ = admission_.sessionGpuPipeline;
    gpuPipeline_ = admission_.gpuPipeline;
    checkProcessingCancellation();

    computeEffectiveWbAndExposure(local_, displayInput_, wb_, exposure_);
    return RenderStatus::Ok;
}

RenderStatus PipelineRenderEngine::prepareWorkingPixelsAndFieldCaches() {
    auto& state = *pipeline_.state_;
    auto& rawCache = *pipeline_.rawCache_;
    auto& viewport = *pipeline_.viewportCache_;
    auto& caches = *pipeline_.fieldCaches_;
    auto* runtime = pipeline_.runtime_.get();

    const bool waveletActive = features_.wavelet;
    const bool atmosphereActive = features_.atmosphere;
    const bool basicToneActive = features_.basicTone;
    const bool neighborhoodActive = features_.neighborhood();
    const bool geometryActive = features_.geometry;

    RenderStatus status = RenderStatus::Ok;
    bool hasWaveletWbMatrix = false;
    ColorConverter::Matrix3x3 waveletWbMatrix{};
    if (local_.inputType == RenderInputType::Raw) {
        bool wbMatrixShortcutUsed = false;
        if (viewport.interactivePreview && viewportPreview_ && previewToBuffer_ &&
            !roiActive_ && !normalX3f_ && !useAI_ &&
            !rawCache.rawDisplayReferred && !rawCache.rawCache.empty() && rawCache.rawCacheWbValid &&
            (rawCache.rawProcessor || rawCache.hasCachedRawWb) &&
            local_.wbMode != RenderWhiteBalanceMode::Auto &&
            rawCache.rawNativeSize.first > 0 && rawCache.rawNativeSize.second > 0) {
            std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
            const bool keysOk = pipeline_.buildRawCacheWbKeys(local_, baseSourceKey, fileKey, wbBaseKey, previewExposureKey);
            const bool cachedHalfSize = std::pair{rawCache.rawCache.width, rawCache.rawCache.height} != rawCache.rawNativeSize;
            const std::string fullPreviewExposureKey = previewExposureKey + ":full";
            const std::string halfPreviewExposureKey = previewExposureKey + ":half";
            const bool exposureOk = !matchesEmbeddedPreview(state.rawExposureMode) ||
                (rawCache.rawCacheAnchoredPreview &&
                 (local_.wbMode == RenderWhiteBalanceMode::Camera || local_.wbMode == RenderWhiteBalanceMode::Temperature) &&
                 (rawCache.previewExposureKey == fullPreviewExposureKey ||
                  rawCache.previewExposureKey == halfPreviewExposureKey));
            if (keysOk && wbBaseKey == rawCache.rawCacheWbBaseKey && exposureOk) {
                bool sizeOk = !cachedHalfSize;
                if (!sizeOk) {
                    int reqW = 0, reqH = 0;
                    sizeOk = computeRequiredViewportSourceSize(
                        rawCache.rawNativeSize.first, rawCache.rawNativeSize.second, reqW, reqH) &&
                        reqW <= rawCache.rawCache.width && reqH <= rawCache.rawCache.height;
                }
                if (sizeOk) {
                    bool hasMatrix = false;
                    ColorConverter::Matrix3x3 mat{};
                    if (computeWbShortcutMatrix(hasMatrix, mat)) {
                        if (hasMatrix) {
                            if (waveletActive) {
                                hasWaveletWbMatrix = true;
                                waveletWbMatrix = mat;
                            } else {
                                local_.hasCustomToSrgb = true;
                                local_.customToSrgb = mat;
                            }
                        }
                        wbMatrixShortcutUsed = true;
                    }
                }
            }
        }
        if (wbMatrixShortcutUsed) {
            image_.width = rawCache.rawCache.width;
            image_.height = rawCache.rawCache.height;
            colorSpace_ = ColorSpace::AdobeRGB;
            isLinear_ = true;
            caches.lensReport = caches.rawLensReport;
            status = RenderStatus::Ok;
        } else {
            const bool coldInteractiveHalf = canUseColdInteractiveHalfSizeRaw();
            const bool allowViewportHalf = !coldInteractiveHalf && canUseViewportHalfSizeRaw();
            const bool forceFullRes = !coldInteractiveHalf && !allowViewportHalf &&
                (geometryActive || atmosphereActive ||
                 (basicToneActive && !(viewport.interactivePreview && viewportPreview_)));
            status = pipeline_.loadRawImage(local_, image_, &colorSpace_, &isLinear_, false, true,
                forceFullRes, allowViewportHalf, coldInteractiveHalf);
            if (status == RenderStatus::Ok && viewportPreview_ &&
                std::pair{image_.width, image_.height} != rawCache.rawNativeSize) {
                int reqW = 0, reqH = 0;
                if (!computeRequiredViewportSourceSize(rawCache.rawNativeSize.first, rawCache.rawNativeSize.second, reqW, reqH) ||
                    reqW > image_.width || reqH > image_.height) {
                    status = pipeline_.loadRawImage(local_, image_, &colorSpace_, &isLinear_, false, true, true, false);
                }
            }
            if (status == RenderStatus::Ok && !viewportPreview_ && (!gpuPipeline_ || waveletActive)) {
                const bool large = rawCache.rawCache.byteSize() > WaveletRenderCache::defaultPreviewBudget;
                const bool reloadableWavelet = waveletActive &&
                    !usesC5Denoise(state.waveletDenoise.processingVersion);
                if (large && !previewToBuffer_ && !state.retainCachesAcrossExactRender && !reloadableWavelet && !preHsl_) {
                    image_ = rawCache.rawCache.toImageData();
                    rawCache.rawCache.reset();
                    viewport.clearViewportRawCache();
                    if (runtime) runtime->releaseGpuSourceCaches();
                } else {
                    image_ = rawCache.rawCache.toImageData();
                }
            }
        }
    } else {
        if (!rawCache.rawCache.empty() || !viewport.viewportRawCache.empty() || !rawCache.rawKey.empty()) {
            rawCache.resetDecodedRawCache();
            rawCache.resetProcessorAndWbValidity();
            caches.basicToneFieldCache = {};
            caches.spotHealCache.reset();
            caches.localMaskCache.reset();
            caches.lastSourceIdentityKey = 0;
            viewport.clearViewportRawCache();
            if (runtime) {
                runtime->releaseGpuSourceCaches();
                runtime->releaseGpuWorkspaces();
            }
        }
        status = Pipeline::loadBufferImage(local_, image_, &colorSpace_, &isLinear_);
    }
    if (status != RenderStatus::Ok) return status;

    caches.lastRenderRendered = true;
    caches.lastRenderWasRaw = local_.inputType == RenderInputType::Raw;
    caches.lastRenderWasNormalX3f = normalX3f_;
    rawCache.hasHdrCaptureSharpeningReport = false;
    status = ensureLinear(image_, colorSpace_, &isLinear_);
    if (status != RenderStatus::Ok) return status;
    if (local_.inputType == RenderInputType::DisplayBuffer && state.hasDisplayLensMetadata) {
        pipeline_.ensureLensDatabase();
        caches.lensReport = applyDisplayLensCorrection(image_, state.lensDatabase,
            state.displayLensMetadata, state.lensCorrection, state.displayLensOrientation);
    }
    checkProcessingCancellation();
    if (colorSpace_ == ColorSpace::SonyNative) return RenderStatus::Unsupported;
    pipeline_.syncSourceIdentityKey(
        pipeline_.computeSourceIdentityKey(local_, colorSpace_, isLinear_));
    pipeline_.syncPhotoIdentityKey(
        pipeline_.computePhotoIdentityKey(local_, colorSpace_, isLinear_));

    const auto [canvasWidth, canvasHeight] = viewportPreview_ && local_.inputType == RenderInputType::Raw
        ? rawCache.rawNativeSize : std::pair{image_.width, image_.height};
    atmosphereSourceWidth_ = canvasWidth;
    atmosphereSourceHeight_ = canvasHeight;
    const auto native = geometryOutputSize(canvasWidth, canvasHeight, state.geometry);
    nativeWidth_ = static_cast<uint32_t>(native.first);
    nativeHeight_ = static_cast<uint32_t>(native.second);
    if ((neighborhoodActive || geometryActive) && local_.intent == RenderIntent::Preview &&
        local_.previewLongEdge > 0) {
        local_.previewLongEdge = std::min(local_.previewLongEdge, std::max(nativeWidth_, nativeHeight_));
    }
    status = computeTargetSize(local_, nativeWidth_, nativeHeight_, &targetWidth_, &targetHeight_);
    if (status != RenderStatus::Ok) return status;

    bool resizedViewportRaw = false;
    bool deferredWaveletRawCopy = false;
    if (viewportPreview_) {
        uint32_t width = targetWidth_, height = targetHeight_;
        if (neighborhoodActive && width >= nativeWidth_ && height >= nativeHeight_) {
            viewportPreview_ = false;
            if (local_.inputType == RenderInputType::Raw) {
                if (gpuPipeline_ && !waveletActive) {
                    gpuSourceIsFullRaw_ = true;
                } else {
                    image_ = rawCache.rawCache.toImageData();
                }
            }
        } else {
            const int srcWidth = local_.inputType == RenderInputType::Raw ? rawCache.rawCache.width : image_.width;
            const int srcHeight = local_.inputType == RenderInputType::Raw ? rawCache.rawCache.height : image_.height;
            std::pair<int, int> sourceSize;
            if (geometryActive) {
                sourceSize = geometryViewportSourceSize(srcWidth, srcHeight, state.geometry, width, height);
            } else {
                const double scale = std::min({1.0, double(srcWidth) / width, double(srcHeight) / height});
                width = std::max(1u, static_cast<uint32_t>(std::lround(width * scale)));
                height = std::max(1u, static_cast<uint32_t>(std::lround(height * scale)));
                sourceSize = {static_cast<int>(width), static_cast<int>(height)};
            }
            local_.previewLongEdge = 0;
            local_.sizeMode = RenderSizeMode::Exact;
            local_.targetWidth = width;
            local_.targetHeight = height;
            if (sourceSize.first != srcWidth || sourceSize.second != srcHeight) {
                if (local_.inputType == RenderInputType::Raw) {
                    if (!viewport.acquireViewportRawResize(rawCache.rawCache, sourceSize.first, sourceSize.second, runtime)) {
                        return RenderStatus::OutOfMemory;
                    }
                    resizedViewportRaw = true;
                    if (gpuPipeline_ && !waveletActive) {
                        image_.width = viewport.viewportRawCache.width;
                        image_.height = viewport.viewportRawCache.height;
                        image_.pixels.clear();
                        gpuSourceIsViewportRaw_ = true;
                    } else if (waveletActive) {
                        image_.width = viewport.viewportRawCache.width;
                        image_.height = viewport.viewportRawCache.height;
                        image_.pixels.clear();
                        deferredWaveletRawCopy = true;
                    } else {
                        image_ = viewport.viewportRawCache.toImageData();
                    }
                } else {
                    auto reduced = resizeBilinear(image_, static_cast<uint32_t>(sourceSize.first),
                        static_cast<uint32_t>(sourceSize.second));
                    if (c5Wavelet_) {
                        viewportNoiseSource_ = std::move(image_);
                        waveletNoiseSource_ = &viewportNoiseSource_;
                    }
                    image_ = std::move(reduced);
                }
            } else if (local_.inputType == RenderInputType::Raw) {
                if (gpuPipeline_ && !waveletActive) {
                    image_.width = rawCache.rawCache.width;
                    image_.height = rawCache.rawCache.height;
                    image_.pixels.clear();
                    gpuSourceIsFullRaw_ = true;
                } else if (waveletActive) {
                    image_.width = rawCache.rawCache.width;
                    image_.height = rawCache.rawCache.height;
                    image_.pixels.clear();
                    deferredWaveletRawCopy = true;
                } else {
                    image_ = rawCache.rawCache.toImageData();
                }
            }
        }
    } else {
        if (!previewToBuffer_) viewport.clearViewportRawCache();
        gpuSourceIsFullRaw_ = local_.inputType == RenderInputType::Raw && !waveletActive && gpuPipeline_;
    }

    if (waveletActive) {
        checkProcessingCancellation();
        auto materializeDeferredWaveletRaw = [&]() {
            if (!deferredWaveletRawCopy) return;
            image_ = resizedViewportRaw ? viewport.viewportRawCache.toImageData() : rawCache.rawCache.toImageData();
            deferredWaveletRawCopy = false;
        };
        if (fastWavelet_) {
            uint32_t width = 0, height = 0;
            status = computeTargetSize(local_, static_cast<uint32_t>(image_.width), static_cast<uint32_t>(image_.height), &width, &height);
            if (status != RenderStatus::Ok) return status;
            if (width != static_cast<uint32_t>(image_.width) || height != static_cast<uint32_t>(image_.height)) {
                materializeDeferredWaveletRaw();
                image_ = resizeBilinear(image_, width, height);
            }
        }
        const bool cacheable = local_.inputType == RenderInputType::Raw && (!fastWavelet_ || viewportPreview_);
        uint32_t baselineBits = 0;
        static_assert(sizeof(baselineBits) == sizeof(rawCache.baselineEv));
        std::memcpy(&baselineBits, &rawCache.baselineEv, sizeof(baselineBits));
        const auto waveletKey = rawCache.rawKey + ":baseline:" + std::to_string(baselineBits) + (viewportPreview_ ? ":viewport:" +
            std::to_string(image_.width) + "x" + std::to_string(image_.height) : "");
        auto* entry = cacheable ? &caches.waveletCache.select(waveletKey, viewportPreview_) : nullptr;
        const bool cachedMatches = entry && entry->matches(state.waveletDenoise, pipeline_.gpuConfig_.mode);
        const bool cacheHit = cachedMatches ? (!cpuAnalysis_ || entry->cpuExecuted)
            : (cpuAnalysis_ && entry && entry->matches(state.waveletDenoise, GpuMode::Off) && entry->cpuExecuted);
        if (cacheHit) {
            image_ = entry->image;
            deferredWaveletRawCopy = false;
            ++caches.waveletCache.diagnostics.outputHits;
        } else {
            materializeDeferredWaveletRaw();
            const bool preserveCachedOutput = cpuAnalysis_ && cachedMatches;
            if (entry && !preserveCachedOutput) {
                entry->image = {};
                entry->completed = false;
            }
            ColorConverter converter;
            converter.convertImage(image_, colorSpace_, ColorSpace::sRGB);
            const auto mode = gpuPipeline_ ? GpuMode::Force : GpuMode::Off;
            WaveletDenoiseDiagnostics diagnostics;
            auto filter = [&](GpuMode backend) {
                ++caches.waveletCache.diagnostics.filterRuns;
                const auto result = applyWaveletDenoise(image_, state.waveletDenoise, &diagnostics,
                    backend, entry ? &entry->analysis : nullptr, waveletKey, nullptr,
                    colorSpace_, waveletNoiseSource_);
                if (result == ErrorCode::Success && diagnostics.applied)
                    ++caches.waveletCache.diagnostics.appliedRuns;
                if (diagnostics.analysisReused) ++caches.waveletCache.diagnostics.analysisHits;
                return result;
            };
            lastGpuFilterOutcome() = {};
            if (local_.inputType == RenderInputType::Raw && !rawCache.rawCache.empty() &&
                ((c5Wavelet_ && resizedViewportRaw) || (!viewportPreview_ && !fastWavelet_))) {
                waveletNoiseSource_ = WaveletNoiseSourceView(
                    rawCache.rawCache.data(), rawCache.rawCache.width, rawCache.rawCache.height);
            }
            auto result = filter(mode);
            checkProcessingCancellation();
            if (result != ErrorCode::Success && mode == GpuMode::Force && !cpuAnalysis_ &&
                pipeline_.gpuConfig_.mode != GpuMode::Off) {
                const auto filterOutcome = lastGpuFilterOutcome();
                caches.gpuFallbackReason = fallbackReasonFromFault(
                    filterOutcome.fault != GpuBackendFault::None
                        ? filterOutcome.fault
                        : GpuBackendFault::FilterError);
                caches.gpuErrorDetail = filterOutcome.message;
            }
            const bool fallback = result != ErrorCode::Success &&
                result != ErrorCode::OutOfMemory &&
                effectiveGpuMode_ == GpuMode::Auto;
            if (fallback) {
                gpuPipeline_ = false;
                result = filter(GpuMode::Off);
            }
            if (result != ErrorCode::Success) {
                if (result == ErrorCode::Unsupported && mode == GpuMode::Force) {
                    caches.unsupportedReason = UnsupportedReason::ForceGpu;
                }
                if (result == ErrorCode::ProcessingError) setProcessingErrorIfEmpty(caches, caches.gpuErrorDetail.empty() ? "wavelet_denoise_failed" : caches.gpuErrorDetail); return mapErrorCode(result);
            }
            if (entry && !preserveCachedOutput) {
                const bool ranCpu = fallback || mode == GpuMode::Off;
                const bool normalUsesCpuWavelet = pipeline_.gpuConfig_.mode != GpuMode::Force && !sessionGpuPipeline_;
                const auto storeMode = (!fallback && (!cpuAnalysis_ || normalUsesCpuWavelet))
                    ? pipeline_.gpuConfig_.mode
                    : GpuMode::Off;
                caches.waveletCache.store(*entry, image_, state.waveletDenoise, storeMode, ranCpu);
            }
        }
        if (!viewportPreview_ && !previewToBuffer_ && !preHsl_ &&
            rawCache.rawCache.byteSize() > WaveletRenderCache::defaultPreviewBudget) {
            rawCache.rawCache.reset();
            viewport.clearViewportRawCache();
            if (runtime) runtime->releaseGpuSourceCaches();
        }
        colorSpace_ = ColorSpace::sRGB;
        if (hasWaveletWbMatrix) {
            local_.hasCustomToSrgb = true;
            local_.customToSrgb = waveletWbMatrix;
        }
    }

    local_.lut = lut_;
    local_.dcp = dcp_;
    local_.relativeWB = wb_;
    local_.effects = state.photoEffects;
    local_.filmOptics = effectiveFilmOptics_;
    local_.analog = effectiveAnalog_;
    if (local_.inputType == RenderInputType::Raw && !displayInput_ &&
        rawCache.calibratedWb && std::isfinite(rawCache.asShotTemperature) &&
        rawCache.asShotTemperature > 0.0f && std::isfinite(rawCache.asShotTint)) {
        local_.analog.hasRawShootingWb = true;
        local_.analog.rawShootingTemp = rawCache.asShotTemperature;
        local_.analog.rawShootingTint = rawCache.asShotTint;
    } else {
        local_.analog.hasRawShootingWb = false;
    }
    local_.exifFocal35mm = (local_.inputType == RenderInputType::Raw)
        ? rawCache.rawFocal35mm
        : state.displayFocal35mm();
    local_.atmosphere = state.atmosphere;
    local_.chromaDenoise = chromaMode_;
    local_.waveletActive = waveletActive;
    local_.preserveSourceResolution = waveletActive || geometryActive || (basicToneActive && !viewportPreview_);
    local_.hsl = state.hsl;
    local_.toneControls = state.toneControls;
    local_.colorGrading = state.colorGrading;
    local_.calibration = state.cameraCalibration;
    local_.pointColor = state.pointColor;
    local_.selectiveColor = state.selectiveColor;
    local_.bw = state.bwMixer;
    local_.sharpenV2 = state.sharpenV2;
    local_.defringe = state.defringe;
    local_.localMasks = state.localMasks;
    local_.spotHeal = state.spotHeal;
    local_.atmosphereSourceWidth = atmosphereSourceWidth_;
    local_.atmosphereSourceHeight = atmosphereSourceHeight_;
    local_.processingVersion = state.processingVersion;
    local_.customCurve = state.toneCurve;
    local_.channelCurves = state.channelCurves;
    local_.curveApplyToLuminosity = state.curveApplyToLuminosity;
    local_.parametricCurve = state.parametricCurve;
    local_.aiDenoiseBlend = state.aiDenoiseBlend;
    local_.outputSharpening = state.outputSharpening;
    if (state.hasCommittedEditState) {
        local_.tiffCompression = state.tiffCompression;
        local_.exportColorSpace = (local_.intent == RenderIntent::Final &&
                                   local_.outputFormat != RenderOutputFormat::DNG)
            ? state.exportColorSpace
            : ExportColorSpace::sRGB;
    }
    local_.basicV3 = basicV3_;
    local_.basicTone = basicV3_ ? basicTone_ : BasicToneV3{};
    local_.dehazeCache = &caches.dehazeAnalysis;
    local_.clarityCache = &caches.clarityField;
    local_.displayInput = displayInput_;

    if (features_.spotHeal) {
        bool hasAuto = false;
        for (const auto& item : state.spotHeal.items) {
            if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
                hasAuto = true;
                break;
            }
        }
        if (!hasAuto) {
            auto resolved = std::make_shared<std::vector<ResolvedSpotHealItem>>();
            resolveSpotHealSources(ImageData{}, state.spotHeal, SubRectMap{}, *resolved);
            local_.resolvedSpotHeal = resolved;
        } else {
            const bool useViewportSrc = gpuSourceIsViewportRaw_ && !viewport.viewportRawCache.empty();
            const bool useFullRawSrc = !useViewportSrc &&
                (gpuSourceIsFullRaw_ || (local_.inputType == RenderInputType::Raw && !waveletActive && !viewportPreview_)) &&
                !rawCache.rawCache.empty();
            const RGB* guideSrc = useViewportSrc ? viewport.viewportRawCache.data()
                : (useFullRawSrc ? rawCache.rawCache.data() : image_.pixels.data());
            const int srcW = useViewportSrc ? viewport.viewportRawCache.width
                : (useFullRawSrc ? rawCache.rawCache.width : image_.width);
            const int srcH = useViewportSrc ? viewport.viewportRawCache.height
                : (useFullRawSrc ? rawCache.rawCache.height : image_.height);

            uint64_t spotBaseKey = caches.lastSourceIdentityKey;
            detail_source_identity::fnvMixPod(spotBaseKey,
                pipeline_.computeGuideAppearanceKey(local_, wb_, exposure_));
            const uint64_t appearanceKey = computeSpotHealGuideAppearanceKey(
                spotBaseKey, wb_, exposure_, state.waveletDenoise, state.processingVersion,
                local_.hasCustomToSrgb, local_.hasCustomToSrgb ? &local_.customToSrgb : nullptr);
            const uint64_t spotHash = fnvHashSpotHeal(state.spotHeal);
            if (caches.spotHealCache.valid &&
                caches.spotHealCache.sourceIdentityKey == appearanceKey &&
                caches.spotHealCache.targetKind == SpotHealTargetKind::FullFrame &&
                caches.spotHealCache.workingWidth == srcW &&
                caches.spotHealCache.workingHeight == srcH &&
                caches.spotHealCache.spotHealHash == spotHash &&
                caches.spotHealCache.resolved) {
                local_.resolvedSpotHeal = caches.spotHealCache.resolved;
            } else if (guideSrc && srcW > 0 && srcH > 0) {
                const int longest = std::max(srcW, srcH);
                const float gScale = (longest > 512) ? (512.0f / static_cast<float>(longest)) : 1.0f;
                const int gw = std::max(1, static_cast<int>(std::lround(static_cast<float>(srcW) * gScale)));
                const int gh = std::max(1, static_cast<int>(std::lround(static_cast<float>(srcH) * gScale)));
                ImageData guide = resizeBilinear(guideSrc, srcW, srcH, static_cast<uint32_t>(gw), static_cast<uint32_t>(gh));
                const auto guideToSrgb = local_.hasCustomToSrgb
                    ? local_.customToSrgb
                    : ColorConverter::getConversionMatrix(colorSpace_, ColorSpace::sRGB);
                const bool applyGuideMatrix = local_.hasCustomToSrgb || colorSpace_ != ColorSpace::sRGB;
                const RGB expWB(exposure_ * wb_.r, exposure_ * wb_.g, exposure_ * wb_.b);
                for (auto& px : guide.pixels) {
                    RGB p = applyGuideMatrix ? ColorConverter::applyMatrix(px, guideToSrgb) : px;
                    p.r *= expWB.r;
                    p.g *= expWB.g;
                    p.b *= expWB.b;
                    px = p;
                }
                auto resolved = std::make_shared<std::vector<ResolvedSpotHealItem>>();
                resolveSpotHealSources(guide, state.spotHeal, SubRectMap{}, *resolved);
                caches.spotHealCache.valid = true;
                caches.spotHealCache.sourceIdentityKey = appearanceKey;
                caches.spotHealCache.targetKind = SpotHealTargetKind::FullFrame;
                caches.spotHealCache.workingWidth = srcW;
                caches.spotHealCache.workingHeight = srcH;
                caches.spotHealCache.spotHealHash = spotHash;
                caches.spotHealCache.resolved = resolved;
                local_.resolvedSpotHeal = resolved;
            }
        }
    }

    if (basicToneActive && (gpuPipeline_ || (local_.inputType == RenderInputType::Raw && !waveletActive && !geometryActive))) {
        const float wbScale = (wb_.g > 0.0f && std::isfinite(wb_.g)) ? wb_.g : 1.0f;
        const RGB unitWB(wb_.r / wbScale, wb_.g / wbScale, wb_.b / wbScale);
        const float scalarExposure = exposure_ * wbScale;
        const bool fieldAfterCalibration = local_.inputType == RenderInputType::DisplayBuffer && state.cameraCalibration.active();
        local_.basicToneGpuAfterCalibration = fieldAfterCalibration;
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)
        const bool gpuBasicOnGpu = gpuPipeline_ && (!fieldAfterCalibration || local_.hasPreLookLinearStages()) &&
            std::isfinite(scalarExposure) && scalarExposure > 0.0f;
#else
        const bool gpuBasicOnGpu = false;
#endif
        if (gpuBasicOnGpu) {
            local_.computeBasicToneFieldOnGpu = true;
            if (features_.spotHeal) {
                local_.basicToneGpuUnitWB = RGB{1.0f, 1.0f, 1.0f};
                local_.basicToneGpuScalarExposure = 1.0f;
            } else {
                local_.basicToneGpuUnitWB = unitWB;
                local_.basicToneGpuScalarExposure = scalarExposure;
            }
            local_.basicToneFieldBuildCounter = &caches.basicToneFieldBuildCount;
            local_.basicToneField.reset();
            if (usesBasicV5Controls(local_.processingVersion)) {
                ensureCpuBasicToneField(true);
            }
        } else if (!features_.spotHeal) {
            ensureCpuBasicToneField(false);
        }
    }

    return RenderStatus::Ok;
}

void PipelineRenderEngine::ensureCpuBasicToneField(bool quantilesOnly) {
    auto& state = *pipeline_.state_;
    auto& rawCache = *pipeline_.rawCache_;
    auto& viewport = *pipeline_.viewportCache_;
    auto& caches = *pipeline_.fieldCaches_;

    const bool waveletActive = features_.wavelet;
    const bool geometryActive = features_.geometry;
    const bool useViewportSrc = gpuSourceIsViewportRaw_ && !viewport.viewportRawCache.empty();
    const bool useFullRawSrc = !useViewportSrc &&
        (gpuSourceIsFullRaw_ || (local_.inputType == RenderInputType::Raw && !waveletActive && !viewportPreview_)) &&
        !rawCache.rawCache.empty();
    const RGB* fieldPixels = useViewportSrc ? viewport.viewportRawCache.data()
        : (useFullRawSrc ? rawCache.rawCache.data() : image_.pixels.data());
    const int fieldW = useViewportSrc ? viewport.viewportRawCache.width
        : (useFullRawSrc ? rawCache.rawCache.width : image_.width);
    const int fieldH = useViewportSrc ? viewport.viewportRawCache.height
        : (useFullRawSrc ? rawCache.rawCache.height : image_.height);
    if (!fieldPixels || fieldW <= 0 || fieldH <= 0) {
        return;
    }
    basicFieldSourceWidth_ = fieldW;
    basicFieldSourceHeight_ = fieldH;
    const auto fieldToSrgb = local_.hasCustomToSrgb
        ? local_.customToSrgb
        : ColorConverter::getConversionMatrix(colorSpace_, ColorSpace::sRGB);
    const float wbScale = (wb_.g > 0.0f && std::isfinite(wb_.g)) ? wb_.g : 1.0f;
    const RGB unitWB(wb_.r / wbScale, wb_.g / wbScale, wb_.b / wbScale);
    const float scalarExposure = exposure_ * wbScale;
    const RGB exposureWB(exposure_ * wb_.r, exposure_ * wb_.g, exposure_ * wb_.b);
    const bool fieldAfterCalibration = local_.inputType == RenderInputType::DisplayBuffer && state.cameraCalibration.active();

    if (!quantilesOnly) {
        local_.computeBasicToneFieldOnGpu = false;
        local_.basicToneFieldBuildCounter = nullptr;
    }

    const bool unrollLuma = basicToneV5UnrollsDisplayShoulder(local_.processingVersion, !displayInput_);
    const bool cacheScaleableBasicField = local_.inputType == RenderInputType::Raw && !waveletActive && !geometryActive && std::isfinite(scalarExposure) && scalarExposure > 0.0f && !unrollLuma;
    const bool cacheBasicField = cacheScaleableBasicField ||
        (local_.inputType == RenderInputType::Raw && !geometryActive && ((waveletActive && (!fastWavelet_ || viewportPreview_)) || (!waveletActive && unrollLuma)));
    const float basicFieldEps = basicToneFieldVarianceEps(local_.processingVersion);
    std::string fieldKey;
    if (cacheBasicField) {
        auto appendFloatBits = [&](float value) {
            uint32_t bits = 0; std::memcpy(&bits, &value, sizeof(bits));
            fieldKey.push_back(':'); fieldKey += std::to_string(bits);
        };
        fieldKey = rawCache.rawKey + ":dec:" + std::to_string(rawCache.rawDecodeCount) +
            ":src:" + std::to_string(fieldW) + "x" + std::to_string(fieldH) +
            ":atm:" + std::to_string(atmosphereSourceWidth_) + "x" + std::to_string(atmosphereSourceHeight_) +
            ":btv5:" + (usesBasicV5Controls(local_.processingVersion) ? "1" : "0") + ":unroll:" + (unrollLuma ? "1" : "0");
        for (const auto& row : fieldToSrgb) for (float v : row) appendFloatBits(v);
        if (cacheScaleableBasicField) {
            appendFloatBits(unitWB.r); appendFloatBits(unitWB.g); appendFloatBits(unitWB.b);
        } else {
            appendFloatBits(exposureWB.r); appendFloatBits(exposureWB.g); appendFloatBits(exposureWB.b);
            fieldKey += ":wav:" + std::to_string(caches.waveletCache.diagnostics.filterRuns) +
                ":vp:" + (viewportPreview_ ? "1" : "0") + ":we:" + (state.waveletDenoise.enabled ? "1" : "0") +
                ":wpv:" + std::to_string(static_cast<int>(state.waveletDenoise.processingVersion));
            appendFloatBits(rawCache.baselineEv); appendFloatBits(state.waveletDenoise.luma);
            appendFloatBits(state.waveletDenoise.chroma); appendFloatBits(state.waveletDenoise.coarse);
        }
    }
    auto resolveDerivedExposure = [&](const std::shared_ptr<const BasicToneV3Field>& baseField) -> std::shared_ptr<const BasicToneV3Field> {
        if (std::abs(scalarExposure - 1.0f) <= 1e-7f) return baseField;
        const float log2Exposure = std::log2(std::max(scalarExposure, 1e-7f));
        if (std::abs(log2Exposure) <= 1e-7f) return baseField;
        uint32_t exposureBits = 0; std::memcpy(&exposureBits, &log2Exposure, sizeof(exposureBits));
        if (caches.basicToneFieldCache.hasDerivedExposure && caches.basicToneFieldCache.derivedField &&
            caches.basicToneFieldCache.derivedExposureBits == exposureBits) return caches.basicToneFieldCache.derivedField;
        auto derived = std::make_shared<BasicToneV3Field>();
        derived->width = baseField->width; derived->height = baseField->height; derived->slope = baseField->slope;
        derived->guideQuantiles = baseField->guideQuantiles.shifted(log2Exposure);
        const size_t count = baseField->intercept.size();
        derived->intercept.resize(count);
        const float* baseIntercept = baseField->intercept.data();
        const float* baseSlope = baseField->slope.data();
        float* dstIntercept = derived->intercept.data();
        for (size_t i = 0; i < count; ++i) dstIntercept[i] = baseIntercept[i] + log2Exposure * (1.0f - baseSlope[i]);
        caches.basicToneFieldCache.hasDerivedExposure = true;
        caches.basicToneFieldCache.derivedExposureBits = exposureBits;
        caches.basicToneFieldCache.derivedField = derived;
        return derived;
    };
    if (quantilesOnly) {
        if (!cacheBasicField) return;
        const float log2Exp = cacheScaleableBasicField ? std::log2(std::max(scalarExposure, 1e-7f)) : 0.0f;
        if (caches.basicToneFieldCache.baseKey == fieldKey && caches.basicToneFieldCache.baseQuantiles.valid) {
            local_.basicToneGuideQuantiles = cacheScaleableBasicField
                ? caches.basicToneFieldCache.baseQuantiles.shifted(log2Exp) : caches.basicToneFieldCache.baseQuantiles;
            return;
        }
        const RGB buildWb = cacheScaleableBasicField ? unitWB : exposureWB;
        const PreparedCameraCalibration prepCal = fieldAfterCalibration
            ? prepareCameraCalibration(state.cameraCalibration) : PreparedCameraCalibration{};
        auto applyCal = [](const RGB& p, const void* ctx) -> RGB {
            return applyCameraCalibrationPixel(p, *static_cast<const PreparedCameraCalibration*>(ctx));
        };
        const BasicToneGuideQuantiles q = estimateBasicToneGuideQuantiles(
            fieldPixels, fieldW, fieldH, fieldToSrgb, buildWb,
            (fieldAfterCalibration && prepCal.active) ? +applyCal : nullptr, &prepCal,
            atmosphereSourceWidth_, atmosphereSourceHeight_, unrollLuma);
        if (caches.basicToneFieldCache.baseKey != fieldKey) {
            caches.basicToneFieldCache.baseKey = std::move(fieldKey);
            caches.basicToneFieldCache.baseField.reset();
            caches.basicToneFieldCache.hasDerivedExposure = false;
            caches.basicToneFieldCache.derivedExposureBits = 0;
            caches.basicToneFieldCache.derivedField.reset();
        }
        caches.basicToneFieldCache.baseQuantiles = q;
        local_.basicToneGuideQuantiles = cacheScaleableBasicField ? q.shifted(log2Exp) : q;
        return;
    }
    if (cacheBasicField && caches.basicToneFieldCache.baseField && caches.basicToneFieldCache.baseKey == fieldKey) {
        local_.basicToneField = cacheScaleableBasicField
            ? resolveDerivedExposure(caches.basicToneFieldCache.baseField) : caches.basicToneFieldCache.baseField;
    } else {
        std::shared_ptr<BasicToneV3Field> computed;
        const RGB buildWb = cacheScaleableBasicField ? unitWB : exposureWB;
        if (fieldAfterCalibration) {
            const PreparedCameraCalibration prepCal = prepareCameraCalibration(state.cameraCalibration);
            auto applyCal = [](const RGB& p, const void* ctx) -> RGB {
                return applyCameraCalibrationPixel(p, *static_cast<const PreparedCameraCalibration*>(ctx));
            };
            computed = std::make_shared<BasicToneV3Field>(buildBasicToneV3Field(
                fieldPixels, fieldW, fieldH, fieldToSrgb, buildWb,
                prepCal.active ? +applyCal : nullptr, &prepCal, atmosphereSourceWidth_, atmosphereSourceHeight_, basicFieldEps, unrollLuma));
        } else {
            computed = std::make_shared<BasicToneV3Field>(buildBasicToneV3Field(
                fieldPixels, fieldW, fieldH, fieldToSrgb, buildWb, atmosphereSourceWidth_, atmosphereSourceHeight_, basicFieldEps, unrollLuma));
        }
        ++caches.basicToneFieldBuildCount;
        if (cacheBasicField) {
            caches.basicToneFieldCache.baseKey = std::move(fieldKey);
            caches.basicToneFieldCache.baseField = computed;
            caches.basicToneFieldCache.baseQuantiles = computed->guideQuantiles;
            caches.basicToneFieldCache.hasDerivedExposure = false;
            caches.basicToneFieldCache.derivedExposureBits = 0;
            caches.basicToneFieldCache.derivedField.reset();
            local_.basicToneField = cacheScaleableBasicField
                ? resolveDerivedExposure(caches.basicToneFieldCache.baseField) : caches.basicToneFieldCache.baseField;
        } else {
            local_.basicToneField = std::move(computed);
        }
    }
}

}
