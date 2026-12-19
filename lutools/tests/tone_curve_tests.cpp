#include "domain/tone/photo_tone_curve.h"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <fstream>
#include <limits>
#include <random>
#include <stdexcept>

using namespace sony2fuji;
static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
static ToneCurveConfig config(std::initializer_list<ToneCurvePoint> points) {
    ToneCurveConfig result{ToneCurveMode::Custom, static_cast<uint32_t>(points.size()), {}};
    std::copy(points.begin(), points.end(), result.points.data());
    return result;
}
int main() {
    try {
        std::ifstream fixture(SONY2FUJI_CURVE_REFERENCE);
        nlohmann::json reference;fixture >> reference;
        for (const auto& example : reference.at("cases")) {
            auto points=config({{0,0},{1,1}});
            points.count=static_cast<uint32_t>(example.at("points").size());
            for (uint32_t i=0;i<points.count;++i)
                points.points[i]={example["points"][i][0].get<double>(),example["points"][i][1].get<double>()};
            const ToneCurve curve(points);
            for (const auto& sample : example.at("samples"))
                require(std::abs(curve.evaluate(sample[0].get<double>())-sample[1].get<double>())<2e-14,
                    "independent SciPy reference matches");
        }
        const auto identity=config({{0,0},{.1,.1},{.8,.8},{1,1}});
        require(validToneCurve(identity), "identity config valid");
        ToneCurve curve(identity);
        require(!curve.active() && curve.custom(), "custom identity retains mode and bypasses");
        for (double value : {-1.0,0.0,.123456789,1.0,2.0})
            require(curve.evaluate(value)==value, "identity preserves working residual exactly");
        auto source=config({{0,0},{.25,.125},{.75,.875},{1,1}});
        curve=ToneCurve(source);
        require(curve.active() && curve.gpuSupported(), "ordinary curve enabled on GPU");
        // Independent PCHIP: internal slope 27/38, endpoint slope 1/6.
        require(std::abs(curve.evaluate(.125)-(.0625+.03125*(1.0/6-27.0/38)))<1e-14,
            "PCHIP weighted harmonic and one-sided slopes");
        for (uint32_t i=0;i<source.count;++i)
            require(curve.evaluate(source.points[i].x)==source.points[i].y, "passes every control point");
        for (double x : {.25,.75}) {
            const double e=1e-6;
            const double left=(curve.evaluate(x)-curve.evaluate(x-e))/e;
            const double right=(curve.evaluate(x+e)-curve.evaluate(x))/e;
            require(std::abs(left-right)<3e-5, "first derivative continuous");
        }
        for (int invalid=0;invalid<9;++invalid) {
            auto bad=source;
            if (invalid==0) bad.mode=static_cast<ToneCurveMode>(9);
            if (invalid==1) bad.count=1;
            if (invalid==2) bad.count=34;
            if (invalid==3) bad.points[0].y=.01;
            if (invalid==4) bad.points[3].x=.99;
            if (invalid==5) bad.points[2].x=.25;
            if (invalid==6) bad.points[2].y=.1;
            if (invalid==7) bad.points[1].x=std::numeric_limits<double>::quiet_NaN();
            if (invalid==8) bad.points[1].y=std::numeric_limits<double>::infinity();
            require(!validToneCurve(bad), "invalid curve rejected");
        }
        std::mt19937 random(1909);
        std::uniform_real_distribution<double> unit(0,1);
        for (int sample=0;sample<120;++sample) {
            auto points=config({{0,0},{1,1}});
            points.count=sample%32+2;
            double xs[33]{},ys[33]{};
            xs[points.count-1]=ys[points.count-1]=1;
            for (uint32_t i=1;i+1<points.count;++i) { xs[i]=unit(random);ys[i]=unit(random); }
            std::sort(xs,xs+points.count);std::sort(ys,ys+points.count);
            for (uint32_t i=0;i<points.count;++i) points.points[i]={xs[i],ys[i]};
            require(validToneCurve(points), "2 through 33 ordered points valid");
            curve=ToneCurve(points);
            double previous=-1;
            for (int step=0;step<=10000;++step) {
                const double y=curve.evaluate(step/10000.0);
                require(std::isfinite(y) && y>=0 && y<=1 && y>=previous-1e-14,
                    "dense random curves remain monotone and bounded");
                previous=y;
            }
        }
        for (auto points : {config({{0,0},{.2,0},{.8,1},{1,1}}),
                            config({{0,0},{.5,.1},{std::nextafter(.5,1.0),.9},{1,1}}),
                            config({{0,0},{std::numeric_limits<double>::denorm_min(),.7},{1,1}})}) {
            require(validToneCurve(points), "plateau and arbitrarily close valid points accepted");
            curve=ToneCurve(points);
            for (uint32_t i=0;i+1<points.count;++i) {
                double previous=points.points[i].y;
                for (int step=0;step<=1000;++step) {
                    const double x=points.points[i].x+(points.points[i+1].x-points.points[i].x)*step/1000;
                    const double y=curve.evaluate(x);
                    require(std::isfinite(y) && y>=previous-1e-14 && y<=points.points[i+1].y+1e-14,
                        "narrow intervals and plateaus never overshoot");
                    previous=y;
                }
            }
        }
        require(!curve.gpuSupported(), "precision-limited curve requires CPU");
        require(ToneCurve(config({{0,0},{.5,.25},{.59375,.75},{1,1}})).gpuSupported(),
            "GPU derivative bound includes exact threshold");
        require(!ToneCurve(config({{0,0},{.5,.25},{std::nextafter(.59375,0.0),.75},{1,1}})).gpuSupported(),
            "GPU derivative bound rejects next value above threshold");
        require(!ToneCurve(config({{0,0},{1e-44,2e-44},{1,1}})).gpuSupported(),
            "GPU flush-to-zero interval falls back to CPU");
        const double tiny=2e-320;
        curve=ToneCurve(config({{0,0},{tiny,2*tiny},{1,1}}));
        require(std::abs(curve.segment(0).tangent1-1.5*tiny)<=4*std::numeric_limits<double>::denorm_min(),
            "subnormal interval retains nonzero PCHIP harmonic tangent");
        require(std::abs(curve.evaluate(tiny/2)-1.0625*tiny)<=4*std::numeric_limits<double>::denorm_min(),
            "subnormal PCHIP reference remains accurate");

        // v2: unpinned endpoints (both X and Y)
        const auto matteFade = config({{0.0, 0.12}, {0.5, 0.52}, {1.0, 0.88}});
        require(!validToneCurve(matteFade, ToneCurveEndpoints::Pinned), "v1 rejects unpinned endpoints");
        require(validToneCurve(matteFade, ToneCurveEndpoints::FreeY), "v2 accepts unpinned endpoints");
        const ToneCurve matteCurve(matteFade, ToneCurveEndpoints::FreeY);
        require(matteCurve.active() && matteCurve.gpuSupported(), "unpinned curve active and GPU supported");
        require(std::abs(matteCurve.evaluate(-0.2) - 0.12) < 1e-12 &&
                std::abs(matteCurve.evaluate(0.0) - 0.12) < 1e-12 &&
                std::abs(matteCurve.evaluate(1.0) - 0.88) < 1e-12 &&
                std::abs(matteCurve.evaluate(1.5) - 0.88) < 1e-12,
            "unpinned curve clamps outside [0,1] to y0 and y1");

        const auto freeXClip = config({{0.15, 0.0}, {0.85, 1.0}});
        require(!validToneCurve(freeXClip, ToneCurveEndpoints::Pinned), "v1 rejects unpinned X endpoints");
        require(!validToneCurve(freeXClip, ToneCurveEndpoints::FreeY), "SDR v17 / HDR v9 rejects unpinned X endpoints");
        require(validToneCurve(freeXClip, ToneCurveEndpoints::Free), "SDR v18 / HDR v10 accepts unpinned X endpoints");
        const ToneCurve clipCurve(freeXClip, ToneCurveEndpoints::Free);
        require(clipCurve.active() && clipCurve.gpuSupported(), "free-X clip curve active and GPU supported");
        require(clipCurve.evaluate(0.0) == 0.0 && clipCurve.evaluate(0.15) == 0.0 &&
                clipCurve.evaluate(0.85) == 1.0 && clipCurve.evaluate(1.0) == 1.0 &&
                std::abs(clipCurve.evaluate(0.5) - 0.5) < 1e-12,
            "free-X clip curve clamps flat outside [x0, x1] and interpolates inside");

        const auto diagInset = config({{0.1, 0.1}, {0.9, 0.9}});
        require(validToneCurve(diagInset, ToneCurveEndpoints::Free), "diagonal inset curve valid");
        const ToneCurve diagCurve(diagInset, ToneCurveEndpoints::Free);
        require(diagCurve.active(), "diagonal inset curve with x0!=0/x1!=1 must not bypass");
        require(std::abs(diagCurve.evaluate(0.0) - 0.1) < 1e-12 &&
                std::abs(diagCurve.evaluate(0.5) - 0.5) < 1e-12 &&
                std::abs(diagCurve.evaluate(1.0) - 0.9) < 1e-12,
            "diagonal inset curve clamps outside [0.1, 0.9]");

        const auto freeXY = config({{0.15, 0.08}, {0.5, 0.55}, {0.85, 0.92}});
        require(validToneCurve(freeXY, ToneCurveEndpoints::Free), "combined free X/Y endpoints valid");
        const ToneCurve freeXYCurve(freeXY, ToneCurveEndpoints::Free);
        require(std::abs(freeXYCurve.evaluate(0.05) - 0.08) < 1e-12 &&
                std::abs(freeXYCurve.evaluate(0.95) - 0.92) < 1e-12,
            "combined free X/Y curve clamps flat outside [x0, x_{n-1}]");

        for (auto badFree : {
            config({{-0.01, 0.0}, {1.0, 1.0}}),
            config({{0.0, 0.0}, {1.01, 1.0}}),
            config({{0.5, 0.0}, {0.5, 1.0}}),
            config({{0.2, 0.8}, {0.8, 0.2}})
        }) {
            require(!validToneCurve(badFree, ToneCurveEndpoints::Free), "v2 still rejects out-of-range or non-monotone endpoints");
        }

        // v2: parametric curve validation, zero-band bypass with custom splits, and strict monotonicity
        ToneCurveParametricConfig zeroCustomSplits{};
        zeroCustomSplits.splitShadow = 0.15f;
        zeroCustomSplits.splitMidtone = 0.40f;
        zeroCustomSplits.splitHighlight = 0.85f;
        require(zeroCustomSplits.valid() && !zeroCustomSplits.active(), "zero bands inactive regardless of splits");
        const ToneCurveParametric bypassParam(zeroCustomSplits);
        require(!bypassParam.active(), "parametric evaluator inactive when bands are zero");
        for (double v : {-0.5, 0.0, 0.18, 0.5, 1.0, 1.75}) {
            require(bypassParam.evaluate(v) == v, "parametric zero-band bypass preserves residual exactly");
        }

        const std::array<ToneCurveParametricConfig, 4> extremeCases{{
            { -100.f, 100.f, -100.f, 100.f, 0.25f, 0.27f, 0.55f },
            { 100.f, -100.f, 100.f, -100.f, 0.25f, 0.27f, 0.55f },
            { -100.f, 100.f, -100.f, 100.f, 0.05f, 0.25f, 0.55f },
            { 100.f, -100.f, 100.f, -100.f, 0.43f, 0.45f, 0.95f },
        }};
        for (const auto& cfg : extremeCases) {
            require(cfg.valid() && cfg.active(), "extreme min-gap parametric config valid");
            const ToneCurveParametric p(cfg);
            require(p.evaluate(0.0) == 0.0 && p.evaluate(1.0) == 1.0, "parametric endpoints stay 0 and 1");
            double prev = -1.0;
            for (int k = 0; k <= 2000; ++k) {
                const double x = static_cast<double>(k) / 2000.0;
                const double y = p.evaluate(x);
                require(std::isfinite(y) && y >= 0.0 && y <= 1.0, "parametric output bounded in [0,1]");
                if (k > 0) require(y > prev, "parametric curve strictly increasing even at min split gap");
                prev = y;
            }
        }
        {
            ToneCurveParametricConfig bad = zeroCustomSplits;
            bad.shadows = 101.f;
            require(!bad.valid(), "rejects band > 100");
            bad = zeroCustomSplits;
            bad.splitShadow = 0.26f;
            bad.splitMidtone = 0.27f;
            require(!bad.valid(), "rejects split gap < 0.02");
            bad = zeroCustomSplits;
            bad.splitHighlight = std::numeric_limits<float>::quiet_NaN();
            require(!bad.valid(), "rejects NaN split");
        }
        {
            // Wave 2B-SDR: Pre-baked 4096-entry ToneCurveLut & ToneCurveParametricLut verification
            const ToneCurve inactiveCurve;
            const ToneCurveLut inactiveLut(inactiveCurve);
            require(!inactiveLut.active, "default ToneCurveLut inactive");
            for (float v : {-0.35f, 0.0f, 0.5f, 1.0f, 1.85f}) {
                require(inactiveLut.apply(v) == v, "inactive ToneCurveLut preserves <0 and >1 residuals verbatim");
            }

            const ToneCurve smoothCurve(config({{0.15, 0.08}, {0.35, 0.42}, {0.72, 0.78}, {0.88, 0.94}}), ToneCurveEndpoints::Free);
            const ToneCurveLut smoothLut(smoothCurve);
            require(smoothLut.active && smoothLut.useLut, "smooth wide-segment curve uses 4096-entry LUT");
            require(smoothLut.apply(-0.25f) == static_cast<float>(smoothCurve.evaluate(-0.25)),
                    "ToneCurveLut clamps below x0 to y0");
            require(smoothLut.apply(0.15f) == static_cast<float>(smoothCurve.evaluate(0.15)),
                    "ToneCurveLut exact at x0");
            require(smoothLut.apply(0.88f) == static_cast<float>(smoothCurve.evaluate(0.88)),
                    "ToneCurveLut exact at x1");
            require(smoothLut.apply(1.50f) == static_cast<float>(smoothCurve.evaluate(1.50)),
                    "ToneCurveLut clamps above x1 to y1");
            float maxLutErr = 0.0f;
            for (int k = 0; k <= 10000; ++k) {
                const float x = -0.1f + 1.2f * (static_cast<float>(k) / 10000.0f);
                const float got = smoothLut.apply(x);
                const float exact = static_cast<float>(smoothCurve.evaluate(static_cast<double>(x)));
                maxLutErr = std::max(maxLutErr, std::abs(got - exact));
            }
            require(maxLutErr < 2e-5f, "ToneCurveLut matches exact double evaluate within 2e-5");
            const float nanVal = std::numeric_limits<float>::quiet_NaN();
            require(std::isnan(smoothLut.apply(nanVal)), "ToneCurveLut propagates NaN safely");
            require(smoothLut.apply(std::numeric_limits<float>::infinity()) == smoothLut.y1 &&
                    smoothLut.apply(-std::numeric_limits<float>::infinity()) == smoothLut.y0,
                    "ToneCurveLut handles +/-Inf endpoints safely");

            // Near-step curve must fall back to exact evaluate(double) rather than quantizing the step
            const ToneCurve steepCurve(config({{0.0, 0.0}, {0.5, 0.0}, {0.5005, 1.0}, {1.0, 1.0}}));
            const ToneCurveLut steepLut(steepCurve);
            require(steepLut.active && !steepLut.useLut, "near-step curve disables 4096 LUT quantization");
            const float stepProbe = 0.50025f;
            require(steepLut.apply(stepProbe) == static_cast<float>(steepCurve.evaluate(static_cast<double>(stepProbe))),
                    "near-step ToneCurveLut falls back to exact double evaluation");

            const ToneCurveParametric inactiveParam(zeroCustomSplits);
            const ToneCurveParametricLut inactiveParamLut(inactiveParam);
            require(!inactiveParamLut.active, "zero-band ToneCurveParametricLut inactive");
            for (float v : {-0.4f, 0.0f, 0.42f, 1.0f, 2.25f}) {
                require(inactiveParamLut.apply(v) == v, "inactive ToneCurveParametricLut preserves <0 and >1 residuals");
            }

            const ToneCurveParametric activeParam(extremeCases[0]);
            const ToneCurveParametricLut activeParamLut(activeParam);
            require(activeParamLut.active, "active ToneCurveParametricLut active");
            require(activeParamLut.apply(-0.25f) == 0.0f && activeParamLut.apply(0.0f) == 0.0f &&
                    activeParamLut.apply(1.0f) == 1.0f && activeParamLut.apply(1.75f) == 1.0f,
                    "active ToneCurveParametricLut clamps outside [0,1]");
            float maxParamErr = 0.0f;
            for (int k = 0; k <= 8192; ++k) {
                const float x = static_cast<float>(k) / 8192.0f;
                const float got = activeParamLut.apply(x);
                const float exact = static_cast<float>(activeParam.evaluate(static_cast<double>(x)));
                maxParamErr = std::max(maxParamErr, std::abs(got - exact));
            }
            require(maxParamErr < 2e-5f, "ToneCurveParametricLut matches exact double evaluate within 2e-5");
            require(std::isnan(activeParamLut.apply(nanVal)), "ToneCurveParametricLut propagates NaN safely");
        }
        std::cout << "Tone curve checks passed\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n';return 1; }
}
