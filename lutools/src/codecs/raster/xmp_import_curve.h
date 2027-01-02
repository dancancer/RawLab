#pragma once

#include "base/tone_curve_switch.h"
#include "../../../third_party/nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sony2fuji::xmp::curve_detail {

using Json = nlohmann::json;

template <typename ParseDoubleFn, typename Clamp01Fn>
inline bool parseXmpCurvePoints(
    const std::vector<std::string>& seqItems,
    bool allowDecreasingY,
    ParseDoubleFn&& parseDoubleStrict,
    Clamp01Fn&& clamp01,
    Json& outCurveObj,
    bool& outApproximate
) {
    outApproximate = false;
    if (seqItems.size() < 2u) {
        return false;
    }
    std::vector<std::pair<double, double>> parsed;
    parsed.reserve(seqItems.size());
    double prevX = -1.0;
    double prevY = 0.0;
    for (const std::string& item : seqItems) {
        const size_t comma = item.find(',');
        if (comma == std::string::npos) return false;
        double xRaw = 0.0, yRaw = 0.0;
        if (!parseDoubleStrict(std::string_view(item).substr(0, comma), xRaw) ||
            !parseDoubleStrict(std::string_view(item).substr(comma + 1), yRaw)) {
            return false;
        }
        const double x = clamp01(xRaw / 255.0);
        if (x <= prevX) {
            return false;
        }
        const double rawYNorm = clamp01(yRaw / 255.0);
        double y = rawYNorm;
        if (!allowDecreasingY && rawYNorm < prevY) {
            y = prevY;
            outApproximate = true;
        }
        prevX = x;
        prevY = y;
        parsed.emplace_back(x, y);
    }

    if (parsed.size() > 33u) {
        outApproximate = true;
        std::vector<std::pair<double, double>> decimated;
        decimated.reserve(33u);
        const size_t n = parsed.size();
        size_t lastIdx = 0;
        decimated.push_back(parsed.front());
        for (size_t k = 1; k < 32u; ++k) {
            size_t idx = static_cast<size_t>(std::llround(
                static_cast<double>(k) * static_cast<double>(n - 1u) / 32.0));
            if (idx <= lastIdx) idx = lastIdx + 1u;
            const size_t remainingSlots = 32u - k;
            if (idx + remainingSlots >= n) idx = (n - 1u) - remainingSlots;
            lastIdx = idx;
            decimated.push_back(parsed[idx]);
        }
        decimated.push_back(parsed.back());
        parsed = std::move(decimated);
    }

    Json pts = Json::array();
    for (const auto& pt : parsed) {
        pts.push_back(Json::array({pt.first, pt.second}));
    }
    outCurveObj = {
        {"mode", "custom"},
        {"points", std::move(pts)},
    };
    return true;
}

template <typename HasNonZeroFn>
inline bool parseXmpParametricCurve(HasNonZeroFn&& hasNonZeroNumber, Json& values) {
    double num = 0.0;
    double ph = 0.0, pl = 0.0, pd = 0.0, ps = 0.0;
    double sShadow = 0.25, sMid = 0.50, sHigh = 0.75;
    bool hasParam = false;
    if (hasNonZeroNumber("ParametricHighlights", num)) { ph = std::clamp(num, -100.0, 100.0); hasParam = true; }
    if (hasNonZeroNumber("ParametricLights", num)) { pl = std::clamp(num, -100.0, 100.0); hasParam = true; }
    if (hasNonZeroNumber("ParametricDarks", num)) { pd = std::clamp(num, -100.0, 100.0); hasParam = true; }
    if (hasNonZeroNumber("ParametricShadows", num)) { ps = std::clamp(num, -100.0, 100.0); hasParam = true; }
    if (hasNonZeroNumber("ParametricShadowSplit", num)) { sShadow = std::clamp(num / 100.0, 0.05, 0.45); hasParam = true; }
    if (hasNonZeroNumber("ParametricMidtoneSplit", num)) { sMid = std::clamp(num / 100.0, 0.25, 0.75); hasParam = true; }
    if (hasNonZeroNumber("ParametricHighlightSplit", num)) { sHigh = std::clamp(num / 100.0, 0.55, 0.95); hasParam = true; }
    if (!hasParam) {
        return false;
    }
    sMid = std::max(sMid, sShadow + 0.02);
    if (sMid > 0.75) {
        sMid = 0.75;
        sShadow = std::min(sShadow, sMid - 0.02);
    }
    sHigh = std::max(sHigh, sMid + 0.02);
    if (sHigh > 0.95) {
        sHigh = 0.95;
        sMid = std::min(sMid, sHigh - 0.02);
        sShadow = std::min(sShadow, sMid - 0.02);
    }
    values["light.curve.parametric"] = {
        {"highlights", ph},
        {"lights", pl},
        {"darks", pd},
        {"shadows", ps},
        {"split_shadow", sShadow},
        {"split_midtone", sMid},
        {"split_highlight", sHigh},
    };
    return true;
}

