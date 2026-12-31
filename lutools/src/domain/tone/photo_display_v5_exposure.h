#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/recipe/adjustment_field_spec.generated.h"
#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace sony2fuji {

struct DisplayV5CurveData {
    static constexpr int kKnotCount = 20;
    static constexpr int kSegCount = kKnotCount - 1;
    static constexpr int kLutSize = 4097;

    std::array<double, kKnotCount> knotsE{};
    std::array<double, kKnotCount> knotsH{};
    std::array<double, kSegCount> c0{};
    std::array<double, kSegCount> c1{};
    std::array<double, kSegCount> c2{};
    std::array<double, kSegCount> c3{};
    double xi0 = 0.0;
    double xiMax = 0.0;
    double h0 = 0.0;
    double hMax = 0.0;
    double invHSpan = 0.0;
    float xiMaxF = 0.0f;
    float invXiMaxF = 0.0f;

    // 4097-point sqrt-indexed LUTs (+1 sentinel slot equal to [4096] for branchless lookup).
    std::array<float, kLutSize + 1> unESqrtLut{};
    std::array<float, kLutSize + 1> reESqrtLut{};
};

struct DisplayV5ExposureWbParams {
    bool active = false;
    // Row-major 3x3 matrix in linear ProPhoto(D50) space with 2^EV already folded in.
    std::array<float, 9> proPhotoMatrix{
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };

    uint64_t hash() const noexcept {
        uint64_t h = 14695981039346656037ull;
        auto mixByte = [&](uint8_t b) noexcept {
            h ^= b;
            h *= 1099511628211ull;
        };
        mixByte(active ? 1u : 0u);
        if (active) {
            for (float v : proPhotoMatrix) {
                const float canon = (v == 0.0f) ? 0.0f : v;
                uint32_t bits = 0;
                std::memcpy(&bits, &canon, sizeof(bits));
                for (int i = 0; i < 4; ++i) {
                    mixByte(static_cast<uint8_t>((bits >> (i * 8)) & 0xFFu));
                }
            }
        }
        return h;
    }
};

// Shared with Shared/specs/adjustment-fields-v1.json (color.white_balance.temperature_kelvin.display_v5_relative_scale).
inline constexpr double kDisplayV5RelativeWbZeroKelvin = adjustment_field_spec::DisplayV5RelativeWb::kZeroKelvin;
inline constexpr double kDisplayV5RelativeWbMiredPerUnit = adjustment_field_spec::DisplayV5RelativeWb::kMiredPerUnit;
inline constexpr double kDisplayV5RelativeWbSliderMin = adjustment_field_spec::DisplayV5RelativeWb::kSliderMin;
inline constexpr double kDisplayV5RelativeWbSliderMax = adjustment_field_spec::DisplayV5RelativeWb::kSliderMax;

inline float displayV5TempSliderFromKelvin(double kelvin) noexcept {
    if (!std::isfinite(kelvin) || kelvin <= 0.0) return 0.0f;
    const double u = (1e6 / kDisplayV5RelativeWbZeroKelvin - 1e6 / kelvin) / kDisplayV5RelativeWbMiredPerUnit;
    return static_cast<float>(std::clamp(u, kDisplayV5RelativeWbSliderMin, kDisplayV5RelativeWbSliderMax));
}

inline float displayV5KelvinFromTempSlider(double sliderU) noexcept {
    if (!std::isfinite(sliderU) || sliderU == 0.0) {
        return static_cast<float>(kDisplayV5RelativeWbZeroKelvin);
    }
    const double u = std::clamp(sliderU, kDisplayV5RelativeWbSliderMin, kDisplayV5RelativeWbSliderMax);
    return static_cast<float>(1e6 / (1e6 / kDisplayV5RelativeWbZeroKelvin - kDisplayV5RelativeWbMiredPerUnit * u));
}

inline float displayV5TintSlider(double tint) noexcept {
    if (!std::isfinite(tint)) return 0.0f;
    return static_cast<float>(std::clamp(tint, kDisplayV5RelativeWbSliderMin, kDisplayV5RelativeWbSliderMax));
}

