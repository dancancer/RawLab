#include "core/pipeline_state.h"

#include "core/chroma_denoise.h"
#include "core/image_header_probe.h"
#include "core/params_binary_tlv.h"
#include "core/photo_pipeline_stages.h"
#include "core/pipeline_field_caches.h"
#include "core/pipeline_raw_cache.h"
#include "core/pipeline_runtime.h"
#include "core/pipeline_viewport_cache.h"
#include "sony2fuji/dcp_look.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace sony2fuji {

RenderStatus Pipeline::setProcessingVersion(ProcessingVersion version) {
    if (!validProcessingVersion(version)) return RenderStatus::InvalidArgument;
    if (state_->processingVersion != version) {
        fieldCaches_->dehazeAnalysis = {};
        fieldCaches_->clarityField = {};
    }
    state_->processingVersion = version;
    state_->waveletDenoise.processingVersion = version;
    return RenderStatus::Ok;
}

ProcessingVersion Pipeline::processingVersion() const noexcept {
    return state_->processingVersion;
}

bool Pipeline::usesLegacySonyCrop() const noexcept {
    return sony2fuji::usesLegacySonyCrop(state_->processingVersion);
}

void Pipeline::setRawExposureMode(RawExposureMode mode) noexcept {
    state_->rawExposureMode = mode;
}

void Pipeline::setRawNoiseReduction(int32_t level) noexcept {
    state_->rawNoiseReduction = level;
}

