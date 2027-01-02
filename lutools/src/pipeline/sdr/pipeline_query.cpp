#include "pipeline/sdr/pipeline_state.h"

#include "codecs/raster/image_header_probe.h"
#include "domain/recipe/master_recipe_overlay.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/recipe/pipeline_recipe_wb.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "sony2fuji/dcp_look.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace sony2fuji {
namespace {

void finishPhotoGpuQueryParams(RenderParams& params, ProcessingVersion processingVersion) {
    params.basicV3 = usesBasicV3Controls(processingVersion);
    params.basicTone = params.basicV3 ? BasicToneV3{-params.highlights, params.shadows} : BasicToneV3{};
    params.applyGeometryOnGpu = params.geometry.active();
    params.analog = analogOptionsForRender(params.analog);
}

}

RenderParams photoGpuQueryParams(const PipelineEditState& state) {
    RenderParams params;
    if (state.hasCommittedEditState) {
        params.sharpening = state.committedEditState.sharpening;
        params.highlights = state.committedEditState.highlights;
        params.shadows = state.committedEditState.shadows;
    }
    applyMasterRecipeToneOverlay(state.masterRecipeWb, params.highlights, params.shadows);
    params.chromaDenoise = state.chromaDenoise;
    params.waveletActive = state.waveletDenoise.active();
    params.effects = state.photoEffects;
    params.filmOptics = state.filmOptics;
    params.analog = state.analog;
    params.atmosphere = state.atmosphere;
    params.sharpenV2 = state.sharpenV2;
    params.defringe = state.defringe;
    params.localMasks = state.localMasks;
    params.spotHeal = state.spotHeal;
    params.geometry = state.geometry;
    finishPhotoGpuQueryParams(params, state.processingVersion);
    return params;
}

RenderParams photoGpuQueryParams(const CanonicalEditState& edit, const GeometryOptions& geometry) {
    RenderParams params;
    params.sharpening = edit.sharpening;
    params.highlights = edit.highlights;
    params.shadows = edit.shadows;
    applyMasterRecipeToneOverlay(edit.masterRecipe, params.highlights, params.shadows);
    params.chromaDenoise = edit.chromaDenoise;
    params.waveletActive = edit.wavelet.active();
    params.effects = edit.effects;
    params.filmOptics = edit.filmOptics;
    params.analog = edit.analog;
    params.atmosphere = edit.atmosphere;
    params.sharpenV2 = edit.sharpenV2;
    params.defringe = edit.defringe;
    params.localMasks = edit.localMasks;
    params.spotHeal = edit.spotHeal;
    params.geometry = geometry;
    finishPhotoGpuQueryParams(params, edit.processingVersion);
    return params;
}

ProcessingVersion Pipeline::processingVersion() const noexcept {
    return state_->processingVersion;
}

bool Pipeline::usesLegacySonyCrop() const noexcept {
    return sony2fuji::usesLegacySonyCrop(state_->processingVersion);
}

RenderBackend Pipeline::lastBackend() const noexcept {
    return fieldCaches_->lastBackend;
}

void Pipeline::didRenderCpu() noexcept {
    fieldCaches_->lastBackend = RenderBackend::Cpu;
    fieldCaches_->gpuExecution = {};
}

void Pipeline::didRenderBackend(RenderBackend backend) noexcept {
    fieldCaches_->lastBackend = backend;
    fieldCaches_->gpuExecution = {};
}

void Pipeline::setRetainCachesAcrossExactRender(bool enabled) noexcept {
    state_->retainCachesAcrossExactRender = enabled;
}

UnsupportedReason Pipeline::unsupportedReason() const noexcept {
    return fieldCaches_->unsupportedReason;
}

GpuFallbackReason Pipeline::gpuFallbackReason() const noexcept {
    return fieldCaches_->gpuFallbackReason;
}

GpuExecutionReport Pipeline::gpuExecutionReport() const noexcept {
    return fieldCaches_->gpuExecution;
}

const std::string& Pipeline::gpuError() const noexcept {
    return fieldCaches_->gpuErrorDetail;
}

const std::string& Pipeline::processingError() const noexcept {
    return fieldCaches_->processingErrorDetail;
}

