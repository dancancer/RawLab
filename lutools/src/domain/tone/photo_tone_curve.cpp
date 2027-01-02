#include "domain/tone/photo_tone_curve.h"
#include "domain/tone/parametric_tables.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <stdexcept>

#ifndef SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING
#define SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING 0
#endif

namespace sony2fuji {
namespace {

std::atomic<int> gNewToneCurveAlgorithmOverrideForTesting{-1};

constexpr ToneCurveAlgorithm compiledDefaultNewToneCurveAlgorithm() noexcept {
#if SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING
    return ToneCurveAlgorithm::HuePreserving;
#else
    return ToneCurveAlgorithm::PerChannel;
#endif
}

double productRatio(double a, double b, double c) {
    if (a == 0 || b == 0) return 0;
    int ea, eb, ec;
    const double ma = std::frexp(a, &ea), mb = std::frexp(b, &eb), mc = std::frexp(c, &ec);
    return std::ldexp(ma * mb / mc, ea + eb - ec);
}

double innerTangent(double target, double left, double right, double dyLeft, double dyRight) {
    if (dyLeft == 0 || dyRight == 0) return 0;
    const double scale = std::max(left, right), a = left / scale, b = right / scale;
    const double w1 = 2 * b + a, w2 = b + 2 * a;
    int el, er, eyl, eyr, et;
    const double ml = std::frexp(left, &el), mr = std::frexp(right, &er);
    const double myl = std::frexp(dyLeft, &eyl), myr = std::frexp(dyRight, &eyr);
    const double mt = std::frexp(target, &et);
    const int exponent = std::max(el - eyl, er - eyr);
    const double denominator = std::ldexp(w1 * ml / myl, el - eyl - exponent)
        + std::ldexp(w2 * mr / myr, er - eyr - exponent);
    return std::ldexp(mt * (w1 + w2) / denominator, et - exponent);
}

double endTangent(double h0, double h1, double dy0, double dy1) {
    if (dy0 == 0) return 0;
    const double fraction = h0 / (h0 + h1);
    const double tangent = (1 + fraction) * dy0 - fraction * productRatio(h0, dy1, h1);
    return std::clamp(tangent, 0.0, 3 * dy0);
}

}

ToneCurveAlgorithm defaultNewToneCurveAlgorithm() noexcept {
    const int overrideVal = gNewToneCurveAlgorithmOverrideForTesting.load(std::memory_order_relaxed);
    if (overrideVal == static_cast<int>(ToneCurveAlgorithm::PerChannel)) {
        return ToneCurveAlgorithm::PerChannel;
    }
    if (overrideVal == static_cast<int>(ToneCurveAlgorithm::HuePreserving)) {
        return ToneCurveAlgorithm::HuePreserving;
    }
    return compiledDefaultNewToneCurveAlgorithm();
}

ScopedNewToneCurveAlgorithmForTesting::ScopedNewToneCurveAlgorithmForTesting(ToneCurveAlgorithm algorithm) noexcept
    : previous_(gNewToneCurveAlgorithmOverrideForTesting.exchange(
          static_cast<int>(algorithm), std::memory_order_relaxed)) {}

ScopedNewToneCurveAlgorithmForTesting::~ScopedNewToneCurveAlgorithmForTesting() noexcept {
    gNewToneCurveAlgorithmOverrideForTesting.store(previous_, std::memory_order_relaxed);
}

bool ToneCurveParametricConfig::valid() const noexcept {
    const float bands[] = {highlights, lights, darks, shadows};
    for (float v : bands) {
        if (!std::isfinite(v) || v < -100.0f || v > 100.0f) return false;
    }
    if (!std::isfinite(splitShadow) || !std::isfinite(splitMidtone) || !std::isfinite(splitHighlight)) {
        return false;
    }
    if (splitShadow < 0.05f || splitShadow > 0.45f ||
        splitMidtone < 0.25f || splitMidtone > 0.75f ||
        splitHighlight < 0.55f || splitHighlight > 0.95f) {
        return false;
    }
    return (splitShadow + 0.02f <= splitMidtone + 1e-6f) &&
           (splitMidtone + 0.02f <= splitHighlight + 1e-6f);
}

bool ToneCurveParametricConfig::active() const noexcept {
    return highlights != 0.0f || lights != 0.0f || darks != 0.0f || shadows != 0.0f;
}

bool validToneCurve(
    const ToneCurveConfig& config,
    ToneCurveEndpoints endpoints,
    ToneCurveAlgorithm algorithm
) {
    if (config.mode == ToneCurveMode::Legacy) return config.count == 0;
    if (config.mode != ToneCurveMode::Custom || config.count < 2 || config.count > kToneCurveMaxPoints) return false;
    const bool allowDecreasingY = (algorithm == ToneCurveAlgorithm::HuePreserving);
    for (uint32_t i = 0; i < config.count; ++i) {
        const auto p = config.points[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || p.x < 0 || p.x > 1 || p.y < 0 || p.y > 1) return false;
        if (i && (p.x <= config.points[i - 1].x || (!allowDecreasingY && p.y < config.points[i - 1].y))) return false;
    }
    if (algorithm == ToneCurveAlgorithm::HuePreserving) return true;
    const auto first = config.points[0], last = config.points[config.count - 1];
    if (endpoints == ToneCurveEndpoints::Free) return true;
    if (first.x != 0 || last.x != 1) return false;
    return endpoints == ToneCurveEndpoints::FreeY || (first.y == 0 && last.y == 1);
}

ToneCurve::ToneCurve(
    const ToneCurveConfig& config,
    ToneCurveEndpoints endpoints,
    ToneCurveAlgorithm algorithm
) : algorithm_(algorithm) {
    if (!validToneCurve(config, endpoints, algorithm)) throw std::invalid_argument("invalid tone curve");
    custom_ = config.mode == ToneCurveMode::Custom;
    if (!custom_) return;
    count_ = config.count - 1;
    double h[32]{}, dy[32]{};
    active_ = config.points[0].x != 0.0 || config.points[count_].x != 1.0;
    for (uint32_t i = 0; i < count_; ++i) {
        h[i] = config.points[i + 1].x - config.points[i].x;
        dy[i] = config.points[i + 1].y - config.points[i].y;
        active_ |= config.points[i].x != config.points[i].y;
    }
    active_ |= config.points[count_].x != config.points[count_].y;
    if (!active_) return;
    if (algorithm_ == ToneCurveAlgorithm::HuePreserving) {
        // 自然边界 C2 三次样条：两端二阶导数为 0，中间用追赶法求解严格对角占优三对角方程组
        double m[33]{};
        if (count_ > 1) {
            double cPrime[33]{};
            double dPrime[33]{};
            for (uint32_t i = 1; i < count_; ++i) {
                const double a = h[i - 1];
                const double b = 2.0 * (h[i - 1] + h[i]);
                const double c = h[i];
                const double rhs = 6.0 * (dy[i] / h[i] - dy[i - 1] / h[i - 1]);
                const double denom = (i == 1) ? b : (b - a * cPrime[i - 1]);
                cPrime[i] = c / denom;
                dPrime[i] = (i == 1) ? (rhs / denom) : ((rhs - a * dPrime[i - 1]) / denom);
            }
            m[count_ - 1] = dPrime[count_ - 1];
            for (uint32_t k = count_ - 1; k > 1; --k) {
                const uint32_t i = k - 1;
                m[i] = dPrime[i] - cPrime[i] * m[i + 1];
            }
        }
        for (uint32_t i = 0; i < count_; ++i) {
            auto& s = segments_[i];
            const double h2Over6 = (h[i] * h[i]) / 6.0;
            const double t0 = dy[i] - h2Over6 * (2.0 * m[i] + m[i + 1]);
            const double t1 = dy[i] + h2Over6 * (m[i] + 2.0 * m[i + 1]);
            s = {config.points[i].x, config.points[i + 1].x, config.points[i].y, config.points[i + 1].y, t0, t1};
            const float gpuWidth = static_cast<float>(s.x1) - static_cast<float>(s.x0);
            const double maxSlope = std::max({3.0 * std::abs(dy[i]), std::abs(t0), std::abs(t1)}) / h[i];
            if (gpuWidth < std::numeric_limits<float>::min() || maxSlope > 16.0) {
                gpuSupported_ = false;
            }
        }
        return;
    }
    for (uint32_t i = 0; i < count_; ++i) {
        auto& s = segments_[i];
        s = {config.points[i].x, config.points[i + 1].x, config.points[i].y, config.points[i + 1].y, dy[i], dy[i]};
        if (count_ > 1) {
            s.tangent0 = i == 0 ? endTangent(h[0], h[1], dy[0], dy[1])
                : innerTangent(h[i], h[i - 1], h[i], dy[i - 1], dy[i]);
            s.tangent1 = i + 1 == count_ ? endTangent(h[i], h[i - 1], dy[i], dy[i - 1])
                : innerTangent(h[i], h[i], h[i + 1], dy[i], dy[i + 1]);
        }
        const float gpuWidth = static_cast<float>(s.x1) - static_cast<float>(s.x0);
        if (gpuWidth < std::numeric_limits<float>::min() || 3 * dy[i] / h[i] > 16)
            gpuSupported_ = false;
    }
}

double ToneCurve::evaluate(double value) const {
    if (!active_) return value;
    if (value <= segments_[0].x0) return segments_[0].y0;
    if (value >= segments_[count_ - 1].x1) return segments_[count_ - 1].y1;
    uint32_t index = 0;
    while (index + 1 < count_ && value > segments_[index].x1) ++index;
    const auto& s = segments_[index];
    const double t = (value - s.x0) / (s.x1 - s.x0), u = 1 - t;
    const double result = (1 + 2 * t) * u * u * s.y0 + t * u * u * s.tangent0
        + t * t * (3 - 2 * t) * s.y1 - t * t * u * s.tangent1;
    if (algorithm_ == ToneCurveAlgorithm::HuePreserving) {
        return std::clamp(result, 0.0, 1.0);
    }
    return std::clamp(result, s.y0, s.y1);
}

namespace {

double smoothstepBump(double x, double left, double center, double right) noexcept {
    if (x <= left || x >= right) return 0.0;
    const double t = x < center
        ? (x - left) / (center - left)
        : (right - x) / (right - center);
    return t * t * (3.0 - 2.0 * t);
}

// 保色相参数曲线：sRGB -> 线性光 -> 三点分式线性变换归一化坐标 t -> 16 张 65 点单档光滑表（两步过渡）-> 预烤 4097 点 1D LUT
double srgbToLinear01(double u) noexcept {
    if (u <= 0.0) return 0.0;
    if (u >= 1.0) return 1.0;
    return (u <= 0.04045) ? (u / 12.92) : std::pow((u + 0.055) / 1.055, 2.4);
}

double linearToSrgb01(double x) noexcept {
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    return (x <= 0.0031308) ? (12.92 * x) : (1.055 * std::pow(x, 1.0 / 2.4) - 0.055);
}

double mobius3Pt(double x, double x0, double y0, double x1, double y1, double x2, double y2) noexcept {
    if (x <= x0) return y0;
    if (x >= x2) return y2;
    const double k = ((x1 - x2) / (x1 - x0)) * ((y1 - y0) / (y1 - y2));
    const double r = k * (x - x0) / (x - x2);
    const double denom = 1.0 - r;
    if (std::abs(denom) <= 1e-15) return 0.5 * (y0 + y2);
    return (y0 - r * y2) / denom;
}

double lookup65(const std::array<float, kParametricTablePoints>& tab, double t) noexcept {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    const double pos = t * static_cast<double>(kParametricTableSegments);
    size_t idx = static_cast<size_t>(pos);
    if (idx >= kParametricTableSegments) idx = kParametricTableSegments - 1;
    const double lo = static_cast<double>(tab[idx]);
    const double hi = static_cast<double>(tab[idx + 1]);
    return lo + (hi - lo) * (pos - static_cast<double>(idx));
}

double invert65(const std::array<float, kParametricTablePoints>& tab, double y) noexcept {
    if (y <= 0.0) return 0.0;
    if (y >= 1.0) return 1.0;
    size_t lo = 0, hi = kParametricTableSegments - 1;
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) >> 1;
        if (static_cast<double>(tab[mid]) <= y) lo = mid;
        else hi = mid - 1;
    }
    const double tLo = static_cast<double>(tab[lo]);
    const double span = static_cast<double>(tab[lo + 1]) - tLo;
    const double frac = (span <= 1e-12) ? 0.0 : ((y - tLo) / span);
    return (static_cast<double>(lo) + frac) / static_cast<double>(kParametricTableSegments);
}

