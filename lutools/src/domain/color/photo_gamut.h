#pragma once

#include "codecs/raster/icc_profiles.h"
#include "sony2fuji/common.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace sony2fuji {

enum class TargetGamut {
    sRGB = 0,
    DisplayP3 = 1,
    AdobeRGB = 2,
    ProPhotoRGB = 3
};

struct GamutMatrices {
    float m1[9];
    float m1Inv[9];
};

inline const GamutMatrices& gamutMatricesFor(TargetGamut gamut) noexcept {
    static constexpr GamutMatrices kSrgb{
        {
            0.4122214708f, 0.5363325363f, 0.0514459929f,
            0.2119034982f, 0.6806995451f, 0.1073969566f,
            0.0883024619f, 0.2817188376f, 0.6299787005f
        },
        {
            4.0767416613f, -3.3077115904f,  0.2309699287f,
           -1.2684380041f,  2.6097574007f, -0.3413193963f,
           -0.0041960865f, -0.7034186145f,  1.7076147009f
        }
    };
    static constexpr GamutMatrices kDisplayP3{
        {
            0.4813798544f, 0.4621183697f, 0.0565017758f,
            0.2288319449f, 0.6532168128f, 0.1179512422f,
            0.0839457557f, 0.2241652689f, 0.6918889754f
        },
        {
            3.1277689867f, -2.2571357955f,  0.1293668086f,
           -1.0910090474f,  2.4133317583f, -0.3223227107f,
           -0.0260108132f, -0.5080413257f,  1.5340521389f
        }
    };
    static constexpr GamutMatrices kAdobeRgb{
        {
            0.5764322615f, 0.3699132211f, 0.0536545174f,
            0.2963164739f, 0.5916761266f, 0.1120073994f,
            0.1234782548f, 0.2194986958f, 0.6570230494f
        },
        {
            2.5540368479f, -1.6219762026f,  0.0679393546f,
           -1.2684380041f,  2.6097574007f, -0.3413193963f,
           -0.0562347472f, -0.5670418341f,  1.6232765812f
        }
    };
    static constexpr GamutMatrices kProPhotoRgb{
        {
            0.7154424272f, 0.3527978350f, -0.0682402623f,
            0.2744081529f, 0.6678051474f,  0.0577866996f,
            0.1097832179f, 0.1862005159f,  0.7040162663f
        },
        {
            1.7383710577f, -0.9879649045f,  0.2495938467f,
           -0.7070394029f,  1.9343467487f, -0.2273073456f,
           -0.0840788343f, -0.3575405970f,  1.4416194312f
        }
    };
    switch (gamut) {
        case TargetGamut::DisplayP3: return kDisplayP3;
        case TargetGamut::AdobeRGB: return kAdobeRgb;
        case TargetGamut::ProPhotoRGB: return kProPhotoRgb;
        case TargetGamut::sRGB:
        default: return kSrgb;
    }
}

