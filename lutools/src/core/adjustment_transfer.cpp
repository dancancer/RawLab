#include "core/adjustment_transfer.h"

#include "core/adjustment_field_spec.generated.h"
#include "core/edit_recipe_params.h"
#include "core/edit_store_sqlite.h"
#include "core/photo_local_masks.h"
#include "core/photo_spot_heal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <map>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace sony2fuji {
namespace {

using Json = nlohmann::json;

Json curveShapeToTransferJson(const sony2fuji_tone_curve_config& curve) {
    Json pts = Json::array();
    if (curve.mode == SONY2FUJI_CURVE_CUSTOM) {
        for (uint32_t i = 0; i < curve.count && i < SONY2FUJI_TONE_CURVE_MAX_POINTS; ++i) {
            pts.push_back({curve.points[i].x, curve.points[i].y});
        }
    }
    return {
        {"mode", curve.mode == SONY2FUJI_CURVE_CUSTOM ? "custom" : "legacy"},
        {"points", std::move(pts)},
    };
}

Json gradingWheelToTransferJson(float hue, float sat, float lum, bool includeLuminance) {
    Json w = {
        {"hue", hue},
        {"saturation", sat},
    };
    if (includeLuminance && lum != 0.0f) {
        w["luminance"] = lum;
    }
    return w;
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
    throw std::invalid_argument("Invalid local mask boolean op");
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
    throw std::invalid_argument("Invalid local mask component kind");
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
        if (a.toneCurve.mode == SONY2FUJI_CURVE_CUSTOM) aj["tone_curve"] = curveShapeToTransferJson(a.toneCurve);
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

Json validateAndCanonicalizeV22Section(const Json& section, bool isLocalMasks) {
    const char* key = isLocalMasks ? "local_masks" : "spot_heal";
    if (!section.is_object()) {
        throw transfer::TransferError(transfer::TransferErrorReason::InvalidPayload,
            std::string(key) + " must be an object");
    }
    if (hasNonFiniteNumberJson(section)) {
        throw transfer::TransferError(transfer::TransferErrorReason::InvalidPayload,
            std::string(key) + " contains non-finite number");
    }
    Json wrapper = {
        {"schema_version", 22},
        {"processing", {{"family", "rawlab"}, {"version", 3}, {"quality", "standard"}}},
        {"input", {{"path", "transfer.dng"}, {"type", "raw"}}},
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
        throw transfer::TransferError(transfer::TransferErrorReason::InvalidPayload,
            err.empty() ? std::string(key) : err);
    }
    return isLocalMasks ? canonicalLocalMasksToJson(parsed.localMasks)
                        : canonicalSpotHealToJson(parsed.spotHeal);
}

} // namespace

nlohmann::json recipeToTransferPayload(const EditRecipe& recipe) {
    static constexpr const char* kHslNames[SONY2FUJI_HSL_CHANNELS] = {
        "red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"
    };

    auto buildCurve = [&]() {
        Json out = curveShapeToTransferJson(recipe.toneCurve);
        const bool hasChannels = std::any_of(recipe.channelCurves.begin(), recipe.channelCurves.end(),
            [](const auto& c) { return c.mode == SONY2FUJI_CURVE_CUSTOM; });
        if (hasChannels) {
            out["channels"] = {
                {"red", curveShapeToTransferJson(recipe.channelCurves[0])},
                {"green", curveShapeToTransferJson(recipe.channelCurves[1])},
                {"blue", curveShapeToTransferJson(recipe.channelCurves[2])},
            };
        }
        return out;
    };

    auto buildParametric = [&]() -> Json {
        const auto& p = recipe.parametricCurve;
        return {
            {"highlights", p.highlights},
            {"lights", p.lights},
            {"darks", p.darks},
            {"shadows", p.shadows},
            {"split_shadow", p.split_shadow},
            {"split_midtone", p.split_midtone},
            {"split_highlight", p.split_highlight},
        };
    };

    if (recipe.hdr) {
        const auto& h = *recipe.hdr;
        const uint32_t hv = h.processingVersion;
        Json candidates = {
            {"light.exposure", recipe.exposureEv},
            {"light.contrast", recipe.contrast},
            {"light.highlights", recipe.highlights},
            {"light.shadows", recipe.shadows},
            {"color.saturation", recipe.saturation},
            {"hdr.relative_temperature", h.relativeTemperature},
            {"hdr.relative_tint", h.relativeTint},
            {"geometry.crop.x", recipe.geometry.crop_x},
            {"geometry.crop.y", recipe.geometry.crop_y},
            {"geometry.crop.width", recipe.geometry.crop_width},
            {"geometry.crop.height", recipe.geometry.crop_height},
            {"geometry.quarter_turns", recipe.geometry.quarter_turns},
            {"geometry.flip_horizontal", recipe.geometry.flip_horizontal != 0},
            {"geometry.flip_vertical", recipe.geometry.flip_vertical != 0},
            {"geometry.straighten_degrees", recipe.geometry.straighten_degrees},
            {"geometry.perspective.horizontal", recipe.perspective.horizontal},
            {"geometry.perspective.vertical", recipe.perspective.vertical},
            {"tone.black_point", static_cast<double>(recipe.toneControls.black_point) * 100.0},
            {"tone.white_point", static_cast<double>(recipe.toneControls.white_point) * 100.0},
            {"light.s_curve", recipe.sCurve},
            {"light.curve", buildCurve()},
            {"color.vibrance", static_cast<double>(recipe.toneControls.vibrance) * 100.0},
            {"hdr.peak_limit_ev", h.peakLimitEV},
            {"hdr.sdr_exposure_ev", h.sdrExposureEV},
            {"hdr.sdr_contrast", static_cast<double>(h.sdrContrast) * 100.0},
            {"hdr.sdr_saturation", static_cast<double>(h.sdrSaturation) * 100.0},
            {"effects.vignette.amount", recipe.effects.vignette_amount},
            {"effects.vignette.midpoint", recipe.effects.vignette_midpoint},
            {"effects.vignette.roundness", recipe.effects.vignette_roundness},
            {"effects.vignette.feather", recipe.effects.vignette_feather},
            {"effects.vignette.highlights", recipe.effects.vignette_highlights},
            {"effects.grain.amount", recipe.effects.grain_amount},
            {"effects.grain.size", recipe.effects.grain_size},
            {"effects.grain.roughness", recipe.effects.grain_roughness},
            {"detail.sharpening", h.sharpening},
            {"effects.clarity", static_cast<double>(h.clarity) * 100.0},
            {"effects.dehaze", static_cast<double>(h.dehaze) * 100.0},
            {"detail.denoise.post_rgb", h.denoise},
            {"light.curve.apply_to_luminosity", recipe.curveApplyToLuminosity},
            {"light.curve.parametric", buildParametric()},
            {"color.grading.blending", recipe.colorGradingV2.blending},
            {"color.grading.balance", recipe.colorGradingV2.balance},
        };
        for (size_t i = 0; i < SONY2FUJI_HSL_CHANNELS; ++i) {
            candidates[std::string("color.hsl.hue.") + kHslNames[i]] = recipe.hsl.hue[i];
            candidates[std::string("color.hsl.saturation.") + kHslNames[i]] = recipe.hsl.saturation[i];
            candidates[std::string("color.hsl.lightness.") + kHslNames[i]] = recipe.hsl.lightness[i];
        }
        const bool v2Lum = hv >= 9;
        candidates["color.grading.shadows"] = gradingWheelToTransferJson(
            recipe.colorGrading.shadows_hue, recipe.colorGrading.shadows_saturation,
            recipe.colorGradingV2.shadows_luminance, v2Lum);
        candidates["color.grading.midtones"] = gradingWheelToTransferJson(
            recipe.colorGrading.midtones_hue, recipe.colorGrading.midtones_saturation,
            recipe.colorGradingV2.midtones_luminance, v2Lum);
        candidates["color.grading.highlights"] = gradingWheelToTransferJson(
            recipe.colorGrading.highlights_hue, recipe.colorGrading.highlights_saturation,
            recipe.colorGradingV2.highlights_luminance, v2Lum);
        candidates["color.grading.global"] = gradingWheelToTransferJson(
            recipe.colorGradingV2.global_hue, recipe.colorGradingV2.global_saturation,
            recipe.colorGradingV2.global_luminance, true);
        if (!recipe.lookPath.empty() && h.lookSHA256.size() == 64) {
            const auto fname = std::filesystem::u8path(recipe.lookPath).filename().u8string();
            candidates["hdr.look"] = {
                {"sha256", h.lookSHA256},
                {"name", fname},
                {"strength", recipe.lookStrength},
            };
        } else {
            candidates["hdr.look"] = nullptr;
        }
        if (h.inputType == "raw") {
            const auto& cd = h.cameraDevelopment;
            candidates["hdr.camera_development"] = {
                {"version", 1},
                {"white_balance_mode", cd.white_balance == SONY2FUJI_HDR_CAMERA_WB_TEMPERATURE ? "temperature" : "as_shot"},
                {"temperature", cd.temperature},
                {"tint", cd.tint},
                {"exposure_reference", cd.exposure_reference == SONY2FUJI_HDR_CAMERA_EXPOSURE_SENSOR ? "sensor" : "metadata"},
                {"fbdd_level", cd.fbdd_level},
            };
        }
        const auto supported = store::hdrSupportedFields(static_cast<int>(hv));
        Json values = Json::object();
        for (auto& [field, value] : candidates.items()) {
            if (supported.count(field) > 0) values[field] = std::move(value);
        }
        return {
            {"payload_version", 2},
            {"scope_version", 2},
            {"source", {
                {"identifier", recipe.inputPath},
                {"is_raw", false},
                {"processing_version", 3},
                {"hdr_processing_version", hv},
            }},
            {"values", std::move(values)},
        };
    }

    const bool isRaw = !recipe.rasterInput;
    const char* expMode = recipe.exposureMode == SONY2FUJI_EXPOSURE_SCENE ? "scene"
        : recipe.exposureMode == SONY2FUJI_EXPOSURE_SENSOR ? "sensor" : "preview";
    Json lookRef = {{"kind", "neutral"}, {"id", nullptr}};
    if (!recipe.lookPath.empty()) {
        const auto fname = std::filesystem::u8path(recipe.lookPath).filename().u8string();
        if (!fname.empty() && fname != "." && fname != "..") {
            lookRef = {{"kind", "builtin"}, {"id", fname}};
        }
    }
    const char* waveletPreset = "detail";
    if (recipe.wavelet.enabled && recipe.wavelet.chroma == 72.0f && recipe.wavelet.coarse == 100.0f) {
        waveletPreset = "clean";
    }
    Json values = {
        {"looks.reference", std::move(lookRef)},
        {"looks.strength", recipe.lookStrength},
        {"light.exposure", recipe.exposureEv},
        {"light.exposure_mode", isRaw ? expMode : "sensor"},
        {"light.contrast", recipe.contrast},
        {"light.highlights", recipe.highlights},
        {"light.shadows", recipe.shadows},
        {"light.s_curve", recipe.toneCurve.mode == SONY2FUJI_CURVE_CUSTOM ? 0.0 : static_cast<double>(recipe.sCurve)},
        {"light.curve", buildCurve()},
        {"tone.black_point", static_cast<double>(recipe.toneControls.black_point) * 100.0},
        {"tone.white_point", static_cast<double>(recipe.toneControls.white_point) * 100.0},
        {"color.vibrance", static_cast<double>(recipe.toneControls.vibrance) * 100.0},
        {"color.saturation", recipe.saturation},
        {"color.grading.shadows", gradingWheelToTransferJson(
            recipe.colorGrading.shadows_hue, recipe.colorGrading.shadows_saturation,
            recipe.colorGradingV2.shadows_luminance, recipe.schemaVersion >= 17)},
        {"color.grading.midtones", gradingWheelToTransferJson(
            recipe.colorGrading.midtones_hue, recipe.colorGrading.midtones_saturation,
            recipe.colorGradingV2.midtones_luminance, recipe.schemaVersion >= 17)},
        {"color.grading.highlights", gradingWheelToTransferJson(
            recipe.colorGrading.highlights_hue, recipe.colorGrading.highlights_saturation,
            recipe.colorGradingV2.highlights_luminance, recipe.schemaVersion >= 17)},
        {"effects.clarity", static_cast<double>(recipe.atmosphere.clarity) * 100.0},
        {"effects.dehaze", static_cast<double>(recipe.atmosphere.dehaze) * 100.0},
        {"effects.vignette.amount", recipe.effects.vignette_amount},
        {"effects.vignette.midpoint", recipe.effects.vignette_midpoint},
        {"effects.vignette.roundness", recipe.effects.vignette_roundness},
        {"effects.vignette.feather", recipe.effects.vignette_feather},
        {"effects.vignette.highlights", recipe.effects.vignette_highlights},
        {"effects.grain.amount", recipe.effects.grain_amount},
        {"effects.grain.size", recipe.effects.grain_size},
        {"effects.grain.roughness", recipe.effects.grain_roughness},
        {"detail.sharpening", recipe.sharpening},
        {"detail.denoise.raw_level", isRaw ? recipe.rawNoiseReduction : 0},
        {"detail.denoise.post_rgb", 0.0},
        {"detail.denoise.chroma_mode", recipe.chromaDenoise},
        {"detail.denoise.wavelet", {
            {"enabled", recipe.wavelet.enabled != 0},
            {"luma", recipe.wavelet.luma},
            {"chroma", recipe.wavelet.chroma},
            {"coarse", recipe.wavelet.coarse},
            {"preset", waveletPreset},
        }},
        {"geometry.crop.x", recipe.geometry.crop_x},
        {"geometry.crop.y", recipe.geometry.crop_y},
        {"geometry.crop.width", recipe.geometry.crop_width},
        {"geometry.crop.height", recipe.geometry.crop_height},
        {"geometry.quarter_turns", recipe.geometry.quarter_turns},
        {"geometry.flip_horizontal", recipe.geometry.flip_horizontal != 0},
        {"geometry.flip_vertical", recipe.geometry.flip_vertical != 0},
        {"geometry.straighten_degrees", recipe.geometry.straighten_degrees},
        {"geometry.perspective.horizontal", recipe.perspective.horizontal},
        {"geometry.perspective.vertical", recipe.perspective.vertical},
        {"geometry.lens.distortion", recipe.lensDistortion},
        {"geometry.lens.tca", recipe.lensTca},
        {"geometry.lens.vignetting", recipe.lensVignetting},
        {"geometry.lens.auto_crop", recipe.lensAutoCrop},
        {"geometry.lens.profile_id", recipe.lensProfileId.empty() ? Json(nullptr) : Json(recipe.lensProfileId)},
    };
    if (!isRaw) {
        if (recipe.rasterRelativeWb) {
            values["color.white_balance.mode"] = "relative";
            values["color.white_balance.temperature_kelvin"] = recipe.temperatureKelvin;
            values["color.white_balance.tint"] = recipe.tint;
        } else {
            values["color.white_balance.mode"] = "none";
            values["color.white_balance.temperature_kelvin"] = nullptr;
            values["color.white_balance.tint"] = nullptr;
        }
    } else if (recipe.whiteBalanceMode == SONY2FUJI_WB_TEMPERATURE) {
        values["color.white_balance.mode"] = "temperature";
        values["color.white_balance.temperature_kelvin"] = recipe.temperatureKelvin;
        values["color.white_balance.tint"] = recipe.tint;
    } else {
        values["color.white_balance.mode"] = "camera";
        values["color.white_balance.temperature_kelvin"] = nullptr;
        values["color.white_balance.tint"] = nullptr;
    }
    for (size_t i = 0; i < SONY2FUJI_HSL_CHANNELS; ++i) {
        values[std::string("color.hsl.hue.") + kHslNames[i]] = recipe.hsl.hue[i];
        values[std::string("color.hsl.saturation.") + kHslNames[i]] = recipe.hsl.saturation[i];
        values[std::string("color.hsl.lightness.") + kHslNames[i]] = recipe.hsl.lightness[i];
    }
    if (recipe.schemaVersion >= 17) {
        values["light.curve.apply_to_luminosity"] = recipe.curveApplyToLuminosity;
        values["light.curve.parametric"] = buildParametric();
        values["color.grading.global"] = gradingWheelToTransferJson(
            recipe.colorGradingV2.global_hue, recipe.colorGradingV2.global_saturation,
            recipe.colorGradingV2.global_luminance, true);
        values["color.grading.blending"] = recipe.colorGradingV2.blending;
        values["color.grading.balance"] = recipe.colorGradingV2.balance;
    }
    if (recipe.schemaVersion >= 20) {
        values["color.calibration.shadow_tint"] = recipe.calibration.shadowTint;
        values["color.calibration.red_hue"] = recipe.calibration.redHue;
        values["color.calibration.red_saturation"] = recipe.calibration.redSaturation;
        values["color.calibration.green_hue"] = recipe.calibration.greenHue;
        values["color.calibration.green_saturation"] = recipe.calibration.greenSaturation;
        values["color.calibration.blue_hue"] = recipe.calibration.blueHue;
        values["color.calibration.blue_saturation"] = recipe.calibration.blueSaturation;
        Json swArr = Json::array();
        for (uint32_t i = 0; i < recipe.pointColor.swatchCount && i < 8u; ++i) {
            const auto& s = recipe.pointColor.swatches[i];
            swArr.push_back({
                {"src_hue", s.srcHue},
                {"src_saturation", s.srcSaturation},
                {"src_luminance", s.srcLuminance},
                {"hue_shift", s.hueShift},
                {"saturation_shift", s.saturationShift},
                {"luminance_shift", s.luminanceShift},
                {"variance", s.variance},
                {"range", s.range},
                {"hue_range", s.hueRange},
                {"sat_range", s.satRange},
                {"lum_range", s.lumRange},
                {"enabled", s.enabled},
            });
        }
        values["color.point_color"] = {{"swatches", std::move(swArr)}};
        static const char* kSelBands[9] = {
            "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
        };
        Json selBands = Json::object();
        for (size_t i = 0; i < 9; ++i) {
            const auto& b = recipe.selectiveColor.bands[i];
            selBands[kSelBands[i]] = {
                {"cyan", b.cyan}, {"magenta", b.magenta}, {"yellow", b.yellow}, {"black", b.black}
            };
        }
        values["color.selective_color"] = {
            {"method", recipe.selectiveColor.absolute ? "absolute" : "relative"},
            {"bands", std::move(selBands)},
        };
        values["color.bw.enabled"] = recipe.bw.enabled;
        Json bwMix = Json::object();
        for (size_t i = 0; i < SONY2FUJI_HSL_CHANNELS; ++i) {
            bwMix[kHslNames[i]] = recipe.bw.weights[i];
        }
        values["color.bw.mixer"] = std::move(bwMix);
        values["effects.texture"] = static_cast<double>(recipe.texture) * 100.0;
        values["effects.grain.tone_curve"] =
            recipe.grainToneCurve == sony2fuji::EditGrainToneCurve::NegativeAsymmetric
                ? "negative_asymmetric" : "legacy";
        values["effects.grain.format_preset"] =
            recipe.grainFormatPreset == sony2fuji::EditGrainFormatPreset::Film135 ? "135"
            : recipe.grainFormatPreset == sony2fuji::EditGrainFormatPreset::Film120 ? "120" : "custom";
        values["effects.halation.amount"] = recipe.filmOptics.halationAmount;
        values["effects.halation.threshold"] = recipe.filmOptics.halationThreshold;
        values["effects.halation.radius"] = recipe.filmOptics.halationRadius;
        values["effects.halation.hue"] = recipe.filmOptics.halationHue;
        values["effects.bloom.amount"] = recipe.filmOptics.bloomAmount;
        values["effects.bloom.threshold"] = recipe.filmOptics.bloomThreshold;
        values["effects.bloom.radius"] = recipe.filmOptics.bloomRadius;
        values["detail.sharpening.luminance_v2"] = recipe.sharpenV2.luminanceV2;
        values["detail.sharpening.radius"] = recipe.sharpenV2.radius;
        values["detail.sharpening.detail"] = recipe.sharpenV2.detail;
        values["detail.sharpening.masking"] = recipe.sharpenV2.masking;
        values["geometry.lens.defringe_purple_amount"] = recipe.defringe.purpleAmount;
        values["geometry.lens.defringe_purple_hue"] = recipe.defringe.purpleHue;
        values["geometry.lens.defringe_green_amount"] = recipe.defringe.greenAmount;
        values["geometry.lens.defringe_green_hue"] = recipe.defringe.greenHue;
    }
    if (recipe.schemaVersion >= 21) {
        values["looks.optical_diffusion"] = (recipe.analog.diffusionPresent && !recipe.analog.diffusionJson.empty())
            ? Json::parse(recipe.analog.diffusionJson)
            : Json(nullptr);
        values["looks.film_emulsion"] = (recipe.analog.filmPresent && !recipe.analog.filmJson.empty())
            ? Json::parse(recipe.analog.filmJson)
            : Json(nullptr);
    }
    const int procVer = static_cast<int>(recipe.processingVersion);
    // 传递载荷收版本 1–4（客户端自 WP1c 起创建 v4）；更高版本明确拒绝，不能静默写成 v1。
    // raw_detail 属于处理身份，不随载荷传递，目标保留自己的设置。
    if (procVer < 1 || procVer > 4) {
        throw transfer::TransferError(transfer::TransferErrorReason::UnsupportedVersion,
            "Transfer payloads support processing versions 1-4");
    }
    Json payload = {
        {"payload_version", 1},
        {"scope_version", 1},
        {"source", {
            {"identifier", recipe.inputPath},
            {"is_raw", isRaw},
            {"processing_version", procVer},
        }},
        {"values", std::move(values)},
    };
    if (!recipe.localMasks.layers.empty()) {
        payload["local_masks"] = canonicalLocalMasksToJson(recipe.localMasks);
    }
    if (!recipe.spotHeal.items.empty()) {
        payload["spot_heal"] = canonicalSpotHealToJson(recipe.spotHeal);
    }
    return payload;
}

std::string recipeToTransferPayloadJson(const EditRecipe& recipe) {
    return store::dumpCompactJson(recipeToTransferPayload(recipe));
}

} // namespace sony2fuji

