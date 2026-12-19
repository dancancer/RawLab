#include "domain/store/edit_store_internal.h"

#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace sony2fuji {
namespace store {

using platform::StoreError;

// ---------------------------------------------------------------------------
// Canonicalization helpers for 4 legacy edit formats
// ---------------------------------------------------------------------------

double normalizeScalarZero(double v) {
    return v == 0.0 ? 0.0 : v;
}

std::string canonicalExposureMode(const Json& val, const std::string& fallback = "scene") {
    if (val.is_string()) {
        const std::string s = val.get<std::string>();
        if (s == "匹配内嵌预览" || s == "preview") return "preview";
        if (s == "标准显影" || s == "scene") return "scene";
        if (s == "传感器基准" || s == "sensor") return "sensor";
    } else if (val.is_number_integer()) {
        const int64_t iv = val.get<int64_t>();
        if (iv == 0) return "scene";
        if (iv == 1) return "preview";
        if (iv == 2) return "sensor";
    }
    return fallback;
}

std::string canonicalWbMode(const Json& val, const std::string& fallback = "camera") {
    if (val.is_string()) {
        const std::string s = val.get<std::string>();
        if (s == "拍摄时设置" || s == "camera") return "camera";
        if (s == "自定义" || s == "custom") return "custom";
        if (s == "auto") return "auto";
        if (s == "temperature") return "temperature";
        if (s == "relative") return "relative";
        if (s == "none") return "none";
    } else if (val.is_boolean()) {
        return val.get<bool>() ? "camera" : "custom";
    }
    return fallback;
}

std::optional<int64_t> parseUpdatedAtMs(const Json& stateObj) {
    if (!stateObj.is_object() || !stateObj.contains("updatedAt")) return std::nullopt;
    const Json& u = stateObj.at("updatedAt");
    if (!isFiniteNumberJson(u)) return std::nullopt;
    const double d = u.get<double>();
    // CFAbsoluteTime (seconds since 2001-01-01) is typically < 1e10; Unix ms is > 1e12.
    if (std::abs(d) < 1e11) {
        return static_cast<int64_t>(std::llround((d + 978307200.0) * 1000.0));
    }
    return static_cast<int64_t>(std::llround(d));
}

bool isSupportedMacOrIosSettings(const Json& settings) {
    if (!settings.is_object()) return false;
    if (settings.contains("settingsVersion")) {
        int64_t sv = 0;
        if (!isStrictIntJson(settings.at("settingsVersion"), sv) || (sv != 1 && sv != 2)) {
            return false;
        }
    }
    if (settings.contains("processing")) {
        const Json& proc = settings.at("processing");
        if (!proc.is_object()) return false;
        if (proc.contains("family") && (!proc.at("family").is_string() || proc.at("family").get<std::string>() != "rawlab")) {
            return false;
        }
        int64_t pv = 0;
        if (!proc.contains("version") || !isStrictIntJson(proc.at("version"), pv) || pv < 1 || pv > 4) {
            return false;
        }
    }
    // rawDetail 只在关闭时写成 false，必须是布尔值（与 Swift 解码一致，非布尔视为不可读）。
    // 非 v4 的 false 由规范化按开启读取（见 canonicalizeAppleState），记录仍可用。
    if (settings.contains("rawDetail") && !settings.at("rawDetail").is_boolean()) return false;
    if (settings.contains("inputProfile") && !settings.at("inputProfile").is_null() && !settings.at("inputProfile").is_object()) {
        return false;
    }
    return true;
}

bool isSupportedWindowsSettings(const Json& settings) {
    if (!settings.is_object()) return false;
    if (settings.contains("SettingsVersion")) {
        int64_t sv = 0;
        if (!isStrictIntJson(settings.at("SettingsVersion"), sv) || sv < 0 || sv > 2) {
            return false;
        }
    }
    if (settings.contains("Processing")) {
        const Json& proc = settings.at("Processing");
        if (!proc.is_object()) return false;
        if (proc.contains("family") && (!proc.at("family").is_string() || proc.at("family").get<std::string>() != "rawlab")) {
            return false;
        }
        int64_t pv = 0;
        if (!proc.contains("version") || !isStrictIntJson(proc.at("version"), pv) || pv < 1 || pv > 4) {
            return false;
        }
    }
    if (settings.contains("RawDetail") && !settings.at("RawDetail").is_boolean()) {
        return false;
    }
    if (settings.contains("InputProfile") && !settings.at("InputProfile").is_null() && !settings.at("InputProfile").is_object()) {
        return false;
    }
    if (settings.contains("Values")) {
        const Json& vals = settings.at("Values");
        if (!vals.is_array() || vals.size() != 10) return false;
        for (const auto& v : vals) {
            if (!isFiniteNumberJson(v)) return false;
        }
    }
    return true;
}

// Convert Mac/iOS PhotoEditState into canonical V2 representation + unknown slices map.
std::pair<Json, Json> canonicalizeAppleState(const Json& stateObj, bool isIos, Json* outUnknownSettings) {
    Json canonical = Json::object();
    Json unknownRecord = Json::object();
    Json unknownSettings = Json::object();

    if (stateObj.contains("filmID") && !stateObj.at("filmID").is_null()) {
        canonical["filmID"] = stateObj.at("filmID");
    } else {
        canonical["filmID"] = "";
    }
    canonical["masterRecipeID"] = stateObj.contains("masterRecipeID") ? stateObj.at("masterRecipeID") : Json(nullptr);
    if (stateObj.contains("updatedAt")) {
        canonical["updatedAt"] = stateObj.at("updatedAt");
    }
    for (const auto& kv : stateObj.items()) {
        if (kv.key() != "filmID" && kv.key() != "masterRecipeID" && kv.key() != "updatedAt" && kv.key() != "settings") {
            unknownRecord[kv.key()] = kv.value();
        }
    }

    const Json inSettings = stateObj.contains("settings") && stateObj.at("settings").is_object()
        ? stateObj.at("settings")
        : Json::object();

    enum class AppleWireFormat { CanonicalV2, LegacyIOSV1, LegacyMacV1 };
    AppleWireFormat wireFormat = AppleWireFormat::LegacyMacV1;
    std::optional<int64_t> explicitSettingsVer;
    if (inSettings.contains("settingsVersion")) {
        int64_t sv = 0;
        if (isStrictIntJson(inSettings.at("settingsVersion"), sv)) {
            explicitSettingsVer = sv;
        }
    }
    if (explicitSettingsVer.has_value() && *explicitSettingsVer == 2) {
        wireFormat = AppleWireFormat::CanonicalV2;
    } else if (inSettings.contains("lutID") || inSettings.contains("lutStrength") ||
               inSettings.contains("denoise") || inSettings.contains("displayChromaDenoise") ||
               (inSettings.contains("exposureMode") && inSettings.at("exposureMode").is_number_integer())) {
        wireFormat = AppleWireFormat::LegacyIOSV1;
    } else {
        const std::string emStr = (inSettings.contains("exposureMode") && inSettings.at("exposureMode").is_string())
            ? inSettings.at("exposureMode").get<std::string>() : "";
        const std::string wbStr = (inSettings.contains("whiteBalanceMode") && inSettings.at("whiteBalanceMode").is_string())
            ? inSettings.at("whiteBalanceMode").get<std::string>() : "";
        const bool hasMacChinese =
            (emStr == "标准显影" || emStr == "匹配内嵌预览" || emStr == "传感器基准" ||
             wbStr == "拍摄时设置" || wbStr == "自定义");
        const bool hasMacKeys =
            inSettings.contains("chromaNoiseReduction") ||
            inSettings.contains("waveletNoiseReduction") ||
            inSettings.contains("strength") ||
            inSettings.contains("asShotWhiteBalance") ||
            inSettings.contains("supportsRawNoiseReduction");
        if (hasMacChinese || hasMacKeys) {
            wireFormat = AppleWireFormat::LegacyMacV1;
        } else if (!isIos && explicitSettingsVer.has_value() && *explicitSettingsVer == 1) {
            wireFormat = AppleWireFormat::LegacyMacV1;
        } else if (wbStr == "camera" || wbStr == "custom") {
            wireFormat = AppleWireFormat::LegacyIOSV1;
        } else if (inSettings.contains("aiDenoiseEnabled")) {
            wireFormat = AppleWireFormat::LegacyMacV1;
        } else {
            wireFormat = isIos ? AppleWireFormat::LegacyIOSV1 : AppleWireFormat::LegacyMacV1;
        }
    }
    const bool isLegacyMacV1 = (wireFormat == AppleWireFormat::LegacyMacV1);

    Json s = inSettings;
    s["settingsVersion"] = 2;

    if (isLegacyMacV1) {
        if (s.contains("contrast") && isFiniteNumberJson(s.at("contrast"))) {
            s["contrast"] = normalizeScalarZero(1.0 + s.at("contrast").get<double>() / 100.0);
        }
        if (s.contains("highlights") && isFiniteNumberJson(s.at("highlights"))) {
            s["highlights"] = normalizeScalarZero(-s.at("highlights").get<double>() / 100.0);
        }
        if (s.contains("shadows") && isFiniteNumberJson(s.at("shadows"))) {
            s["shadows"] = normalizeScalarZero(s.at("shadows").get<double>() / 100.0);
        }
        if (s.contains("toneCurve") && isFiniteNumberJson(s.at("toneCurve"))) {
            s["toneCurve"] = normalizeScalarZero(s.at("toneCurve").get<double>() / 100.0);
        }
        if (s.contains("saturation") && isFiniteNumberJson(s.at("saturation"))) {
            s["saturation"] = normalizeScalarZero(1.0 + s.at("saturation").get<double>() / 100.0);
        }
        if (s.contains("sharpening") && isFiniteNumberJson(s.at("sharpening"))) {
            s["sharpening"] = normalizeScalarZero(s.at("sharpening").get<double>() / 100.0);
        }
    } else if (s.contains("lutStrength") && !s.contains("strength") && isFiniteNumberJson(s.at("lutStrength"))) {
        s["strength"] = normalizeScalarZero(s.at("lutStrength").get<double>());
    }

    if (s.contains("exposureMode")) {
        s["exposureMode"] = canonicalExposureMode(s.at("exposureMode"));
    }
    if (s.contains("whiteBalanceMode")) {
        s["whiteBalanceMode"] = canonicalWbMode(s.at("whiteBalanceMode"));
    }
    if (isLegacyMacV1 && !s.contains("masterRecipeSettingsVersion")) {
        const bool hasMasterRecipe = (canonical.contains("masterRecipeID") && canonical.at("masterRecipeID").is_string() &&
                                      !canonical.at("masterRecipeID").get<std::string>().empty()) ||
                                     (s.contains("masterRecipeID") && s.at("masterRecipeID").is_string() &&
                                      !s.at("masterRecipeID").get<std::string>().empty());
        s["masterRecipeSettingsVersion"] = hasMasterRecipe ? 2 : 3;
    }

    if (s.contains("localMasks") && s.at("localMasks").is_null()) {
        s.erase("localMasks");
    }
    if (s.contains("spotHeal") && s.at("spotHeal").is_null()) {
        s.erase("spotHeal");
    }
    if (s.contains("schemaVersion") && s.at("schemaVersion").is_null()) {
        s.erase("schemaVersion");
    }
    // 与 Swift 读取一致：rawDetail:false 只对处理 v4 有效，其他版本（含没有处理块的旧记录）按开启读取。
    // 规范状态去掉过期键，之后由规范状态写回时不会再带出；原始字节保留在 raw_bridge_slice。
    if (s.contains("rawDetail") && s.at("rawDetail").is_boolean()) {
        int64_t pv = 0;
        const bool v4 = s.contains("processing") && s.at("processing").is_object() &&
            s.at("processing").contains("version") && isStrictIntJson(s.at("processing").at("version"), pv) && pv == 4;
        if (s.at("rawDetail").get<bool>() || !v4) s.erase("rawDetail");
    }
    if (s.contains("inputProfile")) {
        int64_t pv = 0;
        const bool v4 = s.contains("processing") && s.at("processing").is_object() &&
            s.at("processing").contains("version") && isStrictIntJson(s.at("processing").at("version"), pv) && pv == 4;
        if (s.at("inputProfile").is_null() || !s.at("inputProfile").is_object() || !v4) {
            s.erase("inputProfile");
        }
    }

    static const std::unordered_set<std::string> kKnownAppleSettings = {
        "settingsVersion", "processing", "x3fMode", "rawDetail", "inputProfile", "exposureMode", "exposure",
        "temperature", "tint", "whiteBalanceMode", "asShotWhiteBalance", "strength",
        "contrast", "highlights", "shadows", "toneCurve", "saturation", "sharpening",
        "rawNoiseReduction", "chromaNoiseReduction", "displayChromaDenoise",
        "waveletNoiseReduction", "denoise", "aiDenoiseEnabled", "aiDenoiseBlend", "aiDenoiseMode",
        "hdrCameraAI", "hdr", "proRAWDecodeVersion", "toneControls", "atmosphere",
        "toneCurveConfig", "colorGrading", "hsl", "photoEffects", "lensCorrection",
        "geometry", "cameraCalibration", "pointColor", "selectiveColor", "bwMixer",
        "sharpenV2", "filmOptics", "opticalDiffusion", "filmEmulsion", "localMasks", "spotHeal", "schemaVersion",
        "supportsRawNoiseReduction", "masterRecipeID",
        "masterRecipeSettingsVersion", "lutID", "lutStrength",
    };
    for (const auto& kv : inSettings.items()) {
        if (kKnownAppleSettings.find(kv.key()) == kKnownAppleSettings.end()) {
            unknownSettings[kv.key()] = kv.value();
        }
    }

    normalizeNegativeZeroJson(s);
    canonical["settings"] = std::move(s);
    normalizeNegativeZeroJson(canonical);

    Json unknownMeta = Json::object();
    if (!unknownRecord.empty()) unknownMeta["record"] = unknownRecord;
    if (!unknownSettings.empty()) unknownMeta["settings"] = unknownSettings;
    normalizeNegativeZeroJson(unknownMeta);
    if (outUnknownSettings) {
        normalizeNegativeZeroJson(unknownSettings);
        *outUnknownSettings = unknownSettings;
    }
    return {std::move(canonical), std::move(unknownMeta)};
}

// Convert Windows PascalCase record into canonical state + unknown slices map.
std::pair<Json, Json> canonicalizeWindowsRecord(const Json& recObj) {
    Json canonical = Json::object();
    Json unknownRecord = Json::object();
    Json unknownSettings = Json::object();

    std::string filmId;
    if (recObj.contains("Look") && recObj.at("Look").is_string()) {
        filmId = recObj.at("Look").get<std::string>();
    }
    canonical["filmID"] = filmId;

    for (const auto& kv : recObj.items()) {
        if (kv.key() != "Identity" && kv.key() != "Settings" && kv.key() != "Look") {
            unknownRecord[kv.key()] = kv.value();
        }
    }

    const Json inSettings = recObj.contains("Settings") && recObj.at("Settings").is_object()
        ? recObj.at("Settings")
        : Json::object();

    canonical["masterRecipeID"] = inSettings.contains("MasterRecipeID") ? inSettings.at("MasterRecipeID") : Json(nullptr);

    std::array<double, 10> vals = {1.0, 0.0, 6500.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0};
    if (inSettings.contains("Values") && inSettings.at("Values").is_array() && inSettings.at("Values").size() == 10) {
        for (size_t i = 0; i < 10; ++i) {
            vals[i] = inSettings.at("Values")[i].get<double>();
        }
        const int sv = inSettings.value("SettingsVersion", 0);
        if (sv < 2) {
            vals[0] = vals[0] / 100.0;
            vals[4] = 1.0 + vals[4] / 100.0;
            vals[5] = -vals[5] / 100.0;
            vals[6] = vals[6] / 100.0;
            vals[7] = vals[7] / 100.0;
            vals[8] = 1.0 + vals[8] / 100.0;
            vals[9] = vals[9] / 100.0;
        }
    }

    Json s = {
        {"settingsVersion", 2},
        {"strength", normalizeScalarZero(vals[0])},
        {"exposure", normalizeScalarZero(vals[1])},
        {"temperature", normalizeScalarZero(vals[2])},
        {"tint", normalizeScalarZero(vals[3])},
        {"contrast", normalizeScalarZero(vals[4])},
        {"highlights", normalizeScalarZero(vals[5])},
        {"shadows", normalizeScalarZero(vals[6])},
        {"toneCurve", normalizeScalarZero(vals[7])},
        {"saturation", normalizeScalarZero(vals[8])},
        {"sharpening", normalizeScalarZero(vals[9])},
        {"exposureMode", canonicalExposureMode(inSettings.value("ExposureMode", Json(0)))},
        {"whiteBalanceMode", canonicalWbMode(inSettings.value("CameraWhiteBalance", Json(true)))},
    };
    if (inSettings.contains("Processing")) s["processing"] = inSettings.at("Processing");
    if (inSettings.contains("RawDetail") && inSettings.at("RawDetail").is_boolean()) {
        const bool isV4 = inSettings.contains("Processing") && inSettings.at("Processing").is_object() &&
            inSettings.at("Processing").contains("version") &&
            inSettings.at("Processing").at("version").is_number_integer() &&
            inSettings.at("Processing").at("version").get<int>() == 4;
        if (isV4 && !inSettings.at("RawDetail").get<bool>()) {
            s["rawDetail"] = false;
        }
    }
    if (inSettings.contains("InputProfile") && inSettings.at("InputProfile").is_object()) {
        const bool isV4 = inSettings.contains("Processing") && inSettings.at("Processing").is_object() &&
            inSettings.at("Processing").contains("version") &&
            inSettings.at("Processing").at("version").is_number_integer() &&
            inSettings.at("Processing").at("version").get<int>() == 4;
        if (isV4) {
            s["inputProfile"] = inSettings.at("InputProfile");
        }
    }
    if (inSettings.contains("X3fMode")) s["x3fMode"] = inSettings.at("X3fMode");
    if (inSettings.contains("AIDenoiseEnabled")) s["aiDenoiseEnabled"] = inSettings.at("AIDenoiseEnabled");
    if (inSettings.contains("AIDenoiseBlend")) s["aiDenoiseBlend"] = inSettings.at("AIDenoiseBlend");
    if (inSettings.contains("AIDenoiseMode")) s["aiDenoiseMode"] = inSettings.at("AIDenoiseMode");
    if (inSettings.contains("hdrCameraAI")) s["hdrCameraAI"] = inSettings.at("hdrCameraAI");
    if (inSettings.contains("DisplayChromaDenoise")) s["chromaNoiseReduction"] = inSettings.at("DisplayChromaDenoise");
    if (inSettings.contains("ProRAWDecodeVersion")) s["proRAWDecodeVersion"] = inSettings.at("ProRAWDecodeVersion");
    if (inSettings.contains("MasterRecipeID")) s["masterRecipeID"] = inSettings.at("MasterRecipeID");
    if (inSettings.contains("MasterRecipeSettingsVersion")) {
        s["masterRecipeSettingsVersion"] = inSettings.at("MasterRecipeSettingsVersion");
    }
    if (inSettings.contains("AsShotTemperature") && !inSettings.at("AsShotTemperature").is_null() &&
        inSettings.contains("AsShotTint") && !inSettings.at("AsShotTint").is_null()) {
        s["asShotWhiteBalance"] = {
            {"temperature", inSettings.at("AsShotTemperature")},
            {"tint", inSettings.at("AsShotTint")},
        };
    }
    if (inSettings.contains("Denoise") && inSettings.at("Denoise").is_object()) {
        const Json& d = inSettings.at("Denoise");
        s["waveletNoiseReduction"] = {
            {"enabled", d.value("Enabled", false)},
            {"luma", d.value("Luma", 0.0)},
            {"chroma", d.value("Chroma", 46.0)},
            {"coarse", d.value("Coarse", 50.0)},
        };
    }
    if (inSettings.contains("ToneControls") && inSettings.at("ToneControls").is_object()) {
        const Json& tc = inSettings.at("ToneControls");
        s["toneControls"] = {
            {"blackPoint", tc.value("BlackPoint", 0.0)},
            {"whitePoint", tc.value("WhitePoint", 0.0)},
            {"vibrance", tc.value("Vibrance", 0.0)},
        };
    }
    if (inSettings.contains("Atmosphere") && inSettings.at("Atmosphere").is_object()) {
        const Json& a = inSettings.at("Atmosphere");
        Json atm = {{"clarity", a.value("Clarity", 0.0)}, {"dehaze", a.value("Dehaze", 0.0)}};
        if (a.contains("Texture")) atm["texture"] = a.at("Texture");
        s["atmosphere"] = std::move(atm);
    }
    if (inSettings.contains("Effects") && inSettings.at("Effects").is_object()) {
        const Json& e = inSettings.at("Effects");
        Json fx = {
            {"vignetteAmount", e.value("VignetteAmount", 0.0)},
            {"vignetteMidpoint", e.value("VignetteMidpoint", 50.0)},
            {"vignetteRoundness", e.value("VignetteRoundness", 0.0)},
            {"vignetteFeather", e.value("VignetteFeather", 50.0)},
            {"vignetteHighlights", e.value("VignetteHighlights", 0.0)},
            {"grainAmount", e.value("GrainAmount", 0.0)},
            {"grainSize", e.value("GrainSize", 25.0)},
            {"grainRoughness", e.value("GrainRoughness", 50.0)},
        };
        if (e.contains("GrainToneCurve")) fx["grainToneCurve"] = e.at("GrainToneCurve");
        if (e.contains("GrainFormatPreset")) fx["grainFormatPreset"] = e.at("GrainFormatPreset");
        s["photoEffects"] = std::move(fx);
    }
    if (inSettings.contains("Lens") && inSettings.at("Lens").is_object()) {
        const Json& l = inSettings.at("Lens");
        Json lc = {
            {"distortion", l.value("Distortion", false)},
            {"tca", l.value("Tca", false)},
            {"vignetting", l.value("Vignetting", false)},
            {"autoCrop", l.value("AutoCrop", true)},
            {"mode", l.value("Manual", false) ? "manual" : "automatic"},
            {"profileID", l.contains("ProfileId") ? l.at("ProfileId") : Json(nullptr)},
        };
        for (const char* k : {"DefringePurpleAmount", "DefringePurpleHue", "DefringeGreenAmount", "DefringeGreenHue"}) {
            if (l.contains(k)) {
                std::string ck = k;
                ck[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(ck[0])));
                lc[ck] = l.at(k);
            }
        }
        s["lensCorrection"] = std::move(lc);
    }
    if (inSettings.contains("Geometry") && inSettings.at("Geometry").is_object()) {
        const Json& g = inSettings.at("Geometry");
        s["geometry"] = {
            {"cropX", g.value("CropX", 0.0)},
            {"cropY", g.value("CropY", 0.0)},
            {"cropWidth", g.value("CropWidth", 1.0)},
            {"cropHeight", g.value("CropHeight", 1.0)},
            {"quarterTurns", g.value("QuarterTurns", 0)},
            {"flipHorizontal", g.value("FlipHorizontal", false)},
            {"flipVertical", g.value("FlipVertical", false)},
            {"straightenDegrees", g.value("StraightenDegrees", 0.0)},
            {"perspectiveHorizontal", g.value("PerspectiveHorizontal", 0.0)},
            {"perspectiveVertical", g.value("PerspectiveVertical", 0.0)},
        };
    }
    if (inSettings.contains("Hsl") && inSettings.at("Hsl").is_object() &&
        inSettings.at("Hsl").contains("Values") && inSettings.at("Hsl").at("Values").is_array() &&
        inSettings.at("Hsl").at("Values").size() == 24) {
        const Json& arr = inSettings.at("Hsl").at("Values");
        Json hue = Json::array(), sat = Json::array(), lum = Json::array();
        for (size_t i = 0; i < 8; ++i) hue.push_back(arr[i]);
        for (size_t i = 8; i < 16; ++i) sat.push_back(arr[i]);
        for (size_t i = 16; i < 24; ++i) lum.push_back(arr[i]);
        s["hsl"] = {{"hue", std::move(hue)}, {"saturation", std::move(sat)}, {"lightness", std::move(lum)}};
    }
    if (inSettings.contains("Curve")) s["toneCurveConfig"] = inSettings.at("Curve");
    if (inSettings.contains("ColorGrading") && inSettings.at("ColorGrading").is_object()) {
        const Json& cg = inSettings.at("ColorGrading");
        auto convertWheel = [](const Json& w) {
            Json out = {{"hue", w.value("Hue", 0.0)}, {"saturation", w.value("Saturation", 0.0)}};
            out["luminance"] = w.value("Luminance", 0.0);
            return out;
        };
        Json cgOut = Json::object();
        if (cg.contains("Shadows")) cgOut["shadows"] = convertWheel(cg.at("Shadows"));
        if (cg.contains("Midtones")) cgOut["midtones"] = convertWheel(cg.at("Midtones"));
        if (cg.contains("Highlights")) cgOut["highlights"] = convertWheel(cg.at("Highlights"));
        if (cg.contains("Global")) cgOut["global"] = convertWheel(cg.at("Global"));
        if (cg.contains("Blending")) cgOut["blending"] = cg.at("Blending");
        if (cg.contains("Balance")) cgOut["balance"] = cg.at("Balance");
        s["colorGrading"] = std::move(cgOut);
    }
    if (inSettings.contains("CameraCalibration")) s["cameraCalibration"] = inSettings.at("CameraCalibration");
    if (inSettings.contains("PointColor")) s["pointColor"] = inSettings.at("PointColor");
    if (inSettings.contains("SelectiveColor")) s["selectiveColor"] = inSettings.at("SelectiveColor");
    if (inSettings.contains("BwMixer")) s["bwMixer"] = inSettings.at("BwMixer");
    if (inSettings.contains("SharpenV2")) s["sharpenV2"] = inSettings.at("SharpenV2");
    if (inSettings.contains("FilmOptics")) s["filmOptics"] = inSettings.at("FilmOptics");
    if (inSettings.contains("OpticalDiffusion")) s["opticalDiffusion"] = inSettings.at("OpticalDiffusion");
    if (inSettings.contains("FilmEmulsion")) s["filmEmulsion"] = inSettings.at("FilmEmulsion");
    if (inSettings.contains("LocalMasks") && !inSettings.at("LocalMasks").is_null()) {
        s["localMasks"] = inSettings.at("LocalMasks");
    }
    if (inSettings.contains("SpotHeal") && !inSettings.at("SpotHeal").is_null()) {
        s["spotHeal"] = inSettings.at("SpotHeal");
    }
    if (inSettings.contains("SchemaVersion") && !inSettings.at("SchemaVersion").is_null()) {
        s["schemaVersion"] = inSettings.at("SchemaVersion");
    }
    if (inSettings.contains("HDR")) s["hdr"] = inSettings.at("HDR");

