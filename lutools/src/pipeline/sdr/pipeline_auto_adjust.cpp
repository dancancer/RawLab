#include "pipeline/sdr/pipeline.h"

#include "backends/gpu/common/compute_denoise.h"
#include "base/hdr_sdr_bridge.h"
#include "base/processing_cancellation.h"
#include "codecs/raw/x3f_processor.h"
#include "domain/color/photo_rendering.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/tone/photo_auto_adjust.h"
#include "domain/tone/photo_display_v5_exposure.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_runtime.h"
#include "pipeline/sdr/pipeline_state.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"

#ifdef SONY2FUJI_ENABLE_AI_DENOISE
#include "backends/ai/ai_session.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace sony2fuji {
namespace {

// 手动镜头不写光圈，按常见的 f/4 估；快门或感光度缺失时无法判断场景亮度。
std::optional<float> captureEv100(const std::string& path, bool& exact) {
    exact = false;
    RawIdentificationMetadata metadata;
    if (RAWProcessor::inspectIdentificationMetadata(path, metadata) != ErrorCode::Success) return std::nullopt;
    const auto usable = [](float value) { return std::isfinite(value) && value > 0; };
    if (!usable(metadata.iso) || !usable(metadata.shutterSeconds)) return std::nullopt;
    exact = usable(metadata.aperture);
    const float aperture = exact ? metadata.aperture : 4.0f;
    return std::log2(aperture * aperture / metadata.shutterSeconds) - std::log2(metadata.iso / 100.0f);
}

// 临时替换决定原片外观的源头项，退出时原样恢复，确保不改动会话里的编辑参数。
struct ScopedAutoAdjustSourceState {
    std::mutex& mutex;
    PipelineEditState& state;
    ProcessingVersion prevPv{};
    RawExposureMode prevExposureMode{};
    X3fMode prevX3fMode{};
    CanonicalInputProfile prevInputProfile{};
    int32_t prevRawNr = 0;
    int32_t prevChromaDenoise = 0;
    LensCorrectionOptions prevLens{};
    bool prevRawDetail = true;
    CaptureSharpeningConfig prevCaptureSharpening{};

    ScopedAutoAdjustSourceState(
        std::mutex& m,
        PipelineEditState& s,
        ProcessingVersion pvIn,
        RawExposureMode expIn,
        X3fMode x3fIn,
        CanonicalInputProfile profileIn
    )
        : mutex(m), state(s) {
        std::lock_guard<std::mutex> lock(mutex);
        prevPv = state.processingVersion;
        prevExposureMode = state.rawExposureMode;
        prevX3fMode = state.x3fMode;
        prevInputProfile = state.inputProfile;
        prevRawNr = state.rawNoiseReduction;
        prevChromaDenoise = state.chromaDenoise;
        prevLens = state.lensCorrection;
        prevRawDetail = state.rawDetail;
        prevCaptureSharpening = state.captureSharpening;

        state.processingVersion = pvIn;
        state.rawExposureMode = expIn;
        state.x3fMode = x3fIn;
        state.inputProfile = std::move(profileIn);
        state.rawNoiseReduction = 0;
        state.chromaDenoise = 0;
        state.lensCorrection = {};
        state.rawDetail = true;
        state.captureSharpening = CaptureSharpeningConfig{};
    }

    ~ScopedAutoAdjustSourceState() {
        std::lock_guard<std::mutex> lock(mutex);
        state.processingVersion = prevPv;
        state.rawExposureMode = prevExposureMode;
        state.x3fMode = prevX3fMode;
        state.inputProfile = std::move(prevInputProfile);
        state.rawNoiseReduction = prevRawNr;
        state.chromaDenoise = prevChromaDenoise;
        state.lensCorrection = std::move(prevLens);
        state.rawDetail = prevRawDetail;
        state.captureSharpening = prevCaptureSharpening;
    }

    ScopedAutoAdjustSourceState(const ScopedAutoAdjustSourceState&) = delete;
    ScopedAutoAdjustSourceState& operator=(const ScopedAutoAdjustSourceState&) = delete;
};

}