namespace sony2fuji::transfer {
namespace {

using store::StorePlatform;

double clamp01(double v) noexcept { return std::min(1.0, std::max(0.0, v)); }
double clampRange(double v, double lo, double hi) noexcept { return std::min(hi, std::max(lo, v)); }

bool isHdrCommonField(const std::string& id) {
    static const std::unordered_set<std::string> kSet = {
        "light.exposure", "light.contrast", "light.highlights", "light.shadows",
        "color.saturation", "hdr.relative_temperature", "hdr.relative_tint"
    };
    return kSet.count(id) > 0;
}

bool isHdrGeometryField(const std::string& id) {
    static const std::unordered_set<std::string> kSet = {
        "geometry.crop.x", "geometry.crop.y", "geometry.crop.width", "geometry.crop.height",
        "geometry.quarter_turns", "geometry.flip_horizontal", "geometry.flip_vertical",
        "geometry.straighten_degrees", "geometry.perspective.horizontal", "geometry.perspective.vertical"
    };
    return kSet.count(id) > 0;
}

bool isHdrToneField(const std::string& id) {
    return id == "tone.black_point" || id == "tone.white_point" || id == "light.s_curve" ||
           id == "light.curve" || id == "light.curve.apply_to_luminosity" || id == "light.curve.parametric";
}

bool isHdrColorField(const std::string& id) {
    if (id == "color.vibrance" || id == "color.grading.shadows" ||
        id == "color.grading.midtones" || id == "color.grading.highlights" ||
        id == "color.grading.global" || id == "color.grading.blending" ||
        id == "color.grading.balance") {
        return true;
    }
    return id.rfind("color.hsl.", 0) == 0;
}

bool isHdrRenditionField(const std::string& id) {
    return id == "hdr.peak_limit_ev" || id == "hdr.sdr_exposure_ev" ||
           id == "hdr.sdr_contrast" || id == "hdr.sdr_saturation";
}

bool isHdrEffectsField(const std::string& id) {
    return id == "effects.vignette.amount" || id == "effects.vignette.midpoint" ||
           id == "effects.vignette.roundness" || id == "effects.vignette.feather" ||
           id == "effects.vignette.highlights" || id == "effects.grain.amount" ||
           id == "effects.grain.size" || id == "effects.grain.roughness";
}

bool isHdrDetailField(const std::string& id) {
    return id == "detail.sharpening" || id == "effects.clarity" ||
           id == "effects.dehaze" || id == "detail.denoise.post_rgb";
}

bool isHslField(const std::string& id) {
    return id.rfind("color.hsl.", 0) == 0;
}

bool isLensField(const std::string& id) {
    return id == "geometry.lens.distortion" || id == "geometry.lens.tca" ||
           id == "geometry.lens.vignetting" || id == "geometry.lens.auto_crop" ||
           id == "geometry.lens.profile_id";
}

bool isRefinementScalar(const std::string& id) {
    return id == "light.s_curve" || id == "tone.black_point" || id == "tone.white_point" ||
           id == "color.vibrance" || id == "effects.clarity" || id == "effects.dehaze";
}

bool isV5SignedRefinementScalar(const std::string& id) {
    return id == "effects.texture" ||
           id == "color.calibration.shadow_tint" ||
           id == "color.calibration.red_hue" || id == "color.calibration.red_saturation" ||
           id == "color.calibration.green_hue" || id == "color.calibration.green_saturation" ||
           id == "color.calibration.blue_hue" || id == "color.calibration.blue_saturation";
}

bool isV5UnsignedRefinementScalar(const std::string& id) {
    return id == "effects.halation.amount" || id == "effects.bloom.amount" || id == "effects.grain.amount";
}

bool isV5RefinementScalar(const std::string& id) {
    return isV5SignedRefinementScalar(id) || isV5UnsignedRefinementScalar(id);
}

bool isV5RecipeConfigField(const std::string& id) {
    return id == "light.curve.apply_to_luminosity" ||
           id == "color.grading.blending" || id == "color.grading.balance" ||
           id == "effects.halation.threshold" || id == "effects.halation.radius" || id == "effects.halation.hue" ||
           id == "effects.bloom.threshold" || id == "effects.bloom.radius" ||
           id == "effects.grain.size" || id == "effects.grain.roughness" ||
           id == "effects.grain.tone_curve" || id == "effects.grain.format_preset";
}

bool isRefinementObject(const std::string& id) {
    return id == "light.curve" || id == "color.grading.shadows" ||
           id == "color.grading.midtones" || id == "color.grading.highlights";
}

bool isPrimaryRecipeScaledScalar(const std::string& id) {
    return id == "light.exposure" || id == "light.contrast" ||
           id == "light.highlights" || id == "light.shadows" ||
           id == "color.saturation";
}

bool isRecipeScaledScalar(const std::string& id, int recipeSettingsVersion) {
    return isPrimaryRecipeScaledScalar(id) ||
           (recipeSettingsVersion >= 4 && isRefinementScalar(id)) ||
           (recipeSettingsVersion >= 5 && isV5RefinementScalar(id));
}

double fieldIdentity(const std::string& id) {
    return (id == "light.contrast" || id == "color.saturation") ? 1.0 : 0.0;
}

double sourceEffectiveScalar(double value, const std::string& id, const std::optional<RecipeContext>& recipe) {
    if (!recipe.has_value()) return value;
    const double scale = recipe->strength;
    if (isHslField(id)) {
        const double hslScale = recipe->settingsVersion >= 3 ? scale : 1.0;
        return clampRange(value * hslScale, -100.0, 100.0);
    }
    if (id == "light.contrast" || id == "color.saturation") {
        return 1.0 + (value - 1.0) * scale;
    }
    if (recipe->settingsVersion >= 4 && isRefinementScalar(id)) {
        const double limit = (id == "light.s_curve") ? 1.0 : 100.0;
        return clampRange(value * scale, -limit, limit);
    }
    if (recipe->settingsVersion >= 5 && isV5RefinementScalar(id)) {
        const double lo = isV5UnsignedRefinementScalar(id) ? 0.0 : -100.0;
        return clampRange(value * scale, lo, 100.0);
    }
    if (isPrimaryRecipeScaledScalar(id)) {
        return value * scale;
    }
    return value;
}

std::pair<double, double> scalarBounds(const std::string& id) {
    // Wire protocol accepts -20..20 EV, while all four SDR client models validate -5..5 EV
    // (Shared/specs/adjustment-fields-v1.json: light.exposure.model.*.min/max).
    if (id == "light.exposure") {
        return {-5.0, 5.0};
    }
    for (const auto& f : adjustment_field_spec::kTransferFields) {
        if (id == f.id) {
            return {f.hasMin ? f.minVal : -1e9, f.hasMax ? f.maxVal : 1e9};
        }
    }
    return {-1e9, 1e9};
}

double assignEffectiveScalar(double effectiveVal, const std::string& id, double targetScale, int targetRecipeSettingsVersion) {
    if (isHslField(id)) {
        const double hslScale = targetRecipeSettingsVersion >= 3 ? targetScale : 1.0;
        if (hslScale == 0.0) {
            if (effectiveVal != 0.0) throw TransferError(TransferErrorReason::Unrepresentable, id);
            return 0.0;
        }
        const double raw = effectiveVal / hslScale;
        const float wanted = static_cast<float>(effectiveVal);
        const auto renderHsl = [&](double logical) -> float {
            return static_cast<float>(clampRange(logical * hslScale, -100.0, 100.0));
        };
        if (!std::isfinite(raw) || raw < -100.0 || raw > 100.0) {
            const double clamped = clampRange(raw, -100.0, 100.0);
            if (renderHsl(clamped) == wanted) return clamped;
            throw TransferError(TransferErrorReason::Unrepresentable, id);
        }
        if (hslScale != 1.0 && renderHsl(raw) != wanted) {
            const double rawFloat = static_cast<double>(wanted) / hslScale;
            if (std::isfinite(rawFloat)) {
                const double fallback = clampRange(rawFloat, -100.0, 100.0);
                if (renderHsl(fallback) == wanted) return fallback;
            }
        }
        return raw;
    }
    const double identity = fieldIdentity(id);
    if (isRecipeScaledScalar(id, targetRecipeSettingsVersion)) {
        if (targetScale == 0.0) {
            if (effectiveVal != identity) throw TransferError(TransferErrorReason::Unrepresentable, id);
            return identity;
        }
        const double raw = identity + (effectiveVal - identity) / targetScale;
        const auto [lo, hi] = scalarBounds(id);
        const float wanted = static_cast<float>(effectiveVal);
        const bool clampRefinement = (targetRecipeSettingsVersion >= 4 && isRefinementScalar(id)) ||
                                     (targetRecipeSettingsVersion >= 5 && isV5RefinementScalar(id));
        const double refLo = isV5UnsignedRefinementScalar(id) ? 0.0 : ((id == "light.s_curve") ? -1.0 : -100.0);
        const double refHi = (id == "light.s_curve") ? 1.0 : 100.0;
        const auto renderScalar = [&](double logical) -> float {
            double eff = identity + (logical - identity) * targetScale;
            if (clampRefinement) eff = clampRange(eff, refLo, refHi);
            return static_cast<float>(eff);
        };
        if (!std::isfinite(raw) || raw < lo || raw > hi) {
            const double clamped = clampRange(raw, lo, hi);
            if (renderScalar(clamped) == wanted) return clamped;
            throw TransferError(TransferErrorReason::Unrepresentable, id);
        }
        if (targetScale != 1.0 && renderScalar(raw) != wanted) {
            const double rawFloat = identity + (static_cast<double>(wanted) - identity) / targetScale;
            if (std::isfinite(rawFloat)) {
                const double fallback = clampRange(rawFloat, lo, hi);
                if (renderScalar(fallback) == wanted) return fallback;
            }
        }
        return raw;
    }
    return effectiveVal;
}

Json defaultSdrNeutralValues(bool targetIsRaw) {
    Json v = Json::object();
    v["looks.reference"] = {{"kind", "neutral"}, {"id", nullptr}};
    v["looks.strength"] = 1.0;
    v["looks.optical_diffusion"] = nullptr;
    v["looks.film_emulsion"] = nullptr;
    v["light.exposure"] = 0.0;
    v["light.exposure_mode"] = targetIsRaw ? "preview" : "sensor";
    v["light.contrast"] = 1.0;
    v["light.highlights"] = 0.0;
    v["light.shadows"] = 0.0;
    v["light.s_curve"] = 0.0;
    v["light.curve"] = {{"mode", "legacy"}, {"points", Json::array()}};
    v["light.curve.apply_to_luminosity"] = false;
    v["light.curve.parametric"] = {
        {"highlights", 0.0}, {"lights", 0.0}, {"darks", 0.0}, {"shadows", 0.0},
        {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75}
    };
    v["tone.black_point"] = 0.0;
    v["tone.white_point"] = 0.0;
    v["color.vibrance"] = 0.0;
    v["color.grading.shadows"] = {{"hue", 0.0}, {"saturation", 0.0}};
    v["color.grading.midtones"] = {{"hue", 0.0}, {"saturation", 0.0}};
    v["color.grading.highlights"] = {{"hue", 0.0}, {"saturation", 0.0}};
    v["color.grading.global"] = {{"hue", 0.0}, {"saturation", 0.0}};
    v["color.grading.blending"] = 50.0;
    v["color.grading.balance"] = 0.0;
    v["color.white_balance.mode"] = targetIsRaw ? "camera" : "none";
    v["color.white_balance.temperature_kelvin"] = nullptr;
    v["color.white_balance.tint"] = nullptr;
    v["color.saturation"] = 1.0;
    for (const char* axis : {"hue", "saturation", "lightness"}) {
        for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
            v[std::string("color.hsl.") + axis + "." + ch] = 0.0;
        }
    }
    v["color.calibration.shadow_tint"] = 0.0;
    v["color.calibration.red_hue"] = 0.0;
    v["color.calibration.red_saturation"] = 0.0;
    v["color.calibration.green_hue"] = 0.0;
    v["color.calibration.green_saturation"] = 0.0;
    v["color.calibration.blue_hue"] = 0.0;
    v["color.calibration.blue_saturation"] = 0.0;
    v["color.point_color"] = {{"swatches", Json::array()}};
    Json selBands = Json::object();
    for (const char* band : {"reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"}) {
        selBands[band] = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
    }
    v["color.selective_color"] = {{"method", "relative"}, {"bands", std::move(selBands)}};
    v["color.bw.enabled"] = false;
    Json bwMix = Json::object();
    for (const char* ch : {"red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"}) {
        bwMix[ch] = 0.0;
    }
    v["color.bw.mixer"] = std::move(bwMix);
    v["effects.vignette.amount"] = 0.0;
    v["effects.vignette.midpoint"] = 50.0;
    v["effects.vignette.roundness"] = 0.0;
    v["effects.vignette.feather"] = 50.0;
    v["effects.vignette.highlights"] = 0.0;
    v["effects.grain.amount"] = 0.0;
    v["effects.clarity"] = 0.0;
    v["effects.dehaze"] = 0.0;
    v["effects.texture"] = 0.0;
    v["effects.grain.size"] = 25.0;
    v["effects.grain.roughness"] = 50.0;
    v["effects.grain.tone_curve"] = "legacy";
    v["effects.grain.format_preset"] = "custom";
    v["effects.halation.amount"] = 0.0;
    v["effects.halation.threshold"] = 75.0;
    v["effects.halation.radius"] = 35.0;
    v["effects.halation.hue"] = 0.0;
    v["effects.bloom.amount"] = 0.0;
    v["effects.bloom.threshold"] = 70.0;
    v["effects.bloom.radius"] = 40.0;
    v["detail.sharpening"] = 0.0;
    v["detail.sharpening.luminance_v2"] = false;
    v["detail.sharpening.radius"] = 1.0;
    v["detail.sharpening.detail"] = 25.0;
    v["detail.sharpening.masking"] = 0.0;
    v["detail.denoise.raw_level"] = 0;
    v["detail.denoise.post_rgb"] = 0.0;
    v["detail.denoise.chroma_mode"] = 0;
    v["detail.denoise.wavelet"] = {
        {"enabled", false}, {"luma", 0.0}, {"chroma", 46.0}, {"coarse", 50.0}, {"preset", "detail"}
    };
    v["geometry.crop.x"] = 0.0;
    v["geometry.crop.y"] = 0.0;
    v["geometry.crop.width"] = 1.0;
    v["geometry.crop.height"] = 1.0;
    v["geometry.quarter_turns"] = 0;
    v["geometry.flip_horizontal"] = false;
    v["geometry.flip_vertical"] = false;
    v["geometry.straighten_degrees"] = 0.0;
    v["geometry.perspective.horizontal"] = 0.0;
    v["geometry.perspective.vertical"] = 0.0;
    v["geometry.lens.distortion"] = false;
    v["geometry.lens.tca"] = false;
    v["geometry.lens.vignetting"] = false;
    v["geometry.lens.auto_crop"] = true;
    v["geometry.lens.profile_id"] = nullptr;
    v["geometry.lens.defringe_purple_amount"] = 0.0;
    v["geometry.lens.defringe_purple_hue"] = 50.0;
    v["geometry.lens.defringe_green_amount"] = 0.0;
    v["geometry.lens.defringe_green_hue"] = 50.0;
    return v;
}

Json defaultHdrNeutralValues(int hdrVersion, bool cameraRaw) {
    Json v = Json::object();
    const auto supported = store::hdrSupportedFields(hdrVersion);
    const Json sdr = defaultSdrNeutralValues(false);
    for (const auto& fid : supported) {
        if (fid == "hdr.camera_development") {
            if (cameraRaw) {
                v[fid] = {
                    {"version", 1},
                    {"white_balance_mode", "as_shot"},
                    {"temperature", 0.0},
                    {"tint", 0.0},
                    {"exposure_reference", "metadata"},
                    {"fbdd_level", 0},
                };
            }
        } else if (fid == "hdr.relative_temperature") {
            v[fid] = 6500.0;
        } else if (fid == "hdr.relative_tint") {
            v[fid] = 0.0;
        } else if (fid == "hdr.peak_limit_ev") {
            v[fid] = 0.0;
        } else if (fid == "hdr.sdr_exposure_ev") {
            v[fid] = 0.0;
        } else if (fid == "hdr.sdr_contrast") {
            v[fid] = 0.0;
        } else if (fid == "hdr.sdr_saturation") {
            v[fid] = 0.0;
        } else if (fid == "hdr.look") {
            v[fid] = nullptr;
        } else if (sdr.contains(fid)) {
            v[fid] = sdr.at(fid);
        }
    }
    return v;
}

bool jsonNumbersEqual(const Json& a, const Json& b) {
    if (a.is_number() && b.is_number()) {
        return std::abs(a.get<double>() - b.get<double>()) <= 1e-12;
    }
    if (a.is_object() && b.is_object()) {
        if (a.size() != b.size()) return false;
        for (const auto& [k, v] : a.items()) {
            if (!b.contains(k) || !jsonNumbersEqual(v, b.at(k))) return false;
        }
        return true;
    }
    if (a.is_array() && b.is_array()) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if (!jsonNumbersEqual(a[i], b[i])) return false;
        }
        return true;
    }
    return a == b;
}

