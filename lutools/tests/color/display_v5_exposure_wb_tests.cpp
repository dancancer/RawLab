#include "backends/gpu/d3d11/d3d11_photo_shader.h"
#include "base/hdr_sdr_bridge.h"
#include "domain/color/photo_color.h"
#include "domain/color/photo_gamut.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/tone/photo_display_v5_exposure.h"
#include "pipeline/sdr/pipeline.h"
#include "nlohmann/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++gFailures;
    }
}

using Vec3 = std::array<double, 3>;
using Mat3 = std::array<double, 9>;

// Independent double-precision reference oracle recomputed directly from the
// 20-knot curve & Bradford white point formulas (no lookup tables or magic outputs).
struct RefPchip {
    std::vector<double> x, y, d;

    static RefPchip build(const std::vector<double>& xs, const std::vector<double>& ys) {
        const size_t n = xs.size();
        std::vector<double> h(n - 1), mk(n - 1), d(n, 0.0);
        for (size_t i = 0; i + 1 < n; ++i) {
            h[i] = xs[i + 1] - xs[i];
            mk[i] = (ys[i + 1] - ys[i]) / h[i];
        }
        for (size_t i = 1; i + 1 < n; ++i) {
            if (mk[i - 1] * mk[i] > 0.0) {
                const double w1 = 2.0 * h[i] + h[i - 1];
                const double w2 = h[i] + 2.0 * h[i - 1];
                d[i] = (w1 + w2) / (w1 / mk[i - 1] + w2 / mk[i]);
            }
        }
        auto endSlope = [](double h0, double h1, double m0, double m1) {
            double v = ((2.0 * h0 + h1) * m0 - h0 * m1) / (h0 + h1);
            if (v * m0 <= 0.0) return 0.0;
            if (m0 * m1 <= 0.0 && std::abs(v) > std::abs(3.0 * m0)) return 3.0 * m0;
            return v;
        };
        d[0] = endSlope(h[0], h[1], mk[0], mk[1]);
        d[n - 1] = endSlope(h[n - 2], h[n - 3], mk[n - 2], mk[n - 3]);
        return {xs, ys, d};
    }

    double eval(double q) const {
        if (q <= x.front()) return y.front();
        if (q >= x.back()) return y.back();
        size_t lo = 0, hi = x.size() - 2;
        while (lo < hi) {
            size_t mid = (lo + hi + 1) / 2;
            if (x[mid] <= q) lo = mid; else hi = mid - 1;
        }
        const double dx = x[lo + 1] - x[lo];
        const double t = (q - x[lo]) / dx;
        const double h00 = (2.0 * t - 3.0) * t * t + 1.0;
        const double h10 = ((t - 2.0) * t + 1.0) * t;
        const double h01 = (-2.0 * t + 3.0) * t * t;
        const double h11 = (t - 1.0) * t * t;
        return h00 * y[lo] + h10 * dx * d[lo] + h01 * y[lo + 1] + h11 * dx * d[lo + 1];
    }

    double invert(double target) const {
        if (target <= y.front()) return x.front();
        if (target >= y.back()) return x.back();
        double lo = x.front(), hi = x.back();
        for (int i = 0; i < 64; ++i) {
            const double mid = 0.5 * (lo + hi);
            if (eval(mid) < target) lo = mid; else hi = mid;
        }
        return 0.5 * (lo + hi);
    }
};

double refSrgbEnc(double lin) {
    const double c = std::clamp(lin, 0.0, 1.0);
    return (c <= 0.0031308) ? (c * 12.92) : (1.055 * std::pow(c, 1.0 / 2.4) - 0.055);
}

double refSrgbDec(double enc) {
    const double c = std::clamp(enc, 0.0, 1.0);
    return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
}

Vec3 refMulVec(const Mat3& m, const Vec3& v) {
    return {
        m[0] * v[0] + m[1] * v[1] + m[2] * v[2],
        m[3] * v[0] + m[4] * v[1] + m[5] * v[2],
        m[6] * v[0] + m[7] * v[1] + m[8] * v[2]
    };
}