// 会话已有热预览 RAW 缓存但与自动调整起点键不同（如 v5 捕获锐化、镜头校正、自定义白平衡等）时，
// 把自动调整的解码隔离到临时缓存，避免冲掉预览的 rawCache_、rawProcessor、派生 GPU/蒙版缓存和镜头报告。
struct Pipeline::ScopedIsolatedRawDecode {
    Pipeline* self = nullptr;
    std::shared_ptr<PipelineRawCache> savedRawCache;
    std::shared_ptr<PipelineViewportCache> savedViewportCache;
    std::shared_ptr<PipelineFieldCaches> savedFieldCaches;
    std::unique_ptr<PipelineRuntimeState> savedRuntime;
    std::unique_ptr<ScopedFilterContext> outerFilterScope;
    std::shared_ptr<PipelineRawCache> scratchRawCache;
    bool active = false;

    void activate(Pipeline& pipeline) {
        // 先完成全部可能抛异常的分配与回调拷贝，之后仅做 noexcept 指针交换，避免半途异常留下空指针。
        auto nextRawCache = std::make_shared<PipelineRawCache>();
        auto nextViewportCache = std::make_shared<PipelineViewportCache>();
        auto nextFieldCaches = std::make_shared<PipelineFieldCaches>();
        nextFieldCaches->cancellation = pipeline.fieldCaches_->cancellation;
        std::unique_ptr<ScopedFilterContext> nextFilterScope;
        if (pipeline.gpuConfig_.mode != GpuMode::Off && !ScopedFilterContext::current() && pipeline.runtime_) {
            if (!pipeline.runtime_->filterContext) {
                pipeline.runtime_->filterContext = std::make_unique<FilterExecutionContext>();
            }
            nextFilterScope = std::make_unique<ScopedFilterContext>(pipeline.runtime_->filterContext.get());
        }

        // 以下均为不会抛异常的移动与交换；rawCache_ 切换放在 stateMutex_ 内以同步只读快照路径。
        self = &pipeline;
        outerFilterScope = std::move(nextFilterScope);
        scratchRawCache = nextRawCache;
        {
            std::lock_guard<std::mutex> lock(pipeline.stateMutex_);
            savedRawCache = std::move(pipeline.rawCache_);
            pipeline.rawCache_ = std::move(nextRawCache);
        }
        savedViewportCache = std::move(pipeline.viewportCache_);
        savedFieldCaches = std::move(pipeline.fieldCaches_);
        savedRuntime = std::move(pipeline.runtime_);
        pipeline.viewportCache_ = std::move(nextViewportCache);
        pipeline.fieldCaches_ = std::move(nextFieldCaches);
        pipeline.runtime_ = nullptr;
        active = true;
    }

    ~ScopedIsolatedRawDecode() {
        if (!active || !self) return;
        outerFilterScope.reset();
        savedRawCache->rawDecodeCount += scratchRawCache->rawDecodeCount;
        savedRawCache->demosaicCount += scratchRawCache->demosaicCount;
        savedRawCache->previewAnchorEstimateCount += scratchRawCache->previewAnchorEstimateCount;
        if (!self->fieldCaches_->x3fError.empty()) {
            savedFieldCaches->x3fError = std::move(self->fieldCaches_->x3fError);
        }
        if (self->fieldCaches_->unsupportedReason != UnsupportedReason::None) {
            savedFieldCaches->unsupportedReason = self->fieldCaches_->unsupportedReason;
        }
        if (!self->fieldCaches_->processingErrorDetail.empty()) {
            savedFieldCaches->processingErrorDetail = std::move(self->fieldCaches_->processingErrorDetail);
        }
        // 在锁外释放临时解码缓冲，避免持锁析构大图内存。
        std::shared_ptr<PipelineRawCache> droppedScratch;
        {
            std::lock_guard<std::mutex> lock(self->stateMutex_);
            droppedScratch = std::move(self->rawCache_);
            self->rawCache_ = std::move(savedRawCache);
        }
        self->viewportCache_ = std::move(savedViewportCache);
        self->fieldCaches_ = std::move(savedFieldCaches);
        self->runtime_ = std::move(savedRuntime);
    }

