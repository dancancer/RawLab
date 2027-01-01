#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/effects/photo_atmosphere.h"
#include "backends/gpu/d3d11/d3d11_photo_shader.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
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

static void contrastV5ColorAndLightroomPatches() {
    auto srgbToLab = [](RGB rgb) {
        auto toLin = [](float v) {
            v = std::clamp(v, 0.f, 1.f);
            return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
        };
        auto labF = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
        const double r = toLin(rgb.r), g = toLin(rgb.g), b = toLin(rgb.b);
        const double fx = labF((0.4124564 * r + 0.3575761 * g + 0.1804375 * b) / 0.95047);
        const double fy = labF(0.2126729 * r + 0.7151522 * g + 0.0721750 * b);
        const double fz = labF((0.0193339 * r + 0.1191920 * g + 0.9503041 * b) / 1.08883);
        return std::array<double, 3>{116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
    };
    auto labDeltaE = [&](RGB a, RGB b) {
        const auto la = srgbToLab(a), lb = srgbToLab(b);
        const double dL = la[0] - lb[0], da = la[1] - lb[1], db = la[2] - lb[2];
        return std::sqrt(dL * dL + da * da + db * db);
    };

    // 1. Gray-axis neutrality, endpoints, monotonicity, LUT-vs-direct parity <= 1e-4, and extended values.
    for (float amount : {-1.f, -.5f, 0.f, .5f, 1.f}) {
        const BasicContrastV5Lut lut(amount);
        float prevGray = -1.f;
        for (int i = 0; i <= 256; ++i) {
            const float x = i / 256.f;
            const RGB g(x, x, x);
            const RGB outDir = basicContrastV5Color(g, amount);
            const RGB outLut = lut.applyColor(g);
            const float scalar = basicContrastV5(x, amount);
            require(std::max({std::abs(outDir.r - outDir.g), std::abs(outDir.g - outDir.b), std::abs(outDir.r - scalar)}) <= 1e-5f,
                "v5 color contrast keeps gray axis neutral and equal to scalar curve");
            require(std::max({std::abs(outLut.r - outLut.g), std::abs(outLut.g - outLut.b), std::abs(outLut.r - outDir.r)}) <= 1e-5f,
                "v5 color contrast LUT matches direct gray axis");
            require(outDir.r >= prevGray, "v5 color contrast stays monotone on gray");
            prevGray = outDir.r;
        }
        for (int r = 0; r <= 8; ++r) for (int g = 0; g <= 8; ++g) for (int b = 0; b <= 8; ++b) {
            const RGB px(r / 8.f, g / 8.f, b / 8.f);
            const RGB outDir = basicContrastV5Color(px, amount);
            const RGB outLut = lut.applyColor(px);
            require(std::max({std::abs(outDir.r - outLut.r), std::abs(outDir.g - outLut.g), std::abs(outDir.b - outLut.b)}) <= 1e-4f,
                "v5 color contrast LUT stays within 1e-4 of direct math");
            if (amount == 0.f) {
                require(outDir.r == px.r && outDir.g == px.g && outDir.b == px.b &&
                        outLut.r == px.r && outLut.g == px.g && outLut.b == px.b,
                    "v5 color contrast a = 0 is exact identity");
            }
        }
    }
    const RGB extGrayLo(-0.2f, -0.2f, -0.2f), extGrayHi(1.2f, 1.2f, 1.2f);
    require(basicContrastV5Color(extGrayLo, 1.f).r == -0.2f && basicContrastV5Color(extGrayHi, -1.f).r == 1.2f,
        "v5 color contrast leaves out-of-range gray unchanged");
    // Wide-gamut contrast can intentionally produce slightly out-of-range sRGB on vivid colors without clipping here.
    const RGB vividOut = basicContrastV5Color(RGB(0.95f, 0.095f, 0.095f), 1.f);
    require(vividOut.r > 1.f || vividOut.g < 0.f || vividOut.b < 0.f,
        "v5 wide-gamut contrast leaves vivid out-of-sRGB values unclipped for downstream stages");

    // 2. Measured Lightroom Classic TIFF reference on synthetic chart 04_color_patches (48 color patches,
    // center-third means from tif__baseline__zero and tif__contrast__{m100,m050,p050,p100}__04_color_patches.tif).
    struct ColorPatchSample { float base[3]; float lr[4][3]; };
    static constexpr ColorPatchSample kPatches[48] = {
        {{0.7000f,0.5601f,0.5600f}, {{0.6214f,0.5337f,0.5334f}, {0.6574f,0.5449f,0.5447f}, {0.7496f,0.5790f,0.5792f}, {0.7986f,0.5978f,0.5984f}}},
        {{0.7000f,0.6417f,0.5600f}, {{0.6227f,0.5849f,0.5330f}, {0.6583f,0.6106f,0.5444f}, {0.7482f,0.6785f,0.5796f}, {0.7962f,0.7152f,0.5992f}}},
        {{0.7000f,0.7000f,0.5600f}, {{0.6259f,0.6254f,0.5322f}, {0.6605f,0.6603f,0.5439f}, {0.7452f,0.7457f,0.5806f}, {0.7901f,0.7911f,0.6009f}}},
        {{0.5600f,0.7000f,0.5600f}, {{0.5329f,0.6247f,0.5319f}, {0.5442f,0.6598f,0.5436f}, {0.5800f,0.7463f,0.5809f}, {0.5997f,0.7924f,0.6016f}}},
        {{0.5600f,0.7000f,0.7000f}, {{0.5281f,0.6260f,0.6259f}, {0.5408f,0.6607f,0.6606f}, {0.5852f,0.7451f,0.7451f}, {0.6102f,0.7899f,0.7900f}}},
        {{0.5600f,0.6067f,0.7000f}, {{0.5308f,0.5617f,0.6254f}, {0.5428f,0.5816f,0.6602f}, {0.5821f,0.6372f,0.7456f}, {0.6041f,0.6675f,0.7911f}}},
        {{0.5600f,0.5600f,0.7000f}, {{0.5337f,0.5328f,0.6248f}, {0.5448f,0.5444f,0.6598f}, {0.5790f,0.5799f,0.7463f}, {0.5978f,0.5996f,0.7922f}}},
        {{0.7000f,0.5601f,0.7000f}, {{0.6252f,0.5323f,0.6244f}, {0.6600f,0.5439f,0.6596f}, {0.7459f,0.5806f,0.7466f}, {0.7915f,0.6010f,0.7929f}}},
        {{0.7000f,0.3500f,0.3500f}, {{0.6226f,0.4210f,0.4170f}, {0.6579f,0.3905f,0.3873f}, {0.7477f,0.2954f,0.3043f}, {0.7917f,0.2296f,0.2575f}}},
        {{0.7000f,0.5542f,0.3500f}, {{0.6178f,0.5321f,0.4217f}, {0.6547f,0.5418f,0.3910f}, {0.7533f,0.5691f,0.2955f}, {0.8049f,0.5837f,0.2326f}}},
        {{0.7000f,0.7000f,0.3500f}, {{0.6267f,0.6232f,0.4252f}, {0.6611f,0.6587f,0.3938f}, {0.7438f,0.7480f,0.2874f}, {0.7863f,0.7957f,0.2051f}}},
        {{0.3500f,0.7000f,0.3500f}, {{0.4357f,0.6208f,0.4250f}, {0.4024f,0.6570f,0.3937f}, {0.2605f,0.7503f,0.2882f}, {0.0682f,0.8000f,0.2088f}}},
        {{0.3499f,0.7000f,0.7000f}, {{0.4177f,0.6256f,0.6249f}, {0.3872f,0.6603f,0.6599f}, {0.2986f,0.7456f,0.7461f}, {0.2245f,0.7908f,0.7920f}}},
        {{0.3500f,0.4667f,0.7000f}, {{0.4274f,0.4850f,0.6232f}, {0.3957f,0.4773f,0.6587f}, {0.2813f,0.4531f,0.7477f}, {0.1813f,0.4395f,0.7948f}}},
        {{0.3499f,0.3500f,0.7000f}, {{0.4286f,0.4174f,0.6228f}, {0.3965f,0.3876f,0.6584f}, {0.2786f,0.3039f,0.7480f}, {0.1700f,0.2563f,0.7951f}}},
        {{0.6999f,0.3501f,0.7000f}, {{0.6259f,0.4247f,0.6206f}, {0.6605f,0.3934f,0.6568f}, {0.7439f,0.2893f,0.7504f}, {0.7852f,0.2125f,0.8000f}}},
        {{0.7000f,0.1051f,0.1049f}, {{0.6611f,0.2564f,0.2253f}, {0.6813f,0.1920f,0.1671f}, {0.7187f,0.0000f,0.0199f}, {0.7351f,0.0000f,0.0000f}}},
        {{0.7000f,0.4521f,0.1050f}, {{0.6365f,0.4650f,0.2650f}, {0.6665f,0.4579f,0.1972f}, {0.7380f,0.4466f,0.0000f}, {0.7745f,0.4403f,0.0000f}}},
        {{0.7000f,0.7000f,0.1048f}, {{0.6300f,0.6231f,0.3103f}, {0.6631f,0.6586f,0.2357f}, {0.7410f,0.7481f,0.0000f}, {0.7802f,0.7960f,0.0000f}}},
        {{0.1050f,0.7000f,0.1049f}, {{0.3460f,0.6215f,0.3094f}, {0.2693f,0.6573f,0.2346f}, {0.0000f,0.7499f,0.0000f}, {0.0000f,0.7990f,0.0000f}}},
        {{0.1048f,0.7000f,0.7000f}, {{0.3495f,0.6253f,0.6241f}, {0.2722f,0.6601f,0.6593f}, {0.0000f,0.7458f,0.7470f}, {0.0000f,0.7909f,0.7937f}}},
        {{0.1048f,0.3034f,0.7000f}, {{0.3286f,0.3839f,0.6243f}, {0.2525f,0.3470f,0.6593f}, {0.0000f,0.2516f,0.7467f}, {0.0000f,0.1985f,0.7922f}}},
        {{0.1047f,0.1050f,0.7000f}, {{0.3037f,0.2423f,0.6280f}, {0.2318f,0.1789f,0.6613f}, {0.0000f,0.0000f,0.7448f}, {0.0000f,0.0000f,0.7887f}}},
        {{0.7000f,0.1053f,0.7000f}, {{0.6339f,0.3055f,0.6229f}, {0.6654f,0.2314f,0.6583f}, {0.7371f,0.0000f,0.7485f}, {0.7706f,0.0000f,0.7961f}}},
        {{0.2999f,0.1350f,0.1350f}, {{0.3938f,0.2291f,0.2269f}, {0.3501f,0.1808f,0.1796f}, {0.2419f,0.0860f,0.0877f}, {0.1820f,0.0335f,0.0388f}}},
        {{0.3000f,0.2312f,0.1349f}, {{0.3876f,0.3200f,0.2303f}, {0.3469f,0.2769f,0.1814f}, {0.2454f,0.1802f,0.0852f}, {0.1895f,0.1280f,0.0323f}}},
        {{0.3000f,0.3000f,0.1349f}, {{0.3814f,0.3794f,0.2362f}, {0.3435f,0.3425f,0.1848f}, {0.2492f,0.2506f,0.0798f}, {0.1971f,0.2004f,0.0178f}}},
        {{0.1350f,0.3000f,0.1349f}, {{0.2423f,0.3815f,0.2359f}, {0.1885f,0.3437f,0.1845f}, {0.0729f,0.2491f,0.0806f}, {0.0000f,0.1973f,0.0204f}}},
        {{0.1349f,0.3000f,0.3000f}, {{0.2547f,0.3791f,0.3786f}, {0.1963f,0.3423f,0.3420f}, {0.0568f,0.2507f,0.2510f}, {0.0000f,0.2005f,0.2014f}}},
        {{0.1348f,0.1899f,0.3000f}, {{0.2412f,0.2830f,0.3804f}, {0.1877f,0.2366f,0.3430f}, {0.0749f,0.1389f,0.2498f}, {0.0059f,0.0866f,0.1987f}}},
        {{0.1348f,0.1350f,0.3000f}, {{0.2350f,0.2286f,0.3824f}, {0.1842f,0.1805f,0.3441f}, {0.0800f,0.0867f,0.2487f}, {0.0163f,0.0366f,0.1962f}}},
        {{0.2999f,0.1349f,0.3000f}, {{0.3850f,0.2347f,0.3822f}, {0.3455f,0.1839f,0.3440f}, {0.2468f,0.0816f,0.2487f}, {0.1918f,0.0228f,0.1964f}}},
        {{0.9200f,0.5061f,0.5060f}, {{0.7947f,0.5035f,0.5006f}, {0.8567f,0.5041f,0.5023f}, {0.9880f,0.5092f,0.5116f}, {1.0000f,0.5116f,0.5171f}}},
        {{0.9200f,0.7475f,0.5060f}, {{0.8094f,0.6763f,0.4955f}, {0.8659f,0.7117f,0.4986f}, {0.9765f,0.7863f,0.5171f}, {1.0000f,0.8249f,0.5281f}}},
        {{0.9200f,0.9200f,0.5060f}, {{0.8511f,0.8507f,0.4773f}, {0.8883f,0.8884f,0.4873f}, {0.9514f,0.9512f,0.5317f}, {0.9828f,0.9822f,0.5573f}}},
        {{0.5060f,0.9200f,0.5060f}, {{0.4796f,0.8380f,0.4769f}, {0.4871f,0.8819f,0.4867f}, {0.5337f,0.9579f,0.5328f}, {0.5612f,0.9957f,0.5596f}}},
        {{0.5060f,0.9200f,0.9200f}, {{0.3669f,0.8566f,0.8573f}, {0.4275f,0.8914f,0.8918f}, {0.5923f,0.9479f,0.9474f}, {0.6716f,0.9756f,0.9748f}}},
        {{0.5059f,0.6441f,0.9200f}, {{0.4568f,0.5878f,0.8472f}, {0.4744f,0.6133f,0.8867f}, {0.5476f,0.6806f,0.9528f}, {0.5886f,0.7170f,0.9855f}}},
        {{0.5060f,0.5061f,0.9200f}, {{0.4981f,0.4932f,0.8385f}, {0.4998f,0.4977f,0.8819f}, {0.5157f,0.5178f,0.9583f}, {0.5254f,0.5295f,0.9964f}}},
        {{0.9200f,0.5061f,0.9200f}, {{0.8363f,0.4820f,0.8348f}, {0.8806f,0.4900f,0.8802f}, {0.9598f,0.5290f,0.9599f}, {0.9995f,0.5517f,0.9996f}}},
        {{0.9500f,0.0952f,0.0949f}, {{0.8174f,0.2954f,0.2449f}, {0.8818f,0.2227f,0.1781f}, {1.0000f,0.0000f,0.0000f}, {1.0000f,0.0000f,0.0000f}}},
        {{0.9500f,0.5938f,0.0950f}, {{0.8090f,0.5675f,0.2957f}, {0.8778f,0.5808f,0.2205f}, {1.0000f,0.6070f,0.0000f}, {1.0000f,0.6193f,0.0000f}}},
        {{0.9500f,0.9500f,0.0948f}, {{0.8908f,0.8849f,0.2961f}, {0.9236f,0.9203f,0.2247f}, {0.9751f,0.9796f,0.0000f}, {0.9996f,1.0000f,0.0000f}}},
        {{0.0951f,0.9500f,0.0949f}, {{0.3563f,0.8556f,0.3045f}, {0.2741f,0.9050f,0.2307f}, {0.0000f,0.9962f,0.0000f}, {0.0000f,1.0000f,0.0000f}}},
        {{0.0947f,0.9500f,0.9500f}, {{0.0000f,0.8976f,0.8987f}, {0.0000f,0.9269f,0.9276f}, {0.3244f,0.9720f,0.9712f}, {0.4499f,0.9938f,0.9923f}}},
        {{0.0946f,0.3801f,0.9500f}, {{0.3147f,0.4287f,0.8733f}, {0.2396f,0.4070f,0.9145f}, {0.0000f,0.3471f,0.9854f}, {0.0000f,0.3136f,1.0000f}}},
        {{0.0946f,0.0953f,0.9500f}, {{0.3490f,0.2526f,0.8601f}, {0.2644f,0.1844f,0.9077f}, {0.0000f,0.0000f,0.9927f}, {0.0000f,0.0000f,1.0000f}}},
        {{0.9500f,0.0956f,0.9500f}, {{0.8654f,0.3086f,0.8547f}, {0.9107f,0.2338f,0.9046f}, {0.9881f,0.0000f,0.9966f}, {1.0000f,0.0000f,1.0000f}}},
    };
    static constexpr float kLevels[4] = {-1.0f, -0.5f, 0.5f, 1.0f};
    static constexpr double kMaxDeltaE[4] = {3.8, 2.2, 2.2, 3.8};

    for (int li = 0; li < 4; ++li) {
        const float a = kLevels[li];
        const BasicContrastV5Lut lut(a);
        double sumV5 = 0.0, sumLut = 0.0, sumV4 = 0.0;
        for (const auto& p : kPatches) {
            const RGB in(p.base[0], p.base[1], p.base[2]);
            const RGB ref(p.lr[li][0], p.lr[li][1], p.lr[li][2]);
            sumV5 += labDeltaE(basicContrastV5Color(in, a), ref);
            sumLut += labDeltaE(lut.applyColor(in), ref);
            sumV4 += labDeltaE(RGB(basicContrastV3(in.r, a), basicContrastV3(in.g, a), basicContrastV3(in.b, a)), ref);
        }
        const double meanV5 = sumV5 / 48.0, meanLut = sumLut / 48.0, meanV4 = sumV4 / 48.0;
        require(meanV5 <= kMaxDeltaE[li] && meanLut <= kMaxDeltaE[li],
            "v5 wide-gamut contrast must meet Lightroom Lab deltaE thresholds on 48 color patches");
        require(meanV5 < meanV4 && meanLut < meanV4,
            "v5 wide-gamut contrast must beat v4 Lab deltaE on 48 color patches at every level");
    }

    // 3. Multi-gamut invariance: converting an sRGB pixel into DisplayP3 / AdobeRGB / ProPhotoRGB
    // (working sRGB TRC), applying v5 contrast in that gamut, and converting back to sRGB must
    // match sRGB v5 contrast, and BasicContrastV5Lut must match exact direct math on every gamut
    // (including saturated DisplayP3 reds where DisplayP3->ProPhoto has a negative entry).
    const auto& srgbLut = simd::SrgbTransferLut::instance();
    for (float amount : {-1.f, -.5f, .5f, 1.f}) {
        const BasicContrastV5Lut lut(amount);
        for (TargetGamut tg : {TargetGamut::DisplayP3, TargetGamut::AdobeRGB, TargetGamut::ProPhotoRGB}) {
            const auto& toTgt = srgbToTargetMatrix(tg);
            const auto& toSrgb = targetToSrgbMatrix(tg);
            for (const auto& p : kPatches) {
                const RGB srgbIn(p.base[0], p.base[1], p.base[2]);
                const RGB refDir = basicContrastV5Color(srgbIn, amount, TargetGamut::sRGB);
                const RGB linS(decodeSrgbWorkingTrc(srgbIn.r), decodeSrgbWorkingTrc(srgbIn.g), decodeSrgbWorkingTrc(srgbIn.b));
                const RGB linT = applyGamutMat3(linS, toTgt);
                const RGB tgtIn(encodeSrgbWorkingTrc(linT.r), encodeSrgbWorkingTrc(linT.g), encodeSrgbWorkingTrc(linT.b));
                const RGB outDir = basicContrastV5Color(tgtIn, amount, tg);
                const RGB outLut = lut.applyColor(tgtIn, srgbLut, tg);
                require(std::max({std::abs(outDir.r - outLut.r), std::abs(outDir.g - outLut.g),
                                  std::abs(outDir.b - outLut.b)}) <= 1e-4f,
                    "v5 contrast LUT matches direct math across wide gamuts");
                const RGB outLinT(decodeSrgbWorkingTrc(outDir.r), decodeSrgbWorkingTrc(outDir.g), decodeSrgbWorkingTrc(outDir.b));
                const RGB backLinS = applyGamutMat3(outLinT, toSrgb);
                const RGB backS(encodeSrgbWorkingTrc(backLinS.r), encodeSrgbWorkingTrc(backLinS.g), encodeSrgbWorkingTrc(backLinS.b));
                require(std::max({std::abs(backS.r - refDir.r), std::abs(backS.g - refDir.g),
                                  std::abs(backS.b - refDir.b)}) <= 2e-4f,
                    "v5 contrast in wide gamut converts back to match sRGB v5 contrast");
            }
            const RGB satRed(1.0f, 0.0f, 0.0f);
            const RGB satDir = basicContrastV5Color(satRed, amount, tg);
            const RGB satLut = lut.applyColor(satRed, srgbLut, tg);
            require(std::isfinite(satDir.r) && std::isfinite(satDir.g) && std::isfinite(satDir.b) &&
                    std::max({std::abs(satDir.r - satLut.r), std::abs(satDir.g - satLut.g),
                              std::abs(satDir.b - satLut.b)}) <= 1e-4f,
                "v5 contrast LUT handles saturated primaries safely in every gamut");
        }
    }
    require(kD3DPhotoShader.find("tcBasicContrastV5Color(pixel,contrastV5.y,contrastV5.z,targetGamut)") != std::string::npos,
        "D3D11 photo shader must pass targetGamut into tcBasicContrastV5Color");
}

static void shadowsHighlightsV5ReferenceAndInvariants() {
    // 1. Independent reference table for unified BasicV5 gain across mS in {-4, 0.1, 1}
    // and mH in {-6, -3.39, 0}, plus colored ordinary-image pixels through ProPhoto shoulder
    // unroll/recompress, CPU error <= 1e-5.
    static constexpr float kBases[7] = {-10.0f, -6.0f, -3.0f, 0.0f, 1.5f, 3.5f, 6.4383f};
    struct RefRow { float mS; float mH; float s; float h; float g[7]; };
    static constexpr RefRow kGainRef[] = {
        {-4.00f, -6.00f, +1.0f, +0.0f, {4.2163657f, 2.5144163f, 1.1185208f, 1.0000000f, 1.0000000f, 1.0000000f, 1.0000000f}},
        {-4.00f, -6.00f, -1.0f, +0.0f, {0.2493078f, 0.4106301f, 0.8975176f, 1.0000000f, 1.0000000f, 1.0000000f, 1.0000000f}},
        {-4.00f, -6.00f, +0.0f, -1.0f, {1.0000000f, 1.0000000f, 0.9815918f, 0.6360201f, 0.4431200f, 0.2583572f, 0.1253855f}},
        {-4.00f, -6.00f, +0.0f, +1.0f, {1.0000000f, 1.0000000f, 1.0190163f, 1.5821876f, 2.2823734f, 3.9440344f, 8.2086817f}},
        {+0.10f, -3.39f, +1.0f, +0.0f, {4.2163657f, 4.2163657f, 2.8762146f, 1.2282673f, 1.0028709f, 1.0000000f, 1.0000000f}},
        {+0.10f, -3.39f, -1.0f, +0.0f, {0.2493078f, 0.2493078f, 0.3606547f, 0.8199813f, 0.9972365f, 1.0000000f, 1.0000000f}},
        {+0.10f, -3.39f, +0.0f, -1.0f, {1.0000000f, 1.0000000f, 1.0000000f, 0.8369923f, 0.6321471f, 0.3855354f, 0.1755758f}},
        {+0.10f, -3.39f, +0.0f, +1.0f, {1.0000000f, 1.0000000f, 1.0000000f, 1.1977096f, 1.5920163f, 2.6283499f, 5.8347984f}},
        {+0.10f, -3.39f, +0.5f, -0.5f, {2.0533791f, 2.0533791f, 1.6959406f, 1.0139282f, 0.7962172f, 0.6209150f, 0.4190177f}},
        {+1.00f, +0.00f, +1.0f, +0.0f, {4.2163657f, 4.2163657f, 3.4722802f, 1.4871375f, 1.0728146f, 1.0000000f, 1.0000000f}},
        {+1.00f, +0.00f, -1.0f, +0.0f, {0.2493078f, 0.2493078f, 0.3007010f, 0.6817519f, 0.9344025f, 1.0000000f, 1.0000000f}},
        {+1.00f, +0.00f, +0.0f, -1.0f, {1.0000000f, 1.0000000f, 1.0000000f, 0.9963207f, 0.8863725f, 0.6199908f, 0.2917774f}},
        {+1.00f, +0.00f, +0.0f, +1.0f, {1.0000000f, 1.0000000f, 1.0000000f, 1.0037443f, 1.1300850f, 1.6236689f, 3.4863912f}},
        {+1.00f, -6.00f, +0.5f, -0.5f, {2.0533791f, 2.0533791f, 1.8461749f, 0.9725478f, 0.6894821f, 0.5082885f, 0.3540982f}},
        {-4.00f, +0.00f, -0.5f, +0.5f, {0.4993073f, 0.6408043f, 0.9473741f, 1.0018704f, 1.0630545f, 1.2742327f, 1.8671881f}},
    };
    BasicToneV3Field flatField;
    flatField.width = 1;
    flatField.height = 1;
    flatField.slope = {0.0f};
    flatField.intercept = {0.0f};
    for (const auto& row : kGainRef) {
        const BasicToneV5AdaptiveStats st{true, row.mS, row.mH};
        const auto params = basicToneV5GainParams(ProcessingVersion::BasicV5, row.h, row.s, &st);
        for (int i = 0; i < 7; ++i) {
            const float g = basicToneV5GainFromBase(kBases[i], params);
            require(std::abs(g - row.g[i]) <= 1e-5f,
                "v5 unified adaptive gain must match independent reference table within 1e-5");
            flatField.intercept[0] = kBases[i];
            const auto prepRaw = BasicToneV3Prepared::make(
                1, 1, BasicToneV3{row.h, row.s}, &flatField, {}, ProcessingVersion::BasicV5, true, &st);
            const RGB in(0.1845f, 0.1845f, 0.1845f);
            const RGB out = prepRaw.applyPixel(in, 0, prepRaw.prepareRow(0));
            require(std::abs(out.r / in.r - row.g[i]) <= 1e-5f,
                "BasicToneV3Prepared RAW pixel gain must match reference table within 1e-5");
        }
    }
    // Ordinary-image colored pixel reference table (sky blue (79,127,191), orange, green, near-white,
    // pure white, and >1 values) with slope=1, intercept=0 (so base = log2(U(Y) / 0.1845)),
    // including 02e displayMix luminance-preserving blend for highlights < 0.
    struct ColorRefRow { RGB in; float s; float h; RGB out; };
    static const ColorRefRow kDisplayColorRef[] = {
        {RGB(0.0781874f, 0.2122308f, 0.5209956f), +0.0f, -1.0f, RGB(0.0533347f, 0.1668489f, 0.4348937f)}, // sky
        {RGB(0.0781874f, 0.2122308f, 0.5209956f), +1.0f, +0.0f, RGB(0.1121202f, 0.2606569f, 0.5914359f)}, // sky
        {RGB(0.0781874f, 0.2122308f, 0.5209956f), +0.5f, -0.5f, RGB(0.0768310f, 0.2098986f, 0.5167943f)}, // sky
        {RGB(0.8307699f, 0.2422811f, 0.0168074f), +0.0f, -1.0f, RGB(0.6449262f, 0.1636221f, 0.0083843f)}, // orange
        {RGB(0.8307699f, 0.2422811f, 0.0168074f), +0.0f, +1.0f, RGB(0.9824254f, 0.3510437f, 0.0368375f)}, // orange
        {RGB(0.0382044f, 0.4019778f, 0.0528606f), +0.0f, -1.0f, RGB(0.0171291f, 0.3018083f, 0.0339133f)}, // green
        {RGB(0.9130987f, 0.8713671f, 0.8307699f), +0.0f, -1.0f, RGB(0.7063860f, 0.6347050f, 0.5699338f)}, // nearWhite
        {RGB(1.0000000f, 1.0000000f, 1.0000000f), +0.0f, -1.0f, RGB(0.9358505f, 0.9358501f, 0.9358502f)}, // pureWhite
        {RGB(1.8000000f, 1.4000000f, 1.1000000f), +0.0f, -1.0f, RGB(1.0239397f, 0.9437143f, 0.8795311f)}, // over1
        {RGB(1.8000000f, 1.4000000f, 1.1000000f), +0.0f, +1.0f, RGB(1.8000005f, 1.3999998f, 1.1000002f)}, // over1
    };
    BasicToneV3Field idField;
    idField.width = 1;
    idField.height = 1;
    idField.slope = {1.0f};
    idField.intercept = {0.0f};
    const BasicToneV5AdaptiveStats refStats{true, 0.1f, -3.39f};
    // Sky blue (79,127,191) at highlights=-100: R and G must pull down by MORE stops than B.
    {
        const RGB sky(0.0781874f, 0.2122308f, 0.5209956f);
        const auto prep = BasicToneV3Prepared::make(
            1, 1, BasicToneV3{-1.0f, 0.0f}, &idField, {}, ProcessingVersion::BasicV5, false, &refStats);
        const RGB out = prep.applyPixel(sky, 0, prep.prepareRow(0));
        const float stopsR = std::log2(sky.r / out.r);
        const float stopsG = std::log2(sky.g / out.g);
        const float stopsB = std::log2(sky.b / out.b);
        require(stopsR > stopsB + 0.25f && stopsG > stopsB + 0.08f,
            "v5 sky blue highlights=-100 must pull down R and G more stops than B");
    }
    for (const auto& cr : kDisplayColorRef) {
        const auto prep = BasicToneV3Prepared::make(
            1, 1, BasicToneV3{cr.h, cr.s}, &idField, {}, ProcessingVersion::BasicV5, false, &refStats);
        const RGB out = prep.applyPixel(cr.in, 0, prep.prepareRow(0));
        require(std::max({std::abs(out.r - cr.out.r), std::abs(out.g - cr.out.g), std::abs(out.b - cr.out.b)}) <= 1e-5f,
            "v5 ordinary colored display pixel must match independent reference table within 1e-5");
    }
    // k = 1 identity (<= 1e-5) including >1 and negative channels, plus odd symmetry of U & recompress.
    for (const RGB& p : {RGB(0.0f, 0.0f, 0.0f), RGB(0.05f, 0.2f, 0.8f), RGB(1.0f, 1.0f, 1.0f),
                         RGB(1.8f, 1.2f, 2.5f), RGB(-0.25f, 0.6f, 1.4f)}) {
        const RGB idOut = basicToneV5ApplyDisplayGain(p, 1.0f);
        require(std::max({std::abs(idOut.r - p.r), std::abs(idOut.g - p.g), std::abs(idOut.b - p.b)}) <= 1e-5f,
            "v5 display shoulder round-trip must be identity at k=1 within 1e-5");
    }
    for (float y : {0.05f, 0.5f, 1.0f, 1.75f}) {
        require(std::abs(basicToneV5UnrollChannel(-y) + basicToneV5UnrollChannel(y)) <= 1e-6f,
            "v5 unroll U must be odd-symmetric");
        for (float k : {0.35f, 1.0f, 2.2f}) {
            const float k15 = k * std::sqrt(k);
            require(std::abs(basicToneV5RecompressChannel(-y, k, k15) + basicToneV5RecompressChannel(y, k, k15)) <= 1e-6f,
                "v5 recompress must be odd-symmetric");
        }
    }
    // Non-finite stats fall back uniformly to ref.
    const auto pRef = basicToneV5GainParams(ProcessingVersion::BasicV5, -0.6f, 0.7f, nullptr);
    const BasicToneV5AdaptiveStats nanSt{true, std::numeric_limits<float>::quiet_NaN(), -2.0f};
    const auto pNan = basicToneV5GainParams(ProcessingVersion::BasicV5, -0.6f, 0.7f, &nanSt);
    require(pRef.active == pNan.active && pRef.sLo == pNan.sLo && pRef.sSpan == pNan.sSpan &&
            pRef.sCoeff == pNan.sCoeff && pRef.hLo == pNan.hLo && pRef.hSpan == pNan.hSpan &&
            pRef.hCoeff == pNan.hCoeff,
        "non-finite adaptive stats must fall back uniformly to ref");
    // Ordinary image +1 EV then highlights=-100 recovers >1 highlight gradation below 1.0.
    {
        ImageData expImg(64, 64);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                const float v = (y >= 32) ? 0.02f : ((x < 32) ? 0.60f : 0.98f);
                expImg.at(x, y) = RGB(v * 2.0f, v * 2.0f, v * 2.0f); // +1 EV pushes bright top half > 1.0
            }
        applyBasicToneV3(expImg, {-1.0f, 0.0f}, 0, 0, ProcessingVersion::BasicV5, false);
        const float left = expImg.at(12, 12).r;
        const float right = expImg.at(52, 12).r;
        require(left < 0.97f && right < 0.99f && right > left + 0.015f,
            "v5 ordinary image +1 EV followed by highlights=-100 must recover >1 highlight detail");
    }
}