Mat3 refMulMat(const Mat3& a, const Mat3& b) {
    Mat3 o{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            o[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
    return o;
}

Mat3 refInv(const Mat3& m) {
    const double c00 = m[4] * m[8] - m[5] * m[7], c01 = -(m[3] * m[8] - m[5] * m[6]), c02 = m[3] * m[7] - m[4] * m[6];
    const double c10 = -(m[1] * m[8] - m[2] * m[7]), c11 = m[0] * m[8] - m[2] * m[6], c12 = -(m[0] * m[7] - m[1] * m[6]);
    const double c20 = m[1] * m[5] - m[2] * m[4], c21 = -(m[0] * m[5] - m[2] * m[3]), c22 = m[0] * m[4] - m[1] * m[3];
    const double invDet = 1.0 / (m[0] * c00 + m[1] * c01 + m[2] * c02);
    return {c00 * invDet, c10 * invDet, c20 * invDet,
            c01 * invDet, c11 * invDet, c21 * invDet,
            c02 * invDet, c12 * invDet, c22 * invDet};
}

struct RefOracle {
    RefPchip curveH;
    RefPchip tM, tD, nM, nD;
    double xi0 = 0.0, xiMax = 0.0;
    Mat3 s2p{}, p2s{}, bx{}, invBx{};
    Vec3 brW0{};

    static const RefOracle& instance() {
        static const RefOracle ref = []() {
            RefOracle o;
            const std::vector<double> kc = {
                0.0, 2.0, 5.0, 10.0, 18.0, 28.0, 42.0, 60.0, 80.0, 105.0,
                130.0, 155.0, 180.0, 200.0, 215.0, 228.0, 238.0, 246.0, 251.0, 255.0};
            std::vector<double> ke(kc.size());
            for (size_t i = 0; i < kc.size(); ++i) ke[i] = kc[i] / 255.0;
            o.curveH = RefPchip::build(ke, {
                -10.332350494429429, -9.231879844877792, -8.009712114911265, -7.034855425759472,
                -6.020015249269184, -5.246107319904423, -4.537867207722664, -3.871902568908706,
                -3.272653795883232, -2.6695149040945365, -2.1745427591639324, -1.717062132443706,
                -1.2324852668684159, -0.8173421302116202, -0.44832185487673826, -0.0718885501847426,
                0.29680189410776414, 0.6845847661896958, 1.0796484529094457, 1.3225025020100114});
            o.xi0 = std::exp2(-10.332350494429429);
            o.xiMax = std::exp2(1.3225025020100114) - o.xi0;
            const std::vector<double> wk = {-100, -75, -50, -25, -10, 0, 10, 25, 50, 75, 100};
            o.tM = RefPchip::build(wk, {
                333.44975248511764, 223.27007447578944, 133.8994430443854, 63.518445010297, 24.56258548889309,
                0.0,
                -23.380193817429245, -56.155074073467404, -104.32338177342899, -143.60507721360773, -172.36942394822836});
            o.tD = RefPchip::build(wk, {
                1.4090607446414651, 0.8838915196247399, 0.09483343956526369, 0.14899459667503834, 0.037082360591739416,
                0.0,
                0.05130635015666485, 0.0902532571926713, 0.09720120998099446, -0.2559604737907648, -1.02279831469059});
            o.nM = RefPchip::build(wk, {
                1.3275224938988686, 0.367872869130224, 0.3797792396508157, 0.16414802195504308, 0.07390282116830349,
                0.0,
                0.036806099116802216, 0.08356502233073115, 0.2389676682651043, 0.42082393169403076, 0.9677559435367584});
            o.nD = RefPchip::build(wk, {
                52.927290096879005, 33.92492005508393, 19.16783112566918, 7.889452729932964, 2.75411623492837,
                0.0,
                -2.7328990451991553, -7.74893664154224, -18.29384277574718, -31.14260107278824, -46.43520091474056});
            const auto& gS2p = sony2fuji::targetToProPhotoMatrix(sony2fuji::TargetGamut::sRGB);
            const auto& gP2s = sony2fuji::proPhotoToTargetMatrix(sony2fuji::TargetGamut::sRGB);
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) {
                o.s2p[r * 3 + c] = gS2p[r][c];
                o.p2s[r * 3 + c] = gP2s[r][c];
            }
            const Mat3 br{0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
            const Mat3 p2x{0.7976749, 0.1351917, 0.0313534, 0.2880402, 0.7118741, 0.0000857, 0.0, 0.0, 0.8252100};
            o.bx = refMulMat(br, p2x);
            o.invBx = refInv(o.bx);
            o.brW0 = refMulVec(br, {0.96422, 1.0, 0.82521});
            return o;
        }();
        return ref;
    }

    double unE(double y) const {
        if (y <= 0.0) return 0.0;
        if (y >= 1.0) return xiMax;
        return std::max(0.0, std::exp2(curveH.eval(refSrgbEnc(y))) - xi0);
    }

    double reE(double x) const {
        if (x <= 0.0) return 0.0;
        if (x >= xiMax) return 1.0;
        return refSrgbDec(curveH.invert(std::log2(x + xi0)));
    }

    template <typename Fn>
    Vec3 huePreserve(const Vec3& c, Fn&& f) const {
        const double mx = std::max({c[0], c[1], c[2]}), mn = std::min({c[0], c[1], c[2]});
        const double a = f(mx), b = f(mn), span = mx - mn;
        if (span <= 1e-12) return {a, a, a};
        const double k = (a - b) / span;
        return {b + (c[0] - mn) * k, b + (c[1] - mn) * k, b + (c[2] - mn) * k};
    }

    Vec3 coneGains(double u, double v) const {
        u = std::clamp(u, -100.0, 100.0);
        v = std::clamp(v, -100.0, 100.0);
        if (u == 0.0 && v == 0.0) return {1.0, 1.0, 1.0};
        const double m = std::clamp(199.98556898477017 + tM.eval(u) + nM.eval(v), 5.0, 700.0);
        const double duv = (-3.33505783961164 + tD.eval(u) + nD.eval(v)) * 1e-3;
        auto pUv = [](double T) {
            const double t2 = T * T;
            return std::array<double, 2>{
                (0.860117757 + 1.54118254e-4 * T + 1.28641212e-7 * t2) / (1.0 + 8.42420235e-4 * T + 7.08145163e-7 * t2),
                (0.317398726 + 4.22806245e-5 * T + 4.20481691e-8 * t2) / (1.0 - 2.89741816e-5 * T + 1.61456053e-7 * t2)};
        };
        const double T = 1e6 / m;
        const auto p = pUv(T), p2 = pUv(T * 1.001);
        const double qx = p2[0] - p[0], qy = p2[1] - p[1], len = std::hypot(qx, qy);
        const double cu = p[0] + (-qy / len) * duv, cv = p[1] + (qx / len) * duv;
        const double k = 2.0 * cu - 8.0 * cv + 4.0;
        const double x = 3.0 * cu / k, y = 2.0 * cv / k;
        const Mat3 br{0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
        const Vec3 brW = refMulVec(br, {x / y, 1.0, (1.0 - x - y) / y});
        Vec3 g{brW0[0] / std::max(brW[0], 1e-3), brW0[1] / std::max(brW[1], 1e-3), brW0[2] / std::max(brW[2], 1e-3)};
        const double mg = std::min({g[0], g[1], g[2]});
        return {g[0] / mg, g[1] / mg, g[2] / mg};
    }

    Vec3 apply(const Vec3& linSrgb, double ev, double u, double v) const {
        if (ev == 0.0 && u == 0.0 && v == 0.0) return linSrgb;
        Vec3 pp = refMulVec(s2p, linSrgb);
        pp = {std::max(0.0, pp[0]), std::max(0.0, pp[1]), std::max(0.0, pp[2])};
        Vec3 s = huePreserve(pp, [&](double z) { return unE(z); });
        const Vec3 g = coneGains(u, v);
        if (g[0] != 1.0 || g[1] != 1.0 || g[2] != 1.0) {
            const Vec3 lms = refMulVec(bx, s);
            s = refMulVec(invBx, {lms[0] * g[0], lms[1] * g[1], lms[2] * g[2]});
        }
        const double k = std::exp2(ev);
        s = {std::max(0.0, s[0] * k), std::max(0.0, s[1] * k), std::max(0.0, s[2] * k)};
        return refMulVec(p2s, huePreserve(s, [&](double z) { return reE(z); }));
    }

    Vec3 applyNonRelative(const Vec3& linSrgb, double ev, const Vec3& legacyWb) const {
        Vec3 pp = refMulVec(s2p, linSrgb);
        pp = {std::max(0.0, pp[0]), std::max(0.0, pp[1]), std::max(0.0, pp[2])};
        Vec3 s = huePreserve(pp, [&](double z) { return unE(z); });
        const Vec3 sRgb = refMulVec(p2s, s);
        const Vec3 wbRgb{sRgb[0] * legacyWb[0], sRgb[1] * legacyWb[1], sRgb[2] * legacyWb[2]};
        Vec3 s2 = refMulVec(s2p, wbRgb);
        const double k = std::exp2(ev);
        s2 = {std::max(0.0, s2[0] * k), std::max(0.0, s2[1] * k), std::max(0.0, s2[2] * k)};
        return refMulVec(p2s, huePreserve(s2, [&](double z) { return reE(z); }));
    }
};

std::vector<uint8_t> buildTestPatchesRgb8(int& outW, int& outH) {
    outW = 64;
    outH = 48;
    std::vector<uint8_t> buf(size_t(outW) * outH * 3u, 0u);
    for (int y = 0; y < outH; ++y) {
        for (int x = 0; x < outW; ++x) {
            const size_t i = (size_t(y) * outW + x) * 3u;
            if (y < 8) {
                const uint8_t v = static_cast<uint8_t>(std::lround(double(x) / double(outW - 1) * 255.0));
                buf[i] = buf[i + 1] = buf[i + 2] = v;
            } else if (y < 16) {
                buf[i] = static_cast<uint8_t>((x * 4) % 256);
                buf[i + 1] = static_cast<uint8_t>(((x * 7) + 40) % 256);
                buf[i + 2] = static_cast<uint8_t>(255 - ((x * 3) % 256));
            } else {
                const int patch = (y / 8) * 8 + (x / 8);
                static const uint8_t kPal[16][3] = {
                    {0, 0, 0}, {255, 255, 255}, {255, 0, 0}, {0, 255, 0},
                    {0, 0, 255}, {255, 255, 0}, {255, 0, 255}, {0, 255, 255},
                    {190, 145, 115}, {40, 120, 210}, {220, 110, 45}, {75, 155, 65},
                    {18, 18, 18}, {64, 64, 64}, {128, 128, 128}, {230, 230, 230}
                };
                const auto& c = kPal[patch % 16];
                buf[i] = c[0]; buf[i + 1] = c[1]; buf[i + 2] = c[2];
            }
        }
    }
    return buf;
}

sony2fuji::Pipeline::RenderExecutionOptions makeDisplayOpt(const std::vector<uint8_t>& rgb8, int w, int h) {
    sony2fuji::Pipeline::RenderExecutionOptions opt{};
    opt.inputType = sony2fuji::RenderInputType::DisplayBuffer;
    opt.inputPixels = rgb8.data();
    opt.inputWidth = static_cast<uint32_t>(w);
    opt.inputHeight = static_cast<uint32_t>(h);
    opt.inputPixelFormat = sony2fuji::PixelBufferFormat::RGB8;
    opt.inputColorSpace = sony2fuji::ColorSpace::sRGB;
    opt.inputIsLinear = false;
    opt.outputTarget = sony2fuji::RenderOutputTarget::Buffer;
    opt.outputFormat = sony2fuji::RenderOutputFormat::RGBA8;
    opt.sizeMode = sony2fuji::RenderSizeMode::Native;
    opt.intent = sony2fuji::RenderIntent::Final;
    return opt;
}

double maxDnAgainstOracle(const std::vector<uint8_t>& inRgb8, const sony2fuji::OwnedPixelBuffer& outRgba8,
                          double ev, double u, double v) {
    const auto& ref = RefOracle::instance();
    const auto* dst = static_cast<const uint8_t*>(outRgba8.data);
    const size_t n = inRgb8.size() / 3u;
    double worst = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const Vec3 lin{refSrgbDec(inRgb8[i * 3] / 255.0),
                       refSrgbDec(inRgb8[i * 3 + 1] / 255.0),
                       refSrgbDec(inRgb8[i * 3 + 2] / 255.0)};
        const Vec3 outLin = ref.apply(lin, ev, u, v);
        for (int c = 0; c < 3; ++c) {
            const double expDn = refSrgbEnc(outLin[c]) * 255.0;
            const double gotDn = static_cast<double>(dst[i * 4 + c]);
            worst = std::max(worst, std::abs(gotDn - expDn));
        }
    }
    return worst;
}

int maxBufDiff(const sony2fuji::OwnedPixelBuffer& a, const sony2fuji::OwnedPixelBuffer& b) {
    if (a.sizeBytes != b.sizeBytes || !a.data || !b.data) return 999;
    const auto* pa = static_cast<const uint8_t*>(a.data);
    const auto* pb = static_cast<const uint8_t*>(b.data);
    int worst = 0;
    for (size_t i = 0; i < a.sizeBytes; i += 4) {
        for (int c = 0; c < 3; ++c) worst = std::max(worst, std::abs(int(pa[i + c]) - int(pb[i + c])));
    }
    return worst;
}

void testSliderKelvinRoundTrip() {
    static_assert(sony2fuji::kDisplayV5RelativeWbZeroKelvin == sony2fuji::adjustment_field_spec::DisplayV5RelativeWb::kZeroKelvin);
    static_assert(sony2fuji::kDisplayV5RelativeWbMiredPerUnit == sony2fuji::adjustment_field_spec::DisplayV5RelativeWb::kMiredPerUnit);
    static_assert(sony2fuji::kDisplayV5RelativeWbSliderMin == sony2fuji::adjustment_field_spec::DisplayV5RelativeWb::kSliderMin);
    static_assert(sony2fuji::kDisplayV5RelativeWbSliderMax == sony2fuji::adjustment_field_spec::DisplayV5RelativeWb::kSliderMax);
    check(sony2fuji::displayV5KelvinFromTempSlider(0.0) == 6500.0f, "u=0 maps to exact 6500K");
    check(sony2fuji::displayV5TempSliderFromKelvin(6500.0) == 0.0f, "6500K maps to exact u=0");
    for (int u = -100; u <= 100; ++u) {
        const float k = sony2fuji::displayV5KelvinFromTempSlider(static_cast<double>(u));
        const float uBack = sony2fuji::displayV5TempSliderFromKelvin(static_cast<double>(k));
        const int rounded = static_cast<int>(std::lround(uBack));
        check(std::isfinite(k) && k > 0.0f && rounded == u && std::abs(uBack - float(u)) < 1e-3f,
              "float32 round-trip for u=" + std::to_string(u) + " got " + std::to_string(uBack));
    }
    check(sony2fuji::displayV5TempSliderFromKelvin(1000.0) == -100.0f, "very low K clamps to -100");
    check(sony2fuji::displayV5TempSliderFromKelvin(100000.0) == 100.0f, "very high K clamps to +100");
    check(sony2fuji::displayV5TintSlider(-250.0) == -100.0f && sony2fuji::displayV5TintSlider(250.0) == 100.0f,
          "tint clamps to [-100, 100]");
#ifdef SONY2FUJI_DISPLAY_V5_WB_FIXTURE
    {
        std::ifstream ifs(SONY2FUJI_DISPLAY_V5_WB_FIXTURE);
        check(ifs.good(), "open Shared/fixtures/display-v5-wb-scale-v1.json");
        if (ifs.good()) {
            const auto doc = nlohmann::json::parse(ifs);
            const auto& sc = doc.at("scale");
            check(sc.at("zero_kelvin").get<double>() == sony2fuji::kDisplayV5RelativeWbZeroKelvin &&
                  sc.at("mired_per_unit").get<double>() == sony2fuji::kDisplayV5RelativeWbMiredPerUnit &&
                  sc.at("min_slider").get<double>() == sony2fuji::kDisplayV5RelativeWbSliderMin &&
                  sc.at("max_slider").get<double>() == sony2fuji::kDisplayV5RelativeWbSliderMax,
                  "fixture scale matches generated core constants");
            for (const auto& c : doc.at("roundtrip_cases")) {
                const double u = c.at("slider").get<double>();
                const double expK = c.at("kelvin").get<double>();
                const bool exact = c.at("exact").get<bool>();
                const float k = sony2fuji::displayV5KelvinFromTempSlider(u);
                const float uBack = sony2fuji::displayV5TempSliderFromKelvin(static_cast<double>(k));
                if (exact) check(double(k) == expK && uBack == 0.0f, "fixture exact zero case");
                else check(std::abs(double(k) - expK) < 0.01 && std::abs(double(uBack) - u) < 1e-3,
                           "fixture roundtrip u=" + std::to_string(u));
            }
            for (const auto& c : doc.at("out_of_range_cases")) {
                const double k = c.at("kelvin").get<double>();
                const double expU = c.at("expected_slider").get<double>();
                check(double(sony2fuji::displayV5TempSliderFromKelvin(k)) == expU,
                      "fixture out-of-range K=" + std::to_string(k));
            }
        }
    }
#endif
}

void testReferenceAccuracyAndCombos() {
    int w = 0, h = 0;
    const auto rgb8 = buildTestPatchesRgb8(w, h);
    const auto opt = makeDisplayOpt(rgb8, w, h);
    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);

    struct Case { double ev, u, v; };
    const std::vector<Case> cases = {
        {0.5, 0, 0}, {-0.5, 0, 0}, {1.0, 0, 0}, {-1.0, 0, 0}, {2.0, 0, 0}, {-2.0, 0, 0}, {4.0, 0, 0}, {-4.0, 0, 0},
        {0, 10, 0}, {0, -10, 0}, {0, 50, 0}, {0, -50, 0}, {0, 100, 0}, {0, -100, 0},
        {0, 0, 10}, {0, 0, -10}, {0, 0, 50}, {0, 0, -50}, {0, 0, 100}, {0, 0, -100},
        {1.0, 50, 0}, {-1.5, -50, 0}, {2.0, 0, 50}, {-1.0, 0, -100},
        {0, 50, -50}, {0, -100, 100}, {1.5, 50, 50}, {-2.0, -50, -50}, {0.75, 100, -75}
    };
    for (const auto& c : cases) {
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
        st.exposureEv = static_cast<float>(c.ev);
        st.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(c.u);
        st.tint = static_cast<float>(c.v);
        sony2fuji::OwnedPixelBuffer out;
        const bool ok = pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &out) == sony2fuji::RenderStatus::Ok;
        const double dn = ok ? maxDnAgainstOracle(rgb8, out, c.ev, c.u, c.v) : 999.0;
        check(ok && dn <= 1.0, "Oracle parity EV=" + std::to_string(c.ev) + " u=" + std::to_string(c.u) +
              " v=" + std::to_string(c.v) + " maxDN=" + std::to_string(dn));
    }
}

