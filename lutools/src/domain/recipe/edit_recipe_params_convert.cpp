#include "domain/recipe/edit_recipe_internal.h"
#include "domain/recipe/capture_sharpening_recipe.h"
#include "domain/recipe/master_recipe_overlay.h"

#include <algorithm>
#include <stdexcept>

namespace sony2fuji {

using recipe_detail::sdrCurveEndpoints;

uint32_t hdrProcessingVersionForSchema(uint32_t schema) noexcept {
    if (schema == 6) return kHdrProcessingVersion;
    if (schema >= 8 && schema <= 13) return schema - 6u;
    if (schema == 14) return kHdrProcessingLookVersion;
    if (schema == 15) return kHdrProcessingChannelCurvesVersion;
    if (schema == 16) return kHdrProcessingV2GradingCurveVersion;
    if (schema == 19) return kHdrProcessingFreeCurveXVersion;
    return 0;
}

uint32_t schemaVersionForHdrProcessing(uint32_t processingVersion) noexcept {
    if (processingVersion == kHdrProcessingVersion) return 6u;
    if (processingVersion >= 2u && processingVersion <= 7u) return processingVersion + 6u;
    if (processingVersion == kHdrProcessingChannelCurvesVersion) return 15u;
    if (processingVersion == kHdrProcessingV2GradingCurveVersion) return 16u;
    if (processingVersion == kHdrProcessingFreeCurveXVersion) return 19u;
    return 0;
}

bool validProfileId(const std::string& id) {
    return id.size() <= 1024 &&
        !std::any_of(id.begin(), id.end(), [](unsigned char c) { return (c < 32 && c != '\n') || c == 127; });
}

RenderParams CanonicalSdrRecipe::toRenderParams() const {
    const auto freeEndpoints = (curveAlgorithm == ToneCurveAlgorithm::HuePreserving)
        ? ToneCurveEndpoints::Free
        : sdrCurveEndpoints(schemaVersion);
    RenderParams params{};
    params.inputType = rasterInput ? RenderInputType::DisplayBuffer : RenderInputType::Raw;
    params.inputPath = inputPath;
    params.lutPath = lookPath;
    params.lutStrength = lookStrength;
    params.wbMode = whiteBalanceMode;
    params.exposureEV = exposureEv;
    params.brightness = brightness;
    params.contrast = contrast;
    params.saturation = saturation;
    params.highlights = highlights;
    params.shadows = shadows;
    params.toneCurve = sCurve;
    params.sharpening = sharpening;
    params.temperature = whiteBalanceMode == RenderWhiteBalanceMode::Camera ? 6500.0f : temperatureKelvin;
    params.tint = whiteBalanceMode == RenderWhiteBalanceMode::Camera ? 0.0f : tint;
    applyMasterRecipeOverlayToRenderParams(masterRecipe, rasterInput, params);
    params.effects = effects;
    params.filmOptics = filmOptics;
    params.analog = analog;
    params.atmosphere = atmosphere;
    params.chromaDenoise = chromaDenoise;
    params.hsl = hsl;
    params.toneControls = toneControls;
    params.colorGrading = colorGrading;
    params.calibration = calibration;
    params.pointColor = pointColor;
    params.selectiveColor = selectiveColor;
    params.bw = bw;
    params.sharpenV2 = sharpenV2;
    params.defringe = defringe;
    params.localMasks = localMasks;
    params.spotHeal = spotHeal;
    params.customCurve = ToneCurve(toneCurve, freeEndpoints, curveAlgorithm);
    for (size_t i = 0; i < 3; ++i) {
        params.channelCurves[i] = ToneCurve(channelCurves[i], freeEndpoints, curveAlgorithm);
    }
    params.curveApplyToLuminosity = curveApplyToLuminosity;
    params.parametricCurve = parametricCurve;
    params.curveAlgorithm = curveAlgorithm;
    params.curveRefineSaturation = curveRefineSaturation;
    params.aiDenoiseBlend = aiDenoiseBlend;
    params.outputSharpening = outputSharpening;
    params.sizeMode = outputLongEdge ? RenderSizeMode::LimitLongEdge : RenderSizeMode::Native;
    params.longEdge = outputLongEdge;
    params.intent = RenderIntent::Final;
    params.outputTarget = RenderOutputTarget::File;
    params.outputPath = outputPath;
    params.outputFormat = outputFormat;
    params.jpegQuality = jpegQuality;
    params.tiffCompression = tiffCompression;
    params.exportColorSpace = exportColorSpace;
    return params;
}

CanonicalSdrRecipe CanonicalEditState::toCanonicalSdrRecipe() const {
    CanonicalSdrRecipe sdr{};
    sdr.schemaVersion = schemaVersion;
    sdr.processingVersion = processingVersion;
    sdr.x3fMode = x3fMode;
    sdr.captureSharpening = resolveEffectiveCaptureSharpening(rawDetail, captureSharpening);
    sdr.rawDetail = sdr.captureSharpening.enabled;
    sdr.inputPath = inputPath;
    sdr.rasterInput = rasterInput;
    sdr.outputPath = outputPath;
    sdr.lookPath = lookPath;
    sdr.exposureMode = exposureMode;
    sdr.exposureEv = exposureEv;
    sdr.brightness = brightness;
    sdr.whiteBalanceMode = whiteBalanceMode;
    sdr.temperatureKelvin = temperatureKelvin;
    sdr.tint = tint;
    sdr.lookStrength = lookStrength;
    sdr.contrast = contrast;
    sdr.saturation = saturation;
    sdr.highlights = highlights;
    sdr.shadows = shadows;
    sdr.sCurve = sCurve;
    sdr.toneCurve = toneCurve;
    sdr.channelCurves = channelCurves;
    sdr.curveApplyToLuminosity = curveApplyToLuminosity;
    sdr.parametricCurve = parametricCurve;
    sdr.curveAlgorithm = curveAlgorithm;
    sdr.curveRefineSaturation = curveRefineSaturation;
    sdr.toneControls = toneControls;
    sdr.atmosphere = atmosphere;
    sdr.colorGrading = colorGrading;
    sdr.calibration = calibration;
    sdr.pointColor = pointColor;
    sdr.selectiveColor = selectiveColor;
    sdr.bw = bw;
    sdr.sharpening = sharpening;
    sdr.sharpenV2 = sharpenV2;
    sdr.rawNoiseReduction = rawNoiseReduction;
    sdr.chromaDenoise = chromaDenoise;
    sdr.wavelet = wavelet;
    sdr.hsl = hsl;
    sdr.effects = effects;
    sdr.filmOptics = filmOptics;
    sdr.analog = analog;
    sdr.lensDistortion = lensDistortion;
    sdr.lensTca = lensTca;
    sdr.lensVignetting = lensVignetting;
    sdr.lensAutoCrop = lensAutoCrop;
    sdr.lensProfileId = lensProfileId;
    sdr.defringe = defringe;
    sdr.hasAiDenoiseBlend = hasAiDenoiseBlend;
    sdr.aiDenoiseBlend = aiDenoiseBlend;
    sdr.hasAiDenoiseMode = hasAiDenoiseMode;
    sdr.aiDenoiseMode = aiDenoiseMode;
    sdr.masterRecipe = masterRecipe;
    sdr.outputFormat = outputFormat;
    sdr.jpegQuality = jpegQuality;
    sdr.outputLongEdge = outputLongEdge;
    sdr.outputSharpening = outputSharpening;
    sdr.tiffCompression = tiffCompression;
    sdr.exportColorSpace = exportColorSpace;
    sdr.geometry = geometry;
    sdr.localMasks = localMasks;
    sdr.spotHeal = spotHeal;
    sdr.inputProfile = inputProfile;
    return sdr;
}

RenderParams CanonicalEditState::toRenderParams() const {
    return toCanonicalSdrRecipe().toRenderParams();
}

HDRRenderOptions CanonicalEditState::toHdrRenderOptions(
    HDRQuality intent,
    uint32_t longEdge,
    bool loadLook
) const {
    if (!isHdr) {
        throw std::invalid_argument("HDR render options require an HDR CanonicalEditState");
    }
    const uint32_t ver = hdr.processingVersion;
    HDRRenderOptions o{};
    o.processingVersion = ver;
    o.exposureEV = exposureEv;
    o.temperature = hdr.relativeTemperature;
    o.tint = hdr.relativeTint;
    o.contrast = (contrast - 1.0f) * 100.0f;
    o.highlights = -highlights * 100.0f;
    o.shadows = shadows * 100.0f;
    o.saturation = (saturation - 1.0f) * 100.0f;
    o.geometry = geometry;
    o.intent = intent;
    o.longEdge = longEdge != 0 ? longEdge : outputLongEdge;
    if (ver >= kHdrProcessingToneVersion) {
        o.tone.blackPoint = toneControls.blackPoint * 100.0f;
        o.tone.whitePoint = toneControls.whitePoint * 100.0f;
        o.tone.curveStrength = sCurve * 100.0f;
        o.tone.curve = toneCurve;
    }
    if (ver >= kHdrProcessingColorVersion) {
        o.color.vibrance = toneControls.vibrance * 100.0f;
        o.color.hsl = hsl;
        o.color.grading.wheels = {{
            ColorGradingWheel{colorGrading.wheels[0].hue, colorGrading.wheels[0].saturation, 0.0f},
            ColorGradingWheel{colorGrading.wheels[1].hue, colorGrading.wheels[1].saturation, 0.0f},
            ColorGradingWheel{colorGrading.wheels[2].hue, colorGrading.wheels[2].saturation, 0.0f}
        }};
    }
    if (ver >= kHdrProcessingRenditionVersion) {
        o.rendition = {
            hdr.peakLimitEV,
            hdr.sdrExposureEV,
            hdr.sdrContrast * 100.0f,
            hdr.sdrSaturation * 100.0f
        };
    }
    if (ver >= kHdrProcessingEffectsVersion) {
        o.effects = effects;
    }
    if (ver >= kHdrProcessingDetailVersion) {
        o.detail = {hdr.sharpening, hdr.clarity, hdr.dehaze, hdr.denoise};
    }
    if (ver >= kHdrProcessingLookVersion && loadLook && !lookPath.empty()) {
        o.look = hdr::loadLookResource(lookPath.c_str(), hdr.lookSha256);
        if (o.look) {
            o.lookStrength = lookStrength;
        }
    }
    if (ver >= kHdrProcessingChannelCurvesVersion) {
        o.tone.channels = channelCurves;
    }
    if (ver >= kHdrProcessingV2GradingCurveVersion) {
        o.tone.applyToLuminosity = curveApplyToLuminosity;
        o.tone.parametric = parametricCurve;
        o.outputSharpening = outputSharpening;
        o.color.grading = colorGrading;
    }
    validateHDRRenderOptions(o);
    return o;
}

hdr::CameraRawDevelopmentSpec CanonicalEditState::toCameraRawDevSpec(
    bool preview,
    uint32_t longEdge,
    ProcessingVersion defaultProcessingVersion
) const {
    hdr::CameraRawDevelopmentSpec spec{};
    spec.preview = preview;
    spec.longEdge = longEdge;
    if (isHdr && hdr.hasCameraDevelopment) {
        const auto& dev = hdr.cameraDevelopment;
        const ProcessingVersion pv = dev.hasProcessingVersion ? dev.processingVersion : defaultProcessingVersion;
        spec.processingVersion = pv;
        spec.legacySonyCrop = sony2fuji::usesLegacySonyCrop(pv);
        spec.captureSharpening = resolveEffectiveCaptureSharpening(dev.rawDetail, dev.captureSharpening);
        spec.rawDetail = spec.captureSharpening.enabled;
        spec.hasDevelopment = true;
        spec.whiteBalance = static_cast<uint32_t>(dev.whiteBalance);
        spec.exposureReference = static_cast<uint32_t>(dev.exposureReference);
        if (dev.whiteBalance == CameraDevelopmentWbMode::AsShot) {
            spec.temperature = 0.0f;
            spec.tint = 0.0f;
        } else {
            spec.temperature = dev.temperature;
            spec.tint = dev.tint;
        }
        spec.fbddLevel = dev.fbddLevel;
        spec.lensFlags = dev.lensFlags();
        spec.lensProfileId = (spec.lensFlags != 0u && !dev.lensProfileId.empty())
            ? dev.lensProfileId.c_str()
            : nullptr;
        spec.hasCameraProfile = !dev.cameraProfilePath.empty();
        spec.cameraProfilePath = spec.hasCameraProfile ? dev.cameraProfilePath.c_str() : nullptr;
        spec.cameraProfileSha256 = spec.hasCameraProfile ? dev.cameraProfileSha256.c_str() : nullptr;
        spec.useAi = dev.useAi;
    } else if (!isHdr) {
        spec.processingVersion = processingVersion;
        spec.legacySonyCrop = sony2fuji::usesLegacySonyCrop(processingVersion);
        spec.captureSharpening = resolveEffectiveCaptureSharpening(rawDetail, captureSharpening);
        spec.rawDetail = spec.captureSharpening.enabled;
    } else {
        spec.processingVersion = defaultProcessingVersion;
        spec.legacySonyCrop = sony2fuji::usesLegacySonyCrop(defaultProcessingVersion);
        spec.captureSharpening = {};
        spec.rawDetail = true;
    }
    return spec;
}

}