    ScopedIsolatedRawDecode() = default;
    ScopedIsolatedRawDecode(const ScopedIsolatedRawDecode&) = delete;
    ScopedIsolatedRawDecode& operator=(const ScopedIsolatedRawDecode&) = delete;
};

// 栅格白平衡吸管与自动调整共用：让该颜色变中性的、相对 6500 K 的色温与色调。
void Pipeline::relativeTemperatureTint(const RGB& neutral, double& temperature, double& tint) {
    constexpr double eps = 1e-5;
    const double r = std::max<double>(neutral.r, eps);
    const double g = std::max<double>(neutral.g, eps);
    const double b = std::max<double>(neutral.b, eps);
    const double m = std::clamp(std::log2(b / r), -2.25, 0.87);
    temperature = std::clamp(6500.0 / (1.0 - m), 2000.0, 50000.0);
    tint = std::clamp(600.0 * std::log2(g / std::sqrt(r * b)), -150.0, 150.0);
}

// RAW 白平衡吸管与自动调整共用：线性 sRGB 颜色换回相机原始值，再按标定求绝对色温色调。
bool Pipeline::solveRawNeutral(const RGB& neutralSrgb, double& temperature, double& tint, std::array<float, 3>* wbMul) const {
    ColorConverter::Matrix3x3 invRgbCam{};
    try {
        invRgbCam = ColorConverter::invertMatrix(rawCache_->cachedRgbCam);
    } catch (...) {
        return false;
    }
    const RGB camWb = ColorConverter::applyMatrix(neutralSrgb, invRgbCam);
    const double camRaw[3] = {
        std::max(1e-6, static_cast<double>(camWb.r) / rawCache_->cachedWbUsed[0]),
        std::max(1e-6, static_cast<double>(camWb.g) / rawCache_->cachedWbUsed[1]),
        std::max(1e-6, static_cast<double>(camWb.b) / rawCache_->cachedWbUsed[2])
    };
    TemperatureTint solved{};
    if (!rawCache_->cachedRawWb.solveTemperatureTint({camRaw[0] / camRaw[1], 1.0, camRaw[2] / camRaw[1]}, solved)) return false;
    temperature = std::clamp(solved.temperature, 2000.0, 50000.0);
    tint = std::clamp(solved.tint, -150.0, 150.0);
    if (wbMul) {
        *wbMul = {
            static_cast<float>(camRaw[1] / camRaw[0]),
            1.0f,
            static_cast<float>(camRaw[1] / camRaw[2])
        };
    }
    return true;
}