static void shadowsHighlightsV5MonotonicityAndLargeImages() {
    // 2. s = h = 0 byte-for-byte identity for both ordinary and RAW v5.
    for (bool rawDisplay : {false, true}) {
        ImageData image(4, 1);
        image.pixels = {RGB(-.1f, .2f, 4), RGB(0, 0, 0), RGB(.18f, .18f, .18f), RGB(8, 4, 2)};
        const auto original = image;
        applyBasicToneV3(image, {0.0f, 0.0f}, 0, 0, ProcessingVersion::BasicV5, rawDisplay);
        require(std::memcmp(image.pixels.data(), original.pixels.data(), image.pixels.size() * sizeof(RGB)) == 0,
            "v5 shadows/highlights zero controls preserve every bit");
    }

    // 3. Monotonicity of base + log2(gain) for ANY (mS, mH) in [-4, 1] x [-6, 0] and extreme sliders.
    for (int iS = 0; iS <= 5; ++iS) {
        const float mS = -4.0f + float(iS);
        for (int iH = 0; iH <= 6; ++iH) {
            const float mH = -6.0f + float(iH);
            const BasicToneV5AdaptiveStats st{true, mS, mH};
            for (float s : {-1.0f, 1.0f}) {
                for (float h : {-1.0f, 1.0f}) {
                    const auto params = basicToneV5GainParams(ProcessingVersion::BasicV5, h, s, &st);
                    float prev = -1e9f;
                    for (int i = 0; i <= 1000; ++i) {
                        const float base = -12.0f + 20.0f * float(i) / 1000.0f;
                        const float mapped = base + std::log2(basicToneV5GainFromBase(base, params));
                        require(std::isfinite(mapped) && mapped >= prev - 1e-6f,
                            "v5 base + log2(gain) must remain monotone for all clamped (mS, mH) and extreme sliders");
                        prev = mapped;
                    }
                }
            }
        }
    }

    // 4. Dark vs bright photo at +50 applies different strength on an identical patch.
    for (bool rawDisplay : {false, true}) {
        auto makeSceneWithPatch = [](float bgVal, float patchVal) {
            ImageData img(128, 128);
            std::fill(img.pixels.begin(), img.pixels.end(), RGB(bgVal, bgVal, bgVal));
            for (int y = 0; y < 32; ++y)
                for (int x = 0; x < 32; ++x)
                    img.at(x, y) = RGB(patchVal, patchVal, patchVal);
            return img;
        };
        auto darkS = makeSceneWithPatch(0.015f, 0.045f);
        auto brightS = makeSceneWithPatch(0.45f, 0.045f);
        applyBasicToneV3(darkS, {0.0f, 0.5f}, 0, 0, ProcessingVersion::BasicV5, rawDisplay);
        applyBasicToneV3(brightS, {0.0f, 0.5f}, 0, 0, ProcessingVersion::BasicV5, rawDisplay);
        require(std::abs(darkS.at(16, 16).r - brightS.at(16, 16).r) > 0.004f,
            "v5 adaptive shadows +50 must produce different strength on dark vs bright photos");

        auto darkH = makeSceneWithPatch(0.010f, 0.35f);
        auto brightH = makeSceneWithPatch(0.45f, 0.35f);
        applyBasicToneV3(darkH, {0.5f, 0.0f}, 0, 0, ProcessingVersion::BasicV5, rawDisplay);
        applyBasicToneV3(brightH, {0.5f, 0.0f}, 0, 0, ProcessingVersion::BasicV5, rawDisplay);
        require(std::abs(darkH.at(16, 16).r - brightH.at(16, 16).r) > 0.015f,
            "v5 adaptive highlights +50 must produce different strength on dark vs bright photos");
    }

    // 5. Large-image (>= 1536) exact 768-guide quantiles: split, soft horizon, fine vertical stripes.
    {
        constexpr int W = 1536, H = 1024;
        static const ColorConverter::Matrix3x3 id{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
        ImageData split(W, H), horizon(W, H), stripes(W, H);
        for (int y = 0; y < H; ++y) {
            const float t = std::clamp((float(y) - (float(H) * 0.5f - 4.0f)) / 8.0f, 0.0f, 1.0f);
            const float s = t * t * (3.0f - 2.0f * t);
            const float hv = 0.72f * (1.0f - s) + 0.012f * s;
            for (int x = 0; x < W; ++x) {
                const float sv = (y < H / 2) ? (0.65f + 0.25f * float(x) / float(W - 1))
                                             : (0.018f + 0.035f * float(x) / float(W - 1));
                split.at(x, y) = RGB(sv, sv * 0.95f, sv * 0.88f);
                horizon.at(x, y) = RGB(hv, hv, hv);
                const float stv = ((x % 6) == 2 || (x % 6) == 3) ? 0.70f : 0.010f;
                stripes.at(x, y) = RGB(stv, stv, stv);
            }
        }
        for (const ImageData* img : {&split, &horizon, &stripes}) {
            for (bool unrollLuma : {false, true}) {
                const auto f = buildBasicToneV3Field(*img, 0, 0, 1.0f, unrollLuma);
                const auto q = estimateBasicToneGuideQuantiles(
                    img->pixels.data(), W, H, id, RGB(1, 1, 1), nullptr, nullptr, 0, 0, unrollLuma);
                const auto sf = basicToneV5StatsFromQuantiles(f.guideQuantiles);
                const auto sq = basicToneV5StatsFromQuantiles(q);
                require(sf.valid && sq.valid &&
                        std::abs(sf.mS - sq.mS) <= 1e-4f && std::abs(sf.mH - sq.mH) <= 1e-4f,
                    "large-image GPU quantiles must match full CPU 768-guide within 1e-4");
            }
        }
    }

    // 6. Field variance epsilon 1.0 vs 0.25 reduces slope on a step edge.
    {
        ImageData step(64, 64);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                const float v = x < 32 ? 0.05f : 0.60f;
                step.at(x, y) = RGB(v, v, v);
            }
        const auto fieldV4 = buildBasicToneV3Field(step, 0, 0, basicToneFieldVarianceEps(ProcessingVersion::FrontEndV4));
        const auto fieldV5 = buildBasicToneV3Field(step, 0, 0, basicToneFieldVarianceEps(ProcessingVersion::BasicV5));
        require(fieldV4.slope[32 * fieldV4.width + 32] > fieldV5.slope[32 * fieldV5.width + 32] + 0.05f,
            "v5 basic field variance eps 1.0 must produce noticeably lower edge slope than v4 eps 0.25");
    }

    // 7. D3D11 shader source checks (no taper params, ProPhoto display shoulder wired, 02e hue fade & displayMix via basicToneV5B.z, unrollLuma via bfMatrix[0].w).
    require(kD3DPhotoShader.find("float4 basicToneV5A;") != std::string::npos &&
            kD3DPhotoShader.find("float4 basicToneV5B;") != std::string::npos &&
            kD3DPhotoShader.find("tcApplyBasicToneV5(scene,si.x,si.y,basicToneV5A.x,basicToneV5A.y,basicToneV5A.z,basicToneV5A.w,basicToneV5B.x,basicToneV5B.y,basicToneV5B.z,curveFlags.z!=0u)") != std::string::npos &&
            kD3DPhotoShader.find("0.350284795") != std::string::npos &&
            kD3DPhotoShader.find("tcSmooth((log2(maxIn / 0.1845) - 3.0) / 1.5)") != std::string::npos &&
            kD3DPhotoShader.find("displayMix") != std::string::npos &&
            kD3DPhotoShader.find("hTaper") == std::string::npos &&
            kD3DPhotoShader.find("basicToneV5HTaper") == std::string::npos,
        "D3D11 photo shader must pass basicToneV5B.z into tcApplyBasicToneV5 with 02e RAW fade/hue math and no taper params");
    require(kD3DBasicFieldShader.find("variance / (variance + bfWb.w)") != std::string::npos &&
            kD3DBasicFieldShader.find("bfMatrix[0].w != 0.0") != std::string::npos &&
            kD3DBasicFieldShader.find("variance + 0.25") == std::string::npos,
        "D3D11 basic field shader must parameterize variance eps via bfWb.w and unrollLuma via bfMatrix[0].w");
}