void testMonotonicityContinuityAndInvariants() {
    std::vector<uint8_t> ramp(256u * 3u);
    for (int i = 0; i < 256; ++i) ramp[i * 3] = ramp[i * 3 + 1] = ramp[i * 3 + 2] = static_cast<uint8_t>(i);
    const auto opt = makeDisplayOpt(ramp, 256, 1);
    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);

    // Zero-point exact bit-identical skip
    {
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
        st.temperatureKelvin = 6500.0f;
        st.tint = 0.0f;
        st.exposureEv = 0.0f;
        st.brightness = 1.0f;
        sony2fuji::ImageData outImg;
        check(pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
              pipe.renderToImageDataWithOptions(opt, nullptr, outImg) == sony2fuji::RenderStatus::Ok,
              "Zero-point render succeeds");
        for (int i = 0; i < 256; ++i) {
            const float expected = static_cast<float>(i) / 255.0f;
            const float err = std::max({std::abs(outImg.pixels[i].r - expected),
                                        std::abs(outImg.pixels[i].g - expected),
                                        std::abs(outImg.pixels[i].b - expected)});
            if (err > 1e-4f) { check(false, "Zero-point skip mismatch at " + std::to_string(i)); break; }
        }
        const auto zeroP = sony2fuji::makeDisplayV5ExposureWbParams(
            true, sony2fuji::ProcessingVersion::BasicV5, true, 6500.0f, 0.0f, 0.0f, 1.0f, {1.0f, 1.0f, 1.0f});
        check(!zeroP.active, "Zero-point DisplayV5ExposureWbParams is inactive (exact skip)");
    }

    // Monotonicity, neutral gray preservation, black preservation, no NaN
    for (double ev : {-4.0, -2.0, -0.5, 0.5, 2.0, 4.0}) {
        for (double u : {-100.0, 0.0, 100.0}) {
            for (double v : {-100.0, 0.0, 100.0}) {
                const auto p = sony2fuji::makeDisplayV5ExposureWbParams(
                    true, sony2fuji::ProcessingVersion::BasicV5, true,
                    sony2fuji::displayV5KelvinFromTempSlider(u), static_cast<float>(v),
                    static_cast<float>(ev), 1.0f, {1.0f, 1.0f, 1.0f});
                std::array<int, 3> prevDn{0, 0, 0};
                float prevLuma = 0.0f;
                for (int i = 0; i < 256; ++i) {
                    const float lin = static_cast<float>(refSrgbDec(i / 255.0));
                    const sony2fuji::RGB o = sony2fuji::applyDisplayV5ExposureWb({lin, lin, lin}, p);
                    check(std::isfinite(o.r) && std::isfinite(o.g) && std::isfinite(o.b), "No NaN/Inf");
                    if (i == 0) check(o.r == 0.0f && o.g == 0.0f && o.b == 0.0f, "Pure black stays pure black");
                    if (u == 0.0 && v == 0.0) {
                        check(std::abs(o.r - o.g) <= 1e-6f && std::abs(o.g - o.b) <= 1e-6f,
                              "Exposure-only keeps neutral gray exact gray");
                    }
                    const float dr = std::clamp(o.r, 0.0f, 1.0f);
                    const float dg = std::clamp(o.g, 0.0f, 1.0f);
                    const float db = std::clamp(o.b, 0.0f, 1.0f);
                    const float luma = 0.2126f * dr + 0.7152f * dg + 0.0722f * db;
                    const std::array<int, 3> dn{
                        static_cast<int>(std::lround(refSrgbEnc(dr) * 255.0)),
                        static_cast<int>(std::lround(refSrgbEnc(dg) * 255.0)),
                        static_cast<int>(std::lround(refSrgbEnc(db) * 255.0))};
                    check(dn[0] >= prevDn[0] && dn[1] >= prevDn[1] && dn[2] >= prevDn[2] && luma >= prevLuma - 1e-6f,
                          "Grayscale ramp monotone");
                    prevDn = dn;
                    prevLuma = luma;
                }
            }
        }
    }

    // Continuity around zero: +-0.01 EV, u=+-1, v=+-1 vs 0
    auto renderOne = [&](double ev, double u, double v) {
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
        st.exposureEv = static_cast<float>(ev);
        st.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(u);
        st.tint = static_cast<float>(v);
        sony2fuji::OwnedPixelBuffer out;
        check(pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
              pipe.renderWithOptions(opt, nullptr, &out) == sony2fuji::RenderStatus::Ok, "Continuity render ok");
        return out;
    };
    const auto base0 = renderOne(0, 0, 0);
    for (auto c : std::vector<std::array<double, 3>>{{0.01, 0, 0}, {-0.01, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}) {
        const auto cur = renderOne(c[0], c[1], c[2]);
        const int diff = maxBufDiff(base0, cur);
        check(diff <= 3, "Continuity near zero maxDiff=" + std::to_string(diff));
    }

    // Non-Relative WB (Temperature/Custom) applies channel gains after unE and before 2^EV
    const sony2fuji::RGB legacyWb(1.18f, 1.0f, 0.84f);
    const auto nonRel = sony2fuji::makeDisplayV5ExposureWbParams(
        true, sony2fuji::ProcessingVersion::BasicV5, false, 6500.0f, 0.0f, 0.85f, 1.0f, legacyWb);
    double worstNonRel = 0.0;
    for (int i = 0; i < 256; i += 8) {
        const Vec3 lin{refSrgbDec(i / 255.0), refSrgbDec(((i * 3) % 256) / 255.0), refSrgbDec((255 - i) / 255.0)};
        const sony2fuji::RGB got = sony2fuji::applyDisplayV5ExposureWb(
            {float(lin[0]), float(lin[1]), float(lin[2])}, nonRel);
        const Vec3 exp = RefOracle::instance().applyNonRelative(lin, 0.85, {legacyWb.r, legacyWb.g, legacyWb.b});
        worstNonRel = std::max(worstNonRel, std::abs(refSrgbEnc(got.r) - refSrgbEnc(exp[0])) * 255.0);
        worstNonRel = std::max(worstNonRel, std::abs(refSrgbEnc(got.g) - refSrgbEnc(exp[1])) * 255.0);
        worstNonRel = std::max(worstNonRel, std::abs(refSrgbEnc(got.b) - refSrgbEnc(exp[2])) * 255.0);
    }
    check(worstNonRel <= 1.0, "Non-Relative WB after unE matches double oracle maxDN=" + std::to_string(worstNonRel));
}