    static const std::unordered_set<std::string> kKnownWinSettings = {
        "Values", "ExposureMode", "CameraWhiteBalance", "AsShotTemperature", "AsShotTint",
        "Denoise", "Effects", "DisplayChromaDenoise", "Hsl", "MasterRecipeID",
        "MasterRecipeSettingsVersion", "Lens", "Geometry", "HDR", "SettingsVersion",
        "Processing", "RawDetail", "InputProfile", "X3fMode", "AIDenoiseEnabled", "AIDenoiseBlend", "AIDenoiseMode", "hdrCameraAI",
        "ToneControls", "Atmosphere", "ColorGrading", "Curve", "CameraCalibration",
        "PointColor", "SelectiveColor", "BwMixer", "SharpenV2", "FilmOptics",
        "OpticalDiffusion", "FilmEmulsion", "LocalMasks", "SpotHeal", "SchemaVersion",
        "ProRAWDecodeVersion",
    };
    for (const auto& kv : inSettings.items()) {
        if (kKnownWinSettings.find(kv.key()) == kKnownWinSettings.end()) {
            unknownSettings[kv.key()] = kv.value();
        }
    }

    normalizeNegativeZeroJson(s);
    canonical["settings"] = std::move(s);
    normalizeNegativeZeroJson(canonical);

