#include "backends/gpu/metal/metal_photo_internal.h"
#include "backends/gpu/metal/metal_embedded_libraries.h"
#include "base/processing_cancellation.h"
#include "domain/gpu_plan/gpu_execution_plan.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "domain/effects/photo_sharpen_v2.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <memory>
#include <new>
#include <vector>

#if defined(__APPLE__)

namespace sony2fuji::metal_photo {
namespace {

bool setupSpatialAndGeometryPlan(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    MetalContext& context = *state.context;

    state.spotHealActive = renderParams.spotHeal.active();
    state.hasPreLookLinearStages = renderParams.hasPreLookLinearStages();
    state.defringeActive = renderParams.defringe.active();
    state.maskDehazeV5Active = localMasksNeedBasicV5Dehaze(renderParams.processingVersion, renderParams.localMasks);
    state.maskContrastV5Active = localMasksNeedBasicV5Contrast(renderParams.processingVersion, renderParams.localMasks);
    state.maskClarityV5Active = localMasksNeedBasicV5Clarity(renderParams.processingVersion, renderParams.localMasks);
    state.maskTextureV5Active = localMasksNeedBasicV5Texture(renderParams.processingVersion, renderParams.localMasks);
    state.postLookMaskReadsColor = localMasksPostLookV5ReadsColor(renderParams.processingVersion, renderParams.localMasks, renderParams.displayInput);
    state.dehazeActive = (renderParams.atmosphere.dehaze != 0.0f) || state.maskDehazeV5Active;
    state.clarityActive = (renderParams.atmosphere.clarity != 0.0f) || state.maskClarityV5Active;
    state.textureActive = (renderParams.atmosphere.texture != 0.0f) || state.maskTextureV5Active;
    state.sharpenV2Active = renderParams.sharpening > 0.0f && renderParams.sharpenV2.luminanceV2;
    state.filmOpticsActive = renderParams.filmOptics.active();

    state.inputWidth = static_cast<uint32_t>(state.inputSpan.width);
    state.inputHeight = static_cast<uint32_t>(state.inputSpan.height);
    state.earlyResize = metalCanEarlyResize(
        renderParams, state.inputWidth, state.inputHeight, state.targetWidth, state.targetHeight);
    state.processingWidth = state.earlyResize ? state.targetWidth : state.inputWidth;
    state.processingHeight = state.earlyResize ? state.targetHeight : state.inputHeight;
    if (!checkedCount(state.processingWidth, state.processingHeight, &state.processingCount)) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Processing pixel count exceeds Metal 32-bit limit");
    }

