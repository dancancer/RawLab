#include "pipeline/sdr/pipeline.h"
#include "base/demosaic_counter.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_state.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"
#include "platform/sdr_memory_admission.h"

#include "codecs/raster/image_header_probe.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/denoise.h"
#include "base/parsed_resource_cache.h"
#include "base/pinned_source_file.h"
#include "base/sha256.h"
#include "codecs/raw/raw_demosaic_quality.h"
#include "codecs/raw/x3f_processor.h"
#include "domain/recipe/capture_sharpening_recipe.h"
#include "sony2fuji/camera_input_profile.h"

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "backends/ai/ai_session.h"
#endif

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

namespace sony2fuji {
namespace {

constexpr uint64_t kMaxInputProfileBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t kMaxDngFileBytes = 512ull * 1024ull * 1024ull;

struct CachedDcpProfile {
    std::shared_ptr<const CameraInputProfile> profile;
};

struct CachedDngEmbeddedList {
    std::shared_ptr<const std::vector<CameraInputProfile>> profiles;
};

ParsedResourceCache<CachedDcpProfile, 8>& dcpInputProfileCache() {
    static ParsedResourceCache<CachedDcpProfile, 8> cache;
    return cache;
}

ParsedResourceCache<CachedDngEmbeddedList, 8>& dngEmbeddedProfileCache() {
    static ParsedResourceCache<CachedDngEmbeddedList, 8> cache;
    return cache;
}

std::string sha256HexFromArray(const std::array<uint8_t, 32>& digest) {
    return hash::detail::formatDigest(digest.data(), digest.size());
}

} // namespace

namespace detail {
RenderStatus resolvePipelineInputProfile(
    const CanonicalInputProfile& spec,
    const std::string& rawPath,
    std::shared_ptr<const CameraInputProfile>& outProfile,
    std::string& outError
) {
    outProfile.reset();
    outError.clear();
    if (!spec.active()) return RenderStatus::Ok;

    if (spec.source == CanonicalInputProfileSource::DcpFile) {
        if (spec.path.empty() || spec.sha256.size() != 64) {
            outError = "Camera input profile requires path and lowercase SHA-256";
            return RenderStatus::InvalidArgument;
        }
        std::error_code ec;
        const auto fsPath = std::filesystem::u8path(spec.path);
        if (!std::filesystem::exists(fsPath, ec) || ec) {
            dcpInputProfileCache().evict(spec.path);
            outError = "Camera input profile file not found: " + spec.path;
            return RenderStatus::IoError;
        }
        PinnedSourceFile pinned;
        const SourcePinStatus idSt = PinnedSourceFile::pinIdentity(fsPath, false, pinned, &outError);
        if (idSt != SourcePinStatus::Ok) {
            dcpInputProfileCache().evict(spec.path);
            return idSt == SourcePinStatus::TooLarge ? RenderStatus::InvalidArgument : RenderStatus::IoError;
        }
        const std::string cacheDigest = resourceFileStampKey(pinned.stamp()) + ":" + spec.sha256;
        if (const auto hit = dcpInputProfileCache().find(spec.path, cacheDigest)) {
            if (pinned.verifyUnchanged()) {
                outProfile = hit->profile;
                return RenderStatus::Ok;
            }
            dcpInputProfileCache().evict(spec.path);
        }
        PinnedSourceOptions pinOpts;
        pinOpts.maxBytes = kMaxInputProfileBytes;
        pinOpts.allowEmpty = false;
        pinOpts.checkCancellation = false;
        pinOpts.computeSha256 = true;
        std::vector<uint8_t> bytes;
        const SourcePinStatus readSt = PinnedSourceFile::pinAndRead(fsPath, pinOpts, pinned, bytes, &outError);
        if (readSt != SourcePinStatus::Ok) {
            dcpInputProfileCache().evict(spec.path);
            return readSt == SourcePinStatus::TooLarge ? RenderStatus::InvalidArgument : RenderStatus::IoError;
        }
        const std::string actualSha = sha256HexFromArray(pinned.sha256());
        if (actualSha != spec.sha256) {
            dcpInputProfileCache().evict(spec.path);
            outError = "Camera input profile SHA-256 mismatch (file replaced or modified)";
            return RenderStatus::InvalidArgument;
        }
        CameraInputProfileError err = CameraInputProfileError::None;
        auto parsed = parseCameraInputProfile(bytes.data(), bytes.size(), err);
        if (!parsed.has_value()) {
            dcpInputProfileCache().evict(spec.path);
            outError = "Invalid camera input profile (error=" + std::to_string(static_cast<uint32_t>(err)) + ")";
            return RenderStatus::InvalidArgument;
        }
        const std::string finalDigest = resourceFileStampKey(pinned.stamp()) + ":" + spec.sha256;
        auto shared = std::make_shared<const CameraInputProfile>(std::move(*parsed));
        dcpInputProfileCache().put(spec.path, finalDigest, CachedDcpProfile{shared});
        outProfile = std::move(shared);
        return RenderStatus::Ok;
    }

    if (spec.source == CanonicalInputProfileSource::DngEmbedded) {
        if (rawPath.empty()) {
            outError = "DNG embedded input profile requires a RAW source path";
            return RenderStatus::InvalidArgument;
        }
        const auto fsPath = std::filesystem::u8path(rawPath);
        PinnedSourceFile pinned;
        const SourcePinStatus idSt = PinnedSourceFile::pinIdentity(fsPath, false, pinned, &outError);
        if (idSt != SourcePinStatus::Ok) {
            dngEmbeddedProfileCache().evict(rawPath);
            return RenderStatus::IoError;
        }
        const std::string stampKey = resourceFileStampKey(pinned.stamp());
        std::shared_ptr<const std::vector<CameraInputProfile>> list;
        if (const auto hit = dngEmbeddedProfileCache().find(rawPath, stampKey)) {
            if (pinned.verifyUnchanged()) {
                list = hit->profiles;
            } else {
                dngEmbeddedProfileCache().evict(rawPath);
            }
        }
        if (!list) {
            PinnedSourceOptions pinOpts;
            pinOpts.maxBytes = kMaxDngFileBytes;
            pinOpts.allowEmpty = false;
            pinOpts.checkCancellation = false;
            pinOpts.computeSha256 = false;
            std::vector<uint8_t> bytes;
            const SourcePinStatus readSt = PinnedSourceFile::pinAndRead(fsPath, pinOpts, pinned, bytes, &outError);
            if (readSt != SourcePinStatus::Ok) {
                dngEmbeddedProfileCache().evict(rawPath);
                return readSt == SourcePinStatus::TooLarge ? RenderStatus::InvalidArgument : RenderStatus::IoError;
            }
            auto parsedList = std::make_shared<const std::vector<CameraInputProfile>>(
                readDngEmbeddedProfiles(bytes.data(), bytes.size()));
            dngEmbeddedProfileCache().put(rawPath, resourceFileStampKey(pinned.stamp()),
                                          CachedDngEmbeddedList{parsedList});
            list = std::move(parsedList);
        }
        if (spec.dngProfileIndex >= list->size()) {
            outError = "Requested DNG embedded profile index is out of range";
            return RenderStatus::InvalidArgument;
        }
        const auto& chosen = (*list)[spec.dngProfileIndex];
        if (!spec.sha256.empty() && sha256HexFromArray(chosen.sha256) != spec.sha256) {
            outError = "DNG embedded profile SHA-256 mismatch";
            return RenderStatus::InvalidArgument;
        }
        outProfile = std::shared_ptr<const CameraInputProfile>(list, &chosen);
        return RenderStatus::Ok;
    }

    outError = "Unsupported camera input profile source";
    return RenderStatus::InvalidArgument;
}
} // namespace detail

namespace {

std::string inputProfileCacheSuffix(const CanonicalInputProfile& spec) {
    if (!spec.active()) return {};
    std::string key = ":ip:" + std::to_string(static_cast<int>(spec.source)) + ":";
    if (spec.source == CanonicalInputProfileSource::DcpFile) {
        key += spec.sha256 + ":" + spec.path;
    } else {
        key += std::to_string(spec.dngProfileIndex) + ":" + spec.sha256;
    }
    key += ":" + std::to_string(spec.hueSatMap ? 1 : 0) +
           ":" + std::to_string(spec.lookTable ? 1 : 0) +
           ":" + std::to_string(spec.toneCurve ? 1 : 0);
    return key;
}

bool shouldKeepFullResForCaptureSharpening(
    bool captureSharpeningActive,
    const CaptureSharpeningConfig& config,
    const PipelineRawCache& rawCache,
    const std::string& fileKey
) noexcept {
    if (captureSharpeningActive && !config.isLegacyV4Default()) {
        return true;
    }
    return rawCache.rawProcessor &&
           rawCache.processorKey == fileKey &&
           rawCache.rawProcessor->hasWarmCaptureSharpeningCache();
}

ErrorCode runRawProcessWithScopes(
    RAWProcessor& processor,
    RAWProcessOptions& options,
    GpuMode gpuMode,
    PipelineRuntimeState* runtime,
    PipelineRawCache& rawCache,
    ImageData& decoded
) {
    if (gpuMode != GpuMode::Off) {
        options.captureSharpeningGpuFn = &gpuCaptureSharpening;
        options.captureSharpeningForceGpu = (gpuMode == GpuMode::Force);
    }
    std::unique_ptr<ScopedFilterContext> localFilterScope;
    if (gpuMode != GpuMode::Off && !ScopedFilterContext::current() && runtime) {
        if (!runtime->filterContext) {
            runtime->filterContext = std::make_unique<FilterExecutionContext>();
        }
        localFilterScope = std::make_unique<ScopedFilterContext>(runtime->filterContext.get());
    }
    PreviewExposureCacheScope previewCacheScope(&rawCache.previewExposureCache);
    DemosaicCounterScope demosaicCounterScope(&rawCache.demosaicCount);
    return processor.process(options, decoded);
}

void captureRawLoadError(const std::string& path, bool normalX3f, const std::string& detail, PipelineFieldCaches& caches) {
    if (!detail.empty()) { caches.processingErrorDetail = detail; if (normalX3f || hasX3fSignature(path) || hasX3fExtension(path)) caches.x3fError = detail; }
}

ErrorCode estimateRawPreviewAnchor(
    RAWProcessor& processor, const RAWProcessOptions& wbOptions, bool actualHalfDecode,
    int rawNoiseReduction, const PipelineEditState& state, PipelineRawCache& rawCache, float& outBaselineEv
) {
    auto anchorOptions = wbOptions;
    anchorOptions.useCameraWhiteBalance = true;
    anchorOptions.useAutoWhiteBalance = false;
    anchorOptions.useCustomWhiteBalance = false;
    anchorOptions.useTemperatureWhiteBalance = false;
    anchorOptions.halfSize = actualHalfDecode;
    anchorOptions.rawNoiseReduction = rawNoiseReduction;
    anchorOptions.outputLinear = true;
    anchorOptions.outputAdobe = true;
    anchorOptions.lensDatabase = state.lensDatabase;
    anchorOptions.lensCorrection = state.lensCorrection;
    anchorOptions.matchEmbeddedPreviewExposure = true;
    anchorOptions.applyBaselineExposure = true;
    try {
        PreviewExposureCacheScope previewCacheScope(&rawCache.previewExposureCache);
        DemosaicCounterScope demosaicCounterScope(&rawCache.demosaicCount);
        return processor.estimatePreviewExposure(anchorOptions, outBaselineEv);
    } catch (...) {
        rawCache.rawProcessor.reset();
        rawCache.processorKey.clear();
        throw;
    }
}

}

uint64_t Pipeline::rawDecodeCount() const noexcept {
    return rawCache_->rawDecodeCount;
}

uint64_t Pipeline::demosaicCount() const noexcept {
    return rawCache_->demosaicCount;
}

bool Pipeline::hasWarmCaptureSharpeningCache() const noexcept {
    return rawCache_ && rawCache_->rawProcessor && rawCache_->rawProcessor->hasWarmCaptureSharpeningCache();
}

uint64_t Pipeline::previewAnchorEstimateCount() const noexcept {
    return rawCache_->previewAnchorEstimateCount;
}

void Pipeline::didDecodeRaw() noexcept {
    ++rawCache_->rawDecodeCount;
}

PreviewExposureDiagnostics Pipeline::previewExposureDiagnostics() const {
    return rawCache_->previewExposureCache.diagnostics();
}

RenderStatus Pipeline::getRawNoiseReductionSupport(int32_t& supported) const {
    if (rawCache_->rawKey.empty()) return RenderStatus::InvalidArgument;
    supported = rawCache_->rawNoiseReductionSupported ? 1 : 0;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::getRawSourceInfo(RawCfaKind& cfaKind, uint32_t& capabilities) const {
    cfaKind = RawCfaKind::Unknown;
    capabilities = 0;
    if (!fieldCaches_->lastRenderRendered) return RenderStatus::InvalidArgument;
    if (!fieldCaches_->lastRenderWasRaw) return RenderStatus::Unsupported;
    if (rawCache_->rawKey.empty()) return RenderStatus::InvalidArgument;
    cfaKind = rawCache_->rawCfaKind;
    if (rawCache_->rawNoiseReductionSupported) capabilities |= (1u << 0);
    if (rawCache_->rawCaptureSharpeningSupported) capabilities |= (1u << 1);
    if (rawCache_->rawDualDemosaicSupported) capabilities |= (1u << 2);
    return RenderStatus::Ok;
}

RenderStatus Pipeline::getCaptureSharpeningReport(RAWCaptureSharpeningReport& outReport) const {
    outReport = {};
    if (rawCache_->hasHdrCaptureSharpeningReport) {
        outReport = rawCache_->hdrCaptureSharpeningReport;
        return RenderStatus::Ok;
    }
    if (!fieldCaches_->lastRenderRendered) return RenderStatus::InvalidArgument;
    if (!fieldCaches_->lastRenderWasRaw) return RenderStatus::Unsupported;
    if (rawCache_->rawKey.empty() || !rawCache_->hasCaptureSharpeningReport) return RenderStatus::InvalidArgument;
    outReport = rawCache_->lastCaptureSharpeningReport;
    return RenderStatus::Ok;
}

void Pipeline::setHdrCaptureSharpeningReport(const RAWCaptureSharpeningReport* report) noexcept {
    if (!rawCache_) return;
    if (report) {
        rawCache_->hdrCaptureSharpeningReport = *report;
        rawCache_->hasHdrCaptureSharpeningReport = true;
    } else {
        rawCache_->hdrCaptureSharpeningReport = {};
        rawCache_->hasHdrCaptureSharpeningReport = false;
        rawCache_->lastCaptureSharpeningReport = {};
        rawCache_->hasCaptureSharpeningReport = false;
    }
}

RenderStatus Pipeline::getRawExposure(float& baselineEv, float& metadataEv) const {
    if (rawCache_->rawKey.empty()) return RenderStatus::InvalidArgument;
    baselineEv = rawCache_->baselineEv;
    metadataEv = rawCache_->metadataEv;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::getRawWhiteBalance(float& temperature, float& tint) const {
    if (rawCache_->rawKey.empty()) return RenderStatus::InvalidArgument;
    if (!rawCache_->calibratedWb) return RenderStatus::Unsupported;
    temperature = rawCache_->asShotTemperature;
    tint = rawCache_->asShotTint;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::getEffectiveRawWhiteBalance(float& temperature, float& tint) const {
    if (!fieldCaches_->lastRenderRendered) return RenderStatus::InvalidArgument;
    if (!fieldCaches_->lastRenderWasRaw) return RenderStatus::Unsupported;
    if (fieldCaches_->lastRenderWasNormalX3f) {
        temperature = 6500.0f;
        tint = 0.0f;
        return RenderStatus::Ok;
    }
    float rawTemp = 0.0f;
    float rawTint = 0.0f;
    const auto status = getRawWhiteBalance(rawTemp, rawTint);
    if (status != RenderStatus::Ok) return status;
    if (!std::isfinite(rawTemp) || !std::isfinite(rawTint)) return RenderStatus::Unsupported;
    temperature = std::round(rawTemp);
    tint = std::round(rawTint);
    return RenderStatus::Ok;
}

RAWProcessOptions Pipeline::rawWhiteBalanceOptions(const RenderParams& params) const {
    RAWProcessOptions options;
    options.processingVersion = static_cast<int>(state_->processingVersion);
    options.legacySonyCrop = sony2fuji::usesLegacySonyCrop(state_->processingVersion);
    options.bayerDemosaic = bayerDemosaicFor(state_->processingVersion); options.xTransDemosaic = xTransDemosaicFor(state_->processingVersion);
    options.useCameraWhiteBalance = params.wbMode == RenderWhiteBalanceMode::Camera;
    options.useAutoWhiteBalance = params.wbMode == RenderWhiteBalanceMode::Auto;
    options.useCustomWhiteBalance = params.wbMode == RenderWhiteBalanceMode::Custom;
    options.useTemperatureWhiteBalance = params.wbMode == RenderWhiteBalanceMode::Temperature;
    options.temperature = params.temperature;
    options.tint = params.tint;
    std::copy(params.wbMul.begin(), params.wbMul.end(), options.customWhiteBalance);
    options.lensDatabase = state_->lensDatabase;
    options.lensCorrection = state_->lensCorrection;
    options.x3fMode = state_->x3fMode;
    options.captureSharpening = captureSharpeningActive();
    options.captureSharpeningConfig = state_->captureSharpening;
    if (state_->inputProfile.active()) {
        options.inputProfileOptions.hueSatMap = state_->inputProfile.hueSatMap;
        options.inputProfileOptions.lookTable = state_->inputProfile.lookTable;
        options.inputProfileOptions.toneCurve = state_->inputProfile.toneCurve;
    }
    if (options.x3fMode == X3fMode::Normal && !params.inputPath.empty() &&
        hasX3fSignature(params.inputPath)) {
        options.useCameraWhiteBalance = true;
        options.useCustomWhiteBalance = false;
        options.useTemperatureWhiteBalance = false;
    }
    options.matchPreviewAfterDisplay = state_->rawExposureMode == RawExposureMode::PreviewDisplay;
    return options;
}

bool Pipeline::buildRawCacheWbKeys(
    const RenderParams& params,
    std::string& outBaseSourceKey,
    std::string& outFileKey,
    std::string& outWbBaseKey,
    std::string& outPreviewExposureKey, bool allowAI
) {
    const bool legacySonyCrop = sony2fuji::usesLegacySonyCrop(state_->processingVersion);
    if (!buildRawSourceIdentityKey(params.inputPath.c_str(), legacySonyCrop, outBaseSourceKey)) {
        return false;
    }
    outFileKey = outBaseSourceKey;
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (allowAI && aiEnabled()) outFileKey += ":ai-source:" + ai::sourceIdentityKey(params.inputPath.c_str());
#endif
    const std::string processingKey = ":processing:" + std::to_string(static_cast<int>(state_->processingVersion)) +
        ":x3f-v4:" + std::to_string(static_cast<int>(state_->x3fMode));
    std::string lensKey;
    if (state_->lensCorrection.active()) {
        ensureLensDatabase();
        lensKey = ":lens:" + std::to_string(state_->lensDatabaseRevision) + ":" +
            std::to_string(state_->lensCorrection.distortion) + ":" + std::to_string(state_->lensCorrection.tca) + ":" +
            std::to_string(state_->lensCorrection.autoCrop) + ":" + std::to_string(state_->lensCorrection.vignetting) + ":" +
            state_->lensCorrection.profileID;
    }
    const int rawNoiseReduction = (allowAI && aiEnabled()) ? 0 : state_->rawNoiseReduction;
    const std::string inputProfileKey = inputProfileCacheSuffix(state_->inputProfile);
    outPreviewExposureKey = outFileKey + processingKey + ":nr:" + std::to_string(rawNoiseReduction) + lensKey + inputProfileKey +
        (state_->rawExposureMode == RawExposureMode::PreviewDisplay ? ":display" : "");
    const bool captureSharpening = captureSharpeningActive(allowAI);
    outWbBaseKey = outFileKey + processingKey + ":" + std::to_string(static_cast<int>(state_->rawExposureMode)) +
        ":" + std::to_string(rawNoiseReduction) + lensKey + inputProfileKey +
        captureSharpeningCacheSuffix(captureSharpening, state_->captureSharpening);
    return true;
}

void Pipeline::invalidateRawDerivedCaches() {
    clearViewportRawCache();
    rawCache_->maskOverlayReduced = {};
    if (fieldCaches_) {
        fieldCaches_->spotHealCache.reset();
        fieldCaches_->localMaskCache.reset(); fieldCaches_->waveletCache.clearRoi();
        fieldCaches_->lastSourceIdentityKey = 0;
    }
    if (viewportCache_) {
        viewportCache_->clearRoiCaches();
    }
    if (runtime_) {
        runtime_->releaseGpuSourceCaches();
        runtime_->releaseGpuWorkspaces();
    }
}

RenderStatus Pipeline::loadRawImage(
    const RenderParams& params,
    ImageData& image,
    ColorSpace* space,
    bool* isLinear,
    bool copyImage,
    bool applyAI,
    bool forceFullResolution,
    bool allowViewportHalfSize,
    bool allowColdInteractiveHalf
) {
    const bool legacySonyCrop = sony2fuji::usesLegacySonyCrop(state_->processingVersion);
    std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
    if (!buildRawCacheWbKeys(params, baseSourceKey, fileKey, wbBaseKey, previewExposureKey, applyAI)) return RenderStatus::IoError;
    const bool useAI = applyAI && aiEnabled();
    const int rawNoiseReduction = useAI ? 0 : state_->rawNoiseReduction;
    auto wbOptions = rawWhiteBalanceOptions(params); wbOptions.captureSharpening = captureSharpeningActive(applyAI);
    std::string aiKey;
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    std::string aiSourceIdentity;
    if (useAI) {
        runtime_->ai->setMode(state_->aiDenoiseMode == 1 ? ai::Mode::Quality : ai::Mode::Fast);
        aiSourceIdentity = ai::sourceIdentityKey(params.inputPath.c_str());
        aiKey = ":ai:" + runtime_->ai->renderKey(params.inputPath.c_str(), wbOptions, aiSourceIdentity);
    }
#endif
    const bool normalX3f = isNormalX3f(params.inputPath.c_str(), state_->x3fMode);
    if (normalX3f && useAI) {
        fieldCaches_->x3fError = "AI RAW replacement is not supported for normal X3F rendering";
        return RenderStatus::Unsupported;
    }
    std::shared_ptr<const CameraInputProfile> resolvedInputProfile;
    if (state_->inputProfile.active()) {
        if (!usesFrontEndV4(state_->processingVersion)) {
            fieldCaches_->x3fError = fieldCaches_->processingErrorDetail = "Camera input profile requires processing version >= 4";
            return RenderStatus::InvalidArgument;
        }
        if (normalX3f) {
            fieldCaches_->x3fError = fieldCaches_->processingErrorDetail = "Camera input profile is not supported for normal X3F rendering";
            return RenderStatus::Unsupported;
        }
        std::string profileErr;
        const RenderStatus profStatus = detail::resolvePipelineInputProfile(
            state_->inputProfile, params.inputPath, resolvedInputProfile, profileErr);
        if (profStatus != RenderStatus::Ok) {
            fieldCaches_->processingErrorDetail = profileErr; fieldCaches_->x3fError = std::move(profileErr);
            return profStatus;
        }
        wbOptions.inputProfile = resolvedInputProfile.get();
    }
    const bool allowHalfSize = !forceFullResolution && !normalX3f && !useAI &&
        (viewportCache_->interactivePreview || allowViewportHalfSize) &&
        state_->rawNoiseReduction == 0 && state_->chromaDenoise == 0 &&
        (allowViewportHalfSize || allowColdInteractiveHalf || !state_->photoEffects.active()) && params.intent == RenderIntent::Preview &&
        (params.outputTarget == RenderOutputTarget::Buffer || params.outputTarget == RenderOutputTarget::GpuSurface) &&
        (allowColdInteractiveHalf || !(matchesEmbeddedPreview(state_->rawExposureMode) && params.wbMode == RenderWhiteBalanceMode::Camera));
    std::string key = wbBaseKey + ":" + std::to_string(static_cast<int>(params.wbMode));
    for (float multiplier : params.wbMul) key += ":" + std::to_string(multiplier);
    key += aiKey;
    if (useAI) {
        const float blend = std::clamp(state_->aiDenoiseBlend, 0.0f, 1.0f) + 0.0f;
        key += ":ai-blend:" + std::to_string(blend) + ":ai-mode:" + std::to_string(state_->aiDenoiseMode);
    }
    if (params.wbMode == RenderWhiteBalanceMode::Temperature)
        key += ":" + std::to_string(params.temperature) + ":" + std::to_string(params.tint);
    const std::string exactKey = key + ":exact";
    const bool keepFullResCs = !allowColdInteractiveHalf && !allowViewportHalfSize &&
        shouldKeepFullResForCaptureSharpening(
            captureSharpeningActive(applyAI), state_->captureSharpening, *rawCache_, fileKey);
    const bool halfSize = allowHalfSize && !keepFullResCs &&
        (rawCache_->rawCache.empty() || rawCache_->rawKey != exactKey);
    const bool actualHalfDecode = halfSize && !allowViewportHalfSize;
    previewExposureKey += actualHalfDecode ? ":half" : ":full";
    key += halfSize ? (allowViewportHalfSize ? ":viewport-fast" : ":interactive") : ":exact";
    if (rawCache_->rawKey != key || rawCache_->rawCache.empty()) {
        // When re-decoding the same photo/config for a different WB or resolution, keep the
        // previous decoded cache intact until decode succeeds so cancelling an interrupted exact
        // decode preserves the warm cache for immediate interactive dragging.
        const bool preserveExistingOnAbort = !rawCache_->rawCache.empty() &&
            !rawCache_->rawCacheWbBaseKey.empty() &&
            rawCache_->rawCacheWbBaseKey == wbBaseKey;
        if (!preserveExistingOnAbort) {
            rawCache_->resetDecodedRawCache();
            invalidateRawDerivedCaches();
        }
        if (!rawCache_->rawProcessor || rawCache_->processorKey != fileKey) {
            rawCache_->rawProcessor.reset();
            rawCache_->processorKey.clear();
            auto processor = std::make_unique<RAWProcessor>(legacySonyCrop);
            const auto loaded = processor->loadFile(params.inputPath, state_->x3fMode);
            if (loaded != ErrorCode::Success) { captureRawLoadError(params.inputPath, normalX3f, processor->getLastError(), *fieldCaches_); return mapErrorCode(loaded); }
            rawCache_->rawProcessor = std::move(processor); rawCache_->processorKey = fileKey;
        }
        auto& processor = *rawCache_->rawProcessor;
        if (resolvedInputProfile) {
            CameraInputProfileError compatReason = CameraInputProfileError::None;
            if (!processor.supportsCameraInputProfile(*resolvedInputProfile, &compatReason)) {
                fieldCaches_->x3fError = fieldCaches_->processingErrorDetail = "Camera input profile incompatible with RAW source (reason=" +
                    std::to_string(static_cast<uint32_t>(compatReason)) + ")";
                return RenderStatus::Unsupported;
            }
        }
        const bool anchoredPreview = !normalX3f && matchesEmbeddedPreview(state_->rawExposureMode) &&
            (params.wbMode == RenderWhiteBalanceMode::Temperature || useAI);
        bool computedAnchor = false;
        float pendingAnchorEv = rawCache_->previewCameraEv;
        if (anchoredPreview && rawCache_->previewExposureKey != previewExposureKey) {
            float anchorBaselineEv = 0.0f;
            const ErrorCode anchorResult = estimateRawPreviewAnchor(
                processor, wbOptions, actualHalfDecode, rawNoiseReduction, *state_, *rawCache_, anchorBaselineEv);
            if (anchorResult != ErrorCode::Success) {
                captureRawLoadError(params.inputPath, normalX3f, processor.getLastError(), *fieldCaches_);
                rawCache_->rawProcessor.reset(); rawCache_->processorKey.clear();
                return mapErrorCode(anchorResult);
            }
            computedAnchor = true;
            pendingAnchorEv = anchorBaselineEv;
            ++rawCache_->previewAnchorEstimateCount;
        }
        auto options = wbOptions;
        options.halfSize = halfSize;
        options.rawNoiseReduction = rawNoiseReduction;
        options.outputLinear = true;
        options.outputAdobe = true;
        options.lensDatabase = state_->lensDatabase;
        options.lensCorrection = state_->lensCorrection;
        options.matchEmbeddedPreviewExposure = matchesEmbeddedPreview(state_->rawExposureMode) && !anchoredPreview;
        options.applyBaselineExposure = state_->rawExposureMode != RawExposureMode::Sensor && !anchoredPreview;
        if (anchoredPreview) options.exposure = pendingAnchorEv;
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
        std::optional<ai::PreparedDenoise> prepared;
        if (useAI) {
            RAWBayerSource metadata;
            const bool hasCfa = processor.getCfaMetadata(metadata);
            prepared = runtime_->ai->takeResult(params.inputPath.c_str(), wbOptions, hasCfa ? &metadata : nullptr, aiSourceIdentity);
            if (!prepared->isSceneRGB()) {
                prepared->bayer.blend = std::clamp(state_->aiDenoiseBlend, 0.0f, 1.0f);
                options.bayerOverride = &prepared->bayer;
            }
        }
#endif
        ImageData decoded;
        ErrorCode result;
        bool usedFastViewportAhd = false;
        {
            detail::ViewportFastDemosaicScope fastDemosaicScope(allowViewportHalfSize && halfSize);
            try {
                result = runRawProcessWithScopes(processor, options, gpuConfig_.mode, runtime_.get(), *rawCache_, decoded);
                usedFastViewportAhd = fastDemosaicScope.appliedFastAhd();
            } catch (const ProcessingCancelled&) {
                if (fastDemosaicScope.dcrawWasInterrupted()) {
                    rawCache_->rawProcessor.reset();
                    rawCache_->processorKey.clear();
                }
                throw;
            } catch (...) {
                rawCache_->rawProcessor.reset();
                rawCache_->processorKey.clear();
                throw;
            }
        }
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
        if (prepared && !prepared->isSceneRGB()) {
            options.bayerOverride = nullptr;
            prepared.reset();
        }
#endif
        if (result != ErrorCode::Success) {
            captureRawLoadError(params.inputPath, normalX3f, processor.getLastError(), *fieldCaches_);
            rawCache_->rawProcessor.reset(); rawCache_->processorKey.clear();
            return mapErrorCode(result);
        }
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
        if (prepared && prepared->isSceneRGB()) {
            ai::applySceneRGBCorrection(decoded, prepared->scene, ColorSpace::AdobeRGB,
                std::exp2(processor.getBaselineExposureEV() + options.exposure) * options.brightness,
                std::clamp(state_->aiDenoiseBlend, 0.0f, 1.0f));
            prepared.reset();
        }
#endif
        if (preserveExistingOnAbort) invalidateRawDerivedCaches();
        rawCache_->rawNativeSize = actualHalfDecode ? processor.getNativeOutputSize() : std::pair{decoded.width, decoded.height};
        if (rawCache_->rawNativeSize.first > 0 && rawCache_->rawNativeSize.second > 0) {
            rawCache_->rememberNativeSize(baseSourceKey, state_->x3fMode,
                rawCache_->rawNativeSize.first, rawCache_->rawNativeSize.second);
        }
        try {
            admitSdrMemory(sdrFrameBytes(
                static_cast<uint64_t>(decoded.width),
                static_cast<uint64_t>(decoded.height),
                sizeof(RGB)));
        } catch (const hdr::Error&) {
            rawCache_->resetDecodedRawCache();
            return RenderStatus::OutOfMemory;
        }
        if (!rawCache_->rawCache.assignCopy(decoded)) {
            rawCache_->resetDecodedRawCache();
            return RenderStatus::OutOfMemory;
        }
        decoded = {};
        if (computedAnchor) {
            rawCache_->previewExposureKey = previewExposureKey;
            rawCache_->previewCameraEv = pendingAnchorEv;
        }
        ++rawCache_->rawDecodeCount;
        rawCache_->rawDisplayReferred = processor.isDisplayReferred();
        rawCache_->x3fNotice = processor.getLastError();
        fieldCaches_->rawLensReport = processor.getLensCorrectionReport();
        if (runtime_) runtime_->rawRevision = ++runtime_->gpuRevision;
        rawCache_->rawKey = (allowViewportHalfSize && halfSize && !usedFastViewportAhd) ? exactKey : key;
        rawCache_->rawNoiseReductionSupported = processor.supportsNoiseReduction();
        rawCache_->rawCfaKind = processor.getCfaKind();
        rawCache_->rawCaptureSharpeningSupported = processor.supportsCaptureSharpeningSource();
        rawCache_->rawDualDemosaicSupported = processor.supportsDualDemosaicSource();
        rawCache_->lastCaptureSharpeningReport = processor.getCaptureSharpeningReport();
        rawCache_->hasCaptureSharpeningReport = true;
        rawCache_->hasHdrCaptureSharpeningReport = false;
        rawCache_->baselineEv = anchoredPreview ? rawCache_->previewCameraEv : processor.getBaselineExposureEV();
        rawCache_->metadataEv = processor.getMetadataExposureEV();
        rawCache_->rawFocal35mm = processor.getFocalLength35mm();
        rawCache_->calibratedWb = processor.getAsShotWhiteBalance(rawCache_->asShotTemperature, rawCache_->asShotTint);
        if (resolvedInputProfile) {
            float asShotMul[3]{1.0f, 1.0f, 1.0f};
            if (processor.getAsShotWhiteBalanceMultipliers(asShotMul) &&
                asShotMul[0] > 0.0f && asShotMul[1] > 0.0f && asShotMul[2] > 0.0f) {
                const std::array<double, 3> neutral{
                    static_cast<double>(asShotMul[1]) / static_cast<double>(asShotMul[0]),
                    1.0,
                    static_cast<double>(asShotMul[1]) / static_cast<double>(asShotMul[2])};
                double t = 0.0, ti = 0.0;
                if (solveInputProfileTemperatureTint(*resolvedInputProfile, neutral, t, ti)) {
                    rawCache_->asShotTemperature = static_cast<float>(t);
                    rawCache_->asShotTint = static_cast<float>(ti);
                    rawCache_->calibratedWb = true;
                }
            }
        }
        rawCache_->hasCachedRawWb = false;
        double wbFirst[3][3]{}, wbSecond[3][3]{};
        double wbFirstTemp = 0.0, wbSecondTemp = 0.0;
        float rgbCam[3][3]{};
        float wbUsed[3]{1.0f, 1.0f, 1.0f};
        if (rawCache_->calibratedWb && !normalX3f && !resolvedInputProfile &&
            processor.getWhiteBalanceCalibration(wbFirst, wbSecond, wbFirstTemp, wbSecondTemp) &&
            processor.getLastRgbCam(rgbCam) &&
            processor.getLastWbUsed(wbUsed)) {
            std::array<std::array<double, 3>, 3> firstMat{}, secondMat{};
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) {
                    firstMat[r][c] = wbFirst[r][c];
                    secondMat[r][c] = wbSecond[r][c];
                    rawCache_->cachedRgbCam[r][c] = rgbCam[r][c];
                }
                rawCache_->cachedWbUsed[r] = wbUsed[r];
            }
            rawCache_->cachedRawWb = CameraWhiteBalance(firstMat, secondMat, wbFirstTemp, wbSecondTemp);
            rawCache_->cachedBaselineEv = rawCache_->baselineEv;
            rawCache_->hasCachedRawWb = rawCache_->cachedRawWb.available();
        }
        if (!normalX3f) {
            std::string wbFileKey;
            if (buildFileIdentityKey(params.inputPath.c_str(), wbFileKey)) {
                if (!fieldCaches_->rawLensReport.metadata.embeddedGeometry) {
                    std::lock_guard<std::mutex> stateLock(stateMutex_);
                    rawCache_->lensMetadataKey = wbFileKey;
                    rawCache_->cachedLensMetadata = fieldCaches_->rawLensReport.metadata;
                }
                if (!resolvedInputProfile) {
                    rawCache_->recipeWbCache.valid = true;
                    rawCache_->recipeWbCache.fileKey = std::move(wbFileKey);
                    rawCache_->recipeWbCache.processingVersion = state_->processingVersion;
                    rawCache_->recipeWbCache.x3fMode = state_->x3fMode;
                    rawCache_->recipeWbCache.exposureMode = state_->rawExposureMode;
                    rawCache_->recipeWbCache.calibrated = rawCache_->calibratedWb;
                    rawCache_->recipeWbCache.monochrome = processor.isMonochrome();
                    rawCache_->recipeWbCache.temperature = rawCache_->calibratedWb ? std::round(rawCache_->asShotTemperature) : 0.0f;
                    rawCache_->recipeWbCache.tint = rawCache_->calibratedWb ? std::round(rawCache_->asShotTint) : 0.0f;
                }
            }
        }
        rawCache_->rawCacheWbBaseKey = wbBaseKey;
        rawCache_->rawCacheWbValid = !normalX3f && !useAI && !resolvedInputProfile && !rawCache_->rawDisplayReferred &&
            processor.getLastAppliedWhiteBalanceMultipliers(rawCache_->rawCacheAppliedWbMul.data()) &&
            processor.getCameraToSrgbMatrix(rawCache_->rawCacheCamToSrgb) &&
            processor.getAsShotWhiteBalanceMultipliers(rawCache_->rawCacheAsShotWbMul.data());
        rawCache_->rawCacheAnchoredPreview = matchesEmbeddedPreview(state_->rawExposureMode) &&
            (anchoredPreview || params.wbMode == RenderWhiteBalanceMode::Camera);
        if (matchesEmbeddedPreview(state_->rawExposureMode) && params.wbMode == RenderWhiteBalanceMode::Camera) {
            rawCache_->previewExposureKey = previewExposureKey;
            rawCache_->previewCameraEv = rawCache_->baselineEv;
        }
    }
    constexpr size_t kMosaicRetainBudget =
#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__ANDROID__)
        64u * 1024u * 1024u;
#else
        WaveletRenderCache::defaultPreviewBudget;
#endif
    const bool keepMosaic = params.intent == RenderIntent::Preview &&
        (params.outputTarget == RenderOutputTarget::Buffer ||
         params.outputTarget == RenderOutputTarget::GpuSurface) &&
        rawCache_->rawCache.size() * sizeof(uint16_t) <= kMosaicRetainBudget;
    if (!keepMosaic && rawCache_->rawCache.byteSize() > WaveletRenderCache::defaultPreviewBudget) {
        if (rawCache_->hasCachedRawWb) {
            rawCache_->resetProcessorOnly();
        } else {
            rawCache_->resetProcessorAndWbValidity();
        }
    }
    fieldCaches_->lensReport = fieldCaches_->rawLensReport;
    if (copyImage) image = rawCache_->rawCache.toImageData();
    else {
        image.width = rawCache_->rawCache.width;
        image.height = rawCache_->rawCache.height;
    }
    *space = ColorSpace::AdobeRGB;
    *isLinear = true;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::loadRawForWbProbe(const RenderParams& params) {
    ImageData unused;
    ColorSpace space = ColorSpace::AdobeRGB;
    bool isLinear = true;
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (aiEnabled()) {
        try {
            return loadRawImage(params, unused, &space, &isLinear, false, true);
        } catch (const ai::NotReady&) {
        }
    }
#endif
    return loadRawImage(params, unused, &space, &isLinear, false, false);
}

}
