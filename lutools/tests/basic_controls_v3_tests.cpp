#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/effects/photo_atmosphere.h"
#include "backends/gpu/d3d11/d3d11_photo_shader.h"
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
    // 1. Independent reference table across both parameter sets (raster vs RAW neutralDisplay),
    // s/h in {-1, -0.5, 0, +0.5, +1}, base in {-10..6}, CPU error <= 1e-5.
    static constexpr float kBases[11] = {-10.0f, -8.0f, -6.0f, -4.0f, -2.0f, 0.0f, 1.0f, 2.0f, 2.44f, 4.0f, 6.0f};
    struct RefRow { float s; float h; float g[11]; };
    static constexpr RefRow kRasterRef[] = {
        {-1.0f, +0.0f, {0.09739557f, 0.09739557f, 0.10998448f, 0.18858412f, 0.39037459f, 0.74469906f, 0.91680408f, 0.99936245f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {-0.5f, +0.0f, {0.31208264f, 0.31208264f, 0.33163908f, 0.43426273f, 0.62479964f, 0.86295948f, 0.95749887f, 0.99968117f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {+0.0f, +0.0f, {1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {+0.5f, +0.0f, {3.21540396f, 3.21540396f, 3.02524733f, 2.30847703f, 1.60275501f, 1.15931139f, 1.04452266f, 1.00031988f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {+1.0f, +0.0f, {10.33882265f, 10.33882265f, 9.15212140f, 5.32906622f, 2.56882362f, 1.34400290f, 1.09102759f, 1.00063986f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {+0.0f, -1.0f, {1.00000000f, 1.00000000f, 0.99760443f, 0.92954366f, 0.80105695f, 0.65588076f, 0.58711124f, 0.61726991f, 0.81283363f, 0.90897386f, 0.88996955f}},
        {+0.0f, -0.5f, {1.00000000f, 1.00000000f, 0.99880150f, 0.96412845f, 0.89501785f, 0.80986465f, 0.76623184f, 0.78566527f, 0.90157286f, 0.95340121f, 0.94338198f}},
        {+0.0f, +0.5f, {1.00000000f, 1.00000000f, 1.00100652f, 1.03111964f, 1.09750841f, 1.19352572f, 1.25028479f, 1.25583255f, 1.17694988f, 1.17365796f, 1.21601029f}},
        {+0.0f, +1.0f, {1.00000000f, 1.00000000f, 1.00201406f, 1.06320771f, 1.20452470f, 1.42450364f, 1.56321204f, 1.57711541f, 1.38521102f, 1.37747300f, 1.47868103f}},
        {+1.0f, -1.0f, {10.33882265f, 10.33882265f, 9.13019683f, 4.95359972f, 2.05777401f, 0.88150564f, 0.64055456f, 0.61766488f, 0.81283363f, 0.90897386f, 0.88996955f}},
        {-1.0f, +1.0f, {0.09739557f, 0.09739557f, 0.11020600f, 0.20050409f, 0.47021584f, 1.06082652f, 1.43315918f, 1.57610991f, 1.38521102f, 1.37747300f, 1.47868103f}},
        {+0.5f, -0.5f, {3.21540396f, 3.21540396f, 3.02162156f, 2.22566838f, 1.43449434f, 0.93888532f, 0.80034653f, 0.78591659f, 0.90157286f, 0.95340121f, 0.94338198f}},
        {-0.5f, +0.5f, {0.31208264f, 0.31208264f, 0.33197288f, 0.44777683f, 0.68572286f, 1.02996433f, 1.19714627f, 1.25543216f, 1.17694988f, 1.17365796f, 1.21601029f}},
    };
    static constexpr RefRow kRawRef[] = {
        {-1.0f, +0.0f, {0.18685616f, 0.18685616f, 0.18685616f, 0.23002263f, 0.40087676f, 0.72550813f, 0.89726252f, 0.99557139f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {-0.5f, +0.0f, {0.43226862f, 0.43226862f, 0.43226862f, 0.47960674f, 0.63314829f, 0.85176765f, 0.94723942f, 0.99778324f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {+0.0f, +0.0f, {1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {+0.5f, +0.0f, {2.20381023f, 2.20381023f, 2.20381023f, 1.99826711f, 1.53819503f, 1.16318248f, 1.05239410f, 1.00209302f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {+1.0f, +0.0f, {4.85677954f, 4.85677954f, 4.85677954f, 3.99307143f, 2.36604396f, 1.35299347f, 1.10753334f, 1.00419043f, 1.00000000f, 1.00000000f, 1.00000000f}},
        {+0.0f, -1.0f, {1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 0.84505565f, 0.66897297f, 0.50070037f, 0.43699987f, 0.27334180f, 0.18279832f}},
        {+0.0f, -0.5f, {1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 0.91926909f, 0.81790768f, 0.70760184f, 0.66105965f, 0.52282100f, 0.42754920f}},
        {+0.0f, +0.5f, {1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.11927633f, 1.30875396f, 1.58883694f, 1.74033970f, 2.38245899f, 2.64368433f}},
        {+0.0f, +1.0f, {1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.00000000f, 1.25277951f, 1.71283692f, 2.52440281f, 3.02878228f, 5.67611084f, 6.98906683f}},
        {+1.0f, -1.0f, {4.85677954f, 4.85677954f, 4.85677954f, 3.99307143f, 2.36604396f, 1.14335478f, 0.74090987f, 0.50279852f, 0.43699987f, 0.27334180f, 0.18279832f}},
        {-1.0f, +1.0f, {0.18685616f, 0.18685616f, 0.18685616f, 0.23002263f, 0.40087676f, 0.90890172f, 1.53686437f, 2.51322322f, 3.02878228f, 5.67611084f, 6.98906683f}},
        {+0.5f, -0.5f, {2.20381023f, 2.20381023f, 2.20381023f, 1.99826711f, 1.53819503f, 1.06927769f, 0.86076122f, 0.70908287f, 0.66105965f, 0.52282100f, 0.42754920f}},
        {-0.5f, +0.5f, {0.43226862f, 0.43226862f, 0.43226862f, 0.47960674f, 0.63314829f, 0.95336337f, 1.23970334f, 1.58531487f, 1.74033970f, 2.38245899f, 2.64368433f}},
    };
    auto checkTable = [](bool rawDisplay, const RefRow* rows, size_t count) {
        BasicToneV3Field flatField;
        flatField.width = 1;
        flatField.height = 1;
        flatField.slope = {0.0f};
        flatField.intercept = {0.0f};
        for (size_t r = 0; r < count; ++r) {
            const auto params = basicToneV5GainParams(
                ProcessingVersion::BasicV5, rawDisplay, rows[r].h, rows[r].s);
            for (int i = 0; i < 11; ++i) {
                const float g = basicToneV5GainFromBase(kBases[i], params);
                require(std::abs(g - rows[r].g[i]) <= 1e-5f,
                    "v5 shadows/highlights gain must match independent reference table within 1e-5");
                flatField.intercept[0] = kBases[i];
                const auto prep = BasicToneV3Prepared::make(
                    1, 1, BasicToneV3{rows[r].h, rows[r].s}, &flatField, {},
                    ProcessingVersion::BasicV5, rawDisplay);
                const RGB in(0.1845f, 0.1845f, 0.1845f);
                const RGB out = prep.active ? prep.applyPixel(in, 0, prep.prepareRow(0)) : in;
                require(std::abs(out.r / in.r - rows[r].g[i]) <= 1e-5f,
                    "BasicToneV3Prepared v5 pixel gain must match reference table within 1e-5");
            }
        }
    };
    checkTable(false, kRasterRef, sizeof(kRasterRef) / sizeof(kRasterRef[0]));
    checkTable(true, kRawRef, sizeof(kRawRef) / sizeof(kRawRef[0]));

    // 2. s = h = 0 byte-for-byte identity for both raster and RAW v5.
    for (bool rawDisplay : {false, true}) {
        ImageData image(4, 1);
        image.pixels = {RGB(-.1f, .2f, 4), RGB(0, 0, 0), RGB(.18f, .18f, .18f), RGB(8, 4, 2)};
        const auto original = image;
        applyBasicToneV3(image, {0.0f, 0.0f}, 0, 0, ProcessingVersion::BasicV5, rawDisplay);
        require(std::memcmp(image.pixels.data(), original.pixels.data(), image.pixels.size() * sizeof(RGB)) == 0,
            "v5 shadows/highlights zero controls preserve every bit");
    }

    // 3. Monotonicity of base + log2(gain) across extreme combinations (raster <= 2.44, RAW <= 6.0).
    for (bool rawDisplay : {false, true}) {
        const float hiBase = rawDisplay ? 6.0f : 2.44f;
        for (float s : {-1.0f, 1.0f}) {
            for (float h : {-1.0f, 1.0f}) {
                const auto params = basicToneV5GainParams(ProcessingVersion::BasicV5, rawDisplay, h, s);
                float prev = -1e9f;
                for (int i = 0; i <= 3000; ++i) {
                    const float base = -11.0f + (hiBase + 11.0f) * float(i) / 3000.0f;
                    const float mapped = base + std::log2(basicToneV5GainFromBase(base, params));
                    require(std::isfinite(mapped) && mapped >= prev - 1e-6f,
                        "v5 base + log2(gain) must be monotonically increasing at extreme slider combinations");
                    prev = mapped;
                }
            }
        }
    }

    // 4. Raster highlights = -100 keeps pure white >= 226 (0..255 sRGB).
    {
        ImageData white(16, 16);
        std::fill(white.pixels.begin(), white.pixels.end(), RGB(1.0f, 1.0f, 1.0f));
        applyBasicToneV3(white, {-1.0f, 0.0f}, 0, 0, ProcessingVersion::BasicV5, false);
        const float code255 = encodeSrgbWorkingTrc(white.pixels[0].r) * 255.0f;
        require(code255 >= 226.0f && code255 <= 255.0f,
            "v5 raster highlights -100 must keep pure white >= 226 (0..255)");
    }

    // 5. Field variance epsilon 1.0 vs 0.25 reduces slope on a step edge.
    {
        ImageData step(64, 64);
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 64; ++x) {
                const float v = x < 32 ? 0.05f : 0.60f;
                step.at(x, y) = RGB(v, v, v);
            }
        }
        const auto fieldV4 = buildBasicToneV3Field(step, 0, 0, basicToneFieldVarianceEps(ProcessingVersion::FrontEndV4));
        const auto fieldV5 = buildBasicToneV3Field(step, 0, 0, basicToneFieldVarianceEps(ProcessingVersion::BasicV5));
        const float s4 = fieldV4.slope[32 * fieldV4.width + 32];
        const float s5 = fieldV5.slope[32 * fieldV5.width + 32];
        require(s4 > s5 + 0.05f,
            "v5 basic field variance eps 1.0 must produce noticeably lower edge slope than v4 eps 0.25");
    }

    // 6. D3D11 shader source checks (no hardcoded 0.25 in basic field, v5 gain wired via uniforms).
    require(kD3DPhotoShader.find("float4 basicToneV5A;") != std::string::npos &&
            kD3DPhotoShader.find("float4 basicToneV5B;") != std::string::npos &&
            kD3DPhotoShader.find("tcBasicToneV5Gain(tcLuminance(scene),si.x,si.y,") != std::string::npos,
        "D3D11 photo shader must declare basicToneV5A/B and invoke tcBasicToneV5Gain");
    require(kD3DBasicFieldShader.find("variance / (variance + bfWb.w)") != std::string::npos &&
            kD3DBasicFieldShader.find("variance + 0.25") == std::string::npos,
        "D3D11 basic field shader must parameterize variance eps via bfWb.w");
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
        contrastV5ColorAndLightroomPatches();
        shadowsHighlightsV5ReferenceAndInvariants();
        endpointsAndVibrance();
        atmosphereSafety();
        std::cout << "Basic controls v3 identity, scene headroom, tonal order, detail and contrast passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
