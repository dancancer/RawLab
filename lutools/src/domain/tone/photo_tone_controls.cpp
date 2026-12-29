#include "domain/tone/photo_tone_controls.h"
#include "base/parallel_pixels.h"
#include <algorithm>
#include <cmath>

namespace sony2fuji {
namespace {
float smooth(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t*t*(3-2*t);
}

float luminance(const RGB& p) {
    return p.g + .2126f*(p.r-p.g) + .0722f*(p.b-p.g);
}

RGB bounded(const RGB& p) {
    return RGB(std::clamp(p.r,0.f,1.f),std::clamp(p.g,0.f,1.f),std::clamp(p.b,0.f,1.f));
}

float skinMask(const RGB& p, float maximum, float chroma, float y) {
    float hue;
    if (maximum == p.r) hue = 60*std::fmod((p.g-p.b)/chroma,6);
    else if (maximum == p.g) hue = 60*((p.b-p.r)/chroma+2);
    else hue = 60*((p.r-p.g)/chroma+4);
    if (hue < 0) hue += 360;
    float distance = std::abs(hue-35);
    distance = std::min(distance,360-distance);
    const float hueWeight = 1-smooth(distance/45);
    const float lightWeight = smooth((y-.08f)/.12f)*(1-smooth((y-.75f)/.20f));
    const float chromaWeight = smooth((chroma-.02f)/.08f)*(1-smooth((chroma-.6f)/.25f));
    return hueWeight*lightWeight*chromaWeight;
}
}

bool ToneControlsOptions::valid() const {
    for (float value : {blackPoint,whitePoint,vibrance})
        if (!std::isfinite(value) || std::abs(value)>1) return false;
    return true;
}

float blackWhiteOffset(float y, const ToneControlsOptions& options) {
    return .20f*(options.blackPoint*(1-smooth(y/.35f)) +
                 options.whitePoint*smooth((y-.65f)/.35f));
}

RGB applyBlackWhite(const RGB& pixel, const ToneControlsOptions& options) {
    if (options.blackPoint == 0 && options.whitePoint == 0) return pixel;
    const float offset = blackWhiteOffset(luminance(pixel),options);
    return bounded(RGB(pixel.r+offset,pixel.g+offset,pixel.b+offset));
}

RGB applyVibrance(const RGB& pixel, const ToneControlsOptions& options) {
    if (options.vibrance == 0) return pixel;
    const RGB& p = pixel;
    const float maximum = std::max({p.r,p.g,p.b});
    const float minimum = std::min({p.r,p.g,p.b});
    const float chroma = maximum-minimum;
    if (chroma == 0) return p;
    const bool inGamut = minimum >= 0 && maximum <= 1;
    if (options.vibrance > 0 && !inGamut) return p;
    const float y = luminance(p);
    float gain;
    if (options.vibrance < 0) gain = 1+options.vibrance;
    else {
        const float saturation = chroma/maximum;
        const float lowSaturation = (1-saturation)*(1-saturation);
        gain = 1+options.vibrance*lowSaturation*(1-.75f*skinMask(p,maximum,chroma,y));
        for (float channel : {p.r,p.g,p.b}) {
            const float difference = channel-y;
            if (difference > 0) gain = std::min(gain,(1-y)/difference);
            else if (difference < 0) gain = std::min(gain,-y/difference);
        }
    }
    if (gain == 1) return p;
    const RGB result(y+(p.r-y)*gain,y+(p.g-y)*gain,y+(p.b-y)*gain);
    return inGamut ? bounded(result) : result;
}

void applyBlackWhite(ImageData& image, const ToneControlsOptions& options) {
    if (options.blackPoint == 0 && options.whitePoint == 0) return;
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            image.pixels[i] = applyBlackWhite(image.pixels[i], options);
        }
    });
}

