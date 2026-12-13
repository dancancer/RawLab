#include "core/pipeline.h"
#include "core/pipeline_field_caches.h"
#include "core/pipeline_raw_cache.h"
#include "core/pipeline_runtime.h"
#include "core/pipeline_state.h"
#include "core/pipeline_viewport_cache.h"

#include "core/image_header_probe.h"
#include "core/x3f_processor.h"

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "ai/ai_session.h"
#endif

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include <algorithm>
#include <cmath>

namespace sony2fuji {

uint64_t Pipeline::rawDecodeCount() const noexcept {
    return rawCache_->rawDecodeCount;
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
    options.legacySonyCrop = sony2fuji::usesLegacySonyCrop(state_->processingVersion);
    options.bayerDemosaic = bayerDemosaicFor(state_->processingVersion);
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
    if (options.x3fMode == X3fMode::Normal && !params.inputPath.empty() &&
        hasX3fSignature(params.inputPath)) {
        // 正常 X3F 的保存 WB 已显影；用户调整在 display-linear RGB 上相对应用。
        options.useCameraWhiteBalance = true;
        options.useCustomWhiteBalance = false;
        options.useTemperatureWhiteBalance = false;
    }
    return options;
}

bool Pipeline::buildRawCacheWbKeys(
    const RenderParams& params,
    std::string& outBaseSourceKey,
    std::string& outFileKey,
    std::string& outWbBaseKey,
    std::string& outPreviewExposureKey
) {
    const bool legacySonyCrop = sony2fuji::usesLegacySonyCrop(state_->processingVersion);
    if (!buildRawSourceIdentityKey(params.inputPath.c_str(), legacySonyCrop, outBaseSourceKey)) {
        return false;
    }
    outFileKey = outBaseSourceKey;
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
    if (aiEnabled()) outFileKey += ":ai-source:" + ai::sourceIdentityKey(params.inputPath.c_str());
#endif
    const std::string processingKey = ":processing:" + std::to_string(static_cast<int>(state_->processingVersion)) +
        ":x3f-v2:" + std::to_string(static_cast<int>(state_->x3fMode));
    std::string lensKey;
    if (state_->lensCorrection.active()) {
        ensureLensDatabase();
        lensKey = ":lens:" + std::to_string(state_->lensDatabaseRevision) + ":" +
            std::to_string(state_->lensCorrection.distortion) + ":" + std::to_string(state_->lensCorrection.tca) + ":" +
            std::to_string(state_->lensCorrection.autoCrop) + ":" + std::to_string(state_->lensCorrection.vignetting) + ":" +
            state_->lensCorrection.profileID;
    }
    const int rawNoiseReduction = aiEnabled() ? 0 : state_->rawNoiseReduction;
    // 预览锚点要与按拍摄白平衡渲染时的测光一致，后者带着当前 FBDD 档位；档位进键，切换后色温路径也会重新估计。
    outPreviewExposureKey = outFileKey + processingKey + ":nr:" + std::to_string(rawNoiseReduction) + lensKey;
    // 捕获锐化在测光之后运行：只进整幅解码的键，不进预览曝光锚点的键，两种变体共用一次锚点估计。
    const bool captureSharpening = captureSharpeningActive();
    outWbBaseKey = outFileKey + processingKey + ":" + std::to_string(static_cast<int>(state_->rawExposureMode)) +
        ":" + std::to_string(rawNoiseReduction) + lensKey + (captureSharpening ? ":detail-v1" : "");
    return true;
}

RenderStatus Pipeline::loadRawImage(
    const RenderParams& params,
    ImageData& image,
    ColorSpace* space,
    bool* isLinear,
    bool copyImage,
    bool applyAI,
    bool forceFullResolution
) {
    const bool legacySonyCrop = sony2fuji::usesLegacySonyCrop(state_->processingVersion);
    std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
    if (!buildRawCacheWbKeys(params, baseSourceKey, fileKey, wbBaseKey, previewExposureKey)) {
        return RenderStatus::IoError;
    }
    const bool useAI = applyAI && aiEnabled();
    const int rawNoiseReduction = aiEnabled() ? 0 : state_->rawNoiseReduction;
    auto wbOptions = rawWhiteBalanceOptions(params);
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
    const bool interactive = !forceFullResolution && !normalX3f && !useAI && viewportCache_->interactivePreview &&
        state_->rawNoiseReduction == 0 && state_->chromaDenoise == 0 && !state_->photoEffects.active() &&
        params.intent == RenderIntent::Preview &&
        (params.outputTarget == RenderOutputTarget::Buffer ||
         params.outputTarget == RenderOutputTarget::GpuSurface) &&
        !(state_->rawExposureMode == RawExposureMode::Preview && params.wbMode == RenderWhiteBalanceMode::Camera);
    std::string key = wbBaseKey + ":" + std::to_string(static_cast<int>(params.wbMode));
    for (float multiplier : params.wbMul) key += ":" + std::to_string(multiplier);
    key += aiKey;
    if (useAI) {
        const float blend = std::clamp(state_->aiDenoiseBlend, 0.0f, 1.0f) + 0.0f;
        key += ":ai-blend:" + std::to_string(blend) + ":ai-mode:" + std::to_string(state_->aiDenoiseMode);
    }
    if (params.wbMode == RenderWhiteBalanceMode::Temperature)
        key += ":" + std::to_string(params.temperature) + ":" + std::to_string(params.tint);
    // A full-quality cache can serve a proxy, but never the reverse. Non-WB
    // sliders should not trigger another demosaic just because dragging began.
    const std::string exactKey = key + ":exact";
    const bool halfSize = interactive && (rawCache_->rawCache.empty() || rawCache_->rawKey != exactKey);
    previewExposureKey += halfSize ? ":half" : ":full";
    key += halfSize ? ":interactive" : ":exact";
    if (rawCache_->rawKey != key || rawCache_->rawCache.empty()) {
        // 失效的整图缓存必须在下一次解码之前释放，WB/照片切换不能叠加两张 RAW。
        rawCache_->resetDecodedRawCache();
        clearViewportRawCache();
        if (fieldCaches_) {
            fieldCaches_->spotHealCache.reset();
            fieldCaches_->localMaskCache.reset();
            fieldCaches_->lastSourceIdentityKey = 0;
        }
        if (viewportCache_) {
            viewportCache_->clearRoiCaches();
        }
        if (runtime_) {
            runtime_->releaseGpuSourceCaches();
            runtime_->releaseGpuWorkspaces();
        }
        if (!rawCache_->rawProcessor || rawCache_->processorKey != fileKey) {
            rawCache_->rawProcessor.reset();
            rawCache_->processorKey.clear();
            auto processor = std::make_unique<RAWProcessor>(legacySonyCrop);
            const auto loaded = processor->loadFile(params.inputPath, state_->x3fMode);
            if (loaded != ErrorCode::Success) return mapErrorCode(loaded);
            rawCache_->rawProcessor = std::move(processor);
            rawCache_->processorKey = fileKey;
        }
        auto& processor = *rawCache_->rawProcessor;
        const bool anchoredPreview = !normalX3f && state_->rawExposureMode == RawExposureMode::Preview &&
            (params.wbMode == RenderWhiteBalanceMode::Temperature || useAI);
        if (anchoredPreview && rawCache_->previewExposureKey != previewExposureKey) {
            auto anchorOptions = wbOptions;
            anchorOptions.useCameraWhiteBalance = true;
            anchorOptions.useAutoWhiteBalance = false;
            anchorOptions.useCustomWhiteBalance = false;
            anchorOptions.useTemperatureWhiteBalance = false;
            anchorOptions.halfSize = halfSize;
            anchorOptions.rawNoiseReduction = rawNoiseReduction;
            anchorOptions.outputLinear = true;
            anchorOptions.outputAdobe = true;
            anchorOptions.lensDatabase = state_->lensDatabase;
            anchorOptions.lensCorrection = state_->lensCorrection;
            anchorOptions.matchEmbeddedPreviewExposure = true;
            anchorOptions.applyBaselineExposure = true;
            float anchorBaselineEv = 0.0f;
            ErrorCode anchorResult = ErrorCode::ProcessingError;
            try {
                PreviewExposureCacheScope previewCacheScope(&rawCache_->previewExposureCache);
                anchorResult = processor.estimatePreviewExposure(anchorOptions, anchorBaselineEv);
            } catch (...) {
                rawCache_->rawProcessor.reset();
                rawCache_->processorKey.clear();
                throw;
            }
            if (anchorResult != ErrorCode::Success) {
                rawCache_->rawProcessor.reset();
                rawCache_->processorKey.clear();
                return mapErrorCode(anchorResult);
            }
            rawCache_->previewExposureKey = previewExposureKey;
            rawCache_->previewCameraEv = anchorBaselineEv;
            ++rawCache_->previewAnchorEstimateCount;
        }
        auto options = wbOptions;
        options.halfSize = halfSize;
        options.rawNoiseReduction = rawNoiseReduction;
        options.outputLinear = true;
        options.outputAdobe = true;
        options.lensDatabase = state_->lensDatabase;
        options.lensCorrection = state_->lensCorrection;
        options.matchEmbeddedPreviewExposure = state_->rawExposureMode == RawExposureMode::Preview && !anchoredPreview;
        options.applyBaselineExposure = state_->rawExposureMode != RawExposureMode::Sensor && !anchoredPreview;
        if (anchoredPreview) options.exposure = rawCache_->previewCameraEv;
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
        try {
            PreviewExposureCacheScope previewCacheScope(&rawCache_->previewExposureCache);
            result = processor.process(options, decoded);
        } catch (...) {
            rawCache_->rawProcessor.reset();
            rawCache_->processorKey.clear();
            throw;
        }
#ifdef SONY2FUJI_ENABLE_AI_DENOISE
        if (prepared && !prepared->isSceneRGB()) {
            options.bayerOverride = nullptr;
            prepared.reset();
        }
#endif
        if (result != ErrorCode::Success) {
            fieldCaches_->x3fError = processor.getLastError();
            rawCache_->rawProcessor.reset();
            rawCache_->processorKey.clear();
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
        rawCache_->rawNativeSize = halfSize ? processor.getNativeOutputSize() : std::pair{decoded.width, decoded.height};
        if (rawCache_->rawNativeSize.first > 0 && rawCache_->rawNativeSize.second > 0) {
            rawCache_->probedHeaderKey = baseSourceKey + ":x3f:" + std::to_string(static_cast<int>(state_->x3fMode));
            rawCache_->probedHeaderResult = ProbeSizeResult::Probed;
            rawCache_->probedHeaderWidth = static_cast<uint32_t>(rawCache_->rawNativeSize.first);
            rawCache_->probedHeaderHeight = static_cast<uint32_t>(rawCache_->rawNativeSize.second);
        }
        if (!rawCache_->rawCache.assignCopy(decoded)) {
            return RenderStatus::OutOfMemory;
        }
        decoded = {};
        ++rawCache_->rawDecodeCount;
        rawCache_->rawDisplayReferred = processor.isDisplayReferred();
        fieldCaches_->rawLensReport = processor.getLensCorrectionReport();
        if (runtime_) runtime_->rawRevision = ++runtime_->gpuRevision;
        rawCache_->rawKey = key;
        rawCache_->rawNoiseReductionSupported = processor.supportsNoiseReduction();
        rawCache_->rawCfaKind = processor.getCfaKind();
        rawCache_->rawCaptureSharpeningSupported = processor.supportsCaptureSharpeningSource();
        rawCache_->rawDualDemosaicSupported = processor.supportsDualDemosaicSource();
        rawCache_->baselineEv = anchoredPreview ? rawCache_->previewCameraEv : processor.getBaselineExposureEV();
        rawCache_->metadataEv = processor.getMetadataExposureEV();
        rawCache_->rawFocal35mm = processor.getFocalLength35mm();
        rawCache_->calibratedWb = processor.getAsShotWhiteBalance(rawCache_->asShotTemperature, rawCache_->asShotTint);
        rawCache_->hasCachedRawWb = false;
        double wbFirst[3][3]{}, wbSecond[3][3]{};
        double wbFirstTemp = 0.0, wbSecondTemp = 0.0;
        float rgbCam[3][3]{};
        float wbUsed[3]{1.0f, 1.0f, 1.0f};
        if (rawCache_->calibratedWb && !normalX3f &&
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
                rawCache_->recipeWbCache.valid = true;
                rawCache_->recipeWbCache.fileKey = std::move(wbFileKey);
                rawCache_->recipeWbCache.processingVersion = state_->processingVersion;
                rawCache_->recipeWbCache.x3fMode = state_->x3fMode;
                rawCache_->recipeWbCache.exposureMode = state_->rawExposureMode;
                rawCache_->recipeWbCache.calibrated = rawCache_->calibratedWb;
                rawCache_->recipeWbCache.temperature = rawCache_->calibratedWb ? std::round(rawCache_->asShotTemperature) : 0.0f;
                rawCache_->recipeWbCache.tint = rawCache_->calibratedWb ? std::round(rawCache_->asShotTint) : 0.0f;
            }
        }
        rawCache_->rawCacheWbBaseKey = wbBaseKey;
        rawCache_->rawCacheWbValid = !normalX3f && !useAI && !rawCache_->rawDisplayReferred &&
            processor.getLastAppliedWhiteBalanceMultipliers(rawCache_->rawCacheAppliedWbMul.data()) &&
            processor.getCameraToSrgbMatrix(rawCache_->rawCacheCamToSrgb) &&
            processor.getAsShotWhiteBalanceMultipliers(rawCache_->rawCacheAsShotWbMul.data());
        rawCache_->rawCacheAnchoredPreview = state_->rawExposureMode == RawExposureMode::Preview &&
            (anchoredPreview || params.wbMode == RenderWhiteBalanceMode::Camera);
        if (state_->rawExposureMode == RawExposureMode::Preview && params.wbMode == RenderWhiteBalanceMode::Camera) {
            rawCache_->previewExposureKey = previewExposureKey;
            rawCache_->previewCameraEv = rawCache_->baselineEv;
        }
    }
    // 预览编辑期内保留合理上限内的解包 RAW，避免大师配方切牌重读磁盘；导出或超大文件仍及时释放。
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
        rawCache_->resetProcessorAndWbValidity();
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

} // namespace sony2fuji
