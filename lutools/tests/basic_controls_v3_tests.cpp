#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/effects/photo_atmosphere.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>

using namespace sony2fuji;

static void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

static void identityAndHeadroom() {
    ImageData image(4, 1);
    image.pixels = {RGB(-.1f, .2f, 4), RGB(0, 0, 0), RGB(.18f, .18f, .18f), RGB(8, 4, 2)};
    const auto original = image;
    applyBasicToneV3(image, {});
    require(std::memcmp(image.pixels.data(), original.pixels.data(), image.pixels.size() * sizeof(RGB)) == 0,
        "zero controls preserve every input bit, including headroom and negative values");
    applyBasicToneV3(image, {-1, 0});
    require(image.pixels[0].r < 0, "negative channels are not clipped before the look");
    require(image.pixels[1].r == 0, "true black remains black");
    require(image.pixels[3].r > image.pixels[3].g && image.pixels[3].g > image.pixels[3].b,
        "super-white differences remain available after highlight compression");
    require(std::abs(image.pixels[3].r / image.pixels[3].g - 2) < 1e-6f,
        "highlight gain preserves scene RGB ratios");
    require(image.pixels[3].r < original.pixels[3].r, "negative highlights reduce bright scene values");
}

static void tonalOrderAndDetail() {
    ImageData ramp(2048, 1);
    for (int i = 0; i < ramp.width; ++i) {
        const float value = .1845f * std::exp2(-12.f + 18.f * i / (ramp.width - 1));
        ramp.pixels[i] = RGB(value, value, value);
    }
    for (float h : {-1.f, -.5f, 0.f, .5f, 1.f}) {
        for (float s : {-1.f, -.5f, 0.f, .5f, 1.f}) {
            auto image = ramp;
            applyBasicToneV3(image, {h, s});
            float previous = 0;
            for (const auto& pixel : image.pixels) {
                require(std::isfinite(pixel.r) && pixel.r >= previous, "gray ramp remains ordered across tone combinations");
                require(pixel.r == pixel.g && pixel.g == pixel.b, "gray remains neutral");
                previous = pixel.r;
            }
        }
    }
    ImageData texture(128, 128);
    for (size_t i = 0; i < texture.pixels.size(); ++i) {
        const float value = i % 2 ? 2.02f : 1.98f;
        texture.pixels[i] = RGB(value, value, value);
    }
    applyBasicToneV3(texture, {-1, 0});
    const float low = texture.at(62, 64).r, high = texture.at(63, 64).r;
    require((high - low) / (high + low) > .009f,
        "highlight compression retains fine relative contrast instead of flattening the bright region");
}

static void contrastResponse() {
    for (const auto& anchor : {std::pair<float, float>{.075f, .165f}, {.15f, .25f}, {.3f, .37f},
                               {.5f, .5f}, {.7f, .625f}, {.85f, .76f}, {.925f, .85f}}) {
        require(std::abs(basicContrastV3(anchor.first, -1) - anchor.second) < .04f,
            "minimum contrast retains the measured tonal separation");
    }
    for (float amount : {-1.f, -.5f, 0.f, .5f, 1.f}) {
        float previous = -1;
        for (int i = 0; i <= 10000; ++i) {
            const float x = i / 10000.f, y = basicContrastV3(x, amount);
            require(std::isfinite(y) && y >= previous && y >= 0 && y <= 1,
                "soft contrast is monotone and bounded");
            previous = y;
        }
        require(basicContrastV3(0, amount) == 0 && basicContrastV3(1, amount) == 1 &&
            basicContrastV3(.5f, amount) == .5f, "contrast keeps endpoints and midpoint");
    }
    require(basicContrastV3(-.2f, 1) == -.2f && basicContrastV3(1.2f, -1) == 1.2f,
        "extended working channels are not clipped by contrast");
}