void applyVibrance(ImageData& image, const ToneControlsOptions& options) {
    if (options.vibrance == 0) return;
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        for (size_t i=first;i<last;++i) image.pixels[i]=applyVibrance(image.pixels[i],options);
    });
}

namespace {
inline float vibranceV5Unroll(float y) noexcept {
    using K = BasicVibranceV5Constants;
    if (y <= 0.0f) return 0.0f;
    if (y >= 1.0f) return K::kWhite;
    const float t = y * K::kT;
    const float denom = K::kOneMinusT + K::kT * (1.0f - y);
    const float arg = (K::kK * t) / denom;
    const float c = std::cbrtf(std::max(arg, 1e-30f));
    return std::min(K::kGray * (c * c), K::kWhite);
}

inline float vibranceV5Recompress(float u) noexcept {
    using K = BasicVibranceV5Constants;
    if (u <= 0.0f) return 0.0f;
    if (u >= K::kWhite) return 1.0f;
    const float u15 = u * std::sqrt(u);
    return std::min((u15 * K::kInvT) / (u15 + K::kC), 1.0f);
}
}

BasicVibranceV5Params basicVibranceV5Params(float amount) noexcept {
    using K = BasicVibranceV5Constants;
    BasicVibranceV5Params p{};
    if (!std::isfinite(amount) || amount == 0.0f) return p;
    const float v = std::clamp(amount, -1.0f, 1.0f);
    const float u = std::abs(v);
    p.active = true;
    if (v < 0.0f) {
        p.positive = false;
        const float u2 = u * u;
        p.coeffA[0] = 1.0f - u * K::kNegR1[0] - u2 * K::kNegR2[0];
        p.coeffA[1] = -u * K::kNegR1[1] - u2 * K::kNegR2[1];
        p.coeffA[2] = -u * K::kNegR1[2] - u2 * K::kNegR2[2];
        p.coeffA[3] = 0.0f;
        p.coeffB[0] = -u * K::kNegG[0];
        p.coeffB[1] = -u * K::kNegG[1];
        p.coeffB[2] = -u * K::kNegG[2];
        p.coeffB[3] = 0.0f;
    } else {
        p.positive = true;
        p.coeffA[0] = u * K::kPosFScale;
        p.coeffA[1] = K::kPosP0 - K::kPosP1 * u;
        p.coeffA[2] = K::kPosP2;
        p.coeffA[3] = K::kPosS1;
        p.coeffB[0] = u * K::kPosG[0];
        p.coeffB[1] = u * K::kPosG[1];
        p.coeffB[2] = u * K::kPosG[2];
        p.coeffB[3] = K::kPosGW;
    }
    return p;
}