double w1Smooth(double r) noexcept {
    return r * (0.8 + 0.2 * r);
}

double w2Smooth(double rem) noexcept {
    return rem * (1.5 - 0.5 * rem);
}

double evalEndpointSegment(
    double t,
    double v,
    const std::array<float, kParametricTablePoints>& tabTwo100,
    const std::array<float, kParametricTablePoints>& tabTwo50,
    const std::array<float, kParametricTablePoints>& tabOne50,
    const std::array<float, kParametricTablePoints>& tabOne100,
    bool twoStageOnPositive
) noexcept {
    if (v == 0.0 || t <= 0.0 || t >= 1.0) return t;
    const double ve = twoStageOnPositive ? -v : v;
    if (ve >= 0.0) {
        const double d50 = lookup65(tabOne50, t) - t;
        const double d100 = lookup65(tabOne100, t) - t;
        return std::clamp(t + 4.0 * ve * (1.0 - ve) * d50 + ve * (2.0 * ve - 1.0) * d100, 0.0, 1.0);
    }
    const double r = std::min(1.0, -ve * 2.0);
    const double t1 = std::clamp(t + w1Smooth(r) * (lookup65(tabTwo50, t) - t), 0.0, 1.0);
    if (ve >= -0.5) return t1;
    const double alpha = w2Smooth((-ve - 0.5) * 2.0);
    const double s2 = lookup65(tabTwo100, invert65(tabTwo50, t1));
    return std::clamp(t1 + alpha * (s2 - t1), 0.0, 1.0);
}

