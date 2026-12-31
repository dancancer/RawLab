#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

#include "../../Bridge/DisplayV5RelativeWhiteBalance.h"

namespace {

int gFailures = 0;

void expect(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        ++gFailures;
    }
}

std::string fixturePath() {
#ifdef RAWLAB_SOURCE_ROOT
    return std::string(RAWLAB_SOURCE_ROOT) + "/Shared/fixtures/display-v5-wb-scale-v1.json";
#else
    return "Shared/fixtures/display-v5-wb-scale-v1.json";
#endif
}

}  // namespace

int main() {
    using namespace rawlab::display_v5_wb;

    std::ifstream in(fixturePath());
    expect(in.is_open(), "open fixture: " + fixturePath());
    if (!in.is_open()) return 1;

    const auto doc = nlohmann::json::parse(in);
    const auto& scale = doc.at("scale");
    expect(kZeroKelvin == scale.at("zero_kelvin").get<double>(), "zero_kelvin matches fixture");
    expect(kMiredPerUnit == scale.at("mired_per_unit").get<double>(), "mired_per_unit matches fixture");
    expect(kSliderMin == scale.at("min_slider").get<double>(), "min_slider matches fixture");
    expect(kSliderMax == scale.at("max_slider").get<double>(), "max_slider matches fixture");

    for (const auto& item : doc.at("roundtrip_cases")) {
        const int u = item.at("slider").get<int>();
        const double expK = item.at("kelvin").get<double>();
        const bool exact = item.at("exact").get<bool>();
        const double k = kelvinFromSlider(static_cast<double>(u));
        const double uBack = sliderFromKelvin(k);
        if (exact) {
            expect(k == expK, "exact kelvin for u=" + std::to_string(u));
            expect(uBack == 0.0, "exact slider 0 for zero_kelvin");
        } else {
            expect(std::abs(k - expK) < 1e-6, "kelvin matches fixture for u=" + std::to_string(u));
            expect(std::lround(uBack) == u, "roundtrip slider for u=" + std::to_string(u));
        }
    }

    for (const auto& item : doc.at("out_of_range_cases")) {
        const double k = item.at("kelvin").get<double>();
        const double expU = item.at("expected_slider").get<double>();
        expect(sliderFromKelvin(k) == expU, "out-of-range clamp for K=" + std::to_string(k));
    }

    // All 201 integers through float storage (wbTempKelvin is float in RawLabLinux) + exact 6500 for 0.
    expect(static_cast<float>(kelvinFromSlider(0.0)) == 6500.0f, "u=0 stores exact 6500.0f");
    expect(sliderFromKelvin(6500.0f) == 0.0, "6500.0f reads back 0.0");
    for (int u = -100; u <= 100; ++u) {
        const float stored = static_cast<float>(kelvinFromSlider(static_cast<double>(u)));
        const double readBack = sliderFromKelvin(static_cast<double>(stored));
        expect(std::lround(readBack) == u, "float32 roundtrip u=" + std::to_string(u));
        const std::string expected = (u > 0 ? "+" : "") + std::to_string(u);
        expect(formattedSlider(readBack) == expected, "formattedSlider u=" + std::to_string(u));
    }

    // Gating
    expect(usesRelativeSlider(false, false, 5), "raster SDR v5 uses relative slider");
    expect(!usesRelativeSlider(false, false, 4), "raster SDR v4 stays Kelvin");
    expect(!usesRelativeSlider(true, false, 5), "RAW v5 stays Kelvin");
    expect(!usesRelativeSlider(false, true, 5), "HDR v5 stays unchanged");

    // Out-of-range tint clamp without mutating source variable
    const float oldTint = 130.0f;
    expect(clampedTint(oldTint) == 100.0, "old tint 130 clamps to 100 for display");
    expect(oldTint == 130.0f, "old tint storage preserved");

    if (gFailures > 0) {
        std::cerr << gFailures << " failure(s)\n";
        return 1;
    }
    std::cout << "PASS: Linux DisplayV5RelativeWhiteBalance tests\n";
    return 0;
}