uint64_t Pipeline::dehazeAnalysisBuilds() const noexcept {
    return fieldCaches_->dehazeAnalysis.builds;
}

uint64_t Pipeline::clarityFieldBuilds() const noexcept {
    return fieldCaches_->clarityField.builds;
}

uint64_t Pipeline::maskClarityFieldBuilds() const noexcept {
    return fieldCaches_->maskClarityField.builds;
}

uint64_t Pipeline::textureV5FieldBuilds() const noexcept {
    return fieldCaches_->textureV5Field.builds;
}

size_t Pipeline::textureV5FieldCapacityBytes() const noexcept {
    return fieldCaches_->textureV5Field.ab.capacity() * sizeof(float);
}

uint64_t Pipeline::basicToneFieldBuildCount() const noexcept {
    return fieldCaches_->basicToneFieldBuildCount;
}

uint64_t Pipeline::basicToneFieldFullLoadCount() const noexcept {
    return fieldCaches_->basicToneFieldFullLoadCount;
}

bool PipelineViewportCache::acquireViewportRawResize(
    const PageAlignedRgbBuffer& rawCache,
    int targetWidth,
    int targetHeight,
    PipelineRuntimeState* runtime,
    ProcessingVersion version
) {
    const uint64_t curRawRev = runtime ? runtime->rawRevision : 0;
    const bool areaResize = usesBasicV5Controls(version) &&
        (targetWidth < rawCache.width || targetHeight < rawCache.height);
    if (curRawRev == 0 || viewportRawSourceRev != curRawRev ||
        viewportRawCache.width != targetWidth || viewportRawCache.height != targetHeight ||
        viewportRawAreaResize != areaResize || viewportRawCache.empty()) {
        const ImageData resized = resizeForVersion(
            rawCache.data(),
            rawCache.width,
            rawCache.height,
            static_cast<uint32_t>(targetWidth),
            static_cast<uint32_t>(targetHeight),
            version);
        if (!viewportRawCache.assignCopy(resized)) {
            return false;
        }
        ++viewportResizeBuilds;
        viewportRawSourceRev = curRawRev;
        viewportRawRevision = runtime ? ++runtime->gpuRevision : 0;
        viewportRawAreaResize = areaResize;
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

WaveletCacheDiagnostics Pipeline::waveletCacheDiagnostics() const {
    auto result = fieldCaches_->waveletCache.diagnostics;
    result.previewBytes = fieldCaches_->waveletCache.previewBytes();
    return result;
}

uint64_t Pipeline::editStateRevision() const noexcept {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return state_->editStateRevision;
}

bool Pipeline::hasCommittedEditState() const noexcept {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return state_->hasCommittedEditState;
}

bool Pipeline::getCommittedEditState(CanonicalEditState& outState) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!state_->hasCommittedEditState) {
        return false;
    }
    outState = state_->committedEditState;
    return true;
}

bool Pipeline::getCommittedHdrState(CanonicalEditState& outState) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!state_->hasCommittedEditState || !state_->committedEditState.isHdr) {
        return false;
    }
    outState = state_->committedEditState;
    return true;
}

bool Pipeline::requireSdrCommittedState(CanonicalEditState& outState) const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    if (!state_->hasCommittedEditState || state_->committedEditState.isHdr) {
        return false;
    }
    outState = state_->committedEditState;
    return true;
}

