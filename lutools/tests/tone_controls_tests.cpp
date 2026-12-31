#include "domain/tone/photo_tone_controls.h"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace sony2fuji;

static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

static float chroma(const RGB& p) { return std::max({p.r,p.g,p.b}) - std::min({p.r,p.g,p.b}); }
static float luma(const RGB& p) { return .2126f*p.r + .7152f*p.g + .0722f*p.b; }
static void bounded(const RGB& p) {
    for (const float v : {p.r,p.g,p.b}) require(std::isfinite(v) && v >= 0 && v <= 1, "finite SDR output");
}
static bool exact(const RGB& a, const RGB& b) { return std::memcmp(&a, &b, sizeof(RGB)) == 0; }

static void referenceVectors() {
    std::ifstream stream(SONY2FUJI_TONE_REFERENCE);
    require(stream.good(), "reference fixture exists");
    nlohmann::json reference; stream >> reference;
    const float tolerance=reference.at("float_absolute_tolerance").get<float>();
    for (const auto& item : reference.at("cases")) {
        const auto& p=item.at("input"); const auto& params=item.at("parameters");
        const ToneControlsOptions options{params.at("black_point"),params.at("white_point"),params.at("vibrance")};
        const auto actual=applyVibrance(applyBlackWhite(RGB(p[0],p[1],p[2]),options),options);
        const auto& expected=item.at("expected");
        require(std::abs(actual.r-expected[0].get<float>())<=tolerance &&
                std::abs(actual.g-expected[1].get<float>())<=tolerance &&
                std::abs(actual.b-expected[2].get<float>())<=tolerance,"fixed binary64 reference vectors");
    }
}

static void identityAndValidation() {
    ToneControlsOptions options;
    require(options.valid() && !options.active(), "default identity");
    for (const auto& p : {RGB(-.1f,.4f,1.2f), RGB(-0.f,0.f,0.f), RGB(.8f,.6f,.4f)}) {
        require(exact(applyBlackWhite(p, options), p), "black/white identity has no clamp or rounding");
        require(exact(applyVibrance(p, options), p), "vibrance identity has no clamp or rounding");
    }
    for (float bad : {-1.01f,1.01f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}) {
        options = {}; options.blackPoint = bad; require(!options.valid(), "invalid black point");
        options = {}; options.whitePoint = bad; require(!options.valid(), "invalid white point");
        options = {}; options.vibrance = bad; require(!options.valid(), "invalid vibrance");
    }
    options = {1,-1,1}; require(options.valid() && options.active(), "inclusive parameter endpoints");
}

static void endpointDirectionAndMonotonicity() {
    const ToneControlsOptions lift{1,0,0}, lowerWhite{0,-1,0};
    require(std::abs(applyBlackWhite(RGB(.15f,.15f,.15f),lift).r - .2712828f) < 1e-6f, "black reference .15");
    require(std::abs(applyBlackWhite(RGB(.20f,.20f,.20f),lift).r - .2787172f) < 1e-6f, "black reference .20");
    require(std::abs(applyBlackWhite(RGB(.85f,.85f,.85f),lowerWhite).r - .7287172f) < 1e-6f, "white symmetric reference");
    require(applyBlackWhite(RGB(0,0,0),lift).r == .2f, "black lift works at exact zero");
    require(std::abs(applyBlackWhite(RGB(1,1,1),lowerWhite).r - .8f) < 1e-7f, "white lowering works at exact one");
    for (int bi=-4; bi<=4; ++bi) for (int wi=-4; wi<=4; ++wi) {
        const ToneControlsOptions options{bi*.25f,wi*.25f,0};
        float previousRaw = -2, previousClamped = -2;
        for (int i=0; i<=10000; ++i) {
            const float y = i/10000.f;
            const float raw = y + blackWhiteOffset(y, options);
            const auto out = applyBlackWhite(RGB(y,y,y), options);
            require(raw >= previousRaw && out.r >= previousClamped, "81 by 10001 grayscale grid never reverses");
            require(out.r == out.g && out.g == out.b, "gray stays exactly gray");
            bounded(out);
            previousRaw = raw; previousClamped = out.r;
        }
        for (float y : {0.f,.175f,.35f,.5f,.65f,.825f,1.f}) {
            const auto out = applyBlackWhite(RGB(y,y,y), options);
            bounded(out);
            if (y >= .35f && y <= .65f) require(out.r == y, "black/white leaves middle interval intact");
        }
    }
    const auto colored = applyBlackWhite(RGB(.1f,.06f,.03f), lift);
    require(std::abs((colored.r-colored.g)-.04f) < 1e-7f &&
            std::abs((colored.g-colored.b)-.03f) < 1e-7f, "unclipped endpoint shift follows neutral axis");
}

