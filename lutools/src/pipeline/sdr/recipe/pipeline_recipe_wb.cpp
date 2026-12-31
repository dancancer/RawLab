#include "pipeline/sdr/recipe/pipeline_recipe_wb.h"

#include "base/pixel_buffer.h"
#include "base/processing_cancellation.h"
#include "codecs/raw/preview_exposure.h"
#include "codecs/raw/white_balance.h"
#include "pipeline/sdr/pipeline.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "sony2fuji/raw_processor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <new>

namespace sony2fuji {

RenderStatus resolveMasterRecipeAutoWb(
    const std::string& inputPath,
    ProcessingVersion processingVersion,
    X3fMode x3fMode,
    RawExposureMode exposureMode,
    PipelineRawCache& rawCache,
    ProcessingCancellation& cancellation,
    std::string& errorDetail,
    float& outTemp,
    float& outTint,
    bool& outMonochrome
) {
    outTemp = 6500.0f;
    outTint = 0.0f;
    outMonochrome = false;
    if (inputPath.empty()) return RenderStatus::InvalidArgument;
    if (Pipeline::isNormalX3f(inputPath.c_str(), x3fMode)) {
        return RenderStatus::Ok;
    }
    std::string fileKey;
    if (!buildFileIdentityKey(inputPath.c_str(), fileKey)) {
        return RenderStatus::IoError;
    }
    auto& cache = rawCache.recipeAutoWbCache;
    if (cache.valid &&
        cache.fileKey == fileKey &&
        cache.processingVersion == processingVersion &&
        cache.x3fMode == x3fMode &&
        cache.exposureMode == exposureMode) {
        if (cache.monochrome) {
            outMonochrome = true;
            return RenderStatus::Ok;
        }
        if (!cache.calibrated) return RenderStatus::Unsupported;
        outTemp = cache.temperature;
        outTint = cache.tint;
        return RenderStatus::Ok;
    }
    try {
        ProcessingCancellationScope cancelScope(cancellation);
        checkProcessingCancellation();
        RAWProcessor probe(usesLegacySonyCrop(processingVersion));
        const auto loaded = probe.loadFile(inputPath);
        checkProcessingCancellation();
        if (loaded != ErrorCode::Success) return mapErrorCode(loaded);
        if (probe.isMonochrome()) {
            cache = {true, std::move(fileKey), processingVersion, x3fMode, exposureMode, false, true, 0.0f, 0.0f};
            outMonochrome = true;
            return RenderStatus::Ok;
        }
        double firstRaw[3][3]{};
        double secondRaw[3][3]{};
        double firstTemp = 0.0;
        double secondTemp = 0.0;
        if (!probe.getWhiteBalanceCalibration(firstRaw, secondRaw, firstTemp, secondTemp)) {
            cache = {true, std::move(fileKey), processingVersion, x3fMode, exposureMode, false, false, 0.0f, 0.0f};
            return RenderStatus::Unsupported;
        }
        RAWProcessOptions opt{};
        opt.useCameraWhiteBalance = false;
        opt.useAutoWhiteBalance = true;
        opt.halfSize = true;
        opt.outputLinear = true;
        ImageData tmp;
        const auto processed = probe.process(opt, tmp);
        checkProcessingCancellation();
        if (processed != ErrorCode::Success) return mapErrorCode(processed);
        float mul[3]{};
        if (!probe.getLastAppliedWhiteBalanceMultipliers(mul) ||
            !std::isfinite(mul[0]) || !std::isfinite(mul[1]) || !std::isfinite(mul[2]) ||
            mul[0] <= 0.0f || mul[1] <= 0.0f || mul[2] <= 0.0f) {
            cache = {true, std::move(fileKey), processingVersion, x3fMode, exposureMode, false, false, 0.0f, 0.0f};
            return RenderStatus::Unsupported;
        }
        std::array<std::array<double, 3>, 3> firstM{};
        std::array<std::array<double, 3>, 3> secondM{};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                firstM[r][c] = firstRaw[r][c];
                secondM[r][c] = secondRaw[r][c];
            }
        }
        CameraWhiteBalance cwb(firstM, secondM, firstTemp, secondTemp);
        TemperatureTint solved{};
        if (!cwb.solveTemperatureTint({1.0 / mul[0], 1.0 / mul[1], 1.0 / mul[2]}, solved) ||
            !std::isfinite(solved.temperature) || !std::isfinite(solved.tint)) {
            cache = {true, std::move(fileKey), processingVersion, x3fMode, exposureMode, false, false, 0.0f, 0.0f};
            return RenderStatus::Unsupported;
        }
        outTemp = std::clamp(std::round(static_cast<float>(solved.temperature)), 2000.0f, 50000.0f);
        outTint = std::clamp(std::round(static_cast<float>(solved.tint)), -150.0f, 150.0f);
        cache = {true, std::move(fileKey), processingVersion, x3fMode, exposureMode, true, false, outTemp, outTint};
        return RenderStatus::Ok;
    } catch (const ProcessingCancelled&) {
        return RenderStatus::Cancelled;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::exception& e) {
        errorDetail = std::string("resolve_recipe_auto_wb: ") + e.what();
        return RenderStatus::ProcessingError;
    } catch (...) {
        errorDetail = "resolve_recipe_auto_wb: unknown_exception";
        return RenderStatus::ProcessingError;
    }
}

