#pragma once

#include "domain/recipe/tone_curve_recipe.h"
#include "domain/store/gui_store_internal.h"
#include "domain/tone/photo_tone_curve.h"

#include <array>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace sony2fuji {
namespace gui_store {

inline Json validateToneCurveShapeWithAlgo(
    const Json& obj,
    const std::string& fieldName,
    ToneCurveAlgorithm algorithm
) {
    try {
        return recipe_detail::validateToneCurveShapeJson(obj, fieldName, algorithm);
    } catch (const std::invalid_argument& err) {
        throw platform::StoreError(2, "invalid_argument", err.what());
    }
}

inline bool isDefaultStoreParametricJson(const Json& p) noexcept {
    return recipe_detail::isNeutralParametricCurveJson(p);
}

inline bool isDefaultStoreCurveShapeJson(const Json& s) noexcept {
    return recipe_detail::isNeutralToneCurveShapeJson(s);
}

inline bool toneCurveClearsLegacySCurve(const Json& tc) noexcept {
    return tc.is_object() &&
           (tc.value("mode", std::string()) == "custom" ||
            tc.value("algorithm", std::string()) == "hue_preserving");
}

inline bool isDefaultStoreToneCurveJson(const Json& tc) noexcept {
    if (tc.is_null() || !tc.is_object()) return true;
    if (!isDefaultStoreCurveShapeJson(tc)) return false;
    if (tc.value("apply_to_luminosity", false)) return false;
    if (tc.contains("channels") && tc.at("channels").is_object()) {
        for (const auto& kv : tc.at("channels").items()) {
            if (!isDefaultStoreCurveShapeJson(kv.value())) return false;
        }
    }
    if (tc.contains("parametric") && !tc.at("parametric").is_null() &&
        !isDefaultStoreParametricJson(tc.at("parametric"))) {
        return false;
    }
    return true;
}

// 检查本次修改请求开始前，库里已有记录的整块曲线（含旧的 S 曲线滑杆）是否处于默认状态
inline bool inspectExistingStoreToneCurve(
    const std::optional<std::string>& recordJson,
    bool isWindows,
    ToneCurveAlgorithm& outExistingAlgo
) noexcept {
    outExistingAlgo = ToneCurveAlgorithm::PerChannel;
    if (!recordJson.has_value() || recordJson->empty()) {
        return true;
    }
    Json rec = Json::parse(*recordJson, nullptr, false);
    if (rec.is_discarded() || !rec.is_object()) {
        return true;
    }
    double sCurve = 0.0;
    const Json* curvePtr = nullptr;
    if (isWindows) {
        if (!rec.contains("Settings") || !rec.at("Settings").is_object()) return true;
        const Json& ws = rec.at("Settings");
        if (ws.contains("Values") && ws.at("Values").is_array() && ws.at("Values").size() == 10 &&
            store::isFiniteNumberJson(ws.at("Values")[7])) {
            sCurve = ws.at("Values")[7].get<double>();
        }
        if (ws.contains("Curve") && !ws.at("Curve").is_null()) {
            curvePtr = &ws.at("Curve");
        }
    } else {
        const Json* st = (rec.contains("state") && rec.at("state").is_object()) ? &rec.at("state") : &rec;
        if (!st->contains("settings") || !st->at("settings").is_object()) return true;
        const Json& ms = st->at("settings");
        if (ms.contains("toneCurve") && store::isFiniteNumberJson(ms.at("toneCurve"))) {
            sCurve = ms.at("toneCurve").get<double>();
        }
        if (ms.contains("toneCurveConfig") && !ms.at("toneCurveConfig").is_null()) {
            curvePtr = &ms.at("toneCurveConfig");
        }
    }
    const bool curveDefault = (sCurve == 0.0) && (curvePtr == nullptr || isDefaultStoreToneCurveJson(*curvePtr));
    if (!curveDefault && curvePtr != nullptr && curvePtr->is_object() &&
        curvePtr->contains("algorithm") && curvePtr->at("algorithm").is_string() &&
        curvePtr->at("algorithm").get<std::string>() == "hue_preserving") {
        outExistingAlgo = ToneCurveAlgorithm::HuePreserving;
    }
    return curveDefault;
}

inline ToneCurveAlgorithm parseCurveAlgorithmString(const Json& val, const std::string& fieldName) {
    try {
        return recipe_detail::parseToneCurveAlgorithmJson(val, fieldName);
    } catch (const std::invalid_argument& err) {
        throw platform::StoreError(2, "invalid_argument", err.what());
    }
}

struct ResolvedStoreToneCurveOptions {
    ToneCurveAlgorithm algorithm = ToneCurveAlgorithm::PerChannel;
    double refineSaturation = 100.0;
    bool applyLuminosity = false;
    bool convertedApplyLumToRefineSat = false;
    bool algorithmFinal = false;
};

inline ResolvedStoreToneCurveOptions resolveStoreToneCurveOptions(
    const Json& tcIn,
    ParsedAdjustments& out,
    const ExistingStoreCurveContext& curveCtx
) {
    using platform::StoreError;
    using store::isFiniteNumberJson;
    using store::roundDigits;

    ResolvedStoreToneCurveOptions res;
    const bool hasExplicitAlgo = tcIn.contains("algorithm");
    const bool hasExplicitNonZeroSCurve =
        out.explicitInputs.count("s_curve") > 0 && out.sCurvePct != 0.0;
    if (hasExplicitAlgo) {
        res.algorithm = parseCurveAlgorithmString(tcIn.at("algorithm"), "tone_curve.algorithm");
    } else if (curveCtx.deferOmittedAlgorithm) {
        // 锁外尚未读取照片原有记录，先按较宽的样条点检查结构，进锁后再按真实算法严格复核
        out.needsInLockToneCurveResolution = true;
        res.algorithm = ToneCurveAlgorithm::HuePreserving;
    } else {
        // 原曲线处于默认且请求明确带非零旧 s_curve（又未写 algorithm）时，统一沿用旧算法 per_channel
        res.algorithm = curveCtx.existingCurveWasDefault
            ? (hasExplicitNonZeroSCurve
                ? ToneCurveAlgorithm::PerChannel
                : defaultNewToneCurveAlgorithm())
            : curveCtx.existingAlgorithm;
    }

    const bool hasRefineSat = tcIn.contains("refine_saturation");
    if (hasRefineSat) {
        if (!isFiniteNumberJson(tcIn.at("refine_saturation"))) {
            throw StoreError(2, "invalid_argument", "tone_curve.refine_saturation must be a finite number");
        }
        res.refineSaturation = tcIn.at("refine_saturation").get<double>();
        if (res.refineSaturation < 0.0 || res.refineSaturation > 100.0) {
            throw StoreError(2, "invalid_argument", "tone_curve.refine_saturation must be in [0, 100]");
        }
        res.refineSaturation = roundDigits(res.refineSaturation, 4);
    }

    if (tcIn.contains("apply_to_luminosity")) {
        if (!tcIn.at("apply_to_luminosity").is_boolean()) {
            throw StoreError(2, "invalid_argument", "tone_curve.apply_to_luminosity must be bool");
        }
        res.applyLuminosity = tcIn.at("apply_to_luminosity").get<bool>();
    }

    res.algorithmFinal = hasExplicitAlgo || !curveCtx.deferOmittedAlgorithm;
    if (res.algorithmFinal) {
        if (!hasExplicitAlgo &&
            res.algorithm == ToneCurveAlgorithm::HuePreserving &&
            res.applyLuminosity) {
            if (hasRefineSat) {
                throw StoreError(2, "invalid_argument",
                    "tone_curve cannot combine apply_to_luminosity=true with refine_saturation");
            }
            res.applyLuminosity = false;
            res.refineSaturation = 0.0;
            res.convertedApplyLumToRefineSat = true;
        }
        if (res.algorithm == ToneCurveAlgorithm::PerChannel && hasRefineSat) {
            throw StoreError(2, "invalid_argument",
                "tone_curve.refine_saturation is not allowed when algorithm is per_channel");
        }
        if (res.algorithm == ToneCurveAlgorithm::HuePreserving) {
            if (res.applyLuminosity) {
                throw StoreError(2, "invalid_argument",
                    "tone_curve.apply_to_luminosity cannot be true when algorithm is hue_preserving");
            }
            if (out.explicitInputs.count("s_curve") > 0 && out.sCurvePct != 0.0) {
                throw StoreError(2, "invalid_argument",
                    "s_curve must be 0 when tone_curve.algorithm is hue_preserving");
            }
        }
    }
    return res;
}

inline void parseAndValidateStoreToneCurveObject(
    const Json& tcIn,
    ParsedAdjustments& out,
    const ExistingStoreCurveContext& curveCtx
) {
    using platform::StoreError;
    using store::roundDigits;
    using store::validateParametricCurve;

    const auto opts = resolveStoreToneCurveOptions(tcIn, out, curveCtx);

    const Json masterIn = {
        {"mode", tcIn.contains("mode") ? tcIn.at("mode") : Json("legacy")},
        {"points", tcIn.contains("points") ? tcIn.at("points") : Json::array()},
    };
    const Json master = validateToneCurveShapeWithAlgo(masterIn, "tone_curve", opts.algorithm);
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
            chOut[kv.key()] = validateToneCurveShapeWithAlgo(
                kv.value(), "tone_curve.channels." + kv.key(), opts.algorithm);
        }
        if (!chOut.empty()) tcOut["channels"] = std::move(chOut);
    }

    if (opts.applyLuminosity) {
        tcOut["apply_to_luminosity"] = true;
    }

    if (tcIn.contains("parametric") && !tcIn.at("parametric").is_null()) {
        const Json pValid = validateParametricCurve(tcIn.at("parametric"), "tone_curve.parametric");
        Json pRounded = Json::object();
        for (const auto& kv : pValid.items()) {
            pRounded[kv.key()] = roundDigits(kv.value().get<double>(), 4);
        }
        if (pRounded.at("split_shadow").get<double>() + 0.02 > pRounded.at("split_midtone").get<double>() ||
            pRounded.at("split_midtone").get<double>() + 0.02 > pRounded.at("split_highlight").get<double>()) {
            throw StoreError(2, "invalid_argument",
                "tone_curve.parametric split points violate split_min_gap after rounding");
        }
        tcOut["parametric"] = std::move(pRounded);
    }

    // 曲线整块回到默认时去掉 algorithm 与 refine_saturation，只有用到新算法时才写出
    if (opts.algorithmFinal &&
        opts.algorithm == ToneCurveAlgorithm::HuePreserving &&
        out.sCurvePct == 0.0 &&
        !isDefaultStoreToneCurveJson(tcOut)) {
        tcOut["algorithm"] = "hue_preserving";
        if (opts.refineSaturation != 100.0) {
            tcOut["refine_saturation"] = opts.refineSaturation;
        }
        if (opts.convertedApplyLumToRefineSat && curveCtx.outNotes != nullptr) {
            curveCtx.outNotes->push_back(
                "tone_curve.apply_to_luminosity=true was converted to refine_saturation=0 for hue_preserving curve");
        }
    }

    out.toneCurveConfig = std::move(tcOut);
}

