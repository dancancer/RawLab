#include "domain/store/gui_store_internal.h"
#include "domain/store/gui_store_capture_sharpening.h"
#include "domain/store/gui_store_tone_curve.h"

#include "domain/recipe/local_masks_recipe.h"
#include "sony2fuji/processing_version.h"

#include <array>

namespace sony2fuji {
namespace gui_store {

namespace {

using store::EditStoreSqlite;
using platform::StoreError;
using store::dumpCompactJson;
using store::isFiniteNumberJson;
using store::isStrictIntJson;
using store::roundDigits;

Json defaultWindowsEffectsJson() {
    return Json{
        {"VignetteAmount", 0.0}, {"VignetteMidpoint", 50.0}, {"VignetteRoundness", 0.0},
        {"VignetteFeather", 50.0}, {"VignetteHighlights", 0.0},
        {"GrainAmount", 0.0}, {"GrainSize", 25.0}, {"GrainRoughness", 50.0},
    };
}

Json buildWindowsEffectsJson(const ParsedAdjustments::Effects& e) {
    Json fx = {
        {"VignetteAmount", e.vignetteAmount},
        {"VignetteMidpoint", e.vignetteMidpoint},
        {"VignetteRoundness", e.vignetteRoundness},
        {"VignetteFeather", e.vignetteFeather},
        {"VignetteHighlights", e.vignetteHighlights},
        {"GrainAmount", e.grainAmount},
        {"GrainSize", e.grainSize},
        {"GrainRoughness", e.grainRoughness},
    };
    if (e.grainToneCurve != "legacy") fx["GrainToneCurve"] = e.grainToneCurve;
    if (e.grainFormatPreset != "custom") fx["GrainFormatPreset"] = e.grainFormatPreset;
    return fx;
}

Json defaultWindowsLensJson() {
    return Json{
        {"Distortion", false}, {"Tca", false}, {"AutoCrop", true}, {"Manual", false},
        {"ProfileId", nullptr}, {"FocalLength", nullptr}, {"CropFactor", nullptr}, {"Vignetting", false},
    };
}

Json buildWindowsLensJson(const ParsedAdjustments::Lens& l) {
    Json lc = {
        {"Distortion", l.distortion},
        {"Tca", l.tca},
        {"AutoCrop", l.autoCrop},
        {"Manual", l.profileId.has_value()},
        {"ProfileId", l.profileId.has_value() ? Json(*l.profileId) : Json(nullptr)},
        {"FocalLength", nullptr},
        {"CropFactor", nullptr},
        {"Vignetting", l.vignetting},
    };
    if (l.defringePurpleAmount != 0.0 || l.defringePurpleHue != 50.0 ||
        l.defringeGreenAmount != 0.0 || l.defringeGreenHue != 50.0) {
        lc["DefringePurpleAmount"] = l.defringePurpleAmount;
        lc["DefringePurpleHue"] = l.defringePurpleHue;
        lc["DefringeGreenAmount"] = l.defringeGreenAmount;
        lc["DefringeGreenHue"] = l.defringeGreenHue;
    }
    return lc;
}

Json buildWindowsWheel(const Json& w) {
    Json out = {
        {"Hue", w.at("hue").get<double>()},
        {"Saturation", w.at("saturation").get<double>()},
    };
    const double lum = w.value("luminance", 0.0);
    if (lum != 0.0) out["Luminance"] = lum;
    return out;
}

Json buildWindowsColorGrading(const Json& cg) {
    Json out = {
        {"Shadows", buildWindowsWheel(cg.at("shadows"))},
        {"Midtones", buildWindowsWheel(cg.at("midtones"))},
        {"Highlights", buildWindowsWheel(cg.at("highlights"))},
    };
    if (cg.contains("global")) {
        const Json& g = cg.at("global");
        if (g.value("hue", 0.0) != 0.0 || g.value("saturation", 0.0) != 0.0 || g.value("luminance", 0.0) != 0.0) {
            out["Global"] = buildWindowsWheel(g);
        }
    }
    const double blending = cg.value("blending", 50.0);
    if (blending != 50.0) out["Blending"] = blending;
    const double balance = cg.value("balance", 0.0);
    if (balance != 0.0) out["Balance"] = balance;
    return out;
}

std::array<double, 10> extractOrMigrateWindowsValues(const Json& existingSettings) {
    std::array<double, 10> vals = {1.0, 0.0, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0};
    if (!existingSettings.contains("Values") || !existingSettings.at("Values").is_array() ||
        existingSettings.at("Values").size() != 10) {
        return vals;
    }
    const Json& arr = existingSettings.at("Values");
    for (size_t i = 0; i < 10; ++i) {
        if (!isFiniteNumberJson(arr[i])) {
            throw StoreError(6, "output_io_error", "Invalid numeric value in Windows Values array");
        }
        vals[i] = arr[i].get<double>();
    }
    const int sv = existingSettings.value("SettingsVersion", 0);
    if (sv < 2) {
        vals[0] = vals[0] / 100.0;
        vals[4] = 1.0 + vals[4] / 100.0;
        vals[5] = -vals[5] / 100.0;
        vals[6] = vals[6] / 100.0;
        vals[7] = vals[7] / 100.0;
        vals[8] = 1.0 + vals[8] / 100.0;
        vals[9] = vals[9] / 100.0;
    }
    return vals;
}


std::optional<std::string> applyWindowsOverlayBaseReset(
    const Json& existingSettings,
    const ParsedAdjustments& adj,
    bool isRaster,
    std::array<double, 10>& vals,
    Json& mergedSettings
) {
    std::optional<std::string> existingRecipeId;
    if (existingSettings.contains("MasterRecipeID") && existingSettings.at("MasterRecipeID").is_string() &&
        !existingSettings.at("MasterRecipeID").get<std::string>().empty()) {
        existingRecipeId = existingSettings.at("MasterRecipeID").get<std::string>();
    }
    std::optional<std::string> existingOverlayId;
    if (existingSettings.contains("RecipeOverlay") && existingSettings.at("RecipeOverlay").is_object() &&
        existingSettings.at("RecipeOverlay").contains("Id") && existingSettings.at("RecipeOverlay").at("Id").is_string() &&
        !existingSettings.at("RecipeOverlay").at("Id").get<std::string>().empty()) {
        existingOverlayId = existingSettings.at("RecipeOverlay").at("Id").get<std::string>();
    }
    const bool existingWasLegacy =
        existingRecipeId.has_value() && (!existingOverlayId.has_value() || *existingOverlayId != *existingRecipeId);
    const bool switchingLegacyToV6 =
        existingWasLegacy && adj.masterRecipeId.has_value() && adj.recipeOverlay.has_value();
    if (adj.fromOriginal) {
        vals[1] = 0.0;
        vals[5] = 0.0;
        vals[6] = 0.0;
        vals[2] = 6500.0;
        vals[3] = 0.0;
        mergedSettings["CameraWhiteBalance"] = true;
    } else if (switchingLegacyToV6) {
        vals[1] = 0.0;
        vals[5] = 0.0;
        vals[6] = 0.0;
        vals[3] = 0.0;
        if (isRaster || existingSettings.value("CameraWhiteBalance", true)) {
            vals[2] = 6500.0;
            mergedSettings["CameraWhiteBalance"] = true;
        }
    }
    return existingRecipeId;
}

}

EditStoreSqlite::EditSyncBridgeUpdate buildWindowsBridgeUpdate(
    const EditStoreSqlite::EditSyncBridgeContext& ctx,
    const GuiStoreFileIdentity& identity,
    const ParsedAdjustments& adj,
    bool isRaster,
    bool& outHadExisting,
    Json& outFinalResultInfo) {
    Json identityJson = {
        {"Path", identity.path},
        {"Length", identity.size},
        {"Modified", identity.winModifiedTicks},
        {"Created", identity.winCreatedTicks},
    };
    if (!identity.winFileId.empty()) {
        identityJson["FileID"] = identity.winFileId;
    }

    const int expModeInt = (adj.expModeCanonical == "scene") ? 0 : (adj.expModeCanonical == "preview" ? 1 : adj.expModeCanonical == "preview_display" ? 3 : 2);
    const bool cameraWb = isRaster ? true : (adj.wbModeInput == "camera");
    const std::string& photoKey = identity.path;
    outHadExisting = ctx.existingRecordJson.has_value();

    Json existingRecord;
    if (outHadExisting) {
        try {
            existingRecord = Json::parse(*ctx.existingRecordJson);
        } catch (const std::exception& e) {
            throw StoreError(6, "output_io_error", std::string("Corrupt record for ") + photoKey + " in edits.json: " + e.what());
        }
    }

    Json finalRecord;
    bool clearMigration = false;
    const bool explicitProc = adj.explicitInputs.count("processing_version") > 0;
    if (existingRecord.is_object() && existingRecord.contains("Settings") && existingRecord.at("Settings").is_object()) {
        const Json& existingSettings = existingRecord.at("Settings");
        std::optional<int64_t> oldProcVer;
        if (existingSettings.contains("Processing") && existingSettings.at("Processing").is_object() &&
            existingSettings.at("Processing").contains("version")) {
            int64_t pv = 0;
            if (isStrictIntJson(existingSettings.at("Processing").at("version"), pv)) oldProcVer = pv;
        }

        Json mergedSettings = existingSettings;
        mergedSettings["SettingsVersion"] = 2;

        auto touched = [&](const char* key) -> bool {
            return adj.explicitInputs.count(key) > 0 || adj.explicitNulls.count(key) > 0;
        };
        std::array<double, 10> vals = extractOrMigrateWindowsValues(existingSettings);
        const auto existingRecipeId = applyWindowsOverlayBaseReset(existingSettings, adj, isRaster, vals, mergedSettings);
        if (touched("strength")) vals[0] = adj.strength;
        if (touched("exposure")) vals[1] = adj.exposure;
        if (adj.hasWhiteBalanceMode || adj.hasTemp) vals[2] = adj.effectiveTemp;
        if (adj.hasWhiteBalanceMode || adj.hasTint) vals[3] = adj.effectiveTint;
        if (touched("contrast")) vals[4] = 1.0 + adj.contrastPct / 100.0;
        if (touched("highlights")) vals[5] = -adj.highlightsPct / 100.0;
        if (touched("shadows")) vals[6] = adj.shadowsPct / 100.0;
        if (touched("s_curve") ||
            (adj.toneCurveConfig.has_value() && adj.toneCurveConfig->value("mode", "") == "custom")) {
            vals[7] = adj.sCurvePct / 100.0;
        }
        if (touched("saturation")) vals[8] = 1.0 + adj.saturationPct / 100.0;
        if (touched("sharpening")) vals[9] = adj.sharpeningPct / 100.0;
        mergedSettings["Values"] = Json::array({
            vals[0], vals[1], vals[2], vals[3], vals[4],
            vals[5], vals[6], vals[7], vals[8], vals[9],
        });

        if (adj.explicitInputs.count("exposure_mode") || (isRaster && !mergedSettings.contains("ExposureMode"))) {
            mergedSettings["ExposureMode"] = expModeInt;
        }
        if (adj.hasWhiteBalanceMode || !mergedSettings.contains("CameraWhiteBalance")) {
            mergedSettings["CameraWhiteBalance"] = cameraWb;
        }
        if (explicitProc || !mergedSettings.contains("Processing")) {
            mergedSettings["Processing"] = {{"family", "rawlab"}, {"version", adj.procVer}, {"quality", "standard"}};
        }
        if (adj.explicitInputs.count("x3f_mode") || !mergedSettings.contains("X3fMode")) {
            mergedSettings["X3fMode"] = adj.x3fMode;
        }
        if (touched("ai_denoise_enabled") || !mergedSettings.contains("AIDenoiseEnabled")) {
            mergedSettings["AIDenoiseEnabled"] = adj.aiDenoiseEnabled;
        }
        if (touched("ai_denoise_blend")) {
            if (!adj.aiDenoiseBlend.has_value() || *adj.aiDenoiseBlend == 100.0) mergedSettings.erase("AIDenoiseBlend");
            else mergedSettings["AIDenoiseBlend"] = *adj.aiDenoiseBlend;
        }
        if (touched("chroma_noise_reduction")) {
            mergedSettings["DisplayChromaDenoise"] = adj.chromaNoiseReduction.value_or(0);
        } else if (!mergedSettings.contains("DisplayChromaDenoise")) {
            mergedSettings["DisplayChromaDenoise"] = 0;
        }
        if (adj.wavelet.has_value()) {
            mergedSettings["Denoise"] = {
                {"Enabled", adj.wavelet->enabled},
                {"Luma", adj.wavelet->luma},
                {"Chroma", adj.wavelet->chroma},
                {"Coarse", adj.wavelet->coarse},
            };
        } else if (adj.explicitNulls.count("wavelet")) {
            mergedSettings["Denoise"] = {{"Enabled", false}, {"Luma", 0.0}, {"Chroma", 46.0}, {"Coarse", 50.0}};
        }
        if (adj.effects.has_value()) {
            mergedSettings["Effects"] = buildWindowsEffectsJson(*adj.effects);
        } else if (adj.explicitNulls.count("photo_effects")) {
            mergedSettings["Effects"] = defaultWindowsEffectsJson();
        }
        if (adj.hsl.has_value()) {
            Json hslArr = Json::array();
            for (const char* axis : {"hue", "saturation", "lightness"}) {
                for (const Json& v : adj.hsl->at(axis)) hslArr.push_back(v);
            }
            mergedSettings["Hsl"] = {{"Values", std::move(hslArr)}};
        } else if (adj.explicitNulls.count("hsl")) {
            mergedSettings["Hsl"] = {{"Values", std::vector<double>(24, 0.0)}};
        }
        if (adj.lens.has_value()) {
            mergedSettings["Lens"] = buildWindowsLensJson(*adj.lens);
        } else if (adj.explicitNulls.count("lens_correction")) {
            mergedSettings["Lens"] = defaultWindowsLensJson();
        }
        if (adj.geometry.has_value()) {
            mergedSettings["Geometry"] = {
                {"CropX", adj.geometry->cropX},
                {"CropY", adj.geometry->cropY},
                {"CropWidth", adj.geometry->cropWidth},
                {"CropHeight", adj.geometry->cropHeight},
                {"QuarterTurns", adj.geometry->quarterTurns},
                {"FlipHorizontal", adj.geometry->flipHorizontal},
                {"FlipVertical", adj.geometry->flipVertical},
                {"StraightenDegrees", adj.geometry->straightenDegrees},
                {"PerspectiveHorizontal", adj.geometry->perspectiveHorizontal},
                {"PerspectiveVertical", adj.geometry->perspectiveVertical},
            };
        } else if (adj.explicitNulls.count("geometry")) {
            mergedSettings["Geometry"] = {
                {"CropX", 0.0}, {"CropY", 0.0}, {"CropWidth", 1.0}, {"CropHeight", 1.0},
                {"QuarterTurns", 0}, {"FlipHorizontal", false}, {"FlipVertical", false},
                {"StraightenDegrees", 0.0}, {"PerspectiveHorizontal", 0.0}, {"PerspectiveVertical", 0.0},
            };
        }
        if (touched("black_point") || touched("white_point") || touched("vibrance")) {
            Json tc = (mergedSettings.contains("ToneControls") && mergedSettings.at("ToneControls").is_object())
                ? mergedSettings.at("ToneControls")
                : Json{{"BlackPoint", 0.0}, {"WhitePoint", 0.0}, {"Vibrance", 0.0}};
            if (touched("black_point")) tc["BlackPoint"] = adj.blackPoint;
            if (touched("white_point")) tc["WhitePoint"] = adj.whitePoint;
            if (touched("vibrance")) tc["Vibrance"] = adj.vibrance;
            if (tc.value("BlackPoint", 0.0) == 0.0 && tc.value("WhitePoint", 0.0) == 0.0 && tc.value("Vibrance", 0.0) == 0.0) {
                mergedSettings.erase("ToneControls");
            } else {
                mergedSettings["ToneControls"] = std::move(tc);
            }
        }
        if (touched("clarity") || touched("dehaze") || touched("texture")) {
            Json atm = (mergedSettings.contains("Atmosphere") && mergedSettings.at("Atmosphere").is_object())
                ? mergedSettings.at("Atmosphere")
                : Json{{"Clarity", 0.0}, {"Dehaze", 0.0}};
            if (touched("clarity")) atm["Clarity"] = adj.clarity;
            if (touched("dehaze")) atm["Dehaze"] = adj.dehaze;
            if (touched("texture")) atm["Texture"] = adj.texture;
            if (atm.value("Clarity", 0.0) == 0.0 && atm.value("Dehaze", 0.0) == 0.0 && atm.value("Texture", 0.0) == 0.0) {
                mergedSettings.erase("Atmosphere");
            } else {
                if (atm.value("Texture", 0.0) == 0.0) atm.erase("Texture");
                mergedSettings["Atmosphere"] = std::move(atm);
            }
        }
        auto syncOptionalBlock = [&](const char* adjKey, const char* winKey, const std::optional<Json>& value) {
            if (value.has_value()) mergedSettings[winKey] = *value;
            else if (touched(adjKey)) mergedSettings.erase(winKey);
        };
        syncOptionalBlock("calibration", "CameraCalibration", adj.calibration);
        syncOptionalBlock("point_color", "PointColor", adj.pointColor);
        syncOptionalBlock("selective_color", "SelectiveColor", adj.selectiveColor);
        syncOptionalBlock("bw", "BwMixer", adj.bwMixer);
        syncOptionalBlock("sharpen_v2", "SharpenV2", adj.sharpenV2);
        syncOptionalBlock("film_optics", "FilmOptics", adj.filmOptics);
        syncOptionalBlock("optical_diffusion", "OpticalDiffusion", adj.opticalDiffusion);
        syncOptionalBlock("film_emulsion", "FilmEmulsion", adj.filmEmulsion);
        syncOptionalBlock("local_masks", "LocalMasks", adj.localMasks);
        syncOptionalBlock("spot_heal", "SpotHeal", adj.spotHeal);
        syncLocalMaskSchemaVersion(mergedSettings, "SchemaVersion", "LocalMasks", "SpotHeal",
                                   touched("local_masks") || touched("spot_heal"));
        if (adj.colorGradingCanonical.has_value()) {
            mergedSettings["ColorGrading"] = buildWindowsColorGrading(*adj.colorGradingCanonical);
        } else if (adj.explicitNulls.count("color_grading")) {
            mergedSettings.erase("ColorGrading");
        }
        if (adj.toneCurveConfig.has_value()) {
            mergedSettings["Curve"] = *adj.toneCurveConfig;
        } else if (adj.explicitNulls.count("tone_curve")) {
            mergedSettings.erase("Curve");
        }
        if (adj.recipeOverlay.has_value()) {
            mergedSettings["RecipeOverlay"] = recipeOverlayToWindowsJson(*adj.recipeOverlay);
        } else if (adj.explicitNulls.count("recipe_overlay")) {
            mergedSettings.erase("RecipeOverlay");
        }
        if (adj.explicitInputs.count("master_recipe_settings_version") || !mergedSettings.contains("MasterRecipeSettingsVersion")) {
            mergedSettings["MasterRecipeSettingsVersion"] = adj.masterRecipeSettingsVersion;
        }

        finalRecord = existingRecord;
        finalRecord["Identity"] = identityJson;

        if (adj.masterRecipeId.has_value()) {
            const bool recipeChanged = existingRecipeId != adj.masterRecipeId;
            mergedSettings["MasterRecipeID"] = *adj.masterRecipeId;
            if (adj.explicitInputs.count("master_recipe_settings_version") || recipeChanged ||
                !mergedSettings.contains("MasterRecipeSettingsVersion")) {
                mergedSettings["MasterRecipeSettingsVersion"] = adj.masterRecipeSettingsVersion;
            }
            if (recipeChanged && !adj.recipeOverlay.has_value()) {
                mergedSettings.erase("RecipeOverlay");
            }
            finalRecord["Look"] = nullptr;
        } else if (!adj.filmId.empty()) {
            mergedSettings["MasterRecipeID"] = nullptr;
            mergedSettings.erase("RecipeOverlay");
            finalRecord["Look"] = adj.filmId;
        } else if (!finalRecord.contains("Look")) {
            finalRecord["Look"] = nullptr;
        }

        std::optional<int64_t> newProcVer;
        if (mergedSettings.contains("Processing") && mergedSettings.at("Processing").is_object() &&
            mergedSettings.at("Processing").contains("version")) {
            int64_t pv = 0;
            if (isStrictIntJson(mergedSettings.at("Processing").at("version"), pv)) newProcVer = pv;
        }
        if (!oldProcVer.has_value() || !usesFrontEndV4(*oldProcVer) ||
            !newProcVer.has_value() || !usesFrontEndV4(*newProcVer)) {
            mergedSettings.erase("InputProfile");
        }
        mergeStoreCaptureSharpening(adj, oldProcVer, newProcVer, mergedSettings, true);
        if (ctx.hasMigrationMap && explicitProc && oldProcVer != newProcVer) {
            clearMigration = true;
        }

        finalRecord["Settings"] = std::move(mergedSettings);
    } else {
        validateNewStoreCaptureSharpening(adj);
        Json settings = {
            {"Values", Json::array({
                adj.strength,
                adj.exposure,
                adj.effectiveTemp,
                adj.effectiveTint,
                1.0 + adj.contrastPct / 100.0,
                -adj.highlightsPct / 100.0,
                adj.shadowsPct / 100.0,
                adj.sCurvePct / 100.0,
                1.0 + adj.saturationPct / 100.0,
                adj.sharpeningPct / 100.0,
            })},
            {"ExposureMode", expModeInt},
            {"CameraWhiteBalance", cameraWb},
            {"AsShotTemperature", nullptr},
            {"AsShotTint", nullptr},
            {"Denoise", adj.wavelet.has_value()
                ? Json{{"Enabled", adj.wavelet->enabled}, {"Luma", adj.wavelet->luma}, {"Chroma", adj.wavelet->chroma}, {"Coarse", adj.wavelet->coarse}}
                : Json{{"Enabled", false}, {"Luma", 0.0}, {"Chroma", 46.0}, {"Coarse", 50.0}}},
            {"Effects", adj.effects.has_value()
                ? buildWindowsEffectsJson(*adj.effects)
                : defaultWindowsEffectsJson()},
            {"DisplayChromaDenoise", adj.chromaNoiseReduction.value_or(0)},
            {"MasterRecipeID", adj.masterRecipeId.has_value() ? Json(*adj.masterRecipeId) : Json(nullptr)},
            {"Lens", adj.lens.has_value()
                ? buildWindowsLensJson(*adj.lens)
                : defaultWindowsLensJson()},
            {"Geometry", adj.geometry.has_value()
                ? Json{
                    {"CropX", adj.geometry->cropX}, {"CropY", adj.geometry->cropY},
                    {"CropWidth", adj.geometry->cropWidth}, {"CropHeight", adj.geometry->cropHeight},
                    {"QuarterTurns", adj.geometry->quarterTurns}, {"FlipHorizontal", adj.geometry->flipHorizontal},
                    {"FlipVertical", adj.geometry->flipVertical}, {"StraightenDegrees", adj.geometry->straightenDegrees},
                    {"PerspectiveHorizontal", adj.geometry->perspectiveHorizontal}, {"PerspectiveVertical", adj.geometry->perspectiveVertical}}
                : Json{
                    {"CropX", 0.0}, {"CropY", 0.0}, {"CropWidth", 1.0}, {"CropHeight", 1.0},
                    {"QuarterTurns", 0}, {"FlipHorizontal", false}, {"FlipVertical", false},
                    {"StraightenDegrees", 0.0}, {"PerspectiveHorizontal", 0.0}, {"PerspectiveVertical", 0.0}}},
            {"SettingsVersion", 2},
            {"Processing", {{"family", "rawlab"}, {"version", adj.procVer}, {"quality", "standard"}}},
            {"X3fMode", adj.x3fMode},
            {"AIDenoiseEnabled", adj.aiDenoiseEnabled},
            {"MasterRecipeSettingsVersion", adj.masterRecipeSettingsVersion},
        };
        applyNewStoreCaptureSharpening(adj, settings, true);
        if (adj.aiDenoiseBlend.has_value() && *adj.aiDenoiseBlend != 100.0) {
            settings["AIDenoiseBlend"] = *adj.aiDenoiseBlend;
        }
        if (adj.hsl.has_value()) {
            Json hslArr = Json::array();
            for (const char* axis : {"hue", "saturation", "lightness"}) {
                for (const Json& v : adj.hsl->at(axis)) hslArr.push_back(v);
            }
            settings["Hsl"] = {{"Values", std::move(hslArr)}};
        } else {
            settings["Hsl"] = {{"Values", std::vector<double>(24, 0.0)}};
        }
        if (adj.hasToneControls) {
            settings["ToneControls"] = {{"BlackPoint", adj.blackPoint}, {"WhitePoint", adj.whitePoint}, {"Vibrance", adj.vibrance}};
        }
        if (adj.hasAtmosphere) {
            Json atm = {{"Clarity", adj.clarity}, {"Dehaze", adj.dehaze}};
            if (adj.texture != 0.0) atm["Texture"] = adj.texture;
            settings["Atmosphere"] = std::move(atm);
        }
        if (adj.calibration.has_value()) settings["CameraCalibration"] = *adj.calibration;
        if (adj.pointColor.has_value()) settings["PointColor"] = *adj.pointColor;
        if (adj.selectiveColor.has_value()) settings["SelectiveColor"] = *adj.selectiveColor;
        if (adj.bwMixer.has_value()) settings["BwMixer"] = *adj.bwMixer;
        if (adj.sharpenV2.has_value()) settings["SharpenV2"] = *adj.sharpenV2;
        if (adj.filmOptics.has_value()) settings["FilmOptics"] = *adj.filmOptics;
        if (adj.opticalDiffusion.has_value()) settings["OpticalDiffusion"] = *adj.opticalDiffusion;
        if (adj.filmEmulsion.has_value()) settings["FilmEmulsion"] = *adj.filmEmulsion;
        if (adj.recipeOverlay.has_value()) settings["RecipeOverlay"] = recipeOverlayToWindowsJson(*adj.recipeOverlay);
        if (adj.colorGradingCanonical.has_value()) {
            settings["ColorGrading"] = buildWindowsColorGrading(*adj.colorGradingCanonical);
        }
        if (adj.toneCurveConfig.has_value()) {
            settings["Curve"] = *adj.toneCurveConfig;
        }
        if (adj.localMasks.has_value()) settings["LocalMasks"] = *adj.localMasks;
        if (adj.spotHeal.has_value()) settings["SpotHeal"] = *adj.spotHeal;
        syncLocalMaskSchemaVersion(settings, "SchemaVersion", "LocalMasks", "SpotHeal", false);

        finalRecord = {
            {"Identity", identityJson},
            {"Settings", std::move(settings)},
            {"Look", (!adj.masterRecipeId.has_value() && !adj.filmId.empty()) ? Json(adj.filmId) : Json(nullptr)},
        };
        if (ctx.hasMigrationMap && explicitProc) {
            clearMigration = true;
        }
    }

    const bool touchedRecipeOrOverlay = adj.masterRecipeId.has_value() ||
        adj.explicitNulls.count("recipe_overlay") > 0 ||
        adj.explicitInputs.count("master_recipe_settings_version") > 0;
    const Json lookVal = finalRecord.value("Look", Json(nullptr));
    const Json masterVal = finalRecord.at("Settings").value("MasterRecipeID", Json(nullptr));
    std::optional<std::string> finalRecipeId;
    if (masterVal.is_string() && !masterVal.get<std::string>().empty()) {
        finalRecipeId = masterVal.get<std::string>();
    }
    enforceFinalStoreRecipeOverlay(finalRecord.at("Settings"), finalRecipeId, touchedRecipeOrOverlay, true);
    enforceMergedStoreToneCurveInvariants(finalRecord.at("Settings"), true);
    outFinalResultInfo = {
        {"filmID", lookVal.is_string() ? lookVal.get<std::string>() : std::string("")},
        {"masterRecipeID", masterVal},
    };

    Json canonicalState = {
        {"filmID", lookVal.is_string() ? lookVal.get<std::string>() : std::string("")},
        {"masterRecipeID", masterVal},
        {"settings", finalRecord.at("Settings")},
    };
    EditStoreSqlite::EditSyncBridgeUpdate update;
    update.identityJson = dumpCompactJson(identityJson);
    update.canonicalStateJson = dumpCompactJson(canonicalState);
    update.rawRecordSlice = dumpCompactJson(finalRecord);
    update.clearMigration = clearMigration;
    update.updatedAtMs = platform::currentUnixMillis();
    return update;
}

}
}