static void shadowsHighlightsV5HighlightHue02e() {
    // Independent double-precision reference implementations of finalized 02e §1 (RAW) and §2 (Ordinary).
    constexpr double kGray = 0.1845;
    constexpr double kK = (1.0 - kGray) / kGray;
    const double kC = (1.0 - kGray) * std::sqrt(kGray);
    const double kT = 64.0 / (64.0 + kC); // N(16.0)
    auto nd64 = [&](double x) -> double {
        if (x <= 0.0) return 0.0;
        const double u = x * std::sqrt(x);
        return u / (u + kC);
    };
    auto srgb64 = [](double x) -> double {
        x = std::clamp(x, 0.0, 1.0);
        return x <= 0.0031308 ? 12.92 * x : 1.055 * std::pow(x, 1.0 / 2.4) - 0.055;
    };
    auto sm64 = [](double v) -> double {
        v = std::clamp(v, 0.0, 1.0);
        return v * v * (3.0 - 2.0 * v);
    };
    auto lum64 = [](const std::array<double, 3>& p) -> double {
        return p[1] + 0.2126 * (p[0] - p[1]) + 0.0722 * (p[2] - p[1]);
    };
    auto refRawFixed = [&](const RGB& px, double k, double pull) -> std::array<double, 3> {
        std::array<double, 3> x{double(px.r) * k, double(px.g) * k, double(px.b) * k};
        if (pull <= 0.0) return x;
        const double maxIn = std::max({double(px.r), double(px.g), double(px.b)});
        if (maxIn <= 0.0) return x;
        const double L = std::log2(maxIn / kGray);
        const double fade = 1.0 - sm64((L - 3.0) / 1.5);
        const double a = 0.5 * (1.0 - std::exp2(-2.5 * pull)) * fade;
        if (a <= 0.0) return x;
        int idx[3] = {0, 1, 2};
        if (x[idx[0]] > x[idx[1]]) std::swap(idx[0], idx[1]);
        if (x[idx[1]] > x[idx[2]]) std::swap(idx[1], idx[2]);
        if (x[idx[0]] > x[idx[1]]) std::swap(idx[0], idx[1]);
        const double hi = x[idx[2]];
        const double md = std::max(x[idx[1]], 0.0);
        const double lo = std::max(x[idx[0]], 0.0);
        const double span = hi - lo;
        if (md <= 0.0 || span <= 1e-12 * std::max(1.0, hi)) return x;
        const double t = (md - lo) / span;
        auto nq = [&](double v, double& nOut, double& qOut) {
            if (v <= 0.0) { nOut = 0.0; qOut = 1.0; return; }
            const double u = v * std::sqrt(v);
            nOut = u / (u + kC);
            qOut = kC / (u + kC);
        };
        double nLo, qLo, nMd, qMd, nHi, qHi;
        nq(lo, nLo, qLo); nq(md, nMd, qMd); nq(hi, nHi, qHi);
        const double p = (1.0 - t) * nLo + t * nHi;
        const double qP = (1.0 - t) * qLo + t * qHi;
        const double oma = 1.0 - a;
        const double tgt = oma * nMd + a * p;
        const double qTgt = oma * qMd + a * qP;
        x[idx[1]] = std::clamp(std::pow(kC * (tgt / qTgt), 2.0 / 3.0), lo, hi);
        return x;
    };
    auto refRawPixel = [&](const RGB& px, double hSl, double sSl) -> std::array<double, 3> {
        std::array<double, 3> in{px.r, px.g, px.b};
        const double y = lum64(in);
        if (y <= 0.0) return in;
        const double base = std::log2(std::max(y, 1e-7) / kGray);
        const double wS = 1.0 - sm64((base - (-5.394)) / 7.078);
        const double wH = sm64((base - (-2.215)) / 13.419);
        const double sCoeff = sSl * (sSl > 0.0 ? 2.076 : 2.004);
        const double hCoeff = hSl * (hSl > 0.0 ? 3.578 : 3.529);
        const double k = std::exp2(sCoeff * wS + hCoeff * wH);
        const double pull = std::max(0.0, -hCoeff * wH);
        return refRawFixed(px, k, pull);
    };
    const auto& fwdMat = targetToProPhotoMatrix(TargetGamut::sRGB);
    const auto& invMat = proPhotoToTargetMatrix(TargetGamut::sRGB);
    auto matMul64 = [](const std::array<double, 3>& p, const GamutMat3& m) -> std::array<double, 3> {
        return {
            double(m[0][0]) * p[0] + double(m[0][1]) * p[1] + double(m[0][2]) * p[2],
            double(m[1][0]) * p[0] + double(m[1][1]) * p[1] + double(m[1][2]) * p[2],
            double(m[2][0]) * p[0] + double(m[2][1]) * p[1] + double(m[2][2]) * p[2],
        };
    };
    auto refDisplayPixel = [&](const RGB& px, double hSl, double sSl) -> std::array<double, 3> {
        std::array<double, 3> in{px.r, px.g, px.b};
        const double y = lum64(in);
        if (y <= 0.0) return in;
        const double maxLog = std::log2(16.0 / kGray);
        double base = 0.0;
        if (y <= 1.0) {
            const double t = y * kT;
            base = std::clamp((2.0 / 3.0) * std::log2(std::max((kK * t) / (1.0 - t), 1e-20)),
                              std::log2(1e-7 / kGray), maxLog);
        } else {
            base = std::log2(y) + maxLog;
        }
        const double wS = 1.0 - sm64((base - (-5.394)) / 7.078);
        const double wH = sm64((base - (-2.215)) / 13.419);
        const double sCoeff = sSl * (sSl > 0.0 ? 2.076 : 2.004);
        const double hCoeff = hSl * (hSl > 0.0 ? 3.578 : 3.529);
        const double k = std::exp2(sCoeff * wS + hCoeff * wH);
        const double k15 = k * std::sqrt(k);
        const auto pp = matMul64(in, fwdMat);
        std::array<double, 3> ppOut{};
        for (int i = 0; i < 3; ++i) {
            const double a = std::abs(pp[i]);
            double mag = 0.0;
            if (a == 0.0) {
                mag = 0.0;
            } else if (a <= 1.0) {
                const double t = a * kT;
                mag = (a * k15) / (1.0 - t + t * k15);
            } else {
                const double u = a * k;
                if (u <= 1.0) {
                    const double u15 = u * std::sqrt(u);
                    mag = u15 / (1.0 - kT + kT * u15);
                } else if (k <= 1.0) {
                    mag = u;
                } else {
                    const double u15 = u * std::sqrt(u);
                    mag = std::max(a, u15 / (1.0 - kT + kT * u15));
                }
            }
            ppOut[i] = pp[i] < 0.0 ? -mag : mag;
        }
        const auto o = matMul64(ppOut, invMat);
        const double m = (hSl < 0.0) ? (0.25 * std::clamp(-4.0 * hSl, 0.0, 1.0)) : 0.0;
        if (m == 0.0) return o;
        const double ratio = lum64(o) / y;
        return {
            o[0] * (1.0 - m) + in[0] * ratio * m,
            o[1] * (1.0 - m) + in[1] * ratio * m,
            o[2] * (1.0 - m) + in[2] * ratio * m,
        };
    };

    BasicToneV3Field idField;
    idField.width = 1;
    idField.height = 1;
    idField.slope = {1.0f};
    idField.intercept = {0.0f};
    const BasicToneV5AdaptiveStats refStats{true, 0.1f, -3.39f};

    static const RGB kRawColors[] = {
        RGB(0.16f, 0.52f, 1.40f),  // bright sky (L=2.92 <= 3.0)
        RGB(2.80f, 0.90f, 0.12f),  // bright orange (in fade zone L=3.92)
        RGB(1.40f, 0.22f, 0.12f),  // bright red (L=2.92)
        RGB(0.18f, 1.45f, 0.28f),  // bright green (L=2.97)
        RGB(0.10f, 1.15f, 1.45f),  // bright cyan (L=2.97)
        RGB(1.42f, 0.18f, 1.20f),  // bright magenta (L=2.94)
        RGB(1.20f, 0.72f, 0.48f),  // skin (L=2.70)
        RGB(2.00f, 1.92f, 1.84f),  // near white
        RGB(1.50f, 1.50f, 1.50f),  // pure gray
        RGB(1.35f, 0.55f, -0.15f), // negative channel
        RGB(1.40f, 1.40f, 0.22f),  // hi == md
        RGB(1.40f, 0.22f, 0.22f),  // md == lo
    };
    static const RGB kDispColors[] = {
        RGB(0.0781874f, 0.2122308f, 0.5209956f), // sky
        RGB(0.8307699f, 0.2422811f, 0.0168074f), // orange
        RGB(0.0382044f, 0.4019778f, 0.0528606f), // green
        RGB(0.9130987f, 0.8713671f, 0.8307699f), // nearWhite
        RGB(1.0000000f, 1.0000000f, 1.0000000f), // pureWhite
        RGB(1.8000000f, 1.4000000f, 1.1000000f), // over1
    };
    static constexpr float kHighlights[5] = {-1.0f, -0.5f, -0.25f, 0.0f, 0.5f};
    static constexpr float kShadows[3] = {-1.0f, 0.0f, 1.0f};

    // 1. Independent double-precision reference table check (error after display curve <= 1e-5)
    //    + gray neutrality + highlights >= 0 bit-identity with 1cdcb0d87.
    for (float h : kHighlights) {
        for (float s : kShadows) {
            if (h == 0.0f && s == 0.0f) continue;
            const auto prepRaw = BasicToneV3Prepared::make(
                1, 1, BasicToneV3{h, s}, &idField, {}, ProcessingVersion::BasicV5, true, &refStats);
            const auto prepDisp = BasicToneV3Prepared::make(
                1, 1, BasicToneV3{h, s}, &idField, {}, ProcessingVersion::BasicV5, false, &refStats);
            const auto rowRaw = prepRaw.prepareRow(0);
            const auto rowDisp = prepDisp.prepareRow(0);
            const auto v5p = basicToneV5GainParams(ProcessingVersion::BasicV5, h, s, &refStats);

            for (const RGB& px : kRawColors) {
                const RGB out = prepRaw.applyPixel(px, 0, rowRaw);
                const auto ref = refRawPixel(px, h, s);
                const double errDisp = std::max({
                    std::abs(srgb64(nd64(out.r)) - srgb64(nd64(ref[0]))),
                    std::abs(srgb64(nd64(out.g)) - srgb64(nd64(ref[1]))),
                    std::abs(srgb64(nd64(out.b)) - srgb64(nd64(ref[2])))
                });
                require(errDisp <= 1e-5,
                    "02e RAW output after display curve must match double-precision reference within 1e-5");
                if (px.r == px.g && px.g == px.b) {
                    require(out.r == out.g && out.g == out.b,
                        "02e RAW gray input must stay exactly neutral");
                }
                if (h >= 0.0f) {
                    const float light = px.g + 0.2126f * (px.r - px.g) + 0.0722f * (px.b - px.g);
                    const float gain = basicToneV5GainFromBase(basicToneV5LogLuma(light, false), v5p);
                    const RGB prev(px.r * gain, px.g * gain, px.b * gain);
                    require(std::memcmp(&out, &prev, sizeof(RGB)) == 0,
                        "02e RAW highlights >= 0 must be bit-identical to 1cdcb0d87");
                }
            }
            for (const RGB& px : kDispColors) {
                const RGB out = prepDisp.applyPixel(px, 0, rowDisp);
                const auto ref = refDisplayPixel(px, h, s);
                const double errDisp = std::max({
                    std::abs(srgb64(out.r) - srgb64(ref[0])),
                    std::abs(srgb64(out.g) - srgb64(ref[1])),
                    std::abs(srgb64(out.b) - srgb64(ref[2]))
                });
                require(errDisp <= 1e-5,
                    "02e ordinary output after display curve must match double-precision reference within 1e-5");
                if (px.r == px.g && px.g == px.b) {
                    require(std::max(std::abs(out.r - out.g), std::abs(out.g - out.b)) <= 1e-6f,
                        "02e ordinary gray input must stay neutral");
                }
                if (h >= 0.0f) {
                    const float light = px.g + 0.2126f * (px.r - px.g) + 0.0722f * (px.b - px.g);
                    const float gain = basicToneV5GainFromBase(basicToneV5LogLuma(light, true), v5p);
                    const RGB prev = basicToneV5ApplyDisplayGain(px, gain, 0.0f);
                    require(std::memcmp(&out, &prev, sizeof(RGB)) == 0,
                        "02e ordinary highlights >= 0 must be bit-identical to 1cdcb0d87");
                }
            }
        }
    }

    // 2. Fade zone check: same chromaticity at L <= 3.0 (full), L == 3.75 (half), L >= 4.5 (none, bit-identical).
    {
        const float kFix = 0.35f;
        const float pullFix = 2.0f;
        const double aFull = 0.5 * (1.0 - std::exp2(-2.5 * double(pullFix)));
        auto evalFadeRatio = [&](float L) {
            const float peak = 0.1845f * std::exp2(L);
            const RGB px(peak * 0.15f, peak * 0.45f, peak);
            const RGB out = basicToneV5ApplyRawGain(px, kFix, pullFix);
            const RGB base(px.r * kFix, px.g * kFix, px.b * kFix);
            const double t = (double(base.g) - double(base.r)) / (double(base.b) - double(base.r));
            const double p = (1.0 - t) * nd64(base.r) + t * nd64(base.b);
            const double nBase = nd64(base.g);
            const double nOut = nd64(out.g);
            const double realizedA = (nOut - nBase) / (p - nBase);
            return std::pair<double, bool>{realizedA / aFull, std::memcmp(&out, &base, sizeof(RGB)) == 0};
        };
        const auto at28 = evalFadeRatio(2.8f);
        const auto at30 = evalFadeRatio(3.0f);
        const auto at375 = evalFadeRatio(3.75f);
        const auto at45 = evalFadeRatio(4.5f);
        const auto at55 = evalFadeRatio(5.5f);
        require(std::abs(at28.first - 1.0) <= 1e-4 && std::abs(at30.first - 1.0) <= 1e-4,
            "02e RAW L <= 3.0 must apply full blend factor");
        require(std::abs(at375.first - 0.5) <= 1e-4,
            "02e RAW L == 3.75 must apply exact half blend factor");
        require(at45.second && at55.second,
            "02e RAW L >= 4.5 must be bit-identical to proportional pixel * k");
    }

    // 3. RAW precision across 2^-10 .. 2^8 (<= 1e-5 after N) + channel-order crossing continuity.
    for (const RGB& baseColor : kRawColors) {
        for (int ei = 0; ei <= 36; ++ei) {
            const float s = std::exp2(-10.0f + 18.0f * float(ei) / 36.0f);
            const RGB px(baseColor.r * s, baseColor.g * s, baseColor.b * s);
            for (float pull : {0.01f, 0.25f, 1.0f, 2.5f, 3.529f}) {
                const float k = std::exp2(-pull);
                const RGB out = basicToneV5ApplyRawGain(px, k, pull);
                const auto ref = refRawFixed(px, double(k), double(pull));
                const double errN = std::max({
                    std::abs(nd64(out.r) - nd64(ref[0])),
                    std::abs(nd64(out.g) - nd64(ref[1])),
                    std::abs(nd64(out.b) - nd64(ref[2]))
                });
                require(errN <= 1e-5,
                    "02e RAW single-precision vs double-precision after N must stay <= 1e-5 over 2^-10..2^8");
            }
        }
    }
    // Crossing continuity when middle channel crosses lo or hi (inside active L <= 3.0 region).
    {
        const RGB belowLo = basicToneV5ApplyRawGain(RGB(1.2f, 0.2500f - 1e-4f, 0.2500f), 0.5f, 2.0f);
        const RGB aboveLo = basicToneV5ApplyRawGain(RGB(1.2f, 0.2500f + 1e-4f, 0.2500f), 0.5f, 2.0f);
        require(std::max({std::abs(belowLo.r - aboveLo.r), std::abs(belowLo.g - aboveLo.g),
                          std::abs(belowLo.b - aboveLo.b)}) < 5e-4f,
            "02e RAW middle channel must be continuous across md == lo crossing");
        const RGB belowHi = basicToneV5ApplyRawGain(RGB(1.2f, 1.2f - 1e-4f, 0.25f), 0.5f, 2.0f);
        const RGB aboveHi = basicToneV5ApplyRawGain(RGB(1.2f, 1.2f + 1e-4f, 0.25f), 0.5f, 2.0f);
        require(std::max({std::abs(belowHi.r - aboveHi.r), std::abs(belowHi.g - aboveHi.g),
                          std::abs(belowHi.b - aboveHi.b)}) < 5e-4f,
            "02e RAW middle channel must be continuous across md == hi crossing");
    }

    // 4. RAW dark-to-bright monotonicity across all color ratios: none of the 3 channels regress after N.
    for (float pull : {0.5f, 1.5f, 3.529f}) {
        const float k = std::exp2(-pull);
        for (const RGB& ratio : kRawColors) {
            double prev[3] = {-1.0, -1.0, -1.0};
            for (int i = 0; i <= 360; ++i) {
                const float s = std::exp2(-10.0f + 18.0f * float(i) / 360.0f);
                const RGB out = basicToneV5ApplyRawGain(RGB(ratio.r * s, ratio.g * s, ratio.b * s), k, pull);
                const double cur[3] = {nd64(out.r), nd64(out.g), nd64(out.b)};
                require(cur[0] >= prev[0] - 1e-6 && cur[1] >= prev[1] - 1e-6 && cur[2] >= prev[2] - 1e-6,
                    "02e RAW fixed-pull sweep must keep all 3 channels monotone after N");
                prev[0] = cur[0]; prev[1] = cur[1]; prev[2] = cur[2];
            }
        }
    }
    for (float h : {-1.0f, -0.5f, -0.25f}) {
        for (float sh : {-1.0f, 0.0f, 1.0f}) {
            const auto prep = BasicToneV3Prepared::make(
                1, 1, BasicToneV3{h, sh}, &idField, {}, ProcessingVersion::BasicV5, true, &refStats);
            const auto rs = prep.prepareRow(0);
            for (const RGB& ratio : kRawColors) {
                double prev[3] = {-1.0, -1.0, -1.0};
                for (int i = 0; i <= 360; ++i) {
                    const float s = std::exp2(-10.0f + 18.0f * float(i) / 360.0f);
                    const RGB out = prep.applyPixel(RGB(ratio.r * s, ratio.g * s, ratio.b * s), 0, rs);
                    const double cur[3] = {nd64(out.r), nd64(out.g), nd64(out.b)};
                    require(cur[0] >= prev[0] - 1e-6 && cur[1] >= prev[1] - 1e-6 && cur[2] >= prev[2] - 1e-6,
                        "02e RAW full sweep must keep all 3 channels monotone after N");
                    prev[0] = cur[0]; prev[1] = cur[1]; prev[2] = cur[2];
                }
            }
        }
    }

    // 5. Slider continuity at highlights = -1% vs 0 with shadows = +/-100% (<= 1 DN).
    for (float s : {-1.0f, 1.0f}) {
        const auto raw0 = BasicToneV3Prepared::make(1, 1, BasicToneV3{0.0f, s}, &idField, {}, ProcessingVersion::BasicV5, true, &refStats);
        const auto raw1 = BasicToneV3Prepared::make(1, 1, BasicToneV3{-0.01f, s}, &idField, {}, ProcessingVersion::BasicV5, true, &refStats);
        const auto r0 = raw0.prepareRow(0), r1 = raw1.prepareRow(0);
        for (const RGB& px : kRawColors) {
            const RGB a = raw0.applyPixel(px, 0, r0);
            const RGB b = raw1.applyPixel(px, 0, r1);
            const double dn = std::max({
                std::abs(srgb64(nd64(a.r)) - srgb64(nd64(b.r))),
                std::abs(srgb64(nd64(a.g)) - srgb64(nd64(b.g))),
                std::abs(srgb64(nd64(a.b)) - srgb64(nd64(b.b)))
            }) * 255.0;
            require(dn <= 1.0, "02e RAW slider continuity (h=-1% vs 0 at shadows=+/-100%) must stay <= 1 DN");
        }
        const auto disp0 = BasicToneV3Prepared::make(1, 1, BasicToneV3{0.0f, s}, &idField, {}, ProcessingVersion::BasicV5, false, &refStats);
        const auto disp1 = BasicToneV3Prepared::make(1, 1, BasicToneV3{-0.01f, s}, &idField, {}, ProcessingVersion::BasicV5, false, &refStats);
        const auto d0 = disp0.prepareRow(0), d1 = disp1.prepareRow(0);
        for (const RGB& px : kDispColors) {
            const RGB a = disp0.applyPixel(px, 0, d0);
            const RGB b = disp1.applyPixel(px, 0, d1);
            const double dn = std::max({
                std::abs(srgb64(a.r) - srgb64(b.r)),
                std::abs(srgb64(a.g) - srgb64(b.g)),
                std::abs(srgb64(a.b) - srgb64(b.b))
            }) * 255.0;
            require(dn <= 1.0, "02e ordinary slider continuity (h=-1% vs 0 at shadows=+/-100%) must stay <= 1 DN");
        }
    }

    // 6. Explicit revert-to-red assertions for §1 (RAW bright sky) and §2 (ordinary sky).
    {
        const RGB skyRaw(0.16f, 0.52f, 1.40f);
        const auto prepRaw = BasicToneV3Prepared::make(
            1, 1, BasicToneV3{-1.0f, 0.0f}, &idField, {}, ProcessingVersion::BasicV5, true, &refStats);
        const RGB outRaw = prepRaw.applyPixel(skyRaw, 0, prepRaw.prepareRow(0));
        const float ySky = skyRaw.g + 0.2126f * (skyRaw.r - skyRaw.g) + 0.0722f * (skyRaw.b - skyRaw.g);
        const float gainSky = basicToneV5GainFromBase(
            basicToneV5LogLuma(ySky, false),
            basicToneV5GainParams(ProcessingVersion::BasicV5, -1.0f, 0.0f, &refStats));
        require(nd64(outRaw.g) < nd64(skyRaw.g * gainSky) - 0.02,
            "02e §1 RAW bright sky middle channel must be pulled down noticeably vs proportional gain");

        const RGB skyDisp(0.0781874f, 0.2122308f, 0.5209956f);
        const auto prepDisp = BasicToneV3Prepared::make(
            1, 1, BasicToneV3{-1.0f, 0.0f}, &idField, {}, ProcessingVersion::BasicV5, false, &refStats);
        const RGB outDisp = prepDisp.applyPixel(skyDisp, 0, prepDisp.prepareRow(0));
        const float yDisp = skyDisp.g + 0.2126f * (skyDisp.r - skyDisp.g) + 0.0722f * (skyDisp.b - skyDisp.g);
        const float gainDisp = basicToneV5GainFromBase(
            basicToneV5LogLuma(yDisp, true),
            basicToneV5GainParams(ProcessingVersion::BasicV5, -1.0f, 0.0f, &refStats));
        const RGB pureProPhoto = basicToneV5ApplyDisplayGain(skyDisp, gainDisp, 0.0f);
        require(std::abs(outDisp.b - pureProPhoto.b) > 0.005f && std::abs(outDisp.r - pureProPhoto.r) > 0.002f,
            "02e §2 ordinary sky highlights=-100 must apply 25% luminance-preserving blend");
    }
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

static void legacyBasicFieldBitExactV3V4() {
    // Independent copy of the de75e712b CPU field algorithm: per-pixel matrix + exposureWB
    // followed by g + 0.2126f*(r - g) + 0.0722f*(b - g) and per-cell log-luma accumulation.
    auto legacyBoxMean = [](const std::vector<float>& input, int width, int height, int radius) {
        std::vector<float> horizontal(input.size()), output(input.size());
        for (int y = 0; y < height; ++y) {
            double sum = 0;
            int left = 0, right = -1;
            const size_t rowBase = size_t(y) * width;
            for (int x = 0; x < width; ++x) {
                const int first = std::max(0, x - radius), last = std::min(width - 1, x + radius);
                while (right < last) sum += input[rowBase + ++right];
                while (left < first) sum -= input[rowBase + left++];
                horizontal[rowBase + x] = static_cast<float>(sum / (last - first + 1));
            }
        }
        for (int x = 0; x < width; ++x) {
            double sum = 0;
            int top = 0, bottom = -1;
            for (int y = 0; y < height; ++y) {
                const int first = std::max(0, y - radius), last = std::min(height - 1, y + radius);
                while (bottom < last) sum += horizontal[size_t(++bottom) * width + x];
                while (top < first) sum -= horizontal[size_t(top++) * width + x];
                output[size_t(y) * width + x] = static_cast<float>(sum / (last - first + 1));
            }
        }
        return output;
    };
    auto legacyBuildRef = [&](const ImageData& image, const ColorConverter::Matrix3x3& toSrgb,
                              const RGB& exposureWB) {
        const int imgW = image.width, imgH = image.height;
        const double scale = std::min(1., 768. / std::max(imgW, imgH));
        const int width = std::max(1, std::min(imgW, int(std::lround(imgW * scale))));
        const int height = std::max(1, std::min(imgH, int(std::lround(imgH * scale))));
        const double sx = double(imgW) / width, sy = double(imgH) / height;
        const double invArea = 1.0 / (sx * sy);
        auto pixelLuma = [&](const RGB& raw) {
            const float r = (toSrgb[0][0] * raw.r + toSrgb[0][1] * raw.g + toSrgb[0][2] * raw.b) * exposureWB.r;
            const float g = (toSrgb[1][0] * raw.r + toSrgb[1][1] * raw.g + toSrgb[1][2] * raw.b) * exposureWB.g;
            const float b = (toSrgb[2][0] * raw.r + toSrgb[2][1] * raw.g + toSrgb[2][2] * raw.b) * exposureWB.b;
            return g + .2126f * (r - g) + .0722f * (b - g);
        };
        std::vector<float> guide(size_t(width) * height);
        for (int y = 0; y < height; ++y) {
            const double top = y * sy, bottom = (y + 1) * sy;
            const int iy0 = int(top), iy1 = std::min(imgH, int(std::ceil(bottom)));
            for (int x = 0; x < width; ++x) {
                const double left = x * sx, right = (x + 1) * sx;
                const int ix0 = int(left), ix1 = std::min(imgW, int(std::ceil(right)));
                double sum = 0;
                for (int iy = iy0; iy < iy1; ++iy) {
                    const double wy = std::min(bottom, double(iy + 1)) - std::max(top, double(iy));
                    const RGB* row = image.pixels.data() + size_t(iy) * imgW;
                    if (ix1 - ix0 >= 3) {
                        const double wxLeft = std::min(right, double(ix0 + 1)) - std::max(left, double(ix0));
                        const float lLeft = pixelLuma(row[ix0]);
                        sum += (wxLeft * wy) * std::log2(std::max(std::isfinite(lLeft) ? lLeft : 0.f, 1e-7f) / .1845f);
                        double mid = 0;
                        for (int ix = ix0 + 1; ix < ix1 - 1; ++ix) {
                            const float light = pixelLuma(row[ix]);
                            mid += std::log2(std::max(std::isfinite(light) ? light : 0.f, 1e-7f) / .1845f);
                        }
                        sum += wy * mid;
                        const double wxRight = std::min(right, double(ix1)) - std::max(left, double(ix1 - 1));
                        const float lRight = pixelLuma(row[ix1 - 1]);
                        sum += (wxRight * wy) * std::log2(std::max(std::isfinite(lRight) ? lRight : 0.f, 1e-7f) / .1845f);
                    } else {
                        for (int ix = ix0; ix < ix1; ++ix) {
                            const double weight = (std::min(right, double(ix + 1)) - std::max(left, double(ix))) * wy;
                            const float light = pixelLuma(row[ix]);
                            sum += weight * std::log2(std::max(std::isfinite(light) ? light : 0.f, 1e-7f) / .1845f);
                        }
                    }
                }
                guide[size_t(y) * width + x] = static_cast<float>(sum * invArea);
            }
        }
        const int radius = std::max(1, int(std::lround(std::max(width, height) * .025)));
        const auto mean = legacyBoxMean(guide, width, height, radius);
        std::vector<float> squared(guide.size()), slope(guide.size()), intercept(guide.size());
        for (size_t i = 0; i < guide.size(); ++i) squared[i] = guide[i] * guide[i];
        const auto meanSquared = legacyBoxMean(squared, width, height, radius);
        for (size_t i = 0; i < guide.size(); ++i) {
            const float variance = std::max(0.f, meanSquared[i] - mean[i] * mean[i]);
            slope[i] = variance / (variance + .25f);
            intercept[i] = mean[i] * (1 - slope[i]);
        }
        BasicToneV3Field out;
        out.width = width;
        out.height = height;
        out.slope = legacyBoxMean(slope, width, height, radius);
        out.intercept = legacyBoxMean(intercept, width, height, radius);
        return out;
    };

    const ColorConverter::Matrix3x3 adobeToSrgb{{
        {1.3983f, -0.3983f, 0.0211f},
        {-0.0173f, 1.0319f, -0.0146f},
        {0.0081f, -0.0429f, 1.0348f}
    }};
    const RGB exposureWB(1.37f, 0.91f, 1.63f);
    std::mt19937 rng(0x02D1C5E3u);
    std::uniform_real_distribution<float> dist(-0.05f, 3.5f);

    for (const auto dims : {std::pair<int, int>{960, 640}, std::pair<int, int>{256, 192}}) {
        ImageData img(dims.first, dims.second);
        for (auto& px : img.pixels) {
            px = RGB(dist(rng), dist(rng), dist(rng));
        }
        img.at(0, 0) = RGB(0.0f, 0.0f, 0.0f);
        img.at(1, 0) = RGB(std::numeric_limits<float>::quiet_NaN(), 0.2f, 0.3f);
        const auto ref = legacyBuildRef(img, adobeToSrgb, exposureWB);
        for (ProcessingVersion pv : {ProcessingVersion::BasicV3, ProcessingVersion::FrontEndV4}) {
            for (bool rawDisplay : {false, true}) {
                const auto actual = buildBasicToneV3Field(
                    img, adobeToSrgb, exposureWB, img.width, img.height,
                    basicToneFieldVarianceEps(pv),
                    basicToneV5UnrollsDisplayShoulder(pv, rawDisplay));
                require(actual.width == ref.width && actual.height == ref.height,
                    "v3/v4 basic field dimensions must match de75e712b reference");
                require(actual.slope.size() == ref.slope.size() &&
                        std::memcmp(actual.slope.data(), ref.slope.data(),
                            ref.slope.size() * sizeof(float)) == 0,
                    "v3/v4 basic field slope must be bit-identical to de75e712b");
                require(actual.intercept.size() == ref.intercept.size() &&
                        std::memcmp(actual.intercept.data(), ref.intercept.data(),
                            ref.intercept.size() * sizeof(float)) == 0,
                    "v3/v4 basic field intercept must be bit-identical to de75e712b");
            }
        }
        // Confirm pre-folding weights changes at least 1 bit vs de75e712b on this image
        // so this test is guaranteed to fail if v3/v4 reverts to pre-folded weights.
        const float lr = static_cast<float>(
            0.2126 * double(adobeToSrgb[0][0]) * double(exposureWB.r) +
            0.7152 * double(adobeToSrgb[1][0]) * double(exposureWB.g) +
            0.0722 * double(adobeToSrgb[2][0]) * double(exposureWB.b));
        const float lg = static_cast<float>(
            0.2126 * double(adobeToSrgb[0][1]) * double(exposureWB.r) +
            0.7152 * double(adobeToSrgb[1][1]) * double(exposureWB.g) +
            0.0722 * double(adobeToSrgb[2][1]) * double(exposureWB.b));
        const float lb = static_cast<float>(
            0.2126 * double(adobeToSrgb[0][2]) * double(exposureWB.r) +
            0.7152 * double(adobeToSrgb[1][2]) * double(exposureWB.g) +
            0.0722 * double(adobeToSrgb[2][2]) * double(exposureWB.b));
        bool anyBitDiff = false;
        for (const auto& raw : img.pixels) {
            const float r = (adobeToSrgb[0][0] * raw.r + adobeToSrgb[0][1] * raw.g + adobeToSrgb[0][2] * raw.b) * exposureWB.r;
            const float g = (adobeToSrgb[1][0] * raw.r + adobeToSrgb[1][1] * raw.g + adobeToSrgb[1][2] * raw.b) * exposureWB.g;
            const float b = (adobeToSrgb[2][0] * raw.r + adobeToSrgb[2][1] * raw.g + adobeToSrgb[2][2] * raw.b) * exposureWB.b;
            const float legacyY = g + .2126f * (r - g) + .0722f * (b - g);
            const float foldedY = lr * raw.r + lg * raw.g + lb * raw.b;
            if (std::isfinite(legacyY) && std::memcmp(&legacyY, &foldedY, sizeof(float)) != 0) {
                anyBitDiff = true;
                break;
            }
        }
        require(anyBitDiff, "fixed-seed random image must distinguish pre-folded vs de75e712b luminance rounding");
    }
    // 02g regression guard: GPU basicFieldGuide calls tcBasicToneV5LogLuma(..., false) for v3/v4 too;
    // it must keep exact division `/ 0.1845` (not `* 5.420054201`) so v3/v4 GPU output stays bit-identical.
    for (ShaderDialect d : {ShaderDialect::Metal, ShaderDialect::Glsl, ShaderDialect::Hlsl}) {
        const std::string sh = basicToneV5Shader(d == ShaderDialect::Glsl ? "vec3" : "float3", d);
        require(sh.find("if (!unrollLuma) return log2(max(safeY, 1e-7) / 0.1845);") != std::string::npos,
            "GPU basicToneV5LogLuma (!unrollLuma) must preserve exact `/ 0.1845` for v3/v4 basicFieldGuide");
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
        contrastV5ColorAndLightroomPatches();
        shadowsHighlightsV5ReferenceAndInvariants();
        shadowsHighlightsV5MonotonicityAndLargeImages();
        shadowsHighlightsV5HighlightHue02e();
        legacyBasicFieldBitExactV3V4();
        endpointsAndVibrance();
        atmosphereSafety();
        std::cout << "Basic controls v3 identity, scene headroom, tonal order, detail and contrast passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
