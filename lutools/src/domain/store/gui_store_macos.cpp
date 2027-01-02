#include "domain/store/gui_store_internal.h"
#include "domain/store/gui_store_capture_sharpening.h"
#include "domain/store/gui_store_tone_curve.h"

#include "domain/recipe/local_masks_recipe.h"
#include "sony2fuji/processing_version.h"

#include <array>
#include <unordered_map>
#include <unordered_set>

namespace sony2fuji {
namespace gui_store {

namespace {

using store::EditStoreSqlite;
using platform::StoreError;
using store::dumpCompactJson;
using store::isFiniteNumberJson;
using store::isStrictIntJson;
using store::roundDigits;

bool isDefaultEffects(const ParsedAdjustments::Effects& e) {
    return e.vignetteAmount == 0.0 && e.vignetteMidpoint == 50.0 &&
        e.vignetteRoundness == 0.0 && e.vignetteFeather == 50.0 &&
        e.vignetteHighlights == 0.0 && e.grainAmount == 0.0 &&
        e.grainSize == 25.0 && e.grainRoughness == 50.0 &&
        e.grainToneCurve == "legacy" && e.grainFormatPreset == "custom";
}

bool isDefaultLens(const ParsedAdjustments::Lens& l) {
    return !l.distortion && !l.tca && !l.vignetting && l.autoCrop &&
        !l.profileId.has_value() && l.defringePurpleAmount == 0.0 &&
        l.defringePurpleHue == 50.0 && l.defringeGreenAmount == 0.0 &&
        l.defringeGreenHue == 50.0;
}

bool isDefaultGeometry(const ParsedAdjustments::Geometry& g) {
    return g.cropX == 0.0 && g.cropY == 0.0 && g.cropWidth == 1.0 && g.cropHeight == 1.0 &&
        g.quarterTurns == 0 && !g.flipHorizontal && !g.flipVertical &&
        g.straightenDegrees == 0.0 && g.perspectiveHorizontal == 0.0 && g.perspectiveVertical == 0.0;
}

bool isDefaultHsl(const Json& hsl) {
    for (const char* axis : {"hue", "saturation", "lightness"}) {
        if (!hsl.contains(axis) || !hsl.at(axis).is_array()) return false;
        for (const auto& v : hsl.at(axis)) {
            if (v.get<double>() != 0.0) return false;
        }
    }
    return true;
}

std::pair<Json, std::unordered_set<std::string>> buildMacEditState(
    const ParsedAdjustments& adj,
    bool isRaster) {
    const std::string expModeCn =
        (adj.expModeCanonical == "preview_display") ? "preview_display" :
        (adj.expModeCanonical == "preview") ? "匹配内嵌预览" :
        (adj.expModeCanonical == "scene") ? "标准显影" : "传感器基准";
    const std::string wbModeCn = isRaster
        ? "拍摄时设置"
        : (adj.wbModeInput == "camera" ? "拍摄时设置" : "自定义");

    Json settings = {
        {"processing", {{"family", "rawlab"}, {"quality", "standard"}, {"version", adj.procVer}}},
        {"x3fMode", adj.x3fMode},
        {"exposureMode", expModeCn},
        {"exposure", adj.exposure},
        {"temperature", adj.effectiveTemp},
        {"tint", adj.effectiveTint},
        {"whiteBalanceMode", wbModeCn},
        {"strength", adj.strength},
        {"contrast", adj.contrastPct},
        {"highlights", adj.highlightsPct},
        {"shadows", adj.shadowsPct},
        {"toneCurve", adj.sCurvePct},
        {"saturation", adj.saturationPct},
        {"sharpening", adj.sharpeningPct},
        {"rawNoiseReduction", static_cast<double>(adj.rawDenoise)},
        {"aiDenoiseEnabled", adj.aiDenoiseEnabled},
        {"supportsRawNoiseReduction", !isRaster},
        {"masterRecipeSettingsVersion", adj.masterRecipeSettingsVersion},
    };
    if (adj.aiDenoiseBlend.has_value() && *adj.aiDenoiseBlend != 100.0) {
        settings["aiDenoiseBlend"] = *adj.aiDenoiseBlend;
    }
    if (adj.chromaNoiseReduction.has_value() && *adj.chromaNoiseReduction != 0) {
        settings["chromaNoiseReduction"] = static_cast<double>(*adj.chromaNoiseReduction);
    }
    if (adj.wavelet.has_value()) {
        settings["waveletNoiseReduction"] = {
            {"enabled", adj.wavelet->enabled},
            {"luma", adj.wavelet->luma},
            {"chroma", adj.wavelet->chroma},
            {"coarse", adj.wavelet->coarse},
            {"preset", adj.wavelet->preset},
        };
    }
    if (adj.hasToneControls) {
        settings["toneControls"] = {
            {"blackPoint", adj.blackPoint},
            {"whitePoint", adj.whitePoint},
            {"vibrance", adj.vibrance},
        };
    }
    if (adj.hasAtmosphere) {
        Json atm = {
            {"clarity", adj.clarity},
            {"dehaze", adj.dehaze},
        };
        if (adj.texture != 0.0) atm["texture"] = adj.texture;
        settings["atmosphere"] = std::move(atm);
    }
    if (adj.calibration.has_value()) settings["cameraCalibration"] = *adj.calibration;
    if (adj.pointColor.has_value()) settings["pointColor"] = *adj.pointColor;
    if (adj.selectiveColor.has_value()) settings["selectiveColor"] = *adj.selectiveColor;
    if (adj.bwMixer.has_value()) settings["bwMixer"] = *adj.bwMixer;
    if (adj.sharpenV2.has_value()) settings["sharpenV2"] = *adj.sharpenV2;
    if (adj.filmOptics.has_value()) settings["filmOptics"] = *adj.filmOptics;
    if (adj.opticalDiffusion.has_value()) settings["opticalDiffusion"] = *adj.opticalDiffusion;
    if (adj.filmEmulsion.has_value()) settings["filmEmulsion"] = *adj.filmEmulsion;
    if (adj.toneCurveConfig.has_value()) {
        settings["toneCurveConfig"] = *adj.toneCurveConfig;
    }
    if (adj.colorGradingCanonical.has_value()) {
        settings["colorGrading"] = *adj.colorGradingCanonical;
    }
    if (adj.hsl.has_value() && !isDefaultHsl(*adj.hsl)) {
        settings["hsl"] = *adj.hsl;
    }
    if (adj.effects.has_value() && !isDefaultEffects(*adj.effects)) {
        Json fx = {
            {"vignetteAmount", adj.effects->vignetteAmount},
            {"vignetteMidpoint", adj.effects->vignetteMidpoint},
            {"vignetteRoundness", adj.effects->vignetteRoundness},
            {"vignetteFeather", adj.effects->vignetteFeather},
            {"vignetteHighlights", adj.effects->vignetteHighlights},
            {"grainAmount", adj.effects->grainAmount},
            {"grainSize", adj.effects->grainSize},
            {"grainRoughness", adj.effects->grainRoughness},
        };
        if (adj.effects->grainToneCurve != "legacy") fx["grainToneCurve"] = adj.effects->grainToneCurve;
        if (adj.effects->grainFormatPreset != "custom") fx["grainFormatPreset"] = adj.effects->grainFormatPreset;
        settings["photoEffects"] = std::move(fx);
    }
    if (adj.lens.has_value() && !isDefaultLens(*adj.lens)) {
        Json lc = {
            {"distortion", adj.lens->distortion},
            {"tca", adj.lens->tca},
            {"vignetting", adj.lens->vignetting},
            {"autoCrop", adj.lens->autoCrop},
            {"mode", adj.lens->profileId.has_value() ? "manual" : "automatic"},
            {"profileID", adj.lens->profileId.has_value() ? Json(*adj.lens->profileId) : Json(nullptr)},
        };
        if (adj.lens->defringePurpleAmount != 0.0) lc["defringePurpleAmount"] = adj.lens->defringePurpleAmount;
        if (adj.lens->defringePurpleHue != 50.0) lc["defringePurpleHue"] = adj.lens->defringePurpleHue;
        if (adj.lens->defringeGreenAmount != 0.0) lc["defringeGreenAmount"] = adj.lens->defringeGreenAmount;
        if (adj.lens->defringeGreenHue != 50.0) lc["defringeGreenHue"] = adj.lens->defringeGreenHue;
        settings["lensCorrection"] = std::move(lc);
    }
    if (adj.geometry.has_value() && !isDefaultGeometry(*adj.geometry)) {
        settings["geometry"] = {
            {"cropX", adj.geometry->cropX},
            {"cropY", adj.geometry->cropY},
            {"cropWidth", adj.geometry->cropWidth},
            {"cropHeight", adj.geometry->cropHeight},
            {"quarterTurns", adj.geometry->quarterTurns},
            {"flipHorizontal", adj.geometry->flipHorizontal},
            {"flipVertical", adj.geometry->flipVertical},
            {"straightenDegrees", adj.geometry->straightenDegrees},
            {"perspectiveHorizontal", adj.geometry->perspectiveHorizontal},
            {"perspectiveVertical", adj.geometry->perspectiveVertical},
        };
    }
    if (adj.localMasks.has_value()) {
        settings["localMasks"] = *adj.localMasks;
    }
    if (adj.spotHeal.has_value()) {
        settings["spotHeal"] = *adj.spotHeal;
    }
    syncLocalMaskSchemaVersion(settings, "schemaVersion", "localMasks", "spotHeal", false);
    if (adj.masterRecipeId.has_value()) {
        settings["masterRecipeID"] = *adj.masterRecipeId;
    }
    if (adj.recipeOverlay.has_value()) {
        settings["recipeOverlay"] = recipeOverlayToCanonicalJson(*adj.recipeOverlay);
    }
    applyNewStoreCaptureSharpening(adj, settings, false);

    static const std::unordered_map<std::string, std::string> kKeyMap = {
        {"processing_version", "processing"},
        {"x3f_mode", "x3fMode"},
        {"exposure_mode", "exposureMode"},
        {"exposure", "exposure"},
        {"strength", "strength"},
        {"contrast", "contrast"},
        {"highlights", "highlights"},
        {"shadows", "shadows"},
        {"s_curve", "toneCurve"},
        {"saturation", "saturation"},
        {"sharpening", "sharpening"},
        {"raw_noise_reduction", "rawNoiseReduction"},
        {"master_recipe_settings_version", "masterRecipeSettingsVersion"},
        {"recipe_overlay", "recipeOverlay"},
        {"chroma_noise_reduction", "chromaNoiseReduction"},
        {"wavelet", "waveletNoiseReduction"},
        {"tone_curve", "toneCurveConfig"},
        {"color_grading", "colorGrading"},
        {"calibration", "cameraCalibration"},
        {"point_color", "pointColor"},
        {"selective_color", "selectiveColor"},
        {"bw", "bwMixer"},
        {"sharpen_v2", "sharpenV2"},
        {"film_optics", "filmOptics"},
        {"optical_diffusion", "opticalDiffusion"},
        {"film_emulsion", "filmEmulsion"},
        {"hsl", "hsl"},
        {"photo_effects", "photoEffects"},
        {"lens_correction", "lensCorrection"},
        {"geometry", "geometry"},
        {"local_masks", "localMasks"},
        {"spot_heal", "spotHeal"},
        {"ai_denoise_enabled", "aiDenoiseEnabled"},
        {"ai_denoise_blend", "aiDenoiseBlend"},
    };
    std::unordered_set<std::string> explicitKeys;
    for (const auto& [adjKey, settingsKey] : kKeyMap) {
        if ((adj.explicitInputs.count(adjKey) || adj.explicitNulls.count(adjKey)) && settings.contains(settingsKey)) {
            explicitKeys.insert(settingsKey);
        }
    }
    if (adj.hasWhiteBalanceMode) {
        explicitKeys.insert({"whiteBalanceMode", "temperature", "tint"});
    }
    if (adj.hasTemp) explicitKeys.insert("temperature");
    if (adj.hasTint) explicitKeys.insert("tint");
    if ((adj.explicitInputs.count("black_point") || adj.explicitInputs.count("white_point") || adj.explicitInputs.count("vibrance") ||
         adj.explicitNulls.count("black_point") || adj.explicitNulls.count("white_point") || adj.explicitNulls.count("vibrance")) &&
        settings.contains("toneControls")) {
        explicitKeys.insert("toneControls");
    }
    if ((adj.explicitInputs.count("clarity") || adj.explicitInputs.count("dehaze") || adj.explicitInputs.count("texture") ||
         adj.explicitNulls.count("clarity") || adj.explicitNulls.count("dehaze") || adj.explicitNulls.count("texture")) &&
        settings.contains("atmosphere")) {
        explicitKeys.insert("atmosphere");
    }
    if (explicitKeys.count("toneCurveConfig") && settings.contains("toneCurveConfig") &&
        settings.at("toneCurveConfig").value("mode", "") == "custom") {
        explicitKeys.insert("toneCurve");
    }
    if (adj.masterRecipeId.has_value()) {
        explicitKeys.insert("masterRecipeID");
    }

    Json state = {
        {"filmID", adj.filmId},
        {"masterRecipeID", adj.masterRecipeId.has_value() ? Json(*adj.masterRecipeId) : Json(nullptr)},
        {"settings", std::move(settings)},
    };
    return {std::move(state), std::move(explicitKeys)};
}


void applyMacOverlayBaseReset(
    const Json& existingSettings,
    const std::optional<std::string>& existingRecipeId,
    const ParsedAdjustments& adj,
    bool isRaster,
    Json& mergedSettings
) {
    std::optional<std::string> existingOverlayId;
    if (existingSettings.contains("recipeOverlay") && existingSettings.at("recipeOverlay").is_object() &&
        existingSettings.at("recipeOverlay").contains("id") && existingSettings.at("recipeOverlay").at("id").is_string() &&
        !existingSettings.at("recipeOverlay").at("id").get<std::string>().empty()) {
        existingOverlayId = existingSettings.at("recipeOverlay").at("id").get<std::string>();
    }
    const bool existingWasLegacy =
        existingRecipeId.has_value() && (!existingOverlayId.has_value() || *existingOverlayId != *existingRecipeId);
    const bool switchingLegacyToV6 =
        existingWasLegacy && adj.masterRecipeId.has_value() && adj.recipeOverlay.has_value();
    if (!adj.fromOriginal && !switchingLegacyToV6) return;
    auto touched = [&](const char* key) -> bool {
        return adj.explicitInputs.count(key) > 0 || adj.explicitNulls.count(key) > 0;
    };
    if (!touched("exposure")) mergedSettings["exposure"] = 0.0;
    if (!touched("highlights")) mergedSettings["highlights"] = 0.0;
    if (!touched("shadows")) mergedSettings["shadows"] = 0.0;
    if (!adj.hasWhiteBalanceMode && !adj.hasTemp && !adj.hasTint) {
        const std::string curWb = mergedSettings.contains("whiteBalanceMode") &&
            mergedSettings.at("whiteBalanceMode").is_string()
            ? mergedSettings.at("whiteBalanceMode").get<std::string>() : std::string();
        const bool keepCustomRawTemp = !adj.fromOriginal && switchingLegacyToV6 && !isRaster &&
            (curWb == "自定义" || curWb == "custom" || curWb == "temperature");
        if (keepCustomRawTemp) {
            mergedSettings["tint"] = 0.0;
        } else {
            mergedSettings["whiteBalanceMode"] = "拍摄时设置";
            mergedSettings["temperature"] = 6500.0;
            mergedSettings["tint"] = 0.0;
        }
    }
}

}

EditStoreSqlite::EditSyncBridgeUpdate buildMacBridgeUpdate(
    const EditStoreSqlite::EditSyncBridgeContext& ctx,
    const GuiStoreFileIdentity& identity,
    const ParsedAdjustments& adj,
    bool isRaster,
    bool& outHadExisting,
    Json& outFinalState) {
    const Json identityJson = {
        {"fileNumber", identity.macFileNumber},
        {"modified", identity.macModified},
        {"path", identity.path},
        {"size", identity.size},
    };
    const std::string& photoKey = identity.path;
    auto [newState, explicitKeys] = buildMacEditState(adj, isRaster);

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
    if (existingRecord.is_object() && existingRecord.contains("state") && existingRecord.at("state").is_object()) {
        const Json& existingState = existingRecord.at("state");
        const bool hasExistingSettings = existingState.contains("settings") && existingState.at("settings").is_object();
        std::optional<std::string> existingRecipeId;
        if (existingState.contains("masterRecipeID") && existingState.at("masterRecipeID").is_string() &&
            !existingState.at("masterRecipeID").get<std::string>().empty()) {
            existingRecipeId = existingState.at("masterRecipeID").get<std::string>();
        } else if (hasExistingSettings && existingState.at("settings").contains("masterRecipeID") &&
                   existingState.at("settings").at("masterRecipeID").is_string() &&
                   !existingState.at("settings").at("masterRecipeID").get<std::string>().empty()) {
            existingRecipeId = existingState.at("settings").at("masterRecipeID").get<std::string>();
        }
        std::optional<int64_t> oldProcVer;
        if (hasExistingSettings && existingState.at("settings").contains("processing") &&
            existingState.at("settings").at("processing").is_object() &&
            existingState.at("settings").at("processing").contains("version")) {
            int64_t pv = 0;
            if (isStrictIntJson(existingState.at("settings").at("processing").at("version"), pv)) oldProcVer = pv;
        }
        Json mergedSettings;
        std::optional<std::string> upgradedLutId;
        if (hasExistingSettings) {
            mergedSettings = existingState.at("settings");
            if (mergedSettings.contains("settingsVersion") &&
                mergedSettings.at("settingsVersion").is_number_integer() &&
                mergedSettings.at("settingsVersion").get<int>() == 2) {
                if (mergedSettings.contains("contrast") && isFiniteNumberJson(mergedSettings.at("contrast"))) {
                    mergedSettings["contrast"] = roundDigits((mergedSettings.at("contrast").get<double>() - 1.0) * 100.0, 4);
                }
                if (mergedSettings.contains("highlights") && isFiniteNumberJson(mergedSettings.at("highlights"))) {
                    mergedSettings["highlights"] = roundDigits(-mergedSettings.at("highlights").get<double>() * 100.0, 4);
                }
                if (mergedSettings.contains("shadows") && isFiniteNumberJson(mergedSettings.at("shadows"))) {
                    mergedSettings["shadows"] = roundDigits(mergedSettings.at("shadows").get<double>() * 100.0, 4);
                }
                if (mergedSettings.contains("toneCurve") && isFiniteNumberJson(mergedSettings.at("toneCurve"))) {
                    mergedSettings["toneCurve"] = roundDigits(mergedSettings.at("toneCurve").get<double>() * 100.0, 4);
                }
                if (mergedSettings.contains("saturation") && isFiniteNumberJson(mergedSettings.at("saturation"))) {
                    mergedSettings["saturation"] = roundDigits((mergedSettings.at("saturation").get<double>() - 1.0) * 100.0, 4);
                }
                if (mergedSettings.contains("sharpening") && isFiniteNumberJson(mergedSettings.at("sharpening"))) {
                    mergedSettings["sharpening"] = roundDigits(mergedSettings.at("sharpening").get<double>() * 100.0, 4);
                }
                if (mergedSettings.contains("exposureMode") && mergedSettings.at("exposureMode").is_string()) {
                    const std::string em = mergedSettings.at("exposureMode").get<std::string>();
                    if (em == "scene") mergedSettings["exposureMode"] = "标准显影";
                    else if (em == "preview") mergedSettings["exposureMode"] = "匹配内嵌预览";
                    else if (em == "sensor") mergedSettings["exposureMode"] = "传感器基准";
                }
                if (mergedSettings.contains("whiteBalanceMode") && mergedSettings.at("whiteBalanceMode").is_string()) {
                    const std::string wm = mergedSettings.at("whiteBalanceMode").get<std::string>();
                    if (wm == "camera") mergedSettings["whiteBalanceMode"] = "拍摄时设置";
                    else if (wm == "custom") mergedSettings["whiteBalanceMode"] = "自定义";
                }
                if (mergedSettings.contains("lutID") && mergedSettings.at("lutID").is_string() &&
                    !mergedSettings.at("lutID").get<std::string>().empty()) {
                    upgradedLutId = mergedSettings.at("lutID").get<std::string>();
                }
                mergedSettings.erase("settingsVersion");
                mergedSettings.erase("lutID");
                mergedSettings.erase("lutStrength");
                mergedSettings.erase("denoise");
                mergedSettings.erase("displayChromaDenoise");
            }
            for (const auto& [k, v] : newState.at("settings").items()) {
                if (k == "chromaNoiseReduction" || k == "toneControls" || k == "atmosphere" ||
                    k == "rawDetail" || k == "captureSharpening") {
                    continue;
                }
                // 旧记录没写曝光基准时各端按标准显影读，不能顺手补成新照片的默认值。
                if (k == "exposureMode" && !isRaster && !explicitKeys.count(k)) continue;
                if (explicitKeys.count(k) || !mergedSettings.contains(k)) {
                    mergedSettings[k] = v;
                }
            }
            auto touched = [&](const char* key) -> bool {
                return adj.explicitInputs.count(key) > 0 || adj.explicitNulls.count(key) > 0;
            };
            static const std::array<std::pair<const char*, const char*>, 20> kResetEraseKeys = {{
                {"ai_denoise_blend", "aiDenoiseBlend"},
                {"wavelet", "waveletNoiseReduction"},
                {"tone_curve", "toneCurveConfig"},
                {"color_grading", "colorGrading"},
                {"calibration", "cameraCalibration"},
                {"point_color", "pointColor"},
                {"selective_color", "selectiveColor"},
                {"bw", "bwMixer"},
                {"sharpen_v2", "sharpenV2"},
                {"film_optics", "filmOptics"},
                {"optical_diffusion", "opticalDiffusion"},
                {"film_emulsion", "filmEmulsion"},
                {"recipe_overlay", "recipeOverlay"},
                {"hsl", "hsl"},
                {"photo_effects", "photoEffects"},
                {"lens_correction", "lensCorrection"},
                {"geometry", "geometry"},
                {"local_masks", "localMasks"},
                {"spot_heal", "spotHeal"},
                {"chroma_noise_reduction", "chromaNoiseReduction"},
            }};
            for (const auto& [adjKey, settingsKey] : kResetEraseKeys) {
                if (touched(adjKey) && !newState.at("settings").contains(settingsKey)) {
                    mergedSettings.erase(settingsKey);
                }
            }
            syncLocalMaskSchemaVersion(mergedSettings, "schemaVersion", "localMasks", "spotHeal",
                                       touched("local_masks") || touched("spot_heal"));
            if (touched("black_point") || touched("white_point") || touched("vibrance")) {
                Json tc = (mergedSettings.contains("toneControls") && mergedSettings.at("toneControls").is_object())
                    ? mergedSettings.at("toneControls")
                    : Json{{"blackPoint", 0.0}, {"whitePoint", 0.0}, {"vibrance", 0.0}};
                if (touched("black_point")) tc["blackPoint"] = adj.blackPoint;
                if (touched("white_point")) tc["whitePoint"] = adj.whitePoint;
                if (touched("vibrance")) tc["vibrance"] = adj.vibrance;
                if (tc.value("blackPoint", 0.0) == 0.0 && tc.value("whitePoint", 0.0) == 0.0 && tc.value("vibrance", 0.0) == 0.0) {
                    mergedSettings.erase("toneControls");
                } else {
                    mergedSettings["toneControls"] = std::move(tc);
                }
            }
            if (touched("clarity") || touched("dehaze") || touched("texture")) {
                Json atm = (mergedSettings.contains("atmosphere") && mergedSettings.at("atmosphere").is_object())
                    ? mergedSettings.at("atmosphere")
                    : Json{{"clarity", 0.0}, {"dehaze", 0.0}};
                if (touched("clarity")) atm["clarity"] = adj.clarity;
                if (touched("dehaze")) atm["dehaze"] = adj.dehaze;
                if (touched("texture")) {
                    if (adj.texture == 0.0) atm.erase("texture");
                    else atm["texture"] = adj.texture;
                }
                if (atm.value("clarity", 0.0) == 0.0 && atm.value("dehaze", 0.0) == 0.0 && atm.value("texture", 0.0) == 0.0) {
                    mergedSettings.erase("atmosphere");
                } else {
                    mergedSettings["atmosphere"] = std::move(atm);
                }
            }
            applyMacOverlayBaseReset(existingState.at("settings"), existingRecipeId, adj, isRaster, mergedSettings);
            mergedSettings["supportsRawNoiseReduction"] = !isRaster;
        } else {
            mergedSettings = newState.at("settings");
        }

        std::optional<int64_t> newProcVer;
        if (mergedSettings.contains("processing") && mergedSettings.at("processing").is_object() &&
            mergedSettings.at("processing").contains("version")) {
            int64_t pv = 0;
            if (isStrictIntJson(mergedSettings.at("processing").at("version"), pv)) newProcVer = pv;
        }
        if (!oldProcVer.has_value() || !usesFrontEndV4(*oldProcVer) ||
            !newProcVer.has_value() || !usesFrontEndV4(*newProcVer)) {
            mergedSettings.erase("inputProfile");
        }
        mergeStoreCaptureSharpening(adj, oldProcVer, newProcVer, mergedSettings, false);
        if (ctx.hasMigrationMap && explicitKeys.count("processing") && oldProcVer != newProcVer) {
            clearMigration = true;
        }

        Json finalState = existingState;
        if (adj.masterRecipeId.has_value() && existingRecipeId != adj.masterRecipeId) {
            if (!adj.explicitInputs.count("master_recipe_settings_version")) {
                mergedSettings["masterRecipeSettingsVersion"] = adj.masterRecipeSettingsVersion;
            }
            if (!adj.recipeOverlay.has_value()) {
                mergedSettings.erase("recipeOverlay");
            }
        }
        finalState["settings"] = std::move(mergedSettings);
        if (adj.masterRecipeId.has_value()) {
            finalState["masterRecipeID"] = *adj.masterRecipeId;
            finalState["filmID"] = "";
        } else if (!adj.filmId.empty()) {
            finalState["filmID"] = adj.filmId;
            finalState["masterRecipeID"] = nullptr;
            finalState["settings"].erase("masterRecipeID");
            finalState["settings"].erase("recipeOverlay");
        } else if (upgradedLutId.has_value() &&
                   (!finalState.contains("filmID") || finalState.at("filmID").is_null() ||
                    (finalState.at("filmID").is_string() && finalState.at("filmID").get<std::string>().empty()))) {
            finalState["filmID"] = *upgradedLutId;
        }

        finalRecord = existingRecord;
        finalRecord["identity"] = identityJson;
        finalRecord["state"] = finalState;
        outFinalState = std::move(finalState);
    } else {
        validateNewStoreCaptureSharpening(adj);
        outFinalState = newState;
        finalRecord = {{"identity", identityJson}, {"state", outFinalState}};
        if (ctx.hasMigrationMap && explicitKeys.count("processing")) {
            clearMigration = true;
        }
    }

    const bool touchedRecipeOrOverlay = adj.masterRecipeId.has_value() ||
        adj.explicitNulls.count("recipe_overlay") > 0 ||
        adj.explicitInputs.count("master_recipe_settings_version") > 0;
    std::optional<std::string> finalRecipeId;
    if (outFinalState.contains("masterRecipeID") && outFinalState.at("masterRecipeID").is_string() &&
        !outFinalState.at("masterRecipeID").get<std::string>().empty()) {
        finalRecipeId = outFinalState.at("masterRecipeID").get<std::string>();
    }
    enforceFinalStoreRecipeOverlay(outFinalState.at("settings"), finalRecipeId, touchedRecipeOrOverlay, false);
    enforceMergedStoreToneCurveInvariants(outFinalState.at("settings"), false);
    finalRecord["state"] = outFinalState;

    EditStoreSqlite::EditSyncBridgeUpdate update;
    update.identityJson = dumpCompactJson(identityJson);
    update.canonicalStateJson = dumpCompactJson(outFinalState);
    update.rawRecordSlice = dumpCompactJson(finalRecord);
    update.clearMigration = clearMigration;
    update.updatedAtMs = platform::currentUnixMillis();
    return update;
}

}
}