namespace display_v5_detail {

using Mat3d = std::array<double, 9>;
using Vec3d = std::array<double, 3>;

inline constexpr Mat3d kProPhotoToXyz{
    0.7976749, 0.1351917, 0.0313534,
    0.2880402, 0.7118741, 0.0000857,
    0.0,       0.0,       0.8252100
};

inline constexpr Mat3d kBradford{
     0.8951,  0.2664, -0.1614,
    -0.7502,  1.7135,  0.0367,
     0.0389, -0.0685,  1.0296
};

inline constexpr Vec3d kD50White{
    0.7976749 + 0.1351917 + 0.0313534,
    0.2880402 + 0.7118741 + 0.0000857,
    0.8252100
};

inline constexpr double kM0 = 199.98556898477017;
inline constexpr double kD0E3 = -3.33505783961164;

inline constexpr std::array<double, 11> kWbKnots{
    -100.0, -75.0, -50.0, -25.0, -10.0, 0.0, 10.0, 25.0, 50.0, 75.0, 100.0
};

inline constexpr std::array<double, 11> kTempMired{
    333.44975248511764, 223.27007447578944, 133.8994430443854, 63.518445010297, 24.56258548889309,
    0.0,
    -23.380193817429245, -56.155074073467404, -104.32338177342899, -143.60507721360773, -172.36942394822836
};

inline constexpr std::array<double, 11> kTempDuv{
    1.4090607446414651, 0.8838915196247399, 0.09483343956526369, 0.14899459667503834, 0.037082360591739416,
    0.0,
    0.05130635015666485, 0.0902532571926713, 0.09720120998099446, -0.2559604737907648, -1.02279831469059
};

inline constexpr std::array<double, 11> kTintMired{
    1.3275224938988686, 0.367872869130224, 0.3797792396508157, 0.16414802195504308, 0.07390282116830349,
    0.0,
    0.036806099116802216, 0.08356502233073115, 0.2389676682651043, 0.42082393169403076, 0.9677559435367584
};

inline constexpr std::array<double, 11> kTintDuv{
    52.927290096879005, 33.92492005508393, 19.16783112566918, 7.889452729932964, 2.75411623492837,
    0.0,
    -2.7328990451991553, -7.74893664154224, -18.29384277574718, -31.14260107278824, -46.43520091474056
};

inline constexpr std::array<double, DisplayV5CurveData::kKnotCount> kCurveKnotsCode{
    0.0, 2.0, 5.0, 10.0, 18.0, 28.0, 42.0, 60.0, 80.0, 105.0,
    130.0, 155.0, 180.0, 200.0, 215.0, 228.0, 238.0, 246.0, 251.0, 255.0
};

inline constexpr std::array<double, DisplayV5CurveData::kKnotCount> kCurveHLog2{
    -10.332350494429429, -9.231879844877792, -8.009712114911265, -7.034855425759472,
    -6.020015249269184, -5.246107319904423, -4.537867207722664, -3.871902568908706,
    -3.272653795883232, -2.6695149040945365, -2.1745427591639324, -1.717062132443706,
    -1.2324852668684159, -0.8173421302116202, -0.44832185487673826, -0.0718885501847426,
    0.29680189410776414, 0.6845847661896958, 1.0796484529094457, 1.3225025020100114
};

inline Mat3d mulMat3d(const Mat3d& a, const Mat3d& b) noexcept {
    Mat3d out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r * 3 + c] = a[r * 3 + 0] * b[0 * 3 + c] +
                             a[r * 3 + 1] * b[1 * 3 + c] +
                             a[r * 3 + 2] * b[2 * 3 + c];
        }
    }
    return out;
}

inline Vec3d mulMat3Vec3d(const Mat3d& m, const Vec3d& v) noexcept {
    return {
        m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
        m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
        m[6] * v[0] + m[7] * v[1] + m[8] * v[2]
    };
}