    state.texV5Grid = {};
    if (state.textureActive && usesBasicV5Controls(renderParams.processingVersion)) {
        state.texV5Grid = resolveTextureV5GridParamsForImage(
            static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight),
            renderParams.atmosphereSourceWidth, renderParams.atmosphereSourceHeight, renderParams.roiMap);
        state.texSigma = 1.0f;
        state.texRadius = state.texV5Grid.active
            ? static_cast<uint32_t>(state.texV5Grid.haloPx() + state.texV5Grid.s) : 0u;
    } else {
        const auto [texDiagW, texDiagH] = resolveTextureSourceSize(
            static_cast<int>(state.processingWidth), static_cast<int>(state.processingHeight), renderParams.roiMap);
        state.texSigma = state.textureActive ? textureBlurSigma(texDiagW, texDiagH) : 1.0f;
        state.texRadius = state.textureActive
            ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * state.texSigma)), 2, 12)) : 0u;
    }
    state.sharpSigma = std::clamp(renderParams.sharpenV2.radius, 0.5f, 3.0f);
    state.sharpRadius = state.sharpenV2Active
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * state.sharpSigma)), 1, 9)) : 0u;
    state.sharpMaskRadius = (state.sharpenV2Active && renderParams.sharpenV2.masking > 0.0f)
        ? static_cast<uint32_t>(std::clamp(static_cast<int>(std::ceil(3.0f * 0.5f * state.sharpSigma)), 1, 5)) : 0u;

    state.dummyFieldBuffer = acquireFloatBuffer(
        context.device, state.session ? &state.session->dummyFieldBuf : nullptr,
        std::vector<float>{0.0f}, state.smallBufferBudget);
    if (!state.dummyFieldBuffer) {
        return state.failWith(GpuFailureKind::ProcessingError,
            GpuBackendFault::DeviceError,
            "Failed to allocate Metal spatial dummy buffer");
    }
    state.dehazeFieldBuffer = state.dummyFieldBuffer;
    state.clarityFieldBuffer = state.dummyFieldBuffer;
    state.maskClarityFieldBuffer = state.dummyFieldBuffer;

    state.diagSrcW = renderParams.atmosphereSourceWidth > 0 ? renderParams.atmosphereSourceWidth : static_cast<int>(state.processingWidth);
    state.diagSrcH = renderParams.atmosphereSourceHeight > 0 ? renderParams.atmosphereSourceHeight : static_cast<int>(state.processingHeight);
    state.hasPreDehaze = state.dehazeActive && renderParams.precomputedDehaze && !renderParams.precomputedDehaze->slope.empty();
    state.hasPreClarity = state.clarityActive && renderParams.precomputedClarity && !renderParams.precomputedClarity->empty();
    state.hasPreMaskClarity = state.maskClarityV5Active && renderParams.atmosphere.clarity != 0.0f &&
        renderParams.precomputedMaskClarity && !renderParams.precomputedMaskClarity->empty();
    state.hasPreFilmOptics = state.filmOpticsActive && renderParams.precomputedFilmOptics && !renderParams.precomputedFilmOptics->empty();
    state.needDehazeAnalysis = state.dehazeActive && !state.hasPreDehaze;
    state.needClarityAnalysis = state.clarityActive && !state.hasPreClarity;
    state.needMaskClarityAnalysis = state.maskClarityV5Active && renderParams.atmosphere.clarity != 0.0f && !state.hasPreMaskClarity;
    state.needFilmOpticsBuild = state.filmOpticsActive && !state.hasPreFilmOptics;

    if (state.hasPreDehaze) {
        std::vector<float> dehazeData;
        packDehazeAnalysisBuffer(*renderParams.precomputedDehaze, dehazeData, state.dehazeParamsTemplate);
        if (state.session) state.session->dehazeGpuKey = 0;
        state.dehazeFieldBuffer = acquireFloatBuffer(
            context.device, state.session ? &state.session->dehazeFieldBuf : nullptr, dehazeData, state.smallBufferBudget);
        if (!state.dehazeFieldBuffer) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to upload Metal precomputed dehaze field buffer");
        }
    }
    if (state.hasPreClarity) {
        std::vector<float> clarityData;
        packClarityFieldBuffer(*renderParams.precomputedClarity, clarityData, state.clarityParamsTemplate);
        if (state.session) state.session->clarityGpuKey = 0;
        state.clarityFieldBuffer = acquireFloatBuffer(
            context.device, state.session ? &state.session->clarityFieldBuf : nullptr, clarityData, state.smallBufferBudget);
        if (!state.clarityFieldBuffer) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to upload Metal precomputed clarity field buffer");
        }
    }
    if (state.hasPreMaskClarity) {
        std::vector<float> clarityData;
        packClarityFieldBuffer(*renderParams.precomputedMaskClarity, clarityData, state.maskClarityParamsTemplate);
        if (state.session) state.session->maskClarityGpuKey = 0;
        state.maskClarityFieldBuffer = acquireFloatBuffer(
            context.device, state.session ? &state.session->maskClarityFieldBuf : nullptr, clarityData, state.smallBufferBudget);
        if (!state.maskClarityFieldBuffer) {
            return state.failWith(GpuFailureKind::ProcessingError,
                GpuBackendFault::DeviceError,
                "Failed to upload Metal precomputed mask clarity field buffer");
        }
    }
    if (state.hasPreFilmOptics) {
        if (!uploadPrecomputedFilmOpticsGlow(state, *renderParams.precomputedFilmOptics, renderParams.filmOptics,
                state.preFilmOpticsGlow, state.preFilmOpticsComp)) {
            return false;
        }
    }
    return true;
}