namespace gamut_detail {

inline float gamutCbrtNonNeg(float x) noexcept {
    return x > 0.0f ? std::cbrtf(x) : 0.0f;
}

inline RGB gamutOklabToLinear(float L, float a, float b, const float m1Inv[9]) noexcept {
    const float l_ = L + 0.3963377774f * a + 0.2158037573f * b;
    const float m_ = L - 0.1055613458f * a - 0.0638541728f * b;
    const float s_ = L - 0.0894841775f * a - 1.2914855480f * b;
    const float l3 = l_ * l_ * l_;
    const float m3 = m_ * m_ * m_;
    const float s3 = s_ * s_ * s_;
    return RGB(
        m1Inv[0] * l3 + m1Inv[1] * m3 + m1Inv[2] * s3,
        m1Inv[3] * l3 + m1Inv[4] * m3 + m1Inv[5] * s3,
        m1Inv[6] * l3 + m1Inv[7] * m3 + m1Inv[8] * s3
    );
}

inline float gamutOkSMax(float ca, float cb, const float m1Inv[9]) noexcept {
    const float kl =  0.3963377774f * ca + 0.2158037573f * cb;
    const float km = -0.1055613458f * ca - 0.0638541728f * cb;
    const float ks = -0.0894841775f * ca - 1.2914855480f * cb;

    float sLms = 4.0f;
    if (kl < -1e-6f) sLms = std::min(sLms, -1.0f / kl);
    if (km < -1e-6f) sLms = std::min(sLms, -1.0f / km);
    if (ks < -1e-6f) sLms = std::min(sLms, -1.0f / ks);

    float sBest = sLms;
    for (int c = 0; c < 3; ++c) {
        const float w0 = m1Inv[c * 3 + 0];
        const float w1 = m1Inv[c * 3 + 1];
        const float w2 = m1Inv[c * 3 + 2];

        const float A = w0 * kl * kl * kl + w1 * km * km * km + w2 * ks * ks * ks;
        const float B = 3.0f * (w0 * kl * kl + w1 * km * km + w2 * ks * ks);
        const float C = 3.0f * (w0 * kl + w1 * km + w2 * ks);

        auto evalF = [&](float sv) noexcept {
            const float al = 1.0f + sv * kl;
            const float am = 1.0f + sv * km;
            const float as = 1.0f + sv * ks;
            return w0 * al * al * al + w1 * am * am * am + w2 * as * as * as;
        };

        float hi = sLms;
        float fHi = evalF(hi);
        const float disc = B * B - 3.0f * A * C;
        if (std::abs(A) > 1e-12f && disc >= 0.0f) {
            const float sq = std::sqrt(disc);
            const float inv3A = 1.0f / (3.0f * A);
            const float sc1 = (-B - sq) * inv3A;
            if (sc1 > 0.0f && sc1 < hi) {
                const float fc = evalF(sc1);
                if (fc <= 0.0f) { hi = sc1; fHi = fc; }
            }
            const float sc2 = (-B + sq) * inv3A;
            if (sc2 > 0.0f && sc2 < hi) {
                const float fc = evalF(sc2);
                if (fc <= 0.0f) { hi = sc2; fHi = fc; }
            }
        }
        if (fHi > 0.0f) continue;

        float lo = 0.0f;
        float s = (C < -1e-6f) ? (-1.0f / C) : (0.5f * hi);
        s = std::clamp(s, 1e-5f, 0.95f * hi);

        for (int iter = 0; iter < 7; ++iter) {
            const float al = 1.0f + s * kl;
            const float am = 1.0f + s * km;
            const float as = 1.0f + s * ks;
            const float f = w0 * al * al * al + w1 * am * am * am + w2 * as * as * as;
            if (std::abs(f) <= 1e-6f) break;
            if (f > 0.0f) lo = s;
            else hi = s;
            const float df = 3.0f * (w0 * kl * al * al + w1 * km * am * am + w2 * ks * as * as);
            const float d2f = 6.0f * (w0 * kl * kl * al + w1 * km * km * am + w2 * ks * ks * as);
            const float denom = df * df - 0.5f * f * d2f;
            float sNew = 0.5f * (lo + hi);
            if (std::abs(denom) > 1e-20f) {
                const float cand = s - (f * df) / denom;
                if (cand > lo && cand < hi) sNew = cand;
            }
            s = sNew;
        }
        if (s < sBest) sBest = s;
    }
    return sBest;
}

}