inline void enforceMergedStoreToneCurveInvariants(Json& mergedSettings, bool isWindows) {
    using platform::StoreError;
    const char* curveKey = isWindows ? "Curve" : "toneCurveConfig";
    if (!mergedSettings.contains(curveKey) || !mergedSettings.at(curveKey).is_object()) {
        return;
    }
    double sCurve = 0.0;
    if (isWindows) {
        if (mergedSettings.contains("Values") && mergedSettings.at("Values").is_array() &&
            mergedSettings.at("Values").size() == 10 &&
            store::isFiniteNumberJson(mergedSettings.at("Values")[7])) {
            sCurve = mergedSettings.at("Values")[7].get<double>();
        }
    } else if (mergedSettings.contains("toneCurve") &&
               store::isFiniteNumberJson(mergedSettings.at("toneCurve"))) {
        sCurve = mergedSettings.at("toneCurve").get<double>();
    }

    Json& tc = mergedSettings.at(curveKey);
    const bool isHuePreserving =
        tc.contains("algorithm") && tc.at("algorithm").is_string() &&
        tc.at("algorithm").get<std::string>() == "hue_preserving";
    if (isHuePreserving && sCurve != 0.0) {
        throw StoreError(2, "invalid_argument",
            "s_curve must be 0 when tone_curve.algorithm is hue_preserving");
    }
    if (sCurve == 0.0 && isDefaultStoreToneCurveJson(tc)) {
        tc.erase("algorithm");
        tc.erase("refine_saturation");
    }
}