    Json unknownMeta = Json::object();
    if (!unknownRecord.empty()) unknownMeta["record"] = unknownRecord;
    if (!unknownSettings.empty()) unknownMeta["settings"] = unknownSettings;
    normalizeNegativeZeroJson(unknownMeta);
    return {std::move(canonical), std::move(unknownMeta)};
}

// Convert Android structured v2:/v3: or legacy CSV (11/15/24/49 floats) + legacy suffixes
std::pair<Json, Json> canonicalizeAndroidPropertiesRecord(const std::unordered_map<std::string, std::string>& fields) {
    auto valIt = fields.find("values");
    if (valIt == fields.end()) {
        throw StoreError(6, "output_io_error", "Missing edit record values");
    }
    const std::string& encoded = valIt->second;

    if (encoded.rfind("v2:", 0) == 0 || encoded.rfind("v3:", 0) == 0) {
        for (const auto& kv : fields) {
            if (kv.first != "values") {
                throw StoreError(6, "output_io_error", "Conflicting structured edit fields");
            }
        }
        const int version = (encoded[1] == '3') ? 3 : 2;
        const std::string jsonBody = encoded.substr(3);
        const Json root = parseStrictJsonObject(jsonBody, 6, "output_io_error");
        if (!root.contains("format") || !root.at("format").is_string() ||
            root.at("format").get<std::string>() != "photo_edit" ||
            !root.contains("version") || !root.at("version").is_number_integer() ||
            root.at("version").get<int>() != version ||
            !root.contains("settings") || !root.at("settings").is_object()) {
            throw StoreError(6, "output_io_error", "Invalid structured Android settings envelope");
        }
        const Json& sIn = root.at("settings");
        for (const char* req : {"film", "strength", "exposure", "exposureMode", "highlights",
                                "shadows", "contrast", "toneCurve", "saturation", "sharpening",
                                "customWb", "temperature", "tint", "recipeID",
                                "displayChromaDenoise", "hsl", "tone", "denoise",
                                "effects", "lens", "geometry", "processing"}) {
            if (!sIn.contains(req)) {
                throw StoreError(6, "output_io_error", std::string("Missing Android structured setting: ") + req);
            }
        }
        if (!sIn.at("film").is_string() || !sIn.at("customWb").is_boolean() ||
            !sIn.at("hsl").is_array() || sIn.at("hsl").size() != 24 ||
            !sIn.at("tone").is_object() || !sIn.at("denoise").is_object() ||
            !sIn.at("effects").is_object() || !sIn.at("lens").is_object() ||
            !sIn.at("geometry").is_object() || !sIn.at("processing").is_object()) {
            throw StoreError(6, "output_io_error", "Invalid Android structured setting types");
        }
        const Json& proc = sIn.at("processing");
        int64_t procVer = 0;
        if (!proc.contains("version") || !isStrictIntJson(proc.at("version"), procVer) || procVer < 1 || procVer > 4) {
            throw StoreError(6, "output_io_error", "Unsupported Android processing version");
        }

        double highlights = sIn.at("highlights").get<double>();
        double contrast = sIn.at("contrast").get<double>();
        double saturation = sIn.at("saturation").get<double>();
        if (version == 2) {
            highlights = normalizeScalarZero(-highlights);
            contrast = normalizeScalarZero(1.0 + contrast);
            saturation = normalizeScalarZero(1.0 + saturation);
        }

        const Json& hslArr = sIn.at("hsl");
        Json hue = Json::array(), sat = Json::array(), lum = Json::array();
        for (size_t i = 0; i < 8; ++i) hue.push_back(hslArr[i]);
        for (size_t i = 8; i < 16; ++i) sat.push_back(hslArr[i]);
        for (size_t i = 16; i < 24; ++i) lum.push_back(hslArr[i]);

        Json s = {
            {"settingsVersion", 2},
            {"strength", sIn.at("strength")},
            {"exposure", sIn.at("exposure")},
            {"exposureMode", canonicalExposureMode(sIn.at("exposureMode"))},
            {"highlights", highlights},
            {"shadows", sIn.at("shadows")},
            {"contrast", contrast},
            {"toneCurve", sIn.at("toneCurve")},
            {"saturation", saturation},
            {"sharpening", sIn.at("sharpening")},
            {"whiteBalanceMode", sIn.at("customWb").get<bool>() ? "custom" : "camera"},
            {"temperature", sIn.at("temperature")},
            {"tint", sIn.at("tint")},
            {"chromaNoiseReduction", sIn.at("displayChromaDenoise")},
            {"masterRecipeID", sIn.at("recipeID")},
            {"masterRecipeSettingsVersion", sIn.value("masterRecipeSettingsVersion", 3)},
            {"hsl", {{"hue", std::move(hue)}, {"saturation", std::move(sat)}, {"lightness", std::move(lum)}}},
            {"toneControls", sIn.at("tone")},
            {"waveletNoiseReduction", sIn.at("denoise")},
            {"photoEffects", sIn.at("effects")},
            {"lensCorrection", sIn.at("lens")},
            {"geometry", sIn.at("geometry")},
            {"processing", proc},
            {"x3fMode", sIn.value("x3fMode", "legacy")},
        };
        if (sIn.contains("curve")) s["toneCurveConfig"] = sIn.at("curve");
        if (sIn.contains("colorGrading")) s["colorGrading"] = sIn.at("colorGrading");
        if (sIn.contains("atmosphere")) s["atmosphere"] = sIn.at("atmosphere");
        if (sIn.contains("cameraCalibration")) s["cameraCalibration"] = sIn.at("cameraCalibration");
        if (sIn.contains("pointColor")) s["pointColor"] = sIn.at("pointColor");
        if (sIn.contains("selectiveColor")) s["selectiveColor"] = sIn.at("selectiveColor");
        if (sIn.contains("bwMixer")) s["bwMixer"] = sIn.at("bwMixer");
        if (sIn.contains("sharpenV2")) s["sharpenV2"] = sIn.at("sharpenV2");
        if (sIn.contains("filmOptics")) s["filmOptics"] = sIn.at("filmOptics");
        if (sIn.contains("opticalDiffusion")) s["opticalDiffusion"] = sIn.at("opticalDiffusion");
        if (sIn.contains("filmEmulsion")) s["filmEmulsion"] = sIn.at("filmEmulsion");
        if (sIn.contains("localMasks") && !sIn.at("localMasks").is_null()) s["localMasks"] = sIn.at("localMasks");
        if (sIn.contains("spotHeal") && !sIn.at("spotHeal").is_null()) s["spotHeal"] = sIn.at("spotHeal");
        if (sIn.contains("schemaVersion") && !sIn.at("schemaVersion").is_null()) s["schemaVersion"] = sIn.at("schemaVersion");
        if (sIn.contains("hdr")) s["hdr"] = sIn.at("hdr");
        if (sIn.contains("proRAWDecodeVersion")) s["proRAWDecodeVersion"] = sIn.at("proRAWDecodeVersion");
        if (sIn.contains("sdrSnapshot")) s["sdrSnapshot"] = sIn.at("sdrSnapshot");
        if (sIn.contains("rawDetail")) {
            if (!sIn.at("rawDetail").is_boolean()) {
                throw StoreError(6, "output_io_error", "Invalid rawDetail in Android structured settings");
            }
            if (procVer == 4 && !sIn.at("rawDetail").get<bool>()) {
                s["rawDetail"] = false;
            }
        }
        if (sIn.contains("inputProfile") && !sIn.at("inputProfile").is_null()) {
            if (!sIn.at("inputProfile").is_object()) {
                throw StoreError(6, "output_io_error", "Invalid inputProfile in Android structured settings");
            }
            if (procVer == 4) {
                s["inputProfile"] = sIn.at("inputProfile");
            }
        }

        Json unknownSettings = Json::object();
        static const std::unordered_set<std::string> kKnownAndroid = {
            "film", "strength", "x3fMode", "rawDetail", "inputProfile", "exposure", "exposureMode", "highlights", "shadows",
            "contrast", "toneCurve", "saturation", "sharpening", "curve", "customWb", "temperature",
            "tint", "recipeID", "displayChromaDenoise", "masterRecipeSettingsVersion", "hsl",
            "colorGrading", "tone", "denoise", "effects", "lens", "geometry", "processing",
            "hdr", "sdrSnapshot", "proRAWDecodeVersion", "atmosphere", "cameraCalibration",
            "pointColor", "selectiveColor", "bwMixer", "sharpenV2", "filmOptics",
            "opticalDiffusion", "filmEmulsion", "localMasks", "spotHeal", "schemaVersion",
        };
        for (const auto& kv : sIn.items()) {
            if (kKnownAndroid.find(kv.key()) == kKnownAndroid.end()) {
                unknownSettings[kv.key()] = kv.value();
                s[kv.key()] = kv.value();
            }
        }
        normalizeNegativeZeroJson(s);

        Json canonical = {
            {"filmID", sIn.at("film").get<std::string>()},
            {"masterRecipeID", sIn.at("recipeID")},
            {"settings", std::move(s)},
        };
        normalizeNegativeZeroJson(canonical);

        Json unknownMeta = Json::object();
        if (!unknownSettings.empty()) unknownMeta["settings"] = std::move(unknownSettings);
        return {std::move(canonical), std::move(unknownMeta)};
    }

    // Legacy CSV (11, 15, 24, or 49 floats) + optional record.<id>.{film,recipe,lens,geometry,processing}
    std::vector<double> floats;
    {
        const auto items = splitPreserveEmpty(encoded, ',');
        floats.reserve(items.size());
        for (const auto& item : items) {
            if (item.empty()) throw StoreError(6, "output_io_error", "Empty float in Android CSV");
            floats.push_back(parseStrictFiniteDouble(item, "Invalid float in Android CSV"));
        }
    }
    if (floats.size() != 11 && floats.size() != 15 && floats.size() != 24 && floats.size() != 49) {
        throw StoreError(6, "output_io_error", "Invalid Android CSV field count");
    }
    auto parseBoolFloat = [](double v) -> bool {
        if (v != 0.0 && v != 1.0) throw StoreError(6, "output_io_error", "Invalid boolean float in Android CSV");
        return v == 1.0;
    };
    auto parseIntFloat = [](double v) -> int {
        if (!std::isfinite(v) || std::floor(v) != v) {
            throw StoreError(6, "output_io_error", "Invalid integer float in Android CSV");
        }
        return static_cast<int>(v);
    };

    std::string film = "neutral";
    if (auto it = fields.find("film"); it != fields.end()) {
        std::string decodedFilm;
        if (decodeBase64UrlNoPad(it->second, decodedFilm) && isValidUtf8Strict(decodedFilm)) {
            film = std::move(decodedFilm);
        } else {
            film = it->second;
        }
    }

    Json recipeVal = Json(nullptr);
    if (auto it = fields.find("recipe"); it != fields.end()) {
        recipeVal = it->second;
    }

    const bool customWb = parseBoolFloat(floats[7]);
    const int displayChroma = (floats.size() >= 24) ? parseIntFloat(floats[15]) : 0;
    const int exposureModeInt = (floats.size() == 49) ? parseIntFloat(floats[24]) : 0;

    Json wavelet = {{"enabled", false}, {"luma", 0.0}, {"chroma", 46.0}, {"coarse", 50.0}};
    if (floats.size() >= 15) {
        wavelet = {
            {"enabled", parseBoolFloat(floats[11])},
            {"luma", floats[12]},
            {"chroma", floats[13]},
            {"coarse", floats[14]},
        };
    }

    Json effects = Json::object();
    if (floats.size() >= 24) {
        effects = {
            {"vignetteAmount", floats[16]},
            {"vignetteMidpoint", floats[17]},
            {"vignetteRoundness", floats[18]},
            {"vignetteFeather", floats[19]},
            {"vignetteHighlights", floats[20]},
            {"grainAmount", floats[21]},
            {"grainSize", floats[22]},
            {"grainRoughness", floats[23]},
        };
    }

    Json hslObj = Json::object();
    if (floats.size() == 49) {
        Json hue = Json::array(), sat = Json::array(), lum = Json::array();
        for (size_t i = 0; i < 8; ++i) hue.push_back(floats[25 + i]);
        for (size_t i = 0; i < 8; ++i) sat.push_back(floats[33 + i]);
        for (size_t i = 0; i < 8; ++i) lum.push_back(floats[41 + i]);
        hslObj = {{"hue", std::move(hue)}, {"saturation", std::move(sat)}, {"lightness", std::move(lum)}};
    }

    Json procObj = {{"family", "rawlab"}, {"version", 1}, {"quality", "standard"}};
    if (auto it = fields.find("processing"); it != fields.end()) {
        const auto parts = splitPreserveEmpty(it->second, ',');
        if (parts.size() != 3 || parts[0] != "rawlab" || parts[2] != "standard") {
            throw StoreError(6, "output_io_error", "Invalid Android legacy processing identity");
        }
        const int64_t pv = parseStrictInt64(parts[1], "Invalid Android legacy processing version");
        if (pv < 1 || pv > 4) throw StoreError(6, "output_io_error", "Unsupported Android legacy processing version");
        procObj["version"] = pv;
    }

    Json s = {
        {"settingsVersion", 2},
        {"strength", floats[0]},
        {"exposure", floats[1]},
        {"highlights", normalizeScalarZero(-floats[2])},
        {"shadows", floats[3]},
        {"contrast", normalizeScalarZero(1.0 + floats[4])},
        {"toneCurve", floats[5]},
        {"saturation", normalizeScalarZero(1.0 + floats[6])},
        {"whiteBalanceMode", customWb ? "custom" : "camera"},
        {"temperature", floats[8]},
        {"tint", floats[9]},
        {"sharpening", floats[10]},
        {"x3fMode", "legacy"},
        {"exposureMode", canonicalExposureMode(Json(exposureModeInt))},
        {"chromaNoiseReduction", displayChroma},
        {"waveletNoiseReduction", std::move(wavelet)},
        {"processing", std::move(procObj)},
        {"masterRecipeID", recipeVal},
    };
    if (!effects.empty()) s["photoEffects"] = std::move(effects);
    if (!hslObj.empty()) s["hsl"] = std::move(hslObj);

    if (auto it = fields.find("lens"); it != fields.end()) {
        const auto parts = splitPreserveEmpty(it->second, '|');
        if (parts.size() != 5 && parts.size() != 7 && parts.size() != 8 && parts.size() != 12) {
            throw StoreError(6, "output_io_error", "Invalid Android legacy lens string");
        }
        auto parseBoolStr = [](const std::string& b) {
            if (b == "true" || b == "1") return true;
            if (b == "false" || b == "0") return false;
            throw StoreError(6, "output_io_error", "Invalid boolean in Android lens");
        };
        Json lc = {
            {"distortion", parseBoolStr(parts[0])},
            {"tca", parseBoolStr(parts[1])},
            {"autoCrop", parseBoolStr(parts[2])},
            {"manual", parseBoolStr(parts[3])},
        };
        if (!parts[4].empty()) {
            std::string decProf;
            if (decodeBase64UrlNoPad(parts[4], decProf) && isValidUtf8Strict(decProf)) {
                lc["profileId"] = decProf;
            } else {
                lc["profileId"] = parts[4];
            }
        } else {
            lc["profileId"] = nullptr;
        }
        if (parts.size() >= 7) {
            if (!parts[5].empty()) lc["focalLength"] = parseStrictFiniteDouble(parts[5], "Invalid focalLength in Android lens");
            if (!parts[6].empty()) lc["cropFactor"] = parseStrictFiniteDouble(parts[6], "Invalid cropFactor in Android lens");
        }
        if (parts.size() >= 8) {
            lc["vignetting"] = parseBoolStr(parts[7]);
        }
        if (parts.size() == 12) {
            lc["defringePurpleAmount"] = parseStrictFiniteDouble(parts[8], "Invalid defringePurpleAmount in Android lens");
            lc["defringePurpleHue"] = parseStrictFiniteDouble(parts[9], "Invalid defringePurpleHue in Android lens");
            lc["defringeGreenAmount"] = parseStrictFiniteDouble(parts[10], "Invalid defringeGreenAmount in Android lens");
            lc["defringeGreenHue"] = parseStrictFiniteDouble(parts[11], "Invalid defringeGreenHue in Android lens");
        }
        s["lensCorrection"] = std::move(lc);
    }

    if (auto it = fields.find("geometry"); it != fields.end()) {
        auto parseGeomBool = [](const std::string& b) {
            if (b == "true" || b == "1") return true;
            if (b == "false" || b == "0") return false;
            throw StoreError(6, "output_io_error", "Invalid boolean in Android geometry");
        };
        if (it->second.find('|') != std::string::npos) {
            const auto parts = splitPreserveEmpty(it->second, '|');
            if (parts.size() != 8 && parts.size() != 10) {
                throw StoreError(6, "output_io_error", "Invalid Android legacy geometry field count");
            }
            const int64_t qt = parseStrictInt64(parts[4], "Invalid quarterTurns in Android geometry");
            if (qt < 0 || qt > 3) {
                throw StoreError(6, "output_io_error", "Out-of-range quarterTurns in Android geometry");
            }
            Json gm = {
                {"cropX", parseStrictFiniteDouble(parts[0], "Invalid cropX in Android geometry")},
                {"cropY", parseStrictFiniteDouble(parts[1], "Invalid cropY in Android geometry")},
                {"cropWidth", parseStrictFiniteDouble(parts[2], "Invalid cropWidth in Android geometry")},
                {"cropHeight", parseStrictFiniteDouble(parts[3], "Invalid cropHeight in Android geometry")},
                {"quarterTurns", qt},
                {"flipHorizontal", parseGeomBool(parts[5])},
                {"flipVertical", parseGeomBool(parts[6])},
                {"straightenDegrees", parseStrictFiniteDouble(parts[7], "Invalid straightenDegrees in Android geometry")},
            };
            if (parts.size() == 10) {
                gm["perspectiveHorizontal"] = parseStrictFiniteDouble(parts[8], "Invalid perspectiveHorizontal in Android geometry");
                gm["perspectiveVertical"] = parseStrictFiniteDouble(parts[9], "Invalid perspectiveVertical in Android geometry");
            }
            s["geometry"] = std::move(gm);
        } else {
            const auto parts = splitPreserveEmpty(it->second, ',');
            const bool hasPersp = (parts.size() == 11 && parts[0] == "2");
            if (!hasPersp && !(parts.size() == 9 && parts[0] == "1")) {
                throw StoreError(6, "output_io_error", "Invalid Android versioned geometry string");
            }
            const int64_t qt = parseStrictInt64(parts[5], "Invalid quarterTurns in Android geometry");
            if (qt < 0 || qt > 3) {
                throw StoreError(6, "output_io_error", "Out-of-range quarterTurns in Android geometry");
            }
            if ((parts[6] != "0" && parts[6] != "1") || (parts[7] != "0" && parts[7] != "1")) {
                throw StoreError(6, "output_io_error", "Invalid flip flag in Android geometry");
            }
            Json gm = {
                {"cropX", parseStrictFiniteDouble(parts[1], "Invalid cropX in Android geometry")},
                {"cropY", parseStrictFiniteDouble(parts[2], "Invalid cropY in Android geometry")},
                {"cropWidth", parseStrictFiniteDouble(parts[3], "Invalid cropWidth in Android geometry")},
                {"cropHeight", parseStrictFiniteDouble(parts[4], "Invalid cropHeight in Android geometry")},
                {"quarterTurns", qt},
                {"flipHorizontal", parts[6] == "1"},
                {"flipVertical", parts[7] == "1"},
                {"straightenDegrees", parseStrictFiniteDouble(parts[8], "Invalid straightenDegrees in Android geometry")},
                {"perspectiveHorizontal", hasPersp ? parseStrictFiniteDouble(parts[9], "Invalid perspectiveHorizontal in Android geometry") : 0.0},
                {"perspectiveVertical", hasPersp ? parseStrictFiniteDouble(parts[10], "Invalid perspectiveVertical in Android geometry") : 0.0},
            };
            s["geometry"] = std::move(gm);
        }
    }

    normalizeNegativeZeroJson(s);
    Json canonical = {
        {"filmID", film},
        {"masterRecipeID", recipeVal},
        {"settings", std::move(s)},
    };
    normalizeNegativeZeroJson(canonical);
    return {std::move(canonical), Json::object()};
}