RenderStatus Pipeline::estimateAutoAdjust(const RenderParams& params, AutoAdjustScene scene, AutoAdjustReport& outReport) {
    outReport = {};
    fieldCaches_->x3fError.clear();
    fieldCaches_->unsupportedReason = UnsupportedReason::None;
    fieldCaches_->processingErrorDetail.clear();
    const bool raw = params.inputType == RenderInputType::Raw;
    // 自动调整总是从拍摄时白平衡出发，结果才不随调用顺序变化。
    if ((!raw && params.inputType != RenderInputType::DisplayBuffer) ||
        params.wbMode != RenderWhiteBalanceMode::Camera || !usesBasicV3Controls(state_->processingVersion)) {
        return RenderStatus::Unsupported;
    }
    if (raw && state_->x3fMode == X3fMode::Legacy &&
        !params.inputPath.empty() && hasX3fSignature(params.inputPath)) {
        return RenderStatus::Unsupported;
    }
    auto local = params;
    local.outputTarget = RenderOutputTarget::Buffer;
    local.outputPath.clear();
    // 用 Preview 配合强制全分辨率，既保持与 Final 完全一致的全图测光，又避免 >11.2MP 时释放 rawProcessor。
    local.intent = RenderIntent::Preview;
    const auto valid = validateRenderParams(local, true);
    if (valid != RenderStatus::Ok) return valid;
    try {
        beginAiOperation("auto_adjust");
        ProcessingCancellationScope scope(fieldCaches_->cancellation);
        ScopedIsolatedRawDecode isolatedRaw;
        ImageData image;
        AutoAdjustInput input;
        bool linear = false;
        RenderStatus status = RenderStatus::Ok;
        if (raw) {
            std::string baseSourceKey, fileKey, wbBaseKey, previewExposureKey;
            const bool keysOk = buildRawCacheWbKeys(
                local, baseSourceKey, fileKey, wbBaseKey, previewExposureKey, false);
            std::string expectedExactKey;
            if (keysOk) {
                expectedExactKey = wbBaseKey + ":" + std::to_string(static_cast<int>(local.wbMode));
                for (float multiplier : local.wbMul) {
                    expectedExactKey += ":" + std::to_string(multiplier);
                }
                expectedExactKey += ":exact";
            }
            const bool exactCacheHit = keysOk && !rawCache_->rawCache.empty() &&
                rawCache_->rawKey == expectedExactKey;
            if (exactCacheHit) {
                input.space = ColorSpace::AdobeRGB;
                linear = true;
            } else {
                if (!rawCache_->rawCache.empty()) {
                    isolatedRaw.activate(*this);
                }
                status = loadRawImage(local, image, &input.space, &linear, false, false, true);
            }
        } else {
            status = loadBufferImage(local, image, &input.space, &linear);
        }
        if (status == RenderStatus::Ok) status = ensureLinear(image, input.space, &linear);
        if (status != RenderStatus::Ok) return status;
        input.scene = scene;
        input.displayReferred = !raw || rawCache_->rawDisplayReferred;
        input.cameraReferenced = input.displayReferred || state_->rawExposureMode == RawExposureMode::PreviewDisplay;
        input.sceneGamutCompression = !input.displayReferred && usesSceneGamutCompression(state_->processingVersion);
        input.processingVersion = state_->processingVersion;
        input.pixels = raw ? rawCache_->rawCache.data() : image.pixels.data();
        input.width = raw ? rawCache_->rawCache.width : image.width;
        input.height = raw ? rawCache_->rawCache.height : image.height;
        input.estimateWhiteBalance = !raw ||
            (!rawCache_->rawDisplayReferred && rawCache_->hasCachedRawWb && rawCache_->cachedRawWb.available());
        if (raw) {
            if (const auto ev100 = captureEv100(local.inputPath, input.sceneLuminanceExact)) {
                // 换回场景基准，判断不随曝光基准模式（场景、预览、传感器）变化。
                input.sceneLuminanceOffsetEv = *ev100 + sceneExposureEV(rawCache_->metadataEv) - rawCache_->baselineEv;
            }
        }
        AutoAdjustEstimate estimate;
        if (!sony2fuji::estimateAutoAdjust(input, estimate)) {
            fieldCaches_->processingErrorDetail = "Nothing to meter: the image is almost entirely black";
            return RenderStatus::Unsupported;
        }
        outReport = estimate.report;
        if (!input.estimateWhiteBalance) return RenderStatus::Ok;
        double temperature = 6500.0, tint = 0.0;
        if (!raw) {
            outReport.whiteBalance = AutoAdjustWhiteBalance::Relative;
            if (estimate.whiteBalanceChanged) {
                if (usesBasicV5Controls(state_->processingVersion)) {
                    const float nScale = 0.25f / std::max({estimate.neutral.r, estimate.neutral.g, estimate.neutral.b, 1e-6f});
                    const RGB midNeutral(estimate.neutral.r * nScale, estimate.neutral.g * nScale, estimate.neutral.b * nScale);
                    solveDisplayV5RelativeWb(midNeutral, temperature, tint);
                } else {
                    relativeTemperatureTint(estimate.neutral, temperature, tint);
                }
            }
        } else {
            outReport.whiteBalance = AutoAdjustWhiteBalance::AsShot;
            temperature = rawCache_->asShotTemperature;
            tint = rawCache_->asShotTint;
            outReport.asShotTemperature = static_cast<float>(temperature);
            outReport.asShotTint = static_cast<float>(tint);
            if (estimate.whiteBalanceChanged && solveRawNeutral(estimate.neutral, temperature, tint, nullptr)) {
                outReport.whiteBalance = AutoAdjustWhiteBalance::Temperature;
            }
            RawWhiteBalanceReading reading{rawCache_->asShotTemperature, rawCache_->asShotTint};
            const auto& gray = estimate.rawWhiteBalance.gray;
            if (gray.g > 0 && !solveRawNeutral(gray, reading.grayTemperature, reading.grayTint, nullptr)) {
                reading.grayTemperature = 0;
            }
            if (refineRawWhiteBalance(estimate, reading, temperature, tint)) {
                outReport.whiteBalance = AutoAdjustWhiteBalance::Temperature;
                outReport.notes = std::move(estimate.report.notes);
            }
        }
        outReport.temperature = static_cast<float>(temperature);
        outReport.tint = static_cast<float>(tint);
        return RenderStatus::Ok;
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
        return recordAiError(RenderStatus::ProcessingError, "Unknown native failure");
    }
}

