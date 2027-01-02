#include "domain/recipe/edit_recipe_internal.h"
#include "domain/recipe/capture_sharpening_recipe.h"
#include "domain/recipe/master_recipe_overlay.h"

#include <algorithm>
#include <cmath>

namespace sony2fuji {

using recipe_detail::hdrStateCurveEndpoints;
using recipe_detail::isLowerHex64;

bool CanonicalEditState::validateSdr(ValidatedSdrEditState& out) const {
    if (isHdr) {
        return false;
    }
    if (!validProcessingVersion(processingVersion)) {
        return false;
    }
    if (!validTiffCompression(tiffCompression) ||
        !validExportColorSpace(exportColorSpace)) {
        return false;
    }
    if (x3fMode != X3fMode::Legacy && x3fMode != X3fMode::Normal) {
        return false;
    }
    if (hasCaptureSharpeningConflict(rawDetail, captureSharpening)) {
        return false;
    }
    const CaptureSharpeningConfig effectiveCs =
        resolveEffectiveCaptureSharpening(rawDetail, captureSharpening);
    if (!effectiveCs.isValid()) {
        return false;
    }
    if (!effectiveCs.isLegacyV4Default() && (!usesCaptureSharpening(processingVersion) || rasterInput)) {
        return false;
    }
    if (inputProfile.active()) {
        if (!usesFrontEndV4(processingVersion) || rasterInput || x3fMode == X3fMode::Normal) {
            return false;
        }
        if (inputProfile.source == CanonicalInputProfileSource::DcpFile) {
            if (inputProfile.path.empty() || !isLowerHex64(inputProfile.sha256)) {
                return false;
            }
        } else if (inputProfile.source == CanonicalInputProfileSource::DngEmbedded) {
            if (!inputProfile.path.empty() || inputProfile.dngProfileIndex > 1024u ||
                (!inputProfile.sha256.empty() && !isLowerHex64(inputProfile.sha256))) {
                return false;
            }
        } else {
            return false;
        }
    }
    if (exposureMode < RawExposureMode::Scene || exposureMode > RawExposureMode::PreviewDisplay) {
        return false;
    }
    if (!std::isfinite(exposureEv) || std::abs(exposureEv) > 20.0f ||
        !std::isfinite(brightness) || brightness <= 0.0f ||
        !std::isfinite(contrast) || contrast < 0.0f || contrast > 2.0f ||
        !std::isfinite(saturation) || saturation < 0.0f || saturation > 2.0f ||
        !std::isfinite(highlights) || highlights < -1.0f || highlights > 1.0f ||
        !std::isfinite(shadows) || shadows < -1.0f || shadows > 1.0f ||
        !std::isfinite(sCurve) || sCurve < -1.0f || sCurve > 1.0f ||
        !std::isfinite(sharpening) || sharpening < 0.0f || sharpening > 2.0f ||
        !std::isfinite(lookStrength) || lookStrength < 0.0f || lookStrength > 2.0f ||
        !std::isfinite(aiDenoiseBlend) || aiDenoiseBlend < 0.0f || aiDenoiseBlend > 1.0f ||
        aiDenoiseMode > 1 ||
        !isValidMasterRecipeOverlay(masterRecipe) ||
        rawNoiseReduction < 0 || rawNoiseReduction > 2 ||
        chromaDenoise < 0 || chromaDenoise > 2) {
        return false;
    }
    WaveletDenoiseOptions validatedWavelet = wavelet;
    validatedWavelet.processingVersion = processingVersion;
    if (!validWaveletDenoiseOptions(validatedWavelet)) {
        return false;
    }
    const auto freeCurveEndpoints = (curveAlgorithm == ToneCurveAlgorithm::HuePreserving || schemaVersion >= 18)
        ? ToneCurveEndpoints::Free
        : schemaVersion >= 17 ? ToneCurveEndpoints::FreeY : ToneCurveEndpoints::Pinned;
    if ((curveAlgorithm != ToneCurveAlgorithm::PerChannel && curveAlgorithm != ToneCurveAlgorithm::HuePreserving) ||
        !std::isfinite(curveRefineSaturation) || curveRefineSaturation < 0.0f || curveRefineSaturation > 100.0f) {
        return false;
    }
    if (curveAlgorithm == ToneCurveAlgorithm::PerChannel && curveRefineSaturation != 100.0f) {
        return false;
    }
    if (curveAlgorithm == ToneCurveAlgorithm::HuePreserving && (sCurve != 0.0f || curveApplyToLuminosity)) {
        return false;
    }
    if (!effects.valid() || !hsl.valid() || !toneControls.valid() ||
        !atmosphere.valid() || !colorGrading.valid() || !parametricCurve.valid() ||
        !calibration.valid() || !pointColor.valid() || !selectiveColor.valid() ||
        !bw.valid() || !sharpenV2.valid() || !defringe.valid() ||
        !filmOptics.valid() || !analog.valid() || !localMasks.valid() || !spotHeal.valid() ||
        outputSharpening < OutputSharpening::Off || outputSharpening > OutputSharpening::High) {
        return false;
    }
    if (!validToneCurve(toneCurve, freeCurveEndpoints, curveAlgorithm) ||
        !std::all_of(channelCurves.begin(), channelCurves.end(),
            [freeCurveEndpoints, alg = curveAlgorithm](const auto& c) {
                return validToneCurve(c, freeCurveEndpoints, alg);
            })) {
        return false;
    }
    ToneCurve validatedMasterCurve(toneCurve, freeCurveEndpoints, curveAlgorithm);
    if (validatedMasterCurve.custom() && sCurve != 0.0f) {
        return false;
    }
    std::array<ToneCurve, 3> validatedChannelCurves = {
        ToneCurve(channelCurves[0], freeCurveEndpoints, curveAlgorithm),
        ToneCurve(channelCurves[1], freeCurveEndpoints, curveAlgorithm),
        ToneCurve(channelCurves[2], freeCurveEndpoints, curveAlgorithm)
    };
    GeometryOptions validatedGeometry = geometry;
    if (!validatedGeometry.valid() || !validProfileId(lensProfileId)) {
        return false;
    }
    validatedGeometry.crop_width = std::min(validatedGeometry.crop_width, 1.0f - validatedGeometry.crop_x);
    validatedGeometry.crop_height = std::min(validatedGeometry.crop_height, 1.0f - validatedGeometry.crop_y);

    out.wavelet = validatedWavelet;
    out.masterCurve = std::move(validatedMasterCurve);
    out.channelCurves = std::move(validatedChannelCurves);
    out.geometry = validatedGeometry;
    return true;
}

bool CanonicalEditState::validateHdr(std::string* error) const {
    auto fail = [&](const char* message) {
        if (error) *error = message;
        return false;
    };
    if (!isHdr) {
        return fail("Expected HDR CanonicalEditState");
    }
    if (hdr.processingVersion < kHdrProcessingVersion ||
        hdr.processingVersion > kHdrProcessingFreeCurveXVersion) {
        return fail("Unsupported HDR processing version");
    }
    if (hdr.inputType != "hdr_raster" && hdr.inputType != "raw" && hdr.inputType != "proraw") {
        return fail("Invalid HDR input.type");
    }
    if (inputPath.find('\0') != std::string::npos ||
        outputPath.find('\0') != std::string::npos ||
        lookPath.find('\0') != std::string::npos) {
        return fail("HDR path contains NUL");
    }
    if (hdr.baseColor != HdrBaseColor::Srgb && hdr.baseColor != HdrBaseColor::DisplayP3) {
        return fail("Invalid HDR base_color");
    }
    if (outputFormat != RenderOutputFormat::JPEG &&
        outputFormat != RenderOutputFormat::PNG &&
        outputFormat != RenderOutputFormat::DNG) {
        return fail("Invalid HDR output.format");
    }
    if (jpegQuality < 1 || jpegQuality > 100 || outputLongEdge > 65535u) {
        return fail("Invalid HDR output quality or size");
    }
    if (outputSharpening < OutputSharpening::Off || outputSharpening > OutputSharpening::High) {
        return fail("Invalid HDR output sharpening");
    }
    if (!std::isfinite(exposureEv) || exposureEv < -4.0f || exposureEv > 4.0f ||
        !std::isfinite(hdr.relativeTemperature) || hdr.relativeTemperature < 2000.0f || hdr.relativeTemperature > 50000.0f ||
        !std::isfinite(hdr.relativeTint) || hdr.relativeTint < -150.0f || hdr.relativeTint > 150.0f ||
        !std::isfinite(contrast) || contrast < 0.0f || contrast > 2.0f ||
        !std::isfinite(saturation) || saturation < 0.0f || saturation > 2.0f ||
        !std::isfinite(highlights) || highlights < -1.0f || highlights > 1.0f ||
        !std::isfinite(shadows) || shadows < -1.0f || shadows > 1.0f ||
        !std::isfinite(sCurve) || sCurve < -1.0f || sCurve > 1.0f ||
        !std::isfinite(lookStrength) || lookStrength < 0.0f || lookStrength > 2.0f ||
        !std::isfinite(hdr.peakLimitEV) || hdr.peakLimitEV < 0.0f || hdr.peakLimitEV > 6.0f ||
        !std::isfinite(hdr.sdrExposureEV) || hdr.sdrExposureEV < -4.0f || hdr.sdrExposureEV > 4.0f ||
        !std::isfinite(hdr.sdrContrast) || hdr.sdrContrast < -1.0f || hdr.sdrContrast > 1.0f ||
        !std::isfinite(hdr.sdrSaturation) || hdr.sdrSaturation < -1.0f || hdr.sdrSaturation > 1.0f ||
        !std::isfinite(hdr.sharpening) || hdr.sharpening < 0.0f || hdr.sharpening > 2.0f ||
        !std::isfinite(hdr.clarity) || hdr.clarity < -1.0f || hdr.clarity > 1.0f ||
        !std::isfinite(hdr.dehaze) || hdr.dehaze < -1.0f || hdr.dehaze > 1.0f ||
        !std::isfinite(hdr.denoise) || hdr.denoise < 0.0f || hdr.denoise > 1.0f) {
        return fail("HDR numeric parameter out of range");
    }
    if (!hdr.lookSha256.empty() && !isLowerHex64(hdr.lookSha256)) {
        return fail("Invalid HDR look sha256");
    }
    if (!toneControls.valid() || !hsl.valid() || !colorGrading.valid() ||
        !parametricCurve.valid() || !effects.valid() || !geometry.valid()) {
        return fail("Invalid HDR tone, color, effects or geometry settings");
    }
    if (isHdr && (curveAlgorithm != ToneCurveAlgorithm::PerChannel || curveRefineSaturation != 100.0f)) {
        return fail("HDR CanonicalEditState does not support hue_preserving tone curves");
    }
    const auto endpoints = hdrStateCurveEndpoints(hdr.processingVersion);
    if (!validToneCurve(toneCurve, endpoints)) {
        return fail("Invalid HDR master tone curve");
    }
    if (toneCurve.mode == ToneCurveMode::Custom && sCurve != 0.0f) {
        return fail("Custom HDR tone curve conflicts with nonzero s_curve");
    }
    for (const auto& channel : channelCurves) {
        if (!validToneCurve(channel, endpoints)) {
            return fail("Invalid HDR channel tone curve");
        }
        if (hdr.processingVersion < kHdrProcessingChannelCurvesVersion &&
            channel.mode == ToneCurveMode::Custom) {
            return fail("HDR channel curves require processing_version >= 8");
        }
    }
    if (hdr.hasCameraDevelopment) {
        if (hdr.inputType != "raw") {
            return fail("HDR camera_development requires input.type raw");
        }
        const auto& dev = hdr.cameraDevelopment;
        if (dev.whiteBalance != CameraDevelopmentWbMode::AsShot &&
            dev.whiteBalance != CameraDevelopmentWbMode::Temperature) {
            return fail("Invalid HDR camera_development white_balance");
        }
        if (!std::isfinite(dev.temperature) || !std::isfinite(dev.tint) ||
            dev.tint < -150.0f || dev.tint > 150.0f) {
            return fail("Invalid HDR camera_development temperature or tint");
        }
        if (dev.whiteBalance == CameraDevelopmentWbMode::Temperature) {
            if (dev.temperature < 2000.0f || dev.temperature > 50000.0f) {
                return fail("HDR camera_development temperature out of range");
            }
        } else {
            if (dev.temperature != 0.0f && (dev.temperature < 2000.0f || dev.temperature > 50000.0f)) {
                return fail("HDR camera_development temperature out of range");
            }
        }
        if (dev.exposureReference != CameraDevelopmentExposureRef::Metadata &&
            dev.exposureReference != CameraDevelopmentExposureRef::Sensor) {
            return fail("Invalid HDR camera_development exposure_reference");
        }
        if (dev.fbddLevel > 2u) {
            return fail("Invalid HDR camera_development fbdd_level");
        }
        if (dev.lensProfileId.find('\0') != std::string::npos ||
            (!dev.lensProfileId.empty() && !validProfileId(dev.lensProfileId))) {
            return fail("Invalid HDR camera_development lens_profile_id");
        }
        if (dev.cameraProfilePath.find('\0') != std::string::npos ||
            dev.cameraProfileSha256.find('\0') != std::string::npos) {
            return fail("HDR camera_development profile path/sha256 contains NUL");
        }
        if (!dev.cameraProfilePath.empty()) {
            if (!isLowerHex64(dev.cameraProfileSha256)) {
                return fail("HDR camera_development camera_profile_sha256 must be lowercase hex SHA-256");
            }
        } else if (!dev.cameraProfileSha256.empty()) {
            return fail("HDR camera_development camera_profile_sha256 requires camera_profile_path");
        }
        if (dev.hasProcessingVersion && !validProcessingVersion(dev.processingVersion)) {
            return fail("Invalid HDR camera_development processing_version");
        }
        if (hasCaptureSharpeningConflict(dev.rawDetail, dev.captureSharpening)) {
            return fail("HDR camera_development raw_detail conflicts with capture_sharpening.enabled");
        }
        const CaptureSharpeningConfig effectiveDevCs =
            resolveEffectiveCaptureSharpening(dev.rawDetail, dev.captureSharpening);
        if (!effectiveDevCs.isValid()) {
            return fail("Invalid HDR camera_development capture_sharpening");
        }
        if (!effectiveDevCs.isLegacyV4Default() && (!dev.hasProcessingVersion || !usesCaptureSharpening(dev.processingVersion))) {
            return fail("HDR camera_development capture_sharpening/raw_detail requires processing_version >= 4");
        }
    }
    try {
        (void)toHdrRenderOptions(HDRQuality::Final, outputLongEdge, false);
    } catch (const std::exception& e) {
        return fail(e.what());
    }
    if (error) error->clear();
    return true;
}

}
