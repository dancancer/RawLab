#include "domain/tone/photo_tone_curve.h"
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

// 保色相参数曲线（在 260p 数值表交付前采用实测拟合系数）：Gamma 2.2 域 Bernstein 多项式 + 分割点共轭重映射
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

double srgbToGamma22(double x) noexcept {
    return (x > 0.0) ? std::pow(srgbToLinear01(x), 1.0 / 2.2) : 0.0;
}

double gamma22ToSrgb(double u) noexcept {
    const double c = std::clamp(u, 0.0, 1.0);
    return linearToSrgb01(std::pow(c, 2.2));
}

struct NotAKnotSpline4 {
    std::array<double, 4> xs{};
    std::array<double, 4> ys{};
    std::array<double, 3> h{};
    std::array<double, 4> m{};

    NotAKnotSpline4(std::array<double, 4> inXs, std::array<double, 4> inYs) noexcept
        : xs(inXs), ys(inYs) {
        for (size_t i = 0; i < 3; ++i) h[i] = xs[i + 1] - xs[i];
        double mat[4][5]{};
        mat[0][0] = -h[1];
        mat[0][1] = h[0] + h[1];
        mat[0][2] = -h[0];
        mat[1][0] = h[0];
        mat[1][1] = 2.0 * (h[0] + h[1]);
        mat[1][2] = h[1];
        mat[1][4] = 6.0 * ((ys[2] - ys[1]) / h[1] - (ys[1] - ys[0]) / h[0]);
        mat[2][1] = h[1];
        mat[2][2] = 2.0 * (h[1] + h[2]);
        mat[2][3] = h[2];
        mat[2][4] = 6.0 * ((ys[3] - ys[2]) / h[2] - (ys[2] - ys[1]) / h[1]);
        mat[3][1] = -h[2];
        mat[3][2] = h[1] + h[2];
        mat[3][3] = -h[1];

        for (int col = 0; col < 4; ++col) {
            int piv = col;
            for (int r = col + 1; r < 4; ++r) {
                if (std::abs(mat[r][col]) > std::abs(mat[piv][col])) piv = r;
            }
            if (piv != col) {
                for (int j = col; j < 5; ++j) std::swap(mat[col][j], mat[piv][j]);
            }
            const double diag = mat[col][col];
            if (std::abs(diag) < 1e-15) continue;
            for (int j = col; j < 5; ++j) mat[col][j] /= diag;
            for (int r = 0; r < 4; ++r) {
                if (r != col && mat[r][col] != 0.0) {
                    const double factor = mat[r][col];
                    for (int j = col; j < 5; ++j) mat[r][j] -= factor * mat[col][j];
                }
            }
        }
        for (size_t i = 0; i < 4; ++i) m[i] = mat[i][4];
    }

    double eval(double v) const noexcept {
        if (v <= xs[0]) return ys[0];
        if (v >= xs[3]) return ys[3];
        size_t idx = 0;
        while (idx + 1 < 3 && v > xs[idx + 1]) ++idx;
        const double hi = h[idx];
        const double dxL = xs[idx + 1] - v;
        const double dxR = v - xs[idx];
        const double val = m[idx] * (dxL * dxL * dxL) / (6.0 * hi)
            + m[idx + 1] * (dxR * dxR * dxR) / (6.0 * hi)
            + (ys[idx] - m[idx] * hi * hi / 6.0) * (dxL / hi)
            + (ys[idx + 1] - m[idx + 1] * hi * hi / 6.0) * (dxR / hi);
        return std::clamp(val, 0.0, 1.0);
    }
};

double evalMidtoneQuadWarp(double s1, double v) noexcept {
    if (v <= 0.0) return 0.0;
    if (v >= 1.0) return 1.0;
    const double l1 = (v * (v - 1.0)) / (s1 * (s1 - 1.0));
    const double l2 = (v * (v - s1)) / (1.0 - s1);
    return std::clamp(0.5 * l1 + l2, 0.0, 1.0);
}

template <size_t N>
double invertMonotoneTable(const std::array<double, N>& ys, double target) noexcept {
    if (target <= ys.front()) return 0.0;
    if (target >= ys.back()) return 1.0;
    size_t lo = 0, hi = N - 2;
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) >> 1;
        if (ys[mid] <= target) lo = mid;
        else hi = mid - 1;
    }
    const double span = std::max(1e-12, ys[lo + 1] - ys[lo]);
    return (static_cast<double>(lo) + (target - ys[lo]) / span) / static_cast<double>(N - 1);
}

