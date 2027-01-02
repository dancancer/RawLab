#include "pipeline/sdr/pipeline_state.h"

#include "domain/effects/chroma_denoise.h"
#include "domain/recipe/capture_sharpening_recipe.h"
#include "domain/recipe/master_recipe_overlay.h"
#include "domain/recipe/params_binary_tlv.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_raw_cache.h"
#include "pipeline/sdr/pipeline_viewport_cache.h"
#include "sony2fuji/sony2fuji.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace sony2fuji {

RenderStatus Pipeline::setProcessingVersion(ProcessingVersion version) {
    if (!validProcessingVersion(version)) return RenderStatus::InvalidArgument;
    if (state_->processingVersion != version) {
        fieldCaches_->dehazeAnalysis = {}; fieldCaches_->clarityField = {}; fieldCaches_->maskClarityField = {}; fieldCaches_->textureV5Field = {}; fieldCaches_->localMaskCache.reset(); fieldCaches_->waveletCache.clearRoi();
    }
    state_->processingVersion = version;
    state_->waveletDenoise.processingVersion = version;
    return RenderStatus::Ok;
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
    fieldCaches_->processingErrorDetail.clear();
    if (request.inputPath.empty() ||
        !validProcessingVersion(request.processingVersion) ||
        (request.x3fMode != X3fMode::Legacy && request.x3fMode != X3fMode::Normal) ||
        (request.exposureMode < RawExposureMode::Scene || request.exposureMode > RawExposureMode::PreviewDisplay) ||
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

    auto resolveMonochrome = [&]() {
        result.wbMode = RenderWhiteBalanceMode::Camera;
        result.temperature = 6500.0f;
        result.tint = 0.0f;
        result.cameraTemperature = 0.0f;
        result.cameraTint = 0.0f;
        result.cameraCalibrated = false;
        return RenderStatus::Ok;
    };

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
            if (recipeWbCache.monochrome) {
                return resolveMonochrome();
            }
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

                if (probe.isMonochrome()) {
                    recipeWbCache = {
                        true,
                        std::move(fileKey),
                        request.processingVersion,
                        request.x3fMode,
                        request.exposureMode,
                        false,
                        true,
                        0.0f,
                        0.0f
                    };
                    return resolveMonochrome();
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
                    false,
                    cameraTemp,
                    cameraTint
                };
            } catch (const ProcessingCancelled&) {
                return RenderStatus::Cancelled;
            } catch (const std::bad_alloc&) {
                return RenderStatus::OutOfMemory;
            } catch (const std::exception& e) {
                fieldCaches_->processingErrorDetail = std::string("resolve_recipe_wb: ") + e.what(); return RenderStatus::ProcessingError;
            } catch (...) {
                fieldCaches_->processingErrorDetail = "resolve_recipe_wb: unknown_exception"; return RenderStatus::ProcessingError;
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

RenderStatus Pipeline::setAnalog(const AnalogOptions& options) {
    if (!options.valid()) return RenderStatus::InvalidArgument;
    state_->analog = options;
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
        state_->curveAlgorithm = ToneCurveAlgorithm::PerChannel;
        state_->curveRefineSaturation = 100.0f;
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
        state_->curveAlgorithm = ToneCurveAlgorithm::PerChannel;
        state_->curveRefineSaturation = 100.0f;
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
        state_->curveAlgorithm = ToneCurveAlgorithm::PerChannel;
        state_->curveRefineSaturation = 100.0f;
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

uint8_t Pipeline::aiDenoiseMode() const noexcept {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return state_ ? state_->aiDenoiseMode : 0;
}

RenderStatus Pipeline::applyParams(const char* recipeJson) {
    if (!recipeJson || !*recipeJson) return RenderStatus::InvalidArgument;
    try {
        CanonicalEditState parsed;
        std::string error;
        if (!parseCanonicalEditState(
                recipeJson, parsed, error, {RecipeParseMode::SessionState, true}) ||
            parsed.isHdr) {
            return RenderStatus::InvalidArgument;
        }
        return applyEditState(parsed, true);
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
    state.captureSharpening = resolveEffectiveCaptureSharpening(recipe.rawDetail, recipe.captureSharpening);
    state.rawDetail = state.captureSharpening.enabled;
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
    state.curveAlgorithm = recipe.curveAlgorithm;
    state.curveRefineSaturation = recipe.curveRefineSaturation;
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
    state.analog = recipe.analog;
    state.lensDistortion = recipe.lensDistortion;
    state.lensTca = recipe.lensTca;
    state.lensVignetting = recipe.lensVignetting;
    state.lensAutoCrop = recipe.lensAutoCrop;
    state.lensProfileId = recipe.lensProfileId;
    state.defringe = recipe.defringe;
    state.hasAiDenoiseBlend = recipe.hasAiDenoiseBlend;
    state.aiDenoiseBlend = recipe.aiDenoiseBlend;
    state.hasAiDenoiseMode = recipe.hasAiDenoiseMode;
    state.aiDenoiseMode = recipe.aiDenoiseMode;
    state.masterRecipe = recipe.masterRecipe;
    state.outputFormat = recipe.outputFormat;
    state.jpegQuality = recipe.jpegQuality;
    state.tiffCompression = recipe.tiffCompression;
    state.exportColorSpace = recipe.exportColorSpace;
    state.outputLongEdge = recipe.outputLongEdge;
    state.outputSharpening = recipe.outputSharpening;
    state.geometry = recipe.geometry;
    state.localMasks = recipe.localMasks;
    state.spotHeal = recipe.spotHeal;
    state.inputProfile = recipe.inputProfile;
    return applyEditState(state, true);
}

RenderStatus Pipeline::applyEditState(const CanonicalEditState& state, bool preserveUnsetAiBlend) {
    try {
        if (!validTiffCompression(state.tiffCompression) ||
            !validExportColorSpace(state.exportColorSpace)) {
            return RenderStatus::InvalidArgument;
        }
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

        std::lock_guard<std::mutex> lock(stateMutex_);
        if (state_->processingVersion != state.processingVersion) {
            fieldCaches_->dehazeAnalysis = {}; fieldCaches_->clarityField = {}; fieldCaches_->maskClarityField = {}; fieldCaches_->textureV5Field = {}; fieldCaches_->localMaskCache.reset(); fieldCaches_->waveletCache.clearRoi();
        }
        const CaptureSharpeningConfig effCs = resolveEffectiveCaptureSharpening(state.rawDetail, state.captureSharpening);
        state_->processingVersion = state.processingVersion;
        state_->x3fMode = state.x3fMode;
        state_->captureSharpening = effCs;
        state_->rawDetail = effCs.enabled;
        state_->inputProfile = state.inputProfile;
        fieldCaches_->x3fError.clear();
        fieldCaches_->unsupportedReason = UnsupportedReason::None;
        fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
        fieldCaches_->gpuErrorDetail.clear(); fieldCaches_->processingErrorDetail.clear();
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
        state_->analog = state.analog;
        state_->localMasks = state.localMasks;
        state_->spotHeal = state.spotHeal;
        state_->toneCurve = std::move(validated.masterCurve);
        state_->channelCurves = std::move(validated.channelCurves);
        state_->curveApplyToLuminosity = state.curveApplyToLuminosity;
        state_->parametricCurve = state.parametricCurve;
        state_->curveAlgorithm = state.curveAlgorithm;
        state_->curveRefineSaturation = state.curveRefineSaturation;
        if (!preserveUnsetAiBlend || state.hasAiDenoiseBlend) {
            state_->aiDenoiseBlend = state.aiDenoiseBlend;
        }
        state_->aiDenoiseMode = state.aiDenoiseMode;
        state_->outputSharpening = state.outputSharpening;
        state_->tiffCompression = state.tiffCompression;
        state_->exportColorSpace = state.exportColorSpace;
        resolveMasterRecipeRasterWb(
            state.rasterInput, state.whiteBalanceMode, state.temperatureKelvin, state.tint, state.masterRecipe,
            state_->rasterRelativeWbActive, state_->rasterRelativeTemp, state_->rasterRelativeTint);
        state_->geometry = validated.geometry;
        fieldCaches_->geometryWidth = fieldCaches_->geometryHeight = 0;
        state_->lensCorrection = std::move(lens);
        state_->masterRecipeWb = state.masterRecipe;
        state_->committedEditState = state;
        state_->committedEditState.captureSharpening = effCs;
        state_->committedEditState.rawDetail = effCs.enabled;
        state_->committedEditState.geometry = validated.geometry;
        state_->committedEditState.wavelet = validated.wavelet;
        state_->committedEditState.aiDenoiseBlend = state_->aiDenoiseBlend;
        state_->committedEditState.aiDenoiseMode = state_->aiDenoiseMode;
        if (state_->committedEditState.whiteBalanceMode == RenderWhiteBalanceMode::Camera) {
            state_->committedEditState.temperatureKelvin = 6500.0f;
            state_->committedEditState.tint = 0.0f;
        }
        state_->hasCommittedEditState = true;
        ++state_->editStateRevision;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::exception& e) {
        fieldCaches_->processingErrorDetail = std::string("apply_edit_state: ") + e.what(); return RenderStatus::ProcessingError;
    } catch (...) {
        fieldCaches_->processingErrorDetail = "apply_edit_state: unknown_exception"; return RenderStatus::ProcessingError;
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
        fieldCaches_->gpuErrorDetail.clear(); fieldCaches_->processingErrorDetail.clear();
        state_->committedEditState = std::move(normalized);
        state_->hasCommittedEditState = true;
        ++state_->editStateRevision;
        return RenderStatus::Ok;
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::exception& e) {
        fieldCaches_->processingErrorDetail = std::string("apply_edit_state_hdr: ") + e.what(); return RenderStatus::ProcessingError;
    } catch (...) {
        fieldCaches_->processingErrorDetail = "apply_edit_state_hdr: unknown_exception"; return RenderStatus::ProcessingError;
    }
}

RenderStatus Pipeline::applyEditStateJson(const char* editStateJson) {
    if (!editStateJson || !*editStateJson) return RenderStatus::InvalidArgument;
    try {
        CanonicalEditState parsed;
        std::string error;
        if (!parseCanonicalEditState(
                editStateJson, parsed, error, {RecipeParseMode::SessionState, true})) {
            return RenderStatus::InvalidArgument;
        }
        if (parsed.isHdr) {
            return applyEditStateHdr(parsed);
        }
        return applyEditState(parsed, true);
    } catch (const std::bad_alloc&) {
        return RenderStatus::OutOfMemory;
    } catch (const std::exception& e) {
        fieldCaches_->processingErrorDetail = std::string("apply_edit_state_json: ") + e.what(); return RenderStatus::ProcessingError;
    } catch (...) {
        fieldCaches_->processingErrorDetail = "apply_edit_state_json: unknown_exception"; return RenderStatus::ProcessingError;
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
            fieldCaches_->gpuErrorDetail.clear(); fieldCaches_->processingErrorDetail.clear();
            state_->committedEditState = std::move(candidate);
            state_->hasCommittedEditState = true;
            ++state_->editStateRevision;
            return RenderStatus::Ok;
        }

        auto checkSdrSupport = [](const CanonicalEditState& s, ValidatedSdrEditState& validated, LensCorrectionOptions& lens) -> RenderStatus {
            if (!validTiffCompression(s.tiffCompression) ||
                !validExportColorSpace(s.exportColorSpace)) {
                return RenderStatus::InvalidArgument;
            }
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
            return applyEditState(candidate, false);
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
            fieldCaches_->dehazeAnalysis = {}; fieldCaches_->clarityField = {}; fieldCaches_->maskClarityField = {}; fieldCaches_->textureV5Field = {}; fieldCaches_->localMaskCache.reset(); fieldCaches_->waveletCache.clearRoi();
        }
        const CaptureSharpeningConfig effCs = resolveEffectiveCaptureSharpening(candidate.rawDetail, candidate.captureSharpening);
        state_->processingVersion = candidate.processingVersion;
        state_->x3fMode = candidate.x3fMode;
        state_->captureSharpening = effCs;
        state_->rawDetail = effCs.enabled;
        state_->inputProfile = candidate.inputProfile;
        fieldCaches_->x3fError.clear();
        fieldCaches_->unsupportedReason = UnsupportedReason::None;
        fieldCaches_->gpuFallbackReason = GpuFallbackReason::None;
        fieldCaches_->gpuErrorDetail.clear(); fieldCaches_->processingErrorDetail.clear();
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
        state_->analog = candidate.analog;
        state_->localMasks = candidate.localMasks;
        state_->spotHeal = candidate.spotHeal;
        state_->toneCurve = std::move(validated.masterCurve);
        state_->channelCurves = std::move(validated.channelCurves);
        state_->curveApplyToLuminosity = candidate.curveApplyToLuminosity; state_->parametricCurve = candidate.parametricCurve;
        state_->curveAlgorithm = candidate.curveAlgorithm; state_->curveRefineSaturation = candidate.curveRefineSaturation;
        state_->aiDenoiseBlend = candidate.aiDenoiseBlend;
        state_->aiDenoiseMode = candidate.aiDenoiseMode;
        state_->outputSharpening = candidate.outputSharpening;
        state_->tiffCompression = candidate.tiffCompression;
        state_->exportColorSpace = candidate.exportColorSpace;
        resolveMasterRecipeRasterWb(
            candidate.rasterInput, candidate.whiteBalanceMode, candidate.temperatureKelvin, candidate.tint, candidate.masterRecipe,
            state_->rasterRelativeWbActive, state_->rasterRelativeTemp, state_->rasterRelativeTint);
        state_->geometry = validated.geometry;
        fieldCaches_->geometryWidth = fieldCaches_->geometryHeight = 0;
        state_->lensCorrection = std::move(lens);
        state_->masterRecipeWb = candidate.masterRecipe;
        state_->committedEditState = std::move(candidate);
        state_->committedEditState.captureSharpening = effCs;
        state_->committedEditState.rawDetail = effCs.enabled;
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
    } catch (const std::exception& e) {
        fieldCaches_->processingErrorDetail = std::string("apply_edit_state_binary: ") + e.what(); return RenderStatus::ProcessingError;
    } catch (...) {
        fieldCaches_->processingErrorDetail = "apply_edit_state_binary: unknown_exception"; return RenderStatus::ProcessingError;
    }
}

}