static void vibranceQuality() {
    ToneControlsOptions options{0,0,1};
    for (float y : {0.f,.00001f,.2f,.5f,1.f}) {
        const RGB p(y,y,y);
        require(exact(applyVibrance(p, options),p), "positive vibrance cannot color gray");
    }
    const RGB low(.4f,.5f,.6f), high(.02f,.45f,.9f), skin(.7f,.5f,.35f), cool(.35f,.5f,.7f);
    const auto lowOut=applyVibrance(low,options), highOut=applyVibrance(high,options);
    require(chroma(lowOut) > chroma(low), "positive vibrance raises low chroma");
    require(chroma(lowOut)/chroma(low) > chroma(highOut)/chroma(high), "high saturation protected relative to low saturation");
    require(chroma(applyVibrance(skin,options))/chroma(skin) <
            chroma(applyVibrance(cool,options))/chroma(cool), "common skin colors receive smaller positive gain");
    require(std::abs(luma(lowOut)-luma(low)) < 2e-7f, "vibrance preserves display luma");
    require(exact(applyVibrance(RGB(1,0,0),options),RGB(1,0,0)), "fully saturated red remains unchanged");
    for (const RGB p : {low,high,skin,cool,RGB(.99f,.6f,.1f),RGB(.001f,.002f,.003f)}) {
        float previous=chroma(p);
        for (int i=1;i<=100;++i) {
            options.vibrance=-i*.01f;
            const auto out=applyVibrance(p,options);
            bounded(out);
            require(chroma(out) <= previous+1e-7f, "negative vibrance progressively removes chroma");
            require(std::abs(luma(out)-luma(p)) < 2e-7f, "negative vibrance preserves display luma");
            previous=chroma(out);
        }
        options.vibrance=-1;
        const auto gray=applyVibrance(p,options);
        require(gray.r == gray.g && gray.g == gray.b, "negative endpoint is exactly achromatic");
    }
    options.vibrance=1;
    for (int r=0;r<=20;++r) for (int g=0;g<=20;++g) for (int b=0;b<=20;++b) {
        const RGB p(r*.05f,g*.05f,b*.05f);
        const auto out=applyVibrance(p,options);
        bounded(out);
        require(chroma(out)+2e-7f >= chroma(p), "positive vibrance never decreases SDR chroma");
        require(std::abs(luma(out)-luma(p)) < 3e-7f, "gamut limiting preserves display luma");
        const auto nearby=applyVibrance(RGB(std::min(1.f,p.r+1e-6f),p.g,p.b),options);
        require(std::abs(out.r-nearby.r)+std::abs(out.g-nearby.g)+std::abs(out.b-nearby.b) < 1e-4f,
                "near gray and hue masks stay continuous");
    }
    for (const RGB p : {RGB(-.2f,.1f,1.2f), RGB(2,2,2)})
        require(exact(applyVibrance(p,options),p), "positive vibrance preserves already out-of-gamut working values");
    const RGB extended(-.2f,.5f,1.2f);
    options.vibrance=-1;
    const auto extendedGray=applyVibrance(extended,options);
    require(extendedGray.r==extendedGray.g && extendedGray.g==extendedGray.b &&
            std::abs(extendedGray.r-.40172f)<1e-6f,"negative vibrance reaches original luminance even outside SDR");
}