RenderStatus Pipeline::estimateAutoAdjustWithOptions(
    const RenderExecutionOptions& options,
    const char* editStateJson,
    AutoAdjustScene scene,
    AutoAdjustReport& outReport
) {
    outReport = {};
    fieldCaches_->x3fError.clear();
    fieldCaches_->unsupportedReason = UnsupportedReason::None;
    fieldCaches_->processingErrorDetail.clear();

    const bool raw = options.inputType == RenderInputType::Raw;
    if (!raw && options.inputType != RenderInputType::DisplayBuffer) {
        return RenderStatus::Unsupported;
    }

    ProcessingVersion pv = ProcessingVersion::Legacy;
    RawExposureMode exposureMode = RawExposureMode::Scene;
    X3fMode x3fMode = X3fMode::Legacy;
    CanonicalInputProfile inputProfile{};
    std::string fallbackInputPath;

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
            return RenderStatus::Unsupported;
        }
        ValidatedSdrEditState validated;
        if (!parsed.validateSdr(validated)) {
            return RenderStatus::InvalidArgument;
        }
        pv = parsed.processingVersion;
        exposureMode = parsed.exposureMode;
        x3fMode = parsed.x3fMode;
        if (raw && !parsed.rasterInput) {
            inputProfile = parsed.inputProfile;
        }
        fallbackInputPath = std::move(parsed.inputPath);
    } else {
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (state_->hasCommittedEditState && state_->committedEditState.isHdr) {
            return RenderStatus::Unsupported;
        }
        pv = state_->processingVersion;
        exposureMode = state_->rawExposureMode;
        x3fMode = state_->x3fMode;
        if (raw) {
            inputProfile = state_->inputProfile;
        }
        if (state_->hasCommittedEditState) {
            fallbackInputPath = state_->committedEditState.inputPath;
        }
    }

    if (!usesBasicV3Controls(pv)) {
        return RenderStatus::Unsupported;
    }

    RenderParams params{};
    params.inputType = options.inputType;
    params.inputPath = !options.inputPath.empty()
        ? options.inputPath
        : (raw ? fallbackInputPath : std::string{});
    params.inputPixels = options.inputPixels;
    params.inputWidth = options.inputWidth;
    params.inputHeight = options.inputHeight;
    params.inputPixelFormat = options.inputPixelFormat;
    params.inputColorSpace = options.inputColorSpace;
    params.inputIsLinear = options.inputIsLinear;
    params.wbMode = RenderWhiteBalanceMode::Camera;
    params.temperature = 6500.0f;
    params.tint = 0.0f;
    params.wbMul = {1.0f, 1.0f, 1.0f};
    params.brightness = 1.0f;
    params.contrast = 1.0f;
    params.saturation = 1.0f;
    params.lutStrength = 1.0f;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGBA8;
    params.jpegQuality = 95u;
    params.sizeMode = RenderSizeMode::Native;
    params.intent = RenderIntent::Final;

    ScopedAutoAdjustSourceState guard(
        stateMutex_,
        *state_,
        pv,
        raw ? exposureMode : RawExposureMode::Sensor,
        x3fMode,
        raw ? std::move(inputProfile) : CanonicalInputProfile{}
    );
    return estimateAutoAdjust(params, scene, outReport);
}

}