bool setupBufferSizesAndTier(PhotoRenderState& state) {
    const RenderParams& renderParams = state.renderParams;
    MetalContext& context = *state.context;

    state.inputBytes = state.inputCount * sizeof(RGB);
    state.doGeom = renderParams.applyGeometryOnGpu && renderParams.geometry.active();
    state.geomW = state.processingWidth;
    state.geomH = state.processingHeight;
    if (state.doGeom) {
        const MetalGeomCanvas mc = buildMetalGeomCanvas(state.processingWidth, state.processingHeight, renderParams.geometry);
        state.geomW = mc.outWidth;
        state.geomH = mc.outHeight;
        state.geomParams = mc.params;
    }
    if (!checkedCount(state.geomW, state.geomH, &state.geomCount)) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Geometry pixel count exceeds Metal 32-bit limit");
    }
    state.workBytes = state.processingCount * sizeof(RGB);
    state.geomBytes = state.geomCount * sizeof(RGB);
    state.dstBytes = state.targetCount * sizeof(RGB);
    state.directChannels = (renderParams.outputFormat == RenderOutputFormat::RGBA8) ? 4u : 3u;
    state.directUint8Bytes = renderParams.directOutBuffer != nullptr
        ? state.targetCount * static_cast<size_t>(state.directChannels) : 0u;

    if (!bindMetalTargetSurface(state)) return false;

#if TARGET_OS_IPHONE
    const size_t analogCap = 192u * 1024 * 1024;
    const size_t analogBudget = std::min<size_t>({
        analogCap,
        static_cast<size_t>(context.device.maxBufferLength),
        static_cast<size_t>(std::min<uint64_t>(state.iosBudget.residentBudgetBytes / 3u, SIZE_MAX))
    });
#else
    const size_t analogCap = 512u * 1024 * 1024;
    const size_t analogBudget = std::min<size_t>(analogCap, context.device.maxBufferLength);
#endif
    if (state.analogActive && state.workBytes > analogBudget) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "Image exceeds Metal RawLab Analog buffer budget");
    }
    state.analogPurpose = (renderParams.intent == RenderIntent::Preview)
        ? RAWLAB_ANALOG_PURPOSE_PREVIEW : RAWLAB_ANALOG_PURPOSE_EXPORT;

    const uint32_t savedWeightLayers = countSavedWeightLayersV5(renderParams.processingVersion, renderParams.localMasks, renderParams.displayInput);
    state.savedMaskWeightBytes = savedWeightLayers > 0u
        ? (static_cast<size_t>(savedWeightLayers) * state.processingCount * sizeof(float)) : 0u;
#if TARGET_OS_IPHONE
    state.fullResident = state.localReport.plannedTier == GpuExecutionTier::Resident &&
        state.inputBytes <= state.budget && state.workBytes <= state.budget &&
        state.savedMaskWeightBytes <= state.budget &&
        state.geomBytes <= state.budget && state.dstBytes <= state.budget &&
        state.directUint8Bytes <= state.budget;
    if (!state.fullResident) {
        const GpuStageSet iosStages = photoGpuStages(
            renderParams, state.geomW != state.targetWidth || state.geomH != state.targetHeight);
        const GpuPlanSize iosPlanSize{
            state.inputWidth, state.inputHeight, state.processingWidth, state.processingHeight,
            state.geomW, state.geomH, state.targetWidth, state.targetHeight,
            static_cast<uint32_t>(renderParams.atmosphereSourceWidth > 0 ? renderParams.atmosphereSourceWidth : 0),
            static_cast<uint32_t>(renderParams.atmosphereSourceHeight > 0 ? renderParams.atmosphereSourceHeight : 0),
            savedWeightLayers,
            usesBasicV5Controls(renderParams.processingVersion) &&
                (state.targetWidth < state.geomW || state.targetHeight < state.geomH ||
                 state.targetWidth < state.inputWidth || state.targetHeight < state.inputHeight)
        };
        const GpuExecutionPlan iosPlan = planGpuExecution(iosStages, iosPlanSize, state.iosBudget);
        state.localReport.bandRows = iosPlan.bandRows;
        state.localReport.haloRows = iosPlan.haloRows;
    }