Json buildWindowsFallbackRecordFromCanonical(const Json& idJ, const Json& stJ) {
    Json winId = Json::object();
    if (idJ.is_object()) {
        if (idJ.contains("Path") || idJ.contains("Length") || idJ.contains("Modified") || idJ.contains("Created")) {
            winId = idJ;
        } else {
            if (idJ.contains("path")) winId["Path"] = idJ.at("path");
            if (idJ.contains("size")) winId["Length"] = idJ.at("size");
            if (idJ.contains("modified") && idJ.at("modified").is_number_integer()) winId["Modified"] = idJ.at("modified");
            if (idJ.contains("created") && idJ.at("created").is_number_integer()) winId["Created"] = idJ.at("created");
            if (idJ.contains("fileId")) winId["FileID"] = idJ.at("fileId");
            if (winId.empty() && !idJ.empty()) winId = idJ;
        }
    }

    Json lookVal = Json(nullptr);
    if (stJ.is_object() && stJ.contains("filmID") && stJ.at("filmID").is_string() &&
        !stJ.at("filmID").get<std::string>().empty()) {
        lookVal = stJ.at("filmID");
    }

    Json winSettings = Json::object();
    const Json inSettings = (stJ.is_object() && stJ.contains("settings") && stJ.at("settings").is_object())
        ? stJ.at("settings")
        : Json::object();
    if (inSettings.contains("SettingsVersion") || inSettings.contains("Values")) {
        winSettings = inSettings;
    } else {
        auto numVal = [&](const char* key, double fallback) -> double {
            if (inSettings.contains(key) && isFiniteNumberJson(inSettings.at(key))) {
                return inSettings.at(key).get<double>();
            }
            return fallback;
        };
        const std::array<double, 10> vals = {
            numVal("strength", 1.0),
            numVal("exposure", 0.0),
            numVal("temperature", 6500.0),
            numVal("tint", 0.0),
            numVal("contrast", 1.0),
            numVal("highlights", 0.0),
            numVal("shadows", 0.0),
            numVal("toneCurve", 0.0),
            numVal("saturation", 1.0),
            numVal("sharpening", 0.0),
        };
        int expModeInt = 0;
        if (inSettings.contains("exposureMode")) {
            const std::string em = canonicalExposureMode(inSettings.at("exposureMode"));
            expModeInt = (em == "preview") ? 1 : (em == "sensor" ? 2 : 0);
        }
        bool camWb = true;
        if (inSettings.contains("whiteBalanceMode")) {
            camWb = (canonicalWbMode(inSettings.at("whiteBalanceMode")) != "custom");
        }
        winSettings = {
            {"SettingsVersion", 2},
            {"Values", Json::array({
                vals[0], vals[1], vals[2], vals[3], vals[4],
                vals[5], vals[6], vals[7], vals[8], vals[9],
            })},
            {"ExposureMode", expModeInt},
            {"CameraWhiteBalance", camWb},
            {"MasterRecipeID", stJ.is_object() && stJ.contains("masterRecipeID")
                ? stJ.at("masterRecipeID")
                : (inSettings.contains("masterRecipeID") ? inSettings.at("masterRecipeID") : Json(nullptr))},
        };
        if (inSettings.contains("masterRecipeSettingsVersion")) {
            winSettings["MasterRecipeSettingsVersion"] = inSettings.at("masterRecipeSettingsVersion");
        }
        if (inSettings.contains("processing")) winSettings["Processing"] = inSettings.at("processing");
        if (inSettings.contains("rawDetail")) winSettings["RawDetail"] = inSettings.at("rawDetail");
        if (inSettings.contains("inputProfile") && inSettings.at("inputProfile").is_object()) {
            winSettings["InputProfile"] = inSettings.at("inputProfile");
        }
        if (inSettings.contains("x3fMode")) winSettings["X3fMode"] = inSettings.at("x3fMode");
        if (inSettings.contains("aiDenoiseEnabled")) winSettings["AIDenoiseEnabled"] = inSettings.at("aiDenoiseEnabled");
        if (inSettings.contains("aiDenoiseBlend")) winSettings["AIDenoiseBlend"] = inSettings.at("aiDenoiseBlend");
        if (inSettings.contains("aiDenoiseMode")) winSettings["AIDenoiseMode"] = inSettings.at("aiDenoiseMode");
        if (inSettings.contains("hdrCameraAI")) winSettings["hdrCameraAI"] = inSettings.at("hdrCameraAI");
        if (inSettings.contains("chromaNoiseReduction")) winSettings["DisplayChromaDenoise"] = inSettings.at("chromaNoiseReduction");
        if (inSettings.contains("proRAWDecodeVersion")) winSettings["ProRAWDecodeVersion"] = inSettings.at("proRAWDecodeVersion");
        if (inSettings.contains("asShotWhiteBalance") && inSettings.at("asShotWhiteBalance").is_object()) {
            const Json& wb = inSettings.at("asShotWhiteBalance");
            if (wb.contains("temperature")) winSettings["AsShotTemperature"] = wb.at("temperature");
            if (wb.contains("tint")) winSettings["AsShotTint"] = wb.at("tint");
        }
        if (inSettings.contains("waveletNoiseReduction") && inSettings.at("waveletNoiseReduction").is_object()) {
            const Json& w = inSettings.at("waveletNoiseReduction");
            winSettings["Denoise"] = {
                {"Enabled", w.value("enabled", false)},
                {"Luma", w.value("luma", 0.0)},
                {"Chroma", w.value("chroma", 46.0)},
                {"Coarse", w.value("coarse", 50.0)},
            };
        }
        if (inSettings.contains("toneControls") && inSettings.at("toneControls").is_object()) {
            const Json& tc = inSettings.at("toneControls");
            winSettings["ToneControls"] = {
                {"BlackPoint", tc.value("blackPoint", 0.0)},
                {"WhitePoint", tc.value("whitePoint", 0.0)},
                {"Vibrance", tc.value("vibrance", 0.0)},
            };
        }
        if (inSettings.contains("atmosphere") && inSettings.at("atmosphere").is_object()) {
            const Json& a = inSettings.at("atmosphere");
            Json atm = {{"Clarity", a.value("clarity", 0.0)}, {"Dehaze", a.value("dehaze", 0.0)}};
            if (a.contains("texture")) atm["Texture"] = a.at("texture");
            winSettings["Atmosphere"] = std::move(atm);
        }
        if (inSettings.contains("photoEffects") && inSettings.at("photoEffects").is_object()) {
            const Json& e = inSettings.at("photoEffects");
            Json fx = {
                {"VignetteAmount", e.value("vignetteAmount", 0.0)},
                {"VignetteMidpoint", e.value("vignetteMidpoint", 50.0)},
                {"VignetteRoundness", e.value("vignetteRoundness", 0.0)},
                {"VignetteFeather", e.value("vignetteFeather", 50.0)},
                {"VignetteHighlights", e.value("vignetteHighlights", 0.0)},
                {"GrainAmount", e.value("grainAmount", 0.0)},
                {"GrainSize", e.value("grainSize", 25.0)},
                {"GrainRoughness", e.value("grainRoughness", 50.0)},
            };
            if (e.contains("grainToneCurve")) fx["GrainToneCurve"] = e.at("grainToneCurve");
            if (e.contains("grainFormatPreset")) fx["GrainFormatPreset"] = e.at("grainFormatPreset");
            winSettings["Effects"] = std::move(fx);
        }
        if (inSettings.contains("lensCorrection") && inSettings.at("lensCorrection").is_object()) {
            const Json& l = inSettings.at("lensCorrection");
            Json lc = {
                {"Distortion", l.value("distortion", false)},
                {"Tca", l.value("tca", false)},
                {"Vignetting", l.value("vignetting", false)},
                {"AutoCrop", l.value("autoCrop", true)},
                {"Manual", l.value("mode", "automatic") == "manual"},
                {"ProfileId", l.contains("profileID") ? l.at("profileID") : (l.contains("profileId") ? l.at("profileId") : Json(nullptr))},
            };
            for (const char* k : {"defringePurpleAmount", "defringePurpleHue", "defringeGreenAmount", "defringeGreenHue"}) {
                if (l.contains(k)) {
                    std::string pk = k;
                    pk[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(pk[0])));
                    lc[pk] = l.at(k);
                }
            }
            winSettings["Lens"] = std::move(lc);
        }
        if (inSettings.contains("geometry") && inSettings.at("geometry").is_object()) {
            const Json& g = inSettings.at("geometry");
            winSettings["Geometry"] = {
                {"CropX", g.value("cropX", 0.0)},
                {"CropY", g.value("cropY", 0.0)},
                {"CropWidth", g.value("cropWidth", 1.0)},
                {"CropHeight", g.value("cropHeight", 1.0)},
                {"QuarterTurns", g.value("quarterTurns", 0)},
                {"FlipHorizontal", g.value("flipHorizontal", false)},
                {"FlipVertical", g.value("flipVertical", false)},
                {"StraightenDegrees", g.value("straightenDegrees", 0.0)},
                {"PerspectiveHorizontal", g.value("perspectiveHorizontal", 0.0)},
                {"PerspectiveVertical", g.value("perspectiveVertical", 0.0)},
            };
        }
        if (inSettings.contains("hsl") && inSettings.at("hsl").is_object()) {
            const Json& h = inSettings.at("hsl");
            if (h.contains("hue") && h.at("hue").is_array() && h.at("hue").size() == 8 &&
                h.contains("saturation") && h.at("saturation").is_array() && h.at("saturation").size() == 8 &&
                h.contains("lightness") && h.at("lightness").is_array() && h.at("lightness").size() == 8) {
                Json arr = Json::array();
                for (const auto& v : h.at("hue")) arr.push_back(v);
                for (const auto& v : h.at("saturation")) arr.push_back(v);
                for (const auto& v : h.at("lightness")) arr.push_back(v);
                winSettings["Hsl"] = {{"Values", std::move(arr)}};
            }
        }
        if (inSettings.contains("toneCurveConfig")) winSettings["Curve"] = inSettings.at("toneCurveConfig");
        if (inSettings.contains("colorGrading") && inSettings.at("colorGrading").is_object()) {
            const Json& cg = inSettings.at("colorGrading");
            auto convW = [](const Json& w) {
                Json out = {{"Hue", w.value("hue", 0.0)}, {"Saturation", w.value("saturation", 0.0)}};
                if (w.contains("luminance") && w.at("luminance") != 0.0) out["Luminance"] = w.at("luminance");
                return out;
            };
            Json cgOut = Json::object();
            if (cg.contains("shadows")) cgOut["Shadows"] = convW(cg.at("shadows"));
            if (cg.contains("midtones")) cgOut["Midtones"] = convW(cg.at("midtones"));
            if (cg.contains("highlights")) cgOut["Highlights"] = convW(cg.at("highlights"));
            if (cg.contains("global")) cgOut["Global"] = convW(cg.at("global"));
            if (cg.contains("blending")) cgOut["Blending"] = cg.at("blending");
            if (cg.contains("balance")) cgOut["Balance"] = cg.at("balance");
            winSettings["ColorGrading"] = std::move(cgOut);
        }
        if (inSettings.contains("cameraCalibration")) winSettings["CameraCalibration"] = inSettings.at("cameraCalibration");
        if (inSettings.contains("pointColor")) winSettings["PointColor"] = inSettings.at("pointColor");
        if (inSettings.contains("selectiveColor")) winSettings["SelectiveColor"] = inSettings.at("selectiveColor");
        if (inSettings.contains("bwMixer")) winSettings["BwMixer"] = inSettings.at("bwMixer");
        if (inSettings.contains("sharpenV2")) winSettings["SharpenV2"] = inSettings.at("sharpenV2");
        if (inSettings.contains("filmOptics")) winSettings["FilmOptics"] = inSettings.at("filmOptics");
        if (inSettings.contains("opticalDiffusion")) winSettings["OpticalDiffusion"] = inSettings.at("opticalDiffusion");
        if (inSettings.contains("filmEmulsion")) winSettings["FilmEmulsion"] = inSettings.at("filmEmulsion");
        if (inSettings.contains("localMasks") && !inSettings.at("localMasks").is_null()) {
            winSettings["LocalMasks"] = inSettings.at("localMasks");
        }
        if (inSettings.contains("spotHeal") && !inSettings.at("spotHeal").is_null()) {
            winSettings["SpotHeal"] = inSettings.at("spotHeal");
        }
        if (inSettings.contains("schemaVersion") && !inSettings.at("schemaVersion").is_null()) {
            winSettings["SchemaVersion"] = inSettings.at("schemaVersion");
        }
        if (inSettings.contains("hdr")) winSettings["HDR"] = inSettings.at("hdr");
    }

    return Json{
        {"Identity", std::move(winId)},
        {"Settings", std::move(winSettings)},
        {"Look", std::move(lookVal)},
    };
}