double evalMidtonePair(double t, double vd, double vl) noexcept {
    if ((vd == 0.0 && vl == 0.0) || t <= 0.0 || t >= 1.0) return t;
    double duD1 = 0.0;
    if (vd >= 0.0) {
        const double d50 = lookup65(kParametricDarksP050, t) - t;
        const double d100 = lookup65(kParametricDarksP100, t) - t;
        duD1 = 4.0 * vd * (1.0 - vd) * d50 + vd * (2.0 * vd - 1.0) * d100;
    } else {
        duD1 = w1Smooth(std::min(1.0, -vd * 2.0)) * (lookup65(kParametricDarksM050, t) - t);
    }

    double duL1 = 0.0;
    if (vl <= 0.0) {
        const double a = -vl;
        const double l50 = lookup65(kParametricLightsM050, t) - t;
        const double l100 = lookup65(kParametricLightsM100, t) - t;
        duL1 = 4.0 * a * (1.0 - a) * l50 + a * (2.0 * a - 1.0) * l100;
    } else {
        duL1 = w1Smooth(std::min(1.0, vl * 2.0)) * (lookup65(kParametricLightsP050, t) - t);
    }

    const double t1 = std::clamp(t + duD1 + duL1, 0.0, 1.0);
    const double remD = std::max(0.0, (-vd - 0.5) * 2.0);
    const double remL = std::max(0.0, (vl - 0.5) * 2.0);
    if (remD == 0.0 && remL == 0.0) return t1;

    double du2 = 0.0;
    if (remD > 0.0) {
        const double s2D = lookup65(kParametricDarksM100, invert65(kParametricDarksM050, t1));
        du2 += w2Smooth(remD) * (s2D - t1);
    }
    if (remL > 0.0) {
        const double s2L = lookup65(kParametricLightsP100, invert65(kParametricLightsP050, t1));
        du2 += w2Smooth(remL) * (s2L - t1);
    }
    return std::clamp(t1 + du2, 0.0, 1.0);
}