RenderStatus resolveMasterRecipeOverlayWb(
    const MasterRecipeWbConfig& mr,
    const CanonicalEditState* committed,
    ProcessingVersion processingVersion,
    X3fMode x3fMode,
    RawExposureMode exposureMode,
    PipelineRawCache& rawCache,
    ProcessingCancellation& cancellation,
    std::string& errorDetail,
    RenderParams& params,
    bool& outNeedsCameraLookup
) {
    outNeedsCameraLookup = false;
    if (params.inputType != RenderInputType::Raw) {
        if (params.inputType == RenderInputType::DisplayBuffer && committed && !committed->rasterInput) {
            bool relActive = false;
            float relTemp = 6500.0f, relTint = 0.0f;
            resolveMasterRecipeRasterWb(true, committed->whiteBalanceMode,
                committed->temperatureKelvin, committed->tint, mr, relActive, relTemp, relTint);
            params.wbMode = relActive ? RenderWhiteBalanceMode::Relative : RenderWhiteBalanceMode::Camera;
            params.temperature = relActive ? relTemp : 6500.0f;
            params.tint = relActive ? relTint : 0.0f;
        }
        return RenderStatus::Ok;
    }
    const float s = std::clamp(mr.strength, 0.0f, 2.0f);
    const float deltaTint = mr.tintDelta * s;
    if (params.wbMode == RenderWhiteBalanceMode::Temperature) {
        params.temperature = std::clamp(params.temperature, 2000.0f, 50000.0f);
        params.tint = std::clamp(params.tint + deltaTint, -150.0f, 150.0f);
        return RenderStatus::Ok;
    }
    if (deltaTint == 0.0f) return RenderStatus::Ok;
    if (params.wbMode == RenderWhiteBalanceMode::Auto) {
        float autoTemp = 6500.0f, autoTint = 0.0f;
        bool mono = false;
        const RenderStatus st = resolveMasterRecipeAutoWb(
            params.inputPath, processingVersion, x3fMode, exposureMode,
            rawCache, cancellation, errorDetail, autoTemp, autoTint, mono);
        if (st == RenderStatus::Ok) {
            if (mono) {
                params.wbMode = RenderWhiteBalanceMode::Camera;
                params.temperature = 6500.0f;
                params.tint = 0.0f;
            } else {
                params.wbMode = RenderWhiteBalanceMode::Temperature;
                params.temperature = autoTemp;
                params.tint = std::clamp(autoTint + deltaTint, -150.0f, 150.0f);
            }
            return RenderStatus::Ok;
        }
        if (st == RenderStatus::Unsupported && mr.uncalibratedFallback == UncalibratedWbPolicy::FallbackCamera) {
            return RenderStatus::Ok;
        }
        return st;
    }
    outNeedsCameraLookup = true;
    return RenderStatus::Ok;
}

}