bool isDefaultWavelet(const Json& w) {
    if (w.is_null()) return true;
    if (!w.is_object()) return false;
    return w.value("enabled", false) == false &&
           w.value("luma", 0.0) == 0.0 &&
           w.value("chroma", 46.0) == 46.0 &&
           w.value("coarse", 50.0) == 50.0 &&
           w.value("preset", std::string("detail")) == "detail";
}

std::optional<double> masterRecipeTintDelta(const std::string& recipeId, int settingsVersion = 4) noexcept {
    static constexpr std::array<std::pair<const char*, double>, 14> kCatalogV4 = {{
        {"hamada_daylight_v2", 5.0},
        {"takashi_yasui_zen", 2.0},
        {"takahiro_sakai_blue", 4.0},
        {"withluke_epic", -2.0},
        {"daniel_casson_autumn", -3.0},
        {"billy_dinh_cinema", 2.0},
        {"rkrkrk_cyberpunk", 5.0},
        {"samalive_vintage", 4.0},
        {"iwona_fairy_tale", 3.0},
        {"cinestill_800t", -5.0},
        {"wilson_lee_golden", 3.0},
        {"luizclas_portrait", 4.0},
        {"ivan_ivanchenko_twilight", 2.0},
        {"jungraphy_neon", 2.0},
    }};
    static constexpr std::array<std::pair<const char*, double>, 14> kCatalogV5 = {{
        {"hamada_daylight_v2", 4.0},
        {"takashi_yasui_zen", 1.0},
        {"takahiro_sakai_blue", 3.0},
        {"withluke_epic", -2.0},
        {"daniel_casson_autumn", -2.0},
        {"billy_dinh_cinema", 2.0},
        {"rkrkrk_cyberpunk", 3.0},
        {"samalive_vintage", 4.0},
        {"iwona_fairy_tale", 3.0},
        {"cinestill_800t", -4.0},
        {"wilson_lee_golden", 3.0},
        {"luizclas_portrait", 4.0},
        {"ivan_ivanchenko_twilight", 3.0},
        {"jungraphy_neon", 6.0},
    }};
    const auto& table = (settingsVersion >= 5) ? kCatalogV5 : kCatalogV4;
    for (const auto& entry : table) {
        if (recipeId == entry.first) return entry.second;
    }
    return std::nullopt;
}

bool isValidWaveletJson(const Json& val) {
    if (val.is_null()) return true;
    if (!val.is_object() || val.size() != 5 ||
        !val.contains("enabled") || !val.contains("preset") ||
        !val.contains("luma") || !val.contains("chroma") || !val.contains("coarse")) {
        return false;
    }
    if (!val.at("enabled").is_boolean() || !val.at("preset").is_string()) return false;
    const std::string preset = val.at("preset").get<std::string>();
    if (preset != "detail" && preset != "clean" && preset != "custom") return false;
    for (const char* k : {"luma", "chroma", "coarse"}) {
        if (!store::isFiniteNumberJson(val.at(k))) return false;
        const double v = val.at(k).get<double>();
        if (v < 0.0 || v > 100.0) return false;
    }
    return true;
}

Json scaleCurveShape(const Json& shapeObj, double strength) {
    const std::string mode = shapeObj.value("mode", "legacy");
    if (mode != "custom" || strength == 1.0) return shapeObj;
    if (strength == 0.0) {
        return {{"mode", "custom"}, {"points", Json::array({Json::array({0.0, 0.0}), Json::array({1.0, 1.0})})}};
    }
    const auto& pts = shapeObj.at("points");
    if (pts.size() < 2) return shapeObj;
    std::vector<std::pair<double, double>> out;
    out.reserve(pts.size());
    for (const auto& p : pts) out.emplace_back(p[0].get<double>(), p[1].get<double>());
    const size_t last = out.size() - 1;
    if (out.size() == 2) {
        const double rawX0 = clamp01(out[0].first * strength);
        const double rawX1 = clamp01(1.0 + (out[1].first - 1.0) * strength);
        if (rawX0 < rawX1) {
            out[0].first = rawX0;
            out[1].first = rawX1;
        } else if (rawX1 <= 0.0) {
            out[0].first = 0.0;
            out[1].first = std::nextafter(0.0, 1.0);
        } else if (rawX0 >= 1.0) {
            out[0].first = std::nextafter(1.0, 0.0);
            out[1].first = 1.0;
        } else {
            const double denom = out[0].first + (1.0 - out[1].first);
            const double mid = denom > 0.0 ? out[0].first / denom : 0.5;
            out[0].first = std::nextafter(mid, 0.0);
            out[1].first = std::nextafter(mid, 1.0);
        }
    } else {
        out[0].first = std::min(std::nextafter(out[1].first, 0.0), std::max(0.0, out[0].first * strength));
        out[last].first = std::max(std::nextafter(out[last - 1].first, 1.0),
                                   std::min(1.0, 1.0 + (out[last].first - 1.0) * strength));
    }
    double prevY = 0.0;
    for (size_t i = 0; i < out.size(); ++i) {
        const double x = pts[i][0].get<double>();
        const double y = pts[i][1].get<double>();
        double rawY = 0.0;
        if (i == 0) rawY = y * strength;
        else if (i == last) rawY = 1.0 + (y - 1.0) * strength;
        else rawY = x + (y - x) * strength;
        const double cy = std::min(1.0, std::max(prevY, rawY));
        out[i].second = cy;
        prevY = cy;
    }
    Json arr = Json::array();
    for (const auto& p : out) arr.push_back(Json::array({p.first, p.second}));
    return {{"mode", "custom"}, {"points", std::move(arr)}};
}

bool curveShapesEquivalent(const Json& a, const Json& b) {
    const std::string ma = a.value("mode", "legacy");
    const std::string mb = b.value("mode", "legacy");
    if (ma != mb) return false;
    if (ma == "legacy") return true;
    const auto& pa = a.at("points");
    const auto& pb = b.at("points");
    auto isId = [](const Json& pts) {
        if (pts.size() < 2) return false;
        if (pts[0][0].get<double>() != 0.0 || pts[0][1].get<double>() != 0.0) return false;
        if (pts.back()[0].get<double>() != 1.0 || pts.back()[1].get<double>() != 1.0) return false;
        for (const auto& p : pts) {
            if (p[0].get<double>() != p[1].get<double>()) return false;
        }
        return true;
    };
    if (isId(pa) && isId(pb)) return true;
    if (pa.size() != pb.size()) return false;
    for (size_t i = 0; i < pa.size(); ++i) {
        if (std::abs(pa[i][0].get<double>() - pb[i][0].get<double>()) > 1e-12 ||
            std::abs(pa[i][1].get<double>() - pb[i][1].get<double>()) > 1e-12) {
            return false;
        }
    }
    return true;
}

