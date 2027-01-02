#pragma once

#include "domain/color/scopes.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace sony2fuji::scopes_detail {

inline double evaluateSdrLegacySCurve(double x, float sCurve) noexcept {
    const double v = std::clamp(x, 0.0, 1.0);
    if (!std::isfinite(sCurve) || std::abs(sCurve) <= 1e-6f) {
        return v;
    }
    const float t = std::clamp(sCurve, -1.0f, 1.0f);
    const float sign = t >= 0.0f ? 1.0f : -1.0f;
    const float cs = sign * std::pow(std::abs(t), 1.2f);
    const double p1 = static_cast<double>(std::clamp(0.25f - cs * 0.2f, 0.0f, 1.0f));
    const double p2 = static_cast<double>(std::clamp(0.50f + cs * 0.05f, 0.0f, 1.0f));
    const double p3 = static_cast<double>(std::clamp(0.75f + cs * 0.2f, 0.0f, 1.0f));
    if (v <= 0.25) return p1 * (v / 0.25);
    if (v <= 0.50) return p1 + (p2 - p1) * ((v - 0.25) / 0.25);
    if (v <= 0.75) return p2 + (p3 - p2) * ((v - 0.50) / 0.25);
    return p3 + (1.0 - p3) * ((v - 0.75) / 0.25);
}

inline double evaluateScopeChannel(const ScopeToneCurveSet& set, size_t channel, double x) noexcept {
    double v = std::clamp(x, 0.0, 1.0);
    if (!set.active) return v;
    if (channel == 0) {
        if (set.parametric.active()) {
            v = set.parametric.evaluate(v);
        }
        if (set.curves[0].active()) {
            v = set.curves[0].evaluate(v);
        } else if (!set.curves[0].custom() && std::abs(set.sCurve) > 1e-6f) {
            v = evaluateSdrLegacySCurve(v, set.sCurve);
        }
        return std::clamp(v, 0.0, 1.0);
    }
    if (channel < set.curves.size() && set.curves[channel].active()) {
        return std::clamp(set.curves[channel].evaluate(v), 0.0, 1.0);
    }
    return v;
}

inline double invertNonMonotoneScopeChannel(
    const ScopeToneCurveSet& set,
    size_t channel,
    double yc
) noexcept {
    constexpr int kGrid = 256;
    double prevX = 0.0;
    double prevDiff = set.evaluateChannel(channel, 0.0) - yc;
    if (std::abs(prevDiff) <= 1e-12) {
        if (channel < set.curves.size() && set.curves[channel].active() && set.curves[channel].count() > 0 &&
            !(channel == 0 && set.parametric.active())) {
            return std::clamp(set.curves[channel].segment(0).x0, 0.0, 1.0);
        }
        return 0.0;
    }

    bool foundRoot = false;
    double bestLo = 0.0;
    double bestHi = 1.0;
    double bestLoDiff = prevDiff;
    double bestRootDist = 10.0;

    double closestX = 0.0;
    double closestAbsDiff = std::abs(prevDiff);

    for (int i = 1; i <= kGrid; ++i) {
        const double curX = static_cast<double>(i) / static_cast<double>(kGrid);
        const double curDiff = set.evaluateChannel(channel, curX) - yc;
        const double absDiff = std::abs(curDiff);
        if (absDiff < closestAbsDiff) {
            closestAbsDiff = absDiff;
            closestX = curX;
        }
        if ((prevDiff <= 0.0 && curDiff >= 0.0) || (prevDiff >= 0.0 && curDiff <= 0.0)) {
            const double mid = 0.5 * (prevX + curX);
            const double dist = std::abs(mid - yc);
            if (!foundRoot || dist < bestRootDist) {
                foundRoot = true;
                bestRootDist = dist;
                bestLo = prevX;
                bestHi = curX;
                bestLoDiff = prevDiff;
            }
        }
        prevX = curX;
        prevDiff = curDiff;
    }

    if (foundRoot) {
        double lo = bestLo;
        double hi = bestHi;
        double loDiff = bestLoDiff;
        for (int iter = 0; iter < 40; ++iter) {
            const double mid = 0.5 * (lo + hi);
            const double midDiff = set.evaluateChannel(channel, mid) - yc;
            if (std::abs(midDiff) <= 1e-12) {
                return mid;
            }
            if ((loDiff <= 0.0 && midDiff <= 0.0) || (loDiff >= 0.0 && midDiff >= 0.0)) {
                lo = mid;
                loDiff = midDiff;
            } else {
                hi = mid;
            }
        }
        return 0.5 * (lo + hi);
    }

    // 目标值超出曲线值域时，在最近网格点邻域做黄金分割细化，若有内移端点则落到端点横坐标
    const double step = 1.0 / static_cast<double>(kGrid);
    double a = std::max(0.0, closestX - step);
    double b = std::min(1.0, closestX + step);
    constexpr double kInvPhi = 0.6180339887498948482;
    for (int iter = 0; iter < 28; ++iter) {
        const double c = b - (b - a) * kInvPhi;
        const double d = a + (b - a) * kInvPhi;
        const double fc = std::abs(set.evaluateChannel(channel, c) - yc);
        const double fd = std::abs(set.evaluateChannel(channel, d) - yc);
        if (fc <= fd) {
            b = d;
        } else {
            a = c;
        }
    }
    double xBest = 0.5 * (a + b);
    if (channel < set.curves.size() && set.curves[channel].active() && set.curves[channel].count() > 0 &&
        !(channel == 0 && set.parametric.active())) {
        const double x0 = std::clamp(set.curves[channel].segment(0).x0, 0.0, 1.0);
        const double x1 = std::clamp(set.curves[channel].segment(set.curves[channel].count() - 1).x1, 0.0, 1.0);
        if (xBest <= x0 + 1e-6) return x0;
        if (xBest >= x1 - 1e-6) return x1;
    }
    return xBest;
}

} // namespace sony2fuji::scopes_detail