inline RGB compressSceneGamut(const RGB& p, TargetGamut gamut = TargetGamut::sRGB) noexcept {
    if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b)) {
        return p;
    }
    const float mx = std::max({p.r, p.g, p.b});
    if (mx <= 0.0f) {
        return RGB(0.0f, 0.0f, 0.0f);
    }
    const float mn = std::min({p.r, p.g, p.b});
    if (mn >= 0.0f && (mx - mn) <= 0.50f * mx) {
        return p;
    }

    const GamutMatrices& mat = gamutMatricesFor(gamut);
    const float* m1 = mat.m1;
    const float* m1Inv = mat.m1Inv;

    const float pr = std::max(p.r, 0.0f);
    const float pg = std::max(p.g, 0.0f);
    const float pb = std::max(p.b, 0.0f);

    const float l = m1[0] * p.r + m1[1] * p.g + m1[2] * p.b;
    const float m = m1[3] * p.r + m1[4] * p.g + m1[5] * p.b;
    const float s = m1[6] * p.r + m1[7] * p.g + m1[8] * p.b;

    const float lp = m1[0] * pr + m1[1] * pg + m1[2] * pb;
    const float mp = m1[3] * pr + m1[4] * pg + m1[5] * pb;
    const float sp = m1[6] * pr + m1[7] * pg + m1[8] * pb;

    const float scale = std::max({lp, mp, sp});
    if (!(scale > 0.0f)) {
        return RGB(0.0f, 0.0f, 0.0f);
    }

    constexpr float kT0 = 0.05f;
    constexpr float kT0Sq = kT0 * kT0;
    constexpr float kTwoT0 = 2.0f * kT0;
    auto regLms = [&](float v) noexcept {
        const float t = v / scale;
        const float tr = (t >= kT0) ? t : (kT0Sq / (kTwoT0 - t));
        return scale * tr;
    };

    const float lc = gamut_detail::gamutCbrtNonNeg(regLms(l));
    const float mc = gamut_detail::gamutCbrtNonNeg(regLms(m));
    const float sc = gamut_detail::gamutCbrtNonNeg(regLms(s));

    const float Lreg = 0.2104542553f * lc + 0.7936177850f * mc - 0.0040720468f * sc;
    const float a =    1.9779984951f * lc - 2.4285922050f * mc + 0.4505937099f * sc;
    const float b =    0.0259040371f * lc + 0.7827717662f * mc - 0.8086757660f * sc;

    const float lpc = gamut_detail::gamutCbrtNonNeg(lp);
    const float mpc = gamut_detail::gamutCbrtNonNeg(mp);
    const float spc = gamut_detail::gamutCbrtNonNeg(sp);
    const float Lpos = 0.2104542553f * lpc + 0.7936177850f * mpc - 0.0040720468f * spc;

    constexpr float kUMin = 0.93f;
    constexpr float kOneMinusUMin = 1.0f - kUMin;
    const float LposSafe = std::max(Lpos, 1e-12f);
    const float u = Lreg / LposSafe;
    const float Leff = (u >= 1.0f)
        ? Lreg
        : Lpos * (kUMin + kOneMinusUMin / (1.0f + (1.0f - u) / kOneMinusUMin));

    const float C = std::sqrt(a * a + b * b);
    if (!(C > 1e-7f * std::max(Leff, 1e-12f))) {
        if (mn >= 0.0f) return p;
        const RGB neutral = gamut_detail::gamutOklabToLinear(Leff, 0.0f, 0.0f, m1Inv);
        return RGB(std::max(neutral.r, 0.0f), std::max(neutral.g, 0.0f), std::max(neutral.b, 0.0f));
    }

    const float ca = a / C;
    const float cb = b / C;
    const float sMax = gamut_detail::gamutOkSMax(ca, cb, m1Inv);
    const float denom = std::max(Leff * sMax, 1e-12f);
    const float r = C / denom;

    constexpr float kTh = 0.90f;
    constexpr float kOneMinusTh = 1.0f - kTh;
    if (mn >= 0.0f && r <= kTh) {
        return p;
    }

    const float rEff = std::max(r, kTh);
    const float uR = std::min((rEff - kTh) / kOneMinusTh, 1e6f);
    const float q = gamut_detail::gamutCbrtNonNeg(1.0f + uR * std::sqrt(uR));
    const float rNew = kTh + kOneMinusTh * (uR / (q * q));
    const float cNew = rNew * Leff * sMax;

    const RGB mapped = gamut_detail::gamutOklabToLinear(Leff, cNew * ca, cNew * cb, m1Inv);
    return RGB(std::max(mapped.r, 0.0f), std::max(mapped.g, 0.0f), std::max(mapped.b, 0.0f));
}