void stripKnownWave2UnknownSettings(Json& unknownSlices, bool isWindows) {
    if (!unknownSlices.is_object() || !unknownSlices.contains("settings") ||
        !unknownSlices.at("settings").is_object()) {
        return;
    }
    Json& unkSettings = unknownSlices.at("settings");
    if (isWindows) {
        unkSettings.erase("LocalMasks");
        unkSettings.erase("SpotHeal");
        unkSettings.erase("SchemaVersion");
        unkSettings.erase("InputProfile");
    } else {
        unkSettings.erase("localMasks");
        unkSettings.erase("spotHeal");
        unkSettings.erase("schemaVersion");
        unkSettings.erase("inputProfile");
    }
    if (unkSettings.empty()) {
        unknownSlices.erase("settings");
    }
}

void mergeUnknownSlices(Json& dst, const Json& src) {
    if (!src.is_object()) return;
    for (const auto& kv : src.items()) {
        if ((kv.key() == "settings" || kv.key() == "record") &&
            kv.value().is_object() &&
            dst.contains(kv.key()) &&
            dst.at(kv.key()).is_object()) {
            Json& dstSub = dst.at(kv.key());
            for (const auto& subKv : kv.value().items()) {
                dstSub[subKv.key()] = subKv.value();
            }
        } else {
            dst[kv.key()] = kv.value();
        }
    }
}