std::shared_ptr<const ToneCurveParametric::Table> buildHuePreservingParametricTable(
    const ToneCurveParametricConfig& config
) {
    constexpr double kU05 = 0.4962272059936065;
    constexpr std::array<double, 12> kCSh{
        0.09572659, 0.45420149, -0.01176427, 0.1276162,
        -0.18419365, 0.09364119, -0.01074862, -0.00555606,
        0.17625788, -0.30784385, 0.43999853, -0.08845587
    };
    constexpr std::array<double, 12> kCHi{
        0.32773318, 0.4185194, 0.0954761, 0.1310702,
        -0.05308852, -0.0311473, 0.09230735, -0.01517523,
        -0.05711445, -0.09106024, 0.32335715, -0.02975767
    };
    constexpr std::array<double, 15> kCDk{
        0.15301173, 0.40740464, -0.06497703, 0.17788316, -0.02738542,
        -0.12569498, 0.04698338, 0.03420142, -0.02710434, 0.00575322,
        0.06405387, -0.22653088, 0.49501262, -0.20546432, 0.05277935
    };
    constexpr std::array<double, 15> kCLt{
        -0.03020158, 0.1178349, -0.10181881, 0.44900454, 0.36834101,
        0.0128922, -0.03599229, -0.00776357, 0.18387153, -0.09967984,
        0.06690727, -0.28032465, 0.53448005, -0.12033959, -0.14652496
    };
    constexpr std::array<double, 5> kCCross{
        -0.11316501, 0.04023751, 0.34987264, -0.3731205, 0.04788061
    };

    const double vSh = static_cast<double>(config.shadows) / 100.0;
    const double vDk = static_cast<double>(config.darks) / 100.0;
    const double vLt = static_cast<double>(config.lights) / 100.0;
    const double vHi = static_cast<double>(config.highlights) / 100.0;
    const double s0 = static_cast<double>(config.splitShadow);
    const double s1 = static_cast<double>(config.splitMidtone);
    const double s2 = static_cast<double>(config.splitHighlight);

    const NotAKnotSpline4 wSh({0.0, s0, s1, 1.0}, {0.0, 0.25, 0.50, 1.0});
    const NotAKnotSpline4 wHi({0.0, s1, s2, 1.0}, {0.0, 0.50, 0.75, 1.0});

    constexpr size_t kWarpGrid = 1024;
    std::array<double, kWarpGrid> tabSh{};
    std::array<double, kWarpGrid> tabMid{};
    std::array<double, kWarpGrid> tabHi{};
    for (size_t i = 0; i < kWarpGrid; ++i) {
        const double xg = static_cast<double>(i) / static_cast<double>(kWarpGrid - 1);
        tabSh[i] = wSh.eval(xg);
        tabMid[i] = evalMidtoneQuadWarp(s1, xg);
        tabHi[i] = wHi.eval(xg);
    }

    auto evalHalfBasis = [](double t, double v, const std::array<double, 12>& coeffs) noexcept -> double {
        const double omt = 1.0 - t;
        const double omt2 = omt * omt;
        const double t2 = t * t;
        const std::array<double, 4> bs{
            6.0 * t * (omt2 * omt2 * omt),
            15.0 * t2 * (omt2 * omt2),
            20.0 * (t2 * t) * (omt2 * omt),
            15.0 * (t2 * t2) * omt2
        };
        const std::array<double, 3> vt{v, v * v, v * std::abs(v)};
        double sum = 0.0;
        size_t idx = 0;
        for (double a : vt) {
            for (double b : bs) {
                sum += coeffs[idx++] * (a * b);
            }
        }
        return sum;
    };

    auto canSh = [&](double xCan) noexcept -> double {
        if (vSh == 0.0 || xCan <= 0.0 || xCan >= 0.50) return xCan;
        const double u = srgbToGamma22(xCan);
        const double du = kU05 * evalHalfBasis(u / kU05, vSh, kCSh);
        return gamma22ToSrgb(u + du);
    };

    auto canHi = [&](double xCan) noexcept -> double {
        if (vHi == 0.0 || xCan <= 0.50 || xCan >= 1.0) return xCan;
        const double u = srgbToGamma22(xCan);
        const double du = (1.0 - kU05) * evalHalfBasis((1.0 - u) / (1.0 - kU05), vHi, kCHi);
        return gamma22ToSrgb(u + du);
    };

    auto canMid = [&](double xCan) noexcept -> double {
        if ((vDk == 0.0 && vLt == 0.0) || xCan <= 0.0 || xCan >= 1.0) return xCan;
        const double u = srgbToGamma22(xCan);
        const double omu = 1.0 - u;
        const double omu2 = omu * omu;
        const double u2 = u * u;
        const std::array<double, 5> bs{
            6.0 * u * (omu2 * omu2 * omu),
            15.0 * u2 * (omu2 * omu2),
            20.0 * (u2 * u) * (omu2 * omu),
            15.0 * (u2 * u2) * omu2,
            6.0 * (u2 * u2 * u) * omu
        };
        double du = 0.0;
        if (vDk != 0.0) {
            const std::array<double, 3> vtd{vDk, vDk * vDk, vDk * std::abs(vDk)};
            size_t idx = 0;
            for (double a : vtd) {
                for (double b : bs) du += kCDk[idx++] * (a * b);
            }
        }
        if (vLt != 0.0) {
            const std::array<double, 3> vtl{vLt, vLt * vLt, vLt * std::abs(vLt)};
            size_t idx = 0;
            for (double a : vtl) {
                for (double b : bs) du += kCLt[idx++] * (a * b);
            }
        }
        if (vDk != 0.0 && vLt != 0.0) {
            const double cross = vDk * vLt;
            for (size_t i = 0; i < 5; ++i) du += kCCross[i] * (cross * bs[i]);
        }
        return gamma22ToSrgb(u + du);
    };

    auto table = std::make_shared<ToneCurveParametric::Table>();
    for (int i = 0; i <= kToneCurveLutSize; ++i) {
        double x = static_cast<double>(i) / static_cast<double>(kToneCurveLutSize);
        if (vSh != 0.0 && x < s1) {
            x = invertMonotoneTable(tabSh, canSh(wSh.eval(x)));
        } else if (vHi != 0.0 && x > s1) {
            x = invertMonotoneTable(tabHi, canHi(wHi.eval(x)));
        }
        if (vDk != 0.0 || vLt != 0.0) {
            x = invertMonotoneTable(tabMid, canMid(evalMidtoneQuadWarp(s1, x)));
        }
        (*table)[static_cast<size_t>(i)] = static_cast<float>(std::clamp(x, 0.0, 1.0));
    }
    (*table)[0] = 0.0f;
    (*table)[static_cast<size_t>(kToneCurveLutSize)] = 1.0f;
    return table;
}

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