inline Mat3d invertMat3d(const Mat3d& m) noexcept {
    const double c00 = m[4] * m[8] - m[5] * m[7];
    const double c01 = -(m[3] * m[8] - m[5] * m[6]);
    const double c02 = m[3] * m[7] - m[4] * m[6];
    const double c10 = -(m[1] * m[8] - m[2] * m[7]);
    const double c11 = m[0] * m[8] - m[2] * m[6];
    const double c12 = -(m[0] * m[7] - m[1] * m[6]);
    const double c20 = m[1] * m[5] - m[2] * m[4];
    const double c21 = -(m[0] * m[5] - m[2] * m[3]);
    const double c22 = m[0] * m[4] - m[1] * m[3];
    const double invDet = 1.0 / (m[0] * c00 + m[1] * c01 + m[2] * c02);
    return {
        c00 * invDet, c10 * invDet, c20 * invDet,
        c01 * invDet, c11 * invDet, c21 * invDet,
        c02 * invDet, c12 * invDet, c22 * invDet
    };
}

template <size_t N>
struct Pchip1D {
    std::array<double, N> x{};
    std::array<double, N - 1> c0{};
    std::array<double, N - 1> c1{};
    std::array<double, N - 1> c2{};
    std::array<double, N - 1> c3{};

    static double endSlope(double h0, double h1, double m0, double m1) noexcept {
        double dk = ((2.0 * h0 + h1) * m0 - h0 * m1) / (h0 + h1);
        const bool sameSignM0 = (dk > 0.0 && m0 > 0.0) || (dk < 0.0 && m0 < 0.0) || (dk == 0.0 && m0 == 0.0);
        const bool sameSignM = (m0 > 0.0 && m1 > 0.0) || (m0 < 0.0 && m1 < 0.0) || (m0 == 0.0 && m1 == 0.0);
        if (!sameSignM0) dk = 0.0;
        else if (!sameSignM && std::abs(dk) > std::abs(3.0 * m0)) dk = 3.0 * m0;
        return dk;
    }

    static Pchip1D build(const std::array<double, N>& xs, const std::array<double, N>& ys) noexcept {
        Pchip1D p{};
        p.x = xs;
        std::array<double, N - 1> dx{};
        std::array<double, N - 1> m{};
        for (size_t k = 0; k + 1 < N; ++k) {
            dx[k] = xs[k + 1] - xs[k];
            m[k] = (ys[k + 1] - ys[k]) / dx[k];
        }
        std::array<double, N> d{};
        for (size_t k = 1; k + 1 < N; ++k) {
            if (m[k - 1] * m[k] <= 0.0) {
                d[k] = 0.0;
            } else {
                const double w1 = 2.0 * dx[k] + dx[k - 1];
                const double w2 = dx[k] + 2.0 * dx[k - 1];
                d[k] = (w1 + w2) / (w1 / m[k - 1] + w2 / m[k]);
            }
        }
        d[0] = endSlope(dx[0], dx[1], m[0], m[1]);
        d[N - 1] = endSlope(dx[N - 2], dx[N - 3], m[N - 2], m[N - 3]);
        for (size_t k = 0; k + 1 < N; ++k) {
            p.c0[k] = ys[k];
            p.c1[k] = d[k];
            p.c2[k] = (3.0 * m[k] - 2.0 * d[k] - d[k + 1]) / dx[k];
            p.c3[k] = (d[k] + d[k + 1] - 2.0 * m[k]) / (dx[k] * dx[k]);
        }
        return p;
    }

    double eval(double t, double* outDeriv = nullptr) const noexcept {
        const double tc = std::clamp(t, x.front(), x.back());
        size_t lo = 0;
        size_t hi = N - 2;
        while (lo < hi) {
            const size_t mid = (lo + hi + 1) >> 1;
            if (x[mid] <= tc) lo = mid;
            else hi = mid - 1;
        }
        const double dt = tc - x[lo];
        if (outDeriv) *outDeriv = (3.0 * c3[lo] * dt + 2.0 * c2[lo]) * dt + c1[lo];
        return ((c3[lo] * dt + c2[lo]) * dt + c1[lo]) * dt + c0[lo];
    }
};

struct WbTables {
    Pchip1D<11> tempMired;
    Pchip1D<11> tempDuv;
    Pchip1D<11> tintMired;
    Pchip1D<11> tintDuv;
    Mat3d bx;
    Mat3d invBx;
    Vec3d brW0;
};

