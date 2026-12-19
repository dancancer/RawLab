#include "domain/store/gui_store_internal.h"

#include "domain/recipe/edit_recipe_params.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_spot_heal.h"
#include "sony2fuji/edit_recipe.h"

#include <array>
#include <cmath>
#include <unordered_set>

namespace sony2fuji {
namespace gui_store {

namespace {

using store::GradingWheelVal;
using store::validateFilmEmulsionObject;
using store::validateGradingWheel;
using store::validateOpticalDiffusionObject;
using store::validateParametricCurve;
using store::validateToneCurveShape;
using platform::StoreError;
using store::dumpCompactJson;
using store::isFiniteNumberJson;
using store::isStrictIntJson;
using store::roundDigits;

double numIn(const Json& obj, const char* key, double fallback, double lo, double hi, bool exclusiveMin = false) {
    if (!obj.contains(key) || obj.at(key).is_null()) return fallback;
    const Json& val = obj.at(key);
    if (!isFiniteNumberJson(val)) {
        throw StoreError(2, "invalid_argument", std::string("Adjustment '") + key + "' must be a finite number");
    }
    const double num = val.get<double>();
    if (exclusiveMin ? !(num > lo && num <= hi) : !(num >= lo && num <= hi)) {
        throw StoreError(2, "invalid_argument", std::string("Adjustment '") + key + "' is out of range");
    }
    return num;
}

bool hasNonFiniteNumberJson(const Json& j) {
    if (j.is_number_float()) {
        return !std::isfinite(j.get<double>());
    }
    if (j.is_object()) {
        for (const auto& [_, v] : j.items()) {
            if (hasNonFiniteNumberJson(v)) return true;
        }
    } else if (j.is_array()) {
        for (const auto& item : j) {
            if (hasNonFiniteNumberJson(item)) return true;
        }
    }
    return false;
}

const char* maskOpName(EditMaskBooleanOp op) {
    switch (op) {
        case EditMaskBooleanOp::Add: return "add";
        case EditMaskBooleanOp::Subtract: return "subtract";
        case EditMaskBooleanOp::Intersect: return "intersect";
    }
    throw StoreError(2, "invalid_argument", "Invalid local mask boolean op");
}

const char* maskKindName(EditMaskComponentKind kind) {
    switch (kind) {
        case EditMaskComponentKind::LinearGradient: return "linear_gradient";
        case EditMaskComponentKind::RadialGradient: return "radial_gradient";
        case EditMaskComponentKind::Brush: return "brush";
        case EditMaskComponentKind::LuminanceRange: return "luminance_range";
        case EditMaskComponentKind::ColorRange: return "color_range";
        case EditMaskComponentKind::LowSatProtect: return "low_sat_protect";
    }
    throw StoreError(2, "invalid_argument", "Invalid local mask component kind");
}

Json canonicalLocalMasksToJson(const EditLocalMaskStackConfig& stack) {
    Json layers = Json::array();
    for (const auto& l : stack.layers) {
        Json lj = Json::object();
        if (!l.id.empty()) lj["id"] = l.id;
        if (!l.name.empty()) lj["name"] = l.name;
        lj["enabled"] = l.enabled;
        lj["inverted"] = l.inverted;
        lj["amount"] = l.amount;
        Json comps = Json::array();
        for (const auto& c : l.components) {
            Json cj = Json::object();
            if (!c.id.empty()) cj["id"] = c.id;
            cj["kind"] = maskKindName(c.kind);
            cj["op"] = maskOpName(c.op);
            cj["enabled"] = c.enabled;
            cj["inverted"] = c.inverted;
            cj["opacity"] = c.opacity;
            switch (c.kind) {
                case EditMaskComponentKind::LinearGradient:
                    cj["linear"] = {
                        {"start", {{"x", c.linear.start.x}, {"y", c.linear.start.y}}},
                        {"end", {{"x", c.linear.end.x}, {"y", c.linear.end.y}}},
                        {"feather", c.linear.feather},
                    };
                    break;
                case EditMaskComponentKind::RadialGradient:
                    cj["radial"] = {
                        {"center", {{"x", c.radial.center.x}, {"y", c.radial.center.y}}},
                        {"radius_x", c.radial.radiusX == kLocalMaskMinRadialRadius ? 0.0001 : static_cast<double>(c.radial.radiusX)},
                        {"radius_y", c.radial.radiusY == kLocalMaskMinRadialRadius ? 0.0001 : static_cast<double>(c.radial.radiusY)},
                        {"rotation_deg", c.radial.rotationDeg},
                        {"feather", c.radial.feather},
                        {"midpoint", c.radial.midpoint},
                    };
                    break;
                case EditMaskComponentKind::Brush: {
                    Json strokes = Json::array();
                    for (const auto& s : c.brush.strokes) {
                        Json pts = Json::array();
                        for (const auto& p : s.points) pts.push_back({{"x", p.x}, {"y", p.y}});
                        strokes.push_back({
                            {"radius", s.radius},
                            {"feather", s.feather},
                            {"flow", s.flow},
                            {"density", s.density},
                            {"auto_mask", s.autoMask},
                            {"erase", s.erase},
                            {"points", std::move(pts)},
                        });
                    }
                    cj["brush"] = {{"strokes", std::move(strokes)}};
                    break;
                }
                case EditMaskComponentKind::LuminanceRange:
                    cj["luminance_range"] = {
                        {"low", c.luminanceRange.low},
                        {"high", c.luminanceRange.high},
                        {"low_feather", c.luminanceRange.lowFeather},
                        {"high_feather", c.luminanceRange.highFeather},
                    };
                    break;
                case EditMaskComponentKind::ColorRange:
                    cj["color_range"] = {
                        {"src_hue", c.colorRange.srcHue},
                        {"src_saturation", c.colorRange.srcSaturation},
                        {"src_luminance", c.colorRange.srcLuminance},
                        {"range", c.colorRange.range},
                        {"hue_range", c.colorRange.hueRange},
                        {"sat_range", c.colorRange.satRange},
                        {"lum_range", c.colorRange.lumRange},
                    };
                    break;
                case EditMaskComponentKind::LowSatProtect:
                    cj["low_sat_protect"] = {
                        {"threshold", c.lowSatProtect.threshold},
                        {"feather", c.lowSatProtect.feather},
                        {"strength", c.lowSatProtect.strength},
                    };
                    break;
            }
            comps.push_back(std::move(cj));
        }
        lj["components"] = std::move(comps);
        Json aj = Json::object();
        const auto& a = l.adjustments;
        if (a.exposureEv != 0.0f) aj["exposure_ev"] = a.exposureEv;
        if (a.contrast != 0.0f) aj["contrast"] = a.contrast;
        if (a.highlights != 0.0f) aj["highlights"] = a.highlights;
        if (a.shadows != 0.0f) aj["shadows"] = a.shadows;
        if (a.blackPoint != 0.0f) aj["black_point"] = a.blackPoint;
        if (a.whitePoint != 0.0f) aj["white_point"] = a.whitePoint;
        if (a.temperature != 0.0f) aj["temperature"] = a.temperature;
        if (a.tint != 0.0f) aj["tint"] = a.tint;
        if (a.toneCurve.mode == SONY2FUJI_CURVE_CUSTOM) {
            Json pts = Json::array();
            for (uint32_t i = 0; i < a.toneCurve.count && i < SONY2FUJI_TONE_CURVE_MAX_POINTS; ++i) {
                pts.push_back({a.toneCurve.points[i].x, a.toneCurve.points[i].y});
            }
            aj["tone_curve"] = {{"mode", "custom"}, {"points", std::move(pts)}};
        }
        if (a.saturation != 0.0f) aj["saturation"] = a.saturation;
        if (a.hueShift != 0.0f) aj["hue_shift"] = a.hueShift;
        if (a.texture != 0.0f) aj["texture"] = a.texture;
        if (a.clarity != 0.0f) aj["clarity"] = a.clarity;
        if (a.dehaze != 0.0f) aj["dehaze"] = a.dehaze;
        if (a.sharpening != 0.0f) aj["sharpening"] = a.sharpening;
        if (a.denoise != 0.0f) aj["denoise"] = a.denoise;
        lj["adjustments"] = std::move(aj);
        layers.push_back(std::move(lj));
    }
    return {{"layers", std::move(layers)}};
}

Json canonicalSpotHealToJson(const EditSpotHealConfig& heal) {
    Json items = Json::array();
    for (const auto& it : heal.items) {
        Json ij = {
            {"mode", it.mode == EditSpotHealMode::Clone ? "clone" : "heal"},
            {"shape", it.shape == EditSpotHealShape::Stroke ? "stroke" : "circle"},
            {"source_mode", it.sourceMode == EditSpotHealSourceMode::Manual ? "manual" : "auto"},
            {"enabled", it.enabled},
            {"radius", it.radius},
            {"feather", it.feather},
            {"opacity", it.opacity},
            {"target", {{"x", it.target.x}, {"y", it.target.y}}},
        };
        if (!it.id.empty()) ij["id"] = it.id;
        if (it.sourceMode == EditSpotHealSourceMode::Manual) {
            ij["source"] = {{"x", it.source.x}, {"y", it.source.y}};
        }
        if (it.shape == EditSpotHealShape::Stroke) {
            Json pts = Json::array();
            for (const auto& p : it.points) pts.push_back({{"x", p.x}, {"y", p.y}});
            ij["points"] = std::move(pts);
        }
        items.push_back(std::move(ij));
    }
    return {{"items", std::move(items)}};
}

std::optional<Json> validateAndCanonicalizeV22Block(const Json& section, bool isLocalMasks) {
    const char* key = isLocalMasks ? "local_masks" : "spot_heal";
    if (!section.is_object()) {
        throw StoreError(2, "invalid_argument", std::string(key) + " must be an object");
    }
    if (hasNonFiniteNumberJson(section)) {
        throw StoreError(2, "invalid_argument", std::string(key) + " contains non-finite number");
    }
    Json wrapper = {
        {"schema_version", 22},
        {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
        {"input", {{"path", "sync.dng"}, {"type", "raw"}}},
        {"edits", {
            {"exposure", {{"mode", "preview"}, {"ev", 0.0}}},
            {"white_balance", {{"mode", "camera"}}},
            {key, section},
        }},
        {"output", {{"path", "out.png"}, {"format", "png"}}},
    };
    EditRecipe parsed;
    std::string err;
    if (!parseEditRecipe(wrapper.dump(), parsed, err)) {
        throw StoreError(2, "invalid_argument", err.empty() ? std::string(key) : err);
    }
    if (isLocalMasks) {
        if (parsed.localMasks.layers.empty()) return std::nullopt;
        return canonicalLocalMasksToJson(parsed.localMasks);
    }
    if (parsed.spotHeal.items.empty()) return std::nullopt;
    return canonicalSpotHealToJson(parsed.spotHeal);
}

} // namespace

ParsedAdjustments parseAndValidateAdjustments(
    const Json& adjustments,
    bool isRaster,
    const std::string& filmId,
    const std::optional<std::string>& masterRecipeId) {
    if (!adjustments.is_object()) {
        throw StoreError(2, "invalid_argument", "adjustments must be an object");
    }
    static const std::unordered_set<std::string> kAllowedKeys = {
        "processing_version", "x3f_mode", "raw_detail", "exposure_mode",
        "exposure", "contrast", "highlights", "shadows", "s_curve",
        "saturation", "vibrance", "black_point", "white_point",
        "clarity", "dehaze", "texture", "sharpening", "sharpen_v2", "strength",
        "white_balance_mode", "temperature", "tint",
        "raw_noise_reduction", "chroma_noise_reduction", "wavelet",
        "hsl", "tone_curve", "color_grading", "calibration", "point_color",
        "selective_color", "bw", "photo_effects", "film_optics",
        "optical_diffusion", "film_emulsion",
        "geometry", "lens_correction", "local_masks", "spot_heal",
        "master_recipe_settings_version",
        "ai_denoise_enabled", "ai_denoise_blend",
    };
    for (const auto& kv : adjustments.items()) {
        if (kAllowedKeys.find(kv.key()) == kAllowedKeys.end()) {
            throw StoreError(2, "invalid_argument", "Unsupported adjustment key: " + kv.key());
        }
        if (!kv.value().is_null()) {
            // Note: white_balance_mode handled specifically too
        }
    }

    ParsedAdjustments out;
    out.filmId = masterRecipeId.has_value() ? "" : filmId;
    out.masterRecipeId = masterRecipeId;

    for (const auto& kv : adjustments.items()) {
        if (kv.value().is_null()) out.explicitNulls.insert(kv.key());
        else out.explicitInputs.insert(kv.key());
    }

    if (adjustments.contains("processing_version")) {
        int64_t pv = 0;
        // Mac 与 Windows 桌面端均支持 v1–v4。
        if (!isStrictIntJson(adjustments.at("processing_version"), pv) || pv < 1 || pv > 4) {
            throw StoreError(2, "invalid_argument", "processing_version must be 1, 2, 3, or 4");
        }
        out.procVer = static_cast<int>(pv);
    }
    if (adjustments.contains("raw_detail")) {
        const Json& detail = adjustments.at("raw_detail");
        if (detail.is_null()) {
            out.rawDetail = true;
        } else {
            if (!detail.is_string() || (detail.get<std::string>() != "on" && detail.get<std::string>() != "off")) {
                throw StoreError(2, "invalid_argument", "raw_detail must be on or off");
            }
            out.rawDetail = detail.get<std::string>() == "on";
        }
        // 核心只接受处理 v4 RAW 的 raw_detail off；显式版本不符时提前拒绝，未给版本时按合并后的记录检查。
        if (!*out.rawDetail && (isRaster || (adjustments.contains("processing_version") && out.procVer != 4))) {
            throw StoreError(2, "invalid_argument", "raw_detail off requires a RAW photo at processing_version 4");
        }
    }

    out.expModeCanonical = isRaster ? "sensor" : "preview";
    if (adjustments.contains("exposure_mode")) {
        if (!adjustments.at("exposure_mode").is_string()) {
            throw StoreError(2, "invalid_argument", "exposure_mode must be preview, scene, or sensor");
        }
        out.expModeCanonical = adjustments.at("exposure_mode").get<std::string>();
        if (out.expModeCanonical != "preview" && out.expModeCanonical != "scene" && out.expModeCanonical != "sensor") {
            throw StoreError(2, "invalid_argument", "exposure_mode must be preview, scene, or sensor");
        }
    }

    out.hasWhiteBalanceMode = adjustments.contains("white_balance_mode");
    out.wbModeInput = isRaster ? "none" : "camera";
    if (out.hasWhiteBalanceMode) {
        if (!adjustments.at("white_balance_mode").is_string()) {
            throw StoreError(2, "invalid_argument", "white_balance_mode must be a string");
        }
        out.wbModeInput = adjustments.at("white_balance_mode").get<std::string>();
    }
    out.hasTemp = adjustments.contains("temperature") && !adjustments.at("temperature").is_null();
    out.hasTint = adjustments.contains("tint") && !adjustments.at("tint").is_null();

    if (isRaster) {
        if (out.wbModeInput != "camera" && out.wbModeInput != "none" && out.wbModeInput != "relative") {
            throw StoreError(2, "invalid_argument", "Raster white_balance_mode must be relative, none, or camera");
        }
        if (out.wbModeInput != "relative" && (out.hasTemp || out.hasTint)) {
            throw StoreError(2, "invalid_argument", "Raster temperature and tint require white_balance_mode='relative'");
        }
        out.effectiveTemp = (out.wbModeInput == "relative")
            ? roundDigits(numIn(adjustments, "temperature", 6500.0, 2000.0, 50000.0), 2)
            : 6500.0;
        out.effectiveTint = (out.wbModeInput == "relative")
            ? roundDigits(numIn(adjustments, "tint", 0.0, -150.0, 150.0), 2)
            : 0.0;
    } else {
        if (out.wbModeInput != "camera" && out.wbModeInput != "temperature") {
            throw StoreError(2, "invalid_argument", "RAW white_balance_mode must be camera or temperature");
        }
        if (out.wbModeInput == "camera" && (out.hasTemp || (!masterRecipeId.has_value() && out.hasTint))) {
            throw StoreError(2, "invalid_argument", "RAW camera white_balance_mode conflicts with temperature or tint");
        }
        out.effectiveTemp = (out.wbModeInput == "temperature")
            ? roundDigits(numIn(adjustments, "temperature", 6500.0, 2000.0, 50000.0), 2)
            : 6500.0;
        out.effectiveTint = (out.wbModeInput == "temperature" || masterRecipeId.has_value())
            ? roundDigits(numIn(adjustments, "tint", 0.0, -150.0, 150.0), 2)
            : 0.0;
    }

    int64_t recipeVer = masterRecipeId.has_value() ? 5 : 3;
    if (adjustments.contains("master_recipe_settings_version")) {
        if (!isStrictIntJson(adjustments.at("master_recipe_settings_version"), recipeVer) ||
            (recipeVer != 2 && recipeVer != 3 && recipeVer != 4 && recipeVer != 5)) {
            throw StoreError(2, "invalid_argument", "master_recipe_settings_version must be 2, 3, 4, or 5");
        }
    }
    out.masterRecipeSettingsVersion = static_cast<int>(recipeVer);

    if (adjustments.contains("raw_noise_reduction")) {
        int64_t rdn = 0;
        if (!isStrictIntJson(adjustments.at("raw_noise_reduction"), rdn) || rdn < 0 || rdn > 2) {
            throw StoreError(2, "invalid_argument", "raw_noise_reduction must be 0, 1, or 2");
        }
        out.rawDenoise = static_cast<int>(rdn);
    }

    if (adjustments.contains("x3f_mode")) {
        if (!adjustments.at("x3f_mode").is_string()) {
            throw StoreError(2, "invalid_argument", "x3f_mode must be legacy or normal-v1");
        }
        out.x3fMode = adjustments.at("x3f_mode").get<std::string>();
        if (out.x3fMode != "legacy" && out.x3fMode != "normal-v1") {
            throw StoreError(2, "invalid_argument", "x3f_mode must be legacy or normal-v1");
        }
    }

    out.exposure = roundDigits(numIn(adjustments, "exposure", 0.0, -5.0, 5.0), 6);
    out.strength = roundDigits(numIn(adjustments, "strength", 1.0, 0.0, 2.0), 6);
    out.contrastPct = roundDigits(numIn(adjustments, "contrast", 0.0, -100.0, 100.0), 4);
    out.highlightsPct = roundDigits(numIn(adjustments, "highlights", 0.0, -100.0, 100.0), 4);
    out.shadowsPct = roundDigits(numIn(adjustments, "shadows", 0.0, -100.0, 100.0), 4);
    out.sCurvePct = roundDigits(numIn(adjustments, "s_curve", 0.0, -100.0, 100.0), 4);
    out.saturationPct = roundDigits(numIn(adjustments, "saturation", 0.0, -100.0, 100.0), 4);
    out.sharpeningPct = roundDigits(numIn(adjustments, "sharpening", 0.0, 0.0, 200.0), 4);

    if (adjustments.contains("ai_denoise_enabled") && !adjustments.at("ai_denoise_enabled").is_null()) {
        if (!adjustments.at("ai_denoise_enabled").is_boolean()) {
            throw StoreError(2, "invalid_argument", "ai_denoise_enabled must be a boolean");
        }
        const bool aiOn = adjustments.at("ai_denoise_enabled").get<bool>();
        if (isRaster && aiOn) {
            throw StoreError(2, "invalid_argument", "Raster inputs do not support AI denoise");
        }
        out.aiDenoiseEnabled = aiOn;
    }

    if (adjustments.contains("ai_denoise_blend") && !adjustments.at("ai_denoise_blend").is_null()) {
        out.aiDenoiseBlend = roundDigits(numIn(adjustments, "ai_denoise_blend", 100.0, 0.0, 100.0), 2);
    }

    if (adjustments.contains("chroma_noise_reduction") && !adjustments.at("chroma_noise_reduction").is_null()) {
        int64_t cdn = 0;
        if (!isStrictIntJson(adjustments.at("chroma_noise_reduction"), cdn) || cdn < 0 || cdn > 2) {
            throw StoreError(2, "invalid_argument", "chroma_noise_reduction must be 0, 1, or 2");
        }
        out.chromaNoiseReduction = static_cast<int>(cdn);
    }

    if (adjustments.contains("wavelet") && !adjustments.at("wavelet").is_null()) {
        const Json& wv = adjustments.at("wavelet");
        if (!wv.is_object()) throw StoreError(2, "invalid_argument", "wavelet must be an object");
        for (const auto& kv : wv.items()) {
            if (kv.key() != "enabled" && kv.key() != "luma" && kv.key() != "chroma" &&
                kv.key() != "coarse" && kv.key() != "preset") {
                throw StoreError(2, "invalid_argument", "Unsupported wavelet key: " + kv.key());
            }
        }
        ParsedAdjustments::Wavelet w;
        if (wv.contains("enabled")) {
            if (!wv.at("enabled").is_boolean()) throw StoreError(2, "invalid_argument", "wavelet.enabled must be a boolean");
            w.enabled = wv.at("enabled").get<bool>();
        }
        if (wv.contains("preset")) {
            if (!wv.at("preset").is_string()) throw StoreError(2, "invalid_argument", "wavelet.preset must be detail, clean, or custom");
            w.preset = wv.at("preset").get<std::string>();
            if (w.preset != "detail" && w.preset != "clean" && w.preset != "custom") {
                throw StoreError(2, "invalid_argument", "wavelet.preset must be detail, clean, or custom");
            }
        }
        w.luma = roundDigits(numIn(wv, "luma", 0.0, 0.0, 100.0), 2);
        w.chroma = roundDigits(numIn(wv, "chroma", 46.0, 0.0, 100.0), 2);
        w.coarse = roundDigits(numIn(wv, "coarse", 50.0, 0.0, 100.0), 2);
        out.wavelet = w;
    }

    out.blackPoint = roundDigits(numIn(adjustments, "black_point", 0.0, -100.0, 100.0), 4);
    out.whitePoint = roundDigits(numIn(adjustments, "white_point", 0.0, -100.0, 100.0), 4);
    out.vibrance = roundDigits(numIn(adjustments, "vibrance", 0.0, -100.0, 100.0), 4);
    out.hasToneControls = (out.blackPoint != 0.0 || out.whitePoint != 0.0 || out.vibrance != 0.0);

    out.clarity = roundDigits(numIn(adjustments, "clarity", 0.0, -100.0, 100.0), 4);
    out.dehaze = roundDigits(numIn(adjustments, "dehaze", 0.0, -100.0, 100.0), 4);
    out.texture = roundDigits(numIn(adjustments, "texture", 0.0, -100.0, 100.0), 4);
    out.hasAtmosphere = (out.clarity != 0.0 || out.dehaze != 0.0 || out.texture != 0.0);

    if (adjustments.contains("calibration") && !adjustments.at("calibration").is_null()) {
        const Json& cal = adjustments.at("calibration");
        if (!cal.is_object()) throw StoreError(2, "invalid_argument", "calibration must be an object");
        static const std::unordered_set<std::string> kCalKeys = {
            "shadow_tint", "red_hue", "red_saturation",
            "green_hue", "green_saturation", "blue_hue", "blue_saturation"
        };
        for (const auto& kv : cal.items()) {
            if (kCalKeys.find(kv.key()) == kCalKeys.end()) {
                throw StoreError(2, "invalid_argument", "Unsupported calibration key: " + kv.key());
            }
        }
        const double st = roundDigits(numIn(cal, "shadow_tint", 0.0, -100.0, 100.0), 4);
        const double rh = roundDigits(numIn(cal, "red_hue", 0.0, -100.0, 100.0), 4);
        const double rs = roundDigits(numIn(cal, "red_saturation", 0.0, -100.0, 100.0), 4);
        const double gh = roundDigits(numIn(cal, "green_hue", 0.0, -100.0, 100.0), 4);
        const double gs = roundDigits(numIn(cal, "green_saturation", 0.0, -100.0, 100.0), 4);
        const double bh = roundDigits(numIn(cal, "blue_hue", 0.0, -100.0, 100.0), 4);
        const double bs = roundDigits(numIn(cal, "blue_saturation", 0.0, -100.0, 100.0), 4);
        if (st != 0.0 || rh != 0.0 || rs != 0.0 || gh != 0.0 || gs != 0.0 || bh != 0.0 || bs != 0.0) {
            out.calibration = Json{
                {"shadowTint", st},
                {"redHue", rh},
                {"redSaturation", rs},
                {"greenHue", gh},
                {"greenSaturation", gs},
                {"blueHue", bh},
                {"blueSaturation", bs},
            };
        }
    }

    if (adjustments.contains("point_color") && !adjustments.at("point_color").is_null()) {
        const Json& pc = adjustments.at("point_color");
        if (!pc.is_object() || pc.size() != 1 || !pc.contains("swatches") || !pc.at("swatches").is_array()) {
            throw StoreError(2, "invalid_argument", "point_color must contain swatches array");
        }
        if (pc.at("swatches").size() > 8) {
            throw StoreError(2, "invalid_argument", "point_color.swatches exceeds max 8");
        }
        static const std::unordered_set<std::string> kSwatchKeys = {
            "src_hue", "src_saturation", "src_luminance",
            "hue_shift", "saturation_shift", "luminance_shift", "variance",
            "range", "hue_range", "sat_range", "lum_range", "enabled",
        };
        Json swOut = Json::array();
        for (const auto& sw : pc.at("swatches")) {
            if (!sw.is_object() || !sw.contains("src_hue") || !sw.contains("src_saturation") || !sw.contains("src_luminance")) {
                throw StoreError(2, "invalid_argument", "point_color swatch missing required coordinates");
            }
            for (const auto& sk : sw.items()) {
                if (kSwatchKeys.find(sk.key()) == kSwatchKeys.end()) {
                    throw StoreError(2, "invalid_argument", "Unsupported point_color swatch key: " + sk.key());
                }
            }
            if (sw.at("src_hue").is_null() || sw.at("src_saturation").is_null() || sw.at("src_luminance").is_null()) {
                throw StoreError(2, "invalid_argument", "point_color swatch source coordinates cannot be null");
            }
            const double srcHue = roundDigits(numIn(sw, "src_hue", 0.0, 0.0, 360.0), 4);
            if (srcHue >= 360.0) throw StoreError(2, "invalid_argument", "point_color.src_hue must be < 360");
            bool enabled = true;
            if (sw.contains("enabled")) {
                if (!sw.at("enabled").is_boolean()) {
                    throw StoreError(2, "invalid_argument", "point_color.enabled must be boolean");
                }
                enabled = sw.at("enabled").get<bool>();
            }
            swOut.push_back({
                {"srcHue", srcHue},
                {"srcSaturation", roundDigits(numIn(sw, "src_saturation", 0.0, 0.0, 1.0), 6)},
                {"srcLuminance", roundDigits(numIn(sw, "src_luminance", 0.0, 0.0, 1.0), 6)},
                {"hueShift", roundDigits(numIn(sw, "hue_shift", 0.0, -100.0, 100.0), 4)},
                {"saturationShift", roundDigits(numIn(sw, "saturation_shift", 0.0, -100.0, 100.0), 4)},
                {"luminanceShift", roundDigits(numIn(sw, "luminance_shift", 0.0, -100.0, 100.0), 4)},
                {"variance", roundDigits(numIn(sw, "variance", 0.0, -100.0, 100.0), 4)},
                {"range", roundDigits(numIn(sw, "range", 50.0, 0.0, 100.0), 4)},
                {"hueRange", roundDigits(numIn(sw, "hue_range", 50.0, 0.0, 100.0), 4)},
                {"satRange", roundDigits(numIn(sw, "sat_range", 50.0, 0.0, 100.0), 4)},
                {"lumRange", roundDigits(numIn(sw, "lum_range", 50.0, 0.0, 100.0), 4)},
                {"enabled", enabled},
            });
        }
        if (!swOut.empty()) {
            out.pointColor = Json{{"swatches", std::move(swOut)}};
        }
    }

    if (adjustments.contains("selective_color") && !adjustments.at("selective_color").is_null()) {
        const Json& sc = adjustments.at("selective_color");
        if (!sc.is_object()) throw StoreError(2, "invalid_argument", "selective_color must be an object");
        for (const auto& kv : sc.items()) {
            if (kv.key() != "method" && kv.key() != "bands") {
                throw StoreError(2, "invalid_argument", "Unsupported selective_color key: " + kv.key());
            }
        }
        std::string method = "relative";
        if (sc.contains("method") && !sc.at("method").is_null()) {
            if (!sc.at("method").is_string()) throw StoreError(2, "invalid_argument", "selective_color.method must be string");
            method = sc.at("method").get<std::string>();
            if (method != "relative" && method != "absolute") throw StoreError(2, "invalid_argument", "selective_color.method invalid");
        }
        Json bandsOut = Json::object();
        static const std::array<const char*, 9> kBands = {
            "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
        };
        static const std::unordered_set<std::string> kBandSet(kBands.begin(), kBands.end());
        static const std::unordered_set<std::string> kCompSet = {"cyan", "magenta", "yellow", "black"};
        bool hasNonZeroBand = false;
        if (sc.contains("bands") && !sc.at("bands").is_null()) {
            if (!sc.at("bands").is_object()) {
                throw StoreError(2, "invalid_argument", "selective_color.bands must be an object");
            }
            const Json& bIn = sc.at("bands");
            for (const auto& kv : bIn.items()) {
                if (kBandSet.find(kv.key()) == kBandSet.end()) {
                    throw StoreError(2, "invalid_argument", "Unsupported selective_color band: " + kv.key());
                }
            }
            for (const char* bName : kBands) {
                if (bIn.contains(bName) && !bIn.at(bName).is_null()) {
                    const Json& c = bIn.at(bName);
                    if (!c.is_object()) {
                        throw StoreError(2, "invalid_argument", std::string("selective_color.bands.") + bName + " must be an object");
                    }
                    for (const auto& ckv : c.items()) {
                        if (kCompSet.find(ckv.key()) == kCompSet.end()) {
                            throw StoreError(2, "invalid_argument", "Unsupported selective_color component: " + ckv.key());
                        }
                    }
                    const double cy = roundDigits(numIn(c, "cyan", 0.0, -100.0, 100.0), 4);
                    const double mg = roundDigits(numIn(c, "magenta", 0.0, -100.0, 100.0), 4);
                    const double yl = roundDigits(numIn(c, "yellow", 0.0, -100.0, 100.0), 4);
                    const double bk = roundDigits(numIn(c, "black", 0.0, -100.0, 100.0), 4);
                    if (cy != 0.0 || mg != 0.0 || yl != 0.0 || bk != 0.0) hasNonZeroBand = true;
                    bandsOut[bName] = {{"cyan", cy}, {"magenta", mg}, {"yellow", yl}, {"black", bk}};
                } else {
                    bandsOut[bName] = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
                }
            }
        } else {
            for (const char* bName : kBands) {
                bandsOut[bName] = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
            }
        }
        if (method != "relative" || hasNonZeroBand) {
            out.selectiveColor = Json{{"method", method}, {"bands", std::move(bandsOut)}};
        }
    }

    if (adjustments.contains("bw") && !adjustments.at("bw").is_null()) {
        const Json& bw = adjustments.at("bw");
        if (!bw.is_object()) throw StoreError(2, "invalid_argument", "bw must be an object");
        for (const auto& kv : bw.items()) {
            if (kv.key() != "enabled" && kv.key() != "mixer") {
                throw StoreError(2, "invalid_argument", "Unsupported bw key: " + kv.key());
            }
        }
        bool enabled = false;
        if (bw.contains("enabled") && !bw.at("enabled").is_null()) {
            if (!bw.at("enabled").is_boolean()) {
                throw StoreError(2, "invalid_argument", "bw.enabled must be boolean");
            }
            enabled = bw.at("enabled").get<bool>();
        }
        Json mixerOut = Json::object();
        static const std::array<const char*, 8> kCh = {
            "red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"
        };
        static const std::unordered_set<std::string> kChSet(kCh.begin(), kCh.end());
        bool hasNonZeroWeight = false;
        if (bw.contains("mixer") && !bw.at("mixer").is_null()) {
            if (!bw.at("mixer").is_object()) throw StoreError(2, "invalid_argument", "bw.mixer must be an object");
            const Json& mx = bw.at("mixer");
            for (const auto& kv : mx.items()) {
                if (kChSet.find(kv.key()) == kChSet.end()) {
                    throw StoreError(2, "invalid_argument", "Unsupported bw.mixer channel: " + kv.key());
                }
            }
            for (const char* ck : kCh) {
                const double w = roundDigits(numIn(mx, ck, 0.0, -100.0, 100.0), 4);
                if (w != 0.0) hasNonZeroWeight = true;
                mixerOut[ck] = w;
            }
        } else {
            for (const char* ck : kCh) mixerOut[ck] = 0.0;
        }
        if (enabled || hasNonZeroWeight) {
            out.bwMixer = Json{{"enabled", enabled}, {"mixer", std::move(mixerOut)}};
        }
    }

    if (adjustments.contains("sharpen_v2") && !adjustments.at("sharpen_v2").is_null()) {
        const Json& sv = adjustments.at("sharpen_v2");
        if (!sv.is_object()) throw StoreError(2, "invalid_argument", "sharpen_v2 must be an object");
        for (const auto& kv : sv.items()) {
            if (kv.key() != "luminance_v2" && kv.key() != "radius" &&
                kv.key() != "detail" && kv.key() != "masking") {
                throw StoreError(2, "invalid_argument", "Unsupported sharpen_v2 key: " + kv.key());
            }
        }
        bool lumV2 = false;
        if (sv.contains("luminance_v2") && !sv.at("luminance_v2").is_null()) {
            if (!sv.at("luminance_v2").is_boolean()) {
                throw StoreError(2, "invalid_argument", "sharpen_v2.luminance_v2 must be boolean");
            }
            lumV2 = sv.at("luminance_v2").get<bool>();
        }
        const double radius = roundDigits(numIn(sv, "radius", 1.0, 0.5, 3.0), 4);
        const double detail = roundDigits(numIn(sv, "detail", 25.0, 0.0, 100.0), 4);
        const double masking = roundDigits(numIn(sv, "masking", 0.0, 0.0, 100.0), 4);
        if (lumV2 || radius != 1.0 || detail != 25.0 || masking != 0.0) {
            out.sharpenV2 = Json{
                {"luminanceV2", lumV2},
                {"radius", radius},
                {"detail", detail},
                {"masking", masking},
            };
        }
    }

    if (adjustments.contains("film_optics") && !adjustments.at("film_optics").is_null()) {
        const Json& fo = adjustments.at("film_optics");
        if (!fo.is_object()) throw StoreError(2, "invalid_argument", "film_optics must be an object");
        static const std::unordered_set<std::string> kFoKeys = {
            "halation_amount", "halation_threshold", "halation_radius", "halation_hue",
            "bloom_amount", "bloom_threshold", "bloom_radius",
        };
        for (const auto& kv : fo.items()) {
            if (kFoKeys.find(kv.key()) == kFoKeys.end()) {
                throw StoreError(2, "invalid_argument", "Unsupported film_optics key: " + kv.key());
            }
        }
        const double hAmt = roundDigits(numIn(fo, "halation_amount", 0.0, 0.0, 100.0), 4);
        const double hThr = roundDigits(numIn(fo, "halation_threshold", 75.0, 0.0, 100.0), 4);
        const double hRad = roundDigits(numIn(fo, "halation_radius", 35.0, 0.0, 100.0), 4);
        const double hHue = roundDigits(numIn(fo, "halation_hue", 0.0, -100.0, 100.0), 4);
        const double bAmt = roundDigits(numIn(fo, "bloom_amount", 0.0, 0.0, 100.0), 4);
        const double bThr = roundDigits(numIn(fo, "bloom_threshold", 70.0, 0.0, 100.0), 4);
        const double bRad = roundDigits(numIn(fo, "bloom_radius", 40.0, 0.0, 100.0), 4);
        if (hAmt != 0.0 || hThr != 75.0 || hRad != 35.0 || hHue != 0.0 ||
            bAmt != 0.0 || bThr != 70.0 || bRad != 40.0) {
            out.filmOptics = Json{
                {"halationAmount", hAmt},
                {"halationThreshold", hThr},
                {"halationRadius", hRad},
                {"halationHue", hHue},
                {"bloomAmount", bAmt},
                {"bloomThreshold", bThr},
                {"bloomRadius", bRad},
            };
        }
    }

    if (adjustments.contains("optical_diffusion") && !adjustments.at("optical_diffusion").is_null()) {
        validateOpticalDiffusionObject(adjustments.at("optical_diffusion"), "optical_diffusion");
        out.opticalDiffusion = adjustments.at("optical_diffusion");
    }
    if (adjustments.contains("film_emulsion") && !adjustments.at("film_emulsion").is_null()) {
        validateFilmEmulsionObject(adjustments.at("film_emulsion"), "film_emulsion");
        out.filmEmulsion = adjustments.at("film_emulsion");
    }

    if (adjustments.contains("tone_curve") && !adjustments.at("tone_curve").is_null()) {
        const Json& tcIn = adjustments.at("tone_curve");
        if (!tcIn.is_object()) throw StoreError(2, "invalid_argument", "tone_curve must be an object");
        for (const auto& kv : tcIn.items()) {
            if (kv.key() != "mode" && kv.key() != "points" && kv.key() != "channels" &&
                kv.key() != "apply_to_luminosity" && kv.key() != "parametric") {
                throw StoreError(2, "invalid_argument", "Unsupported tone_curve key: " + kv.key());
            }
        }
        const Json masterIn = {
            {"mode", tcIn.contains("mode") ? tcIn.at("mode") : Json("legacy")},
            {"points", tcIn.contains("points") ? tcIn.at("points") : Json::array()},
        };
        const Json master = validateToneCurveShape(masterIn, "tone_curve");
        Json tcOut = {{"mode", master.at("mode")}, {"points", master.at("points")}};
        if (master.at("mode") == "custom") {
            out.sCurvePct = 0.0;
        }
        if (tcIn.contains("channels") && !tcIn.at("channels").is_null()) {
            const Json& ch = tcIn.at("channels");
            if (!ch.is_object()) {
                throw StoreError(2, "invalid_argument", "tone_curve.channels must be an object");
            }
            Json chOut = Json::object();
            for (const auto& kv : ch.items()) {
                if (kv.key() != "red" && kv.key() != "green" && kv.key() != "blue") {
                    throw StoreError(2, "invalid_argument", "tone_curve.channels must be a subset of red, green, blue");
                }
                chOut[kv.key()] = validateToneCurveShape(kv.value(), "tone_curve.channels." + kv.key());
            }
            if (!chOut.empty()) tcOut["channels"] = std::move(chOut);
        }
        if (tcIn.contains("apply_to_luminosity")) {
            if (!tcIn.at("apply_to_luminosity").is_boolean()) {
                throw StoreError(2, "invalid_argument", "tone_curve.apply_to_luminosity must be bool");
            }
            if (tcIn.at("apply_to_luminosity").get<bool>()) {
                tcOut["apply_to_luminosity"] = true;
            }
        }
        if (tcIn.contains("parametric") && !tcIn.at("parametric").is_null()) {
            const Json pValid = validateParametricCurve(tcIn.at("parametric"), "tone_curve.parametric");
            Json pRounded = Json::object();
            for (const auto& kv : pValid.items()) {
                pRounded[kv.key()] = roundDigits(kv.value().get<double>(), 4);
            }
            if (pRounded.at("split_shadow").get<double>() + 0.02 > pRounded.at("split_midtone").get<double>() ||
                pRounded.at("split_midtone").get<double>() + 0.02 > pRounded.at("split_highlight").get<double>()) {
                throw StoreError(2, "invalid_argument", "tone_curve.parametric split points violate split_min_gap after rounding");
            }
            tcOut["parametric"] = std::move(pRounded);
        }
        out.toneCurveConfig = std::move(tcOut);
    }

    if (adjustments.contains("color_grading") && !adjustments.at("color_grading").is_null()) {
        const Json& cgIn = adjustments.at("color_grading");
        if (!cgIn.is_object()) throw StoreError(2, "invalid_argument", "color_grading must be an object");
        for (const auto& kv : cgIn.items()) {
            if (kv.key() != "shadows" && kv.key() != "midtones" && kv.key() != "highlights" &&
                kv.key() != "global" && kv.key() != "blending" && kv.key() != "balance") {
                throw StoreError(2, "invalid_argument", "Unsupported color_grading key: " + kv.key());
            }
        }
        Json cgOut = Json::object();
        auto roundWheel = [](const GradingWheelVal& w, const std::string& zone) -> Json {
            const double hueR = roundDigits(w.hue, 4);
            if (!(hueR >= 0.0 && hueR < 360.0)) {
                throw StoreError(2, "invalid_argument", "color_grading." + zone + ".hue must be strictly < 360.0");
            }
            return Json{
                {"hue", hueR},
                {"saturation", roundDigits(w.saturation, 4)},
                {"luminance", roundDigits(w.luminance, 4)},
            };
        };
        for (const char* zone : {"shadows", "midtones", "highlights"}) {
            if (cgIn.contains(zone) && !cgIn.at(zone).is_null()) {
                cgOut[zone] = roundWheel(validateGradingWheel(cgIn.at(zone), std::string("color_grading.") + zone), zone);
            } else {
                cgOut[zone] = Json{{"hue", 0.0}, {"saturation", 0.0}, {"luminance", 0.0}};
            }
        }
        if (cgIn.contains("global") && !cgIn.at("global").is_null()) {
            cgOut["global"] = roundWheel(validateGradingWheel(cgIn.at("global"), "color_grading.global"), "global");
        }
        if (cgIn.contains("blending")) {
            cgOut["blending"] = roundDigits(numIn(cgIn, "blending", 50.0, 0.0, 100.0), 4);
        }
        if (cgIn.contains("balance")) {
            cgOut["balance"] = roundDigits(numIn(cgIn, "balance", 0.0, -100.0, 100.0), 4);
        }
        out.colorGradingCanonical = std::move(cgOut);
    }

    if (adjustments.contains("hsl") && !adjustments.at("hsl").is_null()) {
        const Json& hIn = adjustments.at("hsl");
        if (!hIn.is_object() || hIn.size() != 3 ||
            !hIn.contains("hue") || !hIn.contains("saturation") || !hIn.contains("lightness")) {
            throw StoreError(2, "invalid_argument", "hsl must contain hue, saturation, lightness arrays of length 8");
        }
        Json hOut = Json::object();
        for (const char* axis : {"hue", "saturation", "lightness"}) {
            const Json& arr = hIn.at(axis);
            if (!arr.is_array() || arr.size() != 8) {
                throw StoreError(2, "invalid_argument", std::string("hsl.") + axis + " must contain 8 numbers in [-100, 100]");
            }
            Json axisOut = Json::array();
            for (const Json& v : arr) {
                if (!isFiniteNumberJson(v) || v.get<double>() < -100.0 || v.get<double>() > 100.0) {
                    throw StoreError(2, "invalid_argument", std::string("hsl.") + axis + " must contain 8 numbers in [-100, 100]");
                }
                axisOut.push_back(v.get<double>());
            }
            hOut[axis] = std::move(axisOut);
        }
        out.hsl = std::move(hOut);
    }

    if (adjustments.contains("photo_effects") && !adjustments.at("photo_effects").is_null()) {
        const Json& eff = adjustments.at("photo_effects");
        if (!eff.is_object()) throw StoreError(2, "invalid_argument", "photo_effects must be an object");
        static const std::unordered_set<std::string> kEffKeys = {
            "vignette_amount", "vignette_midpoint", "vignette_roundness", "vignette_feather",
            "vignette_highlights", "grain_amount", "grain_size", "grain_roughness",
            "grain_tone_curve", "grain_format_preset",
        };
        for (const auto& kv : eff.items()) {
            if (kEffKeys.find(kv.key()) == kEffKeys.end()) {
                throw StoreError(2, "invalid_argument", "Unsupported photo_effects key: " + kv.key());
            }
        }
        ParsedAdjustments::Effects e;
        e.vignetteAmount = roundDigits(numIn(eff, "vignette_amount", 0.0, -100.0, 100.0), 2);
        e.vignetteMidpoint = roundDigits(numIn(eff, "vignette_midpoint", 50.0, 0.0, 100.0), 2);
        e.vignetteRoundness = roundDigits(numIn(eff, "vignette_roundness", 0.0, -100.0, 100.0), 2);
        e.vignetteFeather = roundDigits(numIn(eff, "vignette_feather", 50.0, 0.0, 100.0), 2);
        e.vignetteHighlights = roundDigits(numIn(eff, "vignette_highlights", 0.0, 0.0, 100.0), 2);
        e.grainAmount = roundDigits(numIn(eff, "grain_amount", 0.0, 0.0, 100.0), 2);
        e.grainSize = roundDigits(numIn(eff, "grain_size", 25.0, 0.0, 100.0), 2);
        e.grainRoughness = roundDigits(numIn(eff, "grain_roughness", 50.0, 0.0, 100.0), 2);
        if (eff.contains("grain_tone_curve")) {
            if (!eff.at("grain_tone_curve").is_string()) throw StoreError(2, "invalid_argument", "grain_tone_curve must be string");
            e.grainToneCurve = eff.at("grain_tone_curve").get<std::string>();
            if (e.grainToneCurve != "legacy" && e.grainToneCurve != "negative_asymmetric")
                throw StoreError(2, "invalid_argument", "Unsupported grain_tone_curve");
        }
        if (eff.contains("grain_format_preset")) {
            if (!eff.at("grain_format_preset").is_string()) throw StoreError(2, "invalid_argument", "grain_format_preset must be string");
            e.grainFormatPreset = eff.at("grain_format_preset").get<std::string>();
            if (e.grainFormatPreset != "custom" && e.grainFormatPreset != "135" && e.grainFormatPreset != "120")
                throw StoreError(2, "invalid_argument", "Unsupported grain_format_preset");
        }
        out.effects = e;
    }

    if (adjustments.contains("lens_correction") && !adjustments.at("lens_correction").is_null()) {
        const Json& lc = adjustments.at("lens_correction");
        if (!lc.is_object()) throw StoreError(2, "invalid_argument", "lens_correction must be an object");
        for (const auto& kv : lc.items()) {
            if (kv.key() != "distortion" && kv.key() != "tca" && kv.key() != "vignetting" &&
                kv.key() != "auto_crop" && kv.key() != "profile_id" &&
                kv.key() != "defringe_purple_amount" && kv.key() != "defringe_purple_hue" &&
                kv.key() != "defringe_green_amount" && kv.key() != "defringe_green_hue") {
                throw StoreError(2, "invalid_argument", "Unsupported lens_correction key: " + kv.key());
            }
        }
        ParsedAdjustments::Lens l;
        auto readBool = [&](const char* k, bool fallback) {
            if (!lc.contains(k)) return fallback;
            if (!lc.at(k).is_boolean()) throw StoreError(2, "invalid_argument", std::string("lens_correction.") + k + " must be a boolean");
            return lc.at(k).get<bool>();
        };
        l.distortion = readBool("distortion", false);
        l.tca = readBool("tca", false);
        l.vignetting = readBool("vignetting", false);
        l.autoCrop = readBool("auto_crop", true);
        if (lc.contains("profile_id") && !lc.at("profile_id").is_null()) {
            if (!lc.at("profile_id").is_string() || lc.at("profile_id").get<std::string>().empty()) {
                throw StoreError(2, "invalid_argument", "lens_correction.profile_id must be a nonempty string or null");
            }
            l.profileId = lc.at("profile_id").get<std::string>();
        }
        l.defringePurpleAmount = roundDigits(numIn(lc, "defringe_purple_amount", 0.0, 0.0, 20.0), 4);
        l.defringePurpleHue = roundDigits(numIn(lc, "defringe_purple_hue", 50.0, 0.0, 100.0), 4);
        l.defringeGreenAmount = roundDigits(numIn(lc, "defringe_green_amount", 0.0, 0.0, 20.0), 4);
        l.defringeGreenHue = roundDigits(numIn(lc, "defringe_green_hue", 50.0, 0.0, 100.0), 4);
        out.lens = l;
    }

    if (adjustments.contains("geometry") && !adjustments.at("geometry").is_null()) {
        const Json& gIn = adjustments.at("geometry");
        if (!gIn.is_object()) throw StoreError(2, "invalid_argument", "geometry must be an object");
        static const std::unordered_set<std::string> kGeomKeys = {
            "crop_x", "crop_y", "crop_width", "crop_height", "quarter_turns",
            "flip_horizontal", "flip_vertical", "straighten_degrees",
            "perspective_horizontal", "perspective_vertical",
        };
        for (const auto& kv : gIn.items()) {
            if (kGeomKeys.find(kv.key()) == kGeomKeys.end()) {
                throw StoreError(2, "invalid_argument", "Unsupported geometry key: " + kv.key());
            }
        }
        ParsedAdjustments::Geometry g;
        if (gIn.contains("quarter_turns")) {
            int64_t qt = 0;
            if (!isStrictIntJson(gIn.at("quarter_turns"), qt) || qt < 0 || qt > 3) {
                throw StoreError(2, "invalid_argument", "geometry.quarter_turns must be 0, 1, 2, or 3");
            }
            g.quarterTurns = static_cast<int>(qt);
        }
        auto readBool = [&](const char* k) {
            if (!gIn.contains(k)) return false;
            if (!gIn.at(k).is_boolean()) throw StoreError(2, "invalid_argument", std::string("geometry.") + k + " must be a boolean");
            return gIn.at(k).get<bool>();
        };
        g.flipHorizontal = readBool("flip_horizontal");
        g.flipVertical = readBool("flip_vertical");
        g.cropX = roundDigits(numIn(gIn, "crop_x", 0.0, 0.0, 1.0), 6);
        g.cropY = roundDigits(numIn(gIn, "crop_y", 0.0, 0.0, 1.0), 6);
        g.cropWidth = roundDigits(numIn(gIn, "crop_width", 1.0, 0.0, 1.0, true), 6);
        g.cropHeight = roundDigits(numIn(gIn, "crop_height", 1.0, 0.0, 1.0, true), 6);
        if (g.cropWidth <= 0.0 || g.cropHeight <= 0.0) {
            throw StoreError(2, "invalid_argument", "geometry.crop_width and crop_height must be > 0");
        }
        if (g.cropX + g.cropWidth > 1.0 || g.cropY + g.cropHeight > 1.0) {
            throw StoreError(2, "invalid_argument", "geometry crop bounds must satisfy crop_x + crop_width <= 1.0 and crop_y + crop_height <= 1.0");
        }
        g.straightenDegrees = roundDigits(numIn(gIn, "straighten_degrees", 0.0, -45.0, 45.0), 4);
        g.perspectiveHorizontal = roundDigits(numIn(gIn, "perspective_horizontal", 0.0, -1.0, 1.0), 6);
        g.perspectiveVertical = roundDigits(numIn(gIn, "perspective_vertical", 0.0, -1.0, 1.0), 6);
        out.geometry = g;
    }

    if (adjustments.contains("local_masks") && !adjustments.at("local_masks").is_null()) {
        out.localMasks = validateAndCanonicalizeV22Block(adjustments.at("local_masks"), true);
    }
    if (adjustments.contains("spot_heal") && !adjustments.at("spot_heal").is_null()) {
        out.spotHeal = validateAndCanonicalizeV22Block(adjustments.at("spot_heal"), false);
    }

    return out;
}

} // namespace gui_store
} // namespace sony2fuji
