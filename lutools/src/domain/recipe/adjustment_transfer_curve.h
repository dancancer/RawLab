#pragma once

#include "domain/recipe/tone_curve_recipe.h"
#include "domain/store/gui_store_tone_curve.h"
#include "nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace sony2fuji::transfer::detail {

using Json = nlohmann::json;

inline constexpr std::array<const char*, 4> kToneCurveTransferFields = {
    "light.s_curve",
    "light.curve",
    "light.curve.apply_to_luminosity",
    "light.curve.parametric",
};

inline bool isToneCurveTransferField(const std::string& fid) noexcept {
    for (const char* k : kToneCurveTransferFields) {
        if (fid == k) return true;
    }
    return false;
}

inline bool touchesAnyToneCurveField(const Json& values) noexcept {
    if (!values.is_object()) return false;
    for (const char* k : kToneCurveTransferFields) {
        if (values.contains(k)) return true;
    }
    return false;
}

inline bool containsAllFourToneCurveFields(const Json& values) noexcept {
    if (!values.is_object()) return false;
    for (const char* k : kToneCurveTransferFields) {
        if (!values.contains(k)) return false;
    }
    return true;
}

inline ToneCurveAlgorithm transferCurveObjAlgorithm(const Json& obj) noexcept {
    if (obj.is_object() && obj.contains("algorithm") && obj.at("algorithm").is_string() &&
        obj.at("algorithm").get<std::string>() == "hue_preserving") {
        return ToneCurveAlgorithm::HuePreserving;
    }
    return ToneCurveAlgorithm::PerChannel;
}

inline ToneCurveAlgorithm effectiveTransferCurveAlgorithm(const Json& values) noexcept {
    if (!values.is_object()) return ToneCurveAlgorithm::PerChannel;
    if (values.contains("light.curve") &&
        transferCurveObjAlgorithm(values.at("light.curve")) == ToneCurveAlgorithm::HuePreserving) {
        return ToneCurveAlgorithm::HuePreserving;
    }
    if (values.contains("light.curve.parametric") &&
        transferCurveObjAlgorithm(values.at("light.curve.parametric")) == ToneCurveAlgorithm::HuePreserving) {
        return ToneCurveAlgorithm::HuePreserving;
    }
    return ToneCurveAlgorithm::PerChannel;
}

inline bool hasConflictingTransferCurveAlgorithms(const Json& values) noexcept {
    if (!values.is_object() ||
        !values.contains("light.curve") || !values.at("light.curve").is_object() ||
        !values.contains("light.curve.parametric") || !values.at("light.curve.parametric").is_object()) {
        return false;
    }
    return transferCurveObjAlgorithm(values.at("light.curve")) !=
           transferCurveObjAlgorithm(values.at("light.curve.parametric"));
}

inline bool isNeutralTransferCurveShape(const Json& s) noexcept {
    if (!s.is_object()) return true;
    if (s.value("mode", std::string("legacy")) != "legacy") return false;
    return !s.contains("points") || !s.at("points").is_array() || s.at("points").empty();
}

inline bool isNeutralTransferCurveObj(const Json& c) noexcept {
    if (!c.is_object()) return true;
    if (!isNeutralTransferCurveShape(c)) return false;
    if (c.contains("channels") && c.at("channels").is_object()) {
        for (const auto& kv : c.at("channels").items()) {
            if (!isNeutralTransferCurveShape(kv.value())) return false;
        }
    }
    return true;
}

inline bool isNeutralTransferParametricObj(const Json& p) noexcept {
    if (!p.is_object()) return true;
    return std::abs(p.value("highlights", 0.0)) <= 1e-12 &&
           std::abs(p.value("lights", 0.0)) <= 1e-12 &&
           std::abs(p.value("darks", 0.0)) <= 1e-12 &&
           std::abs(p.value("shadows", 0.0)) <= 1e-12 &&
           std::abs(p.value("split_shadow", 0.25) - 0.25) <= 1e-12 &&
           std::abs(p.value("split_midtone", 0.50) - 0.50) <= 1e-12 &&
           std::abs(p.value("split_highlight", 0.75) - 0.75) <= 1e-12;
}