inline RGB preEncodeGamutMap(const RGB& p, TargetGamut gamut = TargetGamut::sRGB) noexcept {
    (void)gamut;
    auto clamp01 = [](float v) noexcept {
        if (!(v > 0.0f)) return 0.0f;
        return v >= 1.0f ? 1.0f : v;
    };
    return RGB(clamp01(p.r), clamp01(p.g), clamp01(p.b));
}

inline TargetGamut targetGamutFromExportColorSpace(ExportColorSpace cs) noexcept {
    switch (cs) {
        case ExportColorSpace::DisplayP3: return TargetGamut::DisplayP3;
        case ExportColorSpace::AdobeRGB: return TargetGamut::AdobeRGB;
        case ExportColorSpace::ProPhotoRGB: return TargetGamut::ProPhotoRGB;
        case ExportColorSpace::sRGB:
        default:
            return TargetGamut::sRGB;
    }
}

inline ExportColorSpace exportColorSpaceFromTargetGamut(TargetGamut gamut) noexcept {
    switch (gamut) {
        case TargetGamut::DisplayP3: return ExportColorSpace::DisplayP3;
        case TargetGamut::AdobeRGB: return ExportColorSpace::AdobeRGB;
        case TargetGamut::ProPhotoRGB: return ExportColorSpace::ProPhotoRGB;
        case TargetGamut::sRGB:
        default:
            return ExportColorSpace::sRGB;
    }
}

using GamutMat3 = std::array<std::array<float, 3>, 3>;

inline const GamutMat3& srgbToTargetMatrix(TargetGamut gamut) noexcept {
    static constexpr GamutMat3 kSrgb{{
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}
    }};
    static constexpr GamutMat3 kDisplayP3{{
        {0.822594106f, 0.177525222f, -0.000119479f},
        {0.033199582f, 0.966767907f, 0.000032819f},
        {0.017089067f, 0.072411507f, 0.910499394f}
    }};
    static constexpr GamutMat3 kAdobeRgb{{
        {0.715162575f, 0.284837186f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.041170489f, 0.958829522f}
    }};
    static constexpr GamutMat3 kProPhotoRgb{{
        {0.529345930f, 0.330072820f, 0.140581265f},
        {0.098374397f, 0.873461008f, 0.028164698f},
        {0.016883194f, 0.117672488f, 0.865444303f}
    }};
    switch (gamut) {
        case TargetGamut::DisplayP3: return kDisplayP3;
        case TargetGamut::AdobeRGB: return kAdobeRgb;
        case TargetGamut::ProPhotoRGB: return kProPhotoRgb;
        case TargetGamut::sRGB:
        default:
            return kSrgb;
    }
}

inline const GamutMat3& targetToSrgbMatrix(TargetGamut gamut) noexcept {
    static constexpr GamutMat3 kSrgb{{
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}
    }};
    static constexpr GamutMat3 kDisplayP3{{
        {1.224740028f, -0.224908710f, 0.000168768f},
        {-0.042057820f, 1.042100787f, -0.000043081f},
        {-0.019642184f, -0.078656398f, 1.098298669f}
    }};
    static constexpr GamutMat3 kAdobeRgb{{
        {1.398283362f, -0.398283184f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, -0.042938285f, 1.042938232f}
    }};
    static constexpr GamutMat3 kProPhotoRgb{{
        {2.034076452f, -0.727334321f, -0.306741774f},
        {-0.228813529f, 1.231730223f, -0.002916921f},
        {-0.008569776f, -0.153286621f, 1.161856651f}
    }};
    switch (gamut) {
        case TargetGamut::DisplayP3: return kDisplayP3;
        case TargetGamut::AdobeRGB: return kAdobeRgb;
        case TargetGamut::ProPhotoRGB: return kProPhotoRgb;
        case TargetGamut::sRGB:
        default:
            return kSrgb;
    }
}