RenderStatus Pipeline::resolveStateWhiteBalanceIfNeeded(RenderParams& params) {
    const auto& mr = state_->masterRecipeWb;
    if (!mr.active) return RenderStatus::Ok;
    if (mr.stacksBase) {
        bool needsCam = false;
        const CanonicalEditState* committed = state_->hasCommittedEditState ? &state_->committedEditState : nullptr;
        const RenderStatus st = resolveMasterRecipeOverlayWb(
            mr, committed, state_->processingVersion, state_->x3fMode, state_->rawExposureMode,
            *rawCache_, fieldCaches_->cancellation, fieldCaches_->processingErrorDetail, params, needsCam);
        if (st != RenderStatus::Ok || !needsCam) return st;
    } else if (params.inputType != RenderInputType::Raw) {
        return RenderStatus::Ok;
    }
    RecipeWbRequest wbReq{};
    wbReq.inputPath = params.inputPath;
    wbReq.processingVersion = state_->processingVersion;
    wbReq.x3fMode = state_->x3fMode;
    wbReq.exposureMode = state_->rawExposureMode;
    wbReq.recipeActive = mr.active;
    wbReq.recipeStrength = mr.strength;
    wbReq.customWb = mr.stacksBase ? false : mr.customWb;
    wbReq.temperature = mr.stacksBase ? 6500.0f : mr.temperatureKelvin;
    wbReq.tint = mr.stacksBase ? mr.tintDelta : mr.tint;

    RecipeWbResult wbRes{};
    const RenderStatus status = resolveRecipeWhiteBalance(wbReq, wbRes);
    if (status == RenderStatus::Ok) {
        params.wbMode = wbRes.wbMode;
        if (wbRes.wbMode == RenderWhiteBalanceMode::Camera) {
            params.temperature = 6500.0f;
            params.tint = 0.0f;
        } else {
            params.temperature = wbRes.temperature;
            params.tint = wbRes.tint;
        }
        return RenderStatus::Ok;
    }
    if (status == RenderStatus::Unsupported &&
        mr.uncalibratedFallback == UncalibratedWbPolicy::FallbackCamera) {
        params.wbMode = RenderWhiteBalanceMode::Camera;
        params.temperature = 6500.0f;
        params.tint = 0.0f;
        return RenderStatus::Ok;
    }
    return status;
}

RenderStatus Pipeline::prepareStatefulParams(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    RenderParams& outParams,
    bool resolveMasterWb
) {
    if (options.viewportRoi.enabled) {
        const auto& roi = options.viewportRoi;
        if (!std::isfinite(roi.normX0) || !std::isfinite(roi.normY0) ||
            !std::isfinite(roi.normX1) || !std::isfinite(roi.normY1) ||
            roi.normX0 < 0.0 || roi.normY0 < 0.0 ||
            roi.normX1 > 1.0 || roi.normY1 > 1.0 ||
            roi.normX0 >= roi.normX1 || roi.normY0 >= roi.normY1) {
            return RenderStatus::InvalidArgument;
        }
    }
    if (editStateJson != nullptr) {
        if (!*editStateJson) {
            return RenderStatus::InvalidArgument;
        }
        CanonicalEditState parsed;
        std::string error;
        if (!parseCanonicalEditState(
                editStateJson, parsed, error, {RecipeParseMode::SessionState, true}) ||
            parsed.isHdr) {
            return RenderStatus::InvalidArgument;
        }
        const RenderStatus applyStatus = applyEditState(parsed, false);
        if (applyStatus != RenderStatus::Ok) {
            return applyStatus;
        }
    }

    bool hasCommitted = false;
    CanonicalEditState committed{};
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        hasCommitted = state_->hasCommittedEditState;
        if (hasCommitted) {
            if (state_->committedEditState.isHdr) {
                return RenderStatus::InvalidArgument;
            }
            committed = state_->committedEditState;
        }
    }

    outParams = hasCommitted ? committed.toRenderParams() : RenderParams{};
    outParams.inputType = options.inputType;
    outParams.inputPixelFormat = options.inputPixelFormat;
    if (!options.inputPath.empty()) {
        outParams.inputPath = options.inputPath;
    } else if (options.inputType == RenderInputType::Raw && hasCommitted) {
        outParams.inputPath = committed.inputPath;
    } else {
        outParams.inputPath.clear();
    }
    outParams.inputPixels = options.inputPixels;
    outParams.inputWidth = options.inputWidth;
    outParams.inputHeight = options.inputHeight;
    outParams.inputColorSpace = options.inputColorSpace;
    outParams.inputIsLinear = options.inputIsLinear;

    outParams.intent = options.intent;
    outParams.sizeMode = options.sizeMode;
    outParams.targetWidth = options.targetWidth;
    outParams.targetHeight = options.targetHeight;
    outParams.longEdge = options.longEdge;
    outParams.shortEdge = options.shortEdge;
    outParams.previewLongEdge = options.previewLongEdge;
    outParams.outputTarget = options.outputTarget;
    outParams.outputFormat = options.outputFormat;
    if (!options.outputPath.empty()) {
        outParams.outputPath = options.outputPath;
    } else if (options.outputTarget == RenderOutputTarget::File && hasCommitted) {
        outParams.outputPath = committed.outputPath;
    } else {
        outParams.outputPath.clear();
    }
    outParams.jpegQuality = options.jpegQuality != 0
        ? options.jpegQuality
        : (hasCommitted ? committed.jpegQuality : 95u);
    outParams.includeLocation = options.includeLocation;
    outParams.includeSerialNumbers = options.includeSerialNumbers;
    outParams.gpuSurface = options.gpuSurface;
    outParams.gpuStats = options.gpuStats;

    if (resolveMasterWb) {
        const RenderStatus wbStatus = resolveStateWhiteBalanceIfNeeded(outParams);
        if (wbStatus != RenderStatus::Ok) {
            return wbStatus;
        }
    }
    return RenderStatus::Ok;
}