inline bool isTransferCurveBlockActive(const Json& values) noexcept {
    if (!values.is_object()) return false;
    if (values.contains("light.s_curve") && values.at("light.s_curve").is_number() &&
        std::abs(values.at("light.s_curve").get<double>()) > 1e-12) {
        return true;
    }
    if (values.contains("light.curve.apply_to_luminosity") &&
        values.at("light.curve.apply_to_luminosity").is_boolean() &&
        values.at("light.curve.apply_to_luminosity").get<bool>()) {
        return true;
    }
    if (values.contains("light.curve") && !isNeutralTransferCurveObj(values.at("light.curve"))) {
        return true;
    }
    if (values.contains("light.curve.parametric") &&
        !isNeutralTransferParametricObj(values.at("light.curve.parametric"))) {
        return true;
    }
    return false;
}

inline bool isModifiedSdrCurveTransferField(const std::string& fid, const Json& cur) noexcept {
    if (fid == "light.curve") {
        if (!cur.is_object()) return false;
        return !isNeutralTransferCurveObj(cur) ||
               std::abs(cur.value("refine_saturation", 100.0) - 100.0) > 1e-12;
    }
    if (fid == "light.curve.parametric") {
        return !isNeutralTransferParametricObj(cur);
    }
    return false;
}

inline void stripCurveAlgorithmMetadata(Json& values) {
    if (!values.is_object()) return;
    if (values.contains("light.curve") && values.at("light.curve").is_object()) {
        values["light.curve"].erase("algorithm");
        values["light.curve"].erase("refine_saturation");
    }
    if (values.contains("light.curve.parametric") && values.at("light.curve.parametric").is_object()) {
        values["light.curve.parametric"].erase("algorithm");
    }
}

// 规范化捕获出的曲线字段：整块处于默认时去掉新字段，用到保持色相曲线时保证两个字段算法一致
inline void normalizeCapturedCurveFields(Json& selected, ToneCurveAlgorithm srcAlgo) {
    if (!touchesAnyToneCurveField(selected)) return;
    const bool hasRefineSatMod =
        selected.contains("light.curve") && selected.at("light.curve").is_object() &&
        std::abs(selected.at("light.curve").value("refine_saturation", 100.0) - 100.0) > 1e-12;
    if (!isTransferCurveBlockActive(selected) && !hasRefineSatMod) {
        stripCurveAlgorithmMetadata(selected);
        return;
    }
    if (srcAlgo != ToneCurveAlgorithm::HuePreserving) {
        stripCurveAlgorithmMetadata(selected);
        return;
    }
    if (selected.contains("light.curve") && selected.at("light.curve").is_object()) {
        auto& c = selected["light.curve"];
        c["algorithm"] = "hue_preserving";
        if (c.contains("refine_saturation") && c.at("refine_saturation").is_number() &&
            std::abs(c.at("refine_saturation").get<double>() - 100.0) <= 1e-12) {
            c.erase("refine_saturation");
        }
    }
    if (selected.contains("light.curve.parametric") && selected.at("light.curve.parametric").is_object()) {
        selected["light.curve.parametric"]["algorithm"] = "hue_preserving";
    }
}

inline void resetTransferCurveFieldsToNeutral(Json& state) {
    state["light.s_curve"] = 0.0;
    state["light.curve"] = {{"mode", "legacy"}, {"points", Json::array()}};
    state["light.curve.apply_to_luminosity"] = false;
    state["light.curve.parametric"] = {
        {"highlights", 0.0}, {"lights", 0.0}, {"darks", 0.0}, {"shadows", 0.0},
        {"split_shadow", 0.25}, {"split_midtone", 0.5}, {"split_highlight", 0.75},
    };
}

