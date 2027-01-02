#include "domain/tone/photo_tone_curve.h"
#ifndef SONY2FUJI_EXPECT_COMPILED_HUE_PRESERVING_DEFAULT
#include "domain/tone/photo_tone_curve_hue_preserving.h"
#endif

#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace sony2fuji;

namespace {

void require(bool cond, const std::string& msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

void requireNear(double actual, double expected, double tol, const std::string& label) {
    if (!std::isfinite(actual) || std::abs(actual - expected) > tol) {
        throw std::runtime_error(
            label + ": actual=" + std::to_string(actual) +
            " expected=" + std::to_string(expected) +
            " diff=" + std::to_string(std::abs(actual - expected)));
    }
}

ToneCurveConfig makeCurve255(std::initializer_list< std::pair<int, int> > pts) {
    ToneCurveConfig cfg;
    cfg.mode = ToneCurveMode::Custom;
    cfg.count = static_cast<uint32_t>(pts.size());
    uint32_t idx = 0;
    for (const auto& p : pts) {
        cfg.points[idx++] = {
            static_cast<double>(p.first) / 255.0,
            static_cast<double>(p.second) / 255.0
        };
    }
    return cfg;
}

#ifndef SONY2FUJI_EXPECT_COMPILED_HUE_PRESERVING_DEFAULT

void verifySplineReferenceTable() {
    constexpr std::array<double, 10> kXs{
        0.0000, 0.0500, 0.1000, 0.2000, 0.3500,
        0.5000, 0.6500, 0.8000, 0.9500, 1.0000
    };
    struct Case {
        const char* name;
        ToneCurveConfig cfg;
        std::array<double, 10> expected;
    };
    const std::array<Case, 5> cases{{
        {
            "strong_contrast",
            makeCurve255({{0, 0}, {32, 16}, {64, 50}, {128, 128}, {192, 202}, {255, 255}}),
            {0.000000, 0.019107, 0.044887, 0.135846, 0.316067, 0.499550, 0.680586, 0.837189, 0.961723, 1.000000}
        },
        {
            "steep_s",
            makeCurve255({{0, 0}, {64, 22}, {128, 128}, {192, 234}, {255, 255}}),
            {0.000000, 0.001450, 0.006803, 0.044825, 0.218604, 0.498065, 0.779237, 0.955978, 0.999085, 1.000000}
        },
        {
            "non_monotone",
            makeCurve255({{0, 0}, {88, 188}, {168, 76}, {255, 255}}),
            {0.000000, 0.166157, 0.324679, 0.588286, 0.735592, 0.522635, 0.301641, 0.432600, 0.839019, 1.000000}
        },
        {
            "close_pair",
            makeCurve255({{0, 0}, {122, 80}, {130, 176}, {255, 255}}),
            {0.000000, 0.000000, 0.000000, 0.000000, 0.000000, 0.573377, 1.000000, 1.000000, 1.000000, 1.000000}
        },
        {
            "inward_endpoints",
            makeCurve255({{20, 28}, {128, 128}, {235, 224}}),
            {0.109804, 0.109804, 0.129930, 0.223172, 0.362410, 0.500173, 0.635909, 0.770157, 0.878431, 0.878431}
        }
    }};

    for (const auto& tc : cases) {
        require(
            validToneCurve(tc.cfg, ToneCurveEndpoints::Pinned, ToneCurveAlgorithm::HuePreserving),
            std::string("valid hue_preserving curve: ") + tc.name);
        const ToneCurve curve(tc.cfg, ToneCurveEndpoints::Free, ToneCurveAlgorithm::HuePreserving);
        const ToneCurveLut lut(curve);
        for (size_t i = 0; i < kXs.size(); ++i) {
            const std::string tag = std::string(tc.name) + "[" + std::to_string(i) + "]";
            requireNear(curve.evaluate(kXs[i]), tc.expected[i], 1e-5, tag + " spline");
            requireNear(lut.apply(static_cast<float>(kXs[i])), tc.expected[i], 1e-5, tag + " lut");
        }
    }

    // 非单调曲线在 per_channel 下仍必须被拒绝
    const auto nonMono = makeCurve255({{0, 0}, {88, 188}, {168, 76}, {255, 255}});
    require(!validToneCurve(nonMono, ToneCurveEndpoints::Free, ToneCurveAlgorithm::PerChannel),
        "per_channel must still reject decreasing y");

    // 两点反转直线（例如负片效果 (0, 255) -> (255, 0)）
    const auto invert2 = makeCurve255({{0, 255}, {255, 0}});
    const ToneCurve invCurve(invert2, ToneCurveEndpoints::Free, ToneCurveAlgorithm::HuePreserving);
    requireNear(invCurve.evaluate(0.25), 0.75, 1e-12, "two-point decreasing linear");
}

void verifyColorReferenceTable() {
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const ToneCurveParametricLut emptyParam;
    const std::array<ToneCurveLut, 3> emptyChannels{};

    const ToneCurve steepSCurve(
        makeCurve255({{0, 0}, {64, 22}, {128, 128}, {192, 234}, {255, 255}}),
        ToneCurveEndpoints::Free,
        ToneCurveAlgorithm::HuePreserving);
    const ToneCurveLut steepSLut(steepSCurve);

    auto checkColor = [&](const RGB& in,
                          const ToneCurveLut& master,
                          float refineSat,
                          const std::array<ToneCurveLut, 3>& chs,
                          const RGB& expected,
                          const std::string& label) {
        const RGB exactOut = applyHuePreservingToneCurvesExact(
            in, emptyParam, master, refineSat, chs, TargetGamut::sRGB, true);
        const RGB fastOut = applyHuePreservingToneCurvesPixel(
            in, emptyParam, master, refineSat, chs, srgbLut, TargetGamut::sRGB, true);
        requireNear(exactOut.r, expected.r, 2e-4, label + " exact.r");
        requireNear(exactOut.g, expected.g, 2e-4, label + " exact.g");
        requireNear(exactOut.b, expected.b, 2e-4, label + " exact.b");
        requireNear(fastOut.r, expected.r, 2e-4, label + " fast.r");
        requireNear(fastOut.g, expected.g, 2e-4, label + " fast.g");
        requireNear(fastOut.b, expected.b, 2e-4, label + " fast.b");
    };

    checkColor(RGB(0.8f, 0.3f, 0.2f), steepSLut, 100.0f, emptyChannels,
               RGB(0.97999f, 0.0f, 0.0f), "steepS_warm_100");
    checkColor(RGB(0.8f, 0.3f, 0.2f), steepSLut, 50.0f, emptyChannels,
               RGB(0.86585f, 0.16648f, 0.02338f), "steepS_warm_50");
    checkColor(RGB(0.8f, 0.3f, 0.2f), steepSLut, 0.0f, emptyChannels,
               RGB(0.74781f, 0.24769f, 0.14954f), "steepS_warm_0");

    checkColor(RGB(0.15f, 0.45f, 0.7f), steepSLut, 100.0f, emptyChannels,
               RGB(0.0f, 0.39686f, 0.85879f), "steepS_cool_100");
    checkColor(RGB(0.15f, 0.45f, 0.7f), steepSLut, 50.0f, emptyChannels,
               RGB(0.0f, 0.39926f, 0.75520f), "steepS_cool_50");
    checkColor(RGB(0.15f, 0.45f, 0.7f), steepSLut, 0.0f, emptyChannels,
               RGB(0.02081f, 0.40123f, 0.65076f), "steepS_cool_0");

    for (float refSat : {100.0f, 50.0f, 0.0f}) {
        checkColor(RGB(0.5f, 0.5f, 0.5f), steepSLut, refSat, emptyChannels,
                   RGB(0.49806f, 0.49806f, 0.49806f), "steepS_gray");
    }

    const ToneCurve redCurve(
        makeCurve255({{0, 0}, {64, 42}, {192, 214}, {255, 255}}),
        ToneCurveEndpoints::Free,
        ToneCurveAlgorithm::HuePreserving);
    const ToneCurveLut emptyMaster;
    const std::array<ToneCurveLut, 3> redOnly{{ToneCurveLut(redCurve), ToneCurveLut{}, ToneCurveLut{}}};
    checkColor(RGB(0.8f, 0.3f, 0.2f), emptyMaster, 100.0f, redOnly,
               RGB(0.88606f, 0.26163f, 0.19787f), "red_warm");
    checkColor(RGB(0.15f, 0.45f, 0.7f), emptyMaster, 100.0f, redOnly,
               RGB(0.0f, 0.45911f, 0.70020f), "red_cool");
    checkColor(RGB(0.5f, 0.5f, 0.5f), emptyMaster, 100.0f, redOnly,
               RGB(0.49898f, 0.50011f, 0.50000f), "red_gray");

    // 恒等直线不执行多余空间换算，输出与输入逐字节一致
    const ToneCurve identityCurve(
        makeCurve255({{0, 0}, {255, 255}}),
        ToneCurveEndpoints::Free,
        ToneCurveAlgorithm::HuePreserving);
    require(!identityCurve.active(), "two-point diagonal is inactive");
    const ToneCurveLut identityLut(identityCurve);
    const RGB probe(0.3712345f, 0.6198765f, 0.1287654f);
    const RGB untouched = applyHuePreservingToneCurvesPixel(
        probe, emptyParam, identityLut, 50.0f, emptyChannels, srgbLut, TargetGamut::sRGB, false);
    require(std::memcmp(&probe, &untouched, sizeof(RGB)) == 0, "inactive curve is byte-identical");

    // 下降曲线时保持色相公式不交换 max' 与 min'
    const ToneCurve invertCurve(
        makeCurve255({{0, 255}, {255, 0}}),
        ToneCurveEndpoints::Free,
        ToneCurveAlgorithm::HuePreserving);
    const RGB dIn(0.8f, 0.5f, 0.2f);
    const RGB dInv = applyHuePreservingCurve1D(
        dIn, [&](float v) { return static_cast<float>(invertCurve.evaluate(v)); });
    requireNear(dInv.r, 0.2f, 1e-6, "invert max channel");
    requireNear(dInv.g, 0.5f, 1e-6, "invert mid channel");
    requireNear(dInv.b, 0.8f, 1e-6, "invert min channel");
}

struct ParametricCheckRow {
    double x;
    float shadows;
    float darks;
    float lights;
    float highlights;
    float splitShadow;
    float splitMidtone;
    float splitHighlight;
    double expected;
};

// 80 组参数曲线标准核对值（涵盖单段、四段组合、默认分割点、偏移分割点与 0.02 极窄分割点）
constexpr std::array<ParametricCheckRow, 80> kParametricCheckValues{{
    {0.0000000, -100.0f, -100.0f, +100.0f, +100.0f, 0.25f, 0.50f, 0.75f, 0.0000000},
    {1.0000000, -100.0f, -100.0f, +100.0f, +100.0f, 0.25f, 0.50f, 0.75f, 1.0000000},
    {0.2500000,   +0.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.2500000},
    {0.7300000,   +0.0f,   +0.0f,   +0.0f,   +0.0f, 0.15f, 0.38f, 0.85f, 0.7300000},
    {0.1250000, -100.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.0068109},
    {0.2500000, -100.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.1433536},
    {0.1250000,  -50.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.0603757},
    {0.2500000,  -50.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.2046609},
    {0.1800000,  +50.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.2298776},
    {0.3500000,  +50.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.3709851},
    {0.1800000, +100.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.2953279},
    {0.5000000, +100.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5000000},
    {0.6500000, +100.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.6500000},
    {0.2000000,  -75.0f,   +0.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.1030667},
    {0.2000000,   +0.0f, -100.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.0039424},
    {0.5000000,   +0.0f, -100.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.3027703},
    {0.2500000,   +0.0f,  -50.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.1330215},
    {0.5000000,   +0.0f,  -50.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.4155340},
    {0.3750000,   +0.0f,  +50.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.4674014},
    {0.6250000,   +0.0f,  +50.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.6817005},
    {0.3750000,   +0.0f, +100.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5916303},
    {0.5000000,   +0.0f, +100.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.7011697},
    {0.3000000,   +0.0f,  -25.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.2526667},
    {0.3000000,   +0.0f,  +25.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.3418360},
    {0.3000000,   +0.0f,  -75.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.1178114},
    {0.3000000,   +0.0f,  +75.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.4390142},
    {0.5000000,   +0.0f,   +0.0f, -100.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.3193753},
    {0.7500000,   +0.0f,   +0.0f, -100.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5332847},
    {0.5000000,   +0.0f,   +0.0f,  -50.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.4217398},
    {0.7500000,   +0.0f,   +0.0f,  -50.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.6470504},
    {0.5000000,   +0.0f,   +0.0f,  +50.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5891027},
    {0.7200000,   +0.0f,   +0.0f,  +50.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.8584697},
    {0.5000000,   +0.0f,   +0.0f, +100.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.7214376},
    {0.6500000,   +0.0f,   +0.0f, +100.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.9290156},
    {0.6800000,   +0.0f,   +0.0f,  -25.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.6295245},
    {0.6800000,   +0.0f,   +0.0f,  +25.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.7374502},
    {0.6800000,   +0.0f,   +0.0f,  -75.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5174262},
    {0.6800000,   +0.0f,   +0.0f,  +75.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.8969198},
    {0.3500000,   +0.0f,   +0.0f,   +0.0f, -100.0f, 0.25f, 0.50f, 0.75f, 0.3500000},
    {0.5000000,   +0.0f,   +0.0f,   +0.0f, -100.0f, 0.25f, 0.50f, 0.75f, 0.5000000},
    {0.7500000,   +0.0f,   +0.0f,   +0.0f, -100.0f, 0.25f, 0.50f, 0.75f, 0.6288354},
    {0.8500000,   +0.0f,   +0.0f,   +0.0f, -100.0f, 0.25f, 0.50f, 0.75f, 0.7081788},
    {0.8000000,   +0.0f,   +0.0f,   +0.0f,  -50.0f, 0.25f, 0.50f, 0.75f, 0.7390616},
    {0.8000000,   +0.0f,   +0.0f,   +0.0f,  +50.0f, 0.25f, 0.50f, 0.75f, 0.8667569},
    {0.8000000,   +0.0f,   +0.0f,   +0.0f, +100.0f, 0.25f, 0.50f, 0.75f, 0.9418082},
    {0.9200000,   +0.0f,   +0.0f,   +0.0f, +100.0f, 0.25f, 0.50f, 0.75f, 0.9979581},
    {0.8200000,   +0.0f,   +0.0f,   +0.0f,  -35.0f, 0.25f, 0.50f, 0.75f, 0.7780609},
    {0.8200000,   +0.0f,   +0.0f,   +0.0f,  +75.0f, 0.25f, 0.50f, 0.75f, 0.9325080},
    {0.2500000,   +0.0f,  -75.0f,  +75.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.1050250},
    {0.5000000,   +0.0f,  -75.0f,  +75.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5000503},
    {0.7500000,   +0.0f,  -75.0f,  +75.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.9116761},
    {0.2500000,   +0.0f,  -60.0f,  +60.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.1386639},
    {0.5000000,   +0.0f,  -60.0f,  +60.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5000364},
    {0.7500000,   +0.0f,  -60.0f,  +60.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.8763723},
    {0.1800000, +100.0f, -100.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.0488158},
    {0.3500000, +100.0f, -100.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.1654938},
    {0.6500000, +100.0f, -100.0f,   +0.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5291364},
    {0.3500000,   +0.0f, +100.0f, -100.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.4735837},
    {0.5000000,   +0.0f, +100.0f, -100.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.4999713},
    {0.6500000,   +0.0f, +100.0f, -100.0f,   +0.0f, 0.25f, 0.50f, 0.75f, 0.5208736},
    {0.2000000,  -40.0f,  +30.0f,  -20.0f,  +60.0f, 0.25f, 0.50f, 0.75f, 0.1924366},
    {0.4500000,  -40.0f,  +30.0f,  -20.0f,  +60.0f, 0.25f, 0.50f, 0.75f, 0.4733800},
    {0.7000000,  -40.0f,  +30.0f,  -20.0f,  +60.0f, 0.25f, 0.50f, 0.75f, 0.7349101},
    {0.8800000,  -40.0f,  +30.0f,  -20.0f,  +60.0f, 0.25f, 0.50f, 0.75f, 0.9465625},
    {0.1500000,  +50.0f,   +0.0f,   +0.0f,   +0.0f, 0.15f, 0.38f, 0.85f, 0.1828103},
    {0.3000000,  +50.0f,   +0.0f,   +0.0f,   +0.0f, 0.15f, 0.38f, 0.85f, 0.3055713},
    {0.2500000,   +0.0f,  +50.0f,   +0.0f,   +0.0f, 0.15f, 0.38f, 0.85f, 0.3251604},
    {0.6000000,   +0.0f,  +50.0f,   +0.0f,   +0.0f, 0.15f, 0.38f, 0.85f, 0.6385604},
    {0.3800000,   +0.0f,   +0.0f,  +50.0f,   +0.0f, 0.15f, 0.38f, 0.85f, 0.4611473},
    {0.7000000,   +0.0f,   +0.0f,  +50.0f,   +0.0f, 0.15f, 0.38f, 0.85f, 0.8794902},
    {0.6000000,   +0.0f,   +0.0f,   +0.0f,  +50.0f, 0.15f, 0.38f, 0.85f, 0.6164918},
    {0.8500000,   +0.0f,   +0.0f,   +0.0f,  +50.0f, 0.15f, 0.38f, 0.85f, 0.8964725},
    {0.0500000,  -75.0f,  -50.0f,  +50.0f,  +75.0f, 0.05f, 0.25f, 0.55f, 0.0028784},
    {0.2000000,  -75.0f,  -50.0f,  +50.0f,  +75.0f, 0.05f, 0.25f, 0.55f, 0.1752905},
    {0.4500000,  -75.0f,  -50.0f,  +50.0f,  +75.0f, 0.05f, 0.25f, 0.55f, 0.7046644},
    {0.5500000,  +60.0f,  -40.0f,  +40.0f,  -60.0f, 0.45f, 0.75f, 0.95f, 0.5340915},
    {0.7500000,  +60.0f,  -40.0f,  +40.0f,  -60.0f, 0.45f, 0.75f, 0.95f, 0.7500170},
    {0.9200000,  +60.0f,  -40.0f,  +40.0f,  -60.0f, 0.45f, 0.75f, 0.95f, 0.9293814},
    {0.1100000,  +80.0f,  -80.0f,  +80.0f,  -80.0f, 0.10f, 0.12f, 0.14f, 0.1078261},
    {0.8900000,  -80.0f,  +80.0f,  -80.0f,  +80.0f, 0.86f, 0.88f, 0.90f, 0.8842109}
}};

void verifyParametricAndSwitch() {
    // 默认编译开关必须返回 PerChannel，测试作用域可覆盖到 HuePreserving 并自动恢复
    require(defaultNewToneCurveAlgorithm() == ToneCurveAlgorithm::PerChannel,
        "default switch must be PerChannel");
    {
        ScopedNewToneCurveAlgorithmForTesting guard(ToneCurveAlgorithm::HuePreserving);
        require(defaultNewToneCurveAlgorithm() == ToneCurveAlgorithm::HuePreserving,
            "scoped test override switches to HuePreserving");
    }
    require(defaultNewToneCurveAlgorithm() == ToneCurveAlgorithm::PerChannel,
        "scoped test override restores PerChannel");

    ToneCurveParametricConfig zeroCfg;
    const ToneCurveParametric zeroParam(zeroCfg, ToneCurveAlgorithm::HuePreserving);
    require(!zeroParam.active() && zeroParam.prebakedTable() == nullptr, "zero parametric inactive");

    size_t validSplitChecked = 0;
    for (size_t i = 0; i < kParametricCheckValues.size(); ++i) {
        const auto& row = kParametricCheckValues[i];
        ToneCurveParametricConfig cfg;
        cfg.shadows = row.shadows;
        cfg.darks = row.darks;
        cfg.lights = row.lights;
        cfg.highlights = row.highlights;
        cfg.splitShadow = row.splitShadow;
        cfg.splitMidtone = row.splitMidtone;
        cfg.splitHighlight = row.splitHighlight;

        const std::string label = "parametric_check[" + std::to_string(i) + "]";
        requireNear(evaluateHuePreservingParametric(row.x, cfg), row.expected, 1e-6, label + " exact");
        if (cfg.valid()) {
            ++validSplitChecked;
            const ToneCurveParametric hpParam(cfg, ToneCurveAlgorithm::HuePreserving);
            const ToneCurveParametricLut hpLut(hpParam);
            requireNear(hpParam.evaluate(row.x), row.expected, 1e-5, label + " 4097_eval");
            requireNear(hpLut.apply(static_cast<float>(row.x)), row.expected, 1e-5, label + " 4097_lut");
            if (hpParam.active()) {
                const auto* tbl = hpParam.prebakedTable();
                require(tbl != nullptr, label + " prebaked 4097 table exists");
                for (size_t k = 1; k < tbl->size(); ++k) {
                    require((*tbl)[k] >= (*tbl)[k - 1], label + " 4097 table strictly non-decreasing");
                }
            }
        }
    }
    require(validSplitChecked == 78u, "78 of 80 check rows fall within recipe split bounds");

    ToneCurveParametricConfig activeCfg;
    activeCfg.shadows = -40.0f;
    activeCfg.darks = -25.0f;
    activeCfg.lights = 30.0f;
    activeCfg.highlights = 20.0f;
    activeCfg.splitShadow = 0.20f;
    activeCfg.splitMidtone = 0.55f;
    activeCfg.splitHighlight = 0.80f;
    const ToneCurveParametric hpParamCheck(activeCfg, ToneCurveAlgorithm::HuePreserving);
    const ToneCurveParametric pcParam(activeCfg, ToneCurveAlgorithm::PerChannel);
    require(hpParamCheck.active() && hpParamCheck.prebakedTable() != nullptr, "4097 prebaked table built");
    require(std::abs(hpParamCheck.evaluate(0.25) - pcParam.evaluate(0.25)) > 1e-3,
        "hue_preserving parametric uses distinct 4097 table");
}

void verifyNeutralGrayPreservation() {
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    const std::array<ToneCurveLut, 3> emptyChannels{};

    ToneCurveParametricConfig pmCfg;
    pmCfg.shadows = -45.0f;
    pmCfg.darks = 30.0f;
    pmCfg.lights = 40.0f;
    pmCfg.highlights = -50.0f;
    const ToneCurveParametric pmCurve(pmCfg, ToneCurveAlgorithm::HuePreserving);
    const ToneCurveParametricLut pmLut(pmCurve);

    const ToneCurve steepSCurve(
        makeCurve255({{0, 0}, {64, 22}, {128, 128}, {192, 234}, {255, 255}}),
        ToneCurveEndpoints::Free,
        ToneCurveAlgorithm::HuePreserving);
    const ToneCurveLut steepSLut(steepSCurve);

    ToneCurveConfig sharpCfg;
    sharpCfg.mode = ToneCurveMode::Custom;
    sharpCfg.count = 4;
    sharpCfg.points[0] = {0.0, 0.0};
    sharpCfg.points[1] = {0.249999, 0.0};
    sharpCfg.points[2] = {0.250001, 1.0};
    sharpCfg.points[3] = {1.0, 1.0};
    const ToneCurve sharpCurve(sharpCfg, ToneCurveEndpoints::Free, ToneCurveAlgorithm::HuePreserving);
    const ToneCurveLut sharpLut(sharpCurve);

    const ToneCurve inwardCurve(
        makeCurve255({{20, 28}, {128, 128}, {235, 224}}),
        ToneCurveEndpoints::Free,
        ToneCurveAlgorithm::HuePreserving);
    const ToneCurveLut inwardLut(inwardCurve);

    auto quant16 = [](float v) noexcept -> uint16_t {
        const float clamped = std::clamp(v, 0.0f, 1.0f);
        return static_cast<uint16_t>(std::lround(static_cast<double>(clamped) * 65535.0));
    };

    // 4097 级中性灰过白色曲线 + 参数曲线，优化饱和度 0/40/100，四种输出色彩空间 16 位三通道完全相等
    const std::array<ExportColorSpace, 4> kColorSpaces{{
        ExportColorSpace::sRGB,
        ExportColorSpace::DisplayP3,
        ExportColorSpace::AdobeRGB,
        ExportColorSpace::ProPhotoRGB
    }};
    for (ExportColorSpace cs : kColorSpaces) {
        const TargetGamut tg = targetGamutFromExportColorSpace(cs);
        for (float refSat : {0.0f, 40.0f, 100.0f}) {
            for (const ToneCurveLut* whiteLut : {&steepSLut, &sharpLut}) {
                ImageData fastImg(4097, 1);
                ImageData exactImg(4097, 1);
                for (int k = 0; k <= 4096; ++k) {
                    const float g = static_cast<float>(k) / 4096.0f;
                    const RGB in(g, g, g);
                    const RGB fOut = applyHuePreservingToneCurvesPixel(
                        in, pmLut, *whiteLut, refSat, emptyChannels, srgbLut, tg, true);
                    const RGB eOut = applyHuePreservingToneCurvesExact(
                        in, pmLut, *whiteLut, refSat, emptyChannels, tg, true);
                    require(fOut.r == fOut.g && fOut.g == fOut.b,
                        "fast neutral gray working output channels must be strictly equal");
                    require(eOut.r == eOut.g && eOut.g == eOut.b,
                        "exact neutral gray working output channels must be strictly equal");
                    fastImg.pixels[static_cast<size_t>(k)] = fOut;
                    exactImg.pixels[static_cast<size_t>(k)] = eOut;
                }
                applyTargetEncodeFromWorkingSrgb(fastImg, cs);
                applyTargetEncodeFromWorkingSrgb(exactImg, cs);
                for (int k = 0; k <= 4096; ++k) {
                    const RGB& fp = fastImg.pixels[static_cast<size_t>(k)];
                    const RGB& ep = exactImg.pixels[static_cast<size_t>(k)];
                    const uint16_t fr = quant16(fp.r), fg = quant16(fp.g), fb = quant16(fp.b);
                    const uint16_t er = quant16(ep.r), eg = quant16(ep.g), eb = quant16(ep.b);
                    require(fr == fg && fg == fb,
                        "fast 16-bit neutral gray must have identical R==G==B across all 4 export color spaces");
                    require(er == eg && eg == eb,
                        "exact 16-bit neutral gray must have identical R==G==B across all 4 export color spaces");
                }
            }
        }
    }

    // 超出 0-1 的灰和宽松输出（clampOutput01=false）：三通道严格相等，且与曲线一维边界值最大不超 1 LSB
    const ToneCurveParametricLut emptyParam;
    for (TargetGamut tg : {TargetGamut::sRGB, TargetGamut::DisplayP3, TargetGamut::AdobeRGB, TargetGamut::ProPhotoRGB}) {
        for (float refSat : {0.0f, 40.0f, 100.0f}) {
            for (float g : {-0.50f, -0.15f, -0.001f, 1.001f, 1.15f, 1.50f}) {
                const RGB in(g, g, g);
                const RGB oCombo = applyHuePreservingToneCurvesPixel(
                    in, pmLut, steepSLut, refSat, emptyChannels, srgbLut, tg, false);
                require(oCombo.r == oCombo.g && oCombo.g == oCombo.b,
                    "out-of-range unbounded gray keeps R==G==B");
                const float expCombo = steepSLut.apply(pmLut.apply(g));
                require(std::abs(static_cast<int>(quant16(oCombo.r)) - static_cast<int>(quant16(expCombo))) <= 1,
                    "out-of-range unbounded gray combo within 1 LSB of boundary");

                const RGB oInward = applyHuePreservingToneCurvesPixel(
                    in, emptyParam, inwardLut, refSat, emptyChannels, srgbLut, tg, false);
                require(oInward.r == oInward.g && oInward.g == oInward.b,
                    "out-of-range unbounded inward-endpoint gray keeps R==G==B");
                const float expInward = inwardLut.apply(g);
                require(std::abs(static_cast<int>(quant16(oInward.r)) - static_cast<int>(quant16(expInward))) <= 1,
                    "out-of-range unbounded inward-endpoint gray within 1 LSB of boundary");
            }
        }
    }
}

#endif

}

int main() {
    try {
#ifdef SONY2FUJI_EXPECT_COMPILED_HUE_PRESERVING_DEFAULT
        require(defaultNewToneCurveAlgorithm() == ToneCurveAlgorithm::HuePreserving,
            "compile-time SONY2FUJI_DEFAULT_NEW_CURVE_HUE_PRESERVING=1 must select HuePreserving");
#else
        verifySplineReferenceTable();
        verifyColorReferenceTable();
        verifyParametricAndSwitch();
        verifyNeutralGrayPreservation();
#endif
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "tone_curve_hue_preserving_tests failed: " << e.what() << "\n";
        return 1;
    }
}