bool curveIsDefaultOrIdentity(const Json& curveObj) {
    if (curveObj.value("mode", "legacy") == "legacy") {
        if (!curveObj.contains("channels")) return true;
        for (const auto& kv : curveObj.at("channels").items()) {
            if (kv.value().value("mode", "legacy") != "legacy") return false;
        }
        return true;
    }
    auto shapeId = [](const Json& s) {
        if (s.value("mode", "legacy") == "legacy") return true;
        const auto& pts = s.at("points");
        for (const auto& p : pts) {
            if (p[0].get<double>() != p[1].get<double>()) return false;
        }
        return !pts.empty() && pts[0][0].get<double>() == 0.0 && pts.back()[0].get<double>() == 1.0;
    };
    if (!shapeId(curveObj)) return false;
    if (curveObj.contains("channels")) {
        for (const auto& kv : curveObj.at("channels").items()) {
            if (!shapeId(kv.value())) return false;
        }
    }
    return true;
}

TargetPlatform parsePlatform(const std::string& name) {
    if (name == "macos") return TargetPlatform::MacOS;
    if (name == "ios") return TargetPlatform::IOS;
    if (name == "windows") return TargetPlatform::Windows;
    if (name == "android") return TargetPlatform::Android;
    return TargetPlatform::Canonical;
}

TargetKind parseTargetKind(const std::string& name) {
    if (name == "sdr_raw") return TargetKind::SdrRaw;
    if (name == "sdr_raster") return TargetKind::SdrRaster;
    if (name == "hdr") return TargetKind::Hdr;
    throw TransferError(TransferErrorReason::InvalidPayload, "Unknown target kind: " + name);
}

std::string resolveLookLookupKey(const std::string& kind, const std::string& id) {
    if (kind == "recipe_lut") return "recipe:" + id;
    if (kind == "managed") return id;
    return kind + ":" + id;
}

bool isValidGeometryCrop(const Json& values) {
    const double x = values.value("geometry.crop.x", 0.0);
    const double y = values.value("geometry.crop.y", 0.0);
    const double w = values.value("geometry.crop.width", 1.0);
    const double h = values.value("geometry.crop.height", 1.0);
    if (w <= 0.0 || h <= 0.0 || x < 0.0 || y < 0.0) return false;
    if (x + w > 1.0 + 1e-9 || y + h > 1.0 + 1e-9) return false;
    return true;
}

} // namespace

std::string TransferError::reasonId() const {
    switch (reason) {
        case TransferErrorReason::InvalidPayload: return "invalid_payload";
        case TransferErrorReason::UnsupportedVersion: return "unsupported_version";
        case TransferErrorReason::EmptyScope: return "empty_scope";
        case TransferErrorReason::DraftRequiresPreflight: return "draft_requires_preflight";
        case TransferErrorReason::Incompatible: return "incompatible";
        case TransferErrorReason::MissingLook: return "missing_look";
        case TransferErrorReason::Unrepresentable: return "unrepresentable";
    }
    return "invalid_payload";
}

std::string noticeFixtureId(TransferNotice notice) {
    switch (notice) {
        case TransferNotice::IgnoredRawDenoise: return "ignored_raw_denoise";
        case TransferNotice::IgnoredPostRgbDenoise: return "ignored_post_rgb_denoise";
        case TransferNotice::IgnoredTargetDenoise: return "ignored_target_denoise";
        case TransferNotice::RetainedTargetProcessingVersion: return "retained_target_processing_version";
    }
    return "";
}

std::string noticePromptKey(TransferNotice notice) {
    switch (notice) {
        case TransferNotice::IgnoredRawDenoise: return "已忽略旧版 RAW 降噪（FBDD）";
        case TransferNotice::IgnoredPostRgbDenoise: return "已忽略渲染后 RGB 降噪";
        case TransferNotice::IgnoredTargetDenoise: return "已忽略目标不支持的普通降噪设置";
        case TransferNotice::RetainedTargetProcessingVersion: return "处理版本与来源不同，已沿用当前照片的处理版本";
    }
    return "";
}

TargetCapabilities TargetCapabilities::forPlatform(TargetPlatform platform) {
    TargetCapabilities c;
    c.platform = platform;
    switch (platform) {
        case TargetPlatform::MacOS:
            c.storesLookOnSettings = false;
            c.supportsAiDenoise = true;
            c.supportsRawDenoise = true;
            c.rejectsNonNeutralLensOnRaster = true;
            c.usesAsShotWhiteBalanceFromSettings = true;
            break;
        case TargetPlatform::Canonical:
            c.storesLookOnSettings = false;
            c.supportsAiDenoise = true;
            c.supportsRawDenoise = true;
            c.rejectsNonNeutralLensOnRaster = false;
            c.usesAsShotWhiteBalanceFromSettings = true;
            break;
        case TargetPlatform::IOS:
            c.storesLookOnSettings = true;
            c.supportsAiDenoise = false;
            c.supportsRawDenoise = false;
            c.rejectsNonNeutralLensOnRaster = false;
            c.usesAsShotWhiteBalanceFromSettings = false;
            break;
        case TargetPlatform::Android:
            c.storesLookOnSettings = false;
            c.supportsAiDenoise = false;
            c.supportsRawDenoise = false;
            c.rejectsNonNeutralLensOnRaster = false;
            c.usesAsShotWhiteBalanceFromSettings = true;
            break;
        case TargetPlatform::Windows:
            c.storesLookOnSettings = false;
            c.supportsAiDenoise = true;
            c.supportsRawDenoise = false;
            c.rejectsNonNeutralLensOnRaster = true;
            c.usesAsShotWhiteBalanceFromSettings = true;
            break;
    }
    return c;
}

TransferPayload TransferPayload::parseAndValidateJson(const std::string& jsonText) {
    Json doc;
    try {
        doc = Json::parse(jsonText);
    } catch (const std::exception& e) {
        throw TransferError(TransferErrorReason::InvalidPayload, std::string("Invalid JSON: ") + e.what());
    }
    return parseAndValidate(doc);
}

TransferPayload TransferPayload::parseAndValidate(const Json& doc) {
    if (!doc.is_object()) {
        throw TransferError(TransferErrorReason::InvalidPayload, "Payload root must be an object");
    }
    for (const auto& kv : doc.items()) {
        if (kv.key() != "payload_version" && kv.key() != "scope_version" &&
            kv.key() != "source" && kv.key() != "values" &&
            kv.key() != "local_masks" && kv.key() != "spot_heal") {
            throw TransferError(TransferErrorReason::InvalidPayload, "Unknown field in payload: " + kv.key());
        }
    }
    if (!doc.contains("payload_version") || !doc.contains("scope_version") ||
        !doc.contains("source") || !doc.contains("values")) {
        throw TransferError(TransferErrorReason::InvalidPayload, "Missing required payload keys");
    }
    int64_t pv = 0;
    int64_t sv = 0;
    if (!store::isStrictIntJson(doc.at("payload_version"), pv) ||
        !store::isStrictIntJson(doc.at("scope_version"), sv)) {
        throw TransferError(TransferErrorReason::InvalidPayload, "payload_version and scope_version must be integers");
    }
    const Json& src = doc.at("source");
    if (!src.is_object()) {
        throw TransferError(TransferErrorReason::InvalidPayload, "source must be an object");
    }
    for (const auto& kv : src.items()) {
        if (kv.key() != "identifier" && kv.key() != "is_raw" &&
            kv.key() != "processing_version" && kv.key() != "recipe" &&
            kv.key() != "hdr_processing_version") {
            throw TransferError(TransferErrorReason::InvalidPayload, "Unknown field in source: " + kv.key());
        }
    }
    if (!src.contains("identifier") || !src.at("identifier").is_string() ||
        !src.contains("is_raw") || !src.at("is_raw").is_boolean() ||
        !src.contains("processing_version")) {
        throw TransferError(TransferErrorReason::InvalidPayload, "source missing required fields");
    }
    int64_t procVer = 0;
    if (!store::isStrictIntJson(src.at("processing_version"), procVer)) {
        throw TransferError(TransferErrorReason::InvalidPayload, "source.processing_version must be an integer");
    }

    TransferPayload out;
    out.payloadVersion = static_cast<int>(pv);
    out.scopeVersion = static_cast<int>(sv);
    out.source.identifier = src.at("identifier").get<std::string>();
    out.source.isRaw = src.at("is_raw").get<bool>();
    out.source.processingVersion = static_cast<int>(procVer);

    if (src.contains("hdr_processing_version") && !src.at("hdr_processing_version").is_null()) {
        int64_t hv = 0;
        if (!store::isStrictIntJson(src.at("hdr_processing_version"), hv)) {
            throw TransferError(TransferErrorReason::InvalidPayload, "hdr_processing_version must be an integer");
        }
        out.source.hdrProcessingVersion = static_cast<int>(hv);
    }

    if (src.contains("recipe") && !src.at("recipe").is_null()) {
        try {
            store::validateRecipeContext(src.at("recipe"));
        } catch (const platform::StoreError& err) {
            throw TransferError(TransferErrorReason::InvalidPayload, err.what());
        }
        RecipeContext rc;
        rc.id = src.at("recipe").at("id").get<std::string>();
        rc.strength = src.at("recipe").at("strength").get<double>();
        rc.settingsVersion = static_cast<int>(src.at("recipe").at("settings_version").get<int64_t>());
        out.source.recipe = std::move(rc);
    }

    if (!doc.at("values").is_object()) {
        throw TransferError(TransferErrorReason::InvalidPayload, "values must be an object");
    }
    out.values = doc.at("values");
    if (doc.contains("local_masks")) {
        out.localMasks = validateAndCanonicalizeV22Section(doc.at("local_masks"), true);
    }
    if (doc.contains("spot_heal")) {
        out.spotHeal = validateAndCanonicalizeV22Section(doc.at("spot_heal"), false);
    }
    out.validate();
    return out;
}

void TransferPayload::validate() const {
    const bool hdrContext = source.isHdr();
    const bool validVersion =
        (payloadVersion == 1 && scopeVersion == 1 && !hdrContext) ||
        (payloadVersion == 2 && scopeVersion == 2 && hdrContext);
    if (!validVersion) {
        throw TransferError(TransferErrorReason::UnsupportedVersion, "Unsupported payload or scope version");
    }
    if (hdrContext) {
        const int hv = *source.hdrProcessingVersion;
        if (hv < 1 || hv > 10) {
            throw TransferError(TransferErrorReason::UnsupportedVersion, "Unsupported hdr_processing_version");
        }
        if (source.isRaw || source.recipe.has_value()) {
            throw TransferError(TransferErrorReason::InvalidPayload, "hdr context");
        }
        if (localMasks.has_value() || spotHeal.has_value()) {
            throw TransferError(TransferErrorReason::Incompatible,
                localMasks.has_value() ? "local_masks" : "spot_heal");
        }
    }
    if (localMasks.has_value()) {
        (void)validateAndCanonicalizeV22Section(*localMasks, true);
    }
    if (spotHeal.has_value()) {
        (void)validateAndCanonicalizeV22Section(*spotHeal, false);
    }
    if (!values.is_object() || (values.empty() && !localMasks.has_value() && !spotHeal.has_value())) {
        throw TransferError(TransferErrorReason::EmptyScope, "Transfer payload values cannot be empty");
    }
    // 与客户端解析器一致收 1–4。
    if (source.identifier.empty() || source.processingVersion < 1 || source.processingVersion > 4) {
        throw TransferError(TransferErrorReason::InvalidPayload, "source");
    }

    if (!values.empty()) {
        Json recipeJson;
        const Json* recipePtr = nullptr;
        if (source.recipe.has_value()) {
            recipeJson = {
                {"id", source.recipe->id},
                {"strength", source.recipe->strength},
                {"settings_version", source.recipe->settingsVersion},
            };
            recipePtr = &recipeJson;
        }

        try {
            store::validateTransferValues(values, hdrContext, source.hdrProcessingVersion, source.isRaw, recipePtr);
        } catch (const platform::StoreError& err) {
            throw TransferError(TransferErrorReason::InvalidPayload, err.what());
        }
    }

    if (!hdrContext && values.contains("color.white_balance.mode") &&
        values.at("color.white_balance.mode").is_string()) {
        const std::string wbMode = values.at("color.white_balance.mode").get<std::string>();
        if (source.isRaw && (wbMode == "relative" || wbMode == "none")) {
            throw TransferError(TransferErrorReason::InvalidPayload,
                "RAW source cannot use raster white balance mode: " + wbMode);
        }
        if (!source.isRaw && (wbMode == "camera" || wbMode == "temperature")) {
            throw TransferError(TransferErrorReason::InvalidPayload,
                "Raster source cannot use RAW white balance mode: " + wbMode);
        }
    }

    // Additional strict validation parity with Swift AdjustmentTransferPayload.valid(wavelet)
    if (values.contains("detail.denoise.wavelet") && !isValidWaveletJson(values.at("detail.denoise.wavelet"))) {
        throw TransferError(TransferErrorReason::InvalidPayload, "detail.denoise.wavelet");
    }
}

Json TransferPayload::toJson() const {
    Json src = {
        {"identifier", source.identifier},
        {"is_raw", source.isRaw},
        {"processing_version", source.processingVersion},
    };
    if (source.recipe.has_value()) {
        src["recipe"] = {
            {"id", source.recipe->id},
            {"strength", source.recipe->strength},
            {"settings_version", source.recipe->settingsVersion},
        };
    }
    if (source.hdrProcessingVersion.has_value()) {
        src["hdr_processing_version"] = *source.hdrProcessingVersion;
    }
    Json out = {
        {"payload_version", payloadVersion},
        {"scope_version", scopeVersion},
        {"source", std::move(src)},
        {"values", values},
    };
    if (localMasks.has_value()) {
        out["local_masks"] = *localMasks;
    }
    if (spotHeal.has_value()) {
        out["spot_heal"] = *spotHeal;
    }
    return out;
}

// ============================================================================
// Refinement
// ============================================================================

Json Refinement::scaleCurve(const Json& curveObj, double strength) {
    Json out = scaleCurveShape(curveObj, strength);
    if (curveObj.contains("channels") && curveObj.at("channels").is_object()) {
        Json ch = Json::object();
        static const std::array<const char*, 3> kCh = {"red", "green", "blue"};
        const Json empty = {{"mode", "legacy"}, {"points", Json::array()}};
        for (const char* cname : kCh) {
            ch[cname] = curveObj.at("channels").contains(cname)
                ? scaleCurveShape(curveObj.at("channels").at(cname), strength)
                : empty;
        }
        out["channels"] = std::move(ch);
    }
    return out;
}

Json Refinement::scaleParametric(const Json& paramObj, double strength) {
    if (strength == 1.0) return paramObj;
    auto clampBand = [](double v) { return clampRange(v, -100.0, 100.0); };
    return {
        {"highlights", clampBand(paramObj.at("highlights").get<double>() * strength)},
        {"lights", clampBand(paramObj.at("lights").get<double>() * strength)},
        {"darks", clampBand(paramObj.at("darks").get<double>() * strength)},
        {"shadows", clampBand(paramObj.at("shadows").get<double>() * strength)},
        {"split_shadow", paramObj.at("split_shadow").get<double>()},
        {"split_midtone", paramObj.at("split_midtone").get<double>()},
        {"split_highlight", paramObj.at("split_highlight").get<double>()},
    };
}

Json Refinement::scaleGradingWheel(const Json& wheelObj, double strength) {
    const double hue = wheelObj.at("hue").get<double>();
    const double sat = clampRange(wheelObj.at("saturation").get<double>() * strength, 0.0, 100.0);
    const double lum = clampRange(wheelObj.value("luminance", 0.0) * strength, -100.0, 100.0);
    Json out = {{"hue", hue}, {"saturation", sat}};
    if (lum != 0.0) out["luminance"] = lum;
    return out;
}