inline RGB applyGamutMat3(const RGB& p, const GamutMat3& m) noexcept {
    return RGB(
        m[0][0] * p.r + m[0][1] * p.g + m[0][2] * p.b,
        m[1][0] * p.r + m[1][1] * p.g + m[1][2] * p.b,
        m[2][0] * p.r + m[2][1] * p.g + m[2][2] * p.b
    );
}

inline GamutMat3 mulGamutMat3(const GamutMat3& a, const GamutMat3& b) noexcept {
    GamutMat3 out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            double acc = 0.0;
            for (int k = 0; k < 3; ++k) {
                acc += static_cast<double>(a[r][k]) * static_cast<double>(b[k][c]);
            }
            out[r][c] = static_cast<float>(acc);
        }
    }
    return out;
}

inline const GamutMat3& targetToProPhotoMatrix(TargetGamut gamut) noexcept {
    static constexpr GamutMat3 kIdentity{{
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}
    }};
    static const GamutMat3 kP3ToProPhoto =
        mulGamutMat3(srgbToTargetMatrix(TargetGamut::ProPhotoRGB), targetToSrgbMatrix(TargetGamut::DisplayP3));
    static const GamutMat3 kAdobeToProPhoto =
        mulGamutMat3(srgbToTargetMatrix(TargetGamut::ProPhotoRGB), targetToSrgbMatrix(TargetGamut::AdobeRGB));
    switch (gamut) {
        case TargetGamut::DisplayP3: return kP3ToProPhoto;
        case TargetGamut::AdobeRGB: return kAdobeToProPhoto;
        case TargetGamut::ProPhotoRGB: return kIdentity;
        case TargetGamut::sRGB:
        default:
            return srgbToTargetMatrix(TargetGamut::ProPhotoRGB);
    }
}

inline const GamutMat3& proPhotoToTargetMatrix(TargetGamut gamut) noexcept {
    static constexpr GamutMat3 kIdentity{{
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}
    }};
    static const GamutMat3 kProPhotoToP3 =
        mulGamutMat3(srgbToTargetMatrix(TargetGamut::DisplayP3), targetToSrgbMatrix(TargetGamut::ProPhotoRGB));
    static const GamutMat3 kProPhotoToAdobe =
        mulGamutMat3(srgbToTargetMatrix(TargetGamut::AdobeRGB), targetToSrgbMatrix(TargetGamut::ProPhotoRGB));
    switch (gamut) {
        case TargetGamut::DisplayP3: return kProPhotoToP3;
        case TargetGamut::AdobeRGB: return kProPhotoToAdobe;
        case TargetGamut::ProPhotoRGB: return kIdentity;
        case TargetGamut::sRGB:
        default:
            return targetToSrgbMatrix(TargetGamut::ProPhotoRGB);
    }
}

inline std::array<float, 3> targetGamutLumaCoeffs(TargetGamut gamut) noexcept {
    switch (gamut) {
        case TargetGamut::DisplayP3: return {0.2289746f, 0.6917385f, 0.0792869f};
        case TargetGamut::AdobeRGB: return {0.2973610f, 0.6273550f, 0.0752840f};
        case TargetGamut::ProPhotoRGB: return {0.2880402f, 0.7118741f, 0.0000857f};
        case TargetGamut::sRGB:
        default:
            return {0.2126f, 0.7152f, 0.0722f};
    }
}

inline GamutMat3 targetGamutToXyzD65NormMatrix(TargetGamut gamut) noexcept {
    static constexpr GamutMat3 kSrgbToXyzNorm{{
        {0.412453f / 0.950456f, 0.357580f / 0.950456f, 0.180423f / 0.950456f},
        {0.212671f, 0.715160f, 0.072169f},
        {0.019334f / 1.088754f, 0.119193f / 1.088754f, 0.950227f / 1.088754f}
    }};
    if (gamut == TargetGamut::sRGB) {
        return kSrgbToXyzNorm;
    }
    return mulGamutMat3(kSrgbToXyzNorm, targetToSrgbMatrix(gamut));
}