struct PreparedParametricSplits {
    double ls0 = 0.0;
    double ls1 = 0.0;
    double ls2 = 0.0;
    double sh = 0.0;
    double dk = 0.0;
    double lt = 0.0;
    double hi = 0.0;
};

PreparedParametricSplits prepareParametricParams(const ToneCurveParametricConfig& config) noexcept {
    constexpr double kEps = 1e-4;
    const double c0 = std::clamp(static_cast<double>(config.splitShadow), kEps, 1.0 - 3.0 * kEps);
    const double c1 = std::clamp(static_cast<double>(config.splitMidtone), c0 + kEps, 1.0 - 2.0 * kEps);
    const double c2 = std::clamp(static_cast<double>(config.splitHighlight), c1 + kEps, 1.0 - kEps);
    return {
        srgbToLinear01(c0),
        srgbToLinear01(c1),
        srgbToLinear01(c2),
        std::clamp(static_cast<double>(config.shadows), -100.0, 100.0) / 100.0,
        std::clamp(static_cast<double>(config.darks), -100.0, 100.0) / 100.0,
        std::clamp(static_cast<double>(config.lights), -100.0, 100.0) / 100.0,
        std::clamp(static_cast<double>(config.highlights), -100.0, 100.0) / 100.0
    };
}

double evalPreparedParametricPoint(double x, const PreparedParametricSplits& p) noexcept {
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    if (p.sh == 0.0 && p.dk == 0.0 && p.lt == 0.0 && p.hi == 0.0) return x;

    double lin = srgbToLinear01(x);
    if (p.sh != 0.0 && lin < p.ls1) {
        const double t = mobius3Pt(lin, 0.0, 0.0, p.ls0, 0.5, p.ls1, 1.0);
        const double tp = evalEndpointSegment(
            t, p.sh,
            kParametricShadowsM100, kParametricShadowsM050,
            kParametricShadowsP050, kParametricShadowsP100, false);
        lin = mobius3Pt(tp, 0.0, 0.0, 0.5, p.ls0, 1.0, p.ls1);
    } else if (p.hi != 0.0 && lin > p.ls1) {
        const double t = mobius3Pt(lin, p.ls1, 0.0, p.ls2, 0.5, 1.0, 1.0);
        const double tp = evalEndpointSegment(
            t, p.hi,
            kParametricHighlightsP100, kParametricHighlightsP050,
            kParametricHighlightsM050, kParametricHighlightsM100, true);
        lin = mobius3Pt(tp, 0.0, p.ls1, 0.5, p.ls2, 1.0, 1.0);
    }
    if (p.dk != 0.0 || p.lt != 0.0) {
        const double t = mobius3Pt(lin, 0.0, 0.0, p.ls1, 0.5, 1.0, 1.0);
        const double tp = evalMidtonePair(t, p.dk, p.lt);
        lin = mobius3Pt(tp, 0.0, 0.0, 0.5, p.ls1, 1.0, 1.0);
    }
    return linearToSrgb01(std::clamp(lin, 0.0, 1.0));
}