#else
    state.fullResident = state.inputBytes <= state.budget && state.workBytes <= state.budget &&
        state.savedMaskWeightBytes <= state.budget &&
        state.geomBytes <= state.budget && state.dstBytes <= state.budget &&
        state.directUint8Bytes <= state.budget;
    state.localReport.planned = true;
    state.localReport.plannedTier = state.fullResident
        ? GpuExecutionTier::Resident : GpuExecutionTier::Banded;
    state.localReport.retries = 0;
    state.localReport.workWidth = state.processingWidth;
    state.localReport.workHeight = state.processingHeight;
    state.localReport.plannedPeakBytes = state.fullResident
        ? (static_cast<uint64_t>(state.workBytes) * 2u + static_cast<uint64_t>(state.savedMaskWeightBytes))
        : static_cast<uint64_t>(state.budget);
    state.localReport.budgetBytes = static_cast<uint64_t>(state.budget);
#endif
    if (!state.fullResident && state.surfaceTexture != nil) {
        return state.failWith(GpuFailureKind::Unsupported,
            GpuBackendFault::UnsupportedCapability,
            "GPU surface output exceeds Metal single-buffer budget");
    }
    return true;
}

}

bool preparePhotoRenderState(PhotoRenderState& state) {
    return validateAndInitPipelines(state) &&
        setupBudgetAndLookBuffers(state) &&
        setupColorMatricesAndBasicField(state) &&
        setupSpatialAndGeometryPlan(state) &&
        setupBufferSizesAndTier(state);
}

}

namespace sony2fuji {

MetalPhotoRenderer::MetalPhotoRenderer() = default;

MetalPhotoRenderer::~MetalPhotoRenderer() {
    @autoreleasepool {
        impl_.reset();
    }
}

void MetalPhotoRenderer::releaseSourceCache() noexcept {
    if (!impl_) return;
    @autoreleasepool {
        impl_->releaseSourceCache();
    }
}

void MetalPhotoRenderer::releaseWorkspace() noexcept {
    if (!impl_) return;
    @autoreleasepool {
        impl_->releaseWorkspace();
    }
}

uint64_t MetalPhotoRenderer::sourceUploadCount() const noexcept {
    return impl_ ? impl_->sourceUploads : 0;
}

uint64_t MetalPhotoRenderer::commandBufferCount() const noexcept {
    return impl_ ? impl_->commandBuffers : 0;
}

uint64_t MetalPhotoRenderer::textureV5FieldBuilds() const noexcept {
    return impl_ ? impl_->texV5FieldBuilds : 0;
}

bool MetalPhotoRenderer::lastRenderResident() const noexcept {
    return impl_ && impl_->lastResident;
}

GpuExecutionReport MetalPhotoRenderer::lastExecutionReport() const noexcept {
    return lastReport_;
}

bool MetalPhotoRenderer::lastSourceZeroCopy() const noexcept {
    return impl_ && impl_->lastSourceZeroCopy;
}

bool MetalPhotoRenderer::lastUsedPrecompiledLibrary() const noexcept {
    return metal_photo::metalContext().usedPrecompiledLibrary;
}

bool MetalPhotoRenderer::hasPrecompiledLibrary() const noexcept {
    return hasEmbeddedMetalLibraries();
}

uint32_t MetalPhotoRenderer::loadedLibraryMask() noexcept {
    return metal_photo::metalContext().loadedLibraries.load(std::memory_order_acquire);
}

size_t MetalPhotoRenderer::sourceCacheBytes() const noexcept {
    return impl_ ? impl_->sourceCacheBytes() : 0u;
}

size_t MetalPhotoRenderer::workspaceBytes() const noexcept {
    return impl_ ? impl_->workspaceBytes() : 0u;
}

void* MetalPhotoRenderer::metalDeviceHandle() const noexcept {
    return (__bridge void*)metal_photo::metalContext().device;
}

void* MetalPhotoRenderer::metalCommandQueueHandle() const noexcept {
    return (__bridge void*)metal_photo::metalContext().queue;
}

GpuRenderOutcome MetalPhotoRenderer::renderWithOutcome(
    const GpuSourceSpan& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    uint64_t sourceRevision,
    ImageData& output
) {
    lastReport_ = {};
    GpuRenderOutcome outcome;
    @try {
        @autoreleasepool {
            try {
                if (!impl_) impl_ = std::make_unique<Impl>();
                if (metal_photo::renderPhotoMetalImpl(input, inputSpace, params, targetWidth, targetHeight,
                                                      output, outcome, impl_.get(), sourceRevision, &lastReport_)) {
                    outcome.failure = GpuFailureKind::None;
                    outcome.fault = GpuBackendFault::None;
                    outcome.message.clear();
                } else if (outcome.succeeded()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal photo render failed"};
                }
            } catch (const ProcessingCancelled&) {
                throw;
            } catch (const std::bad_alloc& error) {
                outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
            } catch (const std::exception& error) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
            } catch (...) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal photo render failed"};
            }
        }
    } @catch (NSException* exception) {
        const char* reason = exception.reason ? exception.reason.UTF8String : nullptr;
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
            reason && *reason ? reason : "Metal Objective-C exception"};
    }
    return outcome;
}