std::string encodeHexLower(const std::string& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char b : bytes) {
        out.push_back(kHex[(b >> 4) & 0x0Fu]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

std::string sanitizeUtf8StringField(const std::string& s) {
    if (isValidUtf8Strict(s) && s.find('\0') == std::string::npos) {
        return s;
    }
    std::string noNul;
    noNul.reserve(s.size());
    for (unsigned char b : s) {
        if (b == 0) {
            noNul.append("\xEF\xBF\xBD");
        } else {
            noNul.push_back(static_cast<char>(b));
        }
    }
    const std::string dumped = Json(noNul).dump(-1, ' ', false, Json::error_handler_t::replace);
    try {
        return Json::parse(dumped).get<std::string>();
    } catch (...) {
        return "hex:" + encodeHexLower(s);
    }
}

std::string safeRawUnusableBlobForJson(const std::string& rawBytes) {
    if (isValidUtf8Strict(rawBytes) && rawBytes.find('\0') == std::string::npos) {
        return rawBytes;
    }
    return "hex:" + encodeHexLower(rawBytes);
}

std::string dumpSafeJson(const Json& j) {
    return j.dump(-1, ' ', false, Json::error_handler_t::replace);
}

bool hasInvalidSnapshotText(const std::string& s) {
    return !isValidUtf8Strict(s) || s.find('\0') != std::string::npos;
}

void validateSnapshotHdrBlock(const Json& hdr) {
    if (!hdr.is_object() || hdr.empty()) {
        throw StoreError(2, "invalid_argument", "HDR snapshot requires a non-empty hdr object");
    }
    if (hdr.contains("mode")) {
        if (!hdr.at("mode").is_string() || hdr.at("mode").get<std::string>() != "hdr") {
            throw StoreError(2, "invalid_argument", "HDR snapshot hdr.mode must be 'hdr'");
        }
    } else {
        bool hasAnyHdrBlock = false;
        for (const char* k : {"rendition", "tone", "color", "detail", "look", "camera_development", "cameraDevelopment"}) {
            if (hdr.contains(k) && hdr.at(k).is_object()) {
                hasAnyHdrBlock = true;
                break;
            }
        }
        if (!hasAnyHdrBlock) {
            throw StoreError(2, "invalid_argument", "HDR snapshot hdr object missing mode or valid HDR block");
        }
    }
    for (const char* objKey : {"tone", "color", "rendition", "effects", "detail", "look",
                               "camera_development", "cameraDevelopment", "geometry"}) {
        if (hdr.contains(objKey) && !hdr.at(objKey).is_object()) {
            throw StoreError(2, "invalid_argument", std::string("HDR snapshot hdr.") + objKey + " must be an object");
        }
    }
    if (hdr.contains("hdr_processing_version")) {
        int64_t hv = 0;
        if (!isStrictIntJson(hdr.at("hdr_processing_version"), hv) || hv < 1 || hv > 10) {
            throw StoreError(2, "invalid_argument", "HDR snapshot hdr_processing_version must be 1..10");
        }
    }
    if (hdr.contains("record_version")) {
        int64_t rv = 0;
        if (!isStrictIntJson(hdr.at("record_version"), rv) || rv < 1) {
            throw StoreError(2, "invalid_argument", "HDR snapshot record_version must be >= 1");
        }
    }
    auto checkRange = [&](const char* k, double lo, double hi) {
        if (!hdr.contains(k)) return;
        if (!isFiniteNumberJson(hdr.at(k))) {
            throw StoreError(2, "invalid_argument", std::string("HDR snapshot hdr.") + k + " must be a finite number");
        }
        const double v = hdr.at(k).get<double>();
        if (v < lo || v > hi) {
            throw StoreError(2, "invalid_argument", std::string("HDR snapshot hdr.") + k + " out of range");
        }
    };
    checkRange("exposure_ev", -4.0, 4.0);
    checkRange("relative_temperature", 2000.0, 50000.0);
    checkRange("relative_tint", -150.0, 150.0);
    for (const char* k : {"contrast", "highlights", "shadows", "saturation"}) {
        checkRange(k, -100.0, 100.0);
    }
}

Json canonicalizeAndValidateSnapshotPayload(const Json& rawPayload, const std::string& rendition, bool isIos) {
    if (rendition != "sdr" && rendition != "hdr") {
        throw StoreError(2, "invalid_argument", "Snapshot rendition must be 'sdr' or 'hdr'");
    }
    if (!rawPayload.is_object()) {
        throw StoreError(2, "invalid_argument", "Snapshot payload must be a JSON object");
    }

    Json canonical;
    if (rawPayload.contains("Settings")) {
        if (!rawPayload.at("Settings").is_object() || !isSupportedWindowsSettings(rawPayload.at("Settings"))) {
            throw StoreError(2, "invalid_argument", "Unsupported or invalid Windows snapshot settings");
        }
        const Json& winSettings = rawPayload.at("Settings");
        if (winSettings.contains("SchemaVersion") && !winSettings.at("SchemaVersion").is_null()) {
            int64_t sv = 0;
            if (!isStrictIntJson(winSettings.at("SchemaVersion"), sv) || sv < 1 || sv > 25) {
                throw StoreError(2, "invalid_argument", "Snapshot SchemaVersion must be an integer in 1..25");
            }
        }
        if (rawPayload.contains("Look") && !rawPayload.at("Look").is_null() && !rawPayload.at("Look").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot Look must be a string or null");
        }
        canonical = canonicalizeWindowsRecord(rawPayload).first;
    } else {
        const Json* statePtr = &rawPayload;
        if (rawPayload.contains("state")) {
            if (!rawPayload.at("state").is_object()) {
                throw StoreError(2, "invalid_argument", "Snapshot payload.state must be an object");
            }
            statePtr = &rawPayload.at("state");
        }
        if (!statePtr->contains("settings") || !statePtr->at("settings").is_object()) {
            throw StoreError(2, "invalid_argument", "Snapshot payload must contain a settings object");
        }
        if (statePtr->contains("filmID") && !statePtr->at("filmID").is_null() && !statePtr->at("filmID").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot filmID must be a string or null");
        }
        if (statePtr->contains("masterRecipeID") && !statePtr->at("masterRecipeID").is_null() && !statePtr->at("masterRecipeID").is_string()) {
            throw StoreError(2, "invalid_argument", "Snapshot masterRecipeID must be a string or null");
        }
        const Json& inSettings = statePtr->at("settings");
        if (!isSupportedMacOrIosSettings(inSettings)) {
            throw StoreError(2, "invalid_argument", "Unsupported or invalid snapshot settings");
        }
        if (inSettings.contains("schemaVersion") && !inSettings.at("schemaVersion").is_null()) {
            int64_t sv = 0;
            if (!isStrictIntJson(inSettings.at("schemaVersion"), sv) || sv < 1 || sv > 25) {
                throw StoreError(2, "invalid_argument", "Snapshot settings.schemaVersion must be an integer in 1..25");
            }
        }
        canonical = canonicalizeAppleState(*statePtr, isIos).first;
    }

    if (!canonical.is_object() || !canonical.contains("settings") || !canonical.at("settings").is_object()) {
        throw StoreError(2, "invalid_argument", "Canonical snapshot payload missing settings object");
    }
    Json& settings = canonical.at("settings");
    if (!isSupportedMacOrIosSettings(settings)) {
        throw StoreError(2, "invalid_argument", "Unsupported canonical snapshot settings");
    }
    if (settings.contains("schemaVersion")) {
        int64_t sv = 0;
        if (!isStrictIntJson(settings.at("schemaVersion"), sv) || sv < 1 || sv > 25) {
            throw StoreError(2, "invalid_argument", "Snapshot settings.schemaVersion must be an integer in 1..25");
        }
    }

    if (rendition == "sdr") {
        if (settings.contains("hdr")) {
            const Json& hdrVal = settings.at("hdr");
            if (!hdrVal.is_null() && !hdrVal.is_object()) {
                throw StoreError(2, "invalid_argument", "Invalid hdr field in SDR snapshot payload");
            }
            if (hdrVal.is_object() && hdrVal.contains("mode")) {
                if (!hdrVal.at("mode").is_string()) {
                    throw StoreError(2, "invalid_argument", "Invalid hdr.mode in SDR snapshot payload");
                }
                if (hdrVal.at("mode").get<std::string>() == "hdr") {
                    throw StoreError(2, "invalid_argument", "SDR snapshot cannot contain active hdr.mode == 'hdr'");
                }
            }
            settings.erase("hdr");
        }
    } else {
        if (!settings.contains("hdr") || !settings.at("hdr").is_object()) {
            throw StoreError(2, "invalid_argument", "HDR snapshot requires a valid payload.settings.hdr object");
        }
        validateSnapshotHdrBlock(settings.at("hdr"));
    }

    normalizeNegativeZeroJson(canonical);
    return canonical;
}

bool validateSnapshotRow(
    const std::string& snapshotId,
    const std::string& photoKey,
    const std::string& rowLookupKey,
    const std::string& expectedLookupKey,
    const std::string& rendition,
    const std::string& name,
    int64_t schemaVersion,
    const std::string& payloadJson,
    int64_t createdAt,
    int64_t updatedAt,
    bool isUnusableFlag,
    Json& outParsedPayload,
    std::string& outReason) {
    if (hasInvalidSnapshotText(snapshotId) || !isCanonicalUuidLower(snapshotId)) {
        outReason = "invalid_snapshot_id";
        return false;
    }
    if (photoKey.empty() || hasInvalidSnapshotText(photoKey)) {
        outReason = "invalid_photo_key";
        return false;
    }
    if (hasInvalidSnapshotText(rowLookupKey) || rowLookupKey != expectedLookupKey) {
        outReason = "mismatched_lookup_key";
        return false;
    }
    if (rendition != "sdr" && rendition != "hdr") {
        outReason = "invalid_rendition";
        return false;
    }
    if (name.empty() || hasInvalidSnapshotText(name) || hasControlChars(name)) {
        outReason = "invalid_name";
        return false;
    }
    try {
        if (platform::normalizePresetNameUtf8(name) != name) {
            outReason = "invalid_name";
            return false;
        }
    } catch (const StoreError&) {
        outReason = "invalid_name";
        return false;
    }
    if (schemaVersion < 1) {
        outReason = "invalid_schema_version";
        return false;
    }
    if (createdAt < 0 || updatedAt < createdAt) {
        outReason = "invalid_timestamps";
        return false;
    }
    if (hasInvalidSnapshotText(payloadJson)) {
        outReason = "corrupt_payload_json";
        return false;
    }
    try {
        outParsedPayload = parseStrictJsonObject(payloadJson, 6, "output_io_error");
    } catch (const StoreError&) {
        outReason = "corrupt_payload_json";
        return false;
    }
    if (!outParsedPayload.contains("settings") || !outParsedPayload.at("settings").is_object()) {
        outReason = "corrupt_payload_json";
        return false;
    }
    if (outParsedPayload.contains("filmID") && !outParsedPayload.at("filmID").is_null() &&
        !outParsedPayload.at("filmID").is_string()) {
        outReason = "corrupt_payload_json";
        return false;
    }
    if (outParsedPayload.contains("masterRecipeID") && !outParsedPayload.at("masterRecipeID").is_null() &&
        !outParsedPayload.at("masterRecipeID").is_string()) {
        outReason = "corrupt_payload_json";
        return false;
    }
    const Json& settings = outParsedPayload.at("settings");
    if (!isSupportedMacOrIosSettings(settings)) {
        outReason = "unsupported_settings";
        return false;
    }
    if (settings.contains("schemaVersion")) {
        int64_t sv = 0;
        if (!isStrictIntJson(settings.at("schemaVersion"), sv) || sv < 1 || sv > 25) {
            outReason = "invalid_schema_version";
            return false;
        }
    }
    if (rendition == "sdr") {
        if (settings.contains("hdr") && !settings.at("hdr").is_null()) {
            const Json& hdrVal = settings.at("hdr");
            if (!hdrVal.is_object()) {
                outReason = "invalid_hdr_payload";
                return false;
            }
            if (hdrVal.contains("mode") && (!hdrVal.at("mode").is_string() || hdrVal.at("mode").get<std::string>() == "hdr")) {
                outReason = "invalid_hdr_payload";
                return false;
            }
        }
    } else {
        if (!settings.contains("hdr") || !settings.at("hdr").is_object()) {
            outReason = "invalid_hdr_payload";
            return false;
        }
        try {
            validateSnapshotHdrBlock(settings.at("hdr"));
        } catch (const StoreError&) {
            outReason = "invalid_hdr_payload";
            return false;
        }
    }
    if (isUnusableFlag) {
        outReason = "quarantined";
        return false;
    }
    return true;
}

Json snapshotEntryToJson(
    const std::string& snapshotId,
    const std::string& photoKey,
    const std::string& rendition,
    const std::string& name,
    int64_t schemaVersion,
    const Json& payload,
    int64_t createdAt,
    int64_t updatedAt) {
    return Json{
        {"snapshot_id", snapshotId},
        {"photo_key", photoKey},
        {"rendition", rendition},
        {"name", name},
        {"schema_version", schemaVersion},
        {"payload", payload},
        {"created_at", createdAt},
        {"updated_at", updatedAt},
    };
}


} // namespace store
} // namespace sony2fuji
