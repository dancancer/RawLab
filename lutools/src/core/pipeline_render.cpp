#include "core/pipeline_field_caches.h"

#include "core/display_lens_correction.h"
#include "core/image_header_probe.h"
#include "core/lut_compatibility.h"
#include "core/photo_pipeline_stages.h"
#include "core/pipeline_raw_cache.h"
#include "core/pipeline_runtime.h"
#include "core/pipeline_state.h"
#include "core/pipeline_viewport_cache.h"
#include "core/white_balance.h"
#include "gpu/compute_denoise.h"
#include "gpu/denoise.h"
#include "gpu/photo_gpu.h"
#include "sony2fuji/dcp_look.h"
#include "sony2fuji/sony2fuji.h"

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "ai/ai_session.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <stdexcept>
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

GpuFallbackReason fallbackReasonFromFault(GpuBackendFault fault) noexcept {
    switch (fault) {
    case GpuBackendFault::GpuDisabled: return GpuFallbackReason::GpuDisabled;
    case GpuBackendFault::NoAdapter: return GpuFallbackReason::NoAdapter;
    case GpuBackendFault::Cooldown: return GpuFallbackReason::Cooldown;
    case GpuBackendFault::FilterError: return GpuFallbackReason::FilterError;
    case GpuBackendFault::UnsupportedCapability: return GpuFallbackReason::UnsupportedCapability;
    case GpuBackendFault::DeviceError:
    case GpuBackendFault::None:
    default:
        return GpuFallbackReason::DeviceError;
    }
}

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

} // namespace

RenderBackend Pipeline::lastBackend() const noexcept {
    return fieldCaches_->lastBackend;
}

void Pipeline::didRenderCpu() noexcept {
    fieldCaches_->lastBackend = RenderBackend::Cpu;
}

UnsupportedReason Pipeline::unsupportedReason() const noexcept {
    return fieldCaches_->unsupportedReason;
}

GpuFallbackReason Pipeline::gpuFallbackReason() const noexcept {
    return fieldCaches_->gpuFallbackReason;
}

const std::string& Pipeline::gpuError() const noexcept {
    return fieldCaches_->gpuErrorDetail;
}

uint64_t Pipeline::dehazeAnalysisBuilds() const noexcept {
    return fieldCaches_->dehazeAnalysis.builds;
}

uint64_t Pipeline::clarityFieldBuilds() const noexcept {
    return fieldCaches_->clarityField.builds;
}

uint64_t Pipeline::basicToneFieldBuildCount() const noexcept {
    return fieldCaches_->basicToneFieldBuildCount;
}

WaveletCacheDiagnostics Pipeline::waveletCacheDiagnostics() const {
    auto result = fieldCaches_->waveletCache.diagnostics;
    result.previewBytes = fieldCaches_->waveletCache.previewBytes();
    return result;
}

RenderStatus Pipeline::process(const RenderParams& params, OwnedPixelBuffer* outBuffer) {
    try {
        beginAiOperation("render");
        // 取消对预览到缓冲区、以及 FINAL 导出（文件或缓冲区）都生效。编码器在替换目标文件
        // 之前还有一次提交点检查，所以 FINAL 取消既不会留下半成品，也不会覆盖已有目标。
        const bool cancellable =
            params.outputTarget == RenderOutputTarget::Buffer ||
            params.outputTarget == RenderOutputTarget::GpuSurface ||
            params.intent == RenderIntent::Final;
        ProcessingCancellationScope scope(cancellable ? fieldCaches_->cancellation : ProcessingCancellation{});
        return processImpl(params, outBuffer);
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const std::bad_alloc& error) {
        return recordAiError(RenderStatus::OutOfMemory, error.what());
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    } catch (const ai::NotReady& error) {
        return recordAiError(RenderStatus::AiNotReady, error.what());
    } catch (const ai::Unsupported& error) {
        return recordAiError(RenderStatus::Unsupported, error.what());
#endif
    } catch (const std::exception& error) {
        return recordAiError(RenderStatus::ProcessingError, error.what());
    } catch (...) {
        return recordAiError(RenderStatus::ProcessingError, "Unknown native AI failure");
    }
}

RenderStatus Pipeline::processToImageData(const RenderParams& params, ImageData& outImage) {
    outImage = {};
    try {
        beginAiOperation("render");
        const bool cancellable =
            params.outputTarget == RenderOutputTarget::Buffer ||
            params.outputTarget == RenderOutputTarget::GpuSurface ||
            params.intent == RenderIntent::Final;
        ProcessingCancellationScope scope(cancellable ? fieldCaches_->cancellation : ProcessingCancellation{});
        return processImpl(params, nullptr, nullptr, nullptr, nullptr, &outImage);
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const std::bad_alloc& error) {
        return recordAiError(RenderStatus::OutOfMemory, error.what());
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    } catch (const ai::NotReady& error) {
        return recordAiError(RenderStatus::AiNotReady, error.what());
    } catch (const ai::Unsupported& error) {
        return recordAiError(RenderStatus::Unsupported, error.what());
#endif
    } catch (const std::exception& error) {
        return recordAiError(RenderStatus::ProcessingError, error.what());
    } catch (...) {
        return recordAiError(RenderStatus::ProcessingError, "Unknown native AI failure");
    }
}