inline GamutMat3 xyzD65NormToTargetGamutMatrix(TargetGamut gamut) noexcept {
    static constexpr GamutMat3 kXyzNormToSrgb{{
        {3.240479f * 0.950456f, -1.537150f, -0.498535f * 1.088754f},
        {-0.969256f * 0.950456f, 1.875991f, 0.041556f * 1.088754f},
        {0.055648f * 0.950456f, -0.204043f, 1.057311f * 1.088754f}
    }};
    if (gamut == TargetGamut::sRGB) {
        return kXyzNormToSrgb;
    }
    return mulGamutMat3(srgbToTargetMatrix(gamut), kXyzNormToSrgb);
}

inline float decodeSrgbWorkingTrc(float v) noexcept {
    if (!std::isfinite(v)) return 0.0f;
    const float a = std::abs(v);
    const float lin = (a <= 0.04045f) ? (a / 12.92f) : std::pow((a + 0.055f) / 1.055f, 2.4f);
    return v < 0.0f ? -lin : lin;
}

inline float encodeSrgbWorkingTrc(float v) noexcept {
    if (!std::isfinite(v)) return 0.0f;
    const float a = std::abs(v);
    const float enc = (a <= 0.0031308f) ? (a * 12.92f) : (1.055f * std::pow(a, 1.0f / 2.4f) - 0.055f);
    return v < 0.0f ? -enc : enc;
}

inline float encodeTargetTrc(float linear, TargetGamut gamut) noexcept {
    if (!(linear > 0.0f)) return 0.0f;
    const float clamped = linear >= 1.0f ? 1.0f : linear;
    switch (gamut) {
        case TargetGamut::AdobeRGB:
            return std::pow(clamped, 256.0f / 563.0f);
        case TargetGamut::ProPhotoRGB:
            return clamped < (1.0f / 512.0f) ? (16.0f * clamped) : std::pow(clamped, 1.0f / 1.8f);
        case TargetGamut::sRGB:
        case TargetGamut::DisplayP3:
        default:
            return clamped <= 0.0031308f ? (12.92f * clamped) : (1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f);
    }
}

inline float decodeTargetTrc(float encoded, TargetGamut gamut) noexcept {
    if (!(encoded > 0.0f)) return 0.0f;
    const float clamped = encoded >= 1.0f ? 1.0f : encoded;
    switch (gamut) {
        case TargetGamut::AdobeRGB:
            return std::pow(clamped, 563.0f / 256.0f);
        case TargetGamut::ProPhotoRGB:
            return clamped < (16.0f / 512.0f) ? (clamped / 16.0f) : std::pow(clamped, 1.8f);
        case TargetGamut::sRGB:
        case TargetGamut::DisplayP3:
        default:
            return clamped <= 0.04045f ? (clamped / 12.92f) : std::pow((clamped + 0.055f) / 1.055f, 2.4f);
    }
}

inline void applyTargetEncodeFromWorkingSrgb(ImageData& image, ExportColorSpace cs) noexcept {
    if (cs == ExportColorSpace::sRGB) {
        return;
    }
    const TargetGamut gamut = targetGamutFromExportColorSpace(cs);
    if (gamut == TargetGamut::DisplayP3) {
        for (auto& px : image.pixels) {
            auto clamp01 = [](float v) noexcept {
                if (!(v > 0.0f)) return 0.0f;
                return v >= 1.0f ? 1.0f : v;
            };
            px.r = clamp01(px.r);
            px.g = clamp01(px.g);
            px.b = clamp01(px.b);
        }
        return;
    }
    for (auto& px : image.pixels) {
        const RGB lin(
            decodeSrgbWorkingTrc(px.r),
            decodeSrgbWorkingTrc(px.g),
            decodeSrgbWorkingTrc(px.b)
        );
        const RGB mapped = preEncodeGamutMap(lin, gamut);
        px.r = encodeTargetTrc(mapped.r, gamut);
        px.g = encodeTargetTrc(mapped.g, gamut);
        px.b = encodeTargetTrc(mapped.b, gamut);
    }
}

}