// 合并或整块替换后，按最终状态整理 algorithm 与 refine_saturation 的写出状态
inline void canonicalizePreparedCurveState(
    Json& state,
    bool curveBlockTouched,
    ToneCurveAlgorithm resolvedAlgo
) {
    const ToneCurveAlgorithm algo = curveBlockTouched
        ? resolvedAlgo
        : effectiveTransferCurveAlgorithm(state);
    if (!isTransferCurveBlockActive(state)) {
        stripCurveAlgorithmMetadata(state);
        return;
    }
    if (algo == ToneCurveAlgorithm::HuePreserving) {
        state["light.s_curve"] = 0.0;
        state["light.curve.apply_to_luminosity"] = false;
        if (state.contains("light.curve") && state.at("light.curve").is_object()) {
            auto& c = state["light.curve"];
            c["algorithm"] = "hue_preserving";
            if (c.contains("refine_saturation") && c.at("refine_saturation").is_number() &&
                std::abs(c.at("refine_saturation").get<double>() - 100.0) <= 1e-12) {
                c.erase("refine_saturation");
            }
        }
        if (state.contains("light.curve.parametric") && state.at("light.curve.parametric").is_object()) {
            state["light.curve.parametric"]["algorithm"] = "hue_preserving";
        }
    } else {
        stripCurveAlgorithmMetadata(state);
    }
}

inline Json buildRecipeToneCurveTransferJson(const EditRecipe& recipe) {
    auto shapeToJson = [](const sony2fuji_tone_curve_config& curve) -> Json {
        Json pts = Json::array();
        if (curve.mode == SONY2FUJI_CURVE_CUSTOM) {
            for (uint32_t i = 0; i < curve.count && i < SONY2FUJI_TONE_CURVE_MAX_POINTS; ++i) {
                pts.push_back({curve.points[i].x, curve.points[i].y});
            }
        }
        return {{"mode", curve.mode == SONY2FUJI_CURVE_CUSTOM ? "custom" : "legacy"}, {"points", std::move(pts)}};
    };
    Json out = shapeToJson(recipe.toneCurve);
    const bool hasChannels = std::any_of(recipe.channelCurves.begin(), recipe.channelCurves.end(),
        [](const auto& c) { return c.mode == SONY2FUJI_CURVE_CUSTOM; });
    if (hasChannels) {
        out["channels"] = {
            {"red", shapeToJson(recipe.channelCurves[0])},
            {"green", shapeToJson(recipe.channelCurves[1])},
            {"blue", shapeToJson(recipe.channelCurves[2])},
        };
    }
    if (recipe_detail::recipeRequiresV30(recipe)) {
        out["algorithm"] = "hue_preserving";
        if (recipe.curveRefineSaturation != 100.0f) {
            out["refine_saturation"] = recipe.curveRefineSaturation;
        }
    }
    return out;
}

inline Json buildRecipeParametricTransferJson(const EditRecipe& recipe) {
    const auto& p = recipe.parametricCurve;
    Json out = {
        {"highlights", p.highlights},
        {"lights", p.lights},
        {"darks", p.darks},
        {"shadows", p.shadows},
        {"split_shadow", p.split_shadow},
        {"split_midtone", p.split_midtone},
        {"split_highlight", p.split_highlight},
    };
    if (recipe_detail::recipeRequiresV30(recipe)) {
        out["algorithm"] = "hue_preserving";
    }
    return out;
}

inline void resolveSdrCurveAlgorithmPrepass(
    Json& initialState,
    const Json& srcValues,
    Json& state,
    bool& outTouched,
    bool& outReplaced,
    bool& outEmitNotice,
    ToneCurveAlgorithm& outResolvedAlgo
) {
    canonicalizePreparedCurveState(initialState, false, ToneCurveAlgorithm::PerChannel);
    state = initialState;
    outTouched = touchesAnyToneCurveField(srcValues);
    outReplaced = false;
    outEmitNotice = false;
    outResolvedAlgo = ToneCurveAlgorithm::PerChannel;
    if (!outTouched) return;

    const bool dstActive = isTransferCurveBlockActive(initialState);
    const ToneCurveAlgorithm dstAlgo = dstActive
        ? effectiveTransferCurveAlgorithm(initialState)
        : ToneCurveAlgorithm::PerChannel;
    const bool srcActive = isTransferCurveBlockActive(srcValues);
    const ToneCurveAlgorithm srcAlgo = effectiveTransferCurveAlgorithm(srcValues);
    outResolvedAlgo = srcActive ? srcAlgo : dstAlgo;
    if (dstActive && srcActive && srcAlgo != dstAlgo) {
        outReplaced = true;
        resetTransferCurveFieldsToNeutral(state);
        outEmitNotice = true;
    }
}

} // namespace sony2fuji::transfer::detail
