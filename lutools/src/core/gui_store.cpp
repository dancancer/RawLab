#include "sony2fuji/gui_store.h"

#include "core/edit_recipe_params.h"
#include "core/edit_store_sqlite.h"
#include "core/photo_local_masks.h"
#include "core/photo_spot_heal.h"
#include "nlohmann/json.hpp"
#include "platform/file_lock.h"
#include "sony2fuji/edit_recipe.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sony2fuji {
namespace gui_store {
namespace {

using Json = nlohmann::json;
using platform::MacFileIdentity;
using platform::StoreError;
using platform::WindowsFileIdentity;
using store::EditStoreSqlite;
using store::PresetCallbacks;
using store::StorePlatform;
using store::dumpCompactJson;
using store::isFiniteNumberJson;
using store::isStrictIntJson;
using store::parseStrictJsonObject;
using store::roundDigits;
using store::validateParametricCurve;
using store::validateRecipeContext;
using store::validateToneCurveShape;
using store::validateTransferValues;
using store::validateGradingWheel;
using store::validateOpticalDiffusionObject;
using store::validateFilmEmulsionObject;
using store::GradingWheelVal;
using store::hdrSupportedFields;

// ---------------------------------------------------------------------------
// Adjustments Input Validation (Shared across macOS & Windows sync_photo_edit)
// ---------------------------------------------------------------------------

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

struct ParsedAdjustments {
    int procVer = 3;
    std::string x3fMode = "normal-v1";
    // raw_detail：未给出时为空；null 与 "on" 都表示恢复默认开启。
    std::optional<bool> rawDetail;
    std::string expModeCanonical = "preview";
    std::string wbModeInput = "camera";
    double effectiveTemp = 6500.0;
    double effectiveTint = 0.0;
    double exposure = 0.0;
    double strength = 1.0;
    double contrastPct = 0.0;
    double highlightsPct = 0.0;
    double shadowsPct = 0.0;
    double sCurvePct = 0.0;
    double saturationPct = 0.0;
    double sharpeningPct = 0.0;
    int rawDenoise = 0;
    bool aiDenoiseEnabled = false;
    std::optional<double> aiDenoiseBlend;
    std::optional<int> chromaNoiseReduction;
    struct Wavelet {
        bool enabled = false;
        double luma = 0.0;
        double chroma = 46.0;
        double coarse = 50.0;
        std::string preset = "detail";
    };
    std::optional<Wavelet> wavelet;
    double blackPoint = 0.0;
    double whitePoint = 0.0;
    double vibrance = 0.0;
    bool hasToneControls = false;
    double clarity = 0.0;
    double dehaze = 0.0;
    double texture = 0.0;
    bool hasAtmosphere = false;
    std::optional<Json> calibration;
    std::optional<Json> pointColor;
    std::optional<Json> selectiveColor;
    std::optional<Json> bwMixer;
    std::optional<Json> sharpenV2;
    std::optional<Json> filmOptics;
    std::optional<Json> opticalDiffusion;
    std::optional<Json> filmEmulsion;
    std::optional<Json> toneCurveConfig;
    std::optional<Json> colorGradingCanonical; // lowercase keys
    std::optional<Json> hsl;                   // {hue:[8], saturation:[8], lightness:[8]}
    struct Effects {
        double vignetteAmount = 0.0;
        double vignetteMidpoint = 50.0;
        double vignetteRoundness = 0.0;
        double vignetteFeather = 50.0;
        double vignetteHighlights = 0.0;
        double grainAmount = 0.0;
        double grainSize = 25.0;
        double grainRoughness = 50.0;
        std::string grainToneCurve = "legacy";
        std::string grainFormatPreset = "custom";
    };
    std::optional<Effects> effects;
    struct Lens {
        bool distortion = false;
        bool tca = false;
        bool vignetting = false;
        bool autoCrop = true;
        std::optional<std::string> profileId;
        double defringePurpleAmount = 0.0;
        double defringePurpleHue = 50.0;
        double defringeGreenAmount = 0.0;
        double defringeGreenHue = 50.0;
    };
    std::optional<Lens> lens;
    struct Geometry {
        double cropX = 0.0;
        double cropY = 0.0;
        double cropWidth = 1.0;
        double cropHeight = 1.0;
        int quarterTurns = 0;
        bool flipHorizontal = false;
        bool flipVertical = false;
        double straightenDegrees = 0.0;
        double perspectiveHorizontal = 0.0;
        double perspectiveVertical = 0.0;
    };
    std::optional<Geometry> geometry;
    std::optional<Json> localMasks;
    std::optional<Json> spotHeal;
    int masterRecipeSettingsVersion = 3;
    std::optional<std::string> masterRecipeId;
    std::string filmId;

