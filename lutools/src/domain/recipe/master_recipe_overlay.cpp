#include "domain/recipe/master_recipe_overlay.h"

#include "domain/store/edit_store_sqlite.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_set>

namespace sony2fuji {
namespace {

using Json = nlohmann::json;
using platform::StoreError;

float normZero(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

uint32_t readU32Le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}

float readF32Le(const uint8_t* p) noexcept {
    const uint32_t bits = readU32Le(p);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

float readJsonFloat(
    const Json& obj,
    const char* key,
    float fallback,
    double lo,
    double hi,
    const std::string& path
) {
    if (!obj.contains(key)) return fallback;
    const auto& v = obj.at(key);
    if (!v.is_number()) throw std::invalid_argument(path + "." + key + " must be a number");
    const double d = v.get<double>();
    if (!std::isfinite(d) || d < lo || d > hi) {
        throw std::invalid_argument(path + "." + key + " is out of range");
    }
    return normZero(static_cast<float>(d));
}

bool readJsonBool(const Json& obj, const char* key, const std::string& path) {
    if (!obj.contains(key)) return false;
    if (!obj.at(key).is_boolean()) throw std::invalid_argument(path + "." + key + " must be a boolean");
    return obj.at(key).get<bool>();
}

double readOverlayNum(const Json& obj, const char* key, double lo, double hi, const std::string& path) {
    if (!obj.contains(key) || !store::isFiniteNumberJson(obj.at(key))) {
        throw StoreError(2, "invalid_argument", path + "." + key + " must be a finite number");
    }
    const double v = obj.at(key).get<double>();
    if (v < lo || v > hi) {
        throw StoreError(2, "invalid_argument", path + "." + key + " out of range");
    }
    return v == 0.0 ? 0.0 : v;
}

}

bool isValidMasterRecipeOverlay(const MasterRecipeWbConfig& cfg) noexcept {
    return std::isfinite(cfg.strength) && cfg.strength >= 0.0f && cfg.strength <= 2.0f &&
           std::isfinite(cfg.temperatureKelvin) && cfg.temperatureKelvin >= 2000.0f && cfg.temperatureKelvin <= 50000.0f &&
           std::isfinite(cfg.tint) && std::abs(cfg.tint) <= 150.0f &&
           std::isfinite(cfg.exposureDeltaEv) && std::abs(cfg.exposureDeltaEv) <= 5.0f &&
           std::isfinite(cfg.highlightsDelta) && std::abs(cfg.highlightsDelta) <= 1.0f &&
           std::isfinite(cfg.shadowsDelta) && std::abs(cfg.shadowsDelta) <= 1.0f &&
           std::isfinite(cfg.tintDelta) && std::abs(cfg.tintDelta) <= 150.0f;
}

void resolveMasterRecipeRasterWb(
    bool rasterInput,
    RenderWhiteBalanceMode baseMode,
    float baseTemp,
    float baseTint,
    const MasterRecipeWbConfig& recipe,
    bool& outActive,
    float& outTemp,
    float& outTint
) noexcept {
    if (!rasterInput) {
        outActive = false;
        outTemp = 6500.0f;
        outTint = 0.0f;
        return;
    }
    const float bt = (baseMode == RenderWhiteBalanceMode::Relative)
        ? std::clamp(baseTemp, 2000.0f, 50000.0f)
        : 6500.0f;
    const float bn = (baseMode == RenderWhiteBalanceMode::Relative)
        ? std::clamp(baseTint, -150.0f, 150.0f)
        : 0.0f;
    if (!recipe.active || !recipe.stacksBase) {
        outActive = (baseMode == RenderWhiteBalanceMode::Relative);
        outTemp = outActive ? bt : 6500.0f;
        outTint = outActive ? bn : 0.0f;
        return;
    }
    const float s = std::clamp(recipe.strength, 0.0f, 2.0f);
    const float effTemp = bt;
    const float effTint = std::clamp(bn + recipe.tintDelta * s, -150.0f, 150.0f);
    if (std::abs(effTemp - 6500.0f) > 1e-6f || std::abs(effTint) > 1e-6f) {
        outActive = true;
        outTemp = effTemp;
        outTint = effTint;
    } else {
        outActive = false;
        outTemp = 6500.0f;
        outTint = 0.0f;
    }
}

void applyMasterRecipeOverlayToRenderParams(
    const MasterRecipeWbConfig& recipe,
    bool rasterInput,
    RenderParams& params
) noexcept {
    if (!recipe.active || !recipe.stacksBase) return;
    const float s = std::clamp(recipe.strength, 0.0f, 2.0f);
    params.exposureEV = std::clamp(params.exposureEV + recipe.exposureDeltaEv * s, -20.0f, 20.0f);
    params.highlights = std::clamp(params.highlights + recipe.highlightsDelta * s, -1.0f, 1.0f);
    params.shadows = std::clamp(params.shadows + recipe.shadowsDelta * s, -1.0f, 1.0f);
    if (rasterInput) {
        bool relActive = false;
        float relTemp = 6500.0f;
        float relTint = 0.0f;
        resolveMasterRecipeRasterWb(
            true, params.wbMode, params.temperature, params.tint, recipe, relActive, relTemp, relTint);
        if (relActive) {
            params.wbMode = RenderWhiteBalanceMode::Relative;
            params.temperature = relTemp;
            params.tint = relTint;
        } else {
            params.wbMode = RenderWhiteBalanceMode::Camera;
            params.temperature = 6500.0f;
            params.tint = 0.0f;
        }
    }
}

void applyMasterRecipeToneOverlay(
    const MasterRecipeWbConfig& recipe,
    float& highlights,
    float& shadows
) noexcept {
    if (!recipe.active || !recipe.stacksBase) return;
    const float s = std::clamp(recipe.strength, 0.0f, 2.0f);
    highlights = std::clamp(highlights + recipe.highlightsDelta * s, -1.0f, 1.0f);
    shadows = std::clamp(shadows + recipe.shadowsDelta * s, -1.0f, 1.0f);
}

void parseMasterRecipeJson(const Json& master, const std::string& path, MasterRecipeWbConfig& out) {
    if (!master.is_object()) throw std::invalid_argument(path + " must be an object");
    static const std::unordered_set<std::string> kAllowed = {
        "active", "strength", "custom_wb", "temperature_kelvin", "tint", "uncalibrated_fallback",
        "stacks_base", "exposure_delta_ev", "highlights_delta", "shadows_delta", "tint_delta",
    };
    for (const auto& kv : master.items()) {
        if (kAllowed.find(kv.key()) == kAllowed.end()) {
            throw std::invalid_argument(path + "." + kv.key() + " is unsupported");
        }
    }
    out.active = readJsonBool(master, "active", path);
    out.strength = readJsonFloat(master, "strength", 1.0f, 0.0, 2.0, path);
    out.customWb = readJsonBool(master, "custom_wb", path);
    out.temperatureKelvin = readJsonFloat(master, "temperature_kelvin", 6500.0f, 2000.0, 50000.0, path);
    out.tint = readJsonFloat(master, "tint", 0.0f, -150.0, 150.0, path);
    if (master.contains("uncalibrated_fallback")) {
        const auto& v = master.at("uncalibrated_fallback");
        if (!v.is_string()) throw std::invalid_argument(path + ".uncalibrated_fallback must be a string");
        const auto policy = v.get<std::string>();
        if (policy == "camera") out.uncalibratedFallback = UncalibratedWbPolicy::FallbackCamera;
        else if (policy == "error") out.uncalibratedFallback = UncalibratedWbPolicy::Error;
        else throw std::invalid_argument(path + ".uncalibrated_fallback must be error or camera");
    }
    out.stacksBase = readJsonBool(master, "stacks_base", path);
    out.exposureDeltaEv = readJsonFloat(master, "exposure_delta_ev", 0.0f, -5.0, 5.0, path);
    out.highlightsDelta = readJsonFloat(master, "highlights_delta", 0.0f, -1.0, 1.0, path);
    out.shadowsDelta = readJsonFloat(master, "shadows_delta", 0.0f, -1.0, 1.0, path);
    out.tintDelta = readJsonFloat(master, "tint_delta", 0.0f, -150.0, 150.0, path);
}

void appendMasterRecipeTlv(tlv::FrameBuilder& fb, const MasterRecipeWbConfig& cfg) {
    fb.addBool(tlv::Tag::MasterRecipeActive, cfg.active);
    fb.addF32(tlv::Tag::MasterRecipeStrength, cfg.strength);
    fb.addBool(tlv::Tag::MasterRecipeCustomWb, cfg.customWb);
    fb.addF32(tlv::Tag::MasterRecipeTempKelvin, cfg.temperatureKelvin);
    fb.addF32(tlv::Tag::MasterRecipeTint, cfg.tint);
    fb.addU32(tlv::Tag::MasterRecipeWbPolicy, static_cast<uint32_t>(cfg.uncalibratedFallback));
    if (cfg.stacksBase || cfg.exposureDeltaEv != 0.0f || cfg.highlightsDelta != 0.0f ||
        cfg.shadowsDelta != 0.0f || cfg.tintDelta != 0.0f) {
        fb.addBool(tlv::Tag::MasterRecipeStacksBase, cfg.stacksBase);
        fb.addF32(tlv::Tag::MasterRecipeExposureDeltaEv, normZero(cfg.exposureDeltaEv));
        fb.addF32(tlv::Tag::MasterRecipeHighlightsDelta, normZero(cfg.highlightsDelta));
        fb.addF32(tlv::Tag::MasterRecipeShadowsDelta, normZero(cfg.shadowsDelta));
        fb.addF32(tlv::Tag::MasterRecipeTintDelta, normZero(cfg.tintDelta));
    }
}

bool decodeMasterRecipeTlvTag(
    uint16_t tag,
    uint8_t valueType,
    bool isNull,
    const uint8_t* payload,
    uint32_t valueLen,
    MasterRecipeWbConfig& dst,
    const char*& outError
) noexcept {
    const auto readB = [&](bool& out) -> bool {
        if (isNull || valueType != static_cast<uint8_t>(tlv::ValueType::Bool) || valueLen != 1u || payload[0] > 1u) {
            return false;
        }
        out = payload[0] != 0u;
        return true;
    };
    const auto readF = [&](float& out, float lo, float hi) -> bool {
        if (isNull || valueType != static_cast<uint8_t>(tlv::ValueType::F32) || valueLen != 4u) return false;
        const float v = readF32Le(payload);
        if (!std::isfinite(v) || v < lo || v > hi) return false;
        out = normZero(v);
        return true;
    };
    switch (static_cast<tlv::Tag>(tag)) {
        case tlv::Tag::MasterRecipeActive:
            if (!readB(dst.active)) { outError = "Invalid TAG_MASTER_RECIPE_ACTIVE"; return false; }
            return true;
        case tlv::Tag::MasterRecipeStrength:
            if (!readF(dst.strength, 0.0f, 2.0f)) { outError = "Invalid TAG_MASTER_RECIPE_STRENGTH"; return false; }
            return true;
        case tlv::Tag::MasterRecipeCustomWb:
            if (!readB(dst.customWb)) { outError = "Invalid TAG_MASTER_RECIPE_CUSTOM_WB"; return false; }
            return true;
        case tlv::Tag::MasterRecipeTempKelvin:
            if (!readF(dst.temperatureKelvin, 2000.0f, 50000.0f)) { outError = "Invalid TAG_MASTER_RECIPE_TEMP_KELVIN"; return false; }
            return true;
        case tlv::Tag::MasterRecipeTint:
            if (!readF(dst.tint, -150.0f, 150.0f)) { outError = "Invalid TAG_MASTER_RECIPE_TINT"; return false; }
            return true;
        case tlv::Tag::MasterRecipeWbPolicy: {
            if (isNull || valueType != static_cast<uint8_t>(tlv::ValueType::U32) || valueLen != 4u) {
                outError = "Invalid TAG_MASTER_RECIPE_WB_POLICY";
                return false;
            }
            const uint32_t v = readU32Le(payload);
            if (v > 1u) { outError = "Invalid TAG_MASTER_RECIPE_WB_POLICY"; return false; }
            dst.uncalibratedFallback = static_cast<UncalibratedWbPolicy>(v);
            return true;
        }
        case tlv::Tag::MasterRecipeStacksBase:
            if (!readB(dst.stacksBase)) { outError = "Invalid TAG_MASTER_RECIPE_STACKS_BASE"; return false; }
            return true;
        case tlv::Tag::MasterRecipeExposureDeltaEv:
            if (!readF(dst.exposureDeltaEv, -5.0f, 5.0f)) { outError = "Invalid TAG_MASTER_RECIPE_EXPOSURE_DELTA_EV"; return false; }
            return true;
        case tlv::Tag::MasterRecipeHighlightsDelta:
            if (!readF(dst.highlightsDelta, -1.0f, 1.0f)) { outError = "Invalid TAG_MASTER_RECIPE_HIGHLIGHTS_DELTA"; return false; }
            return true;
        case tlv::Tag::MasterRecipeShadowsDelta:
            if (!readF(dst.shadowsDelta, -1.0f, 1.0f)) { outError = "Invalid TAG_MASTER_RECIPE_SHADOWS_DELTA"; return false; }
            return true;
        case tlv::Tag::MasterRecipeTintDelta:
            if (!readF(dst.tintDelta, -150.0f, 150.0f)) { outError = "Invalid TAG_MASTER_RECIPE_TINT_DELTA"; return false; }
            return true;
        default:
            outError = "Unknown master recipe TLV tag";
            return false;
    }
}

RecipeOverlayValues parseRecipeOverlayStoreJson(const Json& obj, const std::string& path, bool windowsPascalCase) {
    if (!obj.is_object()) {
        throw StoreError(2, "invalid_argument", path + " must be an object");
    }
    const char* kId = windowsPascalCase ? "Id" : "id";
    const char* kExp = windowsPascalCase ? "Exposure" : "exposure";
    const char* kHi = windowsPascalCase ? "Highlights" : "highlights";
    const char* kSh = windowsPascalCase ? "Shadows" : "shadows";
    const char* kTint = windowsPascalCase ? "Tint" : "tint";
    if (obj.size() != 5 || !obj.contains(kId) || !obj.contains(kExp) ||
        !obj.contains(kHi) || !obj.contains(kSh) || !obj.contains(kTint)) {
        throw StoreError(2, "invalid_argument", path + " must contain id, exposure, highlights, shadows, tint");
    }
    if (!obj.at(kId).is_string()) {
        throw StoreError(2, "invalid_argument", path + "." + kId + " must be a nonempty string");
    }
    const std::string id = obj.at(kId).get<std::string>();
    if (id.empty() || id.size() > 256 || store::hasControlChars(id)) {
        throw StoreError(2, "invalid_argument", path + "." + kId + " must be a valid nonempty string");
    }
    RecipeOverlayValues out;
    out.id = id;
    out.exposure = readOverlayNum(obj, kExp, -5.0, 5.0, path);
    out.highlights = readOverlayNum(obj, kHi, -1.0, 1.0, path);
    out.shadows = readOverlayNum(obj, kSh, -1.0, 1.0, path);
    out.tint = readOverlayNum(obj, kTint, -150.0, 150.0, path);
    return out;
}

Json recipeOverlayToCanonicalJson(const RecipeOverlayValues& ov) {
    return Json{
        {"id", ov.id},
        {"exposure", ov.exposure == 0.0 ? 0.0 : ov.exposure},
        {"highlights", ov.highlights == 0.0 ? 0.0 : ov.highlights},
        {"shadows", ov.shadows == 0.0 ? 0.0 : ov.shadows},
        {"tint", ov.tint == 0.0 ? 0.0 : ov.tint},
    };
}

Json recipeOverlayToWindowsJson(const RecipeOverlayValues& ov) {
    return Json{
        {"Id", ov.id},
        {"Exposure", ov.exposure == 0.0 ? 0.0 : ov.exposure},
        {"Highlights", ov.highlights == 0.0 ? 0.0 : ov.highlights},
        {"Shadows", ov.shadows == 0.0 ? 0.0 : ov.shadows},
        {"Tint", ov.tint == 0.0 ? 0.0 : ov.tint},
    };
}

std::optional<Json> canonicalizeWindowsRecipeOverlay(const Json& winObj) {
    if (!winObj.is_object()) return std::nullopt;
    try {
        return recipeOverlayToCanonicalJson(parseRecipeOverlayStoreJson(winObj, "RecipeOverlay", true));
    } catch (const StoreError&) {
        return std::nullopt;
    }
}

std::optional<Json> buildWindowsRecipeOverlayFromCanonical(const Json& canonObj) {
    if (!canonObj.is_object()) return std::nullopt;
    try {
        return recipeOverlayToWindowsJson(parseRecipeOverlayStoreJson(canonObj, "recipeOverlay", false));
    } catch (const StoreError&) {
        return std::nullopt;
    }
}

void copyWindowsFallbackScalarsAndOverlay(const Json& inSettings, Json& winSettings) {
    if (inSettings.contains("masterRecipeSettingsVersion")) {
        winSettings["MasterRecipeSettingsVersion"] = inSettings.at("masterRecipeSettingsVersion");
    }
    if (inSettings.contains("recipeOverlay") && inSettings.at("recipeOverlay").is_object()) {
        if (auto ov = buildWindowsRecipeOverlayFromCanonical(inSettings.at("recipeOverlay"))) {
            winSettings["RecipeOverlay"] = std::move(*ov);
        }
    }
    if (inSettings.contains("processing")) winSettings["Processing"] = inSettings.at("processing");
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
}

void validateRecipeContextV6(const Json& rc) {
    if (!rc.is_object() || !rc.contains("id") || !rc.contains("strength") || !rc.contains("settings_version")) {
        throw StoreError(2, "invalid_argument", "recipe_context must contain id, strength, settings_version");
    }
    for (const auto& kv : rc.items()) {
        if (kv.key() != "id" && kv.key() != "strength" &&
            kv.key() != "settings_version" && kv.key() != "recipe_overlay") {
            throw StoreError(2, "invalid_argument", "recipe_context contains unsupported key: " + kv.key());
        }
    }
    if (!rc.at("id").is_string() || rc.at("id").get<std::string>().empty()) {
        throw StoreError(2, "invalid_argument", "recipe_context.id must be a nonempty string");
    }
    if (!store::isFiniteNumberJson(rc.at("strength")) ||
        rc.at("strength").get<double>() < 0.0 || rc.at("strength").get<double>() > 2.0) {
        throw StoreError(2, "invalid_argument", "recipe_context.strength must be in [0, 2]");
    }
    int64_t sv = 0;
    if (!store::isStrictIntJson(rc.at("settings_version"), sv) || sv < 2 || sv > 6) {
        throw StoreError(2, "invalid_argument", "recipe_context.settings_version must be 2, 3, 4, 5, or 6");
    }
    const bool hasOverlay = rc.contains("recipe_overlay") && !rc.at("recipe_overlay").is_null();
    if (sv >= 6) {
        if (!hasOverlay) {
            throw StoreError(2, "invalid_argument", "recipe_context with settings_version >= 6 requires recipe_overlay");
        }
        const auto ov = parseRecipeOverlayStoreJson(rc.at("recipe_overlay"), "recipe_context.recipe_overlay", false);
        if (ov.id != rc.at("id").get<std::string>()) {
            throw StoreError(2, "invalid_argument", "recipe_context.recipe_overlay.id must match recipe_context.id");
        }
    } else if (rc.contains("recipe_overlay")) {
        throw StoreError(2, "invalid_argument", "recipe_context.recipe_overlay requires settings_version >= 6");
    }
}

void enforceFinalStoreRecipeOverlay(
    Json& finalSettings,
    const std::optional<std::string>& finalRecipeId,
    bool touchedRecipeOrOverlay,
    bool windowsPascalCase
) {
    const char* kVer = windowsPascalCase ? "MasterRecipeSettingsVersion" : "masterRecipeSettingsVersion";
    const char* kOv = windowsPascalCase ? "RecipeOverlay" : "recipeOverlay";
    if (!finalRecipeId.has_value()) return;
    int64_t ver = 3;
    if (finalSettings.contains(kVer)) {
        (void)store::isStrictIntJson(finalSettings.at(kVer), ver);
    }
    if (ver < 6) {
        finalSettings.erase(kOv);
        return;
    }
    if (!touchedRecipeOrOverlay) return;
    bool validMatch = false;
    if (finalSettings.contains(kOv) && finalSettings.at(kOv).is_object()) {
        try {
            const auto ov = parseRecipeOverlayStoreJson(finalSettings.at(kOv), kOv, windowsPascalCase);
            validMatch = (ov.id == *finalRecipeId);
        } catch (const StoreError&) {
            validMatch = false;
        }
    }
    if (!validMatch) {
        throw StoreError(2, "invalid_argument", "master_recipe_settings_version >= 6 requires matching recipe_overlay");
    }
}

}