RenderStatus Pipeline::renderWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    OwnedPixelBuffer* outBuffer,
    ViewportRoiResult* outRoi
) {
    if (outRoi) *outRoi = {};
    RenderParams params;
    const RenderStatus prep = prepareStatefulParams(options, editStateJson, params);
    if (prep != RenderStatus::Ok) return prep;

    TransientPreviewGuard guard(
        viewportCache_->interactivePreview, viewportCache_->viewportPreview, viewportCache_->viewportRoi, options);
    const RenderStatus status = process(params, outBuffer);
    if (outRoi) {
        *outRoi = viewportCache_->viewportRoiResult;
    }
    return status;
}

RenderStatus Pipeline::renderToImageDataWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    ImageData& outImage
) {
    RenderParams params;
    const RenderStatus prep = prepareStatefulParams(options, editStateJson, params);
    if (prep != RenderStatus::Ok) return prep;

    TransientPreviewGuard guard(
        viewportCache_->interactivePreview, viewportCache_->viewportPreview, viewportCache_->viewportRoi, options);
    return processToImageData(params, outImage);
}

RenderStatus Pipeline::createHslProbeWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    uint64_t sourceRevision,
    uint64_t requestRevision,
    HslProbeData& outProbe
) {
    RenderParams params;
    const RenderStatus prep = prepareStatefulParams(options, editStateJson, params);
    if (prep != RenderStatus::Ok) return prep;

    TransientPreviewGuard guard(
        viewportCache_->interactivePreview, viewportCache_->viewportPreview, viewportCache_->viewportRoi, options);
    return createHslProbe(params, sourceRevision, requestRevision, outProbe);
}

RenderStatus Pipeline::estimateAutoExposureWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    float& outExposureEv
) {
    RenderParams params;
    const RenderStatus prep = prepareStatefulParams(options, editStateJson, params);
    if (prep != RenderStatus::Ok) return prep;

    return estimateAutoExposure(params, outExposureEv);
}

RenderStatus Pipeline::sampleWbProbeWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    const WbProbeQuery& query,
    WbProbeResult& outResult
) {
    RenderParams params;
    const RenderStatus prep = prepareStatefulParams(options, editStateJson, params);
    if (prep != RenderStatus::Ok) return prep;

    return sampleWbProbe(params, query, outResult);
}

RenderStatus Pipeline::prepareAiWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    const AiProgressCallback& progress
) {
    RenderParams params;
    const RenderStatus prep = prepareStatefulParams(options, editStateJson, params);
    if (prep != RenderStatus::Ok) return prep;

    return prepareAi(params, progress);
}

RenderStatus Pipeline::previewLutCompatibilityWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    const char* configuration,
    OwnedPixelBuffer& outBuffer
) {
    RenderParams params;
    const RenderStatus prep = prepareStatefulParams(options, editStateJson, params);
    if (prep != RenderStatus::Ok) return prep;

    TransientPreviewGuard guard(
        viewportCache_->interactivePreview, viewportCache_->viewportPreview, viewportCache_->viewportRoi, options);
    return previewLutCompatibility(params, configuration, outBuffer);
}

RenderStatus Pipeline::migrateProcessingWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    ProcessingMigrationResult& outResult
) {
    RenderParams params;
    const RenderStatus prep = prepareStatefulParams(options, editStateJson, params);
    if (prep != RenderStatus::Ok) return prep;

    return migrateProcessing(params, outResult);
}