void testLocalMasksCpu() {
    int w = 0, h = 0;
    const auto rgb8 = buildTestPatchesRgb8(w, h);
    const auto opt = makeDisplayOpt(rgb8, w, h);
    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);

    auto fullMaskLayer = [](const char* id, float ev, float temp, float tint, float amount = 100.0f) {
        sony2fuji::LocalMaskLayer l{};
        l.id = id; l.enabled = true; l.inverted = true; l.amount = amount;
        l.adjustments.exposureEv = ev;
        l.adjustments.temperature = temp;
        l.adjustments.tint = tint;
        return l;
    };

    // 100% mask == full-image for exposure-only, WB-only, and combined
    for (auto c : std::vector<std::array<float, 3>>{{1.25f, 0.0f, 0.0f}, {0.0f, 45.0f, -35.0f}, {-0.9f, -60.0f, 50.0f}}) {
        sony2fuji::CanonicalEditState sw{}, sm{};
        sw.processingVersion = sm.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        sw.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
        sw.exposureEv = c[0];
        sw.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(c[1]);
        sw.tint = c[2];
        sm.localMasks.layers = {fullMaskLayer("full", c[0], c[1], c[2])};
        sony2fuji::OwnedPixelBuffer ow, om;
        const bool ok = pipe.applyEditState(sw) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &ow) == sony2fuji::RenderStatus::Ok &&
                        pipe.applyEditState(sm) == sony2fuji::RenderStatus::Ok &&
                        pipe.renderWithOptions(opt, nullptr, &om) == sony2fuji::RenderStatus::Ok;
        const int d = ok ? maxBufDiff(ow, om) : 999;
        check(ok && d <= 1, "100% mask == full-image maxDN=" + std::to_string(d));
    }

    // Two overlapping layers combine weights into single unE -> adapt -> 2^sumEv -> reE round-trip
    {
        sony2fuji::ImageData img(w, h);
        for (int i = 0; i < w * h; ++i) {
            img.pixels[i] = {float(refSrgbDec(rgb8[i * 3] / 255.0)),
                             float(refSrgbDec(rgb8[i * 3 + 1] / 255.0)),
                             float(refSrgbDec(rgb8[i * 3 + 2] / 255.0))};
        }
        sony2fuji::ImageData refImg = img;
        sony2fuji::LocalMaskStackOptions stack;
        stack.layers = {fullMaskLayer("a", 1.2f, 50.0f, -20.0f, 60.0f),
                        fullMaskLayer("b", -0.4f, -30.0f, 40.0f, 50.0f)};
        sony2fuji::applyLocalMasks(img, stack, true, true, nullptr, true);

        const auto gA = RefOracle::instance().coneGains(50.0, -20.0);
        const auto gB = RefOracle::instance().coneGains(-30.0, 40.0);
        const std::array<float, 3> sumLogG{
            float(0.6 * std::log2(gA[0]) + 0.5 * std::log2(gB[0])),
            float(0.6 * std::log2(gA[1]) + 0.5 * std::log2(gB[1])),
            float(0.6 * std::log2(gA[2]) + 0.5 * std::log2(gB[2]))};
        const float sumEv = 0.6f * 1.2f + 0.5f * (-0.4f);
        double worst = 0.0;
        for (int i = 0; i < w * h; ++i) {
            const auto expected = sony2fuji::applyDisplayV5MaskExposureWb(refImg.pixels[i], sumEv, sumLogG);
            worst = std::max(worst, std::abs(refSrgbEnc(img.pixels[i].r) - refSrgbEnc(expected.r)) * 255.0);
            worst = std::max(worst, std::abs(refSrgbEnc(img.pixels[i].g) - refSrgbEnc(expected.g)) * 255.0);
            worst = std::max(worst, std::abs(refSrgbEnc(img.pixels[i].b) - refSrgbEnc(expected.b)) * 255.0);
        }
        check(worst <= 1.0, "2-layer stacked mask matches single round-trip sum maxDN=" + std::to_string(worst));

        // RAW local mask (displayInput=false) keeps exact legacy linear exp2(ev)*wb
        sony2fuji::ImageData rawImg = refImg;
        sony2fuji::LocalMaskStackOptions rawStack;
        rawStack.layers = {fullMaskLayer("r", 1.0f, 30.0f, -15.0f, 100.0f)};
        sony2fuji::applyLocalMasks(rawImg, rawStack, true, true, nullptr, false);
        float wr = 1.0f, wg = 1.0f, wb = 1.0f;
        sony2fuji::computeLocalMaskWbGains(30.0f, -15.0f, wr, wg, wb);
        double rawErr = 0.0;
        for (int i = 0; i < w * h; ++i) {
            const auto& p = refImg.pixels[i];
            rawErr = std::max(rawErr, double(std::abs(rawImg.pixels[i].r - p.r * 2.0f * wr)));
            rawErr = std::max(rawErr, double(std::abs(rawImg.pixels[i].g - p.g * 2.0f * wg)));
            rawErr = std::max(rawErr, double(std::abs(rawImg.pixels[i].b - p.b * 2.0f * wb)));
        }
        check(rawErr <= 1e-4, "RAW local mask exposure/WB remains legacy linear err=" + std::to_string(rawErr));
    }
}

