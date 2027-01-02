#include "domain/recipe/adjustment_transfer_internal.h"
#include "domain/recipe/local_masks_recipe.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>

namespace sony2fuji::transfer::detail {
namespace {

const char* maskOpName(EditMaskBooleanOp op) {
    switch (op) {
        case EditMaskBooleanOp::Add: return "add";
        case EditMaskBooleanOp::Subtract: return "subtract";
        case EditMaskBooleanOp::Intersect: return "intersect";
    }
    throw std::invalid_argument("Invalid local mask boolean op");
}

Json localMaskComponentToJson(const EditMaskComponentConfig& c) {
    Json cj = Json::object();
    if (!c.id.empty()) cj["id"] = c.id;
    cj["kind"] = localMaskKindSpec(c.kind).name;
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
        case EditMaskComponentKind::Raster: cj["raster"] = rasterMaskToJson(c.raster); break;
    }
    return cj;
}

Json localMaskAdjustmentsToJson(const EditLocalMaskAdjustmentsConfig& a) {
    Json aj = Json::object();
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
    return aj;
}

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
            comps.push_back(localMaskComponentToJson(c));
        }
        lj["components"] = std::move(comps);
        lj["adjustments"] = localMaskAdjustmentsToJson(l.adjustments);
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
        throw TransferError(TransferErrorReason::InvalidPayload,
            std::string(key) + " must be an object");
    }
    if (hasNonFiniteNumberJson(section)) {
        throw TransferError(TransferErrorReason::InvalidPayload,
            std::string(key) + " contains non-finite number");
    }
    Json wrapper = {
        {"schema_version", kRasterMaskSchemaVersion},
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
        throw TransferError(TransferErrorReason::InvalidPayload,
            err.empty() ? std::string(key) : err);
    }
    return isLocalMasks ? canonicalLocalMasksToJson(parsed.localMasks)
                        : canonicalSpotHealToJson(parsed.spotHeal);
}

}

namespace sony2fuji {
namespace {

using Json = nlohmann::json;

constexpr const char* kHslNames[SONY2FUJI_HSL_CHANNELS] = {
    "red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"
};

Json buildRecipeCurveJson(const EditRecipe& recipe) {
    Json out = transfer::detail::curveShapeToTransferJson(recipe.toneCurve);
    const bool hasChannels = std::any_of(recipe.channelCurves.begin(), recipe.channelCurves.end(),
        [](const auto& c) { return c.mode == SONY2FUJI_CURVE_CUSTOM; });
    if (hasChannels) {
        out["channels"] = {
            {"red", transfer::detail::curveShapeToTransferJson(recipe.channelCurves[0])},
            {"green", transfer::detail::curveShapeToTransferJson(recipe.channelCurves[1])},
            {"blue", transfer::detail::curveShapeToTransferJson(recipe.channelCurves[2])},
        };
    }
    return out;
}

Json buildRecipeParametricJson(const EditRecipe& recipe) {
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
}

// 离开应用输出转移参数时，只保留照片文件名，去掉本机目录、用户名和盘符。
std::string exportSourceFileName(const std::string& identifier) {
    size_t end = identifier.size();
    while (end > 0 && (identifier[end - 1] == '/' || identifier[end - 1] == '\\')) --end;
    size_t start = end;
    while (start > 0 && identifier[start - 1] != '/' && identifier[start - 1] != '\\') --start;
    std::string name = identifier.substr(start, end - start);
    if (name.size() >= 2 && name[1] == ':') {
        const unsigned char c = static_cast<unsigned char>(name[0]);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) name.erase(0, 2);
    }
    return (name.empty() || name == "." || name == "..") ? std::string("photo") : name;
}

Json buildHdrRecipeTransferPayload(const EditRecipe& recipe) {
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
        {"light.curve", buildRecipeCurveJson(recipe)},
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
        {"light.curve.parametric", buildRecipeParametricJson(recipe)},
        {"color.grading.blending", recipe.colorGradingV2.blending},
        {"color.grading.balance", recipe.colorGradingV2.balance},
    };
    for (size_t i = 0; i < SONY2FUJI_HSL_CHANNELS; ++i) {
        candidates[std::string("color.hsl.hue.") + kHslNames[i]] = recipe.hsl.hue[i];
        candidates[std::string("color.hsl.saturation.") + kHslNames[i]] = recipe.hsl.saturation[i];
        candidates[std::string("color.hsl.lightness.") + kHslNames[i]] = recipe.hsl.lightness[i];
    }
    const bool v2Lum = hv >= 9;
    candidates["color.grading.shadows"] = transfer::detail::gradingWheelToTransferJson(
        recipe.colorGrading.shadows_hue, recipe.colorGrading.shadows_saturation,
        recipe.colorGradingV2.shadows_luminance, v2Lum);
    candidates["color.grading.midtones"] = transfer::detail::gradingWheelToTransferJson(
        recipe.colorGrading.midtones_hue, recipe.colorGrading.midtones_saturation,
        recipe.colorGradingV2.midtones_luminance, v2Lum);
    candidates["color.grading.highlights"] = transfer::detail::gradingWheelToTransferJson(
        recipe.colorGrading.highlights_hue, recipe.colorGrading.highlights_saturation,
        recipe.colorGradingV2.highlights_luminance, v2Lum);
    candidates["color.grading.global"] = transfer::detail::gradingWheelToTransferJson(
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
            {"identifier", exportSourceFileName(recipe.inputPath)},
            {"is_raw", false},
            {"processing_version", 3},
            {"hdr_processing_version", hv},
        }},
        {"values", std::move(values)},
    };
}