inline const WbTables& wbTables() noexcept {
    static const WbTables tables = []() {
        WbTables t{};
        t.tempMired = Pchip1D<11>::build(kWbKnots, kTempMired);
        t.tempDuv = Pchip1D<11>::build(kWbKnots, kTempDuv);
        t.tintMired = Pchip1D<11>::build(kWbKnots, kTintMired);
        t.tintDuv = Pchip1D<11>::build(kWbKnots, kTintDuv);
        t.bx = mulMat3d(kBradford, kProPhotoToXyz);
        t.invBx = invertMat3d(t.bx);
        t.brW0 = mulMat3Vec3d(kBradford, kD50White);
        return t;
    }();
    return tables;
}

inline std::array<double, 2> planckUv(double T) noexcept {
    const double t2 = T * T;
    const double u = (0.860117757 + 1.54118254e-4 * T + 1.28641212e-7 * t2) /
                     (1.0 + 8.42420235e-4 * T + 7.08145163e-7 * t2);
    const double v = (0.317398726 + 4.22806245e-5 * T + 4.20481691e-8 * t2) /
                     (1.0 - 2.89741816e-5 * T + 1.61456053e-7 * t2);
    return {u, v};
}

inline Vec3d whitePointXyz(double mired, double duv) noexcept {
    const double T = 1e6 / mired;
    const auto p = planckUv(T);
    const auto p2 = planckUv(T * 1.001);
    const double qx = p2[0] - p[0];
    const double qy = p2[1] - p[1];
    const double len = std::hypot(qx, qy);
    const double u = p[0] + (-qy / len) * duv;
    const double v = p[1] + (qx / len) * duv;
    const double k = 2.0 * u - 8.0 * v + 4.0;
    const double x = 3.0 * u / k;
    const double y = 2.0 * v / k;
    return {x / y, 1.0, (1.0 - x - y) / y};
}

inline double srgbEncodeDouble(double y) noexcept {
    const double c = std::clamp(y, 0.0, 1.0);
    return (c <= 0.0031308) ? (c * 12.92) : (1.055 * std::pow(c, 1.0 / 2.4) - 0.055);
}

inline double srgbDecodeDouble(double e) noexcept {
    const double c = std::clamp(e, 0.0, 1.0);
    return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

inline float lookupSqrtLut4096(const float* lut, float unitVal) noexcept {
    const float clamped = (unitVal > 0.0f) ? ((unitVal < 1.0f) ? unitVal : 1.0f) : 0.0f;
    const float f = std::sqrt(clamped) * static_cast<float>(DisplayV5CurveData::kLutSize - 1);
    const int idx = static_cast<int>(f);
    const float t = f - static_cast<float>(idx);
    const float v0 = lut[idx];
    return v0 + (lut[idx + 1] - v0) * t;
}

template <typename Fn>
inline RGB huePreserveRgb(const RGB& x, Fn&& fn) noexcept {
    const float mx = std::max({x.r, x.g, x.b});
    const float mn = std::min({x.r, x.g, x.b});
    const float a = fn(mx);
    const float c = fn(mn);
    const float span = mx - mn;
    if (span <= 1e-9f) return RGB(a, a, a);
    const float scale = (a - c) / span;
    return RGB(c + (x.r - mn) * scale, c + (x.g - mn) * scale, c + (x.b - mn) * scale);
}

inline RGB applyRowMajorMat3f(const std::array<float, 9>& m, const RGB& v) noexcept {
    return RGB(
        m[0] * v.r + m[1] * v.g + m[2] * v.b,
        m[3] * v.r + m[4] * v.g + m[5] * v.b,
        m[6] * v.r + m[7] * v.g + m[8] * v.b
    );
}

}  // namespace display_v5_detail