std::shared_ptr<const ToneCurveParametric::Table> buildHuePreservingParametricTable(
    const ToneCurveParametricConfig& config
) {
    const PreparedParametricSplits prep = prepareParametricParams(config);
    auto table = std::make_shared<ToneCurveParametric::Table>();
    for (int i = 0; i <= kToneCurveLutSize; ++i) {
        const double x = static_cast<double>(i) / static_cast<double>(kToneCurveLutSize);
        (*table)[static_cast<size_t>(i)] = static_cast<float>(evalPreparedParametricPoint(x, prep));
    }
    (*table)[0] = 0.0f;
    (*table)[static_cast<size_t>(kToneCurveLutSize)] = 1.0f;
    return table;
}

}

double evaluateHuePreservingParametric(double x, const ToneCurveParametricConfig& config) noexcept {
    if (!std::isfinite(x)) return x;
    return evalPreparedParametricPoint(x, prepareParametricParams(config));
}

ToneCurveParametric::ToneCurveParametric(
    const ToneCurveParametricConfig& config,
    ToneCurveAlgorithm algorithm
) : algorithm_(algorithm) {
    if (!config.valid()) throw std::invalid_argument("invalid parametric tone curve");
    splits_ = {
        static_cast<double>(config.splitShadow),
        static_cast<double>(config.splitMidtone),
        static_cast<double>(config.splitHighlight)
    };
    if (!config.active()) return;

    active_ = true;
    if (algorithm_ == ToneCurveAlgorithm::HuePreserving) {
        huePreservingTable_ = buildHuePreservingParametricTable(config);
        return;
    }
    const double s0 = splits_[0];
    const double s1 = splits_[1];
    const double s2 = splits_[2];
    const double c0 = 0.5 * s0;
    const double c1 = 0.5 * (s0 + s1);
    const double c2 = 0.5 * (s1 + s2);
    const double c3 = 0.5 * (s2 + 1.0);

    const std::array<double, 4> lefts{0.0, 0.0, s0, s1};
    const std::array<double, 4> centers{c0, c1, c2, c3};
    const std::array<double, 4> rights{s1, s2, 1.0, 1.0};
    constexpr std::array<double, 4> kNominal{0.12, 0.15, 0.15, 0.12};
    const std::array<double, 4> desired{
        (static_cast<double>(config.shadows) / 100.0) * kNominal[0],
        (static_cast<double>(config.darks) / 100.0) * kNominal[1],
        (static_cast<double>(config.lights) / 100.0) * kNominal[2],
        (static_cast<double>(config.highlights) / 100.0) * kNominal[3]
    };

    const std::array<double, 9> knots{0.0, c0, s0, c1, s1, c2, s2, c3, 1.0};
    double minDeriv = 0.0;
    for (size_t m = 0; m < 8; ++m) {
        const double x0 = knots[m];
        const double x1 = knots[m + 1];
        const double mid = 0.5 * (x0 + x1);
        double A = 0.0, B = 0.0, C = 0.0;
        for (size_t i = 0; i < 4; ++i) {
            if (desired[i] == 0.0) continue;
            if (lefts[i] < mid && mid < centers[i]) {
                const double w = centers[i] - lefts[i];
                const double k = desired[i] * 6.0 / (w * w * w);
                A += -k;
                B += k * (lefts[i] + centers[i]);
                C += -k * (lefts[i] * centers[i]);
            } else if (centers[i] < mid && mid < rights[i]) {
                const double w = rights[i] - centers[i];
                const double k = -desired[i] * 6.0 / (w * w * w);
                A += -k;
                B += k * (centers[i] + rights[i]);
                C += -k * (centers[i] * rights[i]);
            }
        }
        auto evalQ = [&](double x) { return (A * x + B) * x + C; };
        minDeriv = std::min(minDeriv, evalQ(x0));
        minDeriv = std::min(minDeriv, evalQ(x1));
        if (A > 0.0) {
            const double xv = -B / (2.0 * A);
            if (xv > x0 && xv < x1) {
                minDeriv = std::min(minDeriv, evalQ(xv));
            }
        }
    }

    const double scale = minDeriv < -0.95 ? 0.95 / (-minDeriv) : 1.0;
    for (size_t i = 0; i < 4; ++i) {
        amps_[i] = desired[i] * scale;
    }
}

