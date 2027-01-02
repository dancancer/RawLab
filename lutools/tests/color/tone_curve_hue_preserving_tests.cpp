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

    ToneCurveParametricConfig activeCfg;
    activeCfg.shadows = -40.0f;
    activeCfg.darks = -25.0f;
    activeCfg.lights = 30.0f;
    activeCfg.highlights = 20.0f;
    activeCfg.splitShadow = 0.20f;
    activeCfg.splitMidtone = 0.55f;
    activeCfg.splitHighlight = 0.80f;
    const ToneCurveParametric hpParam(activeCfg, ToneCurveAlgorithm::HuePreserving);
    const ToneCurveParametric pcParam(activeCfg, ToneCurveAlgorithm::PerChannel);
    require(hpParam.active() && hpParam.prebakedTable() != nullptr, "4097 prebaked table built");
    requireNear(hpParam.evaluate(0.0), 0.0, 1e-7, "parametric 0 endpoint");
    requireNear(hpParam.evaluate(1.0), 1.0, 1e-7, "parametric 1 endpoint");
    require(hpParam.evaluate(0.20) < 0.20, "negative shadows/darks lowers shadows");
    require(hpParam.evaluate(0.80) > 0.80, "positive lights/highlights lifts highlights");
    require(std::abs(hpParam.evaluate(0.25) - pcParam.evaluate(0.25)) > 1e-3,
        "hue_preserving parametric uses distinct 4097 table");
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
#endif
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "tone_curve_hue_preserving_tests failed: " << e.what() << "\n";
        return 1;
    }
}