Json Refinement::scaleSelectiveColor(const Json& selectiveObj, double strength) {
    static const std::array<const char*, 9> kBands = {
        "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
    };
    const std::string method = selectiveObj.value("method", std::string("relative"));
    const Json& inBands = selectiveObj.contains("bands") && selectiveObj.at("bands").is_object()
        ? selectiveObj.at("bands")
        : Json::object();
    Json outBands = Json::object();
    for (const char* b : kBands) {
        const Json bandIn = inBands.contains(b) && inBands.at(b).is_object()
            ? inBands.at(b)
            : Json{{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
        outBands[b] = {
            {"cyan", clampRange(bandIn.value("cyan", 0.0) * strength, -100.0, 100.0)},
            {"magenta", clampRange(bandIn.value("magenta", 0.0) * strength, -100.0, 100.0)},
            {"yellow", clampRange(bandIn.value("yellow", 0.0) * strength, -100.0, 100.0)},
            {"black", clampRange(bandIn.value("black", 0.0) * strength, -100.0, 100.0)},
        };
    }
    return {{"method", method}, {"bands", std::move(outBands)}};
}

Json Refinement::scaleValue(const std::string& fieldId, const Json& value, double strength) {
    if (fieldId == "light.curve") return scaleCurve(value, strength);
    if (fieldId == "light.curve.parametric") return scaleParametric(value, strength);
    if (fieldId == "color.selective_color" && value.is_object()) {
        return scaleSelectiveColor(value, strength);
    }
    if (fieldId.rfind("color.grading.", 0) == 0 && value.is_object()) {
        return scaleGradingWheel(value, strength);
    }
    if (value.is_number()) {
        const double v = value.get<double>();
        if (fieldId == "light.contrast" || fieldId == "color.saturation") {
            return 1.0 + (v - 1.0) * strength;
        }
        if (isRefinementScalar(fieldId)) {
            const double limit = (fieldId == "light.s_curve") ? 1.0 : 100.0;
            return clampRange(v * strength, -limit, limit);
        }
        if (isV5RefinementScalar(fieldId)) {
            const double lo = isV5UnsignedRefinementScalar(fieldId) ? 0.0 : -100.0;
            return clampRange(v * strength, lo, 100.0);
        }
        return v * strength;
    }
    return value;
}

Json Refinement::invertCurve(const Json& effectiveCurveObj, double strength, const Json& preserving) {
    if (equivalent("light.curve", scaleCurve(preserving, strength), effectiveCurveObj)) {
        return preserving;
    }
    if (curveIsDefaultOrIdentity(effectiveCurveObj) && (strength == 0.0 || effectiveCurveObj.value("mode", "legacy") == "legacy")) {
        return effectiveCurveObj;
    }
    if (curveIsDefaultOrIdentity(effectiveCurveObj)) {
        return effectiveCurveObj;
    }
    if (strength == 0.0) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve");
    }
    auto invertShape = [&](const Json& shape) -> Json {
        if (shape.value("mode", "legacy") != "custom") return shape;
        const auto& pts = shape.at("points");
        const size_t last = pts.size() - 1;
        Json outPts = Json::array();
        for (size_t i = 0; i < pts.size(); ++i) {
            const double x = pts[i][0].get<double>();
            const double y = pts[i][1].get<double>();
            if (i == 0) {
                outPts.push_back(Json::array({clamp01(x / strength), clamp01(y / strength)}));
            } else if (i == last) {
                outPts.push_back(Json::array({clamp01(1.0 + (x - 1.0) / strength), clamp01(1.0 + (y - 1.0) / strength)}));
            } else {
                outPts.push_back(Json::array({x, clamp01(x + (y - x) / strength)}));
            }
        }
        return {{"mode", "custom"}, {"points", std::move(outPts)}};
    };
    Json candidate = invertShape(effectiveCurveObj);
    if (effectiveCurveObj.contains("channels") && effectiveCurveObj.at("channels").is_object()) {
        Json ch = Json::object();
        static const std::array<const char*, 3> kCh = {"red", "green", "blue"};
        const Json empty = {{"mode", "legacy"}, {"points", Json::array()}};
        for (const char* cname : kCh) {
            ch[cname] = effectiveCurveObj.at("channels").contains(cname)
                ? invertShape(effectiveCurveObj.at("channels").at(cname))
                : empty;
        }
        candidate["channels"] = std::move(ch);
    }
    try {
        (void)store::validateToneCurveShape(
            Json{{"mode", candidate.at("mode")}, {"points", candidate.at("points")}}, "light.curve");
        if (candidate.contains("channels")) {
            for (const auto& kv : candidate.at("channels").items()) {
                (void)store::validateToneCurveShape(kv.value(), "light.curve.channels." + kv.key());
            }
        }
    } catch (const platform::StoreError&) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve");
    }
    if (!equivalent("light.curve", scaleCurve(candidate, strength), effectiveCurveObj)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve");
    }
    return candidate;
}

Json Refinement::invertParametric(const Json& effectiveParamObj, double strength, const Json& preserving) {
    if (equivalent("light.curve.parametric", scaleParametric(preserving, strength), effectiveParamObj)) {
        return preserving;
    }
    const bool isIdentity =
        effectiveParamObj.at("highlights").get<double>() == 0.0 &&
        effectiveParamObj.at("lights").get<double>() == 0.0 &&
        effectiveParamObj.at("darks").get<double>() == 0.0 &&
        effectiveParamObj.at("shadows").get<double>() == 0.0;
    if (isIdentity) return effectiveParamObj;
    if (strength == 0.0) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve.parametric");
    }
    auto clampBand = [](double v) { return clampRange(v, -100.0, 100.0); };
    Json candidate = {
        {"highlights", clampBand(effectiveParamObj.at("highlights").get<double>() / strength)},
        {"lights", clampBand(effectiveParamObj.at("lights").get<double>() / strength)},
        {"darks", clampBand(effectiveParamObj.at("darks").get<double>() / strength)},
        {"shadows", clampBand(effectiveParamObj.at("shadows").get<double>() / strength)},
        {"split_shadow", effectiveParamObj.at("split_shadow").get<double>()},
        {"split_midtone", effectiveParamObj.at("split_midtone").get<double>()},
        {"split_highlight", effectiveParamObj.at("split_highlight").get<double>()},
    };
    if (!equivalent("light.curve.parametric", scaleParametric(candidate, strength), effectiveParamObj)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "light.curve.parametric");
    }
    return candidate;
}

Json Refinement::invertGradingWheel(const Json& effectiveWheelObj, double strength, const Json& preserving) {
    if (equivalent("color.grading.shadows", scaleGradingWheel(preserving, strength), effectiveWheelObj)) {
        return preserving;
    }
    const double sat = effectiveWheelObj.at("saturation").get<double>();
    const double lum = effectiveWheelObj.value("luminance", 0.0);
    if (strength == 0.0 && (sat != 0.0 || lum != 0.0)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "color.grading");
    }
    const double invSat = strength == 0.0 ? 0.0 : clampRange(sat / strength, 0.0, 100.0);
    const double invLum = strength == 0.0 ? 0.0 : clampRange(lum / strength, -100.0, 100.0);
    Json candidate = {{"hue", effectiveWheelObj.at("hue").get<double>()}, {"saturation", invSat}};
    if (invLum != 0.0) candidate["luminance"] = invLum;
    if (!equivalent("color.grading.shadows", scaleGradingWheel(candidate, strength), effectiveWheelObj)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "color.grading");
    }
    return candidate;
}