double ToneCurveParametric::evaluate(double value) const noexcept {
    if (!active_) return value;
    if (algorithm_ == ToneCurveAlgorithm::HuePreserving && huePreservingTable_) {
        if (!std::isfinite(value)) return value;
        if (value <= 0.0) return 0.0;
        if (value >= 1.0) return 1.0;
        const double scaled = value * static_cast<double>(kToneCurveLutSize);
        const int idx = std::clamp(static_cast<int>(scaled), 0, kToneCurveLutSize - 1);
        const double frac = scaled - static_cast<double>(idx);
        const double lo = static_cast<double>((*huePreservingTable_)[static_cast<size_t>(idx)]);
        const double hi = static_cast<double>((*huePreservingTable_)[static_cast<size_t>(idx + 1)]);
        return lo + (hi - lo) * frac;
    }
    const double x = std::clamp(value, 0.0, 1.0);
    const double s0 = splits_[0];
    const double s1 = splits_[1];
    const double s2 = splits_[2];
    const double dx =
        amps_[0] * smoothstepBump(x, 0.0, 0.5 * s0, s1) +
        amps_[1] * smoothstepBump(x, 0.0, 0.5 * (s0 + s1), s2) +
        amps_[2] * smoothstepBump(x, s0, 0.5 * (s1 + s2), 1.0) +
        amps_[3] * smoothstepBump(x, s1, 0.5 * (s2 + 1.0), 1.0);
    return std::clamp(x + dx, 0.0, 1.0);
}