GpuRenderOutcome MetalPhotoRenderer::renderWithOutcome(
    const ImageData& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    uint64_t sourceRevision,
    ImageData& output
) {
    return renderWithOutcome(GpuSourceSpan::fromImageData(input), inputSpace, params,
        targetWidth, targetHeight, sourceRevision, output);
}

GpuRenderOutcome MetalPhotoRenderer::renderToSurface(
    const GpuSourceSpan& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    const GpuSurfaceDesc& surface,
    GpuRenderStatsRequest* stats,
    uint64_t sourceRevision
) {
    RenderParams copy = params;
    copy.outputTarget = RenderOutputTarget::GpuSurface;
    copy.outputFormat = RenderOutputFormat::RGBA8;
    copy.directOutBuffer = nullptr;
    copy.gpuSurface = &surface;
    copy.gpuStats = stats;
    ImageData unusedOutput;
    return renderWithOutcome(input, inputSpace, copy, surface.width, surface.height, sourceRevision, unusedOutput);
}

GpuRenderOutcome renderPhotoMetalWithOutcome(
    const ImageData& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ImageData& output,
    GpuExecutionReport* outReport
) {
    if (outReport) *outReport = {};
    GpuRenderOutcome outcome;
    @try {
        @autoreleasepool {
            try {
                if (metal_photo::renderPhotoMetalImpl(GpuSourceSpan::fromImageData(input), inputSpace, params,
                                                      targetWidth, targetHeight, output, outcome, nullptr, 0, outReport)) {
                    outcome.failure = GpuFailureKind::None;
                    outcome.fault = GpuBackendFault::None;
                    outcome.message.clear();
                } else if (outcome.succeeded()) {
                    outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal photo render failed"};
                }
            } catch (const ProcessingCancelled&) {
                throw;
            } catch (const std::bad_alloc& error) {
                outcome = {GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError, error.what()};
            } catch (const std::exception& error) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, error.what()};
            } catch (...) {
                outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError, "Metal photo render failed"};
            }
        }
    } @catch (NSException* exception) {
        const char* reason = exception.reason ? exception.reason.UTF8String : nullptr;
        outcome = {GpuFailureKind::ProcessingError, GpuBackendFault::DeviceError,
            reason && *reason ? reason : "Metal Objective-C exception"};
    }
    return outcome;
}