static void vibranceV5ReferenceAndContracts() {
    auto dec64 = [](double c) {
        const double a = std::abs(c);
        const double v = a <= 0.04045 ? (a / 12.92) : std::pow((a + 0.055) / 1.055, 2.4);
        return c < 0.0 ? -v : v;
    };
    auto enc64 = [](double c) {
        const double a = std::abs(c);
        const double v = a <= 0.0031308 ? (a * 12.92) : (1.055 * std::pow(a, 1.0 / 2.4) - 0.055);
        return c < 0.0 ? -v : v;
    };
    const double G = 0.1845;
    const double K = (1.0 - G) / G;
    const double kC = (1.0 - G) * std::sqrt(G);
    const double kT = 64.0 / (64.0 + kC);
    auto unS64 = [&](double y) {
        if (y <= 0.0) return 0.0;
        if (y >= 1.0) return 16.0;
        const double t = y * kT;
        return std::min(G * std::pow((K * t) / (1.0 - t), 2.0 / 3.0), 16.0);
    };
    auto reS64 = [&](double u) {
        if (u <= 0.0) return 0.0;
        if (u >= 16.0) return 1.0;
        const double u15 = u * std::sqrt(u);
        return std::min((u15 / (u15 + kC)) / kT, 1.0);
    };
    auto sm64 = [](double t) { t = std::clamp(t, 0.0, 1.0); return t * t * (3.0 - 2.0 * t); };
    auto refVib = [&](RGB px, double v, TargetGamut gamut) -> std::array<double, 3> {
        if (v == 0.0 || (px.r == px.g && px.g == px.b)) return {px.r, px.g, px.b};
        const bool in01 = px.r >= 0 && px.r <= 1 && px.g >= 0 && px.g <= 1 && px.b >= 0 && px.b <= 1;
        double lin[3] = {dec64(px.r), dec64(px.g), dec64(px.b)};
        double pp[3] = {lin[0], lin[1], lin[2]};
        if (gamut != TargetGamut::ProPhotoRGB) {
            const auto& m = targetToProPhotoMatrix(gamut);
            for (int i = 0; i < 3; ++i) pp[i] = double(m[i][0]) * lin[0] + double(m[i][1]) * lin[1] + double(m[i][2]) * lin[2];
        }
        double x[3] = {std::max(0.0, pp[0]), std::max(0.0, pp[1]), std::max(0.0, pp[2])};
        const double mx = std::max({x[0], x[1], x[2]}), mn = std::min({x[0], x[1], x[2]});
        const double span = mx - mn;
        if (!(span > 1e-7)) return {px.r, px.g, px.b};
        const double V = unS64(mx), S = 1.0 - unS64(mn) / std::max(V, 1e-9), u = std::abs(v);
        double r = 1.0, g = 1.0;
        if (v < 0.0) {
            r = std::max(0.0, 1.0 - u * (1.149 - 0.111 * S - 0.803 * S * S) - u * u * (-0.208 + 0.076 * S + 0.175 * S * S));
            g = std::exp(-u * S * (1.317 - 0.680 * S - 0.482 * S * S));
        } else {
            double h = (mx == x[0]) ? std::fmod((x[1] - x[2]) / span, 6.0)
                     : ((mx == x[1]) ? ((x[2] - x[0]) / span + 2.0) : ((x[0] - x[1]) / span + 4.0));
            if (h < 0.0) h += 6.0;
            const double H = h * 60.0;
            double d = std::fmod(H - (-1.0087) + 180.0, 360.0);
            if (d < 0.0) d += 360.0;
            d -= 180.0;
            constexpr double kL = 31.3613 - (-1.0087);
            const double w = (d < 0.0)
                ? std::clamp(1.0 + d / 62.0143, 0.0, 1.0)
                : (d <= kL ? 1.0 : std::clamp(1.0 - (d - kL) / 13.572, 0.0, 1.0));
            const double e = enc64(std::clamp(mx, 0.0, 1.0));
            const double f = std::max(0.0, (1.0 - std::exp(-(e - 0.0454) / 0.151)) * (1.0 - 0.5254 * e * e * e) * 0.8238);
            const double C = f * std::max(0.0, 1.0 - 0.7938 * S - 0.2062 * std::pow(std::clamp(S, 0.0, 1.0), 4.6829));
            const double P = 1.0 - w * std::clamp(1.0369 - 0.4413 * u - 0.4277 * S, 0.0, 1.0);
            r = 1.0 / std::max(1.0 - u * C * P, 0.2);
            g = std::exp(u * S * (0.4108 - 0.5304 * S + 0.2080 * S * S) * (1.0 - 0.4363 * w));
        }
        const double Vp = V * g, Sp = std::clamp(S * r, 0.0, 1.0);
        const double mxp = reS64(Vp), mnp = reS64(Vp * (1.0 - Sp));
        double ppOut[3];
        for (int i = 0; i < 3; ++i) ppOut[i] = mnp + (x[i] - mn) / span * (mxp - mnp);
        double outLin[3] = {ppOut[0], ppOut[1], ppOut[2]};
        if (gamut != TargetGamut::ProPhotoRGB) {
            const auto& inv = proPhotoToTargetMatrix(gamut);
            for (int i = 0; i < 3; ++i) outLin[i] = double(inv[i][0]) * ppOut[0] + double(inv[i][1]) * ppOut[1] + double(inv[i][2]) * ppOut[2];
        }
        std::array<double, 3> out{};
        for (int i = 0; i < 3; ++i) {
            if (in01) outLin[i] = std::clamp(outLin[i], 0.0, 1.0);
            out[i] = enc64(outLin[i]);
            if (in01) out[i] = std::clamp(out[i], 0.0, 1.0);
        }
        return out;
    };

    // 28 diverse colors: skin tones, pure red, lip red, orange, blue sky, foliage, cyan, magenta,
    // near-gray, near-white, deep dark, negative channels, pairwise equal channels.
    const RGB palette[] = {
        {0.78f, 0.58f, 0.46f}, {0.62f, 0.43f, 0.34f}, {0.42f, 0.26f, 0.19f}, // skin light/mid/deep
        {0.92f, 0.08f, 0.06f}, {0.82f, 0.16f, 0.24f}, {0.95f, 0.48f, 0.12f}, // pure red, lip, orange
        {0.25f, 0.55f, 0.90f}, {0.10f, 0.30f, 0.78f}, {0.48f, 0.72f, 0.96f}, // blue skies
        {0.22f, 0.58f, 0.24f}, {0.72f, 0.78f, 0.18f}, {0.14f, 0.76f, 0.74f}, // green, yellow-green, cyan
        {0.76f, 0.20f, 0.74f}, {0.48f, 0.22f, 0.78f}, {0.90f, 0.82f, 0.22f}, // magenta, violet, yellow
        {0.50f, 0.505f, 0.495f}, {0.18f, 0.185f, 0.18f},                      // near-gray
        {0.995f, 0.985f, 0.96f}, {0.999f, 0.96f, 0.88f}, {1.0f, 0.92f, 0.70f},// near-white (1 - N stress)
        {0.03f, 0.015f, 0.008f}, {0.01f, 0.025f, 0.05f},                      // deep dark
        {-0.05f, 0.45f, 0.30f}, {-0.15f, 0.08f, 0.02f},                       // negative channels
        {0.70f, 0.70f, 0.25f}, {0.25f, 0.70f, 0.70f}, {0.70f, 0.25f, 0.70f},  // pairwise equal max
        {0.85f, 0.35f, 0.35f},                                                // pairwise equal min
    };
    double maxErr = 0.0;
    for (TargetGamut gamut : {TargetGamut::sRGB, TargetGamut::DisplayP3, TargetGamut::AdobeRGB, TargetGamut::ProPhotoRGB}) {
        for (float v : {-1.0f, -0.5f, -0.25f, 0.25f, 0.5f, 1.0f}) {
            const auto params = basicVibranceV5Params(v);
            for (const RGB& px : palette) {
                const RGB got = basicVibranceV5WithParams(px, params, gamut);
                const auto exp = refVib(px, v, gamut);
                const bool in01 = px.r >= 0 && px.r <= 1 && px.g >= 0 && px.g <= 1 && px.b >= 0 && px.b <= 1;
                if (in01) bounded(got);
                const double e = std::max({std::abs(got.r - exp[0]), std::abs(got.g - exp[1]), std::abs(got.b - exp[2])});
                maxErr = std::max(maxErr, e);
            }
        }
    }
    require(maxErr <= 1e-4, "BasicV5 vibrance matches double-precision reference within 1e-4");

    // Bit-exact v == 0 and exact gray invariance.
    for (const RGB& px : palette) {
        require(exact(basicVibranceV5(px, 0.0f), px), "BasicV5 vibrance 0 is bit-exact");
    }
    for (float g : {0.0f, 0.01f, 0.18f, 0.5f, 0.99f, 1.0f}) {
        for (float v : {-1.0f, -0.5f, 0.5f, 1.0f}) {
            const RGB p(g, g, g);
            require(exact(basicVibranceV5(p, v), p), "BasicV5 vibrance keeps gray invariant");
        }
    }
    // Saturation monotonicity across v in [-1, 1] for non-clipping colors.
    auto ppSat = [&](RGB px) {
        const RGB lin(decodeSrgbWorkingTrc(px.r), decodeSrgbWorkingTrc(px.g), decodeSrgbWorkingTrc(px.b));
        const RGB pp = applyGamutMat3(lin, targetToProPhotoMatrix(TargetGamut::sRGB));
        const float mx = std::max({0.0f, pp.r, pp.g, pp.b});
        const float mn = std::min({std::max(0.0f, pp.r), std::max(0.0f, pp.g), std::max(0.0f, pp.b)});
        return mx > 1e-7f ? (mx - mn) / mx : 0.0f;
    };
    for (const RGB& px : {RGB(0.45f, 0.55f, 0.68f), RGB(0.68f, 0.54f, 0.44f), RGB(0.40f, 0.62f, 0.42f)}) {
        float prevS = -1.0f;
        for (int i = -20; i <= 20; ++i) {
            const RGB out = basicVibranceV5(px, i * 0.05f);
            const float s = ppSat(out);
            require(s + 1e-5f >= prevS, "BasicV5 vibrance saturation monotonic from -1 to +1");
            prevS = s;
        }
    }
    // Hue continuity across 0/360 degrees (pure red boundary).
    const RGB redMinus = basicVibranceV5(RGB(0.80f, 0.30f, 0.302f), 0.8f);
    const RGB redPlus  = basicVibranceV5(RGB(0.80f, 0.302f, 0.30f), 0.8f);
    const float redJump = std::max({std::abs(redMinus.r - redPlus.r), std::abs(redMinus.g - redPlus.g), std::abs(redMinus.b - redPlus.b)});
    require(redJump < 5e-3f, "BasicV5 vibrance continuous across 0/360 hue boundary");

    // Continuity near 0: +-0.001 <= 1 DN across all colors (proves zero jump at v=0);
    // +-0.01 <= 1 DN on moderate/midtone colors (deep-saturated dark channels amplify linear 1% via sRGB toe).
    double maxDn001 = 0.0, maxDn01Mod = 0.0;
    for (const RGB& px : palette) {
        if (px.r < 0 || px.g < 0 || px.b < 0) continue;
        for (float eps : {-0.001f, 0.001f}) {
            const RGB out = basicVibranceV5(px, eps);
            const double dn = std::max({std::abs(out.r - px.r), std::abs(out.g - px.g), std::abs(out.b - px.b)}) * 255.0;
            maxDn001 = std::max(maxDn001, dn);
        }
    }
    require(maxDn001 <= 1.0, "BasicV5 vibrance +-0.001 within 1 DN across all palette colors");
    for (const RGB& px : {RGB(0.78f, 0.58f, 0.46f), RGB(0.62f, 0.43f, 0.34f), RGB(0.50f, 0.505f, 0.495f), RGB(0.995f, 0.985f, 0.96f)}) {
        for (float eps : {-0.01f, 0.01f}) {
            const RGB out = basicVibranceV5(px, eps);
            const double dn = std::max({std::abs(out.r - px.r), std::abs(out.g - px.g), std::abs(out.b - px.b)}) * 255.0;
            maxDn01Mod = std::max(maxDn01Mod, dn);
        }
    }
    require(maxDn01Mod <= 1.0, "BasicV5 vibrance +-0.01 within 1 DN on midtone/skin/near-gray/near-white");
    // Additional dense coverage: e in {0.03, 0.1, 0.3, 0.6, 0.9, 1.0}, S in [0.02, 0.98],
    // and both sides of the red protection window (290..60 deg + 180/240 deg).
    auto hsvToRgb = [](double hDeg, double s, double vVal) -> std::array<double, 3> {
        double h = std::fmod(hDeg, 360.0);
        if (h < 0.0) h += 360.0;
        const double c = vVal * s;
        const double x = c * (1.0 - std::abs(std::fmod(h / 60.0, 2.0) - 1.0));
        const double m = vVal - c;
        double r = 0, g = 0, b = 0;
        if (h < 60.0) { r = c; g = x; }
        else if (h < 120.0) { r = x; g = c; }
        else if (h < 180.0) { g = c; b = x; }
        else if (h < 240.0) { g = x; b = c; }
        else if (h < 300.0) { r = x; b = c; }
        else { r = c; b = x; }
        return {r + m, g + m, b + m};
    };
    double gridMaxErr = 0.0;
    for (double eVal : {0.03, 0.1, 0.3, 0.6, 0.9, 1.0}) {
        const double mxLin = dec64(eVal);
        for (double sVal : {0.02, 0.08, 0.25, 0.55, 0.85, 0.98}) {
            for (double hDeg : {290.0, 310.0, 350.0, 359.0, 15.0, 31.36, 38.0, 46.0, 60.0, 180.0, 240.0}) {
                const auto ppLin = hsvToRgb(hDeg, sVal, mxLin);
                const RGB px(float(enc64(ppLin[0])), float(enc64(ppLin[1])), float(enc64(ppLin[2])));
                for (float v : {0.25f, 0.5f, 1.0f}) {
                    const RGB got = basicVibranceV5(px, v, TargetGamut::ProPhotoRGB);
                    const auto exp = refVib(px, v, TargetGamut::ProPhotoRGB);
                    const double err = std::max({std::abs(got.r - exp[0]), std::abs(got.g - exp[1]), std::abs(got.b - exp[2])});
                    gridMaxErr = std::max(gridMaxErr, err);
                }
            }
        }
    }
    require(gridMaxErr <= 1e-4, "BasicV5 vibrance v2 dense e/S/red-window grid matches float64 reference within 1e-4");

    // Fixed color dark-to-bright luminance monotonicity (vib2_smooth.py check):
    // for v <= 0.5, ProPhoto luminance (0.288*r + 0.712*g) encoded to 0..255 must not drop > 0.5 DN.
    double worstLumaDrop = 0.0;
    for (float v : {0.25f, 0.5f}) {
        const auto params = basicVibranceV5Params(v);
        for (int hDeg = 0; hDeg < 360; hDeg += 10) {
            for (int si = 1; si <= 19; ++si) {
                const double s = si * 0.05;
                const auto base = hsvToRgb(double(hDeg), s, 1.0);
                double prevY255 = -1.0;
                for (int ei = 0; ei < 500; ++ei) {
                    const double E = 0.004 + (1.0 - 0.004) * (double(ei) / 499.0);
                    const double linScale = dec64(E);
                    const RGB px(
                        float(enc64(linScale * base[0])),
                        float(enc64(linScale * base[1])),
                        float(enc64(linScale * base[2])));
                    const RGB out = basicVibranceV5WithParams(px, params, TargetGamut::ProPhotoRGB);
                    const double yLin = 0.288 * dec64(out.r) + 0.712 * dec64(out.g);
                    const double y255 = enc64(std::clamp(yLin, 0.0, 1.0)) * 255.0;
                    if (prevY255 >= 0.0) {
                        worstLumaDrop = std::min(worstLumaDrop, y255 - prevY255);
                    }
                    prevY255 = y255;
                }
            }
        }
    }
    require(worstLumaDrop >= -0.5, "BasicV5 vibrance v2 dark-to-bright luminance drop <= 0.5 DN for v <= 0.5");

    std::cout << "BasicV5 vibrance reference/contracts passed (maxErr=" << maxErr
              << ", gridMaxErr=" << gridMaxErr << ", worstLumaDrop=" << worstLumaDrop
              << ", maxDn001=" << maxDn001 << ", maxDn01Mod=" << maxDn01Mod << ")\n";
}

int main() {
    try {
        identityAndValidation(); endpointDirectionAndMonotonicity(); vibranceQuality(); referenceVectors();
        vibranceV5ReferenceAndContracts();
        std::cout << "Tone controls: identity, 810081 monotonic samples and color quality checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
