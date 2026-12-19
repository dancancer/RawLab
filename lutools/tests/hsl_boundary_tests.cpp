#include "domain/color/photo_color.h"
#include <algorithm>
#include <cmath>
#include <iostream>

using namespace sony2fuji;

int main() {
    HslOptions options;
    options.hue[4] = 12;
    options.saturation[0] = -20;
    options.lightness[5] = 10;
    float maximum = 0;
    // 色调/对比度可产生超出 [0,1] 的工作值；极小色相误差不能改变未调整颜色的基准。
    for (const auto range : {RGB(.975f, 1.015f, 0), RGB(-.015f, .025f, 0),
                            RGB(1.1f, 1.2f, 0), RGB(-.2f, -.1f, 0)}) {
        const float low = range.r, high = range.g;
        for (const RGB source : {RGB(high, low, low), RGB(high, high, low),
                 RGB(low, high, low), RGB(low, high, high), RGB(low, low, high), RGB(high, low, high)}) {
            const auto reference = applyHsl(source, options);
            for (int channel = 0; channel < 3; ++channel) for (float delta : {-1e-7f, 1e-7f}) {
                auto perturbed = source;
                if (channel == 0) perturbed.r += delta;
                if (channel == 1) perturbed.g += delta;
                if (channel == 2) perturbed.b += delta;
                const auto actual = applyHsl(perturbed, options);
                maximum = std::max({maximum, std::abs(actual.r - reference.r),
                    std::abs(actual.g - reference.g), std::abs(actual.b - reference.b)});
            }
        }
    }
    std::cout << "HSL hue-boundary maximum change=" << maximum << '\n';
    if (!std::isfinite(maximum) || maximum > 1e-5f) return 1;
    // Green is outside every active channel in this recipe; preserve its original working values.
    const RGB green(.975f, 1.015f, .975f);
    const auto result = applyHsl(green, options);
    if (result.r != green.r || result.g != green.g || result.b != green.b) return 1;
    options.lightness[3] = 10;
    const auto brightened = applyHsl(green, options);
    if (brightened.r <= green.r || std::abs(brightened.r - brightened.b) > 1e-6f ||
        std::abs(brightened.g - 1.015f) > 1e-5f) return 1;
    const RGB vividSuperGreen(.70f, 1.05f, .70f);
    const auto vividBrightened = applyHsl(vividSuperGreen, options);
    if (vividBrightened.r <= vividSuperGreen.r + .01f ||
        std::abs(vividBrightened.r - vividBrightened.b) > 1e-6f ||
        std::abs(vividBrightened.g - 1.05f) > 1e-5f) return 1;

    // Saturated in-gamut pixels must never leak outside [0, 1] via float32 rounding (which would
    // flip downstream inGamut() checks in clarity/dehaze and cause multi-DN cross-GPU divergence).
    HslOptions boost;
    boost.hue = {15, 0, -10, 0, 12, 0, -8, 0};
    boost.saturation = {0, 15, 0, -20, 0, 10, 0, 0};
    boost.lightness = {0, 0, 5, 0, -5, 0, 0, 0};
    for (int k = 0; k < 1000; ++k) {
        const float b = 0.05f + k * 0.0009f;
        const RGB darkBlue(b * 0.15f, 0.0005f, b);
        const RGB outDark = applyHsl(darkBlue, boost);
        if (outDark.r < 0.0f || outDark.g < 0.0f || outDark.b < 0.0f ||
            outDark.r > 1.0f || outDark.g > 1.0f || outDark.b > 1.0f) {
            std::cerr << "FAIL in-gamut darkBlue leaked outside [0,1]: ("
                      << outDark.r << ", " << outDark.g << ", " << outDark.b << ")\n";
            return 1;
        }
        const float hi = 0.55f + k * 0.00044f;
        const RGB brightOrange(0.9995f, hi, hi * 0.5f);
        const RGB outBright = applyHsl(brightOrange, boost);
        if (outBright.r < 0.0f || outBright.g < 0.0f || outBright.b < 0.0f ||
            outBright.r > 1.0f || outBright.g > 1.0f || outBright.b > 1.0f) {
            std::cerr << "FAIL in-gamut brightOrange leaked outside [0,1]: ("
                      << outBright.r << ", " << outBright.g << ", " << outBright.b << ")\n";
            return 1;
        }
    }
    return 0;
}