RGB basicVibranceV5WithParams(
    const RGB& pixel,
    const BasicVibranceV5Params& params,
    TargetGamut gamut
) noexcept {
    using K = BasicVibranceV5Constants;
    if (!params.active) return pixel;
    if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) || !std::isfinite(pixel.b)) return pixel;
    if (pixel.r == pixel.g && pixel.g == pixel.b) return pixel;
    const bool in01 = pixel.r >= 0.0f && pixel.r <= 1.0f &&
                      pixel.g >= 0.0f && pixel.g <= 1.0f &&
                      pixel.b >= 0.0f && pixel.b <= 1.0f;
    const RGB lin(
        decodeSrgbWorkingTrc(pixel.r),
        decodeSrgbWorkingTrc(pixel.g),
        decodeSrgbWorkingTrc(pixel.b));
    const RGB pp = (gamut == TargetGamut::ProPhotoRGB)
        ? lin
        : applyGamutMat3(lin, targetToProPhotoMatrix(gamut));
    const RGB x(std::max(0.0f, pp.r), std::max(0.0f, pp.g), std::max(0.0f, pp.b));
    const float mx = std::max({x.r, x.g, x.b});
    const float mn = std::min({x.r, x.g, x.b});
    const float span = mx - mn;
    if (!(span > 1e-7f)) return pixel;

    const float V = vibranceV5Unroll(mx);
    const float Vmn = vibranceV5Unroll(mn);
    const float S = std::clamp((V - Vmn) / std::max(V, 1e-9f), 0.0f, 1.0f);
    float r = 1.0f, g = 1.0f;
    if (!params.positive) {
        r = std::max(0.0f, params.coeffA[0] + S * (params.coeffA[1] + S * params.coeffA[2]));
        g = std::exp(S * (params.coeffB[0] + S * (params.coeffB[1] + S * params.coeffB[2])));
    } else {
        float h = 0.0f;
        if (mx == x.r) {
            h = (x.g - x.b) / span;
            if (h < 0.0f) h += 6.0f;
        } else if (mx == x.g) {
            h = (x.b - x.r) / span + 2.0f;
        } else {
            h = (x.r - x.g) / span + 4.0f;
        }
        const float H = h * 60.0f;
        float d = H - K::kPosHueStart + 180.0f;
        d = d - 360.0f * std::floor(d / 360.0f) - 180.0f;
        const float w = (d < 0.0f)
            ? std::clamp(1.0f + d / K::kPosHueLeftWidth, 0.0f, 1.0f)
            : (d <= K::kPosHueFlatSpan
                ? 1.0f
                : std::clamp(1.0f - (d - K::kPosHueFlatSpan) / K::kPosHueRightWidth, 0.0f, 1.0f));
        const float e = encodeSrgbWorkingTrc(std::clamp(mx, 0.0f, 1.0f));
        const float uf = std::max(
            0.0f,
            (1.0f - std::exp(-(e - K::kPosEOffset) / K::kPosEScale)) *
                (1.0f - K::kPosECube * e * e * e) * params.coeffA[0]);
        const float sPow = S > 0.0f ? std::pow(S, K::kPosSExp) : 0.0f;
        const float uC = uf * std::max(0.0f, 1.0f - params.coeffA[3] * S - (1.0f - params.coeffA[3]) * sPow);
        const float P = 1.0f - w * std::clamp(params.coeffA[1] - params.coeffA[2] * S, 0.0f, 1.0f);
        r = 1.0f / std::max(1.0f - uC * P, 0.2f);
        g = std::exp(S * (params.coeffB[0] + S * (params.coeffB[1] + S * params.coeffB[2])) *
                     (1.0f - w * params.coeffB[3]));
    }
    const float Vp = V * g;
    const float Sp = std::clamp(S * r, 0.0f, 1.0f);
    const float mxp = vibranceV5Recompress(Vp);
    const float mnp = vibranceV5Recompress(Vp * (1.0f - Sp));
    const float scale = (mxp - mnp) / span;
    const RGB ppOut(mnp + (x.r - mn) * scale, mnp + (x.g - mn) * scale, mnp + (x.b - mn) * scale);
    RGB linOut = (gamut == TargetGamut::ProPhotoRGB)
        ? ppOut
        : applyGamutMat3(ppOut, proPhotoToTargetMatrix(gamut));
    if (in01) {
        linOut = bounded(linOut);
    }
    RGB out(
        encodeSrgbWorkingTrc(linOut.r),
        encodeSrgbWorkingTrc(linOut.g),
        encodeSrgbWorkingTrc(linOut.b));
    return in01 ? bounded(out) : out;
}

RGB basicVibranceV5(const RGB& pixel, float amount, TargetGamut gamut) {
    if (amount == 0.0f) return pixel;
    return basicVibranceV5WithParams(pixel, basicVibranceV5Params(amount), gamut);
}

void applyBasicVibranceV5(ImageData& image, float amount, TargetGamut gamut) {
    const auto params = basicVibranceV5Params(amount);
    if (!params.active) return;
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            image.pixels[i] = basicVibranceV5WithParams(image.pixels[i], params, gamut);
        }
    });
}
}