bool renderPhotoMetal(
    const ImageData& input,
    ColorSpace inputSpace,
    const RenderParams& params,
    uint32_t targetWidth,
    uint32_t targetHeight,
    ImageData& output
) {
    bool result = false;
    GpuRenderOutcome outcome;
    @try {
        @autoreleasepool {
            try {
                result = metal_photo::renderPhotoMetalImpl(
                    GpuSourceSpan::fromImageData(input), inputSpace, params, targetWidth, targetHeight, output, outcome);
            } catch (const ProcessingCancelled&) {
                throw;
            } catch (const std::bad_alloc&) {
                throw;
            } catch (...) {
                result = false;
            }
        }
    } @catch (NSException*) {
        result = false;
    }
    return result;
}

PhotoGpuCapabilities queryMetalPhotoCapabilities(uint32_t width, uint32_t height, uint32_t requiredLibraries) noexcept {
    PhotoGpuCapabilities caps{};
    caps.compiled = true;
    @autoreleasepool {
        metal_photo::MetalContext& context = metal_photo::metalContext();
        if (!context.device || !context.ready) return caps;
        caps.ready = true;
        if (requiredLibraries & kMetalLibSpatial) {
            caps.supportsSpatial = metal_photo::ensureMetalSpatialPipelines(context);
        } else {
            caps.supportsSpatial = context.spatialAttempted.load(std::memory_order_acquire)
                ? context.spatialReady.load(std::memory_order_acquire) : true;
        }
        if (requiredLibraries & kMetalLibEffects) {
            caps.supportsEffects = metal_photo::ensureMetalEffectsPipeline(context);
        } else {
            caps.supportsEffects = context.effectsAttempted.load(std::memory_order_acquire)
                ? (context.effectsPipeline != nil) : true;
        }
        if (requiredLibraries & kMetalLibDcp) {
            caps.supportsDcp = metal_photo::ensureMetalDcpPipeline(context);
        } else {
            caps.supportsDcp = context.dcpAttempted.load(std::memory_order_acquire)
                ? (context.baseDcpPipeline != nil) : true;
        }
        if (requiredLibraries & kMetalLibFilmOptics) {
            caps.supportsFilmOptics = metal_photo::ensureMetalFilmOpticsPipelines(context);
        } else {
            caps.supportsFilmOptics = context.filmOpticsAttempted.load(std::memory_order_acquire)
                ? context.filmOpticsReady.load(std::memory_order_acquire) : true;
        }
        size_t pixelCount = 0;
        if (!metal_photo::checkedCount(width, height, &pixelCount)) {
            caps.dimensionsSupported = false;
            return caps;
        }
#if TARGET_OS_IPHONE
        const GpuMemoryBudget iosBudget = metal_photo::currentIosMetalMemoryBudget(context.device);
        const size_t budget = static_cast<size_t>(std::min<uint64_t>(iosBudget.legacyResidentBufferBytes, SIZE_MAX));
        const size_t bandBudget = static_cast<size_t>(std::min<uint64_t>(iosBudget.bandBudgetBytes, SIZE_MAX));
        const size_t rowBytes = static_cast<size_t>(width) * sizeof(RGB);
        caps.residentBudgetBytes = budget;
        caps.dimensionsSupported = iosBudget.residentBudgetBytes > 0 && rowBytes > 0 &&
            rowBytes <= std::max(budget, bandBudget);
        const size_t analogCap = 192u * 1024 * 1024;
        caps.analogMaxBufferBytes = std::min<size_t>({
            analogCap,
            static_cast<size_t>(context.device.maxBufferLength),
            static_cast<size_t>(std::min<uint64_t>(iosBudget.residentBudgetBytes / 3u, SIZE_MAX))
        });
        const size_t fullRgbBytes = pixelCount * sizeof(RGB);
        caps.fitsResidentFullRes = caps.ready && caps.dimensionsSupported &&
            fullRgbBytes > 0 && fullRgbBytes <= budget &&
            static_cast<uint64_t>(fullRgbBytes) * 3u <= iosBudget.residentBudgetBytes &&
            (pixelCount * 4u) <= budget;
#else
        const size_t budget = metal_photo::metalBandBudget(context.device);
        const size_t rowBytes = static_cast<size_t>(width) * sizeof(RGB);
        caps.residentBudgetBytes = budget;
        caps.dimensionsSupported = rowBytes > 0 && rowBytes <= budget;
        const size_t analogCap = 512u * 1024 * 1024;
        caps.analogMaxBufferBytes = std::min<size_t>(analogCap, context.device.maxBufferLength);
        const size_t fullRgbBytes = pixelCount * sizeof(RGB);
        caps.fitsResidentFullRes = caps.ready && caps.dimensionsSupported &&
            fullRgbBytes > 0 && fullRgbBytes <= budget &&
            (pixelCount * 4u) <= budget;
#endif
        return caps;
    }
}

}

