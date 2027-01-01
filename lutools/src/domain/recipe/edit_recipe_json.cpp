#include "domain/recipe/edit_recipe_internal.h"
#include "domain/recipe/capture_sharpening_recipe.h"
#include "domain/recipe/local_masks_recipe.h"
#include "domain/recipe/master_recipe_overlay.h"

#include "nlohmann/json.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>
#include <vector>

namespace sony2fuji {
namespace {

using Json = nlohmann::json;
using recipe_detail::hdrStateCurveEndpoints;
using recipe_detail::isLowerHex64;
using recipe_detail::sdrCurveEndpoints;

void fields(const Json& object, const std::string& path,
            std::initializer_list<const char*> allowed) {
    if (!object.is_object()) throw std::invalid_argument(path + " must be an object");
    for (const auto& item : object.items()) {
        bool known = false;
        for (const char* key : allowed) known |= item.key() == key;
        if (!known) throw std::invalid_argument(path + "." + item.key() + " is unsupported");
    }
}

const Json& required(const Json& object, const char* key, const std::string& path) {
    if (!object.contains(key)) throw std::invalid_argument(path + "." + key + " is required");
    return object.at(key);
}

std::string text(const Json& value, const std::string& path) {
    if (!value.is_string()) throw std::invalid_argument(path + " must be a string");
    auto result = value.get<std::string>();
    if (result.empty() || result.find('\0') != std::string::npos)
        throw std::invalid_argument(path + " must be nonempty and contain no NUL");
    return result;
}

std::string optionalText(const Json& value, const std::string& path, bool allowEmpty) {
    if (value.is_null()) return {};
    if (!value.is_string()) throw std::invalid_argument(path + " must be a string");
    auto result = value.get<std::string>();
    if (result.find('\0') != std::string::npos)
        throw std::invalid_argument(path + " must contain no NUL");
    if (!allowEmpty && result.empty())
        throw std::invalid_argument(path + " must be nonempty and contain no NUL");
    return result;
}

float number(const Json& object, const char* key, float fallback, double minimum,
             double maximum, const std::string& path) {
    if (!object.contains(key)) return fallback;
    const auto& value = object.at(key);
    if (!value.is_number()) throw std::invalid_argument(path + "." + key + " must be a number");
    const double result = value.get<double>();
    if (!std::isfinite(result) || result < minimum || result > maximum)
        throw std::invalid_argument(path + "." + key + " is out of range");
    return static_cast<float>(result);
}

uint32_t integer(const Json& value, uint32_t minimum, uint32_t maximum, const std::string& path) {
    if (!value.is_number_integer()) throw std::invalid_argument(path + " must be an integer");
    const double result = value.get<double>();
    if (result < minimum || result > maximum) throw std::invalid_argument(path + " is out of range");
    return static_cast<uint32_t>(result);
}

int32_t boolean(const Json& object, const char* key, const std::string& path) {
    if (!object.contains(key)) return 0;
    if (!object.at(key).is_boolean()) throw std::invalid_argument(path + "." + key + " must be a boolean");
    return object.at(key).get<bool>() ? 1 : 0;
}

void hslAxis(const Json& object, const char* key, std::array<float, 8>& destination) {
    if (!object.contains(key)) return;
    const auto& values = object.at(key);
    const auto path = std::string("edits.hsl.") + key;
    if (!values.is_array() || values.size() != 8)
        throw std::invalid_argument(path + " must contain eight numbers");
    for (size_t i = 0; i < values.size(); ++i) {
        const auto& value = values[i];
        if (!value.is_number() || !std::isfinite(value.get<double>()) ||
            value.get<double>() < -100 || value.get<double>() > 100)
            throw std::invalid_argument(path + "[" + std::to_string(i) + "] is out of range");
        destination[i] = value.get<float>();
    }
}

constexpr std::array<const char*, kSelectiveColorBandCount> kSelectiveColorBandNames = {
    "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
};

constexpr std::array<const char*, kBwMixerChannelCount> kBwMixerChannelNames = {
    "red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"
};

void readCalibration(const Json& cal, CameraCalibrationOptions& out) {
    const std::string path = "edits.color.calibration";
    fields(cal, path, {
        "shadow_tint", "red_hue", "red_saturation",
        "green_hue", "green_saturation", "blue_hue", "blue_saturation"
    });
    out.shadowTint = number(cal, "shadow_tint", 0.0f, -100.0, 100.0, path);
    out.redHue = number(cal, "red_hue", 0.0f, -100.0, 100.0, path);
    out.redSaturation = number(cal, "red_saturation", 0.0f, -100.0, 100.0, path);
    out.greenHue = number(cal, "green_hue", 0.0f, -100.0, 100.0, path);
    out.greenSaturation = number(cal, "green_saturation", 0.0f, -100.0, 100.0, path);
    out.blueHue = number(cal, "blue_hue", 0.0f, -100.0, 100.0, path);
    out.blueSaturation = number(cal, "blue_saturation", 0.0f, -100.0, 100.0, path);
}

void readPointColor(const Json& pc, PointColorOptions& out) {
    const std::string path = "edits.color.point_color";
    fields(pc, path, {"swatches"});
    const auto& arr = required(pc, "swatches", path);
    if (!arr.is_array() || arr.size() > kPointColorMaxSwatches) {
        throw std::invalid_argument(path + ".swatches must be an array of at most 8 items");
    }
    out = PointColorOptions{};
    out.swatchCount = static_cast<uint32_t>(arr.size());
    for (size_t i = 0; i < arr.size(); ++i) {
        const auto spath = path + ".swatches[" + std::to_string(i) + "]";
        const auto& s = arr[i];
        fields(s, spath, {
            "src_hue", "src_saturation", "src_luminance",
            "hue_shift", "saturation_shift", "luminance_shift", "variance",
            "range", "hue_range", "sat_range", "lum_range", "enabled"
        });
        required(s, "src_hue", spath);
        required(s, "src_saturation", spath);
        required(s, "src_luminance", spath);
        auto& dst = out.swatches[i];
        dst.srcHue = number(s, "src_hue", 0.0f, 0.0, 360.0, spath);
        if (s.at("src_hue").get<double>() >= 360.0) {
            throw std::invalid_argument(spath + ".src_hue is out of range");
        }
        if (dst.srcHue == 360.0f) dst.srcHue = 0.0f;
        dst.srcSaturation = number(s, "src_saturation", 0.0f, 0.0, 1.0, spath);
        dst.srcLuminance = number(s, "src_luminance", 0.0f, 0.0, 1.0, spath);
        dst.hueShift = number(s, "hue_shift", 0.0f, -100.0, 100.0, spath);
        dst.saturationShift = number(s, "saturation_shift", 0.0f, -100.0, 100.0, spath);
        dst.luminanceShift = number(s, "luminance_shift", 0.0f, -100.0, 100.0, spath);
        dst.variance = number(s, "variance", 0.0f, -100.0, 100.0, spath);
        dst.range = number(s, "range", 50.0f, 0.0, 100.0, spath);
        dst.hueRange = number(s, "hue_range", 50.0f, 0.0, 100.0, spath);
        dst.satRange = number(s, "sat_range", 50.0f, 0.0, 100.0, spath);
        dst.lumRange = number(s, "lum_range", 50.0f, 0.0, 100.0, spath);
        dst.enabled = !s.contains("enabled") || boolean(s, "enabled", spath) != 0;
    }
}

void readSelectiveColor(const Json& sc, SelectiveColorOptions& out) {
    const std::string path = "edits.color.selective_color";
    fields(sc, path, {"method", "bands"});
    out = SelectiveColorOptions{};
    if (sc.contains("method")) {
        const auto m = text(sc.at("method"), path + ".method");
        if (m == "relative") out.method = SelectiveColorMethod::Relative;
        else if (m == "absolute") out.method = SelectiveColorMethod::Absolute;
        else throw std::invalid_argument(path + ".method must be relative or absolute");
    }
    if (sc.contains("bands")) {
        const auto& bands = sc.at("bands");
        fields(bands, path + ".bands", {
            "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks"
        });
        for (size_t i = 0; i < kSelectiveColorBandCount; ++i) {
            const char* name = kSelectiveColorBandNames[i];
            if (!bands.contains(name)) continue;
            const auto bpath = path + ".bands." + name;
            const auto& b = bands.at(name);
            fields(b, bpath, {"cyan", "magenta", "yellow", "black"});
            out.bands[i].cyan = number(b, "cyan", 0.0f, -100.0, 100.0, bpath);
            out.bands[i].magenta = number(b, "magenta", 0.0f, -100.0, 100.0, bpath);
            out.bands[i].yellow = number(b, "yellow", 0.0f, -100.0, 100.0, bpath);
            out.bands[i].black = number(b, "black", 0.0f, -100.0, 100.0, bpath);
        }
    }
}

void readBwMixer(const Json& bw, BwMixerOptions& out) {
    const std::string path = "edits.color.bw";
    fields(bw, path, {"enabled", "mixer"});
    out = BwMixerOptions{};
    out.enabled = boolean(bw, "enabled", path) != 0;
    if (bw.contains("mixer")) {
        const auto& mixer = bw.at("mixer");
        fields(mixer, path + ".mixer", {
            "red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"
        });
        for (size_t i = 0; i < kBwMixerChannelCount; ++i) {
            out.weights[i] = number(mixer, kBwMixerChannelNames[i], 0.0f, -100.0, 100.0, path + ".mixer");
        }
    }
}

void readToneCurve(const Json& curve, ToneCurveConfig& config, ToneCurveEndpoints endpoints,
                   const std::string& path = "edits.tone.curve") {
    fields(curve, path, {"mode", "points"});
    const auto mode = text(required(curve, "mode", path), path + ".mode");
    if (mode == "legacy") config.mode = ToneCurveMode::Legacy;
    else if (mode == "custom") config.mode = ToneCurveMode::Custom;
    else throw std::invalid_argument(path + ".mode is unsupported");
    const auto& points = required(curve, "points", path);
    if (!points.is_array() || points.size() > kToneCurveMaxPoints)
        throw std::invalid_argument(path + ".points must be an array of at most 33 points");
    config.count = static_cast<uint32_t>(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        const auto& point = points[i];
        if (!point.is_array() || point.size() != 2 || !point[0].is_number() || !point[1].is_number())
            throw std::invalid_argument(path + ".points must contain [x,y] pairs");
        config.points[i] = {point[0].get<double>(), point[1].get<double>()};
    }
    if (!validToneCurve(config, endpoints))
        throw std::invalid_argument(path + ".points are invalid for the selected mode");
}

void readParametricCurve(const Json& param, ToneCurveParametricConfig& out) {
    const std::string path = "edits.tone.curve.parametric";
    fields(param, path, {"highlights", "lights", "darks", "shadows", "split_shadow", "split_midtone", "split_highlight"});
    out.highlights = number(param, "highlights", 0.0f, -100.0, 100.0, path);
    out.lights = number(param, "lights", 0.0f, -100.0, 100.0, path);
    out.darks = number(param, "darks", 0.0f, -100.0, 100.0, path);
    out.shadows = number(param, "shadows", 0.0f, -100.0, 100.0, path);
    out.splitShadow = number(param, "split_shadow", 0.25f, 0.05, 0.45, path);
    out.splitMidtone = number(param, "split_midtone", 0.50f, 0.25, 0.75, path);
    out.splitHighlight = number(param, "split_highlight", 0.75f, 0.55, 0.95, path);
    if (!out.valid()) {
        throw std::invalid_argument(path + " split points must be strictly increasing with minimum gap 0.02");
    }
}

void readGeometry(const Json& geometry, CanonicalEditState& parsed, bool allowPerspective) {
    const std::string geoPath = "edits.geometry";
    if (allowPerspective)
        fields(geometry, geoPath, {"crop", "quarter_turns", "flip_horizontal", "flip_vertical", "straighten_degrees", "perspective"});
    else
        fields(geometry, geoPath, {"crop", "quarter_turns", "flip_horizontal", "flip_vertical", "straighten_degrees"});
    auto& g = parsed.geometry;
    if (geometry.contains("quarter_turns"))
        g.quarter_turns = static_cast<int32_t>(integer(geometry.at("quarter_turns"), 0, 3, geoPath + ".quarter_turns"));
    g.flip_horizontal = boolean(geometry, "flip_horizontal", geoPath) != 0;
    g.flip_vertical = boolean(geometry, "flip_vertical", geoPath) != 0;
    g.straighten_degrees = number(geometry, "straighten_degrees", 0, -45, 45, geoPath);
    if (geometry.contains("perspective")) {
        const auto& perspective = geometry.at("perspective");
        const auto perspectivePath = geoPath + ".perspective";
        fields(perspective, perspectivePath, {"horizontal", "vertical"});
        g.perspective_horizontal = number(perspective, "horizontal", 0, -1, 1, perspectivePath);
        g.perspective_vertical = number(perspective, "vertical", 0, -1, 1, perspectivePath);
    }
    if (geometry.contains("crop")) {
        const auto& crop = geometry.at("crop");
        const std::string cropPath = geoPath + ".crop";
        fields(crop, cropPath, {"x", "y", "width", "height"});
        g.crop_x = number(crop, "x", 0, 0, 1, cropPath);
        g.crop_y = number(crop, "y", 0, 0, 1, cropPath);
        g.crop_width = number(crop, "width", 1, std::numeric_limits<float>::min(), 1, cropPath);
        g.crop_height = number(crop, "height", 1, std::numeric_limits<float>::min(), 1, cropPath);
        if (double(g.crop_x) + g.crop_width > 1 + 1e-6 ||
            double(g.crop_y) + g.crop_height > 1 + 1e-6 ||
            g.crop_x >= 1 || g.crop_y >= 1)
            throw std::invalid_argument(cropPath + " must fit inside the normalized canvas");
        g.crop_width = std::min(g.crop_width, 1 - g.crop_x);
        g.crop_height = std::min(g.crop_height, 1 - g.crop_y);
    }
}

void readColorGrading(const Json& grading, CanonicalEditState& parsed, bool allowV12) {
    if (allowV12)
        fields(grading, "edits.color_grading", {"shadows", "midtones", "highlights", "global", "blending", "balance"});
    else
        fields(grading, "edits.color_grading", {"shadows", "midtones", "highlights"});
    auto readWheel = [&](const char* zone, ColorGradingWheel& wheelOut) {
        if (!grading.contains(zone)) return;
        const auto path = std::string("edits.color_grading.") + zone;
        const auto& wheel = grading.at(zone);
        if (allowV12)
            fields(wheel, path, {"hue", "saturation", "luminance"});
        else
            fields(wheel, path, {"hue", "saturation"});
        required(wheel, "hue", path);
        required(wheel, "saturation", path);
        float hue = number(wheel, "hue", 0, 0, 360, path);
        if (wheel.at("hue").get<double>() >= 360)
            throw std::invalid_argument(path + ".hue is out of range");
        if (hue == 360) hue = 0;
        wheelOut.hue = hue;
        wheelOut.saturation = number(wheel, "saturation", 0, 0, 100, path);
        if (allowV12)
            wheelOut.luminance = number(wheel, "luminance", 0, -100, 100, path);
    };
    readWheel("shadows", parsed.colorGrading.wheels[0]);
    readWheel("midtones", parsed.colorGrading.wheels[1]);
    readWheel("highlights", parsed.colorGrading.wheels[2]);
    if (allowV12) {
        readWheel("global", parsed.colorGrading.global);
        parsed.colorGrading.blending = number(grading, "blending", 50.0f, 0.0, 100.0, "edits.color_grading");
        parsed.colorGrading.balance = number(grading, "balance", 0.0f, -100.0, 100.0, "edits.color_grading");
    }
}

void readCommonEdits(const Json& edits, CanonicalEditState& parsed, bool allowV12, bool allowV14, ToneCurveEndpoints curveEndpoints, bool sessionMode) {
    if (edits.contains("color_grading")) {
        readColorGrading(edits.at("color_grading"), parsed, allowV12);
    }
    if (edits.contains("tone")) {
        const auto& tone = edits.at("tone");
        if (parsed.isHdr || parsed.schemaVersion >= 5)
            fields(tone, "edits.tone", {"contrast", "saturation", "highlights", "shadows", "s_curve", "black_point", "white_point", "curve"});
        else
            fields(tone, "edits.tone", {"contrast", "saturation", "highlights", "shadows", "s_curve"});
        parsed.contrast = number(tone, "contrast", 1, 0, 2, "edits.tone");
        parsed.saturation = number(tone, "saturation", 1, 0, 2, "edits.tone");
        parsed.highlights = number(tone, "highlights", 0, -1, 1, "edits.tone");
        parsed.shadows = number(tone, "shadows", 0, -1, 1, "edits.tone");
        parsed.sCurve = number(tone, "s_curve", 0, -1, 1, "edits.tone");
        parsed.toneControls.blackPoint = number(tone, "black_point", 0, -1, 1, "edits.tone");
        parsed.toneControls.whitePoint = number(tone, "white_point", 0, -1, 1, "edits.tone");
        if (tone.contains("curve")) {
            const auto& root = tone.at("curve");
            if (!root.is_object()) throw std::invalid_argument("edits.tone.curve must be an object");
            auto master = root;
            if (root.contains("channels")) {
                const auto& channels = root.at("channels");
                fields(channels, "edits.tone.curve.channels", {"red", "green", "blue"});
                const char* names[]{"red", "green", "blue"};
                for (size_t i = 0; i < 3; ++i)
                    if (channels.contains(names[i])) readToneCurve(channels.at(names[i]), parsed.channelCurves[i], curveEndpoints);
                master.erase("channels");
            }
            if (allowV12 && root.contains("apply_to_luminosity")) {
                parsed.curveApplyToLuminosity = boolean(root, "apply_to_luminosity", "edits.tone.curve") != 0;
                master.erase("apply_to_luminosity");
            }
            if (allowV12 && root.contains("parametric")) {
                readParametricCurve(root.at("parametric"), parsed.parametricCurve);
                master.erase("parametric");
            }
            readToneCurve(master, parsed.toneCurve, curveEndpoints);
            if (parsed.toneCurve.mode == ToneCurveMode::Custom && parsed.sCurve != 0)
                throw std::invalid_argument("edits.tone.curve conflicts with nonzero edits.tone.s_curve");
        }
    }
    if (edits.contains("color")) {
        const auto& color = edits.at("color");
        if (!parsed.isHdr && allowV14) {
            fields(color, "edits.color", {"vibrance", "calibration", "point_color", "selective_color", "bw"});
        } else {
            fields(color, "edits.color", {"vibrance"});
        }
        parsed.toneControls.vibrance = number(color, "vibrance", 0, -1, 1, "edits.color");
        if (!parsed.isHdr && allowV14) {
            if (color.contains("calibration")) readCalibration(color.at("calibration"), parsed.calibration);
            if (color.contains("point_color")) readPointColor(color.at("point_color"), parsed.pointColor);
            if (color.contains("selective_color")) readSelectiveColor(color.at("selective_color"), parsed.selectiveColor);
            if (color.contains("bw")) readBwMixer(color.at("bw"), parsed.bw);
        }
    }
    if (!parsed.isHdr && edits.contains("detail")) {
        const auto& detail = edits.at("detail");
        if (allowV14) {
            fields(detail, "edits.detail", {"sharpening", "luminance_v2", "sharpening_radius", "sharpening_detail", "sharpening_masking"});
        } else {
            fields(detail, "edits.detail", {"sharpening"});
        }
        parsed.sharpening = number(detail, "sharpening", 0, 0, 2, "edits.detail");
        if (allowV14) {
            parsed.sharpenV2.luminanceV2 = boolean(detail, "luminance_v2", "edits.detail") != 0;
            parsed.sharpenV2.radius = number(detail, "sharpening_radius", 1.0f, 0.5, 3.0, "edits.detail");
            parsed.sharpenV2.detail = number(detail, "sharpening_detail", 25.0f, 0.0, 100.0, "edits.detail");
            parsed.sharpenV2.masking = number(detail, "sharpening_masking", 0.0f, 0.0, 100.0, "edits.detail");
        }
    }
    if (edits.contains("hsl")) {
        const auto& hsl = edits.at("hsl");
        fields(hsl, "edits.hsl", {"hue", "saturation", "lightness"});
        hslAxis(hsl, "hue", parsed.hsl.hue);
        hslAxis(hsl, "saturation", parsed.hsl.saturation);
        hslAxis(hsl, "lightness", parsed.hsl.lightness);
    }
    if (edits.contains("effects")) {
        const auto& fx = edits.at("effects");
        if (!parsed.isHdr && allowV14)
            fields(fx, "edits.effects", {"vignette_amount", "vignette_midpoint", "vignette_roundness",
                "vignette_feather", "vignette_highlights", "grain_amount", "grain_size", "grain_roughness",
                "clarity", "dehaze", "texture", "grain_tone_curve", "grain_format_preset", "halation", "bloom"});
        else if (parsed.schemaVersion >= 5 && !parsed.isHdr)
            fields(fx, "edits.effects", {"vignette_amount", "vignette_midpoint", "vignette_roundness",
                "vignette_feather", "vignette_highlights", "grain_amount", "grain_size", "grain_roughness", "clarity", "dehaze"});
        else
            fields(fx, "edits.effects", {"vignette_amount", "vignette_midpoint", "vignette_roundness",
                "vignette_feather", "vignette_highlights", "grain_amount", "grain_size", "grain_roughness"});
        parsed.atmosphere.clarity = number(fx, "clarity", 0, -1, 1, "edits.effects");
        parsed.atmosphere.dehaze = number(fx, "dehaze", 0, -1, 1, "edits.effects");
        auto& config = parsed.effects;
        config.vignetteAmount = number(fx, "vignette_amount", 0, -100, 100, "edits.effects");
        config.vignetteMidpoint = number(fx, "vignette_midpoint", 50, 0, 100, "edits.effects");
        config.vignetteRoundness = number(fx, "vignette_roundness", 0, -100, 100, "edits.effects");
        config.vignetteFeather = number(fx, "vignette_feather", 50, 0, 100, "edits.effects");
        config.vignetteHighlights = number(fx, "vignette_highlights", 0, 0, 100, "edits.effects");
        config.grainAmount = number(fx, "grain_amount", 0, 0, 100, "edits.effects");
        config.grainSize = number(fx, "grain_size", 25, 0, 100, "edits.effects");
        config.grainRoughness = number(fx, "grain_roughness", 50, 0, 100, "edits.effects");
        if (!parsed.isHdr && allowV14) {
            parsed.atmosphere.texture = number(fx, "texture", 0, -1, 1, "edits.effects");
            if (fx.contains("grain_tone_curve")) {
                const auto tc = text(fx.at("grain_tone_curve"), "edits.effects.grain_tone_curve");
                if (tc == "legacy") config.grainToneCurve = GrainToneCurve::Legacy;
                else if (tc == "negative_asymmetric") config.grainToneCurve = GrainToneCurve::NegativeAsymmetric;
                else throw std::invalid_argument("edits.effects.grain_tone_curve must be legacy or negative_asymmetric");
            }
            if (fx.contains("grain_format_preset")) {
                const auto fp = text(fx.at("grain_format_preset"), "edits.effects.grain_format_preset");
                if (fp == "custom") config.grainFormatPreset = GrainFormatPreset::Custom;
                else if (fp == "135") config.grainFormatPreset = GrainFormatPreset::Film135;
                else if (fp == "120") config.grainFormatPreset = GrainFormatPreset::Film120;
                else throw std::invalid_argument("edits.effects.grain_format_preset must be custom, 135 or 120");
            }
            if (fx.contains("halation")) {
                const auto& hal = fx.at("halation");
                fields(hal, "edits.effects.halation", {"amount", "threshold", "radius", "hue"});
                parsed.filmOptics.halationAmount = number(hal, "amount", 0.0f, 0.0, 100.0, "edits.effects.halation");
                parsed.filmOptics.halationThreshold = number(hal, "threshold", 75.0f, 0.0, 100.0, "edits.effects.halation");
                parsed.filmOptics.halationRadius = number(hal, "radius", 35.0f, 0.0, 100.0, "edits.effects.halation");
                parsed.filmOptics.halationHue = number(hal, "hue", 0.0f, -100.0, 100.0, "edits.effects.halation");
            }
            if (fx.contains("bloom")) {
                const auto& bl = fx.at("bloom");
                fields(bl, "edits.effects.bloom", {"amount", "threshold", "radius"});
                parsed.filmOptics.bloomAmount = number(bl, "amount", 0.0f, 0.0, 100.0, "edits.effects.bloom");
                parsed.filmOptics.bloomThreshold = number(bl, "threshold", 70.0f, 0.0, 100.0, "edits.effects.bloom");
                parsed.filmOptics.bloomRadius = number(bl, "radius", 40.0f, 0.0, 100.0, "edits.effects.bloom");
            }
        }
    }
    if (edits.contains("denoise")) {
        const auto& denoise = edits.at("denoise");
        if (sessionMode)
            fields(denoise, "edits.denoise", {"raw_level", "chroma_mode", "wavelet", "ai_denoise_blend", "ai_denoise_mode"});
        else
            fields(denoise, "edits.denoise", {"raw_level", "chroma_mode", "wavelet"});
        if (denoise.contains("raw_level"))
            parsed.rawNoiseReduction = static_cast<int32_t>(integer(denoise.at("raw_level"), 0, 2, "edits.denoise.raw_level"));
        if (denoise.contains("chroma_mode"))
            parsed.chromaDenoise = static_cast<int32_t>(integer(denoise.at("chroma_mode"), 0, 2, "edits.denoise.chroma_mode"));
        if (denoise.contains("wavelet")) {
            const auto& wavelet = denoise.at("wavelet");
            fields(wavelet, "edits.denoise.wavelet", {"enabled", "luma", "chroma", "coarse"});
            parsed.wavelet.enabled = boolean(wavelet, "enabled", "edits.denoise.wavelet") != 0;
            parsed.wavelet.luma = number(wavelet, "luma", 0, 0, 100, "edits.denoise.wavelet");
            parsed.wavelet.chroma = number(wavelet, "chroma", 46, 0, 100, "edits.denoise.wavelet");
            parsed.wavelet.coarse = number(wavelet, "coarse", 50, 0, 100, "edits.denoise.wavelet");
        }
        if (sessionMode && denoise.contains("ai_denoise_blend")) {
            parsed.aiDenoiseBlend = number(denoise, "ai_denoise_blend", 1.0f, 0.0, 1.0, "edits.denoise");
            parsed.hasAiDenoiseBlend = true;
        }
        if (sessionMode && denoise.contains("ai_denoise_mode")) {
            const auto& v = denoise.at("ai_denoise_mode");
            if (!v.is_string()) throw std::invalid_argument("edits.denoise.ai_denoise_mode must be a string");
            const auto mode = v.get<std::string>();
            if (mode == "fast") parsed.aiDenoiseMode = 0;
            else if (mode == "quality") parsed.aiDenoiseMode = 1;
            else throw std::invalid_argument("Unsupported edits.denoise.ai_denoise_mode");
            parsed.hasAiDenoiseMode = true;
        }
    }
    if (edits.contains("lens_correction")) {
        const auto& lens = edits.at("lens_correction");
        if (!parsed.isHdr && allowV14) {
            fields(lens, "edits.lens_correction", {
                "distortion", "tca", "vignetting", "auto_crop", "profile_id",
                "defringe_purple_amount", "defringe_purple_hue",
                "defringe_green_amount", "defringe_green_hue"
            });
        } else {
            fields(lens, "edits.lens_correction", {"distortion", "tca", "vignetting", "auto_crop", "profile_id"});
        }
        parsed.lensDistortion = boolean(lens, "distortion", "edits.lens_correction") != 0;
        parsed.lensTca = boolean(lens, "tca", "edits.lens_correction") != 0;
        parsed.lensVignetting = boolean(lens, "vignetting", "edits.lens_correction") != 0;
        parsed.lensAutoCrop = !lens.contains("auto_crop") || boolean(lens, "auto_crop", "edits.lens_correction") != 0;
        if (lens.contains("profile_id") && !lens.at("profile_id").is_null()) {
            parsed.lensProfileId = text(lens.at("profile_id"), "edits.lens_correction.profile_id");
            if (!validProfileId(parsed.lensProfileId))
                throw std::invalid_argument("edits.lens_correction.profile_id must be a valid id");
        }
        if (!parsed.isHdr && allowV14) {
            parsed.defringe.purpleAmount = number(lens, "defringe_purple_amount", 0.0f, 0.0, 20.0, "edits.lens_correction");
            parsed.defringe.purpleHue = number(lens, "defringe_purple_hue", 50.0f, 0.0, 100.0, "edits.lens_correction");
            parsed.defringe.greenAmount = number(lens, "defringe_green_amount", 0.0f, 0.0, 20.0, "edits.lens_correction");
            parsed.defringe.greenHue = number(lens, "defringe_green_hue", 50.0f, 0.0, 100.0, "edits.lens_correction");
        }
    }
}

void readMasterRecipeWb(const Json& master, const std::string& path, MasterRecipeWbConfig& out) {
    parseMasterRecipeJson(master, path, out);
}

MaskPoint readMaskPoint(const Json& obj, float lo, float hi, const std::string& path) {
    fields(obj, path, {"x", "y"});
    required(obj, "x", path);
    required(obj, "y", path);
    return MaskPoint{
        number(obj, "x", 0.0f, lo, hi, path),
        number(obj, "y", 0.0f, lo, hi, path)
    };
}

std::string readOptionalLabel(const Json& obj, const char* key, size_t maxBytes, const std::string& path) {
    if (!obj.contains(key) || obj.at(key).is_null()) return {};
    const auto value = optionalText(obj.at(key), path + "." + key, true);
    if (!validLocalEditUtf8(value, maxBytes)) {
        throw std::invalid_argument(path + "." + key + " exceeds max length or contains invalid characters");
    }
    return value;
}

RawExposureMode parseRawExposureMode(const std::string& mode, bool allowPreviewDisplay) {
    if (mode == "scene") return RawExposureMode::Scene;
    if (mode == "preview") return RawExposureMode::Preview;
    if (mode == "sensor") return RawExposureMode::Sensor;
    if (mode != "preview_display")
        throw std::invalid_argument("edits.exposure.mode must be scene, preview, sensor or preview_display");
    if (!allowPreviewDisplay) throw std::invalid_argument("edits.exposure.mode preview_display requires schema_version 29");
    return RawExposureMode::PreviewDisplay;
}

void readLocalMasks(const Json& root, bool allowRaster, LocalMaskStackOptions& out) {
    fields(root, "edits.local_masks", {"layers"});
    const auto& layers = required(root, "layers", "edits.local_masks");
    if (!layers.is_array()) {
        throw std::invalid_argument("edits.local_masks.layers must be an array");
    }
    if (layers.size() > kLocalMaskMaxLayers) {
        throw std::invalid_argument("edits.local_masks.layers exceeds maximum layer count");
    }
    LocalMaskStackOptions parsed{};
    parsed.layers.reserve(layers.size());
    size_t totalBrushPoints = 0;
    RasterMaskBudget rasterBudget;

    for (size_t li = 0; li < layers.size(); ++li) {
        const auto& lj = layers[li];
        const std::string lpath = "edits.local_masks.layers[" + std::to_string(li) + "]";
        fields(lj, lpath, {"id", "name", "enabled", "inverted", "amount", "components", "adjustments"});

        LocalMaskLayer layer{};
        layer.id = readOptionalLabel(lj, "id", kLocalMaskMaxIdBytes, lpath);
        layer.name = readOptionalLabel(lj, "name", kLocalMaskMaxNameBytes, lpath);
        layer.enabled = !lj.contains("enabled") || boolean(lj, "enabled", lpath) != 0;
        layer.inverted = boolean(lj, "inverted", lpath) != 0;
        layer.amount = number(lj, "amount", 100.0f, 0.0, 100.0, lpath);

        if (lj.contains("components")) {
            const auto& comps = lj.at("components");
            if (!comps.is_array()) {
                throw std::invalid_argument(lpath + ".components must be an array");
            }
            if (comps.size() > kLocalMaskMaxComponentsPerLayer) {
                throw std::invalid_argument(lpath + ".components exceeds maximum component count");
            }
            layer.components.reserve(comps.size());
            for (size_t ci = 0; ci < comps.size(); ++ci) {
                const auto& cj = comps[ci];
                const std::string cpath = lpath + ".components[" + std::to_string(ci) + "]";
                const auto kindStr = text(required(cj, "kind", cpath), cpath + ".kind");

                const LocalMaskKindSpec* spec = findLocalMaskKind(kindStr);
                if (!spec) throw std::invalid_argument(cpath + ".kind is unsupported");
                if (spec->kind == MaskComponentKind::Raster && !allowRaster) {
                    throw std::invalid_argument(cpath + ".kind raster requires schema_version 28");
                }
                MaskComponent comp{};
                comp.kind = spec->kind;
                const char* variantKey = spec->variantKey;
                fields(cj, cpath, {"id", "kind", "op", "enabled", "inverted", "opacity", variantKey});

                comp.id = readOptionalLabel(cj, "id", kLocalMaskMaxIdBytes, cpath);
                if (cj.contains("op")) {
                    const auto opStr = text(cj.at("op"), cpath + ".op");
                    if (opStr == "add") comp.op = MaskBooleanOp::Add;
                    else if (opStr == "subtract") comp.op = MaskBooleanOp::Subtract;
                    else if (opStr == "intersect") comp.op = MaskBooleanOp::Intersect;
                    else throw std::invalid_argument(cpath + ".op must be add, subtract or intersect");
                }
                comp.enabled = !cj.contains("enabled") || boolean(cj, "enabled", cpath) != 0;
                comp.inverted = boolean(cj, "inverted", cpath) != 0;
                comp.opacity = number(cj, "opacity", 100.0f, 0.0, 100.0, cpath);

                const auto& vj = required(cj, variantKey, cpath);
                const std::string vpath = cpath + "." + variantKey;
                switch (comp.kind) {
                    case MaskComponentKind::LinearGradient: {
                        fields(vj, vpath, {"start", "end", "feather"});
                        comp.linear.start = readMaskPoint(
                            required(vj, "start", vpath), kLocalMaskMinCoord, kLocalMaskMaxCoord, vpath + ".start");
                        comp.linear.end = readMaskPoint(
                            required(vj, "end", vpath), kLocalMaskMinCoord, kLocalMaskMaxCoord, vpath + ".end");
                        comp.linear.feather = number(vj, "feather", 100.0f, 0.0, 100.0, vpath);
                        break;
                    }
                    case MaskComponentKind::RadialGradient: {
                        fields(vj, vpath, {"center", "radius_x", "radius_y", "rotation_deg", "feather", "midpoint"});
                        comp.radial.center = readMaskPoint(
                            required(vj, "center", vpath), kLocalMaskMinCoord, kLocalMaskMaxCoord, vpath + ".center");
                        required(vj, "radius_x", vpath);
                        required(vj, "radius_y", vpath);
                        comp.radial.radiusX = number(vj, "radius_x", 0.25f, 0.0001, 4.0, vpath);
                        comp.radial.radiusY = number(vj, "radius_y", 0.25f, 0.0001, 4.0, vpath);
                        comp.radial.rotationDeg = number(vj, "rotation_deg", 0.0f, -180.0, 180.0, vpath);
                        comp.radial.feather = number(vj, "feather", 50.0f, 0.0, 100.0, vpath);
                        comp.radial.midpoint = number(vj, "midpoint", 50.0f, 0.0, 100.0, vpath);
                        break;
                    }
                    case MaskComponentKind::Brush: {
                        fields(vj, vpath, {"strokes"});
                        const auto& strokes = required(vj, "strokes", vpath);
                        if (!strokes.is_array()) {
                            throw std::invalid_argument(vpath + ".strokes must be an array");
                        }
                        if (strokes.size() > kLocalMaskMaxStrokesPerBrush) {
                            throw std::invalid_argument(vpath + ".strokes exceeds maximum stroke count");
                        }
                        comp.brush.strokes.reserve(strokes.size());
                        for (size_t si = 0; si < strokes.size(); ++si) {
                            const auto& sj = strokes[si];
                            const std::string spath = vpath + ".strokes[" + std::to_string(si) + "]";
                            fields(sj, spath, {"radius", "feather", "flow", "density", "auto_mask", "erase", "points"});
                            required(sj, "radius", spath);
                            BrushStroke stroke{};
                            stroke.radius = number(sj, "radius", 0.03f, 0.0005, 0.5, spath);
                            stroke.feather = number(sj, "feather", 50.0f, 0.0, 100.0, spath);
                            stroke.flow = number(sj, "flow", 100.0f, 0.0, 100.0, spath);
                            stroke.density = number(sj, "density", 100.0f, 0.0, 100.0, spath);
                            stroke.autoMask = boolean(sj, "auto_mask", spath) != 0;
                            stroke.erase = boolean(sj, "erase", spath) != 0;
                            const auto& pts = required(sj, "points", spath);
                            if (!pts.is_array() || pts.empty() || pts.size() > kLocalMaskMaxPointsPerStroke) {
                                throw std::invalid_argument(spath + ".points must contain 1..512 points");
                            }
                            if (pts.size() > kLocalMaskMaxTotalBrushPoints - totalBrushPoints) {
                                throw std::invalid_argument("edits.local_masks total brush points exceed maximum budget");
                            }
                            totalBrushPoints += pts.size();
                            stroke.points.reserve(pts.size());
                            for (size_t pi = 0; pi < pts.size(); ++pi) {
                                stroke.points.push_back(readMaskPoint(
                                    pts[pi], kLocalMaskBrushMinCoord, kLocalMaskBrushMaxCoord,
                                    spath + ".points[" + std::to_string(pi) + "]"));
                            }
                            comp.brush.strokes.push_back(std::move(stroke));
                        }
                        break;
                    }
                    case MaskComponentKind::LuminanceRange: {
                        fields(vj, vpath, {"low", "high", "low_feather", "high_feather"});
                        required(vj, "low", vpath);
                        required(vj, "high", vpath);
                        comp.luminanceRange.low = number(vj, "low", 0.0f, 0.0, 1.0, vpath);
                        comp.luminanceRange.high = number(vj, "high", 1.0f, 0.0, 1.0, vpath);
                        if (comp.luminanceRange.low > comp.luminanceRange.high) {
                            throw std::invalid_argument(vpath + ".low must be <= high");
                        }
                        comp.luminanceRange.lowFeather = number(vj, "low_feather", 0.1f, 0.0, 1.0, vpath);
                        comp.luminanceRange.highFeather = number(vj, "high_feather", 0.1f, 0.0, 1.0, vpath);
                        break;
                    }
                    case MaskComponentKind::ColorRange: {
                        fields(vj, vpath, {"src_hue", "src_saturation", "src_luminance", "range", "hue_range", "sat_range", "lum_range"});
                        required(vj, "src_hue", vpath);
                        required(vj, "src_saturation", vpath);
                        required(vj, "src_luminance", vpath);
                        const auto& hueVal = vj.at("src_hue");
                        if (!hueVal.is_number()) {
                            throw std::invalid_argument(vpath + ".src_hue must be a number");
                        }
                        const double hue = hueVal.get<double>();
                        if (!std::isfinite(hue) || hue < 0.0 || hue >= 360.0) {
                            throw std::invalid_argument(vpath + ".src_hue must be in [0, 360)");
                        }
                        comp.colorRange.srcHue = static_cast<float>(hue);
                        if (comp.colorRange.srcHue >= 360.0f) {
                            throw std::invalid_argument(vpath + ".src_hue must be in [0, 360)");
                        }
                        comp.colorRange.srcSaturation = number(vj, "src_saturation", 0.5f, 0.0, 1.0, vpath);
                        comp.colorRange.srcLuminance = number(vj, "src_luminance", 0.5f, 0.0, 1.0, vpath);
                        comp.colorRange.range = number(vj, "range", 50.0f, 0.0, 100.0, vpath);
                        comp.colorRange.hueRange = number(vj, "hue_range", 50.0f, 0.0, 100.0, vpath);
                        comp.colorRange.satRange = number(vj, "sat_range", 50.0f, 0.0, 100.0, vpath);
                        comp.colorRange.lumRange = number(vj, "lum_range", 50.0f, 0.0, 100.0, vpath);
                        break;
                    }
                    case MaskComponentKind::LowSatProtect: {
                        fields(vj, vpath, {"threshold", "feather", "strength"});
                        comp.lowSatProtect.threshold = number(vj, "threshold", 0.35f, 0.0, 1.0, vpath);
                        comp.lowSatProtect.feather = number(vj, "feather", 0.25f, 0.0, 1.0, vpath);
                        comp.lowSatProtect.strength = number(vj, "strength", 100.0f, 0.0, 100.0, vpath);
                        break;
                    }
                    case MaskComponentKind::Raster:
                        comp.raster = parseRasterMaskJson(vj, vpath, rasterBudget);
                        break;
                }
                layer.components.push_back(std::move(comp));
            }
        }

        if (lj.contains("adjustments")) {
            const auto& aj = lj.at("adjustments");
            const std::string apath = lpath + ".adjustments";
            fields(aj, apath, {
                "exposure_ev", "contrast", "highlights", "shadows", "black_point", "white_point",
                "temperature", "tint", "tone_curve", "saturation", "hue_shift",
                "texture", "clarity", "dehaze", "sharpening", "denoise"
            });
            auto& adj = layer.adjustments;
            adj.exposureEv = number(aj, "exposure_ev", 0.0f, -4.0, 4.0, apath);
            adj.contrast = number(aj, "contrast", 0.0f, -1.0, 1.0, apath);
            adj.highlights = number(aj, "highlights", 0.0f, -1.0, 1.0, apath);
            adj.shadows = number(aj, "shadows", 0.0f, -1.0, 1.0, apath);
            adj.blackPoint = number(aj, "black_point", 0.0f, -1.0, 1.0, apath);
            adj.whitePoint = number(aj, "white_point", 0.0f, -1.0, 1.0, apath);
            adj.temperature = number(aj, "temperature", 0.0f, -100.0, 100.0, apath);
            adj.tint = number(aj, "tint", 0.0f, -100.0, 100.0, apath);
            if (aj.contains("tone_curve")) {
                readToneCurve(aj.at("tone_curve"), adj.toneCurve, ToneCurveEndpoints::Free, apath + ".tone_curve");
            }
            adj.saturation = number(aj, "saturation", 0.0f, -1.0, 1.0, apath);
            adj.hueShift = number(aj, "hue_shift", 0.0f, -180.0, 180.0, apath);
            adj.texture = number(aj, "texture", 0.0f, -1.0, 1.0, apath);
            adj.clarity = number(aj, "clarity", 0.0f, -1.0, 1.0, apath);
            adj.dehaze = number(aj, "dehaze", 0.0f, -1.0, 1.0, apath);
            adj.sharpening = number(aj, "sharpening", 0.0f, -1.0, 1.0, apath);
            adj.denoise = number(aj, "denoise", 0.0f, 0.0, 1.0, apath);
        }

        parsed.layers.push_back(std::move(layer));
    }

    if (!parsed.valid()) {
        throw std::invalid_argument("edits.local_masks is invalid");
    }
    out = std::move(parsed);
}

void readSpotHeal(const Json& root, SpotHealOptions& out) {
    fields(root, "edits.spot_heal", {"items"});
    const auto& items = required(root, "items", "edits.spot_heal");
    if (!items.is_array()) {
        throw std::invalid_argument("edits.spot_heal.items must be an array");
    }
    if (items.size() > kSpotHealMaxItems) {
        throw std::invalid_argument("edits.spot_heal.items exceeds maximum item count");
    }
    SpotHealOptions parsed{};
    parsed.items.reserve(items.size());
    size_t totalPoints = 0;

    for (size_t i = 0; i < items.size(); ++i) {
        const auto& ij = items[i];
        const std::string ipath = "edits.spot_heal.items[" + std::to_string(i) + "]";
        fields(ij, ipath, {"id", "mode", "shape", "source_mode", "enabled", "radius", "feather", "opacity", "target", "source", "points"});

        SpotHealItem item{};
        item.id = readOptionalLabel(ij, "id", kSpotHealMaxIdBytes, ipath);

        const auto modeStr = text(required(ij, "mode", ipath), ipath + ".mode");
        if (modeStr == "heal") item.mode = SpotHealMode::Heal;
        else if (modeStr == "clone") item.mode = SpotHealMode::Clone;
        else throw std::invalid_argument(ipath + ".mode must be heal or clone");

        const auto shapeStr = text(required(ij, "shape", ipath), ipath + ".shape");
        if (shapeStr == "circle") item.shape = SpotHealShape::Circle;
        else if (shapeStr == "stroke") item.shape = SpotHealShape::Stroke;
        else throw std::invalid_argument(ipath + ".shape must be circle or stroke");

        const auto srcModeStr = text(required(ij, "source_mode", ipath), ipath + ".source_mode");
        if (srcModeStr == "auto") item.sourceMode = SpotHealSourceMode::Auto;
        else if (srcModeStr == "manual") item.sourceMode = SpotHealSourceMode::Manual;
        else throw std::invalid_argument(ipath + ".source_mode must be auto or manual");

        item.enabled = !ij.contains("enabled") || boolean(ij, "enabled", ipath) != 0;
        required(ij, "radius", ipath);
        item.radius = number(ij, "radius", 0.01f, 0.0005, 0.25, ipath);
        item.feather = number(ij, "feather", 50.0f, 0.0, 100.0, ipath);
        item.opacity = number(ij, "opacity", 100.0f, 0.0, 100.0, ipath);

        const MaskPoint tgt = readMaskPoint(required(ij, "target", ipath), 0.0f, 1.0f, ipath + ".target");
        item.target = SpotHealPoint{tgt.x, tgt.y};

        if (item.sourceMode == SpotHealSourceMode::Manual) {
            const MaskPoint src = readMaskPoint(required(ij, "source", ipath), 0.0f, 1.0f, ipath + ".source");
            item.source = SpotHealPoint{src.x, src.y};
        } else if (ij.contains("source") && !ij.at("source").is_null()) {
            throw std::invalid_argument(ipath + ".source requires source_mode=manual");
        }

        if (item.shape == SpotHealShape::Circle) {
            if (ij.contains("points") && !ij.at("points").is_null()) {
                throw std::invalid_argument(ipath + ".points requires shape=stroke");
            }
        } else {
            const auto& pts = required(ij, "points", ipath);
            if (!pts.is_array() || pts.size() < 2u || pts.size() > kSpotHealMaxPointsPerStroke) {
                throw std::invalid_argument(ipath + ".points must contain 2..256 points");
            }
            if (pts.size() > kSpotHealMaxTotalPoints - totalPoints) {
                throw std::invalid_argument("edits.spot_heal total stroke points exceed maximum budget");
            }
            totalPoints += pts.size();
            item.points.reserve(pts.size());
            for (size_t pi = 0; pi < pts.size(); ++pi) {
                const MaskPoint p = readMaskPoint(pts[pi], 0.0f, 1.0f, ipath + ".points[" + std::to_string(pi) + "]");
                item.points.push_back(SpotHealPoint{p.x, p.y});
            }
        }

        parsed.items.push_back(std::move(item));
    }

    if (!parsed.valid()) {
        throw std::invalid_argument("edits.spot_heal is invalid");
    }
    out = std::move(parsed);
}

void readCameraDevelopment(const Json& camera, const std::string& path, bool sessionMode, CanonicalHdrSettings& hdr) {
    if (sessionMode) {
        fields(camera, path, {
            "version", "white_balance_mode", "wb_mode", "temperature", "tint",
            "exposure_reference", "sensor_exposure", "fbdd_level",
            "lens_flags", "lens_distortion", "lens_tca", "lens_vignetting", "lens_auto_crop",
            "lens_profile", "lens_profile_id",
            "camera_profile", "camera_profile_path", "camera_profile_sha256",
            "use_ai", "processing_version", "raw_detail", "capture_sharpening"
        });
    } else {
        fields(camera, path, {
            "version", "white_balance_mode", "temperature", "tint", "exposure_reference", "fbdd_level",
            "lens_distortion", "lens_tca", "lens_vignetting", "lens_auto_crop", "lens_profile", "camera_profile"
        });
    }

    auto& config = hdr.cameraDevelopment;
    if (camera.contains("version")) {
        integer(camera.at("version"), 1, 1, path + ".version");
    }

    if (camera.contains("white_balance_mode") || (sessionMode && camera.contains("wb_mode"))) {
        if (camera.contains("white_balance_mode") && camera.contains("wb_mode")) {
            throw std::invalid_argument(path + " cannot specify both white_balance_mode and wb_mode");
        }
        const auto& modeVal = camera.contains("wb_mode") ? camera.at("wb_mode") : camera.at("white_balance_mode");
        const auto modeKey = camera.contains("wb_mode") ? ".wb_mode" : ".white_balance_mode";
        const auto mode = text(modeVal, path + modeKey);
        if (mode == "temperature") config.whiteBalance = CameraDevelopmentWbMode::Temperature;
        else if (mode == "as_shot" || (sessionMode && mode == "camera")) config.whiteBalance = CameraDevelopmentWbMode::AsShot;
        else throw std::invalid_argument(path + modeKey + " must be as_shot or temperature");
    }

    const bool temperatureWb = config.whiteBalance == CameraDevelopmentWbMode::Temperature;
    if (sessionMode && !temperatureWb) {
        config.temperature = number(camera, "temperature", 0.0f, 0.0, 50000.0, path);
        if (config.temperature > 0.0f && config.temperature < 2000.0f) {
            throw std::invalid_argument(path + ".temperature is out of range");
        }
        config.tint = number(camera, "tint", 0.0f, -150.0, 150.0, path);
    } else {
        config.temperature = number(camera, "temperature", temperatureWb ? 6500.0f : 0.0f,
                                    temperatureWb ? 2000.0 : 0.0, temperatureWb ? 50000.0 : 0.0, path);
        config.tint = number(camera, "tint", 0.0f, temperatureWb ? -150.0 : 0.0, temperatureWb ? 150.0 : 0.0, path);
    }

    if (camera.contains("exposure_reference") || (sessionMode && camera.contains("sensor_exposure"))) {
        if (camera.contains("exposure_reference") && camera.contains("sensor_exposure")) {
            throw std::invalid_argument(path + " cannot specify both exposure_reference and sensor_exposure");
        }
        if (camera.contains("exposure_reference")) {
            const auto reference = text(camera.at("exposure_reference"), path + ".exposure_reference");
            if (reference == "sensor") config.exposureReference = CameraDevelopmentExposureRef::Sensor;
            else if (reference == "metadata") config.exposureReference = CameraDevelopmentExposureRef::Metadata;
            else throw std::invalid_argument(path + ".exposure_reference must be metadata or sensor");
        } else {
            config.exposureReference = boolean(camera, "sensor_exposure", path) != 0
                ? CameraDevelopmentExposureRef::Sensor
                : CameraDevelopmentExposureRef::Metadata;
        }
    }

    if (camera.contains("fbdd_level")) {
        config.fbddLevel = integer(camera.at("fbdd_level"), 0, 2, path + ".fbdd_level");
    }

    const bool hasIndividualLensFlags = camera.contains("lens_distortion") || camera.contains("lens_tca") ||
                                        camera.contains("lens_vignetting") || camera.contains("lens_auto_crop");
    if (sessionMode && camera.contains("lens_flags")) {
        if (hasIndividualLensFlags) {
            throw std::invalid_argument(path + " cannot mix lens_flags with boolean lens_* keys");
        }
        const uint32_t flags = integer(camera.at("lens_flags"), 0, 15, path + ".lens_flags");
        config.lensDistortion = (flags & kHdrCameraLensDistortion) != 0;
        config.lensTca = (flags & kHdrCameraLensTca) != 0;
        config.lensAutoCrop = (flags & kHdrCameraLensAutoCrop) != 0;
        config.lensVignetting = (flags & kHdrCameraLensVignetting) != 0;
    } else {
        config.lensDistortion = boolean(camera, "lens_distortion", path) != 0;
        config.lensTca = boolean(camera, "lens_tca", path) != 0;
        config.lensVignetting = boolean(camera, "lens_vignetting", path) != 0;
        config.lensAutoCrop = !camera.contains("lens_auto_crop") || boolean(camera, "lens_auto_crop", path) != 0;
    }

    if (camera.contains("lens_profile") || (sessionMode && camera.contains("lens_profile_id"))) {
        if (camera.contains("lens_profile") && camera.contains("lens_profile_id")) {
            throw std::invalid_argument(path + " cannot specify both lens_profile and lens_profile_id");
        }
        const auto& lpVal = camera.contains("lens_profile_id") ? camera.at("lens_profile_id") : camera.at("lens_profile");
        const auto lpKey = camera.contains("lens_profile_id") ? ".lens_profile_id" : ".lens_profile";
        if (!lpVal.is_null()) {
            config.lensProfileId = optionalText(lpVal, path + lpKey, sessionMode);
            if (!config.lensProfileId.empty() && ((!sessionMode && config.lensFlags() == 0) || !validProfileId(config.lensProfileId))) {
                throw std::invalid_argument(path + lpKey + " requires active lens correction and a valid id");
            }
        }
    }

    const bool hasNestedProfile = camera.contains("camera_profile") && !camera.at("camera_profile").is_null();
    const bool hasFlatProfile = sessionMode &&
        (camera.contains("camera_profile_path") || camera.contains("camera_profile_sha256"));
    if (hasNestedProfile && hasFlatProfile) {
        throw std::invalid_argument(path + " cannot mix camera_profile with camera_profile_path/sha256");
    }
    if (hasNestedProfile) {
        const auto& profile = camera.at("camera_profile");
        fields(profile, path + ".camera_profile", {"path", "sha256"});
        config.cameraProfilePath = text(required(profile, "path", path + ".camera_profile"), path + ".camera_profile.path");
        config.cameraProfileSha256 = text(required(profile, "sha256", path + ".camera_profile"), path + ".camera_profile.sha256");
        if (!isLowerHex64(config.cameraProfileSha256)) {
            throw std::invalid_argument(path + ".camera_profile.sha256 must be a lowercase SHA-256 digest");
        }
    } else if (hasFlatProfile) {
        if (camera.contains("camera_profile_path")) {
            config.cameraProfilePath = optionalText(camera.at("camera_profile_path"), path + ".camera_profile_path", true);
        }
        if (camera.contains("camera_profile_sha256")) {
            config.cameraProfileSha256 = optionalText(camera.at("camera_profile_sha256"), path + ".camera_profile_sha256", true);
        }
        if (!config.cameraProfilePath.empty()) {
            if (!isLowerHex64(config.cameraProfileSha256)) {
                throw std::invalid_argument(path + ".camera_profile_sha256 must be a lowercase SHA-256 digest");
            }
        } else if (!config.cameraProfileSha256.empty()) {
            throw std::invalid_argument(path + ".camera_profile_sha256 requires camera_profile_path");
        }
    }

    if (sessionMode) {
        config.useAi = boolean(camera, "use_ai", path) != 0;
        if (camera.contains("processing_version")) {
            config.hasProcessingVersion = true;
            config.processingVersion = static_cast<ProcessingVersion>(integer(camera.at("processing_version"), 1, 5, path + ".processing_version"));
        }
        const bool v4 = config.hasProcessingVersion && usesCaptureSharpening(config.processingVersion), hasRawDetail = camera.contains("raw_detail");
        if (hasRawDetail) {
            const auto detail = text(camera.at("raw_detail"), path + ".raw_detail");
            if (detail != "on" && detail != "off") throw std::invalid_argument(path + ".raw_detail must be on or off");
            if (!v4) throw std::invalid_argument(path + ".raw_detail requires processing_version >= 4");
            config.rawDetail = (detail == "on");
        }
        config.captureSharpening.enabled = config.rawDetail;
        if (camera.contains("capture_sharpening")) {
            if (!v4) throw std::invalid_argument(path + ".capture_sharpening requires processing_version >= 4");
            const auto cs = parseCaptureSharpeningJson(camera.at("capture_sharpening"), path + ".capture_sharpening");
            if (hasRawDetail && config.rawDetail != cs.enabled) throw std::invalid_argument(path + ".capture_sharpening.enabled conflicts with raw_detail");
            config.captureSharpening = cs; config.rawDetail = cs.enabled;
        }
    }
    hdr.hasCameraDevelopment = true;
}

CanonicalEditState parseHdrState(
    const Json& root,
    uint32_t schema,
    bool explicitSchema,
    bool sessionMode
) {
    if (sessionMode) {
        fields(root, "recipe", {"schema_version", "processing", "input", "edits", "output", "camera_development"});
    } else {
        fields(root, "recipe", {"schema_version", "processing", "input", "edits", "output"});
    }

    CanonicalEditState parsed;
    parsed.isHdr = true;
    parsed.schemaVersion = schema;
    parsed.hdr.processingVersion = hdrProcessingVersionForSchema(schema);

    if (!sessionMode || root.contains("processing")) {
        const auto& processing = required(root, "processing", "recipe");
        fields(processing, "processing", {"family", "version", "quality"});
        if (text(required(processing, "family", "processing"), "processing.family") != "rawlab_hdr")
            throw std::invalid_argument("Unsupported processing.family for HDR");
        if (!sessionMode || processing.contains("quality")) {
            if (text(required(processing, "quality", "processing"), "processing.quality") != "standard")
                throw std::invalid_argument("Unsupported processing.quality for HDR");
        }
        const uint32_t expectedMin = explicitSchema ? parsed.hdr.processingVersion : 1u;
        const uint32_t expectedMax = explicitSchema ? parsed.hdr.processingVersion : kHdrProcessingFreeCurveXVersion;
        parsed.hdr.processingVersion = integer(
            required(processing, "version", "processing"), expectedMin, expectedMax, "processing.version");
        if (!explicitSchema) {
            parsed.schemaVersion = schemaVersionForHdrProcessing(parsed.hdr.processingVersion);
        }
    }

    const uint32_t processingVersion = parsed.hdr.processingVersion;
    const uint32_t effectiveSchema = parsed.schemaVersion;

    if (!sessionMode || root.contains("input")) {
        const auto& input = required(root, "input", "recipe");
        if (effectiveSchema >= 14 || sessionMode)
            fields(input, "input", {"path", "type", "camera_development"});
        else
            fields(input, "input", {"path", "type"});

        if (!sessionMode) {
            parsed.inputPath = text(required(input, "path", "input"), "input.path");
            parsed.hdr.inputType = text(required(input, "type", "input"), "input.type");
        } else {
            if (input.contains("path")) {
                parsed.inputPath = optionalText(input.at("path"), "input.path", true);
            }
            if (input.contains("type")) {
                parsed.hdr.inputType = text(input.at("type"), "input.type");
            } else if (input.contains("camera_development") || root.contains("camera_development")) {
                parsed.hdr.inputType = "raw";
            }
        }
        if (parsed.hdr.inputType != "hdr_raster" &&
            !((effectiveSchema >= 14 || sessionMode) &&
              (parsed.hdr.inputType == "raw" || parsed.hdr.inputType == "proraw"))) {
            throw std::invalid_argument(effectiveSchema >= 14
                ? "input.type must be hdr_raster, raw or proraw for HDR recipes"
                : "input.type must be hdr_raster for HDR recipes");
        }
        if (input.contains("camera_development")) {
            if (parsed.hdr.inputType != "raw")
                throw std::invalid_argument("input.camera_development requires input.type raw");
            readCameraDevelopment(input.at("camera_development"), "input.camera_development", sessionMode, parsed.hdr);
        }
    }

    if (sessionMode && root.contains("camera_development")) {
        if (parsed.hdr.hasCameraDevelopment) {
            throw std::invalid_argument("Cannot specify both input.camera_development and top-level camera_development");
        }
        if (!root.contains("input") || !root.at("input").contains("type")) {
            parsed.hdr.inputType = "raw";
        } else if (parsed.hdr.inputType != "raw") {
            throw std::invalid_argument("camera_development requires input.type raw");
        }
        readCameraDevelopment(root.at("camera_development"), "camera_development", true, parsed.hdr);
    }

    if (!sessionMode || root.contains("edits")) {
        const auto& edits = required(root, "edits", "recipe");
        if (effectiveSchema >= 13)
            fields(edits, "edits", {"exposure", "white_balance", "tone", "geometry", "color", "hsl", "color_grading", "rendition", "effects", "detail", "look"});
        else if (effectiveSchema == 12)
            fields(edits, "edits", {"exposure", "white_balance", "tone", "geometry", "color", "hsl", "color_grading", "rendition", "effects", "detail"});
        else if (effectiveSchema == 11)
            fields(edits, "edits", {"exposure", "white_balance", "tone", "geometry", "color", "hsl", "color_grading", "rendition", "effects"});
        else if (effectiveSchema == 10)
            fields(edits, "edits", {"exposure", "white_balance", "tone", "geometry", "color", "hsl", "color_grading", "rendition"});
        else if (effectiveSchema == 9)
            fields(edits, "edits", {"exposure", "white_balance", "tone", "geometry", "color", "hsl", "color_grading"});
        else
            fields(edits, "edits", {"exposure", "white_balance", "tone", "geometry"});

        if (!sessionMode || edits.contains("exposure")) {
            const auto& exposure = required(edits, "exposure", "edits");
            fields(exposure, "edits.exposure", {"ev"});
            parsed.exposureEv = number(exposure, "ev", 0, -4, 4, "edits.exposure");
        }
        if (!sessionMode || edits.contains("white_balance")) {
            const auto& wb = required(edits, "white_balance", "edits");
            fields(wb, "edits.white_balance", {"mode", "relative_temperature", "relative_tint"});
            if (!sessionMode || wb.contains("mode")) {
                if (text(required(wb, "mode", "edits.white_balance"), "edits.white_balance.mode") != "relative")
                    throw std::invalid_argument("edits.white_balance.mode must be relative for HDR");
            }
            parsed.hdr.relativeTemperature = number(wb, "relative_temperature", 6500, 2000, 50000, "edits.white_balance");
            parsed.hdr.relativeTint = number(wb, "relative_tint", 0, -150, 150, "edits.white_balance");
        }
        if (effectiveSchema == 6 && edits.contains("tone")) {
            fields(edits.at("tone"), "edits.tone", {"contrast", "saturation", "highlights", "shadows"});
        }
        const bool allowV12 = effectiveSchema >= 16;
        readCommonEdits(edits, parsed, allowV12, false, hdrStateCurveEndpoints(processingVersion), sessionMode);
        if (edits.contains("geometry")) {
            readGeometry(edits.at("geometry"), parsed, true);
        }
        if (processingVersion < kHdrProcessingChannelCurvesVersion &&
            std::any_of(parsed.channelCurves.begin(), parsed.channelCurves.end(),
                [](const auto& curve) { return curve.mode == ToneCurveMode::Custom; })) {
            throw std::invalid_argument("HDR channel curves require schema_version 15");
        }
        if (edits.contains("look")) {
            const auto& look = edits.at("look");
            const std::string path = "edits.look";
            fields(look, path, {"path", "sha256", "strength"});
            if (!sessionMode) {
                parsed.lookPath = text(required(look, "path", path), path + ".path");
                parsed.hdr.lookSha256 = text(required(look, "sha256", path), path + ".sha256");
                if (!isLowerHex64(parsed.hdr.lookSha256)) {
                    throw std::invalid_argument(path + ".sha256 must be a lowercase SHA-256 digest");
                }
            } else {
                if (look.contains("path")) {
                    parsed.lookPath = optionalText(look.at("path"), path + ".path", true);
                }
                if (look.contains("sha256") && !look.at("sha256").is_null()) {
                    parsed.hdr.lookSha256 = optionalText(look.at("sha256"), path + ".sha256", true);
                    if (!parsed.hdr.lookSha256.empty() && !isLowerHex64(parsed.hdr.lookSha256)) {
                        throw std::invalid_argument(path + ".sha256 must be a lowercase SHA-256 digest");
                    }
                }
            }
            parsed.lookStrength = number(look, "strength", 1, 0, 2, path);
        }
        if (edits.contains("detail")) {
            const auto& detail = edits.at("detail");
            const std::string path = "edits.detail";
            fields(detail, path, {"sharpening", "clarity", "dehaze", "denoise"});
            parsed.hdr.sharpening = number(detail, "sharpening", 0, 0, 2, path);
            parsed.hdr.clarity = number(detail, "clarity", 0, -1, 1, path);
            parsed.hdr.dehaze = number(detail, "dehaze", 0, -1, 1, path);
            parsed.hdr.denoise = number(detail, "denoise", 0, 0, 1, path);
        }
        if (edits.contains("rendition")) {
            const auto& rendition = edits.at("rendition");
            const std::string path = "edits.rendition";
            fields(rendition, path, {"peak_limit_ev", "sdr_exposure_ev", "sdr_contrast", "sdr_saturation"});
            parsed.hdr.peakLimitEV = number(rendition, "peak_limit_ev", 0, 0, 6, path);
            parsed.hdr.sdrExposureEV = number(rendition, "sdr_exposure_ev", 0, -4, 4, path);
            parsed.hdr.sdrContrast = number(rendition, "sdr_contrast", 0, -1, 1, path);
            parsed.hdr.sdrSaturation = number(rendition, "sdr_saturation", 0, -1, 1, path);
        }
    }

    if (!sessionMode || root.contains("output")) {
        const auto& output = required(root, "output", "recipe");
        if (effectiveSchema >= 16)
            fields(output, "output", {"path", "format", "base_color", "jpeg_quality", "size", "output_sharpening"});
        else
            fields(output, "output", {"path", "format", "base_color", "jpeg_quality", "size"});

        if (!sessionMode) {
            parsed.outputPath = text(required(output, "path", "output"), "output.path");
        } else if (output.contains("path")) {
            parsed.outputPath = optionalText(output.at("path"), "output.path", true);
        }

        if (!sessionMode || output.contains("format")) {
            const auto format = text(required(output, "format", "output"), "output.format");
            parsed.hdr.hdrOutput = format == "hdr_jpeg";
            if (!parsed.hdr.hdrOutput && (effectiveSchema >= 14 || sessionMode)) {
                if (format == "jpeg") parsed.outputFormat = RenderOutputFormat::JPEG;
                else if (format == "png") parsed.outputFormat = RenderOutputFormat::PNG;
                else if (format == "dng") parsed.outputFormat = RenderOutputFormat::DNG;
                else throw std::invalid_argument("output.format must be hdr_jpeg, jpeg, png or dng");
            } else if (!parsed.hdr.hdrOutput) {
                throw std::invalid_argument("output.format must be hdr_jpeg for HDR recipes");
            }
        }

        if (!sessionMode || output.contains("base_color")) {
            const auto color = !parsed.hdr.hdrOutput && !output.contains("base_color") ? "srgb"
                : text(required(output, "base_color", "output"), "output.base_color");
            if (color == "srgb") parsed.hdr.baseColor = HdrBaseColor::Srgb;
            else if (color == "display_p3") parsed.hdr.baseColor = HdrBaseColor::DisplayP3;
            else throw std::invalid_argument("output.base_color must be srgb or display_p3");
        }
        if (output.contains("jpeg_quality"))
            parsed.jpegQuality = integer(output.at("jpeg_quality"), 1, 100, "output.jpeg_quality");
        if (effectiveSchema >= 16 && output.contains("output_sharpening")) {
            const auto os = text(output.at("output_sharpening"), "output.output_sharpening");
            if (os == "off") parsed.outputSharpening = OutputSharpening::Off;
            else if (os == "low") parsed.outputSharpening = OutputSharpening::Low;
            else if (os == "standard") parsed.outputSharpening = OutputSharpening::Standard;
            else if (os == "high") parsed.outputSharpening = OutputSharpening::High;
            else throw std::invalid_argument("output.output_sharpening must be off, low, standard or high");
        }
        if (output.contains("size")) {
            const auto& size = output.at("size");
            fields(size, "output.size", {"mode", "long_edge"});
            const auto mode = text(required(size, "mode", "output.size"), "output.size.mode");
            if (mode == "limit_long_edge")
                parsed.outputLongEdge = integer(required(size, "long_edge", "output.size"), 1, 65535, "output.size.long_edge");
            else if (mode != "native")
                throw std::invalid_argument("output.size.mode must be native or limit_long_edge");
            else if (size.contains("long_edge"))
                throw std::invalid_argument("output.size.long_edge requires limit_long_edge mode");
        }
        if (parsed.outputFormat == RenderOutputFormat::DNG &&
            parsed.exportColorSpace != ExportColorSpace::sRGB) {
            throw std::invalid_argument("output.color_space other than srgb is not supported for DNG output");
        }
    }

    return parsed;
}

void readSdrExposure(const Json& edits, uint32_t version, bool allowPreviewDisplay,
                     bool sessionMode, CanonicalEditState& parsed) {
    if (edits.contains("exposure")) {
        const auto& exposure = edits.at("exposure");
        fields(exposure, "edits.exposure", {"mode", "ev", "brightness"});
        if (exposure.contains("mode")) {
            parsed.exposureMode = parseRawExposureMode(
                text(exposure.at("mode"), "edits.exposure.mode"), allowPreviewDisplay);
        } else if (!sessionMode && !parsed.rasterInput) {
            throw std::invalid_argument(version >= kPreviewDisplaySchemaVersion
                ? "edits.exposure.mode is required for RAW inputs (use \"scene\", \"preview\", \"sensor\", or \"preview_display\")"
                : "edits.exposure.mode is required for RAW inputs (use \"scene\", \"preview\", or \"sensor\")");
        }
        parsed.exposureEv = number(exposure, "ev", 0, -20, 20, "edits.exposure");
        parsed.brightness = number(exposure, "brightness", 1, std::numeric_limits<float>::min(),
                                   std::numeric_limits<float>::max(), "edits.exposure");
    } else if (!sessionMode && !parsed.rasterInput) {
        throw std::invalid_argument(version >= kPreviewDisplaySchemaVersion
            ? "edits.exposure is required for RAW inputs (e.g. {\"mode\":\"preview_display\"} or {\"mode\":\"scene\"})"
            : "edits.exposure is required for RAW inputs (e.g. {\"mode\":\"scene\"}, {\"mode\":\"preview\"}, or {\"mode\":\"sensor\"})");
    }
}

CanonicalEditState parseSdrState(
    const Json& root,
    uint32_t version,
    const EditStateParseOptions& options
) {
    const bool sessionMode = options.mode == RecipeParseMode::SessionState;
    if (sessionMode) {
        fields(root, "recipe", {"schema_version", "processing", "x3f_mode", "raw_detail", "input", "edits", "output", "master_recipe", "ai_denoise_blend", "ai_denoise_mode"});
    } else if (version >= 23) {
        fields(root, "recipe", {"schema_version", "processing", "x3f_mode", "raw_detail", "input", "edits", "output"});
    } else if (version == 7 || version >= 17) {
        fields(root, "recipe", {"schema_version", "processing", "x3f_mode", "input", "edits", "output"});
    } else if (version >= 5) {
        fields(root, "recipe", {"schema_version", "processing", "input", "edits", "output"});
    } else {
        fields(root, "recipe", {"schema_version", "input", "edits", "output"});
    }

    CanonicalEditState parsed;
    parsed.isHdr = false;
    parsed.schemaVersion = version;

    if ((version == 7 && !sessionMode) || (root.contains("x3f_mode") && (sessionMode || version == 7 || version >= 17))) {
        const auto mode = sessionMode
            ? text(root.at("x3f_mode"), "x3f_mode")
            : text(required(root, "x3f_mode", "recipe"), "x3f_mode");
        if (mode == "normal-v1") parsed.x3fMode = X3fMode::Normal;
        else if (mode != "legacy") throw std::invalid_argument("Unsupported x3f_mode");
    }

    if (root.contains("processing") || (!sessionMode && version >= 5)) {
        const auto& processing = required(root, "processing", "recipe");
        fields(processing, "processing", {"family", "version", "quality"});
        if (text(required(processing, "family", "processing"), "processing.family") != "rawlab")
            throw std::invalid_argument("Unsupported processing.family");
        if (!sessionMode || processing.contains("quality")) {
            if (text(required(processing, "quality", "processing"), "processing.quality") != "standard")
                throw std::invalid_argument("Unsupported processing.quality");
        }
        parsed.processingVersion = static_cast<ProcessingVersion>(
            integer(required(processing, "version", "processing"), 1, 5, "processing.version"));
        parsed.wavelet.processingVersion = parsed.processingVersion;
    }

    if (!sessionMode || root.contains("input")) {
        const auto& input = required(root, "input", "recipe");
        if (version >= 4 || sessionMode) fields(input, "input", {"path", "type"});
        else fields(input, "input", {"path"});
        if (!sessionMode) {
            parsed.inputPath = text(required(input, "path", "input"), "input.path");
        } else if (input.contains("path")) {
            parsed.inputPath = optionalText(input.at("path"), "input.path", true);
        }
        if (input.contains("type")) {
            const auto type = text(input.at("type"), "input.type");
            if (type == "raster") parsed.rasterInput = true;
            else if (type != "raw") throw std::invalid_argument("input.type must be raw or raster");
        }
    }

    if (!sessionMode && version == 7 && parsed.rasterInput)
        throw std::invalid_argument("schema_version 7 requires an X3F raw input");
    if ((version >= 17 || sessionMode) && parsed.rasterInput && root.contains("x3f_mode"))
        throw std::invalid_argument("x3f_mode requires a raw input");

    if (parsed.rasterInput) {
        // 普通照片只有 sensor 一种曝光基准，省略 edits.exposure 或 mode 时默认 sensor / 0 EV。
        parsed.exposureMode = RawExposureMode::Sensor;
    }

    const bool allowV12 = version >= 17 || sessionMode;
    const bool allowV14 = version >= 20 || sessionMode;
    const bool allowAnalog = version >= 21 || sessionMode;
    const bool allowV16 = version >= 22 || sessionMode;
    const bool allowInputProfile = version >= 25 || sessionMode;
    const bool allowNegativeScan = version >= 26 || sessionMode;
    if (!sessionMode || root.contains("edits")) {
        const auto& edits = required(root, "edits", "recipe");
        if (sessionMode) {
            fields(edits, "edits", {
                "exposure", "white_balance", "look", "geometry", "tone", "color",
                "color_grading", "detail", "hsl", "effects", "denoise", "lens_correction",
                "local_masks", "spot_heal", "ai_denoise_blend", "ai_denoise_mode", "master_recipe",
                "optical_diffusion", "film_emulsion", "input_profile", "capture_sharpening"
            });
        } else if (version == 1) {
            fields(edits, "edits", {"exposure", "white_balance", "look"});
        } else if (version < 4) {
            fields(edits, "edits", {"exposure", "white_balance", "look", "geometry"});
        } else if (version == 4) {
            fields(edits, "edits", {"exposure", "white_balance", "look", "geometry", "tone", "detail", "hsl", "effects", "denoise", "lens_correction"});
        } else if (version >= 27) {
            fields(edits, "edits", {"exposure", "white_balance", "look", "geometry", "tone", "color", "color_grading", "detail", "hsl", "effects", "denoise", "lens_correction", "local_masks", "spot_heal", "optical_diffusion", "film_emulsion", "input_profile", "capture_sharpening"});
        } else if (version >= 25) {
            fields(edits, "edits", {"exposure", "white_balance", "look", "geometry", "tone", "color", "color_grading", "detail", "hsl", "effects", "denoise", "lens_correction", "local_masks", "spot_heal", "optical_diffusion", "film_emulsion", "input_profile"});
        } else if (version >= 22) {
            fields(edits, "edits", {"exposure", "white_balance", "look", "geometry", "tone", "color", "color_grading", "detail", "hsl", "effects", "denoise", "lens_correction", "local_masks", "spot_heal", "optical_diffusion", "film_emulsion"});
        } else if (version == 21) {
            fields(edits, "edits", {"exposure", "white_balance", "look", "geometry", "tone", "color", "color_grading", "detail", "hsl", "effects", "denoise", "lens_correction", "optical_diffusion", "film_emulsion"});
        } else {
            fields(edits, "edits", {"exposure", "white_balance", "look", "geometry", "tone", "color", "color_grading", "detail", "hsl", "effects", "denoise", "lens_correction"});
        }

        if (version >= 4 || sessionMode) {
            readCommonEdits(edits, parsed, allowV12, allowV14,
                version >= 18 ? ToneCurveEndpoints::Free : allowV12 ? ToneCurveEndpoints::FreeY : ToneCurveEndpoints::Pinned,
                sessionMode);
        }

        readSdrExposure(edits, version, version >= kPreviewDisplaySchemaVersion || !root.contains("schema_version"),
                        sessionMode, parsed);

        if (edits.contains("white_balance")) {
            const auto& wb = edits.at("white_balance");
            if (allowV12)
                fields(wb, "edits.white_balance", {"mode", "temperature_kelvin", "tint", "relative_temperature", "relative_tint"});
            else
                fields(wb, "edits.white_balance", {"mode", "temperature_kelvin", "tint"});
            const auto wbMode = text(required(wb, "mode", "edits.white_balance"), "edits.white_balance.mode");
            if (parsed.rasterInput) {
                if (wbMode == "none") {
                    parsed.whiteBalanceMode = RenderWhiteBalanceMode::Camera;
                } else if (allowV12 && wbMode == "relative") {
                    parsed.whiteBalanceMode = RenderWhiteBalanceMode::Relative;
                    parsed.temperatureKelvin = number(wb, "relative_temperature", 6500, 2000, 50000, "edits.white_balance");
                    parsed.tint = number(wb, "relative_tint", 0, -150, 150, "edits.white_balance");
                } else {
                    throw std::invalid_argument(allowV12
                        ? "Raster edits.white_balance.mode must be none or relative"
                        : "Raster edits.white_balance.mode must be none");
                }
            } else {
                if (wbMode == "camera") parsed.whiteBalanceMode = RenderWhiteBalanceMode::Camera;
                else if (wbMode == "auto") parsed.whiteBalanceMode = RenderWhiteBalanceMode::Auto;
                else if (wbMode == "temperature") {
                    parsed.whiteBalanceMode = RenderWhiteBalanceMode::Temperature;
                    required(wb, "temperature_kelvin", "edits.white_balance");
                    parsed.temperatureKelvin = number(wb, "temperature_kelvin", 6500, 2000, 50000, "edits.white_balance");
                    parsed.tint = number(wb, "tint", 0, -150, 150, "edits.white_balance");
                } else {
                    throw std::invalid_argument("edits.white_balance.mode must be camera, auto or temperature");
                }
            }
            if (wbMode != "temperature" && (wb.contains("temperature_kelvin") || wb.contains("tint")))
                throw std::invalid_argument("Kelvin/tint require edits.white_balance.mode=temperature");
            if (wbMode != "relative" && (wb.contains("relative_temperature") || wb.contains("relative_tint")))
                throw std::invalid_argument("relative_temperature/relative_tint require edits.white_balance.mode=relative");
        }

        if (edits.contains("look")) {
            const auto& look = edits.at("look");
            fields(look, "edits.look", {"path", "strength"});
            if (!sessionMode) {
                const auto& path = required(look, "path", "edits.look");
                if (!path.is_null()) parsed.lookPath = text(path, "edits.look.path");
            } else if (look.contains("path")) {
                parsed.lookPath = optionalText(look.at("path"), "edits.look.path", true);
            }
            parsed.lookStrength = number(look, "strength", 1, 0, version >= 4 || sessionMode ? 2 : 1, "edits.look");
        }

        if (edits.contains("geometry")) {
            readGeometry(edits.at("geometry"), parsed, version != 2);
        }
        if (allowInputProfile && edits.contains("input_profile") && !edits.at("input_profile").is_null()) {
            const auto& ip = edits.at("input_profile");
            fields(ip, "edits.input_profile", {
                "source", "path", "sha256", "profile_name", "unique_camera_model",
                "dng_profile_index", "hue_sat_map", "look_table", "tone_curve"
            });
            const auto src = text(required(ip, "source", "edits.input_profile"), "edits.input_profile.source");
            CanonicalInputProfile parsedIp{};
            if (src == "dcp_file") {
                parsedIp.source = CanonicalInputProfileSource::DcpFile;
                parsedIp.path = text(required(ip, "path", "edits.input_profile"), "edits.input_profile.path");
                parsedIp.sha256 = text(required(ip, "sha256", "edits.input_profile"), "edits.input_profile.sha256");
                if (!isLowerHex64(parsedIp.sha256)) {
                    throw std::invalid_argument("edits.input_profile.sha256 must be a lowercase SHA-256 digest");
                }
                if (ip.contains("dng_profile_index") && !ip.at("dng_profile_index").is_null()) {
                    throw std::invalid_argument("edits.input_profile.dng_profile_index is only valid for dng_embedded");
                }
            } else if (src == "dng_embedded") {
                parsedIp.source = CanonicalInputProfileSource::DngEmbedded;
                if (ip.contains("path") && !ip.at("path").is_null()) {
                    throw std::invalid_argument("edits.input_profile.path is only valid for dcp_file");
                }
                parsedIp.dngProfileIndex = integer(
                    required(ip, "dng_profile_index", "edits.input_profile"),
                    0, 1024, "edits.input_profile.dng_profile_index");
                if (ip.contains("sha256") && !ip.at("sha256").is_null()) {
                    parsedIp.sha256 = text(ip.at("sha256"), "edits.input_profile.sha256");
                    if (!isLowerHex64(parsedIp.sha256)) {
                        throw std::invalid_argument("edits.input_profile.sha256 must be a lowercase SHA-256 digest");
                    }
                }
            } else {
                throw std::invalid_argument("edits.input_profile.source must be dcp_file or dng_embedded");
            }
            if (ip.contains("profile_name") && !ip.at("profile_name").is_null()) {
                parsedIp.profileName = optionalText(ip.at("profile_name"), "edits.input_profile.profile_name", sessionMode);
            }
            if (ip.contains("unique_camera_model") && !ip.at("unique_camera_model").is_null()) {
                parsedIp.uniqueCameraModel = optionalText(ip.at("unique_camera_model"), "edits.input_profile.unique_camera_model", sessionMode);
            }
            if (ip.contains("hue_sat_map")) {
                if (!ip.at("hue_sat_map").is_boolean()) throw std::invalid_argument("edits.input_profile.hue_sat_map must be a boolean");
                parsedIp.hueSatMap = ip.at("hue_sat_map").get<bool>();
            }
            if (ip.contains("look_table")) {
                if (!ip.at("look_table").is_boolean()) throw std::invalid_argument("edits.input_profile.look_table must be a boolean");
                parsedIp.lookTable = ip.at("look_table").get<bool>();
            }
            if (ip.contains("tone_curve")) {
                if (!ip.at("tone_curve").is_boolean()) throw std::invalid_argument("edits.input_profile.tone_curve must be a boolean");
                parsedIp.toneCurve = ip.at("tone_curve").get<bool>();
            }
            if (!usesFrontEndV4(parsed.processingVersion)) {
                throw std::invalid_argument("edits.input_profile requires processing version >= 4");
            }
            if (parsed.rasterInput) {
                throw std::invalid_argument("edits.input_profile requires a raw input");
            }
            if (parsed.x3fMode == X3fMode::Normal) {
                throw std::invalid_argument("edits.input_profile is not supported with normal-v1 x3f_mode");
            }
            parsed.inputProfile = std::move(parsedIp);
        }
        if (allowAnalog && edits.contains("optical_diffusion")) {
            const auto& diff = edits.at("optical_diffusion");
            fields(diff, "edits.optical_diffusion", {
                "enabled", "family", "preset", "intensity", "focal_mm",
                "edge_mode", "edge_gain", "highlight_boost_ev", "highlight_recovery"
            });
            const auto& enabledNode = required(diff, "enabled", "edits.optical_diffusion");
            if (!enabledNode.is_boolean()) {
                throw std::invalid_argument("edits.optical_diffusion.enabled must be a boolean");
            }
            if (diff.contains("family")) (void)text(diff.at("family"), "edits.optical_diffusion.family");
            if (diff.contains("preset")) (void)text(diff.at("preset"), "edits.optical_diffusion.preset");
            (void)number(diff, "intensity", 1.0f, 0.0, 3.0, "edits.optical_diffusion");
            if (diff.contains("focal_mm") && !diff.at("focal_mm").is_null()) {
                (void)number(diff, "focal_mm", 50.0f, 12.0, 300.0, "edits.optical_diffusion");
            }
            if (diff.contains("edge_mode")) {
                const auto mode = text(diff.at("edge_mode"), "edits.optical_diffusion.edge_mode");
                if (mode != "mirrored" && mode != "repeated" && mode != "vignette") {
                    throw std::invalid_argument("edits.optical_diffusion.edge_mode is invalid");
                }
            }
            (void)number(diff, "edge_gain", 1.0f, 0.0, 3.0, "edits.optical_diffusion");
            (void)number(diff, "highlight_boost_ev", 0.0f, 0.0, 4.0, "edits.optical_diffusion");
            if (diff.contains("highlight_recovery")) {
                const auto& hr = diff.at("highlight_recovery");
                fields(hr, "edits.optical_diffusion.highlight_recovery", {
                    "enabled", "radius", "saturation", "clip_start"
                });
                (void)boolean(hr, "enabled", "edits.optical_diffusion.highlight_recovery");
                (void)number(hr, "radius", 8.0f, 1.0, 32.0, "edits.optical_diffusion.highlight_recovery");
                (void)number(hr, "saturation", 2.0f, 0.0, 3.0, "edits.optical_diffusion.highlight_recovery");
                (void)number(hr, "clip_start", 0.95f, 0.5, 8.0, "edits.optical_diffusion.highlight_recovery");
            }
            parsed.analog.diffusionPresent = true;
            parsed.analog.diffusionEnabled = enabledNode.get<bool>();
            parsed.analog.diffusionJson = diff.dump();
            if (!parsed.analog.valid()) throw std::invalid_argument("edits.optical_diffusion is invalid");
        }
        if (allowAnalog && edits.contains("film_emulsion")) {
            const auto& film = edits.at("film_emulsion");
            if (allowNegativeScan) {
                fields(film, "edits.film_emulsion", {
                    "enabled", "stock", "print_profile", "format", "strength",
                    "exposure_ev", "halation", "grain", "lab", "acutance",
                    "output_mode", "negative_scan"
                });
            } else {
                fields(film, "edits.film_emulsion", {
                    "enabled", "stock", "print_profile", "format", "strength",
                    "exposure_ev", "halation", "grain", "lab", "acutance"
                });
            }
            const auto& enabledNode = required(film, "enabled", "edits.film_emulsion");
            if (!enabledNode.is_boolean()) {
                throw std::invalid_argument("edits.film_emulsion.enabled must be a boolean");
            }
            if (film.contains("stock")) (void)text(film.at("stock"), "edits.film_emulsion.stock");
            if (film.contains("print_profile")) (void)text(film.at("print_profile"), "edits.film_emulsion.print_profile");
            if (film.contains("format")) {
                const auto fmt = text(film.at("format"), "edits.film_emulsion.format");
                if (fmt != "8mm" && fmt != "16mm" && fmt != "35mm" && fmt != "135" &&
                    fmt != "120" && fmt != "645" && fmt != "65mm" && fmt != "6x7" && fmt != "4x5") {
                    throw std::invalid_argument("edits.film_emulsion.format is invalid");
                }
            }
            (void)number(film, "strength", 1.0f, 0.0, 1.0, "edits.film_emulsion");
            (void)number(film, "exposure_ev", 0.0f, -4.0, 4.0, "edits.film_emulsion");
            if (film.contains("halation")) {
                const auto& hal = film.at("halation");
                fields(hal, "edits.film_emulsion.halation", {
                    "enabled", "amount", "threshold_ev", "radius_scale", "amber_ratio"
                });
                (void)boolean(hal, "enabled", "edits.film_emulsion.halation");
                (void)number(hal, "amount", 0.65f, 0.0, 2.5, "edits.film_emulsion.halation");
                (void)number(hal, "threshold_ev", 1.6f, -1.0, 5.0, "edits.film_emulsion.halation");
                (void)number(hal, "radius_scale", 1.0f, 0.25, 4.0, "edits.film_emulsion.halation");
                (void)number(hal, "amber_ratio", 0.26f, 0.0, 1.0, "edits.film_emulsion.halation");
            }
            if (film.contains("grain")) {
                const auto& grain = film.at("grain");
                fields(grain, "edits.film_emulsion.grain", {
                    "enabled", "amount", "iso", "chroma_coupling", "exposure_coupling", "seed"
                });
                (void)boolean(grain, "enabled", "edits.film_emulsion.grain");
                (void)number(grain, "amount", 1.0f, 0.0, 2.5, "edits.film_emulsion.grain");
                if (grain.contains("iso") && !grain.at("iso").is_null()) {
                    (void)number(grain, "iso", 0.0f, 0.0, 6400.0, "edits.film_emulsion.grain");
                }
                if (grain.contains("chroma_coupling") && !grain.at("chroma_coupling").is_null()) {
                    (void)number(grain, "chroma_coupling", 0.0f, 0.0, 1.0, "edits.film_emulsion.grain");
                }
                (void)number(grain, "exposure_coupling", 1.0f, 0.0, 2.0, "edits.film_emulsion.grain");
                if (grain.contains("seed") && !grain.at("seed").is_null()) {
                    (void)integer(grain.at("seed"), 0u, std::numeric_limits<uint32_t>::max(), "edits.film_emulsion.grain.seed");
                }
            }
            if (film.contains("lab")) {
                const auto& lab = film.at("lab");
                fields(lab, "edits.film_emulsion.lab", {"vibrance", "density", "separation"});
                (void)number(lab, "vibrance", 0.0f, -1.0, 1.0, "edits.film_emulsion.lab");
                (void)number(lab, "density", 0.0f, -1.0, 1.0, "edits.film_emulsion.lab");
                (void)number(lab, "separation", 0.0f, -1.0, 1.0, "edits.film_emulsion.lab");
            }
            if (film.contains("acutance")) {
                const auto& acu = film.at("acutance");
                fields(acu, "edits.film_emulsion.acutance", {"enabled", "amount", "radius", "ringing"});
                (void)boolean(acu, "enabled", "edits.film_emulsion.acutance");
                (void)number(acu, "amount", 0.25f, 0.0, 1.5, "edits.film_emulsion.acutance");
                (void)number(acu, "radius", 1.5f, 0.4, 6.0, "edits.film_emulsion.acutance");
                (void)number(acu, "ringing", 0.25f, 0.0, 1.0, "edits.film_emulsion.acutance");
            }
            if (allowNegativeScan && film.contains("output_mode")) {
                const auto om = text(film.at("output_mode"), "edits.film_emulsion.output_mode");
                if (om != "print" && om != "negative_scan") {
                    throw std::invalid_argument("edits.film_emulsion.output_mode is invalid");
                }
            }
            if (allowNegativeScan && film.contains("negative_scan")) {
                const auto& ns = film.at("negative_scan");
                fields(ns, "edits.film_emulsion.negative_scan", {
                    "red_nm", "green_nm", "blue_nm", "bandwidth_nm",
                    "auto_wb", "exposure_ev", "contrast", "cyan", "magenta", "yellow"
                });
                (void)number(ns, "red_nm", 650.0f, 590.0, 700.0, "edits.film_emulsion.negative_scan");
                (void)number(ns, "green_nm", 545.0f, 500.0, 590.0, "edits.film_emulsion.negative_scan");
                (void)number(ns, "blue_nm", 450.0f, 410.0, 495.0, "edits.film_emulsion.negative_scan");
                (void)number(ns, "bandwidth_nm", 40.0f, 10.0, 100.0, "edits.film_emulsion.negative_scan");
                if (ns.contains("auto_wb")) {
                    const auto awb = text(ns.at("auto_wb"), "edits.film_emulsion.negative_scan.auto_wb");
                    if (awb != "off" && awb != "smaller_cast") {
                        throw std::invalid_argument("edits.film_emulsion.negative_scan.auto_wb is invalid");
                    }
                }
                (void)number(ns, "exposure_ev", 0.0f, -4.0, 4.0, "edits.film_emulsion.negative_scan");
                (void)number(ns, "contrast", 1.0f, 0.5, 2.0, "edits.film_emulsion.negative_scan");
                (void)number(ns, "cyan", 0.0f, -1.0, 1.0, "edits.film_emulsion.negative_scan");
                (void)number(ns, "magenta", 0.0f, -1.0, 1.0, "edits.film_emulsion.negative_scan");
                (void)number(ns, "yellow", 0.0f, -1.0, 1.0, "edits.film_emulsion.negative_scan");
            }
            parsed.analog.filmPresent = true;
            parsed.analog.filmEnabled = enabledNode.get<bool>();
            parsed.analog.filmJson = film.dump();
            if (!parsed.analog.valid()) throw std::invalid_argument("edits.film_emulsion is invalid");
        }

        if (allowV16 && edits.contains("local_masks")) {
            // 声明了版本号就必须到 28；没写版本号的会话 JSON 不受限。
            readLocalMasks(edits.at("local_masks"), version >= kRasterMaskSchemaVersion || !root.contains("schema_version"), parsed.localMasks);
        }
        if (allowV16 && edits.contains("spot_heal")) {
            readSpotHeal(edits.at("spot_heal"), parsed.spotHeal);
        }

        if (sessionMode && edits.contains("ai_denoise_blend")) {
            parsed.aiDenoiseBlend = number(edits, "ai_denoise_blend", 1.0f, 0.0, 1.0, "edits");
            parsed.hasAiDenoiseBlend = true;
        }
        if (sessionMode && edits.contains("ai_denoise_mode")) {
            const auto& v = edits.at("ai_denoise_mode");
            if (!v.is_string()) throw std::invalid_argument("edits.ai_denoise_mode must be a string");
            const auto mode = v.get<std::string>();
            if (mode == "fast") parsed.aiDenoiseMode = 0;
            else if (mode == "quality") parsed.aiDenoiseMode = 1;
            else throw std::invalid_argument("Unsupported edits.ai_denoise_mode");
            parsed.hasAiDenoiseMode = true;
        }
        if (sessionMode && edits.contains("master_recipe")) {
            readMasterRecipeWb(edits.at("master_recipe"), "edits.master_recipe", parsed.masterRecipe);
        }
    }
    parseSdrCaptureSharpeningJson(
        root,
        (root.contains("edits") && root.at("edits").is_object()) ? &root.at("edits") : nullptr,
        version >= 27 || sessionMode,
        parsed);

    if (sessionMode && root.contains("ai_denoise_blend")) {
        if (parsed.hasAiDenoiseBlend) {
            throw std::invalid_argument("Cannot specify both edits.ai_denoise_blend and top-level ai_denoise_blend");
        }
        parsed.aiDenoiseBlend = number(root, "ai_denoise_blend", 1.0f, 0.0, 1.0, "recipe");
        parsed.hasAiDenoiseBlend = true;
    }
    if (sessionMode && root.contains("ai_denoise_mode")) {
        if (parsed.hasAiDenoiseMode) {
            throw std::invalid_argument("Cannot specify both edits.ai_denoise_mode and top-level ai_denoise_mode");
        }
        const auto& v = root.at("ai_denoise_mode");
        if (!v.is_string()) throw std::invalid_argument("recipe.ai_denoise_mode must be a string");
        const auto mode = v.get<std::string>();
        if (mode == "fast") parsed.aiDenoiseMode = 0;
        else if (mode == "quality") parsed.aiDenoiseMode = 1;
        else throw std::invalid_argument("Unsupported recipe.ai_denoise_mode");
        parsed.hasAiDenoiseMode = true;
    }
    if (sessionMode && root.contains("master_recipe")) {
        if (root.contains("edits") && root.at("edits").contains("master_recipe")) {
            throw std::invalid_argument("Cannot specify both edits.master_recipe and top-level master_recipe");
        }
        readMasterRecipeWb(root.at("master_recipe"), "master_recipe", parsed.masterRecipe);
    }

    if (parsed.rasterInput) {
        const bool badExposureOrRawNr = parsed.exposureMode != RawExposureMode::Sensor || parsed.rawNoiseReduction != 0;
        const bool activeLens = parsed.lensDistortion || parsed.lensTca || parsed.lensVignetting || !parsed.lensProfileId.empty();
        if (badExposureOrRawNr || (!options.allowRasterLensCorrection && activeLens))
            throw std::invalid_argument("Raster inputs require sensor exposure mode and disabled RAW denoise/lens correction");
    }

    if (!sessionMode || root.contains("output")) {
        const auto& output = required(root, "output", "recipe");
        const bool allowV24Output = sessionMode || version >= 24;
        if (allowV24Output)
            fields(output, "output", {"path", "format", "jpeg_quality", "size", "output_sharpening", "tiff_compression", "color_space"});
        else if (allowV12)
            fields(output, "output", {"path", "format", "jpeg_quality", "size", "output_sharpening"});
        else
            fields(output, "output", {"path", "format", "jpeg_quality", "size"});

        if (!sessionMode) {
            parsed.outputPath = text(required(output, "path", "output"), "output.path");
        } else if (output.contains("path")) {
            parsed.outputPath = optionalText(output.at("path"), "output.path", true);
        }
        if (!sessionMode || output.contains("format")) {
            const auto format = text(required(output, "format", "output"), "output.format");
            if (format == "jpeg") parsed.outputFormat = RenderOutputFormat::JPEG;
            else if (format == "png") parsed.outputFormat = RenderOutputFormat::PNG;
            else if (format == "dng") parsed.outputFormat = RenderOutputFormat::DNG;
            else if (format == "tiff" || format == "tif") {
                if (!allowV24Output) {
                    throw std::invalid_argument("output.format tiff requires schema_version 24");
                }
                parsed.outputFormat = RenderOutputFormat::TIFF;
            } else {
                throw std::invalid_argument("output.format must be jpeg, png, dng or tiff");
            }
        }
        if (output.contains("tiff_compression")) {
            if (!allowV24Output) {
                throw std::invalid_argument("output.tiff_compression requires schema_version 24");
            }
            const auto comp = text(output.at("tiff_compression"), "output.tiff_compression");
            if (comp == "deflate" || comp == "zip") parsed.tiffCompression = TiffCompression::Deflate;
            else if (comp == "lzw") parsed.tiffCompression = TiffCompression::Lzw;
            else throw std::invalid_argument("output.tiff_compression must be deflate, zip or lzw");
        }
        if (output.contains("color_space")) {
            if (!allowV24Output) {
                throw std::invalid_argument("output.color_space requires schema_version 24");
            }
            const auto cs = text(output.at("color_space"), "output.color_space");
            ExportColorSpace parsedCs = ExportColorSpace::sRGB;
            if (!parseExportColorSpace(cs, parsedCs)) {
                throw std::invalid_argument("output.color_space must be srgb, display_p3, adobe_rgb or prophoto_rgb");
            }
            parsed.exportColorSpace = parsedCs;
        }
        if (output.contains("jpeg_quality"))
            parsed.jpegQuality = integer(output.at("jpeg_quality"), 1, 100, "output.jpeg_quality");
        if (output.contains("output_sharpening")) {
            const auto os = text(output.at("output_sharpening"), "output.output_sharpening");
            if (os == "off") parsed.outputSharpening = OutputSharpening::Off;
            else if (os == "low") parsed.outputSharpening = OutputSharpening::Low;
            else if (os == "standard") parsed.outputSharpening = OutputSharpening::Standard;
            else if (os == "high") parsed.outputSharpening = OutputSharpening::High;
            else throw std::invalid_argument("output.output_sharpening must be off, low, standard or high");
        }
        if (output.contains("size")) {
            const auto& size = output.at("size");
            fields(size, "output.size", {"mode", "long_edge"});
            const auto sizeMode = text(required(size, "mode", "output.size"), "output.size.mode");
            if (sizeMode == "limit_long_edge")
                parsed.outputLongEdge = integer(required(size, "long_edge", "output.size"), 1,
                    std::numeric_limits<uint32_t>::max(), "output.size.long_edge");
            else if (sizeMode != "native")
                throw std::invalid_argument("output.size.mode must be native or limit_long_edge");
            else if (size.contains("long_edge"))
                throw std::invalid_argument("output.size.long_edge requires limit_long_edge mode");
        }
        if (parsed.outputFormat == RenderOutputFormat::DNG &&
            parsed.exportColorSpace != ExportColorSpace::sRGB) {
            throw std::invalid_argument("output.color_space other than srgb is not supported for DNG output");
        }
    }

    return parsed;
}

}

bool parseCanonicalEditState(
    const std::string& document,
    CanonicalEditState& out,
    std::string& error,
    const EditStateParseOptions& options
) {
    try {
        if (document.size() > kMaxEditRecipeBytes) throw std::invalid_argument("Recipe exceeds 8 MiB");
        if (document.find('\0') != std::string::npos) throw std::invalid_argument("Recipe contains a literal NUL");
        std::vector<std::set<std::string>> objectKeys;
        auto checkKeys = [&](int depth, Json::parse_event_t event, Json& value) {
            if (depth > 16) throw std::invalid_argument("Recipe nesting exceeds 16 levels");
            if (event == Json::parse_event_t::object_start) objectKeys.emplace_back();
            if (event == Json::parse_event_t::object_end) objectKeys.pop_back();
            if (event == Json::parse_event_t::key && !objectKeys.back().insert(value.get<std::string>()).second)
                throw std::invalid_argument("Duplicate key: " + value.get<std::string>());
            return true;
        };
        const auto root = Json::parse(document, checkKeys);
        if (!root.is_object()) throw std::invalid_argument("recipe must be an object");

        const bool sessionMode = options.mode == RecipeParseMode::SessionState;
        const bool explicitSchema = root.contains("schema_version");
        if (!sessionMode && !explicitSchema) {
            required(root, "schema_version", "recipe");
        }

        bool isHdrFamily = false;
        uint32_t version = 0;
        if (explicitSchema) {
            version = integer(root.at("schema_version"), 1, std::numeric_limits<uint32_t>::max(), "schema_version");
            const uint32_t hdrVer = hdrProcessingVersionForSchema(version);
            if (hdrVer != 0) {
                isHdrFamily = true;
            } else if (version != 17 && version != 18 && version != 20 && version != 21 && version != 22 &&
                       version != 23 && version != 24 && version != 25 && version != 26 && version != 27 && version != 28 && version != 29 &&
                       (version < 1 || version > 7)) {
                throw std::invalid_argument("Unsupported schema_version: " + std::to_string(version));
            }
        } else {
            if (root.contains("processing") && root.at("processing").is_object() &&
                root.at("processing").contains("family") && root.at("processing").at("family").is_string()) {
                const auto fam = root.at("processing").at("family").get<std::string>();
                if (fam == "rawlab_hdr") isHdrFamily = true;
                else if (fam != "rawlab") throw std::invalid_argument("Unsupported processing.family");
            } else if (sessionMode && (root.contains("camera_development") ||
                       (root.contains("input") && root.at("input").is_object() &&
                        ((root.at("input").contains("camera_development") &&
                          root.at("input").at("camera_development").is_object()) ||
                         (root.at("input").contains("type") && root.at("input").at("type") == "hdr_raster"))))) {
                isHdrFamily = true;
            }
            version = isHdrFamily ? 16u : 17u;
        }

        CanonicalEditState parsed = isHdrFamily
            ? parseHdrState(root, version, explicitSchema, sessionMode)
            : parseSdrState(root, version, options);
        out = std::move(parsed);
        error.clear();
        return true;
    } catch (const Json::exception& exception) {
        error = exception.what();
    } catch (const std::invalid_argument& exception) {
        error = exception.what();
    }
    return false;
}

bool parseCanonicalSdrRecipe(
    const std::string& document,
    CanonicalSdrRecipe& out,
    std::string& error,
    bool allowRasterLensCorrection
) {
    CanonicalEditState state;
    if (!parseCanonicalEditState(document, state, error, {RecipeParseMode::FileRecipe, allowRasterLensCorrection})) {
        return false;
    }
    if (state.isHdr) {
        error = "Unsupported schema_version: " + std::to_string(state.schemaVersion);
        return false;
    }
    out = state.toCanonicalSdrRecipe();
    return true;
}

}