RenderStatus Pipeline::supportsFastFullResGpu(
    const FastFullResGpuQuery& query,
    const char* editStateJson,
    bool& outSupported
) const {
    outSupported = false;
    if (query.inputType < RenderInputType::Raw || query.inputType > RenderInputType::DisplayBuffer) {
        return RenderStatus::InvalidArgument;
    }
    if ((query.inputWidth == 0) != (query.inputHeight == 0)) {
        return RenderStatus::InvalidArgument;
    }

    ProcessingVersion pv = ProcessingVersion::Legacy;
    X3fMode x3f = X3fMode::Legacy;
    WaveletDenoiseOptions wavelet{};
    PhotoEffectsOptions effects{};
    FilmOpticsOptions filmOptics{};
    AnalogOptions analog{};
    bool masterCurveGpuSupported = true;
    bool channelCurvesGpuSupported = true;
    bool localMasksCurveGpuSupported = true;
    bool hasPreLookLinearStages = false;
    RenderParams stageParams;
    bool spatialActive = false;
    std::string lookPath;
    float lookStrength = 1.0f;
    std::string stateInputPath;
    bool isHdr = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        pv = state_->processingVersion;
        x3f = state_->x3fMode;
        wavelet = state_->waveletDenoise;
        effects = state_->photoEffects;
        filmOptics = state_->filmOptics;
        analog = state_->analog;
        hasPreLookLinearStages = state_->spotHeal.active() || state_->localMasks.active();
        stageParams = photoGpuQueryParams(*state_);
        spatialActive = hasPreLookLinearStages || state_->defringe.active() ||
            state_->atmosphere.active() || state_->chromaDenoise != 0 ||
            (state_->hasCommittedEditState && state_->committedEditState.sharpening > 0.0f &&
             state_->sharpenV2.luminanceV2);
        masterCurveGpuSupported = !state_->activeHuePreservingCurves() && state_->toneCurve.gpuSupported();
        channelCurvesGpuSupported = std::all_of(state_->channelCurves.begin(), state_->channelCurves.end(),
            [](const auto& curve) { return curve.gpuSupported(); });
        localMasksCurveGpuSupported = state_->localMasks.gpuSupported();
        if (state_->hasCommittedEditState) {
            lookPath = state_->committedEditState.lookPath;
            lookStrength = state_->committedEditState.lookStrength;
            stateInputPath = state_->committedEditState.inputPath;
            if (editStateJson == nullptr && state_->committedEditState.isHdr) {
                isHdr = true;
            }
        }
    }

    if (editStateJson != nullptr) {
        if (!*editStateJson) {
            return RenderStatus::InvalidArgument;
        }
        CanonicalEditState parsed;
        std::string error;
        if (!parseCanonicalEditState(
                editStateJson, parsed, error, {RecipeParseMode::SessionState, true})) {
            return RenderStatus::InvalidArgument;
        }
        if (parsed.isHdr) {
            isHdr = true;
        } else {
            ValidatedSdrEditState validated;
            if (!parsed.validateSdr(validated)) {
                return RenderStatus::InvalidArgument;
            }
            pv = parsed.processingVersion;
            x3f = parsed.x3fMode;
            wavelet = validated.wavelet;
            effects = parsed.effects;
            filmOptics = parsed.filmOptics;
            analog = parsed.analog;
            hasPreLookLinearStages = parsed.spotHeal.active() || parsed.localMasks.active();
            stageParams = photoGpuQueryParams(parsed, validated.geometry);
            spatialActive = hasPreLookLinearStages || parsed.defringe.active() ||
                parsed.atmosphere.active() || parsed.chromaDenoise != 0 ||
                (parsed.sharpening > 0.0f && parsed.sharpenV2.luminanceV2);
            masterCurveGpuSupported = !hasActiveHuePreservingCurves(parsed.curveAlgorithm, validated.masterCurve, validated.channelCurves, parsed.parametricCurve) && validated.masterCurve.gpuSupported();
            channelCurvesGpuSupported =
                validated.channelCurves[0].gpuSupported() &&
                validated.channelCurves[1].gpuSupported() &&
                validated.channelCurves[2].gpuSupported();
            localMasksCurveGpuSupported = parsed.localMasks.gpuSupported();
            lookPath = std::move(parsed.lookPath);
            lookStrength = parsed.lookStrength;
            stateInputPath = std::move(parsed.inputPath);
        }
    }
    analog = analogOptionsForRender(analog);

    if (isHdr || gpuConfig_.mode == GpuMode::Off) {
        return RenderStatus::Ok;
    }