Json Refinement::invertSelectiveColor(const Json& effectiveSelectiveObj, double strength, const Json& preserving) {
    if (equivalent("color.selective_color", scaleSelectiveColor(preserving, strength), effectiveSelectiveObj)) {
        return preserving;
    }
    static const std::array<const char*, 9> kBands = {
        "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
    };
    const std::string method = effectiveSelectiveObj.value("method", std::string("relative"));
    const Json& inBands = effectiveSelectiveObj.contains("bands") && effectiveSelectiveObj.at("bands").is_object()
        ? effectiveSelectiveObj.at("bands")
        : Json::object();
    Json outBands = Json::object();
    for (const char* b : kBands) {
        const Json bandIn = inBands.contains(b) && inBands.at(b).is_object()
            ? inBands.at(b)
            : Json{{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
        Json bandOut = Json::object();
        for (const char* c : {"cyan", "magenta", "yellow", "black"}) {
            const double eff = bandIn.value(c, 0.0);
            if (strength == 0.0) {
                if (eff != 0.0) throw TransferError(TransferErrorReason::Unrepresentable, "color.selective_color");
                bandOut[c] = 0.0;
            } else {
                bandOut[c] = clampRange(eff / strength, -100.0, 100.0);
            }
        }
        outBands[b] = std::move(bandOut);
    }
    Json candidate = {{"method", method}, {"bands", std::move(outBands)}};
    if (!equivalent("color.selective_color", scaleSelectiveColor(candidate, strength), effectiveSelectiveObj)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "color.selective_color");
    }
    return candidate;
}

bool Refinement::equivalent(const std::string& fieldId, const Json& a, const Json& b) {
    if (fieldId == "color.selective_color") {
        if (a.value("method", std::string("relative")) != b.value("method", std::string("relative"))) {
            return false;
        }
        static const std::array<const char*, 9> kBands = {
            "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
        };
        const Json emptyBand = {{"cyan", 0.0}, {"magenta", 0.0}, {"yellow", 0.0}, {"black", 0.0}};
        const Json& ba = a.contains("bands") && a.at("bands").is_object() ? a.at("bands") : Json::object();
        const Json& bb = b.contains("bands") && b.at("bands").is_object() ? b.at("bands") : Json::object();
        for (const char* band : kBands) {
            const Json& ja = ba.contains(band) ? ba.at(band) : emptyBand;
            const Json& jb = bb.contains(band) ? bb.at(band) : emptyBand;
            for (const char* c : {"cyan", "magenta", "yellow", "black"}) {
                if (static_cast<float>(ja.value(c, 0.0)) != static_cast<float>(jb.value(c, 0.0))) {
                    return false;
                }
            }
        }
        return true;
    }
    if (fieldId == "light.curve") {
        if (!curveShapesEquivalent(a, b)) return false;
        static const std::array<const char*, 3> kCh = {"red", "green", "blue"};
        const Json empty = {{"mode", "legacy"}, {"points", Json::array()}};
        for (const char* ch : kCh) {
            const Json ca = (a.contains("channels") && a.at("channels").contains(ch)) ? a.at("channels").at(ch) : empty;
            const Json cb = (b.contains("channels") && b.at("channels").contains(ch)) ? b.at("channels").at(ch) : empty;
            if (!curveShapesEquivalent(ca, cb)) return false;
        }
        return true;
    }
    if (fieldId == "light.curve.parametric") {
        if (a.at("split_shadow").get<double>() != b.at("split_shadow").get<double>() ||
            a.at("split_midtone").get<double>() != b.at("split_midtone").get<double>() ||
            a.at("split_highlight").get<double>() != b.at("split_highlight").get<double>()) {
            return false;
        }
        for (const char* k : {"highlights", "lights", "darks", "shadows"}) {
            if (std::abs(a.at(k).get<double>() - b.at(k).get<double>()) > 1e-12) return false;
        }
        return true;
    }
    return a.at("hue").get<double>() == b.at("hue").get<double>() &&
           static_cast<float>(a.at("saturation").get<double>()) == static_cast<float>(b.at("saturation").get<double>()) &&
           static_cast<float>(a.value("luminance", 0.0)) == static_cast<float>(b.value("luminance", 0.0));
}

// ============================================================================
// HDR Transfer
// ============================================================================

Json legacyPayloadFromHdr(const TransferPayload& payload) {
    payload.validate();
    if (!payload.source.isHdr()) return payload.toJson();
    for (const auto& [k, _] : payload.values.items()) {
        if (isHdrRelativeField(k)) {
            throw TransferError(TransferErrorReason::Incompatible, "hdr.relative_white_balance");
        }
        if (isHdrToneField(k)) {
            throw TransferError(TransferErrorReason::Incompatible, "hdr.tone");
        }
        if (isHdrColorField(k)) {
            throw TransferError(TransferErrorReason::Incompatible, "hdr.color");
        }
        if (isHdrRenditionField(k)) {
            throw TransferError(TransferErrorReason::Incompatible, "hdr.rendition");
        }
        if (isHdrEffectsField(k)) {
            throw TransferError(TransferErrorReason::Incompatible, "hdr.effects");
        }
        if (isHdrDetailField(k)) {
            throw TransferError(TransferErrorReason::Incompatible, "hdr.detail");
        }
        if (k == "hdr.look" || k == "hdr.camera_development") {
            throw TransferError(TransferErrorReason::Incompatible, k);
        }
    }
    TransferPayload legacy;
    legacy.payloadVersion = 1;
    legacy.scopeVersion = 1;
    legacy.source.identifier = payload.source.identifier;
    legacy.source.isRaw = false;
    legacy.source.processingVersion = payload.source.processingVersion;
    legacy.values = payload.values;
    legacy.validate();
    return legacy.toJson();
}

Json prepareHdrTransferJson(const Json& payloadDoc, const Json& targetDoc, bool cameraRaw) {
    const TransferPayload payload = TransferPayload::parseAndValidate(payloadDoc);
    if (payload.localMasks.has_value() || payload.spotHeal.has_value()) {
        throw TransferError(TransferErrorReason::Incompatible,
            payload.localMasks.has_value() ? "local_masks" : "spot_heal");
    }
    const int targetHdrVer = targetDoc.value("hdr_processing_version", 10);
    if (targetHdrVer < 1 || targetHdrVer > 10) {
        throw TransferError(TransferErrorReason::UnsupportedVersion, "Invalid target hdr_processing_version");
    }

    auto allowed = store::hdrSupportedFields(targetHdrVer);
    if (!cameraRaw) allowed.erase("hdr.camera_development");

    for (const auto& [k, _] : payload.values.items()) {
        if (allowed.count(k) == 0) {
            throw TransferError(TransferErrorReason::Incompatible, k);
        }
        if (!payload.source.isHdr()) {
            if (isHdrToneField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.tone");
            if (isHdrColorField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.color");
            if (isHdrEffectsField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.effects");
            if (isHdrDetailField(k)) throw TransferError(TransferErrorReason::Incompatible, "hdr.detail");
        }
    }

    if (targetDoc.contains("available_looks") && targetDoc.at("available_looks").is_array() &&
        payload.values.contains("hdr.look") && payload.values.at("hdr.look").is_object()) {
        std::unordered_set<std::string> avail;
        for (const auto& item : targetDoc.at("available_looks")) {
            if (item.is_string()) avail.insert(item.get<std::string>());
        }
        const auto& hl = payload.values.at("hdr.look");
        const std::string sha = hl.value("sha256", std::string(""));
        const std::string name = hl.value("name", std::string(""));
        const bool found = (!sha.empty() && (avail.count(sha) || avail.count("custom:" + sha) || avail.count("builtin:" + sha))) ||
                           (!name.empty() && avail.count(name));
        if (!found) {
            throw TransferError(TransferErrorReason::MissingLook, sha.empty() ? name : sha);
        }
    }

    Json state = defaultHdrNeutralValues(targetHdrVer, cameraRaw);
    if (targetDoc.contains("seed_payload") && !targetDoc.at("seed_payload").is_null()) {
        const TransferPayload seed = TransferPayload::parseAndValidate(targetDoc.at("seed_payload"));
        for (const auto& [k, v] : seed.values.items()) {
            state[k] = v;
        }
    }
    if (targetDoc.contains("values") && targetDoc.at("values").is_object()) {
        for (const auto& [k, v] : targetDoc.at("values").items()) {
            state[k] = v;
        }
    }

    const Json initialState = state;
    const double recipeScale = payload.source.recipe.has_value() ? payload.source.recipe->strength : 1.0;

    for (const auto& [k, val] : payload.values.items()) {
        if (isHdrCommonField(k) && k != "hdr.relative_temperature" && k != "hdr.relative_tint") {
            double num = val.get<double>();
            if (payload.source.recipe.has_value() && recipeScale != 1.0) {
                num = (k == "light.contrast" || k == "color.saturation")
                    ? 1.0 + (num - 1.0) * recipeScale
                    : num * recipeScale;
            }
            if (!state.contains(k) || !jsonNumbersEqual(state.at(k), Json(num))) {
                state[k] = num;
            }
        } else {
            state[k] = val;
        }
    }

    if (!isValidGeometryCrop(state)) {
        throw TransferError(TransferErrorReason::Incompatible, "hdr.parameters");
    }

    const bool changed = !jsonNumbersEqual(state, initialState);
    Json resultValues = Json::object();
    for (const auto& [k, _] : payload.values.items()) {
        if (state.contains(k)) resultValues[k] = state.at(k);
    }

    return {
        {"status", changed ? "applied" : "unchanged"},
        {"values", std::move(resultValues)},
        {"state", std::move(state)},
        {"effective", Json::object()},
        {"notices", Json::array()},
    };
}

Json captureHdrBatchPayloadJson(const Json& requestDoc) {
    const bool targetIsHdr = requestDoc.value("target_is_hdr", false);
    const int hdrVer = requestDoc.value("hdr_processing_version", 10);
    const int procVer = requestDoc.value("processing_version", 3);
    const std::string identifier = requestDoc.value("identifier", std::string("hdr-source"));
    const Json& values = requestDoc.at("values");
    const Json neutral = defaultHdrNeutralValues(hdrVer, false);

    auto allowed = store::hdrSupportedFields(hdrVer);
    allowed.erase("hdr.camera_development");

    auto allDefault = [&](auto pred) {
        for (const auto& fid : allowed) {
            if (!pred(fid)) continue;
            const Json cur = values.contains(fid) ? values.at(fid) : neutral.at(fid);
            const Json def = neutral.at(fid);
            if (!jsonNumbersEqual(cur, def)) return false;
        }
        return true;
    };

    if (!targetIsHdr) {
        const double temp = values.value("hdr.relative_temperature", 6500.0);
        const double tint = values.value("hdr.relative_tint", 0.0);
        if (temp == 6500.0 && tint == 0.0) {
            allowed.erase("hdr.relative_temperature");
            allowed.erase("hdr.relative_tint");
        }
        if (allDefault(isHdrToneField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (isHdrToneField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (allDefault(isHdrColorField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (isHdrColorField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (allDefault(isHdrRenditionField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (isHdrRenditionField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (allDefault(isHdrEffectsField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (isHdrEffectsField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (allDefault(isHdrDetailField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (isHdrDetailField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (values.value("hdr.look", Json(nullptr)).is_null()) {
            allowed.erase("hdr.look");
        }
    }

    Json outValues = Json::object();
    for (const auto& fid : allowed) {
        if (values.contains(fid)) outValues[fid] = values.at(fid);
        else if (neutral.contains(fid)) outValues[fid] = neutral.at(fid);
    }

    TransferPayload out;
    out.payloadVersion = 2;
    out.scopeVersion = 2;
    out.source.identifier = identifier;
    out.source.isRaw = false;
    out.source.processingVersion = procVer;
    out.source.hdrProcessingVersion = hdrVer;
    out.values = std::move(outValues);
    out.validate();
    return out.toJson();
}

// ============================================================================
// Full SDR/HDR Transfer Prepare & Capture
// ============================================================================

Json prepareTransferJson(const Json& payloadDoc, const Json& targetDoc) {
    if (!targetDoc.is_object() || !targetDoc.contains("kind")) {
        throw TransferError(TransferErrorReason::InvalidPayload, "target.kind is required");
    }
    if (targetDoc.value("has_uncommitted_draft", false)) {
        throw TransferError(TransferErrorReason::DraftRequiresPreflight, "Target has uncommitted draft");
    }

    const TransferPayload parsed = TransferPayload::parseAndValidate(payloadDoc);
    const TargetKind targetKind = parseTargetKind(targetDoc.at("kind").get<std::string>());
    const TargetPlatform platform = parsePlatform(targetDoc.value("platform", std::string("canonical")));
    TargetCapabilities caps = TargetCapabilities::forPlatform(platform);
    if (targetDoc.contains("supports_raw_denoise") && targetDoc.at("supports_raw_denoise").is_boolean()) {
        caps.supportsRawDenoise = targetDoc.at("supports_raw_denoise").get<bool>();
        // On iOS/Android/Windows fixtures, platform profile overrides raw denoise support if platform is explicitly ios/android/windows
        if (platform == TargetPlatform::IOS || platform == TargetPlatform::Android || platform == TargetPlatform::Windows) {
            caps.supportsRawDenoise = false;
        }
    }
    if (targetDoc.contains("supports_ai_denoise") && targetDoc.at("supports_ai_denoise").is_boolean()) {
        caps.supportsAiDenoise = targetDoc.at("supports_ai_denoise").get<bool>();
    }

    const bool cameraRaw = targetDoc.value("camera_raw", false);
    if (targetKind == TargetKind::Hdr) {
        return prepareHdrTransferJson(payloadDoc, targetDoc, cameraRaw);
    }

    // SDR target receiving HDR payload -> try legacy conversion
    if (parsed.source.isHdr()) {
        const Json legacyDoc = legacyPayloadFromHdr(parsed);
        return prepareTransferJson(legacyDoc, targetDoc);
    }

    const bool targetIsRaw = (targetKind == TargetKind::SdrRaw);
    const bool aiDenoiseEnabled = targetDoc.value("ai_denoise_enabled", false);
    const bool lensValid = targetDoc.value("lens_valid", true);

    bool hasAvailableLooks = false;
    std::unordered_set<std::string> availableLooks;
    if (targetDoc.contains("available_looks") && targetDoc.at("available_looks").is_array()) {
        hasAvailableLooks = true;
        for (const auto& item : targetDoc.at("available_looks")) {
            if (item.is_string()) availableLooks.insert(item.get<std::string>());
        }
    }

    std::optional<double> asShotTemp;
    std::optional<double> asShotTint;
    if (targetDoc.contains("as_shot_wb") && targetDoc.at("as_shot_wb").is_array() &&
        targetDoc.at("as_shot_wb").size() == 2 &&
        store::isFiniteNumberJson(targetDoc.at("as_shot_wb")[0]) &&
        store::isFiniteNumberJson(targetDoc.at("as_shot_wb")[1])) {
        asShotTemp = targetDoc.at("as_shot_wb")[0].get<double>();
        asShotTint = targetDoc.at("as_shot_wb")[1].get<double>();
    }

    // Build initial target state from defaults + seed_payload + explicit target values
    Json state = defaultSdrNeutralValues(targetIsRaw);
    int targetProcVer = targetDoc.value("processing_version", 3);
    std::optional<RecipeContext> targetRecipe;
    if (targetDoc.contains("seed_payload") && !targetDoc.at("seed_payload").is_null()) {
        const TransferPayload seed = TransferPayload::parseAndValidate(targetDoc.at("seed_payload"));
        targetProcVer = seed.source.processingVersion;
        targetRecipe = seed.source.recipe;
        for (const auto& [k, v] : seed.values.items()) {
            if (k == "detail.denoise.post_rgb") {
                state[k] = 0.0;
            } else if (k == "detail.denoise.raw_level" && (!targetIsRaw || !caps.supportsRawDenoise)) {
                state[k] = 0;
            } else {
                state[k] = v;
            }
        }
    }
    if (targetDoc.contains("values") && targetDoc.at("values").is_object()) {
        for (const auto& [k, v] : targetDoc.at("values").items()) {
            state[k] = v;
        }
    }
    const Json initialState = state;

    std::vector<std::string> notices;
    auto addNotice = [&](TransferNotice n) {
        const std::string id = noticeFixtureId(n);
        if (std::find(notices.begin(), notices.end(), id) == notices.end()) {
            notices.push_back(id);
        }
    };

    if (parsed.source.processingVersion != targetProcVer) {
        addNotice(TransferNotice::RetainedTargetProcessingVersion);
    }

    // Compute before-effective numbers for scaled fields
    auto computeEffective = [&](const Json& st, const std::optional<RecipeContext>& rc) -> std::map<std::string, double> {
        std::map<std::string, double> eff;
        for (const auto& f : adjustment_field_spec::kTransferFields) {
            const std::string fid = f.id;
            if (isPrimaryRecipeScaledScalar(fid) || isRefinementScalar(fid) || isV5RefinementScalar(fid) ||
                isHslField(fid) || fid == "detail.sharpening") {
                if (st.contains(fid) && st.at(fid).is_number()) {
                    eff[fid] = sourceEffectiveScalar(st.at(fid).get<double>(), fid, rc);
                }
            }
        }
        return eff;
    };
    const auto beforeEff = computeEffective(state, targetRecipe);

    // Look handling
    bool fullRecipe = false;
    std::optional<RecipeContext> resultRecipe = targetRecipe;
    if (parsed.values.contains("looks.reference")) {
        Json look = parsed.values.at("looks.reference");
        const std::string kind = look.at("kind").get<std::string>();
        if (kind != "neutral") {
            const std::string id = look.at("id").get<std::string>();
            const std::string lookup = resolveLookLookupKey(kind, id);
            if (hasAvailableLooks && availableLooks.count(lookup) == 0 && availableLooks.count(id) == 0) {
                throw TransferError(TransferErrorReason::MissingLook, lookup);
            }
            if (kind == "recipe") {
                const int ver = parsed.source.recipe ? parsed.source.recipe->settingsVersion : 3;
                static const std::unordered_set<std::string> kBaseDeps = {
                    "looks.reference", "looks.strength", "light.exposure", "light.contrast",
                    "light.highlights", "light.shadows", "color.saturation",
                    "color.white_balance.mode", "color.white_balance.temperature_kelvin", "color.white_balance.tint"
                };
                bool hasAll = true;
                for (const auto& dep : kBaseDeps) {
                    if (!parsed.values.contains(dep)) { hasAll = false; break; }
                }
                if (hasAll) {
                    for (const auto& f : adjustment_field_spec::kTransferFields) {
                        if (isHslField(f.id) && !parsed.values.contains(f.id)) {
                            hasAll = false;
                            break;
                        }
                    }
                }
                if (hasAll && ver >= 4) {
                    for (const auto& f : adjustment_field_spec::kTransferFields) {
                        if ((isRefinementScalar(f.id) || isRefinementObject(f.id)) && !parsed.values.contains(f.id)) {
                            hasAll = false;
                            break;
                        }
                    }
                }
                if (hasAll && ver >= 5) {
                    for (const auto& f : adjustment_field_spec::kTransferFields) {
                        const std::string fid(f.id);
                        if ((isV5RefinementScalar(fid) || isV5RecipeConfigField(fid) || fid == "color.selective_color") &&
                            !parsed.values.contains(fid)) {
                            hasAll = false;
                            break;
                        }
                    }
                }
                fullRecipe = hasAll;
                if (fullRecipe) {
                    resultRecipe = parsed.source.recipe;
                } else {
                    resultRecipe = std::nullopt;
                    if (ver >= 5) {
                        look = {{"kind", "neutral"}, {"id", nullptr}};
                    } else {
                        look["kind"] = "recipe_lut";
                    }
                }
            } else {
                resultRecipe = std::nullopt;
            }
        } else {
            resultRecipe = std::nullopt;
        }
        state["looks.reference"] = look;
    }
    if (parsed.values.contains("looks.strength")) {
        state["looks.strength"] = parsed.values.at("looks.strength");
        if (resultRecipe.has_value()) {
            resultRecipe->strength = state.at("looks.strength").get<double>();
        }
    }

    const bool contextChanged = !(resultRecipe == targetRecipe);
    const double targetScale = resultRecipe ? resultRecipe->strength : 1.0;
    const int targetRecipeSettingsVer = resultRecipe ? resultRecipe->settingsVersion : 4;
    const double targetRefinementScale = resultRecipe ? resultRecipe->refinementScale() : 1.0;
    const double prevRefinementScale = targetRecipe ? targetRecipe->refinementScale() : 1.0;
    const double targetV5Scale = resultRecipe ? resultRecipe->v5RefinementScale() : 1.0;
    const double prevV5Scale = targetRecipe ? targetRecipe->v5RefinementScale() : 1.0;

    // Scalar & HSL fields
    for (const auto& f : adjustment_field_spec::kTransferFields) {
        const std::string fid = f.id;
        if (!(isPrimaryRecipeScaledScalar(fid) || isRefinementScalar(fid) || isV5RefinementScalar(fid) ||
              isHslField(fid) || fid == "detail.sharpening")) {
            continue;
        }
        if (parsed.values.contains(fid) && parsed.values.at(fid).is_number()) {
            const double val = parsed.values.at(fid).get<double>();
            if (fullRecipe) {
                state[fid] = val;
            } else {
                const double eff = sourceEffectiveScalar(val, fid, parsed.source.recipe);
                state[fid] = assignEffectiveScalar(eff, fid, targetScale, targetRecipeSettingsVer);
            }
        } else if (contextChanged) {
            auto it = beforeEff.find(fid);
            if (it != beforeEff.end()) {
                state[fid] = assignEffectiveScalar(it->second, fid, targetScale, targetRecipeSettingsVer);
            }
        }
    }

    // Exposure mode
    if (parsed.values.contains("light.exposure_mode")) {
        if (parsed.source.isRaw || !targetIsRaw) {
            const std::string mode = parsed.values.at("light.exposure_mode").get<std::string>();
            state["light.exposure_mode"] = targetIsRaw ? mode : std::string("sensor");
        }
    }

    // White balance
    {
        std::set<std::string> wbSelected;
        for (const char* k : {"color.white_balance.mode", "color.white_balance.temperature_kelvin", "color.white_balance.tint"}) {
            if (parsed.values.contains(k)) wbSelected.insert(k);
        }
        if (!parsed.source.isRaw && targetIsRaw && (!parsed.source.recipe.has_value() || wbSelected.count("color.white_balance.tint") == 0)) {
            wbSelected.clear();
        }
        if (!wbSelected.empty()) {
            if (!targetIsRaw && parsed.source.isRaw) {
                const std::string mode = parsed.values.value("color.white_balance.mode", "");
                const bool okMode = mode.empty() || mode == "camera";
                const bool okTemp = !parsed.values.contains("color.white_balance.temperature_kelvin") ||
                                    parsed.values.at("color.white_balance.temperature_kelvin").is_null();
                const Json& tintV = parsed.values.contains("color.white_balance.tint") ? parsed.values.at("color.white_balance.tint") : Json(nullptr);
                const std::optional<double> recipeTint = parsed.source.recipe
                    ? masterRecipeTintDelta(parsed.source.recipe->id, parsed.source.recipe->settingsVersion)
                    : std::nullopt;
                const bool defaultRecipeTint = fullRecipe && recipeTint.has_value() &&
                    tintV.is_number() && std::abs(tintV.get<double>() - *recipeTint) <= 1e-12;
                const bool okTint = tintV.is_null() || defaultRecipeTint ||
                    (parsed.source.recipe.has_value() && tintV.is_number() && tintV.get<double>() == 0.0);
                if (!okMode || !okTemp || !okTint) {
                    throw TransferError(TransferErrorReason::Incompatible, "color.white_balance");
                }
                if (fullRecipe) {
                    state["color.white_balance.mode"] = "none";
                    state["color.white_balance.temperature_kelvin"] = nullptr;
                    state["color.white_balance.tint"] = tintV.is_number() ? tintV : Json(0.0);
                }
            } else if (!targetIsRaw && !parsed.source.isRaw) {
                if (parsed.values.contains("color.white_balance.mode")) {
                    const std::string mode = parsed.values.at("color.white_balance.mode").get<std::string>();
                    state["color.white_balance.mode"] = mode;
                    if (mode == "relative") {
                        if (parsed.values.contains("color.white_balance.temperature_kelvin")) {
                            state["color.white_balance.temperature_kelvin"] = parsed.values.at("color.white_balance.temperature_kelvin");
                        }
                        if (parsed.values.contains("color.white_balance.tint")) {
                            state["color.white_balance.tint"] = parsed.values.at("color.white_balance.tint");
                        }
                    } else {
                        state["color.white_balance.temperature_kelvin"] = nullptr;
                        state["color.white_balance.tint"] = resultRecipe.has_value()
                            ? Json(0.0) : Json(nullptr);
                    }
                } else {
                    if (parsed.values.contains("color.white_balance.temperature_kelvin") &&
                        parsed.values.at("color.white_balance.temperature_kelvin").is_number()) {
                        state["color.white_balance.temperature_kelvin"] = parsed.values.at("color.white_balance.temperature_kelvin");
                        state["color.white_balance.mode"] = "relative";
                    }
                    if (parsed.values.contains("color.white_balance.tint") &&
                        parsed.values.at("color.white_balance.tint").is_number()) {
                        state["color.white_balance.tint"] = parsed.values.at("color.white_balance.tint");
                        state["color.white_balance.mode"] = "relative";
                    }
                }
            } else {
                // Target is RAW
                const std::string selectedMode = parsed.values.contains("color.white_balance.mode")
                    ? parsed.values.at("color.white_balance.mode").get<std::string>()
                    : state.value("color.white_balance.mode", std::string("camera"));
                const bool cameraMode = (selectedMode != "temperature");
                const bool hasTemp = parsed.values.contains("color.white_balance.temperature_kelvin");
                const bool hasTint = parsed.values.contains("color.white_balance.tint");
                const Json tempV = hasTemp ? parsed.values.at("color.white_balance.temperature_kelvin") : Json(nullptr);
                const Json tintV = hasTint ? parsed.values.at("color.white_balance.tint") : Json(nullptr);

                if (hasTemp && (cameraMode ? !tempV.is_null() : !tempV.is_number())) {
                    throw TransferError(TransferErrorReason::Incompatible, "select white balance mode with temperature");
                }
                if (hasTint && (cameraMode ? (tintV.is_number() && !parsed.source.recipe.has_value()) : !tintV.is_number())) {
                    throw TransferError(TransferErrorReason::Incompatible, "select white balance mode with tint");
                }
                if (cameraMode) {
                    const double offset = hasTint ? (tintV.is_number() ? tintV.get<double>() : 0.0) * (parsed.source.recipe ? parsed.source.recipe->strength : 1.0) : 0.0;
                    if (offset != 0.0 && !asShotTint.has_value()) {
                        throw TransferError(TransferErrorReason::Incompatible, "target camera white balance unavailable");
                    }
                    if (offset != 0.0) {
                        const double resolvedTint = *asShotTint + offset;
                        if (resolvedTint < -150.0 || resolvedTint > 150.0) {
                            throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
                        }
                        state["color.white_balance.mode"] = resultRecipe.has_value() ? "camera" : "temperature";
                        if (state["color.white_balance.mode"] == "temperature") {
                            state["color.white_balance.temperature_kelvin"] = asShotTemp.value_or(6500.0);
                            state["color.white_balance.tint"] = resolvedTint;
                        } else {
                            state["color.white_balance.temperature_kelvin"] = nullptr;
                            state["color.white_balance.tint"] = offset / std::max(1e-9, targetScale);
                        }
                    } else {
                        state["color.white_balance.mode"] = "camera";
                        state["color.white_balance.temperature_kelvin"] = nullptr;
                        state["color.white_balance.tint"] = (resultRecipe.has_value() && tintV.is_number())
                            ? Json(0.0) : Json(nullptr);
                    }
                } else {
                    const double t = hasTemp ? tempV.get<double>() : state.value("color.white_balance.temperature_kelvin", asShotTemp.value_or(6500.0));
                    double n = hasTint ? tintV.get<double>() : state.value("color.white_balance.tint", asShotTint.value_or(0.0));
                    if (hasTint && parsed.source.recipe.has_value()) {
                        if (!asShotTint.has_value()) {
                            throw TransferError(TransferErrorReason::Incompatible, "target camera white balance unavailable");
                        }
                        n = *asShotTint + n * parsed.source.recipe->strength;
                    }
                    if (n < -150.0 || n > 150.0) {
                        throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
                    }
                    state["color.white_balance.mode"] = "temperature";
                    state["color.white_balance.temperature_kelvin"] = t;
                    state["color.white_balance.tint"] = n;
                }
            }
        } else if (contextChanged && targetIsRaw &&
                   state.contains("color.white_balance.tint") &&
                   state.at("color.white_balance.tint").is_number()) {
            const double prevScale = targetRecipe ? targetRecipe->strength : 1.0;
            const double effTint = state.at("color.white_balance.tint").get<double>() * prevScale;
            const std::string curMode = state.value("color.white_balance.mode", std::string("camera"));
            if (curMode == "camera" && !resultRecipe.has_value()) {
                if (effTint == 0.0) {
                    state["color.white_balance.temperature_kelvin"] = nullptr;
                    state["color.white_balance.tint"] = nullptr;
                } else {
                    if (!asShotTemp.has_value() || !asShotTint.has_value()) {
                        throw TransferError(TransferErrorReason::Incompatible, "target camera white balance unavailable");
                    }
                    const double resolvedTint = *asShotTint + effTint;
                    if (resolvedTint < -150.0 || resolvedTint > 150.0) {
                        throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
                    }
                    state["color.white_balance.mode"] = "temperature";
                    state["color.white_balance.temperature_kelvin"] = *asShotTemp;
                    state["color.white_balance.tint"] = resolvedTint;
                }
            } else if (targetScale == 0.0) {
                if (effTint != 0.0) {
                    throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
                }
                state["color.white_balance.tint"] = 0.0;
            } else {
                const double newTint = effTint / targetScale;
                if (newTint < -150.0 || newTint > 150.0) {
                    throw TransferError(TransferErrorReason::Unrepresentable, "color.white_balance.tint");
                }
                state["color.white_balance.tint"] = newTint;
            }
        }
    }

    // Refinement objects: light.curve, light.curve.parametric, color.grading.*
    {
        static const std::array<const char*, 6> kRefFields = {
            "light.curve", "light.curve.parametric",
            "color.grading.shadows", "color.grading.midtones", "color.grading.highlights", "color.grading.global"
        };
        const double srcRefScale = parsed.source.recipe ? parsed.source.recipe->refinementScale() : 1.0;
        for (const char* fid : kRefFields) {
            const Json orig = state.at(fid);
            const Json expected = parsed.values.contains(fid)
                ? Refinement::scaleValue(fid, parsed.values.at(fid), srcRefScale)
                : Refinement::scaleValue(fid, orig, prevRefinementScale);
            const Json preferred = (fullRecipe && parsed.values.contains(fid)) ? parsed.values.at(fid) : orig;
            if (std::string(fid) == "light.curve") {
                state[fid] = Refinement::invertCurve(expected, targetRefinementScale, preferred);
            } else if (std::string(fid) == "light.curve.parametric") {
                state[fid] = Refinement::invertParametric(expected, targetRefinementScale, preferred);
            } else {
                try {
                    state[fid] = Refinement::invertGradingWheel(expected, targetRefinementScale, preferred);
                } catch (const TransferError& err) {
                    if (err.reason == TransferErrorReason::Unrepresentable) {
                        throw TransferError(TransferErrorReason::Unrepresentable, fid);
                    }
                    throw;
                }
            }
        }
        // v5 Refinement object: color.selective_color
        {
            const double srcV5Scale = parsed.source.recipe ? parsed.source.recipe->v5RefinementScale() : 1.0;
            const Json orig = state.at("color.selective_color");
            const Json expected = parsed.values.contains("color.selective_color")
                ? Refinement::scaleSelectiveColor(parsed.values.at("color.selective_color"), srcV5Scale)
                : Refinement::scaleSelectiveColor(orig, prevV5Scale);
            const Json preferred = (fullRecipe && parsed.values.contains("color.selective_color"))
                ? parsed.values.at("color.selective_color")
                : orig;
            state["color.selective_color"] = Refinement::invertSelectiveColor(expected, targetV5Scale, preferred);
        }
    }

    // Direct non-scaled fields (effects, point_color, bw, sharpen_v2, optics/grain config, grading_blending/balance, curve_luminosity, geometry except lens)
    for (const auto& [k, v] : parsed.values.items()) {
        if (k == "looks.reference" || k == "looks.strength" ||
            k == "light.exposure_mode" ||
            k.rfind("color.white_balance.", 0) == 0 ||
            isPrimaryRecipeScaledScalar(k) || isRefinementScalar(k) || isV5RefinementScalar(k) || isHslField(k) || k == "detail.sharpening" ||
            k == "light.curve" || k == "light.curve.parametric" ||
            k == "color.selective_color" ||
            k == "color.grading.shadows" || k == "color.grading.midtones" ||
            k == "color.grading.highlights" || k == "color.grading.global" ||
            k == "detail.denoise.raw_level" || k == "detail.denoise.post_rgb" ||
            k == "detail.denoise.chroma_mode" || k == "detail.denoise.wavelet" ||
            isLensField(k)) {
            continue;
        }
        state[k] = v;
    }

    // Denoise + Q3 notices
    if (parsed.values.contains("detail.denoise.raw_level")) {
        const int raw = static_cast<int>(parsed.values.at("detail.denoise.raw_level").get<int64_t>());
        if (!caps.supportsRawDenoise) {
            if (raw != 0) addNotice(TransferNotice::IgnoredRawDenoise);
            state["detail.denoise.raw_level"] = 0;
        } else if (parsed.source.isRaw || !targetIsRaw) {
            if (raw != 0 && (aiDenoiseEnabled || !targetIsRaw)) {
                addNotice(TransferNotice::IgnoredRawDenoise);
            } else if (!aiDenoiseEnabled) {
                state["detail.denoise.raw_level"] = raw;
            }
        }
    }
    if (parsed.values.contains("detail.denoise.post_rgb")) {
        const double postRgb = parsed.values.at("detail.denoise.post_rgb").get<double>();
        if (postRgb != 0.0) {
            addNotice(TransferNotice::IgnoredPostRgbDenoise);
        }
        state["detail.denoise.post_rgb"] = 0.0;
    }
    if (parsed.values.contains("detail.denoise.chroma_mode")) {
        int chroma = 0;
        if (!parsed.values.at("detail.denoise.chroma_mode").is_null()) {
            chroma = static_cast<int>(parsed.values.at("detail.denoise.chroma_mode").get<int64_t>());
        }
        if (caps.supportsAiDenoise && aiDenoiseEnabled) {
            if (chroma != 0) addNotice(TransferNotice::IgnoredTargetDenoise);
        } else {
            state["detail.denoise.chroma_mode"] = chroma;
        }
    }
    if (parsed.values.contains("detail.denoise.wavelet")) {
        const Json& w = parsed.values.at("detail.denoise.wavelet");
        const Json normalized = w.is_null()
            ? Json{{"enabled", false}, {"luma", 0.0}, {"chroma", 46.0}, {"coarse", 50.0}, {"preset", "detail"}}
            : w;
        if (caps.supportsAiDenoise && aiDenoiseEnabled) {
            if (!isDefaultWavelet(normalized)) addNotice(TransferNotice::IgnoredTargetDenoise);
        } else {
            state["detail.denoise.wavelet"] = normalized;
        }
    }

    // Geometry crop check
    if (!isValidGeometryCrop(state)) {
        throw TransferError(TransferErrorReason::Unrepresentable, "geometry.crop");
    }

    // Lens fields
    {
        bool hasLens = false;
        for (const char* lk : {"geometry.lens.distortion", "geometry.lens.tca", "geometry.lens.vignetting",
                               "geometry.lens.auto_crop", "geometry.lens.profile_id"}) {
            if (parsed.values.contains(lk)) { hasLens = true; break; }
        }
        if (hasLens) {
            const bool isNeutralLens =
                parsed.values.value("geometry.lens.distortion", false) == false &&
                parsed.values.value("geometry.lens.tca", false) == false &&
                parsed.values.value("geometry.lens.vignetting", false) == false &&
                parsed.values.value("geometry.lens.auto_crop", true) == true &&
                (!parsed.values.contains("geometry.lens.profile_id") || parsed.values.at("geometry.lens.profile_id").is_null());

            if (caps.rejectsNonNeutralLensOnRaster && !targetIsRaw && !isNeutralLens) {
                throw TransferError(TransferErrorReason::Incompatible, "geometry.lens");
            }
            if (parsed.source.isRaw || !targetIsRaw || !isNeutralLens) {
                for (const char* lk : {"geometry.lens.distortion", "geometry.lens.tca", "geometry.lens.vignetting",
                                       "geometry.lens.auto_crop", "geometry.lens.profile_id"}) {
                    if (parsed.values.contains(lk)) {
                        state[lk] = parsed.values.at(lk);
                    }
                }
                const bool anyEnabled =
                    state.value("geometry.lens.distortion", false) ||
                    state.value("geometry.lens.tca", false) ||
                    state.value("geometry.lens.vignetting", false);
                if (anyEnabled &&
                    state.value("geometry.lens.profile_id", Json(nullptr)) == "__rawlab_manual_selection_required__") {
                    throw TransferError(TransferErrorReason::Unrepresentable, "geometry.lens.profile_id");
                }
                if (anyEnabled && !lensValid) {
                    throw TransferError(TransferErrorReason::Incompatible, "target lens calibration unavailable");
                }
            }
        }
    }

    const bool changed = !jsonNumbersEqual(state, initialState);
    bool masksChanged = false;
    bool healChanged = false;
    Json initialLocalMasks = {{"layers", Json::array()}};
    Json initialSpotHeal = {{"items", Json::array()}};
    if (targetDoc.contains("seed_payload") && !targetDoc.at("seed_payload").is_null()) {
        const TransferPayload seed = TransferPayload::parseAndValidate(targetDoc.at("seed_payload"));
        if (seed.localMasks.has_value()) initialLocalMasks = *seed.localMasks;
        if (seed.spotHeal.has_value()) initialSpotHeal = *seed.spotHeal;
    }
    if (targetDoc.contains("local_masks") && !targetDoc.at("local_masks").is_null()) {
        initialLocalMasks = validateAndCanonicalizeV22Section(targetDoc.at("local_masks"), true);
    }
    if (targetDoc.contains("spot_heal") && !targetDoc.at("spot_heal").is_null()) {
        initialSpotHeal = validateAndCanonicalizeV22Section(targetDoc.at("spot_heal"), false);
    }
    if (parsed.localMasks.has_value()) {
        masksChanged = !jsonNumbersEqual(*parsed.localMasks, initialLocalMasks);
    }
    if (parsed.spotHeal.has_value()) {
        healChanged = !jsonNumbersEqual(*parsed.spotHeal, initialSpotHeal);
    }
    const bool anyChanged = changed || masksChanged || healChanged;
    Json resultValues = Json::object();
    for (const auto& [k, _] : parsed.values.items()) {
        if (state.contains(k)) resultValues[k] = state.at(k);
    }
    Json effective = Json::object();
    const auto afterEff = computeEffective(state, resultRecipe);
    for (const auto& [k, _] : parsed.values.items()) {
        auto it = afterEff.find(k);
        if (it != afterEff.end()) effective[k] = it->second;
    }

    Json out = {
        {"status", anyChanged ? "applied" : "unchanged"},
        {"values", std::move(resultValues)},
        {"state", std::move(state)},
        {"effective", std::move(effective)},
        {"notices", std::move(notices)},
    };
    if (parsed.localMasks.has_value()) {
        out["local_masks"] = *parsed.localMasks;
    }
    if (parsed.spotHeal.has_value()) {
        out["spot_heal"] = *parsed.spotHeal;
    }
    return out;
}

Json captureTransferJson(const Json& requestDoc) {
    if (!requestDoc.is_object()) {
        throw TransferError(TransferErrorReason::InvalidPayload, "capture request must be an object");
    }
    const bool isHdr = requestDoc.value("is_hdr", false);
    if (isHdr && requestDoc.value("scope", std::string("all")) == "batch") {
        return captureHdrBatchPayloadJson(requestDoc);
    }
    const bool isRaw = requestDoc.value("is_raw", true);
    const std::string identifier = requestDoc.value("identifier", std::string("capture"));
    const int procVer = requestDoc.value("processing_version", 3);
    const std::string scope = requestDoc.value("scope", std::string("all"));
    const Json values = requestDoc.value("values", Json::object());
    const Json neutral = isHdr
        ? defaultHdrNeutralValues(requestDoc.value("hdr_processing_version", 10), requestDoc.value("camera_raw", false))
        : defaultSdrNeutralValues(isRaw);

    Json selected = Json::object();
    if (scope == "all") {
        for (const auto& f : adjustment_field_spec::kTransferFields) {
            if (!isHdr && f.hdrOnly) continue;
            if (isHdr && !neutral.contains(f.id)) continue;
            selected[f.id] = values.contains(f.id) ? values.at(f.id) : neutral.at(f.id);
        }
    } else if (scope == "modified") {
        for (const auto& f : adjustment_field_spec::kTransferFields) {
            const std::string fid = f.id;
            if (!isHdr && f.hdrOnly) continue;
            if (!isHdr && fieldGroup(fid) == "geometry") continue;
            if (isHdr && (isHdrGeometryField(fid) || !neutral.contains(fid))) continue;
            const Json cur = values.contains(fid) ? values.at(fid) : neutral.at(fid);
            if (!jsonNumbersEqual(cur, neutral.at(fid))) {
                selected[fid] = cur;
            }
        }
    } else if (scope == "custom") {
        if (!requestDoc.contains("fields") || !requestDoc.at("fields").is_array()) {
            throw TransferError(TransferErrorReason::InvalidPayload, "custom scope requires fields array");
        }
        for (const auto& item : requestDoc.at("fields")) {
            const std::string fid = item.get<std::string>();
            if (values.contains(fid)) selected[fid] = values.at(fid);
            else if (neutral.contains(fid)) selected[fid] = neutral.at(fid);
            else throw TransferError(TransferErrorReason::InvalidPayload, "Unknown field: " + fid);
        }
    } else {
        throw TransferError(TransferErrorReason::InvalidPayload, "Unknown scope: " + scope);
    }

    TransferPayload out;
    out.payloadVersion = isHdr ? 2 : 1;
    out.scopeVersion = isHdr ? 2 : 1;
    out.source.identifier = identifier;
    out.source.isRaw = isHdr ? false : isRaw;
    out.source.processingVersion = procVer;
    if (isHdr) out.source.hdrProcessingVersion = requestDoc.value("hdr_processing_version", 10);
    if (requestDoc.contains("recipe") && !requestDoc.at("recipe").is_null()) {
        const auto& rc = requestDoc.at("recipe");
        out.source.recipe = RecipeContext{
            rc.at("id").get<std::string>(),
            rc.at("strength").get<double>(),
            static_cast<int>(rc.at("settings_version").get<int64_t>())
        };
    }
    out.values = std::move(selected);
    auto readOptBool = [&](const char* k) -> bool {
        if (!requestDoc.contains(k) || requestDoc.at(k).is_null()) return false;
        if (!requestDoc.at(k).is_boolean()) {
            throw TransferError(TransferErrorReason::InvalidPayload, std::string(k) + " must be a boolean");
        }
        return requestDoc.at(k).get<bool>();
    };
    const bool includeMasks = readOptBool("include_masks");
    const bool includeHeal = readOptBool("include_heal");
    if (isHdr && (includeMasks || includeHeal)) {
        throw TransferError(TransferErrorReason::Incompatible, includeMasks ? "local_masks" : "spot_heal");
    }
    if (!isHdr && includeMasks) {
        const Json rawMasks = (requestDoc.contains("local_masks") && !requestDoc.at("local_masks").is_null())
            ? requestDoc.at("local_masks")
            : Json{{"layers", Json::array()}};
        Json canonMasks = validateAndCanonicalizeV22Section(rawMasks, true);
        if (scope != "modified" || !canonMasks.at("layers").empty()) {
            out.localMasks = std::move(canonMasks);
        }
    }
    if (!isHdr && includeHeal) {
        const Json rawHeal = (requestDoc.contains("spot_heal") && !requestDoc.at("spot_heal").is_null())
            ? requestDoc.at("spot_heal")
            : Json{{"items", Json::array()}};
        Json canonHeal = validateAndCanonicalizeV22Section(rawHeal, false);
        if (scope != "modified" || !canonHeal.at("items").empty()) {
            out.spotHeal = std::move(canonHeal);
        }
    }
    out.validate();
    return out.toJson();
}

// ============================================================================
// Summary & Formatting
// ============================================================================

std::string formatHalfUp(double value, int minimumFractionDigits, int maximumFractionDigits, bool signedOutput) {
    if (!std::isfinite(value)) return "0";
    const int minFrac = std::max(0, minimumFractionDigits);
    const int maxFrac = std::max(minFrac, std::min(6, maximumFractionDigits));
    const double threshold = minFrac > 0 ? std::pow(10.0, -minFrac - 1) : 1e-7;
    double normalized = std::abs(value) < threshold ? 0.0 : value;

    const double scale = std::pow(10.0, maxFrac);
    const bool neg = normalized < 0.0;
    const double absScaled = std::abs(normalized) * scale;
    // IEEE-754 decimal half-up rounding
    const double roundedInt = std::floor(absScaled + 0.5 + 1e-12);
    if (roundedInt == 0.0) {
        normalized = 0.0;
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(maxFrac) << (roundedInt / scale);
    std::string digits = oss.str();

    if (maxFrac > minFrac) {
        auto dot = digits.find('.');
        if (dot != std::string::npos) {
            size_t keep = digits.size();
            while (keep > dot + 1 + static_cast<size_t>(minFrac) && digits[keep - 1] == '0') {
                --keep;
            }
            if (keep == dot + 1 && minFrac == 0) {
                keep = dot;
            }
            digits.resize(keep);
        }
    }
    if (roundedInt == 0.0) return digits;
    if (neg) return "-" + digits;
    if (signedOutput) return "+" + digits;
    return digits;
}

std::string fieldGroup(const std::string& fieldId) {
    if (fieldId.rfind("looks.", 0) == 0 || fieldId == "hdr.look") return "looks";
    if (fieldId.rfind("light.", 0) == 0 || fieldId.rfind("tone.", 0) == 0 ||
        fieldId == "hdr.peak_limit_ev" || fieldId == "hdr.sdr_exposure_ev") {
        return "light";
    }
    if (fieldId.rfind("color.", 0) == 0 ||
        fieldId == "hdr.relative_temperature" || fieldId == "hdr.relative_tint" ||
        fieldId == "hdr.sdr_contrast" || fieldId == "hdr.sdr_saturation") {
        return "color";
    }
    if (fieldId.rfind("effects.", 0) == 0) return "effects";
    if (fieldId.rfind("detail.", 0) == 0 || fieldId == "hdr.camera_development") return "detail";
    if (fieldId.rfind("geometry.", 0) == 0) return "geometry";
    return "other";
}

bool isHdrOnlyField(const std::string& fieldId) {
    for (const auto& f : adjustment_field_spec::kTransferFields) {
        if (fieldId == f.id) return f.hdrOnly;
    }
    return false;
}

bool isHdrRelativeField(const std::string& fieldId) {
    return fieldId == "hdr.relative_temperature" || fieldId == "hdr.relative_tint";
}

const std::vector<std::string>& allTransferFieldIds() {
    static const std::vector<std::string> ids = [] {
        std::vector<std::string> out;
        out.reserve(adjustment_field_spec::kTransferFieldCount);
        for (const auto& f : adjustment_field_spec::kTransferFields) out.emplace_back(f.id);
        return out;
    }();
    return ids;
}

Json summarizeTransferPayload(const TransferPayload& payload) {
    payload.validate();
    static constexpr std::array<const char*, 6> kGroupOrder = {
        "looks", "light", "color", "effects", "detail", "geometry"
    };

    auto formatField = [&](const std::string& fid, const Json& val) -> Json {
        std::string text;
        std::string unit;
        bool isSigned = false;
        if (fid == "looks.reference") {
            const std::string kind = val.at("kind").get<std::string>();
            text = kind == "neutral" ? "neutral" : kind + ":" + val.at("id").get<std::string>();
        } else if (fid == "hdr.look") {
            if (val.is_null()) text = "neutral";
            else text = val.at("name").get<std::string>() + " · " + formatHalfUp(val.at("strength").get<double>() * 100.0) + "%";
        } else if (fid == "looks.strength") {
            unit = "%";
            text = formatHalfUp(val.get<double>() * 100.0) + "%";
        } else if (fid == "light.exposure" || fid == "hdr.sdr_exposure_ev") {
            unit = "EV";
            isSigned = true;
            text = formatHalfUp(val.get<double>(), 2, 2, true) + " EV";
        } else if (fid == "hdr.peak_limit_ev") {
            unit = "EV";
            isSigned = true;
            text = val.get<double>() == 0.0 ? "unlimited" : (formatHalfUp(val.get<double>(), 0, 2, true) + " EV");
        } else if (fid == "light.contrast" || fid == "color.saturation") {
            unit = "%";
            isSigned = true;
            text = formatHalfUp((val.get<double>() - 1.0) * 100.0, 0, 2, true) + "%";
        } else if (fid == "light.highlights") {
            unit = "%";
            isSigned = true;
            text = formatHalfUp(-val.get<double>() * 100.0, 0, 2, true) + "%";
        } else if (fid == "light.shadows" || fid == "light.s_curve") {
            unit = "%";
            isSigned = true;
            text = formatHalfUp(val.get<double>() * 100.0, 0, 2, true) + "%";
        } else if (fid == "tone.black_point" || fid == "tone.white_point" || fid == "color.vibrance" ||
                   fid == "effects.clarity" || fid == "effects.dehaze" || fid == "effects.texture" ||
                   fid == "hdr.sdr_contrast" || fid == "hdr.sdr_saturation") {
            unit = "%";
            isSigned = true;
            text = formatHalfUp(val.get<double>(), 0, 2, true) + "%";
        } else if (fid == "detail.sharpening") {
            unit = "%";
            text = formatHalfUp(val.get<double>() * 100.0) + "%";
        } else if (fid == "geometry.crop.x" || fid == "geometry.crop.y" ||
                   fid == "geometry.crop.width" || fid == "geometry.crop.height") {
            unit = "%";
            text = formatHalfUp(val.get<double>() * 100.0) + "%";
        } else if (fid == "geometry.quarter_turns") {
            unit = "deg";
            text = formatHalfUp(val.get<double>() * 90.0) + "°";
        } else if (fid == "geometry.straighten_degrees") {
            unit = "deg";
            isSigned = true;
            text = formatHalfUp(val.get<double>(), 0, 2, true) + "°";
        } else if (fid == "geometry.perspective.horizontal" || fid == "geometry.perspective.vertical") {
            isSigned = true;
            text = formatHalfUp(val.get<double>() * 100.0, 0, 2, true);
        } else if (fid == "color.white_balance.temperature_kelvin" || fid == "hdr.relative_temperature") {
            unit = "K";
            text = val.is_null() ? "" : (formatHalfUp(val.get<double>()) + " K");
        } else if (fid == "color.white_balance.tint" || fid == "hdr.relative_tint") {
            isSigned = true;
            text = val.is_null() ? "" : formatHalfUp(val.get<double>(), 0, 2, true);
        } else if (fid == "detail.sharpening.radius") {
            unit = "px";
            text = formatHalfUp(val.get<double>()) + " px";
        } else if (val.is_boolean()) {
            text = val.get<bool>() ? "on" : "off";
        } else if (val.is_string()) {
            text = val.get<std::string>();
        } else if (val.is_number()) {
            text = formatHalfUp(val.get<double>());
        } else if (val.is_null()) {
            text = "null";
        } else {
            text = store::dumpCompactJson(val);
        }
        return {
            {"field_id", fid},
            {"text", std::move(text)},
            {"unit", std::move(unit)},
            {"signed", isSigned},
        };
    };

    Json groups = Json::array();
    bool includesGeometry = false;
    for (const char* g : kGroupOrder) {
        Json items = Json::array();
        for (const auto& f : adjustment_field_spec::kTransferFields) {
            if (fieldGroup(f.id) == g && payload.values.contains(f.id)) {
                if (std::string(g) == "geometry") includesGeometry = true;
                items.push_back(formatField(f.id, payload.values.at(f.id)));
            }
        }
        if (!items.empty()) {
            groups.push_back({{"id", g}, {"fields", std::move(items)}});
        }
    }
    size_t extraCount = 0;
    if (payload.localMasks.has_value()) {
        ++extraCount;
        const size_t n = payload.localMasks->at("layers").size();
        const std::string text = (n == 0) ? "none" : (std::to_string(n) + (n == 1 ? " layer" : " layers"));
        groups.push_back({{"id", "local_masks"}, {"fields", Json::array({
            {{"field_id", "local_masks"}, {"text", text}, {"unit", ""}, {"signed", false}}
        })}});
    }
    if (payload.spotHeal.has_value()) {
        ++extraCount;
        const size_t n = payload.spotHeal->at("items").size();
        const std::string text = (n == 0) ? "none" : (std::to_string(n) + (n == 1 ? " spot" : " spots"));
        groups.push_back({{"id", "spot_heal"}, {"fields", Json::array({
            {{"field_id", "spot_heal"}, {"text", text}, {"unit", ""}, {"signed", false}}
        })}});
    }

    Json recipeNote = nullptr;
    if (payload.source.recipe.has_value()) {
        recipeNote = formatHalfUp(payload.source.recipe->strength * 100.0) + "%";
    }

    return {
        {"count", payload.values.size() + extraCount},
        {"includes_geometry", includesGeometry},
        {"recipe_strength_note", std::move(recipeNote)},
        {"groups", std::move(groups)},
    };
}

} // namespace sony2fuji::transfer