inline const DisplayV5CurveData& displayV5CurveData() noexcept {
    static const DisplayV5CurveData data = []() {
        DisplayV5CurveData d{};
        for (int i = 0; i < DisplayV5CurveData::kKnotCount; ++i) {
            d.knotsE[i] = display_v5_detail::kCurveKnotsCode[i] / 255.0;
            d.knotsH[i] = display_v5_detail::kCurveHLog2[i];
        }
        const auto pchip = display_v5_detail::Pchip1D<DisplayV5CurveData::kKnotCount>::build(d.knotsE, d.knotsH);
        d.c0 = pchip.c0;
        d.c1 = pchip.c1;
        d.c2 = pchip.c2;
        d.c3 = pchip.c3;
        d.h0 = d.knotsH.front();
        d.hMax = d.knotsH.back();
        d.invHSpan = 1.0 / (d.hMax - d.h0);

        d.xi0 = std::exp2(d.h0);
        d.xiMax = std::exp2(d.hMax) - d.xi0;
        d.xiMaxF = static_cast<float>(d.xiMax);
        d.invXiMaxF = static_cast<float>(1.0 / d.xiMax);

        constexpr int kDense = 16385;
        std::array<double, kDense> hx{};
        std::array<double, kDense> xi{};
        for (int i = 0; i < kDense; ++i) {
            hx[i] = static_cast<double>(i) / static_cast<double>(kDense - 1);
            xi[i] = std::exp2(pchip.eval(hx[i])) - d.xi0;
        }
        for (int i = 0; i < DisplayV5CurveData::kLutSize; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(DisplayV5CurveData::kLutSize - 1);
            const double y = t * t;
            const double e = display_v5_detail::srgbEncodeDouble(y);
            d.unESqrtLut[i] = static_cast<float>(std::max(0.0, std::exp2(pchip.eval(e)) - d.xi0));

            const double targetS = d.xiMax * y;
            int lo = 0;
            int hi = kDense - 2;
            while (lo < hi) {
                const int mid = (lo + hi + 1) >> 1;
                if (xi[mid] <= targetS) lo = mid;
                else hi = mid - 1;
            }
            const double denom = std::max(xi[lo + 1] - xi[lo], 1e-18);
            const double frac = std::clamp((targetS - xi[lo]) / denom, 0.0, 1.0);
            const double eInv = hx[lo] * (1.0 - frac) + hx[lo + 1] * frac;
            d.reESqrtLut[i] = static_cast<float>(display_v5_detail::srgbDecodeDouble(eInv));
        }
        d.unESqrtLut[0] = 0.0f;
        d.unESqrtLut[DisplayV5CurveData::kLutSize - 1] = d.xiMaxF;
        d.unESqrtLut[DisplayV5CurveData::kLutSize] = d.xiMaxF;
        d.reESqrtLut[0] = 0.0f;
        d.reESqrtLut[DisplayV5CurveData::kLutSize - 1] = 1.0f;
        d.reESqrtLut[DisplayV5CurveData::kLutSize] = 1.0f;
        return d;
    }();
    return data;
}

inline float displayV5UnE(float linearProPhoto) noexcept {
    return display_v5_detail::lookupSqrtLut4096(displayV5CurveData().unESqrtLut.data(), linearProPhoto);
}

inline float displayV5ReE(float expandedProPhoto) noexcept {
    const auto& d = displayV5CurveData();
    return display_v5_detail::lookupSqrtLut4096(d.reESqrtLut.data(), expandedProPhoto * d.invXiMaxF);
}

inline std::array<double, 3> displayV5BradfordConeGains(float sliderU, float sliderV) noexcept {
    const double u = std::isfinite(sliderU) ? std::clamp(static_cast<double>(sliderU), -100.0, 100.0) : 0.0;
    const double v = std::isfinite(sliderV) ? std::clamp(static_cast<double>(sliderV), -100.0, 100.0) : 0.0;
    if (u == 0.0 && v == 0.0) return {1.0, 1.0, 1.0};
    const auto& t = display_v5_detail::wbTables();
    const double dm = t.tempMired.eval(u) + t.tintMired.eval(v);
    const double dd = t.tempDuv.eval(u) + t.tintDuv.eval(v);
    const double m = std::clamp(display_v5_detail::kM0 + dm, 5.0, 700.0);
    const auto w = display_v5_detail::whitePointXyz(m, (display_v5_detail::kD0E3 + dd) * 1e-3);
    const auto brW = display_v5_detail::mulMat3Vec3d(display_v5_detail::kBradford, w);
    std::array<double, 3> g{
        t.brW0[0] / std::max(brW[0], 1e-3),
        t.brW0[1] / std::max(brW[1], 1e-3),
        t.brW0[2] / std::max(brW[2], 1e-3)
    };
    const double minG = std::min({g[0], g[1], g[2]});
    g[0] /= minG;
    g[1] /= minG;
    g[2] /= minG;
    return g;
}