void testBasicToneStatsUpdateAndRoi() {
    int w = 0, h = 0;
    const auto rgb8 = buildTestPatchesRgb8(w, h);
    const auto opt = makeDisplayOpt(rgb8, w, h);

    // Revert-to-red: nonlinear exposure quantiles must differ from linear shift & match fresh render
    sony2fuji::ImageData linImg(w, h);
    for (int i = 0; i < w * h; ++i) {
        linImg.pixels[i] = {float(refSrgbDec(rgb8[i * 3] / 255.0)),
                            float(refSrgbDec(rgb8[i * 3 + 1] / 255.0)),
                            float(refSrgbDec(rgb8[i * 3 + 2] / 255.0))};
    }
    const sony2fuji::ColorConverter::Matrix3x3 id{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    const auto q0 = sony2fuji::estimateBasicToneGuideQuantiles(linImg.pixels.data(), w, h, id, {1, 1, 1}, nullptr, nullptr, w, h, false);
    const auto dv5 = sony2fuji::makeDisplayV5ExposureWbParams(
        true, sony2fuji::ProcessingVersion::BasicV5, true, 6500.0f, 0.0f, 1.5f, 1.0f, {1, 1, 1});
    auto postFn = +[](const sony2fuji::RGB& p, const void* ctx) -> sony2fuji::RGB {
        return sony2fuji::applyDisplayV5ExposureWb(p, *static_cast<const sony2fuji::DisplayV5ExposureWbParams*>(ctx));
    };
    const auto q15 = sony2fuji::estimateBasicToneGuideQuantiles(linImg.pixels.data(), w, h, id, {1, 1, 1}, postFn, &dv5, w, h, false);
    const auto qShifted = q0.shifted(1.5f);
    check(q0.valid && q15.valid && std::abs(q15.hGuides[2] - qShifted.hGuides[2]) > 0.25f,
          "Post-exposure nonlinear BasicToneV5 quantiles differ from linear shift (q15.hGuides[2]=" +
          std::to_string(q15.hGuides[2]) + " vs shifted=" + std::to_string(qShifted.hGuides[2]) + ")");

    sony2fuji::Pipeline warmPipe, freshPipe;
    warmPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    freshPipe.setGpuConfig(sony2fuji::GpuMode::Off);
    sony2fuji::CanonicalEditState st{};
    st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
    st.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
    st.highlights = -1.0f;
    st.shadows = 0.5f;
    sony2fuji::OwnedPixelBuffer o0, oWarm, oFresh;
    check(warmPipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
          warmPipe.renderWithOptions(opt, nullptr, &o0) == sony2fuji::RenderStatus::Ok, "Warm EV=0 render ok");
    st.exposureEv = 1.5f;
    st.temperatureKelvin = sony2fuji::displayV5KelvinFromTempSlider(40.0);
    st.tint = -25.0f;
    check(warmPipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
          warmPipe.renderWithOptions(opt, nullptr, &oWarm) == sony2fuji::RenderStatus::Ok, "Warm EV=+1.5 render ok");
    check(freshPipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
          freshPipe.renderWithOptions(opt, nullptr, &oFresh) == sony2fuji::RenderStatus::Ok, "Fresh EV=+1.5 render ok");
    check(maxBufDiff(oWarm, oFresh) == 0, "Warm session after EV drag matches fresh render bit-exact");

    // ROI preview vs full-image parity with exposure + WB + highlights/shadows + 2-layer local masks
    sony2fuji::LocalMaskLayer m1{}, m2{};
    m1.id = "r1"; m1.enabled = true; m1.amount = 100.0f;
    sony2fuji::MaskComponent c1{}; c1.id = "c1"; c1.kind = sony2fuji::MaskComponentKind::LinearGradient;
    c1.linear = {{0.1f, 0.2f}, {0.9f, 0.8f}, 60.0f};
    m1.components = {c1}; m1.adjustments.exposureEv = 0.8f; m1.adjustments.temperature = 35.0f;
    m2.id = "r2"; m2.enabled = true; m2.amount = 80.0f;
    sony2fuji::MaskComponent c2{}; c2.id = "c2"; c2.kind = sony2fuji::MaskComponentKind::RadialGradient;
    c2.radial = {{0.5f, 0.5f}, 0.4f, 0.4f, 0.0f, 50.0f, 50.0f};
    m2.components = {c2}; m2.adjustments.exposureEv = -0.5f; m2.adjustments.tint = 30.0f;
    st.localMasks.layers = {m1, m2};

    sony2fuji::OwnedPixelBuffer fullBuf, roiBuf;
    auto roiOpt = opt;
    roiOpt.intent = sony2fuji::RenderIntent::Preview;
    roiOpt.viewportRoi = {true, 0.25f, 0.25f, 0.75f, 0.75f, 64u};
    sony2fuji::Pipeline::ViewportRoiResult roiRes{};
    check(freshPipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
          freshPipe.renderWithOptions(opt, nullptr, &fullBuf) == sony2fuji::RenderStatus::Ok &&
          freshPipe.renderWithOptions(roiOpt, nullptr, &roiBuf, &roiRes) == sony2fuji::RenderStatus::Ok,
          "Full & ROI renders succeed");
    const uint32_t x0 = roiRes.nativeX0, y0 = roiRes.nativeY0;
    const auto* pf = static_cast<const uint8_t*>(fullBuf.data);
    const auto* pr = static_cast<const uint8_t*>(roiBuf.data);
    int roiWorst = 0;
    for (uint32_t y = 0; y < roiBuf.height; ++y) {
        for (uint32_t x = 0; x < roiBuf.width; ++x) {
            const size_t fi = (size_t(y0 + y) * w + (x0 + x)) * 4u;
            const size_t ri = (size_t(y) * roiBuf.width + x) * 4u;
            for (int c = 0; c < 3; ++c) roiWorst = std::max(roiWorst, std::abs(int(pf[fi + c]) - int(pr[ri + c])));
        }
    }
    check(roiWorst <= 1, "CPU ROI vs full-image with exp/WB/HS/2-layer masks maxDN=" + std::to_string(roiWorst));
}

void testWbEyedropper() {
    sony2fuji::Pipeline pipe;
    pipe.setGpuConfig(sony2fuji::GpuMode::Off);
    const std::vector<std::array<uint8_t, 3>> samples = {
        {170, 145, 115}, {120, 145, 175}, {140, 165, 130}, {165, 130, 160},
        {90, 80, 65}, {210, 195, 175}, {135, 135, 135}, {150, 132, 120},
        {110, 130, 145}, {160, 155, 120}, {125, 115, 140}, {180, 165, 155}
    };
    for (const auto& s : samples) {
        std::vector<uint8_t> tile(16u * 16u * 3u);
        for (size_t i = 0; i < 16u * 16u; ++i) {
            tile[i * 3] = s[0]; tile[i * 3 + 1] = s[1]; tile[i * 3 + 2] = s[2];
        }
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        st.whiteBalanceMode = sony2fuji::RenderWhiteBalanceMode::Relative;
        const auto opt = makeDisplayOpt(tile, 16, 16);
        sony2fuji::WbProbeQuery q{0.5f, 0.5f, 3u};
        sony2fuji::WbProbeResult res{};
        check(pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
              pipe.sampleWbProbeWithOptions(opt, nullptr, q, res) == sony2fuji::RenderStatus::Ok &&
              res.availability == sony2fuji::WbProbeAvailability::Available,
              "v5 WB probe succeeds");
        st.temperatureKelvin = res.temperature;
        st.tint = res.tint;
        sony2fuji::OwnedPixelBuffer out;
        check(pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
              pipe.renderWithOptions(opt, nullptr, &out) == sony2fuji::RenderStatus::Ok,
              "v5 WB probe re-render succeeds");
        const auto* px = static_cast<const uint8_t*>(out.data) + (8u * 16u + 8u) * 4u;
        const int spread = std::max({int(px[0]), int(px[1]), int(px[2])}) -
                           std::min({int(px[0]), int(px[1]), int(px[2])});
        check(spread <= 1, "WB probe neutralizes sample (" + std::to_string(s[0]) + "," +
              std::to_string(s[1]) + "," + std::to_string(s[2]) + ") spread=" + std::to_string(spread));
    }

    // Extreme saturated colors clamp cleanly to [-100, 100] without error
    for (const auto& s : std::vector<std::array<uint8_t, 3>>{{240, 15, 10}, {10, 240, 15}, {15, 10, 240}}) {
        std::vector<uint8_t> tile(16u * 16u * 3u);
        for (size_t i = 0; i < 16u * 16u; ++i) {
            tile[i * 3] = s[0]; tile[i * 3 + 1] = s[1]; tile[i * 3 + 2] = s[2];
        }
        sony2fuji::CanonicalEditState st{};
        st.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        sony2fuji::WbProbeResult res{};
        const bool ok = pipe.applyEditState(st) == sony2fuji::RenderStatus::Ok &&
                        pipe.sampleWbProbeWithOptions(makeDisplayOpt(tile, 16, 16), nullptr, {0.5f, 0.5f, 3u}, res) == sony2fuji::RenderStatus::Ok;
        const float u = sony2fuji::displayV5TempSliderFromKelvin(res.temperature);
        check(ok && res.availability == sony2fuji::WbProbeAvailability::Available &&
              std::isfinite(res.temperature) && std::isfinite(res.tint) &&
              u >= -100.01f && u <= 100.01f && res.tint >= -100.01f && res.tint <= 100.01f,
              "Extreme saturated WB probe clamps cleanly");
    }

    // v4 eyedropper unchanged
    {
        std::vector<uint8_t> tile(16u * 16u * 3u);
        for (size_t i = 0; i < 16u * 16u; ++i) { tile[i * 3] = 175; tile[i * 3 + 1] = 145; tile[i * 3 + 2] = 110; }
        sony2fuji::CanonicalEditState st4{}, st5{};
        st4.processingVersion = sony2fuji::ProcessingVersion::FrontEndV4;
        st5.processingVersion = sony2fuji::ProcessingVersion::BasicV5;
        sony2fuji::WbProbeResult r4{}, r5{};
        const auto opt = makeDisplayOpt(tile, 16, 16);
        check(pipe.applyEditState(st4) == sony2fuji::RenderStatus::Ok &&
              pipe.sampleWbProbeWithOptions(opt, nullptr, {0.5f, 0.5f, 3u}, r4) == sony2fuji::RenderStatus::Ok, "v4 WB probe ok");
        check(pipe.applyEditState(st5) == sony2fuji::RenderStatus::Ok &&
              pipe.sampleWbProbeWithOptions(opt, nullptr, {0.5f, 0.5f, 3u}, r5) == sony2fuji::RenderStatus::Ok, "v5 WB probe ok");
        check(std::abs(r4.temperature - r5.temperature) > 10.0f || std::abs(r4.tint - r5.tint) > 0.5f,
              "v4 eyedropper retains legacy path distinct from v5");
    }
}

void testOldVersionsRawAndD3d11StaticChecks() {
    // v1..v4 ordinary and v5 non-display (RAW-like) never activate displayV5ExpWb
    for (auto ver : {sony2fuji::ProcessingVersion::Legacy, sony2fuji::ProcessingVersion::BasicV3, sony2fuji::ProcessingVersion::FrontEndV4}) {
        const auto p = sony2fuji::makeDisplayV5ExposureWbParams(true, ver, true, 7500.0f, 25.0f, 1.5f, 1.0f, {1, 1, 1});
        check(!p.active, "Older version keeps displayV5ExpWb inactive");
    }
    const auto pRaw = sony2fuji::makeDisplayV5ExposureWbParams(
        false, sony2fuji::ProcessingVersion::BasicV5, true, 7500.0f, 25.0f, 1.5f, 1.0f, {1, 1, 1});
    check(!pRaw.active, "v5 RAW/non-display keeps displayV5ExpWb inactive");

    // HDR relative WB unchanged
    const auto hdrZero = sony2fuji::hdrRelativeWhiteBalance(6500.0f, 0.0f);
    check(std::abs(hdrZero.r - 1.0f) < 1e-5f && std::abs(hdrZero.g - 1.0f) < 1e-5f && std::abs(hdrZero.b - 1.0f) < 1e-5f,
          "hdrRelativeWhiteBalance neutral point unchanged");

    // D3D11 static shader text checks
    check(sony2fuji::kD3DPhotoShader.find("dv5ApplyDisplayV5ExpWb") != std::string::npos &&
          sony2fuji::kD3DPhotoShader.find("displayV5Mat[3]") != std::string::npos &&
          sony2fuji::kD3DPhotoShader.find("displayV5Mat[0].w != 0.0") != std::string::npos,
          "D3D11 photo shader contains dv5ApplyDisplayV5ExpWb and displayV5Mat[3]");
    check(sony2fuji::kD3DLocalMaskShader.find("lmdv5ApplyDisplayV5MaskExpWb") != std::string::npos &&
          sony2fuji::kD3DLocalMaskShader.find("passMode == 12u") != std::string::npos,
          "D3D11 local mask shader contains lmdv5ApplyDisplayV5MaskExpWb and passMode == 12u");
}

} // namespace

int main() {
    testSliderKelvinRoundTrip();
    testReferenceAccuracyAndCombos();
    testMonotonicityContinuityAndInvariants();
    testLocalMasksCpu();
    testBasicToneStatsUpdateAndRoi();
    testWbEyedropper();
    testOldVersionsRawAndD3d11StaticChecks();
    if (gFailures != 0) {
        std::cerr << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "PASS display_v5_exposure_wb_tests\n";
    return 0;
}