static void contrastV5ResponseAndLightroomParity() {
    // 1. Mathematical invariants: monotonicity, endpoints, fixed pivot p = 0.54, a = 0 identity, LUT parity.
    for (float amount : {-1.f, -.5f, 0.f, .5f, 1.f}) {
        const BasicContrastV5Lut lut(amount);
        float previous = -1.f;
        for (int i = 0; i <= 10000; ++i) {
            const float x = i / 10000.f;
            const float y = basicContrastV5(x, amount);
            const float yLut = lut.apply(x);
            require(std::isfinite(y) && y >= previous && y >= 0.f && y <= 1.f,
                "v5 contrast is monotone and bounded");
            require(std::abs(y - yLut) < 1e-5f, "v5 contrast LUT matches scalar formula");
            if (amount == 0.f) {
                require(y == x && yLut == x, "v5 contrast a = 0 is exact identity");
            }
            previous = y;
        }
        require(basicContrastV5(0.f, amount) == 0.f && basicContrastV5(1.f, amount) == 1.f,
            "v5 contrast preserves endpoints 0 and 1");
        require(std::abs(basicContrastV5(0.54f, amount) - 0.54f) < 1e-6f &&
                std::abs(lut.apply(0.54f) - 0.54f) < 1e-5f,
            "v5 contrast keeps pivot p = 0.54 fixed");
    }
    require(basicContrastV5(-.2f, 1.f) == -.2f && basicContrastV5(1.2f, -1.f) == 1.2f,
        "v5 contrast preserves out-of-range extended channels");
    const BasicContrastV5Lut lutPos(1.f), lutNeg(-1.f);
    require(lutPos.apply(-.2f) == -.2f && lutNeg.apply(1.2f) == 1.2f,
        "v5 contrast LUT preserves out-of-range extended channels");

    // 2. Measured Lightroom Classic 15.5.1 TIFF reference values on synthetic test charts
    // (02_stepped_blocks and 03_local_context; inputs in [1, 254] from zero-position outputs).
    // Columns: {baseline_255, lr_minus100, lr_minus50, lr_plus50, lr_plus100}.
    struct LrSample { float base; float lr[4]; };
    static constexpr LrSample kChart02[] = {
        {3.973f,   {13.428f,  7.463f,  1.665f,  0.342f}},
        {10.105f,  {25.280f, 16.965f,  4.447f,  1.070f}},
        {17.953f,  {36.428f, 26.467f,  9.187f,  2.556f}},
        {28.000f,  {49.556f, 38.175f, 17.280f,  6.233f}},
        {41.996f,  {65.973f, 53.696f, 29.350f, 15.864f}},
        {57.992f,  {82.346f, 70.319f, 44.268f, 29.817f}},
        {75.996f,  {98.203f, 87.670f, 62.539f, 48.559f}},
        {96.001f,  {113.193f, 105.395f, 84.744f, 73.210f}},
        {119.006f, {127.679f, 123.937f, 112.826f, 106.581f}},
        {136.008f, {136.854f, 136.503f, 135.368f, 134.728f}},
        {154.006f, {146.476f, 149.727f, 159.309f, 164.580f}},
        {172.008f, {157.826f, 164.254f, 181.158f, 190.217f}},
        {190.007f, {171.412f, 180.275f, 200.925f, 211.726f}},
        {206.009f, {185.947f, 195.967f, 216.764f, 227.415f}},
        {220.009f, {201.152f, 210.981f, 229.279f, 238.474f}},
        {232.009f, {216.591f, 224.942f, 239.000f, 245.953f}},
        {242.009f, {231.627f, 237.439f, 246.388f, 250.748f}},
        {250.011f, {245.430f, 248.068f, 251.824f, 253.636f}},
    };
    static constexpr LrSample kChart03[] = {
        {47.973f,  {71.899f,  59.949f,  34.911f,  21.447f}},
        {128.004f, {129.018f, 128.596f, 127.235f, 126.468f}},
        {208.009f, {186.741f, 197.519f, 219.104f, 230.139f}},
    };
    static constexpr float kLevels[4] = {-1.0f, -0.5f, 0.5f, 1.0f};
    static constexpr double kMaxMae[4] = {3.5, 2.0, 2.0, 3.5};
    static constexpr double kMaxErr[4] = {8.0, 5.0, 5.0, 8.0};

    auto evalTable = [&](const LrSample* rows, size_t count, int levelIdx, bool useV5, bool useLut,
                         double& outMae, double& outMax) {
        const float a = kLevels[levelIdx];
        const BasicContrastV5Lut lut(a);
        double sum = 0.0;
        double worst = 0.0;
        for (size_t i = 0; i < count; ++i) {
            const float x = rows[i].base / 255.0f;
            const float y = useV5 ? (useLut ? lut.apply(x) : basicContrastV5(x, a)) : basicContrastV3(x, a);
            const double err = std::abs(static_cast<double>(y) * 255.0 - static_cast<double>(rows[i].lr[levelIdx]));
            sum += err;
            worst = std::max(worst, err);
        }
        outMae = sum / static_cast<double>(count);
        outMax = worst;
    };

    bool v3FailedAnyThreshold = false;
    for (int li = 0; li < 4; ++li) {
        for (const auto& chart : {std::pair{kChart02, sizeof(kChart02) / sizeof(kChart02[0])},
                                  std::pair{kChart03, sizeof(kChart03) / sizeof(kChart03[0])}}) {
            double maeV5 = 0.0, maxV5 = 0.0, maeLut = 0.0, maxLut = 0.0, maeV3 = 0.0, maxV3 = 0.0;
            evalTable(chart.first, chart.second, li, true, false, maeV5, maxV5);
            evalTable(chart.first, chart.second, li, true, true, maeLut, maxLut);
            evalTable(chart.first, chart.second, li, false, false, maeV3, maxV3);
            require(maeV5 <= kMaxMae[li] && maxV5 <= kMaxErr[li],
                "v5 contrast scalar must meet Lightroom parity thresholds on synthetic charts");
            require(maeLut <= kMaxMae[li] && maxLut <= kMaxErr[li],
                "v5 contrast LUT must meet Lightroom parity thresholds on synthetic charts");
            if (maeV3 > kMaxMae[li] || maxV3 > kMaxErr[li]) {
                v3FailedAnyThreshold = true;
            }
        }
    }
    require(v3FailedAnyThreshold,
        "legacy v3 contrast must fail Lightroom parity thresholds so regressions are caught");
}