RenderStatus Pipeline::setChromaDenoise(int32_t mode) {
    if (mode < 0 || mode > 2) return RenderStatus::InvalidArgument;
    if (mode != 0 && !chromaDenoiseAvailable()) return RenderStatus::Unsupported;
    state_->chromaDenoise = mode;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setWaveletDenoise(bool enabled, float luma, float chroma, float coarse) {
    const WaveletDenoiseOptions options{enabled, luma, chroma, coarse, state_->processingVersion};
    if (!validWaveletDenoiseOptions(options)) return RenderStatus::InvalidArgument;
    if (options.active() && !waveletDenoiseAvailable()) return RenderStatus::Unsupported;
    state_->waveletDenoise = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::resolveRecipeWhiteBalance(const RecipeWbRequest& request, RecipeWbResult& result) {
    result = {};
    if (request.inputPath.empty() ||
        !validProcessingVersion(request.processingVersion) ||
        (request.x3fMode != X3fMode::Legacy && request.x3fMode != X3fMode::Normal) ||
        (request.exposureMode < RawExposureMode::Scene || request.exposureMode > RawExposureMode::Sensor) ||
        !std::isfinite(request.recipeStrength) ||
        !std::isfinite(request.temperature) ||
        !std::isfinite(request.tint)) {
        return RenderStatus::InvalidArgument;
    }
    result.wbMode = request.customWb
        ? RenderWhiteBalanceMode::Temperature
        : RenderWhiteBalanceMode::Camera;
    result.temperature = request.temperature;
    result.tint = request.tint;

    if (!request.recipeActive || (!request.customWb && request.recipeStrength * request.tint == 0.0f)) {
        return RenderStatus::Ok;
    }

    float cameraTemp = 0.0f;
    float cameraTint = 0.0f;
    bool cameraCalibrated = false;

    if (isNormalX3f(request.inputPath.c_str(), request.x3fMode)) {
        cameraTemp = 6500.0f;
        cameraTint = 0.0f;
        cameraCalibrated = true;
    } else {
        std::string fileKey;
        if (!buildFileIdentityKey(request.inputPath.c_str(), fileKey)) {
            return RenderStatus::IoError;
        }
        auto& recipeWbCache = rawCache_->recipeWbCache;
        if (recipeWbCache.valid &&
            recipeWbCache.fileKey == fileKey &&
            recipeWbCache.processingVersion == request.processingVersion &&
            recipeWbCache.x3fMode == request.x3fMode &&
            recipeWbCache.exposureMode == request.exposureMode) {
            if (!recipeWbCache.calibrated) {
                return RenderStatus::Unsupported;
            }
            cameraTemp = recipeWbCache.temperature;
            cameraTint = recipeWbCache.tint;
            cameraCalibrated = true;
        } else {
            try {
                ProcessingCancellationScope cancelScope(fieldCaches_->cancellation);
                checkProcessingCancellation();

                RAWProcessor probe(sony2fuji::usesLegacySonyCrop(request.processingVersion));
                const auto inspected = probe.inspectFile(request.inputPath);
                checkProcessingCancellation();
                if (inspected != ErrorCode::Success) {
                    return mapErrorCode(inspected);
                }

                float rawTemp = 0.0f;
                float rawTint = 0.0f;
                const bool calibrated = probe.getAsShotWhiteBalance(rawTemp, rawTint) &&
                    std::isfinite(rawTemp) && std::isfinite(rawTint);
                if (!calibrated) {
                    recipeWbCache = {
                        true,
                        std::move(fileKey),
                        request.processingVersion,
                        request.x3fMode,
                        request.exposureMode,
                        false,
                        0.0f,
                        0.0f
                    };
                    return RenderStatus::Unsupported;
                }
                cameraTemp = std::round(rawTemp);
                cameraTint = std::round(rawTint);
                cameraCalibrated = true;
                recipeWbCache = {
                    true,
                    std::move(fileKey),
                    request.processingVersion,
                    request.x3fMode,
                    request.exposureMode,
                    true,
                    cameraTemp,
                    cameraTint
                };
            } catch (const ProcessingCancelled&) {
                return RenderStatus::Cancelled;
            } catch (const std::bad_alloc&) {
                return RenderStatus::OutOfMemory;
            } catch (...) {
                return RenderStatus::ProcessingError;
            }
        }
    }

    result.cameraTemperature = cameraTemp;
    result.cameraTint = cameraTint;
    result.cameraCalibrated = cameraCalibrated;
    if (!request.customWb) {
        result.temperature = cameraTemp;
    }
    result.tint = std::clamp(cameraTint + request.tint * request.recipeStrength, -150.0f, 150.0f);
    result.wbMode = RenderWhiteBalanceMode::Temperature;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setPhotoEffects(const PhotoEffectsOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->photoEffects = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setHsl(const HslOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->hsl = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setToneControls(const ToneControlsOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->toneControls = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setAtmosphere(const AtmosphereOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->atmosphere = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setColorGrading(const ColorGradingOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->colorGrading = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setCameraCalibration(const CameraCalibrationOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->cameraCalibration = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setPointColor(const PointColorOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->pointColor = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setSelectiveColor(const SelectiveColorOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->selectiveColor = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setBwMixer(const BwMixerOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->bwMixer = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setSharpenV2(const SharpenV2Options& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->sharpenV2 = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setDefringe(const DefringeOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->defringe = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setFilmOptics(const FilmOpticsOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->filmOptics = options;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::setToneCurve(const ToneCurveConfig& config) {
    if (!validToneCurve(config)) return RenderStatus::InvalidArgument;
    try {
        ToneCurve curve(config);
        state_->toneCurve = std::move(curve);
        state_->channelCurves = {};
        state_->curveApplyToLuminosity = false;
        state_->parametricCurve = {};
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::setToneCurves(const ToneCurveConfig& masterConfig, const std::array<ToneCurveConfig, 3>& channelConfigs) {
    if (!validToneCurve(masterConfig) ||
        !std::all_of(channelConfigs.begin(), channelConfigs.end(),
            [](const auto& c) { return validToneCurve(c); })) {
        return RenderStatus::InvalidArgument;
    }
    try {
        ToneCurve master(masterConfig);
        std::array<ToneCurve, 3> channels = {
            ToneCurve(channelConfigs[0]),
            ToneCurve(channelConfigs[1]),
            ToneCurve(channelConfigs[2])
        };
        state_->toneCurve = std::move(master);
        state_->channelCurves = std::move(channels);
        state_->curveApplyToLuminosity = false;
        state_->parametricCurve = {};
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::setToneCurvesV2(
    const ToneCurveConfig& masterConfig,
    const std::array<ToneCurveConfig, 3>& channelConfigs,
    bool applyToLuminosity,
    const ToneCurveParametricConfig& parametric
) {
    if (!validToneCurve(masterConfig, ToneCurveEndpoints::Free) ||
        !std::all_of(channelConfigs.begin(), channelConfigs.end(),
            [](const auto& c) { return validToneCurve(c, ToneCurveEndpoints::Free); }) ||
        !parametric.valid()) {
        return RenderStatus::InvalidArgument;
    }
    try {
        ToneCurve master(masterConfig, ToneCurveEndpoints::Free);
        std::array<ToneCurve, 3> channels = {
            ToneCurve(channelConfigs[0], ToneCurveEndpoints::Free),
            ToneCurve(channelConfigs[1], ToneCurveEndpoints::Free),
            ToneCurve(channelConfigs[2], ToneCurveEndpoints::Free)
        };
        state_->toneCurve = std::move(master);
        state_->channelCurves = std::move(channels);
        state_->curveApplyToLuminosity = applyToLuminosity;
        state_->parametricCurve = parametric;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::setAiDenoiseBlend(float strength) noexcept {
    if (!std::isfinite(strength) || strength < 0.0f || strength > 1.0f) {
        return RenderStatus::InvalidArgument;
    }
    state_->aiDenoiseBlend = strength;
    return RenderStatus::Ok;
}

RenderStatus Pipeline::applyParams(const char* recipeJson) {
    if (!recipeJson || !*recipeJson) return RenderStatus::InvalidArgument;
    try {
        CanonicalEditState parsed;
        std::string error;
        if (!parseCanonicalEditState(
                recipeJson, parsed, error, {RecipeParseMode::SessionState, /*allowRasterLensCorrection=*/true}) ||
            parsed.isHdr) {
            return RenderStatus::InvalidArgument;
        }
        return applyEditState(parsed, /*preserveUnsetAiBlend=*/true);
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::applyParams(const CanonicalSdrRecipe& recipe) {
    CanonicalEditState state{};
    state.isHdr = false;
    state.schemaVersion = recipe.schemaVersion;
    state.processingVersion = recipe.processingVersion;
    state.x3fMode = recipe.x3fMode;
    state.inputPath = recipe.inputPath;
    state.rasterInput = recipe.rasterInput;
    state.outputPath = recipe.outputPath;
    state.lookPath = recipe.lookPath;
    state.exposureMode = recipe.exposureMode;
    state.exposureEv = recipe.exposureEv;
    state.brightness = recipe.brightness;
    state.whiteBalanceMode = recipe.whiteBalanceMode;
    state.temperatureKelvin = recipe.temperatureKelvin;
    state.tint = recipe.tint;
    state.lookStrength = recipe.lookStrength;
    state.contrast = recipe.contrast;
    state.saturation = recipe.saturation;
    state.highlights = recipe.highlights;
    state.shadows = recipe.shadows;
    state.sCurve = recipe.sCurve;
    state.toneCurve = recipe.toneCurve;
    state.channelCurves = recipe.channelCurves;
    state.curveApplyToLuminosity = recipe.curveApplyToLuminosity;
    state.parametricCurve = recipe.parametricCurve;
    state.toneControls = recipe.toneControls;
    state.atmosphere = recipe.atmosphere;
    state.colorGrading = recipe.colorGrading;
    state.calibration = recipe.calibration;
    state.pointColor = recipe.pointColor;
    state.selectiveColor = recipe.selectiveColor;
    state.bw = recipe.bw;
    state.sharpening = recipe.sharpening;
    state.sharpenV2 = recipe.sharpenV2;
    state.rawNoiseReduction = recipe.rawNoiseReduction;
    state.chromaDenoise = recipe.chromaDenoise;
    state.wavelet = recipe.wavelet;
    state.hsl = recipe.hsl;
    state.effects = recipe.effects;
    state.filmOptics = recipe.filmOptics;
    state.lensDistortion = recipe.lensDistortion;
    state.lensTca = recipe.lensTca;
    state.lensVignetting = recipe.lensVignetting;
    state.lensAutoCrop = recipe.lensAutoCrop;
    state.lensProfileId = recipe.lensProfileId;
    state.defringe = recipe.defringe;
    state.hasAiDenoiseBlend = recipe.hasAiDenoiseBlend;
    state.aiDenoiseBlend = recipe.aiDenoiseBlend;
    state.masterRecipe = recipe.masterRecipe;
    state.outputFormat = recipe.outputFormat;
    state.jpegQuality = recipe.jpegQuality;
    state.outputLongEdge = recipe.outputLongEdge;
    state.outputSharpening = recipe.outputSharpening;
    state.geometry = recipe.geometry;
    return applyEditState(state, /*preserveUnsetAiBlend=*/true);
}

RenderStatus Pipeline::applyEditState(const CanonicalEditState& state, bool preserveUnsetAiBlend) {
    try {
        ValidatedSdrEditState validated;
        if (!state.validateSdr(validated)) {
            return RenderStatus::InvalidArgument;
        }
        if (state.chromaDenoise != 0 && !chromaDenoiseAvailable()) {
            return RenderStatus::Unsupported;
        }
        if (validated.wavelet.active() && !waveletDenoiseAvailable()) {
            return RenderStatus::Unsupported;
        }
        LensCorrectionOptions lens{
            state.lensDistortion, state.lensTca, state.lensAutoCrop, state.lensProfileId, state.lensVignetting
        };
        if (lens.active() && !LensCorrectionDatabase::available()) {
            return RenderStatus::Unsupported;
        }

        // All validations passed; commit atomically without touching runtime/hardware/metadata config.
        std::lock_guard<std::mutex> lock(stateMutex_);
        if (state_->processingVersion != state.processingVersion) {
            fieldCaches_->dehazeAnalysis = {};
            fieldCaches_->clarityField = {};
        }
        state_->processingVersion = state.processingVersion;
        state_->x3fMode = state.x3fMode;
        fieldCaches_->x3fError.clear();
        fieldCaches_->unsupportedReason = UnsupportedReason::None;
        fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
        fieldCaches_->gpuErrorDetail.clear();
        state_->rawExposureMode = state.exposureMode;
        state_->rawNoiseReduction = state.rawNoiseReduction;
        state_->chromaDenoise = state.chromaDenoise;
        state_->waveletDenoise = validated.wavelet;
        state_->photoEffects = state.effects;
        state_->hsl = state.hsl;
        state_->toneControls = state.toneControls;
        state_->atmosphere = state.atmosphere;
        state_->colorGrading = state.colorGrading;
        state_->cameraCalibration = state.calibration;
        state_->pointColor = state.pointColor;
        state_->selectiveColor = state.selectiveColor;
        state_->bwMixer = state.bw;
        state_->sharpenV2 = state.sharpenV2;
        state_->defringe = state.defringe;
        state_->filmOptics = state.filmOptics;
        state_->toneCurve = std::move(validated.masterCurve);
        state_->channelCurves = std::move(validated.channelCurves);
        state_->curveApplyToLuminosity = state.curveApplyToLuminosity;
        state_->parametricCurve = state.parametricCurve;
        if (!preserveUnsetAiBlend || state.hasAiDenoiseBlend) {
            state_->aiDenoiseBlend = state.aiDenoiseBlend;
        }
        state_->outputSharpening = state.outputSharpening;
        if (state.rasterInput && state.whiteBalanceMode == RenderWhiteBalanceMode::Relative) {
            state_->rasterRelativeWbActive = true;
            state_->rasterRelativeTemp = state.temperatureKelvin;
            state_->rasterRelativeTint = state.tint;
        } else {
            state_->rasterRelativeWbActive = false;
            state_->rasterRelativeTemp = 6500.0f;
            state_->rasterRelativeTint = 0.0f;
        }
        state_->geometry = validated.geometry;
        fieldCaches_->geometryWidth = fieldCaches_->geometryHeight = 0;
        state_->lensCorrection = std::move(lens);
        state_->masterRecipeWb = state.masterRecipe;
        state_->committedEditState = state;
        state_->committedEditState.geometry = validated.geometry;
        state_->committedEditState.wavelet = validated.wavelet;
        state_->committedEditState.aiDenoiseBlend = state_->aiDenoiseBlend;
        if (state_->committedEditState.whiteBalanceMode == RenderWhiteBalanceMode::Camera) {
            state_->committedEditState.temperatureKelvin = 6500.0f;
            state_->committedEditState.tint = 0.0f;
        }
        state_->hasCommittedEditState = true;
        ++state_->editStateRevision;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::applyEditStateHdr(const CanonicalEditState& state) {
    try {
        std::string error;
        if (!state.validateHdr(&error)) {
            return RenderStatus::InvalidArgument;
        }
        CanonicalEditState normalized = state;
        normalized.geometry.crop_width = std::min(normalized.geometry.crop_width, 1.0f - normalized.geometry.crop_x);
        normalized.geometry.crop_height = std::min(normalized.geometry.crop_height, 1.0f - normalized.geometry.crop_y);

        std::lock_guard<std::mutex> lock(stateMutex_);
        fieldCaches_->unsupportedReason = UnsupportedReason::None;
        fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
        fieldCaches_->gpuErrorDetail.clear();
        state_->committedEditState = std::move(normalized);
        state_->hasCommittedEditState = true;
        ++state_->editStateRevision;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::applyEditStateJson(const char* editStateJson) {
    if (!editStateJson || !*editStateJson) return RenderStatus::InvalidArgument;
    try {
        CanonicalEditState parsed;
        std::string error;
        if (!parseCanonicalEditState(
                editStateJson, parsed, error, {RecipeParseMode::SessionState, /*allowRasterLensCorrection=*/true})) {
            return RenderStatus::InvalidArgument;
        }
        if (parsed.isHdr) {
            return applyEditStateHdr(parsed);
        }
        return applyEditState(parsed, /*preserveUnsetAiBlend=*/true);
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::applyEditStateBinary(const void* frameBytes, size_t byteSize) {
    if (!frameBytes || byteSize == 0) return RenderStatus::InvalidArgument;
    try {
        uint64_t expectedRev = 0;
        bool hasCommitted = false;
        CanonicalEditState baseState{};
        {
            std::lock_guard<std::mutex> lock(stateMutex_);
            expectedRev = state_->editStateRevision;
            hasCommitted = state_->hasCommittedEditState;
            if (hasCommitted) {
                baseState = state_->committedEditState;
            }
        }

        CanonicalEditState candidate{};
        tlv::FrameOp op = tlv::FrameOp::FullSnapshot;
        std::string error;
        if (!tlv::decodeEditStateBinaryFrame(
                frameBytes, byteSize, hasCommitted, baseState, candidate, op, &error)) {
            return RenderStatus::InvalidArgument;
        }

        if (candidate.isHdr) {
            if (op == tlv::FrameOp::FullSnapshot) {
                return applyEditStateHdr(candidate);
            }
            std::lock_guard<std::mutex> lock(stateMutex_);
            if (state_->editStateRevision != expectedRev) {
                CanonicalEditState rebased{};
                if (!tlv::decodeEditStateBinaryFrame(
                        frameBytes, byteSize, state_->hasCommittedEditState, state_->committedEditState,
                        rebased, op, &error)) {
                    return RenderStatus::InvalidArgument;
                }
                candidate = std::move(rebased);
            }
            fieldCaches_->unsupportedReason = UnsupportedReason::None;
            fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
            fieldCaches_->gpuErrorDetail.clear();
            state_->committedEditState = std::move(candidate);
            state_->hasCommittedEditState = true;
            ++state_->editStateRevision;
            return RenderStatus::Ok;
        }

        auto checkSdrSupport = [](const CanonicalEditState& s, ValidatedSdrEditState& validated, LensCorrectionOptions& lens) -> RenderStatus {
            if (!s.validateSdr(validated)) {
                return RenderStatus::InvalidArgument;
            }
            if (s.chromaDenoise != 0 && !chromaDenoiseAvailable()) {
                return RenderStatus::Unsupported;
            }
            if (validated.wavelet.active() && !waveletDenoiseAvailable()) {
                return RenderStatus::Unsupported;
            }
            lens = LensCorrectionOptions{
                s.lensDistortion, s.lensTca, s.lensAutoCrop, s.lensProfileId, s.lensVignetting
            };
            if (lens.active() && !LensCorrectionDatabase::available()) {
                return RenderStatus::Unsupported;
            }
            return RenderStatus::Ok;
        };

        if (op == tlv::FrameOp::FullSnapshot) {
            return applyEditState(candidate, /*preserveUnsetAiBlend=*/false);
        }

        ValidatedSdrEditState validated{};
        LensCorrectionOptions lens{};
        RenderStatus supportStatus = checkSdrSupport(candidate, validated, lens);
        if (supportStatus != RenderStatus::Ok) {
            return supportStatus;
        }

        std::lock_guard<std::mutex> lock(stateMutex_);
        if (state_->editStateRevision != expectedRev) {
            CanonicalEditState rebased{};
            if (!tlv::decodeEditStateBinaryFrame(
                    frameBytes, byteSize, state_->hasCommittedEditState, state_->committedEditState,
                    rebased, op, &error)) {
                return RenderStatus::InvalidArgument;
            }
            candidate = std::move(rebased);
            supportStatus = checkSdrSupport(candidate, validated, lens);
            if (supportStatus != RenderStatus::Ok) {
                return supportStatus;
            }
        }
        if (state_->processingVersion != candidate.processingVersion) {
            fieldCaches_->dehazeAnalysis = {};
            fieldCaches_->clarityField = {};
        }
        state_->processingVersion = candidate.processingVersion;
        state_->x3fMode = candidate.x3fMode;
        fieldCaches_->x3fError.clear();
        fieldCaches_->unsupportedReason = UnsupportedReason::None;
        fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
        fieldCaches_->gpuErrorDetail.clear();
        state_->rawExposureMode = candidate.exposureMode;
        state_->rawNoiseReduction = candidate.rawNoiseReduction;
        state_->chromaDenoise = candidate.chromaDenoise;
        state_->waveletDenoise = validated.wavelet;
        state_->photoEffects = candidate.effects;
        state_->hsl = candidate.hsl;
        state_->toneControls = candidate.toneControls;
        state_->atmosphere = candidate.atmosphere;
        state_->colorGrading = candidate.colorGrading;
        state_->cameraCalibration = candidate.calibration;
        state_->pointColor = candidate.pointColor;
        state_->selectiveColor = candidate.selectiveColor;
        state_->bwMixer = candidate.bw;
        state_->sharpenV2 = candidate.sharpenV2;
        state_->defringe = candidate.defringe;
        state_->filmOptics = candidate.filmOptics;
        state_->toneCurve = std::move(validated.masterCurve);
        state_->channelCurves = std::move(validated.channelCurves);
        state_->curveApplyToLuminosity = candidate.curveApplyToLuminosity;
        state_->parametricCurve = candidate.parametricCurve;
        state_->aiDenoiseBlend = candidate.aiDenoiseBlend;
        state_->outputSharpening = candidate.outputSharpening;
        if (candidate.rasterInput && candidate.whiteBalanceMode == RenderWhiteBalanceMode::Relative) {
            state_->rasterRelativeWbActive = true;
            state_->rasterRelativeTemp = candidate.temperatureKelvin;
            state_->rasterRelativeTint = candidate.tint;
        } else {
            state_->rasterRelativeWbActive = false;
            state_->rasterRelativeTemp = 6500.0f;
            state_->rasterRelativeTint = 0.0f;
        }
        state_->geometry = validated.geometry;
        fieldCaches_->geometryWidth = fieldCaches_->geometryHeight = 0;
        state_->lensCorrection = std::move(lens);
        state_->masterRecipeWb = candidate.masterRecipe;
        state_->committedEditState = std::move(candidate);
        state_->committedEditState.geometry = validated.geometry;
        state_->committedEditState.wavelet = validated.wavelet;
        if (state_->committedEditState.whiteBalanceMode == RenderWhiteBalanceMode::Camera) {
            state_->committedEditState.temperatureKelvin = 6500.0f;
            state_->committedEditState.tint = 0.0f;
        }
        state_->hasCommittedEditState = true;
        ++state_->editStateRevision;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (...) {
        return RenderStatus::ProcessingError;
    }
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
    if (!state_->masterRecipeWb.active || params.inputType != RenderInputType::Raw) {
        return RenderStatus::Ok;
    }
    RecipeWbRequest wbReq{};
    wbReq.inputPath = params.inputPath;
    wbReq.processingVersion = state_->processingVersion;
    wbReq.x3fMode = state_->x3fMode;
    wbReq.exposureMode = state_->rawExposureMode;
    wbReq.recipeActive = state_->masterRecipeWb.active;
    wbReq.recipeStrength = state_->masterRecipeWb.strength;
    wbReq.customWb = state_->masterRecipeWb.customWb;
    wbReq.temperature = state_->masterRecipeWb.temperatureKelvin;
    wbReq.tint = state_->masterRecipeWb.tint;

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
        state_->masterRecipeWb.uncalibratedFallback == UncalibratedWbPolicy::FallbackCamera) {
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
                editStateJson, parsed, error, {RecipeParseMode::SessionState, /*allowRasterLensCorrection=*/true}) ||
            parsed.isHdr) {
            return RenderStatus::InvalidArgument;
        }
        const RenderStatus applyStatus = applyEditState(parsed, /*preserveUnsetAiBlend=*/false);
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
    int32_t chroma = 0;
    WaveletDenoiseOptions wavelet{};
    PhotoEffectsOptions effects{};
    FilmOpticsOptions filmOptics{};
    AtmosphereOptions atmosphere{};
    GeometryOptions geometry{};
    bool masterCurveGpuSupported = true;
    bool channelCurvesGpuSupported = true;
    std::string lookPath;
    float lookStrength = 1.0f;
    std::string stateInputPath;
    bool isHdr = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        pv = state_->processingVersion;
        x3f = state_->x3fMode;
        chroma = state_->chromaDenoise;
        wavelet = state_->waveletDenoise;
        effects = state_->photoEffects;
        filmOptics = state_->filmOptics;
        atmosphere = state_->atmosphere;
        geometry = state_->geometry;
        masterCurveGpuSupported = state_->toneCurve.gpuSupported();
        channelCurvesGpuSupported = std::all_of(state_->channelCurves.begin(), state_->channelCurves.end(),
            [](const auto& curve) { return curve.gpuSupported(); });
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
                editStateJson, parsed, error, {RecipeParseMode::SessionState, /*allowRasterLensCorrection=*/true})) {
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
            chroma = parsed.chromaDenoise;
            wavelet = validated.wavelet;
            effects = parsed.effects;
            filmOptics = parsed.filmOptics;
            atmosphere = parsed.atmosphere;
            geometry = validated.geometry;
            masterCurveGpuSupported = validated.masterCurve.gpuSupported();
            channelCurvesGpuSupported =
                validated.channelCurves[0].gpuSupported() &&
                validated.channelCurves[1].gpuSupported() &&
                validated.channelCurves[2].gpuSupported();
            lookPath = std::move(parsed.lookPath);
            lookStrength = parsed.lookStrength;
            stateInputPath = std::move(parsed.inputPath);
        }
    }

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
    if (wavelet.active() || chroma != 0 || geometry.active() ||
        !masterCurveGpuSupported || !channelCurvesGpuSupported) {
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
    const bool useLook = !lookPath.empty() && clampedStrength > 0.0f;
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
    const PhotoGpuCapabilities caps = queryMetalPhotoCapabilities(gpuCheckW, gpuCheckH);
    if (!caps.compiled || !caps.ready || !caps.dimensionsSupported) {
        return RenderStatus::Ok;
    }
    if (effects.active() && !caps.supportsEffects) {
        return RenderStatus::Ok;
    }
    if (filmOptics.active() && !caps.supportsFilmOptics) {
        return RenderStatus::Ok;
    }
    if (useDcp && !caps.supportsDcp) {
        return RenderStatus::Ok;
    }
#elif defined(SONY2FUJI_ENABLE_GLES)
    if (gpuCheckW > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
        gpuCheckH > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
        static_cast<uint64_t>(gpuCheckW) * gpuCheckH > static_cast<uint64_t>(std::numeric_limits<int32_t>::max())) {
        return RenderStatus::Ok;
    }
    if (runtime_ && runtime_->glesRenderer && !runtime_->glesRenderer->isReadyForQuery()) {
        return RenderStatus::Ok;
    }
#elif defined(SONY2FUJI_ENABLE_D3D11)
    if (gpuCheckW > 65535u || gpuCheckH > 65535u || D3D11PhotoRenderer::disabledByEnvironment()) {
        return RenderStatus::Ok;
    }
    if (runtime_ && runtime_->d3dRenderer && !runtime_->d3dRenderer->isReadyForQuery()) {
        return RenderStatus::Ok;
    }
#endif

    outSupported = true;
    return RenderStatus::Ok;
#endif
}

} // namespace sony2fuji