RenderStatus Pipeline::previewLutCompatibility(
    const RenderParams& params,
    const char* configuration,
    OwnedPixelBuffer& outBuffer
) {
    outBuffer.reset();
    if (!configuration || !*configuration || params.lutPath.empty() ||
        params.intent != RenderIntent::Preview || params.outputTarget != RenderOutputTarget::Buffer ||
        params.previewLongEdge < 1 || params.previewLongEdge > 1024) {
        return RenderStatus::InvalidArgument;
    }
    try {
        auto lut = loadLUTCompatibilityPreview(params.lutPath.c_str(), configuration);
        return processImpl(params, &outBuffer, nullptr, std::move(lut));
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::filesystem::filesystem_error&) {
        return RenderStatus::IoError;
    } catch (const std::exception&) {
        return RenderStatus::Unsupported;
    } catch (...) {
        return RenderStatus::ProcessingError;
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

RenderStatus PipelineRenderEngine::run() {
    auto* runtime = pipeline_.runtime_.get();
    if (runtime && !runtime->filterContext) {
        runtime->filterContext = std::make_unique<FilterExecutionContext>();
    }
#if defined(SONY2FUJI_ENABLE_GLES)
    if (runtime && runtime->filterContext && runtime->glesRenderer) {
        void* dpy = runtime->glesRenderer->glesDisplayHandle();
        void* ctx = runtime->glesRenderer->glesContextHandle();
        void* surf = runtime->glesRenderer->glesSurfaceHandle();
        if (dpy && ctx && surf &&
            (runtime->filterContext->nativeDevice != dpy ||
             runtime->filterContext->nativeQueue != ctx ||
             runtime->filterContext->nativeSurface != surf)) {
            runtime->filterContext->device.reset();
            runtime->filterContext->eawDevice.reset();
            runtime->filterContext->nativeDevice = dpy;
            runtime->filterContext->nativeQueue = ctx;
            runtime->filterContext->nativeSurface = surf;
        }
    }
#elif defined(SONY2FUJI_ENABLE_D3D11)
    if (runtime && runtime->filterContext && runtime->d3dRenderer) {
        void* dev = runtime->d3dRenderer->d3d11DeviceHandle();
        void* ctx = runtime->d3dRenderer->d3d11ContextHandle();
        if (dev && ctx &&
            (runtime->filterContext->nativeDevice != dev ||
             runtime->filterContext->nativeQueue != ctx)) {
            runtime->filterContext->device.reset();
            runtime->filterContext->eawDevice.reset();
            runtime->filterContext->nativeDevice = dev;
            runtime->filterContext->nativeQueue = ctx;
        }
    }
#endif
    ScopedFilterContext filterScope(runtime ? runtime->filterContext.get() : nullptr);

    RenderStatus status = preflightAndResolveSource();
    if (status != RenderStatus::Ok) return status;

    status = loadLookAndAdmitGpu();
    if (status != RenderStatus::Ok) return status;

    if (roiActive_) {
        return pipeline_.processPreviewRoi(
            local_, outBuffer_, std::move(lut_), std::move(dcp_),
            displayInput_, normalX3f_, features_.wavelet, c5Wavelet_, gpuPipeline_,
            chromaMode_, basicV3_, exposure_, wb_);
    }

    status = prepareWorkingPixelsAndFieldCaches();
    if (status != RenderStatus::Ok) return status;

    if (const auto finished = dispatchGpuOrCpuStages()) {
        return *finished;
    }

    return finalizeAndWriteOutput();
}

RenderStatus PipelineRenderEngine::preflightAndResolveSource() {
    auto& state = *pipeline_.state_;
    auto& rawCache = *pipeline_.rawCache_;
    auto& viewport = *pipeline_.viewportCache_;
    auto& caches = *pipeline_.fieldCaches_;

    caches.x3fError.clear();
    caches.unsupportedReason = UnsupportedReason::None;
    caches.gpuFallbackReason = GpuFallbackReason::None;
    caches.gpuErrorDetail.clear();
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
    basicV3_ = state.processingVersion == ProcessingVersion::BasicV3;
    basicTone_ = BasicToneV3{-local_.highlights, local_.shadows};

    features_.wavelet = !useAI_ && state.waveletDenoise.active();
    features_.chromaDenoise = chromaMode_ != 0;
    features_.effects = state.photoEffects.active();
    features_.filmOptics = effectiveFilmOptics_.active();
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

    // 预览到缓冲（含未开启视口标志的预览）必须保留大图 RAW 缓存供下一次渲染复用；
    // 只有导出才把工作图移走缓存来省一次整幅拷贝。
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
    admissionFacts_.displayInput = displayInput_;
    admissionFacts_.normalX3f = normalX3f_;
    admissionFacts_.rawNoiseReduction = state.rawNoiseReduction != 0;
    admissionFacts_.unsupportedDisplayLens = unsupportedDisplayLens;
    admissionFacts_.features = features_;
    admissionFacts_.masterCurveGpuSupported = state.toneCurve.gpuSupported();
    admissionFacts_.channelCurvesGpuSupported = std::all_of(state.channelCurves.begin(), state.channelCurves.end(),
        [](const auto& curve) { return curve.gpuSupported(); });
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
        !features_.filmOptics && chromaMode_ == 0 && viewport.interactivePreview &&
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

    const bool useLut = !local_.lutPath.empty() && local_.lutStrength > 0.0f;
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
    if (local_.inputType == RenderInputType::Raw) {
        bool wbMatrixShortcutUsed = false;
        if (viewport.interactivePreview && viewportPreview_ && previewToBuffer_ &&
            !geometryActive && !waveletActive && !roiActive_ && !normalX3f_ && !useAI_ &&
            !(atmosphereActive && std::pair{rawCache.rawCache.width, rawCache.rawCache.height} != rawCache.rawNativeSize) &&
            !rawCache.rawDisplayReferred && !rawCache.rawCache.empty() && rawCache.rawCacheWbValid && rawCache.rawProcessor &&
            local_.wbMode != RenderWhiteBalanceMode::Auto &&
            rawCache.rawNativeSize.first > 0 && rawCache.rawNativeSize.second > 0) {
            std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
            const bool keysOk = pipeline_.buildRawCacheWbKeys(local_, baseSourceKey, fileKey, wbBaseKey, previewExposureKey);
            const bool cachedHalfSize = std::pair{rawCache.rawCache.width, rawCache.rawCache.height} != rawCache.rawNativeSize;
            previewExposureKey += cachedHalfSize ? ":half" : ":full";
            const bool exposureOk = state.rawExposureMode != RawExposureMode::Preview ||
                (rawCache.rawCacheAnchoredPreview &&
                 (local_.wbMode == RenderWhiteBalanceMode::Camera || local_.wbMode == RenderWhiteBalanceMode::Temperature) &&
                 rawCache.previewExposureKey == previewExposureKey);
            if (keysOk && wbBaseKey == rawCache.rawCacheWbBaseKey && exposureOk) {
                bool sizeOk = std::pair{rawCache.rawCache.width, rawCache.rawCache.height} == rawCache.rawNativeSize;
                if (!sizeOk) {
                    uint32_t reqW = 0, reqH = 0;
                    const RenderStatus szStatus = computeTargetSize(local_,
                        static_cast<uint32_t>(rawCache.rawNativeSize.first),
                        static_cast<uint32_t>(rawCache.rawNativeSize.second), &reqW, &reqH);
                    sizeOk = szStatus == RenderStatus::Ok &&
                        reqW <= static_cast<uint32_t>(rawCache.rawCache.width) &&
                        reqH <= static_cast<uint32_t>(rawCache.rawCache.height);
                }
                if (sizeOk) {
                    float targetMul[3]{};
                    bool hasTarget = false;
                    if (local_.wbMode == RenderWhiteBalanceMode::Camera) {
                        std::copy_n(rawCache.rawCacheAsShotWbMul.data(), 3, targetMul);
                        hasTarget = true;
                    } else if (local_.wbMode == RenderWhiteBalanceMode::Temperature) {
                        hasTarget = rawCache.rawProcessor->computeTemperatureWhiteBalanceMultipliers(
                            local_.temperature, local_.tint, targetMul);
                    } else if (local_.wbMode == RenderWhiteBalanceMode::Custom &&
                               std::isfinite(local_.wbMul[0]) && local_.wbMul[0] > 0.0f &&
                               std::isfinite(local_.wbMul[1]) && local_.wbMul[1] > 0.0f &&
                               std::isfinite(local_.wbMul[2]) && local_.wbMul[2] > 0.0f) {
                        targetMul[0] = local_.wbMul[0] / local_.wbMul[1];
                        targetMul[1] = 1.0f;
                        targetMul[2] = local_.wbMul[2] / local_.wbMul[1];
                        hasTarget = true;
                    }
                    if (hasTarget) {
                        float ratio[3]{};
                        bool validRatio = true;
                        for (int c = 0; c < 3; ++c) {
                            ratio[c] = targetMul[c] / rawCache.rawCacheAppliedWbMul[c];
                            if (!std::isfinite(ratio[c]) || ratio[c] <= 0.0f) {
                                validRatio = false;
                                break;
                            }
                        }
                        if (validRatio) {
                            if (std::abs(ratio[0] - 1.0f) > 1e-6f || std::abs(ratio[2] - 1.0f) > 1e-6f) {
                                ColorConverter::Matrix3x3 M;
                                for (int r = 0; r < 3; ++r)
                                    for (int c = 0; c < 3; ++c)
                                        M[r][c] = rawCache.rawCacheCamToSrgb[r][c];
                                const auto M_inv = ColorConverter::invertMatrix(M);
                                const ColorConverter::Matrix3x3 D{{
                                    {ratio[0], 0.0f, 0.0f},
                                    {0.0f, ratio[1], 0.0f},
                                    {0.0f, 0.0f, ratio[2]}
                                }};
                                const auto W = ColorConverter::multiplyMatrices(M, ColorConverter::multiplyMatrices(D, M_inv));
                                const auto B = ColorConverter::getConversionMatrix(ColorSpace::AdobeRGB, ColorSpace::sRGB);
                                const auto T = ColorConverter::multiplyMatrices(W, B);
                                bool finiteT = true;
                                for (const auto& row : T)
                                    for (float v : row)
                                        if (!std::isfinite(v)) finiteT = false;
                                if (finiteT) {
                                    local_.hasCustomToSrgb = true;
                                    local_.customToSrgb = T;
                                    wbMatrixShortcutUsed = true;
                                }
                            } else {
                                wbMatrixShortcutUsed = true;
                            }
                        }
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
            // Atmosphere 的分析尺度和 native 元信息仍以精确 RAW 为准；BasicToneV3 在交互视口预览时可复用 half-size，
            // settled 与导出仍走精确 RAW，避免改变空间分析尺度，同时保留 Preview+Buffer 语义。
            const bool forceFullRes = geometryActive || atmosphereActive ||
                (basicToneActive && !(viewport.interactivePreview && viewportPreview_));
            status = pipeline_.loadRawImage(local_, image_, &colorSpace_, &isLinear_, false, true, forceFullRes);
            // Use a full decode when the viewport needs more pixels than the RAW proxy provides.
            if (status == RenderStatus::Ok && viewportPreview_ &&
                std::pair{image_.width, image_.height} != rawCache.rawNativeSize) {
                const auto [sourceWidth, sourceHeight] = rawCache.rawNativeSize;
                uint32_t width = 0, height = 0;
                status = computeTargetSize(local_, static_cast<uint32_t>(sourceWidth), static_cast<uint32_t>(sourceHeight), &width, &height);
                if (status == RenderStatus::Ok && (width > uint32_t(image_.width) || height > uint32_t(image_.height))) {
                    status = pipeline_.loadRawImage(local_, image_, &colorSpace_, &isLinear_, false, true, true);
                }
            }
            if (status == RenderStatus::Ok && !viewportPreview_ && (!gpuPipeline_ || waveletActive)) {
                const bool large = rawCache.rawCache.byteSize() > WaveletRenderCache::defaultPreviewBudget;
                // C5 失败不会破坏工作图；Legacy 的 GPU 重试仍需要原始 RAW。
                const bool reloadableWavelet = waveletActive &&
                    !usesC5Denoise(state.waveletDenoise.processingVersion);
                if (large && !previewToBuffer_ && !reloadableWavelet && !preHsl_) {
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
    status = ensureLinear(image_, colorSpace_, &isLinear_);
    if (status != RenderStatus::Ok) return status;
    if (local_.inputType == RenderInputType::DisplayBuffer && state.hasDisplayLensMetadata) {
        pipeline_.ensureLensDatabase();
        caches.lensReport = applyDisplayLensCorrection(image_, state.lensDatabase,
            state.displayLensMetadata, state.lensCorrection, state.displayLensOrientation);
    }
    checkProcessingCancellation();
    if (colorSpace_ == ColorSpace::SonyNative) return RenderStatus::Unsupported;

    atmosphereSourceWidth_ = image_.width;
    atmosphereSourceHeight_ = image_.height;
    const auto [canvasWidth, canvasHeight] = viewportPreview_ && local_.inputType == RenderInputType::Raw
        ? rawCache.rawNativeSize : std::pair{image_.width, image_.height};
    const auto native = geometryOutputSize(canvasWidth, canvasHeight, state.geometry);
    nativeWidth_ = static_cast<uint32_t>(native.first);
    nativeHeight_ = static_cast<uint32_t>(native.second);
    // 预览长边封顶到裁剪旋转后的 native 长边：neighborhood 与纯几何预览共用该契约，
    // 显式 FIT_LONG_EDGE/EXACT（FINAL）不受影响。
    if ((neighborhoodActive || geometryActive) && local_.intent == RenderIntent::Preview &&
        local_.previewLongEdge > 0) {
        local_.previewLongEdge = std::min(local_.previewLongEdge, std::max(nativeWidth_, nativeHeight_));
    }
    status = computeTargetSize(local_, nativeWidth_, nativeHeight_, &targetWidth_, &targetHeight_);
    if (status != RenderStatus::Ok) return status;

    if (viewportPreview_) {
        uint32_t width = targetWidth_, height = targetHeight_;
        // Atmosphere 只近似缩小预览；原生及放大请求保留原请求的尺寸和精确输出。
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
            // 新图可能比上一次视口需求小；后续阶段也必须沿用已限制的尺寸。
            local_.previewLongEdge = 0;
            local_.sizeMode = RenderSizeMode::Exact;
            local_.targetWidth = width;
            local_.targetHeight = height;
            // RAW 缓存保持不变，直接读取源像素，避免先拷贝完整大图；
            // 同 rawRevision 与同尺寸的视口降采样结果跨滑杆复用，消除每帧整幅 resizeBilinear 与 GPU 上传。
            if (sourceSize.first != srcWidth || sourceSize.second != srcHeight) {
                if (local_.inputType == RenderInputType::Raw) {
                    if (!viewport.acquireViewportRawResize(rawCache.rawCache, sourceSize.first, sourceSize.second, runtime)) {
                        return RenderStatus::OutOfMemory;
                    }
                    if (c5Wavelet_ && !rawCache.rawCache.empty()) {
                        waveletRawNoiseCopy_ = rawCache.rawCache.toImageData();
                        waveletNoiseSource_ = &waveletRawNoiseCopy_;
                    }
                    if (gpuPipeline_ && !waveletActive) {
                        image_.width = viewport.viewportRawCache.width;
                        image_.height = viewport.viewportRawCache.height;
                        image_.pixels.clear();
                        gpuSourceIsViewportRaw_ = true;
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
                } else {
                    image_ = rawCache.rawCache.toImageData();
                }
            }
        }
    } else {
        if (!previewToBuffer_) viewport.clearViewportRawCache();
        gpuSourceIsFullRaw_ = local_.inputType == RenderInputType::Raw && !waveletActive && gpuPipeline_;
    }

    // Absolute RAW WB already ran in camera space. Legacy RGB controls compensate
    // for the chosen illuminant (inverse response), not paint its color onto RGB.
    if (waveletActive) {
        checkProcessingCancellation();
        if (fastWavelet_) {
            uint32_t width = 0, height = 0;
            status = computeTargetSize(local_, static_cast<uint32_t>(image_.width), static_cast<uint32_t>(image_.height), &width, &height);
            if (status != RenderStatus::Ok) return status;
            if (width != static_cast<uint32_t>(image_.width) || height != static_cast<uint32_t>(image_.height))
                image_ = resizeBilinear(image_, width, height);
        }
        const bool cacheable = local_.inputType == RenderInputType::Raw && (!fastWavelet_ || viewportPreview_);
        // 相机 WB/FBDD 往返会改变实际曝光锚点，即使 RAW 参数 key 恢复旧值。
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
            ++caches.waveletCache.diagnostics.outputHits;
        } else {
            // HSL 取样在 Legacy GPU 模式下只计算临时 CPU 参考，不能清空/覆盖已缓存的 GPU 小波输出。
            const bool preserveCachedOutput = cpuAnalysis_ && cachedMatches;
            if (entry && !preserveCachedOutput) {
                // 失效的整图输出先释放，避免与重算峰值叠加；分析模型仍可复用。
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
                !viewportPreview_ && !fastWavelet_) {
                waveletRawNoiseCopy_ = rawCache.rawCache.toImageData();
                waveletNoiseSource_ = &waveletRawNoiseCopy_;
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
                return mapErrorCode(result);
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
        // 小波及其重试已完成；视口与预览工作缓冲仍需缓存 RAW 供下一次滑杆调整复用，导出才释放。
        if (!viewportPreview_ && !previewToBuffer_ && !preHsl_ &&
            rawCache.rawCache.byteSize() > WaveletRenderCache::defaultPreviewBudget) {
            rawCache.rawCache.reset();
            viewport.clearViewportRawCache();
            if (runtime) runtime->releaseGpuSourceCaches();
        }
        colorSpace_ = ColorSpace::sRGB;
    }

    local_.lut = lut_;
    local_.dcp = dcp_;
    local_.relativeWB = wb_;
    local_.effects = state.photoEffects;
    local_.filmOptics = effectiveFilmOptics_;
    local_.atmosphere = state.atmosphere;
    local_.chromaDenoise = chromaMode_;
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
    local_.atmosphereSourceWidth = atmosphereSourceWidth_;
    local_.atmosphereSourceHeight = atmosphereSourceHeight_;
    local_.processingVersion = state.processingVersion;
    local_.customCurve = state.toneCurve;
    local_.channelCurves = state.channelCurves;
    local_.curveApplyToLuminosity = state.curveApplyToLuminosity;
    local_.parametricCurve = state.parametricCurve;
    local_.aiDenoiseBlend = state.aiDenoiseBlend;
    local_.outputSharpening = state.outputSharpening;
    local_.basicV3 = basicV3_;
    local_.basicTone = basicV3_ ? basicTone_ : BasicToneV3{};
    local_.dehazeCache = &caches.dehazeAnalysis;
    local_.clarityCache = &caches.clarityField;
    local_.displayInput = displayInput_;

    if (basicToneActive && (gpuPipeline_ || (local_.inputType == RenderInputType::Raw && !waveletActive && !geometryActive))) {
        const bool useViewportSrc = gpuSourceIsViewportRaw_;
        const bool useFullRawSrc = !useViewportSrc &&
            (gpuSourceIsFullRaw_ || (local_.inputType == RenderInputType::Raw && !waveletActive && !viewportPreview_)) &&
            !rawCache.rawCache.empty();
        const RGB* fieldPixels = useViewportSrc ? viewport.viewportRawCache.data()
            : (useFullRawSrc ? rawCache.rawCache.data() : image_.pixels.data());
        const int fieldW = useViewportSrc ? viewport.viewportRawCache.width
            : (useFullRawSrc ? rawCache.rawCache.width : image_.width);
        const int fieldH = useViewportSrc ? viewport.viewportRawCache.height
            : (useFullRawSrc ? rawCache.rawCache.height : image_.height);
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
#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_D3D11) || defined(SONY2FUJI_ENABLE_GLES)
        const bool gpuBasicOnGpu = gpuPipeline_ && !fieldAfterCalibration && std::isfinite(scalarExposure) && scalarExposure > 0.0f;
#else
        const bool gpuBasicOnGpu = false;
#endif
        if (gpuBasicOnGpu) {
            local_.computeBasicToneFieldOnGpu = true;
            local_.basicToneGpuUnitWB = unitWB;
            local_.basicToneGpuScalarExposure = scalarExposure;
            local_.basicToneFieldBuildCounter = &caches.basicToneFieldBuildCount;
            local_.basicToneField.reset();
        } else {
            const bool canScaleExposure = std::isfinite(scalarExposure) && scalarExposure > 0.0f;
            const bool cacheBasicField = local_.inputType == RenderInputType::Raw && !waveletActive && !geometryActive && canScaleExposure;
            std::string fieldKey;
            if (cacheBasicField) {
                auto appendFloatBits = [&](float value) {
                    uint32_t bits = 0;
                    std::memcpy(&bits, &value, sizeof(bits));
                    fieldKey.push_back(':');
                    fieldKey += std::to_string(bits);
                };
                fieldKey = rawCache.rawKey + ":dec:" + std::to_string(rawCache.rawDecodeCount) +
                    ":src:" + std::to_string(fieldW) + "x" + std::to_string(fieldH) +
                    ":atm:" + std::to_string(atmosphereSourceWidth_) + "x" + std::to_string(atmosphereSourceHeight_);
                for (const auto& row : fieldToSrgb)
                    for (float v : row) appendFloatBits(v);
                appendFloatBits(unitWB.r);
                appendFloatBits(unitWB.g);
                appendFloatBits(unitWB.b);
            }
            auto resolveDerivedExposure = [&](const std::shared_ptr<const BasicToneV3Field>& baseField) -> std::shared_ptr<const BasicToneV3Field> {
                if (std::abs(scalarExposure - 1.0f) <= 1e-7f) {
                    return baseField;
                }
                const float clampedExposure = std::max(scalarExposure, 1e-7f);
                const float log2Exposure = std::log2(clampedExposure);
                if (std::abs(log2Exposure) <= 1e-7f) {
                    return baseField;
                }
                uint32_t exposureBits = 0;
                std::memcpy(&exposureBits, &log2Exposure, sizeof(exposureBits));
                if (caches.basicToneFieldCache.hasDerivedExposure &&
                    caches.basicToneFieldCache.derivedField &&
                    caches.basicToneFieldCache.derivedExposureBits == exposureBits) {
                    return caches.basicToneFieldCache.derivedField;
                }
                auto derived = std::make_shared<BasicToneV3Field>();
                derived->width = baseField->width;
                derived->height = baseField->height;
                derived->slope = baseField->slope;
                derived->intercept.resize(baseField->intercept.size());
                const size_t count = baseField->intercept.size();
                const float* baseIntercept = baseField->intercept.data();
                const float* baseSlope = baseField->slope.data();
                float* dstIntercept = derived->intercept.data();
                for (size_t i = 0; i < count; ++i) {
                    dstIntercept[i] = baseIntercept[i] + log2Exposure * (1.0f - baseSlope[i]);
                }
                caches.basicToneFieldCache.hasDerivedExposure = true;
                caches.basicToneFieldCache.derivedExposureBits = exposureBits;
                caches.basicToneFieldCache.derivedField = derived;
                return derived;
            };
            if (cacheBasicField && caches.basicToneFieldCache.baseField && caches.basicToneFieldCache.baseKey == fieldKey) {
                local_.basicToneField = resolveDerivedExposure(caches.basicToneFieldCache.baseField);
            } else {
                std::shared_ptr<BasicToneV3Field> computed;
                const RGB buildWb = cacheBasicField ? unitWB : exposureWB;
                if (fieldAfterCalibration) {
                    const PreparedCameraCalibration prepCal = prepareCameraCalibration(state.cameraCalibration);
                    auto applyCal = [](const RGB& p, const void* ctx) -> RGB {
                        return applyCameraCalibrationPixel(p, *static_cast<const PreparedCameraCalibration*>(ctx));
                    };
                    computed = std::make_shared<BasicToneV3Field>(buildBasicToneV3Field(
                        fieldPixels, fieldW, fieldH, fieldToSrgb, buildWb,
                        prepCal.active ? +applyCal : nullptr, &prepCal,
                        atmosphereSourceWidth_, atmosphereSourceHeight_));
                } else {
                    computed = std::make_shared<BasicToneV3Field>(buildBasicToneV3Field(
                        fieldPixels, fieldW, fieldH, fieldToSrgb, buildWb,
                        atmosphereSourceWidth_, atmosphereSourceHeight_));
                }
                ++caches.basicToneFieldBuildCount;
                if (cacheBasicField) {
                    caches.basicToneFieldCache.baseKey = std::move(fieldKey);
                    caches.basicToneFieldCache.baseField = computed;
                    caches.basicToneFieldCache.hasDerivedExposure = false;
                    caches.basicToneFieldCache.derivedExposureBits = 0;
                    caches.basicToneFieldCache.derivedField.reset();
                    local_.basicToneField = resolveDerivedExposure(caches.basicToneFieldCache.baseField);
                } else {
                    local_.basicToneField = std::move(computed);
                }
            }
        }
    }

    return RenderStatus::Ok;
}

std::optional<RenderStatus> PipelineRenderEngine::dispatchGpuOrCpuStages() {
    auto& state = *pipeline_.state_;
    auto& caches = *pipeline_.fieldCaches_;

    const bool waveletActive = features_.wavelet;
    const bool effectsActive = features_.effects;
    const bool neighborhoodActive = features_.neighborhood();
    const bool geometryActive = features_.geometry;

    if (local_.outputTarget == RenderOutputTarget::GpuSurface && !gpuPipeline_) {
        if (pipeline_.gpuConfig_.mode == GpuMode::Force) {
            caches.unsupportedReason = UnsupportedReason::ForceGpu;
        }
        return RenderStatus::Unsupported;
    }

#if defined(SONY2FUJI_ENABLE_METAL) || defined(SONY2FUJI_ENABLE_GLES) || defined(SONY2FUJI_ENABLE_D3D11)
    auto& rawCache = *pipeline_.rawCache_;
    auto& viewport = *pipeline_.viewportCache_;
    auto* runtime = pipeline_.runtime_.get();
    // 后端直接读取 RAW 或视口 RAW 缓存；Auto 回退时再从缓存恢复 CPU 工作图。
    const GpuSourceSpan activeGpuSourceSpan = gpuSourceIsViewportRaw_ ? viewport.viewportRawCache.sourceSpan()
        : (gpuSourceIsFullRaw_ ? rawCache.rawCache.sourceSpan() : GpuSourceSpan::fromImageData(image_));
    const uint64_t activeGpuRevision = !previewToBuffer_ ? 0
        : (gpuSourceIsViewportRaw_ ? viewport.viewportRawRevision
            : (gpuSourceIsFullRaw_ && runtime ? runtime->rawRevision : 0));
    // 运行一个编译进来的 GPU 后端并统一处理结果：成功即出图；显存不足直接失败；Force 不伪装成功；
    // Auto 恢复 CPU 工作图后返回 nullopt，继续走 CPU 链。
    auto runGpuBackend = [&](RenderBackend backend, bool moveLargeRawCache, bool handlesGeometry, auto&& render)
        -> std::optional<RenderStatus> {
        checkProcessingCancellation();
        uint32_t width = static_cast<uint32_t>(activeGpuSourceSpan.width);
        uint32_t height = static_cast<uint32_t>(activeGpuSourceSpan.height);
        if (handlesGeometry && geometryActive) {
            const RenderStatus status = computeTargetSize(local_, nativeWidth_, nativeHeight_, &width, &height);
            if (status != RenderStatus::Ok) return status;
        } else if (!geometryActive) {
            const RenderStatus status = computeTargetSize(local_, width, height, &width, &height);
            if (status != RenderStatus::Ok) return status;
        }
        ImageData rendered;
        const GpuRenderOutcome outcome = render(activeGpuSourceSpan, width, height, rendered);
        if (outcome.succeeded()) {
            caches.lastBackend = backend;
            caches.gpuFallbackReason = GpuFallbackReason::None;
            caches.gpuErrorDetail.clear();
            image_ = std::move(rendered);
            return finalizeAndWriteOutput(
                outcome.appliedGeometry, outcome.appliedOutputSharpening, outcome.wroteDirectBuffer);
        }
        caches.gpuFallbackReason = fallbackReasonFromFault(outcome.fault);
        caches.gpuErrorDetail = outcome.message;
        if (outcome.failure == GpuFailureKind::OutOfMemory) {
            if (runtime) {
                runtime->releaseGpuSourceCaches();
                runtime->releaseGpuWorkspaces();
            }
            return RenderStatus::OutOfMemory;
        }
        if (pipeline_.gpuConfig_.mode == GpuMode::Force) {
            if (outcome.failure == GpuFailureKind::Unsupported) {
                caches.unsupportedReason = UnsupportedReason::ForceGpu;
                return RenderStatus::Unsupported;
            }
            return RenderStatus::ProcessingError;
        }
        if (gpuSourceIsViewportRaw_) {
            image_ = viewport.viewportRawCache.toImageData();
        } else if (gpuSourceIsFullRaw_) {
            if (moveLargeRawCache &&
                rawCache.rawCache.byteSize() > WaveletRenderCache::defaultPreviewBudget && !previewToBuffer_) {
                image_ = rawCache.rawCache.toImageData();
                rawCache.rawCache.reset();
                viewport.clearViewportRawCache();
                if (runtime) {
                    runtime->releaseGpuSourceCaches();
                    runtime->releaseGpuWorkspaces();
                }
            } else {
                image_ = rawCache.rawCache.toImageData();
            }
        }
        return std::nullopt;
    };
#endif
#if defined(SONY2FUJI_ENABLE_METAL)
    if (gpuPipeline_) {
        local_.geometry = state.geometry;
        local_.applyGeometryOnGpu = geometryActive;
        local_.applyOutputSharpeningOnGpu =
            local_.outputFormat != RenderOutputFormat::DNG && local_.outputSharpening != OutputSharpening::Off;
        local_.directOutBuffer = (local_.outputTarget == RenderOutputTarget::Buffer &&
                                  local_.outputFormat != RenderOutputFormat::DNG &&
                                  !outImage_ && !migrationFrame_ &&
                                  (local_.outputFormat == RenderOutputFormat::RGB8 ||
                                   local_.outputFormat == RenderOutputFormat::RGBA8))
            ? outBuffer_ : nullptr;
        const auto finished = runGpuBackend(RenderBackend::Metal, true, true,
            [&](const GpuSourceSpan& source, uint32_t width, uint32_t height, ImageData& rendered) {
                if (!runtime->metalRenderer) runtime->metalRenderer = std::make_unique<MetalPhotoRenderer>();
                if (runtime->filterContext) {
                    runtime->filterContext->nativeDevice = runtime->metalRenderer->metalDeviceHandle();
                    runtime->filterContext->nativeQueue = runtime->metalRenderer->metalCommandQueueHandle();
                }
                return runtime->metalRenderer->renderWithOutcome(source, colorSpace_, local_, width, height,
                    activeGpuRevision, rendered);
            });
        if (finished) return *finished;
        local_.applyGeometryOnGpu = false;
        local_.applyOutputSharpeningOnGpu = false;
        local_.directOutBuffer = nullptr;
    }
#endif
#if defined(SONY2FUJI_ENABLE_GLES)
    if (gpuPipeline_) {
        local_.geometry = state.geometry;
        local_.applyGeometryOnGpu = geometryActive;
        local_.applyOutputSharpeningOnGpu =
            local_.outputFormat != RenderOutputFormat::DNG && local_.outputSharpening != OutputSharpening::Off;
        local_.directOutBuffer = (local_.outputTarget == RenderOutputTarget::Buffer &&
                                  local_.outputFormat != RenderOutputFormat::DNG &&
                                  !outImage_ && !migrationFrame_ &&
                                  (local_.outputFormat == RenderOutputFormat::RGB8 ||
                                   local_.outputFormat == RenderOutputFormat::RGBA8))
            ? outBuffer_ : nullptr;
        const auto finished = runGpuBackend(RenderBackend::Gles, false, kGlesGeometrySupported,
            [&](const GpuSourceSpan& source, uint32_t width, uint32_t height, ImageData& rendered) {
                if (!runtime->glesRenderer) runtime->glesRenderer = std::make_unique<GlesPhotoRenderer>();
                auto syncGlesFilterCtx = [&]() {
                    if (!runtime->filterContext) return;
                    void* dpy = runtime->glesRenderer->glesDisplayHandle();
                    void* ctx = runtime->glesRenderer->glesContextHandle();
                    void* surf = runtime->glesRenderer->glesSurfaceHandle();
                    if (dpy && ctx && surf &&
                        (runtime->filterContext->nativeDevice != dpy ||
                         runtime->filterContext->nativeQueue != ctx ||
                         runtime->filterContext->nativeSurface != surf)) {
                        runtime->filterContext->device.reset();
                        runtime->filterContext->nativeDevice = dpy;
                        runtime->filterContext->nativeQueue = ctx;
                        runtime->filterContext->nativeSurface = surf;
                    }
                };
                syncGlesFilterCtx();
                GpuRenderOutcome glesOutcome;
                if (local_.outputTarget == RenderOutputTarget::GpuSurface && local_.gpuSurface != nullptr) {
                    if (width != local_.gpuSurface->width || height != local_.gpuSurface->height) {
                        glesOutcome = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                            "Target GPU surface dimensions do not match render target size"};
                    } else {
                        glesOutcome = runtime->glesRenderer->renderToSurface(
                            source, colorSpace_, local_, *local_.gpuSurface, local_.gpuStats, activeGpuRevision);
                    }
                } else {
                    glesOutcome = runtime->glesRenderer->renderWithOutcome(
                        source, colorSpace_, local_, width, height, activeGpuRevision, rendered);
                }
                syncGlesFilterCtx();
                return glesOutcome;
            });
        if (finished) return *finished;
        local_.applyGeometryOnGpu = false;
        local_.applyOutputSharpeningOnGpu = false;
        local_.directOutBuffer = nullptr;
    }
#endif
#if defined(SONY2FUJI_ENABLE_D3D11)
    if (gpuPipeline_) {
        local_.geometry = state.geometry;
        local_.applyGeometryOnGpu = geometryActive;
        local_.applyOutputSharpeningOnGpu =
            local_.outputFormat != RenderOutputFormat::DNG && local_.outputSharpening != OutputSharpening::Off;
        local_.directOutBuffer = (local_.outputTarget == RenderOutputTarget::Buffer &&
                                  local_.outputFormat != RenderOutputFormat::DNG &&
                                  !outImage_ && !migrationFrame_ &&
                                  (local_.outputFormat == RenderOutputFormat::RGB8 ||
                                   local_.outputFormat == RenderOutputFormat::RGBA8))
            ? outBuffer_ : nullptr;
        const auto finished = runGpuBackend(RenderBackend::D3d11, true, true,
            [&](const GpuSourceSpan& source, uint32_t width, uint32_t height, ImageData& rendered) {
                if (!runtime->d3dRenderer) runtime->d3dRenderer = std::make_unique<D3D11PhotoRenderer>();
                if (runtime->filterContext) {
                    void* dev = runtime->d3dRenderer->d3d11DeviceHandle();
                    void* ctx = runtime->d3dRenderer->d3d11ContextHandle();
                    if (runtime->filterContext->nativeDevice != dev || runtime->filterContext->nativeQueue != ctx) {
                        runtime->filterContext->device.reset();
                        runtime->filterContext->eawDevice.reset();
                        runtime->filterContext->nativeDevice = dev;
                        runtime->filterContext->nativeQueue = ctx;
                    }
                }
                GpuRenderOutcome res;
                if (local_.outputTarget == RenderOutputTarget::GpuSurface && local_.gpuSurface != nullptr) {
                    if (width != local_.gpuSurface->width || height != local_.gpuSurface->height) {
                        res = {GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability,
                            "Target GPU surface dimensions do not match render target size"};
                    } else {
                        res = runtime->d3dRenderer->renderToSurface(
                            source, colorSpace_, local_, *local_.gpuSurface, local_.gpuStats, activeGpuRevision);
                    }
                } else {
                    res = runtime->d3dRenderer->renderWithOutcome(
                        source, colorSpace_, local_, width, height, activeGpuRevision, rendered);
                }
                if (runtime->filterContext) {
                    void* dev = runtime->d3dRenderer->d3d11DeviceHandle();
                    void* ctx = runtime->d3dRenderer->d3d11ContextHandle();
                    if (runtime->filterContext->nativeDevice != dev || runtime->filterContext->nativeQueue != ctx) {
                        runtime->filterContext->device.reset();
                        runtime->filterContext->eawDevice.reset();
                        runtime->filterContext->nativeDevice = dev;
                        runtime->filterContext->nativeQueue = ctx;
                    }
                }
                return res;
            });
        if (finished) return *finished;
        local_.applyGeometryOnGpu = false;
        local_.applyOutputSharpeningOnGpu = false;
        local_.directOutBuffer = nullptr;
    }
#endif

    if (local_.outputTarget == RenderOutputTarget::GpuSurface) {
        if (pipeline_.gpuConfig_.mode == GpuMode::Force) {
            caches.unsupportedReason = UnsupportedReason::ForceGpu;
        }
        return RenderStatus::Unsupported;
    }

    // A pixel-radius filter must run at source resolution for preview/export parity.
    if (!neighborhoodActive && !geometryActive && local_.intent == RenderIntent::Preview && local_.sharpening <= 0.0f &&
        local_.noiseReduction <= 0.0f && !state.defringe.active() && chromaMode_ == 0 && !effectsActive && (!waveletActive || fastWavelet_)) {
        uint32_t width = 0, height = 0;
        const RenderStatus status = computeTargetSize(local_, static_cast<uint32_t>(image_.width), static_cast<uint32_t>(image_.height), &width, &height);
        if (status != RenderStatus::Ok) return status;
        if (width != static_cast<uint32_t>(image_.width) || height != static_cast<uint32_t>(image_.height))
            image_ = resizeBilinear(image_, width, height);
    }

    const auto cpuToSrgb = local_.hasCustomToSrgb
        ? local_.customToSrgb
        : ColorConverter::getConversionMatrix(colorSpace_, ColorSpace::sRGB);
    const bool applyMatrix = local_.hasCustomToSrgb || colorSpace_ != ColorSpace::sRGB;
    auto lookConfig = pipeline_.gpuConfig_;
    if (cpuAnalysis_ || contractCPU_ || gpuPipeline_ || features_.stagedOperatorActive() ||
        features_.defringe || features_.sharpenV2Luminance) {
        lookConfig.mode = GpuMode::Off;
    }
    CpuStagePass pass;
    pass.basicV3 = basicV3_;
    pass.basicTone = basicTone_;
    pass.applyMatrix = applyMatrix;
    pass.toSrgb = cpuToSrgb;
    pass.exposureWB = RGB(exposure_ * wb_.r, exposure_ * wb_.g, exposure_ * wb_.b);
    pass.displayInput = displayInput_;
    pass.lookConfig = lookConfig;
    pass.analysisWidth = atmosphereSourceWidth_;
    pass.analysisHeight = atmosphereSourceHeight_;
    pass.stopBeforeHsl = preHsl_ != nullptr;
    pass.dehaze = &caches.dehazeAnalysis;
    pass.clarity = &caches.clarityField;
    if (local_.basicToneField && !local_.basicToneField->empty() &&
        image_.width == basicFieldSourceWidth_ && image_.height == basicFieldSourceHeight_) {
        pass.basicField = local_.basicToneField.get();
    }
    colorSpace_ = ColorSpace::sRGB;
    RenderStatus status = runCpuStageChain(image_, local_, pass);
    if (status != RenderStatus::Ok) return status;
    if (preHsl_) {
        status = pipeline_.finishGeometry(local_, image_, nativeWidth_, nativeHeight_);
        if (status == RenderStatus::Ok) *preHsl_ = std::move(image_);
        return status;
    }

    return std::nullopt;
}

RenderStatus PipelineRenderEngine::finalizeAndWriteOutput(
    bool gpuAppliedGeometry,
    bool gpuAppliedOutputSharpening,
    bool gpuWroteDirectBuffer
) {
    return pipeline_.finishOutput(
        local_,
        image_,
        outBuffer_,
        nativeWidth_,
        nativeHeight_,
        migrationFrame_,
        outImage_,
        gpuAppliedGeometry,
        gpuAppliedOutputSharpening,
        gpuWroteDirectBuffer);
}

RenderStatus Pipeline::processImpl(
    const RenderParams& params,
    OwnedPixelBuffer* outBuffer,
    ImageData* preHsl,
    std::shared_ptr<LUT3D> previewLut,
    MigrationFrame* migrationFrame,
    ImageData* outImage
) {
    PipelineRenderEngine engine(*this, params, outBuffer, preHsl, std::move(previewLut), migrationFrame, outImage);
    return engine.run();
}

} // namespace sony2fuji