static void endpointsAndVibrance() {
    const RGB extended(-.1f, .4f, 1.2f);
    const auto identity = basicBlackWhiteV3(extended, {});
    require(std::memcmp(&extended, &identity, sizeof(RGB)) == 0, "zero endpoints preserve extended channels");
    for (float black : {-1.f, -.5f, 0.f, .5f, 1.f}) {
        for (float white : {-1.f, -.5f, 0.f, .5f, 1.f}) {
            float previous = -10;
            for (int i = 0; i <= 1000; ++i) {
                const float x = i / 1000.f;
                const auto p = basicBlackWhiteV3(RGB(x, x, x), {black, white, 0});
                require(std::isfinite(p.r) && p.r >= previous && p.r == p.g && p.g == p.b,
                    "combined black and white endpoints preserve gray order");
                previous = p.r;
            }
        }
    }
    require(std::abs(basicBlackWhiteV3(RGB(.3f,.3f,.3f), {-1,0,0}).r - .1f) < .035f,
        "negative black point reaches lower midtones seen in both RAW references");
    require(std::abs(basicBlackWhiteV3(RGB(.3f,.3f,.3f), {1,0,0}).r - .405f) < .025f,
        "positive black point lifts lower midtones without a large constant floor");
    require(basicBlackWhiteV3(RGB(0,0,0), {1,0,0}).r < .02f,
        "black lift does not turn zero into the old 20 percent floor");
    const RGB colorful(.2f,.5f,.85f);
    const auto reduced = basicVibranceV3(colorful, -1);
    require(reduced.b - reduced.r > .05f && reduced.b - reduced.r < colorful.b - colorful.r,
        "minimum vibrance reduces color while retaining saturated differences");
    const RGB muted(.42f,.48f,.55f);
    const auto raised = basicVibranceV3(muted, 1);
    require(raised.b - raised.r > 1.5f * (muted.b - muted.r), "vibrance meaningfully expands muted colors");
    for (float amount : {-1.f, -.5f, .5f, 1.f}) {
        const RGB gray(.4f,.4f,.4f);
        const auto out = basicVibranceV3(gray, amount);
        require(std::memcmp(&gray, &out, sizeof(RGB)) == 0, "vibrance does not color gray");
    }
}

static void atmosphereSafety() {
    ImageData original(1024, 32);
    for (int y = 0; y < original.height; ++y) for (int x = 0; x < original.width; ++x) {
        const float value = x / 1023.f;
        original.at(x, y) = RGB(value, value, value);
    }
    DehazeAnalysis cache;
    for (float amount : {-1.f, -.01f, 0.f, .01f, 1.f}) for (int control = 0; control < 2; ++control) {
        auto image = original;
        if (control == 0) applyClarity(image, amount, 0, 0, ProcessingVersion::BasicV3);
        else applyDehaze(image, amount, &cache, 0, 0, ProcessingVersion::BasicV3);
        float previous = -1;
        for (int x = 0; x < image.width; ++x) {
            const auto p = image.at(x, 16);
            require(std::isfinite(p.r) && p.r >= 0 && p.r <= 1 && p.r == p.g && p.g == p.b,
                "v3 atmosphere remains finite, bounded and neutral on a gray ramp");
            require(p.r >= previous - 1e-6f, "v3 atmosphere cannot reverse a smooth gray ramp");
            previous = p.r;
        }
        if (amount == 0) require(std::memcmp(image.pixels.data(), original.pixels.data(),
            image.pixels.size() * sizeof(RGB)) == 0, "v3 atmosphere zero is byte identity");
    }
    require(cache.builds == 1, "v3 dehaze strengths reuse source analysis");
    auto switched = original, fresh = original;
    applyDehaze(switched, .5f, &cache, 0, 0, ProcessingVersion::C5V2);
    applyDehaze(fresh, .5f);
    require(cache.builds == 2 && std::memcmp(switched.pixels.data(), fresh.pixels.data(),
        fresh.pixels.size() * sizeof(RGB)) == 0, "version switches rebuild dehaze analysis and preserve v2 pixels");
}

int main() {
    try {
        identityAndHeadroom();
        tonalOrderAndDetail();
        contrastResponse();
        contrastV5ResponseAndLightroomParity();
        endpointsAndVibrance();
        atmosphereSafety();
        std::cout << "Basic controls v3 identity, scene headroom, tonal order, detail and contrast passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