#else

namespace sony2fuji {

struct MetalPhotoRenderer::Impl {};
MetalPhotoRenderer::MetalPhotoRenderer() = default;
MetalPhotoRenderer::~MetalPhotoRenderer() = default;
void MetalPhotoRenderer::releaseSourceCache() noexcept {}
void MetalPhotoRenderer::releaseWorkspace() noexcept {}
uint64_t MetalPhotoRenderer::sourceUploadCount() const noexcept { return 0; }
uint64_t MetalPhotoRenderer::commandBufferCount() const noexcept { return 0; }
uint64_t MetalPhotoRenderer::textureV5FieldBuilds() const noexcept { return 0; }
bool MetalPhotoRenderer::lastRenderResident() const noexcept { return false; }
GpuExecutionReport MetalPhotoRenderer::lastExecutionReport() const noexcept { return {}; }
bool MetalPhotoRenderer::lastSourceZeroCopy() const noexcept { return false; }
bool MetalPhotoRenderer::lastUsedPrecompiledLibrary() const noexcept { return false; }
bool MetalPhotoRenderer::hasPrecompiledLibrary() const noexcept { return false; }
uint32_t MetalPhotoRenderer::loadedLibraryMask() noexcept { return 0; }
size_t MetalPhotoRenderer::sourceCacheBytes() const noexcept { return 0; }
size_t MetalPhotoRenderer::workspaceBytes() const noexcept { return 0; }
void* MetalPhotoRenderer::metalDeviceHandle() const noexcept { return nullptr; }
void* MetalPhotoRenderer::metalCommandQueueHandle() const noexcept { return nullptr; }
GpuRenderOutcome MetalPhotoRenderer::renderWithOutcome(
    const ImageData&, ColorSpace, const RenderParams&, uint32_t, uint32_t, uint64_t, ImageData&) {
    return {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled, "Metal backend is not enabled in this build"};
}
GpuRenderOutcome MetalPhotoRenderer::renderWithOutcome(
    const GpuSourceSpan&, ColorSpace, const RenderParams&, uint32_t, uint32_t, uint64_t, ImageData&) {
    return {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled, "Metal backend is not enabled in this build"};
}
GpuRenderOutcome MetalPhotoRenderer::renderToSurface(
    const GpuSourceSpan&, ColorSpace, const RenderParams&, const GpuSurfaceDesc&, GpuRenderStatsRequest*, uint64_t) {
    return {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled, "Metal backend is not enabled in this build"};
}
GpuRenderOutcome renderPhotoMetalWithOutcome(
    const ImageData&, ColorSpace, const RenderParams&, uint32_t, uint32_t, ImageData&, GpuExecutionReport* outReport) {
    if (outReport) *outReport = {};
    return {GpuFailureKind::Unsupported, GpuBackendFault::GpuDisabled, "Metal backend is not enabled in this build"};
}
bool renderPhotoMetal(const ImageData&, ColorSpace, const RenderParams&, uint32_t, uint32_t, ImageData&) {
    return false;
}
PhotoGpuCapabilities queryMetalPhotoCapabilities(uint32_t, uint32_t, uint32_t) noexcept {
    return {};
}

}

#endif