inline bool isDefaultXmpParametricJson(const Json& p) noexcept {
    if (!p.is_object()) return true;
    return std::abs(p.value("highlights", 0.0)) <= 1e-12 &&
           std::abs(p.value("lights", 0.0)) <= 1e-12 &&
           std::abs(p.value("darks", 0.0)) <= 1e-12 &&
           std::abs(p.value("shadows", 0.0)) <= 1e-12 &&
           std::abs(p.value("split_shadow", 0.25) - 0.25) <= 1e-12 &&
           std::abs(p.value("split_midtone", 0.50) - 0.50) <= 1e-12 &&
           std::abs(p.value("split_highlight", 0.75) - 0.75) <= 1e-12;
}

template <typename ParseDoubleFn, typename AddSkippedFn>
inline bool applyHuePreservingXmpMetadata(
    bool useHuePreserving,
    bool hasCompositeCurve,
    bool hasParam,
    const std::map<std::string, std::string>& scalarMap,
    ParseDoubleFn&& parseDoubleStrict,
    AddSkippedFn&& addSkipped,
    Json& values
) {
    if (!useHuePreserving) {
        return false;
    }
    // 整块曲线仍在默认状态（点曲线未改动、参数曲线四段全 0 且分割点 25/50/75）时不写新字段，与开关关闭逐字节一致
    const bool hasActiveParam =
        hasParam && values.contains("light.curve.parametric") &&
        !isDefaultXmpParametricJson(values.at("light.curve.parametric"));
    if (!hasCompositeCurve && !hasActiveParam) {
        return false;
    }

    double refineSat = 100.0;
    bool hasNonDefaultRefineSat = false;
    if (const auto it = scalarMap.find("CurveRefineSaturation"); it != scalarMap.end()) {
        double rawVal = 100.0;
        if (!parseDoubleStrict(it->second, rawVal)) {
            addSkipped("CurveRefineSaturation", "unsupported_value", "Non-numeric value: " + it->second);
        } else {
            refineSat = std::clamp(rawVal, 0.0, 100.0);
            hasNonDefaultRefineSat = (std::abs(refineSat - 100.0) > 1e-12);
        }
    }

    if (hasCompositeCurve) {
        values["light.curve"]["algorithm"] = "hue_preserving";
        if (hasNonDefaultRefineSat) {
            values["light.curve"]["refine_saturation"] = refineSat;
        }
    } else if (hasActiveParam && hasNonDefaultRefineSat) {
        values["light.curve"] = {
            {"mode", "legacy"},
            {"points", Json::array()},
            {"algorithm", "hue_preserving"},
            {"refine_saturation", refineSat},
        };
    }
    if (hasParam) {
        values["light.curve.parametric"]["algorithm"] = "hue_preserving";
    }
    return true;
}

} // namespace sony2fuji::xmp::curve_detail