    // Track which canonical adjustment inputs were explicitly passed (non-null or explicit null reset)
    std::unordered_set<std::string> explicitInputs;
    std::unordered_set<std::string> explicitNulls;
    bool hasWhiteBalanceMode = false;
    bool hasTemp = false;
    bool hasTint = false;
};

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

// ---------------------------------------------------------------------------
// macOS Edits/edits.json Codec
// ---------------------------------------------------------------------------

std::pair<Json, std::unordered_set<std::string>> buildMacEditState(
    const ParsedAdjustments& adj,
    bool isRaster) {
    const std::string expModeCn =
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
    if (adj.localMasks.has_value() || adj.spotHeal.has_value()) {
        settings["schemaVersion"] = 22;
    }
    if (adj.masterRecipeId.has_value()) {
        settings["masterRecipeID"] = *adj.masterRecipeId;
    }
    // 与 Swift 一致：只在关闭时写 rawDetail:false，开启是默认值不落盘。
    if (adj.rawDetail.has_value() && !*adj.rawDetail) {
        settings["rawDetail"] = false;
    }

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
        std::optional<int> oldProcVer;
        if (hasExistingSettings && existingState.at("settings").contains("processing") &&
            existingState.at("settings").at("processing").is_object() &&
            existingState.at("settings").at("processing").contains("version") &&
            existingState.at("settings").at("processing").at("version").is_number_integer()) {
            oldProcVer = existingState.at("settings").at("processing").at("version").get<int>();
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
                if (k == "chromaNoiseReduction" || k == "toneControls" || k == "atmosphere") {
                    continue;
                }
                if (explicitKeys.count(k) || !mergedSettings.contains(k)) {
                    mergedSettings[k] = v;
                }
            }
            auto touched = [&](const char* key) -> bool {
                return adj.explicitInputs.count(key) > 0 || adj.explicitNulls.count(key) > 0;
            };
            static const std::array<std::pair<const char*, const char*>, 19> kResetEraseKeys = {{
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
            if (mergedSettings.contains("localMasks") || mergedSettings.contains("spotHeal")) {
                if (!mergedSettings.contains("schemaVersion") ||
                    (mergedSettings.at("schemaVersion").is_number_integer() &&
                     mergedSettings.at("schemaVersion").get<int>() < 22)) {
                    mergedSettings["schemaVersion"] = 22;
                }
            } else if ((touched("local_masks") || touched("spot_heal")) &&
                       mergedSettings.contains("schemaVersion") &&
                       mergedSettings.at("schemaVersion").is_number_integer() &&
                       mergedSettings.at("schemaVersion").get<int>() == 22) {
                mergedSettings.erase("schemaVersion");
            }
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
            mergedSettings["supportsRawNoiseReduction"] = !isRaster;
        } else {
            mergedSettings = newState.at("settings");
        }

        std::optional<int> newProcVer;
        if (mergedSettings.contains("processing") && mergedSettings.at("processing").is_object() &&
            mergedSettings.at("processing").contains("version") &&
            mergedSettings.at("processing").at("version").is_number_integer()) {
            newProcVer = mergedSettings.at("processing").at("version").get<int>();
        }
        if ((!oldProcVer.has_value() || *oldProcVer != 4) && !adj.rawDetail.has_value()) {
            mergedSettings.erase("rawDetail");
        }
        if (!oldProcVer.has_value() || *oldProcVer != 4 || newProcVer != 4) {
            mergedSettings.erase("inputProfile");
        }
        if (adj.rawDetail.has_value()) {
            if (*adj.rawDetail) mergedSettings.erase("rawDetail");
            else mergedSettings["rawDetail"] = false;
        }
        if (mergedSettings.contains("rawDetail") && mergedSettings.at("rawDetail") == false && newProcVer != 4) {
            if (adj.rawDetail.has_value()) {
                throw StoreError(2, "invalid_argument", "raw_detail off requires a RAW photo at processing_version 4");
            }
            // 版本改离 v4 时恢复默认开启（与客户端一致），否则核心会拒绝该记录。
            mergedSettings.erase("rawDetail");
        }
        if (ctx.hasMigrationMap && explicitKeys.count("processing") && oldProcVer != newProcVer) {
            clearMigration = true;
        }

        Json finalState = existingState;
        if (adj.masterRecipeId.has_value() && existingRecipeId != adj.masterRecipeId &&
            !adj.explicitInputs.count("master_recipe_settings_version")) {
            mergedSettings["masterRecipeSettingsVersion"] = adj.masterRecipeSettingsVersion;
        }
        finalState["settings"] = std::move(mergedSettings);
        if (adj.masterRecipeId.has_value()) {
            finalState["masterRecipeID"] = *adj.masterRecipeId;
            finalState["filmID"] = "";
        } else if (!adj.filmId.empty()) {
            finalState["filmID"] = adj.filmId;
            finalState["masterRecipeID"] = nullptr;
            finalState["settings"].erase("masterRecipeID");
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
        if (adj.rawDetail.has_value() && !*adj.rawDetail && adj.procVer != 4) {
            throw StoreError(2, "invalid_argument", "raw_detail off requires a RAW photo at processing_version 4");
        }
        outFinalState = newState;
        finalRecord = {{"identity", identityJson}, {"state", outFinalState}};
        if (ctx.hasMigrationMap && explicitKeys.count("processing")) {
            clearMigration = true;
        }
    }

    EditStoreSqlite::EditSyncBridgeUpdate update;
    update.identityJson = dumpCompactJson(identityJson);
    update.canonicalStateJson = dumpCompactJson(outFinalState);
    update.rawRecordSlice = dumpCompactJson(finalRecord);
    update.clearMigration = clearMigration;
    update.updatedAtMs = platform::currentUnixMillis();
    return update;
}

// ---------------------------------------------------------------------------
// Windows Edits/edits.json Codec
// ---------------------------------------------------------------------------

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

    const int expModeInt = (adj.expModeCanonical == "scene") ? 0 : (adj.expModeCanonical == "preview" ? 1 : 2);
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
        std::optional<int> oldProcVer;
        if (existingSettings.contains("Processing") && existingSettings.at("Processing").is_object() &&
            existingSettings.at("Processing").contains("version") &&
            existingSettings.at("Processing").at("version").is_number_integer()) {
            oldProcVer = existingSettings.at("Processing").at("version").get<int>();
        }

        Json mergedSettings = existingSettings;
        mergedSettings["SettingsVersion"] = 2;

        auto touched = [&](const char* key) -> bool {
            return adj.explicitInputs.count(key) > 0 || adj.explicitNulls.count(key) > 0;
        };
        std::array<double, 10> vals = extractOrMigrateWindowsValues(existingSettings);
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

        if (adj.explicitInputs.count("exposure_mode") || !mergedSettings.contains("ExposureMode")) {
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
        if (mergedSettings.contains("LocalMasks") || mergedSettings.contains("SpotHeal")) {
            if (!mergedSettings.contains("SchemaVersion") ||
                (mergedSettings.at("SchemaVersion").is_number_integer() &&
                 mergedSettings.at("SchemaVersion").get<int>() < 22)) {
                mergedSettings["SchemaVersion"] = 22;
            }
        } else if ((touched("local_masks") || touched("spot_heal")) &&
                   mergedSettings.contains("SchemaVersion") &&
                   mergedSettings.at("SchemaVersion").is_number_integer() &&
                   mergedSettings.at("SchemaVersion").get<int>() == 22) {
            mergedSettings.erase("SchemaVersion");
        }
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
        std::optional<std::string> existingRecipeId;
        if (mergedSettings.contains("MasterRecipeID") && mergedSettings.at("MasterRecipeID").is_string() &&
            !mergedSettings.at("MasterRecipeID").get<std::string>().empty()) {
            existingRecipeId = mergedSettings.at("MasterRecipeID").get<std::string>();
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
            finalRecord["Look"] = nullptr;
        } else if (!adj.filmId.empty()) {
            mergedSettings["MasterRecipeID"] = nullptr;
            finalRecord["Look"] = adj.filmId;
        } else if (!finalRecord.contains("Look")) {
            finalRecord["Look"] = nullptr;
        }

        std::optional<int> newProcVer;
        if (mergedSettings.contains("Processing") && mergedSettings.at("Processing").is_object() &&
            mergedSettings.at("Processing").contains("version") &&
            mergedSettings.at("Processing").at("version").is_number_integer()) {
            newProcVer = mergedSettings.at("Processing").at("version").get<int>();
        }
        if ((!oldProcVer.has_value() || *oldProcVer != 4) && !adj.rawDetail.has_value()) {
            mergedSettings.erase("RawDetail");
        }
        if (!oldProcVer.has_value() || *oldProcVer != 4 || newProcVer != 4) {
            mergedSettings.erase("InputProfile");
        }
        if (adj.rawDetail.has_value()) {
            if (*adj.rawDetail) mergedSettings.erase("RawDetail");
            else mergedSettings["RawDetail"] = false;
        }
        if (mergedSettings.contains("RawDetail") && mergedSettings.at("RawDetail") == false && newProcVer != 4) {
            if (adj.rawDetail.has_value()) {
                throw StoreError(2, "invalid_argument", "raw_detail off requires a RAW photo at processing_version 4");
            }
            mergedSettings.erase("RawDetail");
        }
        if (ctx.hasMigrationMap && explicitProc && oldProcVer != newProcVer) {
            clearMigration = true;
        }

        finalRecord["Settings"] = std::move(mergedSettings);
    } else {
        if (adj.rawDetail.has_value() && !*adj.rawDetail && adj.procVer != 4) {
            throw StoreError(2, "invalid_argument", "raw_detail off requires a RAW photo at processing_version 4");
        }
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
        if (adj.rawDetail.has_value() && !*adj.rawDetail) {
            settings["RawDetail"] = false;
        }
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
        if (adj.colorGradingCanonical.has_value()) {
            settings["ColorGrading"] = buildWindowsColorGrading(*adj.colorGradingCanonical);
        }
        if (adj.toneCurveConfig.has_value()) {
            settings["Curve"] = *adj.toneCurveConfig;
        }
        if (adj.localMasks.has_value()) settings["LocalMasks"] = *adj.localMasks;
        if (adj.spotHeal.has_value()) settings["SpotHeal"] = *adj.spotHeal;
        if (adj.localMasks.has_value() || adj.spotHeal.has_value()) {
            settings["SchemaVersion"] = 22;
        }

        finalRecord = {
            {"Identity", identityJson},
            {"Settings", std::move(settings)},
            {"Look", (!adj.masterRecipeId.has_value() && !adj.filmId.empty()) ? Json(adj.filmId) : Json(nullptr)},
        };
        if (ctx.hasMigrationMap && explicitProc) {
            clearMigration = true;
        }
    }

    const Json lookVal = finalRecord.value("Look", Json(nullptr));
    const Json masterVal = finalRecord.at("Settings").value("MasterRecipeID", Json(nullptr));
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

GuiStoreResult makeError(const StoreError& err) {
    GuiStoreStatus status = GuiStoreStatus::InvalidArgument;
    switch (err.status) {
        case 2: status = GuiStoreStatus::InvalidArgument; break;
        case 3: status = GuiStoreStatus::IoError; break;
        case 4: status = GuiStoreStatus::Unsupported; break;
        case 5: status = GuiStoreStatus::OutOfMemory; break;
        case 6: status = GuiStoreStatus::OutputIoError; break;
        case 7: status = GuiStoreStatus::Cancelled; break;
        case 8: status = GuiStoreStatus::AiNotReady; break;
        default: status = GuiStoreStatus::InvalidArgument; break;
    }
    return GuiStoreResult{false, status, err.code, err.what(), ""};
}

} // namespace

std::optional<GuiStorePlatform> currentHostPlatform() {
#if defined(__APPLE__)
    return GuiStorePlatform::MacOS;
#elif defined(_WIN32)
    return GuiStorePlatform::Windows;
#else
    return std::nullopt;
#endif
}

GuiStoreResult savePresetFromRequestJson(const std::string& requestJson, const GuiStoreOptions& options) {
    try {
        const Json req = parseStrictJsonObject(requestJson, 2, "invalid_argument");
        static const std::unordered_set<std::string> kAllowedReq = {
            "data_dir", "name", "values", "is_raw", "processing_version",
            "overwrite", "recipe_context", "hdr_processing_version",
        };
        for (const auto& kv : req.items()) {
            if (kAllowedReq.find(kv.key()) == kAllowedReq.end()) {
                throw StoreError(2, "invalid_argument", "Unsupported save_preset request field: " + kv.key());
            }
        }
        if (!req.contains("data_dir") || !req.at("data_dir").is_string() || req.at("data_dir").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "save_preset requires nonempty string 'data_dir'");
        }
        if (!req.contains("name") || !req.at("name").is_string()) {
            throw StoreError(2, "invalid_argument", "save_preset requires string 'name'");
        }
        if (!req.contains("values") || !req.at("values").is_object()) {
            throw StoreError(2, "invalid_argument", "save_preset requires object 'values'");
        }

        const std::string dataDirStr = req.at("data_dir").get<std::string>();
        const std::string rawName = req.at("name").get<std::string>();
        const std::string normalizedName = platform::normalizePresetNameUtf8(rawName);
        if (normalizedName.empty()) {
            throw StoreError(2, "invalid_argument", "Preset name cannot be empty");
        }

        std::optional<int> hdrProcVer;
        if (req.contains("hdr_processing_version") && !req.at("hdr_processing_version").is_null()) {
            int64_t hv = 0;
            if (!isStrictIntJson(req.at("hdr_processing_version"), hv) || hv < 1 || hv > 10) {
                throw StoreError(2, "invalid_argument", "hdr_processing_version must be 1..10");
            }
            hdrProcVer = static_cast<int>(hv);
        }

        bool effectiveIsRaw = !hdrProcVer.has_value();
        if (req.contains("is_raw") && !req.at("is_raw").is_null()) {
            if (!req.at("is_raw").is_boolean()) {
                throw StoreError(2, "invalid_argument", "is_raw must be a boolean");
            }
            effectiveIsRaw = req.at("is_raw").get<bool>();
        }

        int procVer = 3;
        if (req.contains("processing_version")) {
            int64_t pv = 0;
            // 预设记录的是来源版本；应用时目标保留自己的处理身份，支持 1–4。
            if (!isStrictIntJson(req.at("processing_version"), pv) || pv < 1 || pv > 4) {
                throw StoreError(2, "invalid_argument", "processing_version must be 1, 2, 3, or 4");
            }
            procVer = static_cast<int>(pv);
        }

        bool overwrite = false;
        if (req.contains("overwrite")) {
            if (!req.at("overwrite").is_boolean()) {
                throw StoreError(2, "invalid_argument", "overwrite must be a boolean");
            }
            overwrite = req.at("overwrite").get<bool>();
        }

        Json recipeCtx = nullptr;
        const Json* recipeCtxPtr = nullptr;
        if (req.contains("recipe_context") && !req.at("recipe_context").is_null()) {
            recipeCtx = req.at("recipe_context");
            validateRecipeContext(recipeCtx);
            recipeCtxPtr = &recipeCtx;
        }

        const bool isHdr = hdrProcVer.has_value();
        const Json& values = req.at("values");
        validateTransferValues(values, isHdr, hdrProcVer, effectiveIsRaw, recipeCtxPtr);

        const std::filesystem::path dataDir = platform::pathFromUtf8(dataDirStr);
        // 预设库平台默认跟随宿主；调用方（测试）可用 targetPlatform 指定，与 sync_photo_edit 一致。
        const GuiStorePlatform presetPlatform = options.targetPlatform.has_value()
            ? *options.targetPlatform
            : currentHostPlatform().value_or(GuiStorePlatform::MacOS);
        const auto storePlatform = presetPlatform == GuiStorePlatform::Windows
            ? StorePlatform::Windows
            : StorePlatform::MacOS;
        auto store = EditStoreSqlite::openPresetsOnly(dataDir, storePlatform);
        PresetCallbacks callbacks{options.clockMillis, options.generateUuid};
        const auto outcome = store->savePresetWithJsonBridge(
            normalizedName,
            overwrite,
            isHdr,
            hdrProcVer,
            effectiveIsRaw,
            procVer,
            recipeCtx,
            values,
            callbacks);

        const Json result = {
            {"action", outcome.action},
            {"id", outcome.id},
            {"name", outcome.name},
            {"presets_file", platform::pathToUtf8(outcome.presetsJsonPath)},
        };
        return GuiStoreResult{true, GuiStoreStatus::Ok, "ok", "", dumpCompactJson(result)};
    } catch (const StoreError& err) {
        return makeError(err);
    } catch (const std::bad_alloc&) {
        return GuiStoreResult{false, GuiStoreStatus::OutOfMemory, "out_of_memory", "Out of memory", ""};
    } catch (const std::exception& err) {
        return GuiStoreResult{false, GuiStoreStatus::InvalidArgument, "invalid_argument", err.what(), ""};
    }
}

GuiStoreResult syncPhotoEditFromRequestJson(const std::string& requestJson, const GuiStoreOptions& options) {
    try {
        const std::optional<GuiStorePlatform> target = options.targetPlatform.has_value()
            ? options.targetPlatform
            : currentHostPlatform();
        if (!target.has_value()) {
            throw StoreError(4, "unsupported", "sync_photo_edit targets macOS or Windows desktop RawLab");
        }

        const Json req = parseStrictJsonObject(requestJson, 2, "invalid_argument");
        static const std::unordered_set<std::string> kAllowedReq = {
            "data_dir", "photo_path", "adjustments", "is_raster", "film_id", "master_recipe_id",
        };
        for (const auto& kv : req.items()) {
            if (kAllowedReq.find(kv.key()) == kAllowedReq.end()) {
                throw StoreError(2, "invalid_argument", "Unsupported sync_photo_edit request field: " + kv.key());
            }
        }
        if (!req.contains("data_dir") || !req.at("data_dir").is_string() || req.at("data_dir").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "sync_photo_edit requires nonempty string 'data_dir'");
        }
        if (!req.contains("photo_path") || !req.at("photo_path").is_string() || req.at("photo_path").get<std::string>().empty()) {
            throw StoreError(2, "invalid_argument", "sync_photo_edit requires nonempty string 'photo_path'");
        }
        if (!req.contains("adjustments") || !req.at("adjustments").is_object()) {
            throw StoreError(2, "invalid_argument", "sync_photo_edit requires object 'adjustments'");
        }
        if (!req.contains("is_raster") || !req.at("is_raster").is_boolean()) {
            throw StoreError(2, "invalid_argument", "sync_photo_edit requires boolean 'is_raster'");
        }

        std::string filmId;
        if (req.contains("film_id") && !req.at("film_id").is_null()) {
            if (!req.at("film_id").is_string()) {
                throw StoreError(2, "invalid_argument", "film_id must be a string");
            }
            filmId = req.at("film_id").get<std::string>();
        }
        std::optional<std::string> masterRecipeId;
        if (req.contains("master_recipe_id") && !req.at("master_recipe_id").is_null()) {
            if (!req.at("master_recipe_id").is_string() || req.at("master_recipe_id").get<std::string>().empty()) {
                throw StoreError(2, "invalid_argument", "master_recipe_id must be a nonempty string or null");
            }
            masterRecipeId = req.at("master_recipe_id").get<std::string>();
        }

        const bool isRaster = req.at("is_raster").get<bool>();
        const ParsedAdjustments parsedAdj = parseAndValidateAdjustments(
            req.at("adjustments"), isRaster, filmId, masterRecipeId);

        const std::string dataDirStr = req.at("data_dir").get<std::string>();
        const std::string photoPathStr = req.at("photo_path").get<std::string>();

        GuiStoreFileIdentity identity;
        if (options.readIdentity) {
            identity = options.readIdentity(photoPathStr, *target);
        } else if (*target == GuiStorePlatform::MacOS) {
            const MacFileIdentity macId = platform::readMacFileIdentity(platform::pathFromUtf8(photoPathStr));
            identity.path = macId.path;
            identity.size = macId.size;
            identity.macModified = macId.modified;
            identity.macFileNumber = macId.fileNumber;
        } else {
            const WindowsFileIdentity winId = platform::readWindowsFileIdentity(platform::pathFromUtf8(photoPathStr));
            identity.path = winId.path;
            identity.size = winId.length;
            identity.winModifiedTicks = winId.modified;
            identity.winCreatedTicks = winId.created;
            identity.winFileId = winId.fileId;
        }

        const std::filesystem::path dataDir = platform::pathFromUtf8(dataDirStr);
        const std::filesystem::path editsFile = platform::resolveControlledSubpath(dataDir, "Edits", "edits.json");
        const bool isWindows = (*target == GuiStorePlatform::Windows);
        auto store = EditStoreSqlite::openEditsOnly(dataDir, isWindows ? StorePlatform::Windows : StorePlatform::MacOS);

        bool hadExisting = false;
        Json resultMeta;
        store->syncEditWithJsonBridge(isWindows, identity.path, [&](const EditStoreSqlite::EditSyncBridgeContext& ctx) {
            if (!isWindows) {
                Json finalState;
                auto update = buildMacBridgeUpdate(ctx, identity, parsedAdj, isRaster, hadExisting, finalState);
                std::string finalFilmId;
                if (finalState.contains("filmID") && finalState.at("filmID").is_string()) {
                    finalFilmId = finalState.at("filmID").get<std::string>();
                }
                resultMeta = {
                    {"filmID", finalFilmId},
                    {"masterRecipeID", finalState.contains("masterRecipeID") ? finalState.at("masterRecipeID") : Json(nullptr)},
                };
                return update;
            }
            return buildWindowsBridgeUpdate(ctx, identity, parsedAdj, isRaster, hadExisting, resultMeta);
        });

        const Json result = {
            {"action", hadExisting ? "updated" : "created"},
            {"photo_path", identity.path},
            {"edits_file", platform::pathToUtf8(editsFile)},
            {"filmID", resultMeta.value("filmID", "")},
            {"masterRecipeID", resultMeta.value("masterRecipeID", Json(nullptr))},
        };
        return GuiStoreResult{true, GuiStoreStatus::Ok, "ok", "", dumpCompactJson(result)};
    } catch (const StoreError& err) {
        return makeError(err);
    } catch (const std::bad_alloc&) {
        return GuiStoreResult{false, GuiStoreStatus::OutOfMemory, "out_of_memory", "Out of memory", ""};
    } catch (const std::exception& err) {
        return GuiStoreResult{false, GuiStoreStatus::InvalidArgument, "invalid_argument", err.what(), ""};
    }
}

bool isHdrTransferFieldSupported(const std::string& field, int hdrProcessingVersion) {
    return hdrSupportedFields(hdrProcessingVersion).count(field) != 0;
}

} // namespace gui_store
} // namespace sony2fuji
