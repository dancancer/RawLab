#include "pipeline/sdr/pipeline_field_caches.h"

#include "domain/color/lut_compatibility.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_state.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"
#include "codecs/hdr/hdr_image.h"
#include "codecs/raw/x3f_processor.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/filter_render_scope.h"
#include "backends/gpu/common/photo_gpu.h"
#include "sony2fuji/sony2fuji.h"

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "backends/ai/ai_session.h"
#endif

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace sony2fuji {
namespace {
#if defined(SONY2FUJI_ENABLE_GLES)
constexpr bool kGlesGeometrySupported = true;
#endif
void recordUnhandledX3fException(
    const RenderParams& params,
    X3fMode x3fMode,
    const char* detail,
    std::string& outX3fError
) noexcept {
    if (params.inputType != RenderInputType::Raw || !outX3fError.empty() || !detail || !*detail) return;
    try {
        if (Pipeline::isNormalX3f(params.inputPath.c_str(), x3fMode) ||
            hasX3fSignature(params.inputPath) || hasX3fExtension(params.inputPath)) {
            outX3fError = detail;
        }
    } catch (...) {
    }
}
}

RenderStatus Pipeline::process(const RenderParams& params, OwnedPixelBuffer* outBuffer) {
    try {
        beginAiOperation("render");
        const bool cancellable =
            params.outputTarget == RenderOutputTarget::Buffer ||
            params.outputTarget == RenderOutputTarget::GpuSurface ||
            params.intent == RenderIntent::Final;
        ProcessingCancellationScope scope(cancellable ? fieldCaches_->cancellation : ProcessingCancellation{});
        return processImpl(params, outBuffer);
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const hdr::Error& error) {
        return recordAiError(error.status, error.what());
    } catch (const std::bad_alloc& error) {
        return recordAiError(RenderStatus::OutOfMemory, error.what());
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    } catch (const ai::NotReady& error) {
        return recordAiError(RenderStatus::AiNotReady, error.what());
    } catch (const ai::Unsupported& error) {
        return recordAiError(RenderStatus::Unsupported, error.what());
#endif
    } catch (const std::exception& error) {
        fieldCaches_->processingErrorDetail = std::string("unhandled_exception: ") + error.what();
        recordUnhandledX3fException(params, state_->x3fMode, error.what(), fieldCaches_->x3fError);
        return recordAiError(RenderStatus::ProcessingError, error.what());
    } catch (...) {
        fieldCaches_->processingErrorDetail = "unhandled_unknown_exception";
        recordUnhandledX3fException(params, state_->x3fMode, "Unknown native processing failure", fieldCaches_->x3fError);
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
    } catch (const hdr::Error& error) {
        return recordAiError(error.status, error.what());
    } catch (const std::bad_alloc& error) {
        return recordAiError(RenderStatus::OutOfMemory, error.what());
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    } catch (const ai::NotReady& error) {
        return recordAiError(RenderStatus::AiNotReady, error.what());
    } catch (const ai::Unsupported& error) {
        return recordAiError(RenderStatus::Unsupported, error.what());
#endif
    } catch (const std::exception& error) {
        fieldCaches_->processingErrorDetail = std::string("unhandled_exception: ") + error.what();
        recordUnhandledX3fException(params, state_->x3fMode, error.what(), fieldCaches_->x3fError);
        return recordAiError(RenderStatus::ProcessingError, error.what());
    } catch (...) {
        fieldCaches_->processingErrorDetail = "unhandled_unknown_exception";
        recordUnhandledX3fException(params, state_->x3fMode, "Unknown native processing failure", fieldCaches_->x3fError);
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
        if (dpy && ctx &&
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
    const FilterRenderScope filterRender(runtime ? runtime->filterContext.get() : nullptr);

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
    const GpuSourceSpan activeGpuSourceSpan = gpuSourceIsViewportRaw_ ? viewport.viewportRawCache.sourceSpan()
        : (gpuSourceIsFullRaw_ ? rawCache.rawCache.sourceSpan() : GpuSourceSpan::fromImageData(image_));
    const uint64_t activeGpuRevision = !previewToBuffer_ ? 0
        : (gpuSourceIsViewportRaw_ ? viewport.viewportRawRevision
            : (gpuSourceIsFullRaw_ && runtime ? runtime->rawRevision : 0));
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
        if (outcome.failure == GpuFailureKind::LicenseRequired) return RenderStatus::LicenseRequired;
        if (outcome.failure == GpuFailureKind::Cancelled) return RenderStatus::Cancelled;
        if (pipeline_.gpuConfig_.mode == GpuMode::Force) {
            if (outcome.failure == GpuFailureKind::Unsupported) {
                caches.unsupportedReason = UnsupportedReason::ForceGpu;
                return RenderStatus::Unsupported;
            }
            setProcessingErrorIfEmpty(caches, caches.gpuErrorDetail.empty() ? "force_gpu_processing_error" : caches.gpuErrorDetail); return RenderStatus::ProcessingError;
        }
        if (local_.outputTarget == RenderOutputTarget::GpuSurface) {
            return RenderStatus::Unsupported;
        }
        if (gpuSourceIsViewportRaw_) {
            image_ = viewport.viewportRawCache.toImageData();
        } else if (gpuSourceIsFullRaw_) {
            if (moveLargeRawCache &&
                rawCache.rawCache.byteSize() > WaveletRenderCache::defaultPreviewBudget &&
                !previewToBuffer_ && !state.retainCachesAcrossExactRender) {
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
                const auto res = runtime->metalRenderer->renderWithOutcome(source, colorSpace_, local_, width, height,
                    activeGpuRevision, rendered);
                caches.gpuExecution = runtime->metalRenderer->lastExecutionReport();
                return res;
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
                    if (dpy && ctx &&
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
                        caches.gpuExecution = {};
                    } else {
                        glesOutcome = runtime->glesRenderer->renderToSurface(
                            source, colorSpace_, local_, *local_.gpuSurface, local_.gpuStats, activeGpuRevision);
                        caches.gpuExecution = runtime->glesRenderer->lastExecutionReport();
                    }
                } else {
                    glesOutcome = runtime->glesRenderer->renderWithOutcome(
                        source, colorSpace_, local_, width, height, activeGpuRevision, rendered);
                    caches.gpuExecution = runtime->glesRenderer->lastExecutionReport();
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
                        caches.gpuExecution = runtime->d3dRenderer->lastExecutionReport();
                    }
                } else {
                    res = runtime->d3dRenderer->renderWithOutcome(
                        source, colorSpace_, local_, width, height, activeGpuRevision, rendered);
                    caches.gpuExecution = runtime->d3dRenderer->lastExecutionReport();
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

    if (!neighborhoodActive && !geometryActive && local_.intent == RenderIntent::Preview && local_.sharpening <= 0.0f &&
        local_.noiseReduction <= 0.0f && !state.defringe.active() && chromaMode_ == 0 && !effectsActive && (!waveletActive || fastWavelet_) &&
        !localMasksNeedBasicV5PostLook(local_.processingVersion, local_.localMasks)) {
        uint32_t width = 0, height = 0;
        const RenderStatus status = computeTargetSize(local_, static_cast<uint32_t>(image_.width), static_cast<uint32_t>(image_.height), &width, &height);
        if (status != RenderStatus::Ok) return status;
        if (width != static_cast<uint32_t>(image_.width) || height != static_cast<uint32_t>(image_.height))
            image_ = resizeForVersion(image_, width, height, local_.processingVersion);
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
    pass.maskClarity = &caches.maskClarityField;
    pass.textureV5 = (local_.intent == RenderIntent::Preview) ? &caches.textureV5Field : nullptr;
    pass.resolvedSpotHeal = local_.resolvedSpotHeal.get();
    pass.spotHealAuxPatches = local_.spotHealAuxPatches.get();
    if ((features_.basicTone || localMasksNeedBasicV5Field(local_.processingVersion, local_.localMasks)) &&
        local_.computeBasicToneFieldOnGpu && !local_.basicToneField && !features_.spotHeal) {
        ensureCpuBasicToneField();
    }
    if (local_.basicToneField && !local_.basicToneField->empty() &&
        image_.width == basicFieldSourceWidth_ && image_.height == basicFieldSourceHeight_) {
        pass.basicField = local_.basicToneField.get();
    }
    colorSpace_ = ColorSpace::sRGB;
    RenderStatus status = runCpuStageChain(image_, local_, pass);
    if (status != RenderStatus::Ok) { if (status == RenderStatus::ProcessingError) setProcessingErrorIfEmpty(caches, "cpu_stage_chain_failed"); return status; }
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
    const RenderStatus status = pipeline_.finishOutput(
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
    if (status == RenderStatus::ProcessingError) {
        setProcessingErrorIfEmpty(*pipeline_.fieldCaches_, "finish_output_failed");
    }
    return status;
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
    const RenderStatus status = engine.run();
    // 只在成功时公布：失败时调用方会把这段文本当作失败原因显示。
    if (status == RenderStatus::Ok && fieldCaches_->lastRenderWasNormalX3f) {
        fieldCaches_->x3fError = rawCache_->x3fNotice;
    }
    return status;
}

}