inline std::array<float, 3> displayV5BradfordLog2ConeGains(float sliderU, float sliderV) noexcept {
    const auto g = displayV5BradfordConeGains(sliderU, sliderV);
    return {
        static_cast<float>(std::log2(g[0])),
        static_cast<float>(std::log2(g[1])),
        static_cast<float>(std::log2(g[2]))
    };
}

inline std::array<double, 9> displayV5BradfordFromProPhotoMatrix() noexcept {
    return display_v5_detail::wbTables().bx;
}

inline std::array<double, 9> displayV5ProPhotoFromBradfordMatrix() noexcept {
    return display_v5_detail::wbTables().invBx;
}

inline std::array<float, 9> displayV5WbMatrix(float sliderU, float sliderV) noexcept {
    const auto g = displayV5BradfordConeGains(sliderU, sliderV);
    if (g[0] == 1.0 && g[1] == 1.0 && g[2] == 1.0) {
        return {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    }
    const auto& t = display_v5_detail::wbTables();
    display_v5_detail::Mat3d scaledBx{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) scaledBx[r * 3 + c] = g[r] * t.bx[r * 3 + c];
    }
    const auto m = display_v5_detail::mulMat3d(t.invBx, scaledBx);
    std::array<float, 9> out{};
    for (int i = 0; i < 9; ++i) out[i] = static_cast<float>(m[i]);
    return out;
}

inline DisplayV5ExposureWbParams makeDisplayV5ExposureWbParams(
    bool displayInput,
    ProcessingVersion version,
    bool isRelativeWb,
    float temperatureKelvin,
    float tint,
    float exposureEV,
    float brightness,
    const RGB& legacyWb
) noexcept {
    DisplayV5ExposureWbParams out{};
    if (!displayInput || !usesBasicV5Controls(version)) return out;
    const double safeBrightness = (std::isfinite(brightness) && brightness > 0.0f)
        ? static_cast<double>(brightness) : 1.0;
    const double safeEv = std::isfinite(exposureEV) ? static_cast<double>(exposureEV) : 0.0;
    const double evScale = std::exp2(safeEv) * safeBrightness;
    const bool evZero = (safeEv == 0.0 && safeBrightness == 1.0);

    if (isRelativeWb) {
        const float u = displayV5TempSliderFromKelvin(temperatureKelvin);
        const float v = displayV5TintSlider(tint);
        if (evZero && u == 0.0f && v == 0.0f) return out;
        const auto m = displayV5WbMatrix(u, v);
        out.active = true;
        for (int i = 0; i < 9; ++i) out.proPhotoMatrix[i] = static_cast<float>(static_cast<double>(m[i]) * evScale);
        return out;
    }

    const bool wbIdentity = (legacyWb.r == 1.0f && legacyWb.g == 1.0f && legacyWb.b == 1.0f);
    if (evZero && wbIdentity) return out;
    out.active = true;
    if (wbIdentity) {
        const float s = static_cast<float>(evScale);
        out.proPhotoMatrix = {s, 0.0f, 0.0f, 0.0f, s, 0.0f, 0.0f, 0.0f, s};
        return out;
    }
    const auto& s2pF = targetToProPhotoMatrix(TargetGamut::sRGB);
    const auto& p2sF = proPhotoToTargetMatrix(TargetGamut::sRGB);
    display_v5_detail::Mat3d s2p{}, p2s{}, diagP2s{};
    const double wbArr[3] = {
        std::isfinite(legacyWb.r) ? static_cast<double>(legacyWb.r) : 1.0,
        std::isfinite(legacyWb.g) ? static_cast<double>(legacyWb.g) : 1.0,
        std::isfinite(legacyWb.b) ? static_cast<double>(legacyWb.b) : 1.0
    };
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            s2p[r * 3 + c] = static_cast<double>(s2pF[r][c]);
            p2s[r * 3 + c] = static_cast<double>(p2sF[r][c]);
            diagP2s[r * 3 + c] = wbArr[r] * p2s[r * 3 + c];
        }
    }
    const auto combined = display_v5_detail::mulMat3d(s2p, diagP2s);
    for (int i = 0; i < 9; ++i) out.proPhotoMatrix[i] = static_cast<float>(combined[i] * evScale);
    return out;
}

