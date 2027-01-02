#pragma once

#include "domain/recipe/edit_recipe_internal.h"
#include "domain/recipe/local_masks_recipe.h"
#include "domain/recipe/params_binary_tlv.h"
#include "nlohmann/json.hpp"
#include "sony2fuji/edit_recipe.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace sony2fuji {
namespace recipe_detail {

inline ToneCurveAlgorithm toCoreCurveAlgorithm(EditToneCurveAlgorithm a) {
    if (a == EditToneCurveAlgorithm::PerChannel) return ToneCurveAlgorithm::PerChannel;
    if (a == EditToneCurveAlgorithm::HuePreserving) return ToneCurveAlgorithm::HuePreserving;
    throw std::invalid_argument("Unsupported EditToneCurveAlgorithm");
}

inline EditToneCurveAlgorithm toEditCurveAlgorithm(ToneCurveAlgorithm a) noexcept {
    return a == ToneCurveAlgorithm::HuePreserving
        ? EditToneCurveAlgorithm::HuePreserving
        : EditToneCurveAlgorithm::PerChannel;
}

inline bool isFiniteToneCurveJsonNumber(const nlohmann::json& v) noexcept {
    return v.is_number() && std::isfinite(v.get<double>());
}

inline bool isNeutralToneCurveShapeJson(const nlohmann::json& s) noexcept {
    if (!s.is_object()) return true;
    if (s.value("mode", std::string("legacy")) != "legacy") return false;
    return !s.contains("points") || !s.at("points").is_array() || s.at("points").empty();
}

inline bool isNeutralParametricCurveJson(const nlohmann::json& p, double tol = 0.0) noexcept {
    if (!p.is_object()) return true;
    return std::abs(p.value("highlights", 0.0)) <= tol &&
           std::abs(p.value("lights", 0.0)) <= tol &&
           std::abs(p.value("darks", 0.0)) <= tol &&
           std::abs(p.value("shadows", 0.0)) <= tol &&
           std::abs(p.value("split_shadow", 0.25) - 0.25) <= tol &&
           std::abs(p.value("split_midtone", 0.50) - 0.50) <= tol &&
           std::abs(p.value("split_highlight", 0.75) - 0.75) <= tol;
}

inline ToneCurveAlgorithm parseToneCurveAlgorithmJson(
    const nlohmann::json& val,
    const std::string& fieldName
) {
    if (!val.is_string()) {
        throw std::invalid_argument(fieldName + " must be 'per_channel' or 'hue_preserving'");
    }
    const std::string s = val.get<std::string>();
    if (s == "per_channel") return ToneCurveAlgorithm::PerChannel;
    if (s == "hue_preserving") return ToneCurveAlgorithm::HuePreserving;
    throw std::invalid_argument(fieldName + " must be 'per_channel' or 'hue_preserving'");
}

inline nlohmann::json validateToneCurveShapeJson(
    const nlohmann::json& obj,
    const std::string& fieldName,
    ToneCurveAlgorithm algorithm
) {
    if (!obj.is_object() || obj.size() != 2 || !obj.contains("mode") || !obj.contains("points")) {
        throw std::invalid_argument(fieldName + " must contain exactly mode and points");
    }
    if (!obj.at("mode").is_string()) {
        throw std::invalid_argument(fieldName + ".mode must be legacy or custom");
    }
    const std::string mode = obj.at("mode").get<std::string>();
    if (mode != "legacy" && mode != "custom") {
        throw std::invalid_argument(fieldName + ".mode must be legacy or custom");
    }
    const nlohmann::json& points = obj.at("points");
    if (!points.is_array()) {
        throw std::invalid_argument(fieldName + ".points must be an array");
    }
    if (mode == "legacy") {
        if (!points.empty()) {
            throw std::invalid_argument(fieldName + ".points must be empty when mode is legacy");
        }
        return nlohmann::json{{"mode", "legacy"}, {"points", nlohmann::json::array()}};
    }
    if (points.size() < 2 || points.size() > 33) {
        throw std::invalid_argument(fieldName + ".points must contain 2..33 points when mode is custom");
    }
    nlohmann::json outPoints = nlohmann::json::array();
    double prevX = -1.0;
    double prevY = -1.0;
    for (size_t i = 0; i < points.size(); ++i) {
        const nlohmann::json& pt = points[i];
        if (!pt.is_array() || pt.size() != 2 ||
            !isFiniteToneCurveJsonNumber(pt[0]) || !isFiniteToneCurveJsonNumber(pt[1])) {
            throw std::invalid_argument(fieldName + ".points[" + std::to_string(i) + "] must be [x, y]");
        }
        const double x = pt[0].get<double>();
        const double y = pt[1].get<double>();
        if (x < 0.0 || x > 1.0 || y < 0.0 || y > 1.0) {
            throw std::invalid_argument(
                fieldName + ".points[" + std::to_string(i) + "] coordinates must be in [0, 1]");
        }
        if (i > 0) {
            if (x <= prevX) {
                throw std::invalid_argument(fieldName + ".points x values must be strictly increasing");
            }
            if (algorithm == ToneCurveAlgorithm::PerChannel && y < prevY) {
                throw std::invalid_argument(fieldName + ".points y values must be non-decreasing");
            }
        }
        prevX = x;
        prevY = y;
        outPoints.push_back(nlohmann::json::array({x, y}));
    }
    return nlohmann::json{{"mode", "custom"}, {"points", std::move(outPoints)}};
}

inline ToneCurveParametricConfig toCoreParametricCurve(const sony2fuji_tone_curve_parametric_config& src) noexcept {
    ToneCurveParametricConfig out;
    out.highlights = src.highlights;
    out.lights = src.lights;
    out.darks = src.darks;
    out.shadows = src.shadows;
    out.splitShadow = src.split_shadow;
    out.splitMidtone = src.split_midtone;
    out.splitHighlight = src.split_highlight;
    return out;
}

inline sony2fuji_tone_curve_parametric_config toAbiParametricCurve(const ToneCurveParametricConfig& src) noexcept {
    sony2fuji_tone_curve_parametric_config out{};
    out.version = SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION;
    out.struct_size = sizeof(out);
    out.highlights = src.highlights;
    out.lights = src.lights;
    out.darks = src.darks;
    out.shadows = src.shadows;
    out.split_shadow = src.splitShadow;
    out.split_midtone = src.splitMidtone;
    out.split_highlight = src.splitHighlight;
    out.reserved = 0;
    return out;
}

inline sony2fuji_tone_curve_config toAbiToneCurve(const ToneCurveConfig& src) noexcept {
    sony2fuji_tone_curve_config out{};
    out.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
    out.struct_size = sizeof(out);
    out.mode = src.mode == ToneCurveMode::Custom ? SONY2FUJI_CURVE_CUSTOM : SONY2FUJI_CURVE_LEGACY;
    out.count = src.count;
    for (uint32_t i = 0; i < std::min(src.count, kToneCurveMaxPoints); ++i) {
        out.points[i] = {src.points[i].x, src.points[i].y};
    }
    return out;
}

inline ToneCurveConfig toCoreToneCurve(const sony2fuji_tone_curve_config& src) noexcept {
    ToneCurveConfig out;
    out.mode = src.mode == SONY2FUJI_CURVE_CUSTOM ? ToneCurveMode::Custom : ToneCurveMode::Legacy;
    out.count = src.count;
    for (uint32_t i = 0; i < std::min(src.count, kToneCurveMaxPoints); ++i) {
        out.points[i] = {src.points[i].x, src.points[i].y};
    }
    return out;
}

inline void assignAbiRecipeToneCurves(const CanonicalEditState& core, EditRecipe& dst) noexcept {
    dst.toneCurve = toAbiToneCurve(core.toneCurve);
    for (size_t i = 0; i < 3; ++i) dst.channelCurves[i] = toAbiToneCurve(core.channelCurves[i]);
    dst.curveApplyToLuminosity = core.curveApplyToLuminosity;
    dst.parametricCurve = toAbiParametricCurve(core.parametricCurve);
    dst.curveAlgorithm = toEditCurveAlgorithm(core.curveAlgorithm);
    dst.curveRefineSaturation = core.curveRefineSaturation;
}

inline bool isDefaultToneCurveConfig(const ToneCurveConfig& c) noexcept {
    return c.mode == ToneCurveMode::Legacy && c.count == 0u;
}

inline bool isDefaultParametricCurveConfig(const ToneCurveParametricConfig& p) noexcept {
    return p.highlights == 0.0f && p.lights == 0.0f && p.darks == 0.0f && p.shadows == 0.0f &&
           p.splitShadow == 0.25f && p.splitMidtone == 0.50f && p.splitHighlight == 0.75f;
}

inline bool isDefaultSdrToneCurveBlock(
    float sCurve,
    const ToneCurveConfig& master,
    const std::array<ToneCurveConfig, 3>& channels,
    bool applyToLuminosity,
    const ToneCurveParametricConfig& parametric
) noexcept {
    return sCurve == 0.0f &&
           isDefaultToneCurveConfig(master) &&
           isDefaultToneCurveConfig(channels[0]) &&
           isDefaultToneCurveConfig(channels[1]) &&
           isDefaultToneCurveConfig(channels[2]) &&
           !applyToLuminosity &&
           isDefaultParametricCurveConfig(parametric);
}

inline bool isDefaultSdrToneCurveBlock(const CanonicalEditState& s) noexcept {
    return isDefaultSdrToneCurveBlock(
        s.sCurve, s.toneCurve, s.channelCurves, s.curveApplyToLuminosity, s.parametricCurve);
}

inline bool isDefaultSdrToneCurveBlock(const CanonicalSdrRecipe& s) noexcept {
    return isDefaultSdrToneCurveBlock(
        s.sCurve, s.toneCurve, s.channelCurves, s.curveApplyToLuminosity, s.parametricCurve);
}

inline bool usesHuePreservingCurve(const CanonicalEditState& s) noexcept {
    return !s.isHdr &&
           s.curveAlgorithm == ToneCurveAlgorithm::HuePreserving &&
           !isDefaultSdrToneCurveBlock(s);
}

inline bool isDefaultAbiParametricCurve(const sony2fuji_tone_curve_parametric_config& p) noexcept {
    return p.highlights == 0.0f && p.lights == 0.0f && p.darks == 0.0f && p.shadows == 0.0f &&
           p.split_shadow == 0.25f && p.split_midtone == 0.50f && p.split_highlight == 0.75f;
}

inline bool isDefaultAbiToneCurve(const sony2fuji_tone_curve_config& c) noexcept {
    return c.mode == SONY2FUJI_CURVE_LEGACY && c.count == 0u;
}

inline bool isDefaultAbiToneCurveBlock(const EditRecipe& r) noexcept {
    return r.sCurve == 0.0f &&
           isDefaultAbiToneCurve(r.toneCurve) &&
           isDefaultAbiToneCurve(r.channelCurves[0]) &&
           isDefaultAbiToneCurve(r.channelCurves[1]) &&
           isDefaultAbiToneCurve(r.channelCurves[2]) &&
           !r.curveApplyToLuminosity &&
           isDefaultAbiParametricCurve(r.parametricCurve);
}

inline bool recipeRequiresV30(const EditRecipe& r) noexcept {
    return !r.hdr.has_value() &&
           r.curveAlgorithm == EditToneCurveAlgorithm::HuePreserving &&
           !isDefaultAbiToneCurveBlock(r);
}

inline void validateAbiToneCurveAlgorithmFields(const EditRecipe& r, bool isHdr) {
    if (r.curveAlgorithm != EditToneCurveAlgorithm::PerChannel &&
        r.curveAlgorithm != EditToneCurveAlgorithm::HuePreserving) {
        throw std::invalid_argument("Unsupported tone curve algorithm");
    }
    if (!std::isfinite(r.curveRefineSaturation) ||
        r.curveRefineSaturation < 0.0f || r.curveRefineSaturation > 100.0f) {
        throw std::invalid_argument("edits.tone.curve.refine_saturation must be within [0, 100]");
    }
    if (isHdr) {
        if (r.curveAlgorithm != EditToneCurveAlgorithm::PerChannel ||
            r.curveRefineSaturation != 100.0f) {
            throw std::invalid_argument("HDR recipes do not support hue_preserving tone curves");
        }
        return;
    }
    if (r.curveAlgorithm == EditToneCurveAlgorithm::PerChannel) {
        if (r.curveRefineSaturation != 100.0f) {
            throw std::invalid_argument("edits.tone.curve.refine_saturation requires hue_preserving algorithm");
        }
        return;
    }
    if (r.sCurve != 0.0f) {
        throw std::invalid_argument("edits.tone.curve hue_preserving requires zero s_curve");
    }
    if (r.curveApplyToLuminosity) {
        throw std::invalid_argument("edits.tone.curve hue_preserving conflicts with apply_to_luminosity");
    }
    if (!isDefaultAbiToneCurveBlock(r) && r.schemaVersion < kHuePreservingCurveSchemaVersion) {
        throw std::invalid_argument("edits.tone.curve hue_preserving requires schema_version 30");
    }
}

inline void readToneCurveConfigJson(
    const nlohmann::json& curve,
    ToneCurveConfig& config,
    ToneCurveEndpoints endpoints,
    ToneCurveAlgorithm algorithm,
    const std::string& path = "edits.tone.curve"
) {
    if (!curve.is_object()) {
        throw std::invalid_argument(path + " must be an object");
    }
    for (const auto& item : curve.items()) {
        if (item.key() != "mode" && item.key() != "points") {
            throw std::invalid_argument(path + "." + item.key() + " is unsupported");
        }
    }
    if (!curve.contains("mode")) {
        throw std::invalid_argument(path + ".mode is required");
    }
    if (!curve.at("mode").is_string()) {
        throw std::invalid_argument(path + ".mode must be a string");
    }
    const auto mode = curve.at("mode").get<std::string>();
    if (mode == "legacy") config.mode = ToneCurveMode::Legacy;
    else if (mode == "custom") config.mode = ToneCurveMode::Custom;
    else throw std::invalid_argument(path + ".mode is unsupported");

    if (!curve.contains("points")) {
        throw std::invalid_argument(path + ".points is required");
    }
    const auto& points = curve.at("points");
    if (!points.is_array() || points.size() > kToneCurveMaxPoints) {
        throw std::invalid_argument(path + ".points must be an array of at most 33 points");
    }
    config.count = static_cast<uint32_t>(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        const auto& point = points[i];
        if (!point.is_array() || point.size() != 2 || !point[0].is_number() || !point[1].is_number()) {
            throw std::invalid_argument(path + ".points must contain [x,y] pairs");
        }
        config.points[i] = {point[0].get<double>(), point[1].get<double>()};
    }
    if (!validToneCurve(config, endpoints, algorithm)) {
        throw std::invalid_argument(path + ".points are invalid for the selected mode");
    }
}

inline void readParametricCurveConfigJson(const nlohmann::json& param, ToneCurveParametricConfig& out) {
    const std::string path = "edits.tone.curve.parametric";
    if (!param.is_object()) {
        throw std::invalid_argument(path + " must be an object");
    }
    static constexpr const char* kKeys[] = {
        "highlights", "lights", "darks", "shadows",
        "split_shadow", "split_midtone", "split_highlight"
    };
    for (const auto& item : param.items()) {
        bool known = false;
        for (const char* k : kKeys) known |= (item.key() == k);
        if (!known) throw std::invalid_argument(path + "." + item.key() + " is unsupported");
    }
    auto num = [&](const char* key, float fallback, double lo, double hi) -> float {
        if (!param.contains(key)) return fallback;
        const auto& v = param.at(key);
        if (!v.is_number()) throw std::invalid_argument(path + "." + key + " must be a number");
        const double d = v.get<double>();
        if (!std::isfinite(d) || d < lo || d > hi) {
            throw std::invalid_argument(path + "." + key + " is out of range");
        }
        return static_cast<float>(d);
    };
    out.highlights = num("highlights", 0.0f, -100.0, 100.0);
    out.lights = num("lights", 0.0f, -100.0, 100.0);
    out.darks = num("darks", 0.0f, -100.0, 100.0);
    out.shadows = num("shadows", 0.0f, -100.0, 100.0);
    out.splitShadow = num("split_shadow", 0.25f, 0.05, 0.45);
    out.splitMidtone = num("split_midtone", 0.50f, 0.25, 0.75);
    out.splitHighlight = num("split_highlight", 0.75f, 0.55, 0.95);
    if (!out.valid()) {
        throw std::invalid_argument(path + " split points must be strictly increasing with minimum gap 0.02");
    }
}

// 解析 edits.tone.curve（包含可选的 algorithm 与 refine_saturation，HDR 不支持新算法）
inline void readToneCurveSectionJson(
    const nlohmann::json& root,
    CanonicalEditState& parsed,
    bool allowV12,
    bool allowV30,
    ToneCurveEndpoints curveEndpoints,
    bool sessionWithoutExplicitSchema
) {
    if (!root.is_object()) {
        throw std::invalid_argument("edits.tone.curve must be an object");
    }
    if (parsed.isHdr) {
        if (root.contains("algorithm") || root.contains("refine_saturation")) {
            throw std::invalid_argument("HDR recipes do not support edits.tone.curve.algorithm or refine_saturation");
        }
    } else {
        if (root.contains("algorithm")) {
            if (!allowV30) {
                throw std::invalid_argument("edits.tone.curve.algorithm requires schema_version 30");
            }
            if (!root.at("algorithm").is_string()) {
                throw std::invalid_argument("edits.tone.curve.algorithm must be a string");
            }
            const auto alg = root.at("algorithm").get<std::string>();
            if (alg == "per_channel") {
                parsed.curveAlgorithm = ToneCurveAlgorithm::PerChannel;
            } else if (alg == "hue_preserving") {
                parsed.curveAlgorithm = ToneCurveAlgorithm::HuePreserving;
            } else {
                throw std::invalid_argument("edits.tone.curve.algorithm must be per_channel or hue_preserving");
            }
        }
        if (root.contains("refine_saturation")) {
            if (!allowV30) {
                throw std::invalid_argument("edits.tone.curve.refine_saturation requires schema_version 30");
            }
            const auto& rs = root.at("refine_saturation");
            if (!rs.is_number()) {
                throw std::invalid_argument("edits.tone.curve.refine_saturation must be a number");
            }
            const double val = rs.get<double>();
            if (!std::isfinite(val) || val < 0.0 || val > 100.0) {
                throw std::invalid_argument("edits.tone.curve.refine_saturation is out of range");
            }
            if (parsed.curveAlgorithm != ToneCurveAlgorithm::HuePreserving) {
                throw std::invalid_argument("edits.tone.curve.refine_saturation requires algorithm=hue_preserving");
            }
            parsed.curveRefineSaturation = static_cast<float>(val);
        }
    }

    auto master = root;
    master.erase("algorithm");
    master.erase("refine_saturation");

    if (allowV12 && root.contains("apply_to_luminosity")) {
        if (!root.at("apply_to_luminosity").is_boolean()) {
            throw std::invalid_argument("edits.tone.curve.apply_to_luminosity must be a boolean");
        }
        parsed.curveApplyToLuminosity = root.at("apply_to_luminosity").get<bool>();
        master.erase("apply_to_luminosity");
    }

    if (!parsed.isHdr && parsed.curveAlgorithm == ToneCurveAlgorithm::HuePreserving) {
        if (parsed.sCurve != 0.0f) {
            throw std::invalid_argument("edits.tone.curve.algorithm=hue_preserving conflicts with nonzero edits.tone.s_curve");
        }
        if (parsed.curveApplyToLuminosity) {
            throw std::invalid_argument("edits.tone.curve.algorithm=hue_preserving conflicts with edits.tone.curve.apply_to_luminosity");
        }
    }

    const ToneCurveEndpoints effectiveEndpoints =
        (!parsed.isHdr && parsed.curveAlgorithm == ToneCurveAlgorithm::HuePreserving)
            ? ToneCurveEndpoints::Free
            : curveEndpoints;

    if (root.contains("channels")) {
        const auto& channels = root.at("channels");
        if (!channels.is_object()) {
            throw std::invalid_argument("edits.tone.curve.channels must be an object");
        }
        for (const auto& item : channels.items()) {
            if (item.key() != "red" && item.key() != "green" && item.key() != "blue") {
                throw std::invalid_argument("edits.tone.curve.channels." + item.key() + " is unsupported");
            }
        }
        const char* names[]{"red", "green", "blue"};
        for (size_t i = 0; i < 3; ++i) {
            if (channels.contains(names[i])) {
                readToneCurveConfigJson(
                    channels.at(names[i]),
                    parsed.channelCurves[i],
                    effectiveEndpoints,
                    parsed.curveAlgorithm,
                    std::string("edits.tone.curve.channels.") + names[i]);
            }
        }
        master.erase("channels");
    }

    if (allowV12 && root.contains("parametric")) {
        readParametricCurveConfigJson(root.at("parametric"), parsed.parametricCurve);
        master.erase("parametric");
    }

    readToneCurveConfigJson(master, parsed.toneCurve, effectiveEndpoints, parsed.curveAlgorithm);
    if (parsed.toneCurve.mode == ToneCurveMode::Custom && parsed.sCurve != 0.0f) {
        throw std::invalid_argument("edits.tone.curve conflicts with nonzero edits.tone.s_curve");
    }

    // 整块曲线都回到默认时去掉新字段，保持与旧记录完全一致
    if (!parsed.isHdr) {
        if (isDefaultSdrToneCurveBlock(parsed)) {
            parsed.curveAlgorithm = ToneCurveAlgorithm::PerChannel;
            parsed.curveRefineSaturation = 100.0f;
        } else if (sessionWithoutExplicitSchema &&
                   parsed.curveAlgorithm == ToneCurveAlgorithm::HuePreserving) {
            parsed.schemaVersion = std::max<uint32_t>(parsed.schemaVersion, kHuePreservingCurveSchemaVersion);
        }
    }
}

inline uint32_t emittedSdrTlvSchemaVersion(const CanonicalEditState& state) noexcept {
    uint32_t v = state.schemaVersion;
    if (v == kHuePreservingCurveSchemaVersion && !usesHuePreservingCurve(state)) {
        v = (state.exposureMode == RawExposureMode::PreviewDisplay)
            ? kPreviewDisplaySchemaVersion
            : (hasRasterMask(state.localMasks) ? kRasterMaskSchemaVersion : 27u);
    }
    if (hasRasterMask(state.localMasks)) {
        v = std::max<uint32_t>(v, kRasterMaskSchemaVersion);
    }
    if (usesHuePreservingCurve(state)) {
        v = std::max<uint32_t>(v, kHuePreservingCurveSchemaVersion);
    }
    return v;
}

inline void appendToneCurvesTlv(tlv::FrameBuilder& fb, const CanonicalEditState& state) {
    fb.addToneCurve(tlv::Tag::ToneCurveMaster, state.toneCurve);
    fb.addToneCurve(tlv::Tag::ToneCurveRed, state.channelCurves[0]);
    fb.addToneCurve(tlv::Tag::ToneCurveGreen, state.channelCurves[1]);
    fb.addToneCurve(tlv::Tag::ToneCurveBlue, state.channelCurves[2]);
    fb.addBool(tlv::Tag::CurveApplyToLuminosity, state.curveApplyToLuminosity);
    fb.addParametricCurve(state.parametricCurve);
    if (usesHuePreservingCurve(state)) {
        fb.addU32(tlv::Tag::CurveAlgorithm, static_cast<uint32_t>(ToneCurveAlgorithm::HuePreserving));
        if (state.curveRefineSaturation != 100.0f) {
            fb.addF32(tlv::Tag::CurveRefineSaturation, state.curveRefineSaturation);
        }
    }
}

inline bool decodeToneCurveTlvTag(
    tlv::Tag t,
    uint8_t valueType,
    bool isNull,
    const uint8_t* payload,
    uint32_t valueLen,
    bool& sawCurveAlgorithm,
    bool& sawCurveRefineSaturation,
    CanonicalEditState& candidate,
    const char*& outError
) noexcept {
    const auto readU32 = [](const uint8_t* p) noexcept -> uint32_t {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    };
    const auto readF32 = [&](const uint8_t* p) noexcept -> float {
        const uint32_t raw = readU32(p);
        float out = 0.0f;
        std::memcpy(&out, &raw, sizeof(out));
        return out == 0.0f ? 0.0f : out;
    };
    const auto readF64 = [](const uint8_t* p) noexcept -> double {
        uint64_t raw = 0;
        for (int i = 0; i < 8; ++i) raw |= static_cast<uint64_t>(p[i]) << (i * 8);
        double out = 0.0;
        std::memcpy(&out, &raw, sizeof(out));
        return out == 0.0 ? 0.0 : out;
    };
    if (isNull) {
        outError = "Null tone curve RFB1 tag is not allowed";
        return false;
    }
    switch (t) {
        case tlv::Tag::ToneCurveMaster:
        case tlv::Tag::ToneCurveRed:
        case tlv::Tag::ToneCurveGreen:
        case tlv::Tag::ToneCurveBlue: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::Blob) || valueLen < 8u) {
                outError = "Invalid TAG_TONE_CURVE header";
                return false;
            }
            const uint32_t modeRaw = readU32(payload);
            const uint32_t count = readU32(payload + 4);
            if (modeRaw > 1u || count > kToneCurveMaxPoints) {
                outError = "Invalid TAG_TONE_CURVE mode or count";
                return false;
            }
            if (modeRaw == 0u && count != 0u) {
                outError = "Legacy tone curve must have 0 points";
                return false;
            }
            if (modeRaw == 1u && count < 2u) {
                outError = "Custom tone curve must have at least 2 points";
                return false;
            }
            if (static_cast<size_t>(valueLen) != 8u + static_cast<size_t>(count) * 16u) {
                outError = "TAG_TONE_CURVE payload length mismatch";
                return false;
            }
            ToneCurveConfig cfg{};
            cfg.mode = static_cast<ToneCurveMode>(modeRaw);
            cfg.count = count;
            for (uint32_t i = 0; i < count; ++i) {
                const double px = readF64(payload + 8u + static_cast<size_t>(i) * 16u);
                const double py = readF64(payload + 8u + static_cast<size_t>(i) * 16u + 8u);
                if (!std::isfinite(px) || !std::isfinite(py)) {
                    outError = "Nonfinite tone curve control point";
                    return false;
                }
                cfg.points[i] = {px, py};
            }
            if (t == tlv::Tag::ToneCurveMaster) candidate.toneCurve = cfg;
            else if (t == tlv::Tag::ToneCurveRed) candidate.channelCurves[0] = cfg;
            else if (t == tlv::Tag::ToneCurveGreen) candidate.channelCurves[1] = cfg;
            else candidate.channelCurves[2] = cfg;
            return true;
        }
        case tlv::Tag::CurveApplyToLuminosity: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::Bool) || valueLen != 1u || payload[0] > 1u) {
                outError = "Invalid TAG_CURVE_APPLY_TO_LUMINOSITY";
                return false;
            }
            candidate.curveApplyToLuminosity = payload[0] != 0u;
            return true;
        }
        case tlv::Tag::ParametricCurve: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::Blob) || valueLen != 28u) {
                outError = "Invalid TAG_PARAMETRIC_CURVE";
                return false;
            }
            ToneCurveParametricConfig p{};
            p.highlights = readF32(payload + 0);
            p.lights = readF32(payload + 4);
            p.darks = readF32(payload + 8);
            p.shadows = readF32(payload + 12);
            p.splitShadow = readF32(payload + 16);
            p.splitMidtone = readF32(payload + 20);
            p.splitHighlight = readF32(payload + 24);
            if (!p.valid()) {
                outError = "Out-of-range TAG_PARAMETRIC_CURVE";
                return false;
            }
            candidate.parametricCurve = p;
            return true;
        }
        case tlv::Tag::CurveAlgorithm: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::U32) || valueLen != 4u) {
                outError = "Invalid TAG_CURVE_ALGORITHM";
                return false;
            }
            const uint32_t v = readU32(payload);
            if (v > 1u) {
                outError = "Invalid TAG_CURVE_ALGORITHM";
                return false;
            }
            sawCurveAlgorithm = true;
            candidate.curveAlgorithm = static_cast<ToneCurveAlgorithm>(v);
            if (candidate.curveAlgorithm == ToneCurveAlgorithm::PerChannel && !sawCurveRefineSaturation) {
                candidate.curveRefineSaturation = 100.0f;
            }
            return true;
        }
        case tlv::Tag::CurveRefineSaturation: {
            if (valueType != static_cast<uint8_t>(tlv::ValueType::F32) || valueLen != 4u) {
                outError = "Invalid TAG_CURVE_REFINE_SATURATION";
                return false;
            }
            const float v = readF32(payload);
            if (!std::isfinite(v) || v < 0.0f || v > 100.0f) {
                outError = "Invalid TAG_CURVE_REFINE_SATURATION";
                return false;
            }
            sawCurveRefineSaturation = true;
            candidate.curveRefineSaturation = v;
            return true;
        }
        default:
            outError = "Unhandled tone curve RFB1 tag";
            return false;
    }
}

} // namespace recipe_detail
} // namespace sony2fuji
