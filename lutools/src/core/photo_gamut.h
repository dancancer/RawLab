#pragma once

#include "sony2fuji/common.h"
#include <algorithm>
#include <cmath>

namespace sony2fuji {

// ADR-2026-12-11 D-6: Both scene-side gamut compression (D-2 #1) and pre-encode
// mapping (D-2 #2) are parameterized by target gamut so #782 can switch target
// primaries without rewriting either algorithm.
enum class TargetGamut {
    sRGB = 0,
    DisplayP3 = 1,
    AdobeRGB = 2,
    ProPhotoRGB = 3
};

struct GamutMatrices {
    float m1[9];    // target linear RGB -> Oklab LMS
    float m1Inv[9]; // Oklab LMS -> target linear RGB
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

namespace detail {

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

// Exact lower gamut cone boundary ratio s_max(h) = C_max / L where min(targetRGB) = 0.
// Solves the 3 scalar cubics f_c(s) = w0*(1+s*kl)^3 + w1*(1+s*km)^3 + w2*(1+s*ks)^3 = 0
// over (0, s_lms] via exact critical-point bracketing + 7-step Halley.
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

} // namespace detail

// ADR-2026-12-11 D-2 #1 (FrontEndV4): OkLCh_LMSReg(th=0.90, p=1.5, u_min=0.93, t0=0.05).
// Strictly bit-identical outside compression zone (min >= 0 && r <= 0.90), C1 continuous
// at r = 0.90 and across Y = 0, and maps all finite inputs into target RGB >= 0.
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

    const float lc = detail::gamutCbrtNonNeg(regLms(l));
    const float mc = detail::gamutCbrtNonNeg(regLms(m));
    const float sc = detail::gamutCbrtNonNeg(regLms(s));

    const float Lreg = 0.2104542553f * lc + 0.7936177850f * mc - 0.0040720468f * sc;
    const float a =    1.9779984951f * lc - 2.4285922050f * mc + 0.4505937099f * sc;
    const float b =    0.0259040371f * lc + 0.7827717662f * mc - 0.8086757660f * sc;

    const float lpc = detail::gamutCbrtNonNeg(lp);
    const float mpc = detail::gamutCbrtNonNeg(mp);
    const float spc = detail::gamutCbrtNonNeg(sp);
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
        const RGB neutral = detail::gamutOklabToLinear(Leff, 0.0f, 0.0f, m1Inv);
        return RGB(std::max(neutral.r, 0.0f), std::max(neutral.g, 0.0f), std::max(neutral.b, 0.0f));
    }

    const float ca = a / C;
    const float cb = b / C;
    const float sMax = detail::gamutOkSMax(ca, cb, m1Inv);
    const float denom = std::max(Leff * sMax, 1e-12f);
    const float r = C / denom;

    constexpr float kTh = 0.90f;
    constexpr float kOneMinusTh = 1.0f - kTh;
    if (mn >= 0.0f && r <= kTh) {
        return p;
    }

    const float rEff = std::max(r, kTh);
    const float uR = std::min((rEff - kTh) / kOneMinusTh, 1e6f);
    // rNew = th + (1 - th) * uR / (1 + uR^1.5)^(2/3)
    const float q = detail::gamutCbrtNonNeg(1.0f + uR * std::sqrt(uR));
    const float rNew = kTh + kOneMinusTh * (uR / (q * q));
    const float cNew = rNew * Leff * sMax;

    const RGB mapped = detail::gamutOklabToLinear(Leff, cNew * ca, cNew * cb, m1Inv);
    return RGB(std::max(mapped.r, 0.0f), std::max(mapped.g, 0.0f), std::max(mapped.b, 0.0f));
}

// ADR-2026-12-11 D-2 #2: Pre-encode gamut mapping (sRGB retains per-channel [0, 1] clip
// per Step 3b validation; parameterized by TargetGamut for #782).
inline RGB preEncodeGamutMap(const RGB& p, TargetGamut gamut = TargetGamut::sRGB) noexcept {
    (void)gamut;
    auto clamp01 = [](float v) noexcept {
        if (!(v > 0.0f)) return 0.0f;
        return v >= 1.0f ? 1.0f : v;
    };
    return RGB(clamp01(p.r), clamp01(p.g), clamp01(p.b));
}

} // namespace sony2fuji