#if !defined(SONY2FUJI_ENABLE_METAL) && !defined(SONY2FUJI_ENABLE_GLES) && !defined(SONY2FUJI_ENABLE_D3D11)
    return RenderStatus::Ok;
#else
    if (query.inputType != RenderInputType::Raw || aiEnabled()) {
        return RenderStatus::Ok;
    }
    const std::string& effectiveInputPath = !query.inputPath.empty() ? query.inputPath : stateInputPath;
    if (isNormalX3f(effectiveInputPath.c_str(), x3f)) {
        return RenderStatus::Ok;
    }
    const bool legacyWaveletCpuOnly =
        wavelet.active() && (pv == ProcessingVersion::Legacy || !waveletDenoiseAvailable());
    if (legacyWaveletCpuOnly || !masterCurveGpuSupported || !channelCurvesGpuSupported || !localMasksCurveGpuSupported) {
        return RenderStatus::Ok;
    }

    uint32_t checkW = query.inputWidth;
    uint32_t checkH = query.inputHeight;
    if ((checkW == 0 || checkH == 0) && !effectiveInputPath.empty()) {
        uint32_t probedW = 0;
        uint32_t probedH = 0;
        if (probeInputHeaderSize(
                effectiveInputPath.c_str(), sony2fuji::usesLegacySonyCrop(pv), x3f, probedW, probedH) ==
            ProbeSizeResult::Probed) {
            checkW = probedW;
            checkH = probedH;
        }
    }
    if (checkW > 0 && checkH > 0 && query.maxPixels > 0 &&
        static_cast<uint64_t>(checkW) * static_cast<uint64_t>(checkH) > static_cast<uint64_t>(query.maxPixels)) {
        return RenderStatus::Ok;
    }
    const uint32_t gpuCheckW = checkW > 0 ? checkW : 1u;
    const uint32_t gpuCheckH = checkH > 0 ? checkH : 1u;

    const float clampedStrength = clampFloat(lookStrength, 0.0f, 2.0f);
    const bool useLook = !analog.filmEnabled && !lookPath.empty() && clampedStrength > 0.0f;
    bool useDcp = false;
    if (useLook) {
        if (LUTParser::detectFormat(lookPath) == "rlook") {
            const auto dcp = DcpLook::loadCached(lookPath);
            if (!dcp) {
                return RenderStatus::Ok;
            }
            useDcp = true;
        } else {
            std::shared_ptr<LUT3D> lut;
            if (loadLUT(lookPath.c_str(), &lut) != RenderStatus::Ok || !lut || !lut->isPhotoLUT() || lut->requiresCPU()) {
                return RenderStatus::Ok;
            }
        }
    }
    (void)useDcp;

#if defined(SONY2FUJI_ENABLE_METAL)
    uint32_t requiredMetalLibs = 0;
    if (spatialActive) requiredMetalLibs |= kMetalLibSpatial;
    if (effects.active()) requiredMetalLibs |= kMetalLibEffects;
    if (filmOptics.active()) requiredMetalLibs |= kMetalLibFilmOptics;
    if (useDcp) requiredMetalLibs |= kMetalLibDcp;
    const PhotoGpuCapabilities caps = queryMetalPhotoCapabilities(gpuCheckW, gpuCheckH, requiredMetalLibs);
    if (!caps.compiled || !caps.ready || !caps.dimensionsSupported) {
        return RenderStatus::Ok;
    }
    if (spatialActive && !caps.supportsSpatial) {
        return RenderStatus::Ok;
    }
    if (effects.active() && !caps.supportsEffects) {
        return RenderStatus::Ok;
    }
    if (filmOptics.active() && !caps.supportsFilmOptics) {
        return RenderStatus::Ok;
    }
    if (analog.active()) {
        if (!analogSupportsMetalGpu()) {
            return RenderStatus::Ok;
        }
        const uint64_t analogBytes = static_cast<uint64_t>(gpuCheckW) * static_cast<uint64_t>(gpuCheckH) * sizeof(RGB);
        if (caps.analogMaxBufferBytes == 0 || analogBytes > static_cast<uint64_t>(caps.analogMaxBufferBytes)) {
            return RenderStatus::Ok;
        }
    }
    if (useDcp && !caps.supportsDcp) {
        return RenderStatus::Ok;
    }
    if (hasPreLookLinearStages && !caps.fitsResidentFullRes) {
        return RenderStatus::Ok;
    }