inline void validateTransferToneCurveFields(
    const Json& values,
    bool isHdr,
    std::optional<int> hdrProcessingVersion
) {
    using platform::StoreError;
    using store::isFiniteNumberJson;
    using store::requireHdrCurveEndpoints;
    using store::validateParametricCurve;

    const bool hasCurve = values.contains("light.curve") && !values.at("light.curve").is_null();
    const bool hasParam = values.contains("light.curve.parametric") && !values.at("light.curve.parametric").is_null();

    ToneCurveAlgorithm curveAlgo = ToneCurveAlgorithm::PerChannel;
    if (hasCurve) {
        const Json& val = values.at("light.curve");
        if (!val.is_object() || !val.contains("mode") || !val.contains("points")) {
            throw StoreError(2, "invalid_argument", "light.curve must include mode and points");
        }
        for (const auto& kv : val.items()) {
            if (kv.key() != "mode" && kv.key() != "points" && kv.key() != "channels" &&
                kv.key() != "algorithm" && kv.key() != "refine_saturation") {
                throw StoreError(2, "invalid_argument", "light.curve contains unexpected key: " + kv.key());
            }
        }
        if (isHdr && (val.contains("algorithm") || val.contains("refine_saturation"))) {
            throw StoreError(2, "invalid_argument",
                "HDR transfer values do not support light.curve algorithm or refine_saturation");
        }
        if (val.contains("algorithm")) {
            curveAlgo = parseCurveAlgorithmString(val.at("algorithm"), "light.curve.algorithm");
        }
        if (val.contains("refine_saturation")) {
            if (!isFiniteNumberJson(val.at("refine_saturation"))) {
                throw StoreError(2, "invalid_argument", "light.curve.refine_saturation must be a finite number");
            }
            const double rs = val.at("refine_saturation").get<double>();
            if (rs < 0.0 || rs > 100.0) {
                throw StoreError(2, "invalid_argument", "light.curve.refine_saturation out of range");
            }
            if (curveAlgo != ToneCurveAlgorithm::HuePreserving) {
                throw StoreError(2, "invalid_argument",
                    "light.curve.refine_saturation requires algorithm='hue_preserving'");
            }
        }
        const Json masterCurve = validateToneCurveShapeWithAlgo(
            Json{{"mode", val.at("mode")}, {"points", val.at("points")}},
            "light.curve",
            curveAlgo);
        if (isHdr && hdrProcessingVersion.has_value()) {
            requireHdrCurveEndpoints(masterCurve, "light.curve", *hdrProcessingVersion);
        }
        if (val.contains("channels")) {
            if (isHdr && hdrProcessingVersion.has_value() && *hdrProcessingVersion < 8) {
                throw StoreError(2, "invalid_argument",
                    "light.curve.channels is not supported in hdr_processing_version=" +
                    std::to_string(*hdrProcessingVersion));
            }
            const Json& ch = val.at("channels");
            if (!ch.is_object()) {
                throw StoreError(2, "invalid_argument", "light.curve.channels must be an object");
            }
            for (const auto& cItem : ch.items()) {
                if (cItem.key() != "red" && cItem.key() != "green" && cItem.key() != "blue") {
                    throw StoreError(2, "invalid_argument",
                        "light.curve.channels keys must be a subset of red, green, blue");
                }
                const Json chCurve = validateToneCurveShapeWithAlgo(
                    cItem.value(), "light.curve.channels." + cItem.key(), curveAlgo);
                if (isHdr && hdrProcessingVersion.has_value()) {
                    requireHdrCurveEndpoints(chCurve, "light.curve.channels." + cItem.key(), *hdrProcessingVersion);
                }
            }
        }
    }

    ToneCurveAlgorithm paramAlgo = ToneCurveAlgorithm::PerChannel;
    if (hasParam) {
        const Json& val = values.at("light.curve.parametric");
        if (!val.is_object()) {
            throw StoreError(2, "invalid_argument", "light.curve.parametric must be an object");
        }
        if (isHdr && val.contains("algorithm")) {
            throw StoreError(2, "invalid_argument",
                "HDR transfer values do not support light.curve.parametric.algorithm");
        }
        Json stripped = val;
        if (stripped.contains("algorithm")) {
            paramAlgo = parseCurveAlgorithmString(stripped.at("algorithm"), "light.curve.parametric.algorithm");
            stripped.erase("algorithm");
        }
        (void)validateParametricCurve(stripped, "light.curve.parametric");
    }

    if (hasCurve && hasParam && curveAlgo != paramAlgo) {
        throw StoreError(2, "invalid_argument",
            "Conflicting algorithm between light.curve and light.curve.parametric");
    }

    const ToneCurveAlgorithm effectiveAlgo =
        (curveAlgo == ToneCurveAlgorithm::HuePreserving || paramAlgo == ToneCurveAlgorithm::HuePreserving)
            ? ToneCurveAlgorithm::HuePreserving
            : ToneCurveAlgorithm::PerChannel;
    if (effectiveAlgo == ToneCurveAlgorithm::HuePreserving) {
        if (values.contains("light.curve.apply_to_luminosity") &&
            values.at("light.curve.apply_to_luminosity").is_boolean() &&
            values.at("light.curve.apply_to_luminosity").get<bool>()) {
            throw StoreError(2, "invalid_argument",
                "light.curve.apply_to_luminosity cannot be true when curve algorithm is hue_preserving");
        }
        if (values.contains("light.s_curve") &&
            isFiniteNumberJson(values.at("light.s_curve")) &&
            values.at("light.s_curve").get<double>() != 0.0) {
            throw StoreError(2, "invalid_argument",
                "light.s_curve must be 0 when curve algorithm is hue_preserving");
        }
    }
}

} // namespace gui_store
} // namespace sony2fuji