inline RGB applyDisplayV5ExposureWb(const RGB& linearSrgb, const DisplayV5ExposureWbParams& params) noexcept {
    if (!params.active) return linearSrgb;
    const auto& d = displayV5CurveData();
    const float* unELut = d.unESqrtLut.data();
    const float* reELut = d.reESqrtLut.data();
    const float invXiMax = d.invXiMaxF;
    const auto& s2p = targetToProPhotoMatrix(TargetGamut::sRGB);
    const auto& p2s = proPhotoToTargetMatrix(TargetGamut::sRGB);
    RGB pp = applyGamutMat3(linearSrgb, s2p);
    pp.r = std::max(0.0f, pp.r);
    pp.g = std::max(0.0f, pp.g);
    pp.b = std::max(0.0f, pp.b);
    const RGB s = display_v5_detail::huePreserveRgb(pp, [&](float v) noexcept {
        return display_v5_detail::lookupSqrtLut4096(unELut, v);
    });
    RGB sAdj = display_v5_detail::applyRowMajorMat3f(params.proPhotoMatrix, s);
    sAdj.r = std::max(0.0f, sAdj.r);
    sAdj.g = std::max(0.0f, sAdj.g);
    sAdj.b = std::max(0.0f, sAdj.b);
    return applyGamutMat3(display_v5_detail::huePreserveRgb(sAdj, [&](float v) noexcept {
        return display_v5_detail::lookupSqrtLut4096(reELut, v * invXiMax);
    }), p2s);
}

inline RGB applyDisplayV5MaskExposureWb(
    const RGB& linearSrgb,
    float sumEv,
    const std::array<float, 3>& sumLogG
) noexcept {
    const bool hasWb = (sumLogG[0] != 0.0f || sumLogG[1] != 0.0f || sumLogG[2] != 0.0f);
    if (sumEv == 0.0f && !hasWb) return linearSrgb;
    const auto& s2p = targetToProPhotoMatrix(TargetGamut::sRGB);
    const auto& p2s = proPhotoToTargetMatrix(TargetGamut::sRGB);
    RGB pp = applyGamutMat3(linearSrgb, s2p);
    pp.r = std::max(0.0f, pp.r);
    pp.g = std::max(0.0f, pp.g);
    pp.b = std::max(0.0f, pp.b);
    RGB s = display_v5_detail::huePreserveRgb(pp, displayV5UnE);
    if (hasWb) {
        const auto& t = display_v5_detail::wbTables();
        const display_v5_detail::Vec3d sv{static_cast<double>(s.r), static_cast<double>(s.g), static_cast<double>(s.b)};
        auto lms = display_v5_detail::mulMat3Vec3d(t.bx, sv);
        lms[0] *= std::exp2(static_cast<double>(sumLogG[0]));
        lms[1] *= std::exp2(static_cast<double>(sumLogG[1]));
        lms[2] *= std::exp2(static_cast<double>(sumLogG[2]));
        const auto sp = display_v5_detail::mulMat3Vec3d(t.invBx, lms);
        s = RGB(static_cast<float>(sp[0]), static_cast<float>(sp[1]), static_cast<float>(sp[2]));
    }
    const float evMul = std::exp2(sumEv);
    RGB sAdj(std::max(0.0f, s.r * evMul), std::max(0.0f, s.g * evMul), std::max(0.0f, s.b * evMul));
    return applyGamutMat3(display_v5_detail::huePreserveRgb(sAdj, displayV5ReE), p2s);
}

void solveDisplayV5RelativeWb(
    const RGB& linearSrgbMean,
    double& outTemperatureKelvin,
    double& outTint
) noexcept;

}