const char* waveletTransferPresetName(float luma, float chroma, float coarse) noexcept {
    if (luma == 0.0f && chroma == 46.0f && coarse == 50.0f) return "detail";
    if (luma == 10.0f && chroma == 72.0f && coarse == 100.0f) return "clean";
    return "custom";
}

Json buildSdrTransferValuesJson(const EditRecipe& recipe, bool isRaw) {
    const char* expMode = recipe.exposureMode == SONY2FUJI_EXPOSURE_SCENE ? "scene"
        : recipe.exposureMode == SONY2FUJI_EXPOSURE_SENSOR ? "sensor"
        : recipe.exposureMode == SONY2FUJI_EXPOSURE_PREVIEW_DISPLAY ? "preview_display" : "preview";
    Json lookRef = {{"kind", "neutral"}, {"id", nullptr}};
    if (!recipe.lookPath.empty()) {
        const auto fname = std::filesystem::u8path(recipe.lookPath).filename().u8string();
        if (!fname.empty() && fname != "." && fname != "..") {
            lookRef = {{"kind", "builtin"}, {"id", fname}};
        }
    }
    const char* waveletPreset = waveletTransferPresetName(
        recipe.wavelet.luma, recipe.wavelet.chroma, recipe.wavelet.coarse);
    Json values = {
        {"looks.reference", std::move(lookRef)},
        {"looks.strength", recipe.lookStrength},
        {"light.exposure", recipe.exposureEv},
        {"light.exposure_mode", isRaw ? expMode : "sensor"},
        {"light.contrast", recipe.contrast},
        {"light.highlights", recipe.highlights},
        {"light.shadows", recipe.shadows},
        {"light.s_curve", recipe.toneCurve.mode == SONY2FUJI_CURVE_CUSTOM ? 0.0 : static_cast<double>(recipe.sCurve)},
        {"light.curve", buildRecipeCurveJson(recipe)},
        {"tone.black_point", static_cast<double>(recipe.toneControls.black_point) * 100.0},
        {"tone.white_point", static_cast<double>(recipe.toneControls.white_point) * 100.0},
        {"color.vibrance", static_cast<double>(recipe.toneControls.vibrance) * 100.0},
        {"color.saturation", recipe.saturation},
        {"color.grading.shadows", transfer::detail::gradingWheelToTransferJson(
            recipe.colorGrading.shadows_hue, recipe.colorGrading.shadows_saturation,
            recipe.colorGradingV2.shadows_luminance, recipe.schemaVersion >= 17)},
        {"color.grading.midtones", transfer::detail::gradingWheelToTransferJson(
            recipe.colorGrading.midtones_hue, recipe.colorGrading.midtones_saturation,
            recipe.colorGradingV2.midtones_luminance, recipe.schemaVersion >= 17)},
        {"color.grading.highlights", transfer::detail::gradingWheelToTransferJson(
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
    return values;
}

void appendSdrV17TransferValues(Json& values, const EditRecipe& recipe) {
    if (recipe.schemaVersion < 17) return;
    values["light.curve.apply_to_luminosity"] = recipe.curveApplyToLuminosity;
    values["light.curve.parametric"] = buildRecipeParametricJson(recipe);
    values["color.grading.global"] = transfer::detail::gradingWheelToTransferJson(
        recipe.colorGradingV2.global_hue, recipe.colorGradingV2.global_saturation,
        recipe.colorGradingV2.global_luminance, true);
    values["color.grading.blending"] = recipe.colorGradingV2.blending;
    values["color.grading.balance"] = recipe.colorGradingV2.balance;
}

void appendSdrV20TransferValues(Json& values, const EditRecipe& recipe) {
    if (recipe.schemaVersion < 20) return;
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

void appendSdrV21TransferValues(Json& values, const EditRecipe& recipe) {
    if (recipe.schemaVersion < 21) return;
    values["looks.optical_diffusion"] = (recipe.analog.diffusionPresent && !recipe.analog.diffusionJson.empty())
        ? Json::parse(recipe.analog.diffusionJson)
        : Json(nullptr);
    values["looks.film_emulsion"] = (recipe.analog.filmPresent && !recipe.analog.filmJson.empty())
        ? Json::parse(recipe.analog.filmJson)
        : Json(nullptr);
}

}

nlohmann::json recipeToTransferPayload(const EditRecipe& recipe) {
    if (recipe.hdr) {
        return buildHdrRecipeTransferPayload(recipe);
    }

    const bool isRaw = !recipe.rasterInput;
    Json values = buildSdrTransferValuesJson(recipe, isRaw);
    appendSdrV17TransferValues(values, recipe);
    appendSdrV20TransferValues(values, recipe);
    appendSdrV21TransferValues(values, recipe);

    const int procVer = static_cast<int>(recipe.processingVersion);
    if (!validProcessingVersion(procVer)) {
        throw transfer::TransferError(transfer::TransferErrorReason::UnsupportedVersion,
            "Transfer payloads support processing versions 1-5");
    }
    Json payload = {
        {"payload_version", 1},
        {"scope_version", 1},
        {"source", {
            {"identifier", exportSourceFileName(recipe.inputPath)},
            {"is_raw", isRaw},
            {"processing_version", procVer},
        }},
        {"values", std::move(values)},
    };
    if (!recipe.localMasks.layers.empty()) {
        payload["local_masks"] = transfer::detail::canonicalLocalMasksToJson(recipe.localMasks);
    }
    if (!recipe.spotHeal.items.empty()) {
        payload["spot_heal"] = transfer::detail::canonicalSpotHealToJson(recipe.spotHeal);
    }
    return payload;
}

std::string recipeToTransferPayloadJson(const EditRecipe& recipe) {
    return store::dumpCompactJson(recipeToTransferPayload(recipe));
}

}

namespace sony2fuji::transfer {

Json captureHdrBatchPayloadJson(const Json& requestDoc) {
    const bool targetIsHdr = requestDoc.value("target_is_hdr", false);
    const int hdrVer = requestDoc.value("hdr_processing_version", 10);
    const int procVer = requestDoc.value("processing_version", 3);
    const std::string identifier = requestDoc.value("identifier", std::string("hdr-source"));
    const Json& values = requestDoc.at("values");
    const Json neutral = detail::defaultHdrNeutralValues(hdrVer, false);

    auto allowed = store::hdrSupportedFields(hdrVer);
    allowed.erase("hdr.camera_development");

    auto allDefault = [&](auto pred) {
        for (const auto& fid : allowed) {
            if (!pred(fid)) continue;
            const Json cur = values.contains(fid) ? values.at(fid) : neutral.at(fid);
            const Json def = neutral.at(fid);
            if (!detail::jsonNumbersEqual(cur, def)) return false;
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
        if (allDefault(detail::isHdrToneField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (detail::isHdrToneField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (allDefault(detail::isHdrColorField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (detail::isHdrColorField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (allDefault(detail::isHdrRenditionField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (detail::isHdrRenditionField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (allDefault(detail::isHdrEffectsField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (detail::isHdrEffectsField(*it)) it = allowed.erase(it);
                else ++it;
            }
        }
        if (allDefault(detail::isHdrDetailField)) {
            for (auto it = allowed.begin(); it != allowed.end();) {
                if (detail::isHdrDetailField(*it)) it = allowed.erase(it);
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
        ? detail::defaultHdrNeutralValues(requestDoc.value("hdr_processing_version", 10), requestDoc.value("camera_raw", false))
        : detail::defaultSdrNeutralValues(isRaw);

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
            if (isHdr && (detail::isHdrGeometryField(fid) || !neutral.contains(fid))) continue;
            const Json cur = values.contains(fid) ? values.at(fid) : neutral.at(fid);
            const bool samePreviewBaseline =
                !isHdr && isRaw && fid == "light.exposure_mode" &&
                cur.is_string() && neutral.at(fid).is_string() &&
                (cur.get<std::string>() == "preview" || cur.get<std::string>() == "preview_display") &&
                (neutral.at(fid).get<std::string>() == "preview" || neutral.at(fid).get<std::string>() == "preview_display");
            if (!samePreviewBaseline && !detail::jsonNumbersEqual(cur, neutral.at(fid))) {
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
        try {
            store::validateRecipeContext(requestDoc.at("recipe"));
            out.source.recipe = detail::parseRecipeContextFromJson(requestDoc.at("recipe"));
        } catch (const platform::StoreError& err) {
            throw TransferError(TransferErrorReason::InvalidPayload, err.what());
        }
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
        Json canonMasks = detail::validateAndCanonicalizeV22Section(rawMasks, true);
        if (scope != "modified" || !canonMasks.at("layers").empty()) {
            out.localMasks = std::move(canonMasks);
        }
    }
    if (!isHdr && includeHeal) {
        const Json rawHeal = (requestDoc.contains("spot_heal") && !requestDoc.at("spot_heal").is_null())
            ? requestDoc.at("spot_heal")
            : Json{{"items", Json::array()}};
        Json canonHeal = detail::validateAndCanonicalizeV22Section(rawHeal, false);
        if (scope != "modified" || !canonHeal.at("items").empty()) {
            out.spotHeal = std::move(canonHeal);
        }
    }
    out.validate();
    return out.toJson();
}

}