ToneCurveLut::ToneCurveLut(const ToneCurve& curve) {
    if (!curve.active() || curve.count() == 0) return;
    active = true;
    fallbackCurve = &curve;

    const auto& first = curve.segment(0);
    const auto& last = curve.segment(curve.count() - 1);
    x0 = static_cast<float>(first.x0);
    y0 = static_cast<float>(first.y0);
    x1 = static_cast<float>(last.x1);
    y1 = static_cast<float>(last.y1);

    const float span = x1 - x0;
    if (!curve.gpuSupported() || !(span > 0.0f)) {
        return;
    }
    constexpr double kMinSegWidth = 4.0 / static_cast<double>(kTableSize);
    for (uint32_t i = 0; i < curve.count(); ++i) {
        const auto& s = curve.segment(i);
        if ((s.x1 - s.x0) < kMinSegWidth) {
            return;
        }
    }

    const float computedScale = static_cast<float>(kTableSize) / span;
    if (!std::isfinite(computedScale) || !(computedScale > 0.0f)) {
        return;
    }

    useLut = true;
    scale = computedScale;
    const double spanD = last.x1 - first.x0;
    for (int i = 0; i <= kTableSize; ++i) {
        const double x = first.x0 + (static_cast<double>(i) / static_cast<double>(kTableSize)) * spanD;
        table[static_cast<size_t>(i)] = static_cast<float>(curve.evaluate(x));
    }
    table[0] = y0;
    table[kTableSize] = y1;
}

ToneCurveParametricLut::ToneCurveParametricLut(const ToneCurveParametric& parametric) {
    if (!parametric.active()) return;
    active = true;
    if (const auto* prebaked = parametric.prebakedTable()) {
        table = *prebaked;
        return;
    }
    for (int i = 0; i <= kTableSize; ++i) {
        const double x = static_cast<double>(i) / static_cast<double>(kTableSize);
        table[static_cast<size_t>(i)] = static_cast<float>(parametric.evaluate(x));
    }
    table[0] = 0.0f;
    table[kTableSize] = 1.0f;
}

}