#elif defined(SONY2FUJI_ENABLE_GLES)
    if (analog.active()) {
        if (!analogSupportsGlesGpu()) {
            return RenderStatus::Ok;
        }
        constexpr uint64_t kAnalogGlesMaxRgbBytes = 192ull * 1024ull * 1024ull;
        const uint64_t analogBytes = static_cast<uint64_t>(gpuCheckW) * static_cast<uint64_t>(gpuCheckH) * sizeof(RGB);
        if (analogBytes > kAnalogGlesMaxRgbBytes) {
            return RenderStatus::Ok;
        }
        if (runtime_ && runtime_->glesRenderer) {
            const int maxTex = runtime_->glesRenderer->maxTextureDimension();
            if (maxTex > 0 && (gpuCheckW > static_cast<uint32_t>(maxTex) || gpuCheckH > static_cast<uint32_t>(maxTex))) {
                return RenderStatus::Ok;
            }
        }
    }
    if (gpuCheckW > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
        gpuCheckH > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
        static_cast<uint64_t>(gpuCheckW) * gpuCheckH > static_cast<uint32_t>(std::numeric_limits<int32_t>::max())) {
        return RenderStatus::Ok;
    }
    if (runtime_ && runtime_->glesRenderer && !runtime_->glesRenderer->isReadyForQuery()) {
        return RenderStatus::Ok;
    }
    if (hasPreLookLinearStages) {
        const bool fitsResident = (runtime_ && runtime_->glesRenderer)
            ? runtime_->glesRenderer->fitsResidentBudget(gpuCheckW, gpuCheckH)
            : GlesPhotoRenderer::fitsDefaultResidentBudget(gpuCheckW, gpuCheckH);
        if (!fitsResident) {
            return RenderStatus::Ok;
        }
    }
#elif defined(SONY2FUJI_ENABLE_D3D11)
    if (analog.active()) {
        if (!analogSupportsD3d11Gpu()) {
            return RenderStatus::Ok;
        }
        constexpr uint64_t kAnalogD3d11MaxRgbBytes = 512ull * 1024ull * 1024ull;
        constexpr uint32_t kAnalogD3d11MaxTexDim = 16384u;
        const uint64_t analogBytes = static_cast<uint64_t>(gpuCheckW) * static_cast<uint64_t>(gpuCheckH) * sizeof(RGB);
        if (gpuCheckW > kAnalogD3d11MaxTexDim || gpuCheckH > kAnalogD3d11MaxTexDim ||
            analogBytes > kAnalogD3d11MaxRgbBytes) {
            return RenderStatus::Ok;
        }
    }
    if (gpuCheckW > 65535u || gpuCheckH > 65535u || D3D11PhotoRenderer::disabledByEnvironment()) {
        return RenderStatus::Ok;
    }
    if (runtime_ && runtime_->d3dRenderer && !runtime_->d3dRenderer->isReadyForQuery()) {
        return RenderStatus::Ok;
    }
    if (hasPreLookLinearStages) {
        const GpuStageSet stages = photoGpuStages(stageParams, false);
        const bool canExecute = (runtime_ && runtime_->d3dRenderer)
            ? runtime_->d3dRenderer->supportsExecutionPlan(gpuCheckW, gpuCheckH, stages)
            : D3D11PhotoRenderer::supportsDefaultExecutionPlan(gpuCheckW, gpuCheckH, stages);
        if (!canExecute) {
            return RenderStatus::Ok;
        }
    }
#endif

    outSupported = true;
    return RenderStatus::Ok;
#endif
}

}
