#include "sony2fuji/ffi/analog_extension.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "analog_synthetic_assets.h"

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {

int gFailures = 0;

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

struct GrainStats {
    double lumaRms = 0.0;
    double chromaRms = 0.0;
};

GrainStats measureGrain(const std::string& stock, const std::string& format, float linearValue, float exposureCoupling = 1.0f) {
    constexpr int kW = 512;
    constexpr int kH = 512;
    sony2fuji::ImageData img(kW, kH);
    for (auto& px : img.pixels) px = {linearValue, linearValue, linearValue};

    sony2fuji::RenderParams params{};
    params.intent = sony2fuji::RenderIntent::Preview;
    params.analog.filmPresent = true;
    params.analog.filmEnabled = true;
    params.analog.filmJson = std::string(R"({"enabled":true,"stock":")") + stock +
        R"(","print_profile":"auto","format":")" + format +
        R"(","strength":1.0,"grain":{"enabled":true,"amount":1.0,"exposure_coupling":)" +
        std::to_string(exposureCoupling) + R"(,"seed":12345}})";

    sony2fuji::CpuStagePass pass{};
    pass.analysisWidth = kW;
    pass.analysisHeight = kH;
    const auto st = sony2fuji::runCpuStageChain(img, params, pass);
    check(st == sony2fuji::RenderStatus::Ok, "grain render succeeded for " + stock + "/" + format);

    const size_t n = img.pixels.size();
    double meanL = 0.0, meanC1 = 0.0, meanC2 = 0.0;
    for (const auto& px : img.pixels) {
        meanL += 0.2126 * px.r + 0.7152 * px.g + 0.0722 * px.b;
        meanC1 += (px.r - px.g);
        meanC2 += (px.b - px.g);
    }
    meanL /= static_cast<double>(n);
    meanC1 /= static_cast<double>(n);
    meanC2 /= static_cast<double>(n);

    double varL = 0.0, varC = 0.0;
    for (const auto& px : img.pixels) {
        const double l = 0.2126 * px.r + 0.7152 * px.g + 0.0722 * px.b;
        const double dl = l - meanL;
        const double dc1 = (px.r - px.g) - meanC1;
        const double dc2 = (px.b - px.g) - meanC2;
        varL += dl * dl;
        varC += 0.5 * (dc1 * dc1 + dc2 * dc2);
    }
    return {std::sqrt(varL / static_cast<double>(n)), std::sqrt(varC / static_cast<double>(n))};
}

} // namespace

int main() {
    sony2fuji::test_analog::ScopedSyntheticAnalogAssets synthAssets;
    check(synthAssets.filesWritten(), "synthetic assets written");

    const auto g8   = measureGrain("Synthetic Neg 400", "8mm", 0.18f);
    const auto g16  = measureGrain("Synthetic Neg 400", "16mm", 0.18f);
    const auto g35  = measureGrain("Synthetic Neg 400", "35mm", 0.18f);
    const auto g120 = measureGrain("Synthetic Neg 400", "120", 0.18f);
    const auto g65  = measureGrain("Synthetic Neg 400", "65mm", 0.18f);
    const auto g4x5 = measureGrain("Synthetic Neg 400", "4x5", 0.18f);
    std::cout << "Format RMS (Synthetic Neg 400 @ 0EV): 8mm=" << g8.lumaRms
              << " 16mm=" << g16.lumaRms << " 35mm=" << g35.lumaRms
              << " 120=" << g120.lumaRms << " 65mm=" << g65.lumaRms
              << " 4x5=" << g4x5.lumaRms << "\n";
    check(g8.lumaRms > g16.lumaRms && g16.lumaRms > g35.lumaRms &&
          g35.lumaRms > g120.lumaRms && g120.lumaRms > g65.lumaRms &&
          g120.lumaRms > g4x5.lumaRms,
          "format RMS must strictly decrease across 8mm -> 16mm -> 35mm -> 120 -> 4x5");

    const auto bw35  = measureGrain("Synthetic BW 400", "35mm", 0.18f);
    const auto bw120 = measureGrain("Synthetic BW 400", "120", 0.18f);
    const auto bw4x5 = measureGrain("Synthetic BW 400", "4x5", 0.18f);
    check(bw35.lumaRms > bw120.lumaRms && bw120.lumaRms > bw4x5.lumaRms,
          "B&W format RMS decreases 35mm -> 120 -> 4x5");
    check(bw35.chromaRms < 1e-5 && bw120.chromaRms < 1e-5 && bw4x5.chromaRms < 1e-5,
          "B&W grain across formats remains strictly achromatic");

    const auto n160 = measureGrain("Synthetic Neg 160", "35mm", 0.18f);
    const auto n400 = measureGrain("Synthetic Neg 400", "35mm", 0.18f);
    const auto n800 = measureGrain("Synthetic Neg 800", "35mm", 0.18f);
    check(n160.lumaRms < n400.lumaRms && n400.lumaRms < n800.lumaRms,
          "Synthetic Neg ISO RMS ordering 160 < 400 < 800");

    const auto bw100  = measureGrain("Synthetic BW 100", "35mm", 0.18f);
    const auto bw400  = measureGrain("Synthetic BW 400", "35mm", 0.18f);
    const auto bw1600 = measureGrain("Synthetic BW 1600", "35mm", 0.18f);
    check(bw100.lumaRms < bw400.lumaRms && bw400.lumaRms < bw1600.lumaRms,
          "Synthetic B&W RMS ordering 100 < 400 < 1600");

    check(bw100.chromaRms < 1e-4, "Synthetic BW 100 chroma RMS must be near zero");
    check(bw400.chromaRms < 1e-4, "Synthetic BW 400 chroma RMS must be near zero");
    check(bw1600.chromaRms < 1e-4, "Synthetic BW 1600 chroma RMS must be near zero");
    check(n400.chromaRms > 0.0005, "Color negative Synthetic Neg 400 retains organic chroma grain");

    const auto negShadCoupled   = measureGrain("Synthetic Neg 400", "35mm", 0.18f * std::exp2(-2.0f), 1.0f);
    const auto negShadUncoupled = measureGrain("Synthetic Neg 400", "35mm", 0.18f * std::exp2(-2.0f), 0.0f);
    const auto negMid           = measureGrain("Synthetic Neg 400", "35mm", 0.18f, 1.0f);
    const auto negHiCoupled     = measureGrain("Synthetic Neg 400", "35mm", 0.18f * std::exp2(2.5f), 1.0f);
    const auto negHiUncoupled   = measureGrain("Synthetic Neg 400", "35mm", 0.18f * std::exp2(2.5f), 0.0f);
    std::cout << "Negative EV RMS (Synthetic Neg 400): -2EV coupled=" << negShadCoupled.lumaRms
              << " uncoupled=" << negShadUncoupled.lumaRms
              << " 0EV=" << negMid.lumaRms
              << " +2.5EV coupled=" << negHiCoupled.lumaRms
              << " uncoupled=" << negHiUncoupled.lumaRms << "\n";
    check(negShadCoupled.lumaRms > negShadUncoupled.lumaRms * 1.25,
          "Negative underexposed shadow coupling boosts RMS over uncoupled");
    check(negHiCoupled.lumaRms < negHiUncoupled.lumaRms * 0.70 && negHiCoupled.lumaRms < negMid.lumaRms * 0.55,
          "Negative overexposed highlights decay compared to uncoupled & midtone");

    const auto revMid = measureGrain("Synthetic Slide 100", "35mm", 0.18f);
    const auto revHi  = measureGrain("Synthetic Slide 100", "35mm", 0.18f * std::exp2(2.5f));
    std::cout << "Reversal EV RMS (Synthetic Slide 100): 0EV=" << revMid.lumaRms
              << " +2.5EV=" << revHi.lumaRms << "\n";
    check(revHi.lumaRms < revMid.lumaRms * 0.25,
          "Reversal E-6 overexposed highlights bleach toward zero grain");

    if (gFailures == 0) {
        std::cout << "analog_engine_grain_tests: ALL PASSED\n";
    }
    return gFailures == 0 ? 0 : 1;
}
