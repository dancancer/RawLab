#pragma once

#include "backends/gpu/common/photo_log_shader.h"
#include <string>

namespace sony2fuji {

// ADR-2026-12-11 D-2 #1 (OkLCh_LMSReg(th=0.90, p=1.5, u_min=0.93, t0=0.05)) & D-2 #2
// (preEncodeGamutMap = per-channel [0, 1] clip for sRGB), parameterized by target-gamut
// matrices (D-6). Single shared shader body across Metal, GLES 3.10, and D3D11 HLSL.
inline std::string photoGamutShader(ShaderDialect dialect) {
    std::string prefix;
    if (dialect == ShaderDialect::Glsl) {
        prefix = R"glsl(
#define GM_FN
#define GM_LOOP
#define GM_V3 vec3
#define GM_V3C(a, b, c) vec3((a), (b), (c))
#define GM_ISFINITE3(v) (abs((v).x) <= 3.4e38 && abs((v).y) <= 3.4e38 && abs((v).z) <= 3.4e38)
)glsl";
    } else if (dialect == ShaderDialect::Metal) {
        prefix = R"metal(
#define GM_FN inline
#define GM_LOOP
#define GM_V3 float3
#define GM_V3C(a, b, c) float3((a), (b), (c))
#define GM_ISFINITE3(v) all(isfinite(v))
)metal";
    } else {
        prefix = R"hlsl(
#define GM_FN
#define GM_LOOP [loop]
#define GM_V3 float3
#define GM_V3C(a, b, c) float3((a), (b), (c))
#define GM_ISFINITE3(v) all(isfinite(v))
)hlsl";
    }

    return prefix + R"shader(
GM_FN float gmCbrtNonNeg(float val) {
    if (!(val > 0.0)) return 0.0;
    float y = pow(val, 0.333333343);
    float y2 = y * y;
    if (y2 > 1e-30) {
        y = y - (y2 * y - val) / (3.0 * y2);
    }
    return y;
}

GM_FN GM_V3 gmOklabToTargetRgb(
    float Lval, float aval, float bval,
    GM_V3 invR0, GM_V3 invR1, GM_V3 invR2
) {
    float lc = Lval + 0.3963377774 * aval + 0.2158037573 * bval;
    float mc = Lval - 0.1055613458 * aval - 0.0638541728 * bval;
    float sc = Lval - 0.0894841775 * aval - 1.2914855480 * bval;
    GM_V3 lms3 = GM_V3C(lc * lc * lc, mc * mc * mc, sc * sc * sc);
    return GM_V3C(dot(invR0, lms3), dot(invR1, lms3), dot(invR2, lms3));
}

GM_FN float gmCubicChannelRoot(
    GM_V3 rowW, float kl, float km, float ks, float sLms
) {
    float w0 = rowW.x;
    float w1 = rowW.y;
    float w2 = rowW.z;
    float cA = w0 * kl * kl * kl + w1 * km * km * km + w2 * ks * ks * ks;
    float cB = 3.0 * (w0 * kl * kl + w1 * km * km + w2 * ks * ks);
    float cC = 3.0 * (w0 * kl + w1 * km + w2 * ks);

    float hi = sLms;
    float alH = 1.0 + hi * kl;
    float amH = 1.0 + hi * km;
    float asH = 1.0 + hi * ks;
    float fHi = w0 * alH * alH * alH + w1 * amH * amH * amH + w2 * asH * asH * asH;

    float disc = cB * cB - 3.0 * cA * cC;
    if (abs(cA) > 1e-12 && disc >= 0.0) {
        float sq = (disc > 0.0) ? sqrt(disc) : 0.0;
        float inv3A = 1.0 / (3.0 * cA);
        float sc1 = (-cB - sq) * inv3A;
        if (sc1 > 0.0 && sc1 < hi) {
            float a1 = 1.0 + sc1 * kl;
            float m1 = 1.0 + sc1 * km;
            float s1 = 1.0 + sc1 * ks;
            float fc1 = w0 * a1 * a1 * a1 + w1 * m1 * m1 * m1 + w2 * s1 * s1 * s1;
            if (fc1 <= 0.0) { hi = sc1; fHi = fc1; }
        }
        float sc2 = (-cB + sq) * inv3A;
        if (sc2 > 0.0 && sc2 < hi) {
            float a2 = 1.0 + sc2 * kl;
            float m2 = 1.0 + sc2 * km;
            float s2 = 1.0 + sc2 * ks;
            float fc2 = w0 * a2 * a2 * a2 + w1 * m2 * m2 * m2 + w2 * s2 * s2 * s2;
            if (fc2 <= 0.0) { hi = sc2; fHi = fc2; }
        }
    }
    if (fHi > 0.0) return sLms;

    float lo = 0.0;
    float sCur = (cC < -1e-6) ? (-1.0 / cC) : (0.5 * hi);
    sCur = clamp(sCur, 1e-5, 0.95 * hi);

    GM_LOOP
    for (int iter = 0; iter < 7; ++iter) {
        float al = 1.0 + sCur * kl;
        float am = 1.0 + sCur * km;
        float as = 1.0 + sCur * ks;
        float fVal = w0 * al * al * al + w1 * am * am * am + w2 * as * as * as;
        if (abs(fVal) <= 1e-6) break;
        if (fVal > 0.0) lo = sCur;
        else hi = sCur;
        float df = 3.0 * (w0 * kl * al * al + w1 * km * am * am + w2 * ks * as * as);
        float d2f = 6.0 * (w0 * kl * kl * al + w1 * km * km * am + w2 * ks * ks * as);
        float denom = df * df - 0.5 * fVal * d2f;
        float sNext = 0.5 * (lo + hi);
        if (abs(denom) > 1e-20) {
            float cand = sCur - (fVal * df) / denom;
            if (cand > lo && cand < hi) sNext = cand;
        }
        sCur = sNext;
    }
    return sCur;
}

GM_FN float gmOkSMax(
    float ca, float cb,
    GM_V3 invR0, GM_V3 invR1, GM_V3 invR2
) {
    float kl =  0.3963377774 * ca + 0.2158037573 * cb;
    float km = -0.1055613458 * ca - 0.0638541728 * cb;
    float ks = -0.0894841775 * ca - 1.2914855480 * cb;

    float sLms = 4.0;
    if (kl < -1e-6) sLms = min(sLms, -1.0 / kl);
    if (km < -1e-6) sLms = min(sLms, -1.0 / km);
    if (ks < -1e-6) sLms = min(sLms, -1.0 / ks);

    float sMin = sLms;
    GM_LOOP
    for (int ch = 0; ch < 3; ++ch) {
        GM_V3 rowW = (ch == 0) ? invR0 : ((ch == 1) ? invR1 : invR2);
        sMin = min(sMin, gmCubicChannelRoot(rowW, kl, km, ks, sLms));
    }
    return sMin;
}

GM_FN GM_V3 gmCompressSceneWithM1(
    GM_V3 col,
    GM_V3 m1R0, GM_V3 m1R1, GM_V3 m1R2,
    GM_V3 invR0, GM_V3 invR1, GM_V3 invR2
) {
    if (!GM_ISFINITE3(col)) return col;
    float mx = max(col.x, max(col.y, col.z));
    if (mx <= 0.0) return GM_V3C(0.0, 0.0, 0.0);
    float mn = min(col.x, min(col.y, col.z));
    if (mn >= 0.0 && (mx - mn) <= 0.50 * mx) return col;

    GM_V3 posCol = max(col, GM_V3C(0.0, 0.0, 0.0));
    float lVal = dot(m1R0, col);
    float mVal = dot(m1R1, col);
    float sVal = dot(m1R2, col);
    float lp = dot(m1R0, posCol);
    float mp = dot(m1R1, posCol);
    float sp = dot(m1R2, posCol);

    float scale = max(lp, max(mp, sp));
    if (!(scale > 0.0)) return GM_V3C(0.0, 0.0, 0.0);

    float tl = lVal / scale;
    float tm = mVal / scale;
    float ts = sVal / scale;
    float rl = (tl >= 0.05) ? tl : (0.0025 / (0.10 - tl));
    float rm = (tm >= 0.05) ? tm : (0.0025 / (0.10 - tm));
    float rs = (ts >= 0.05) ? ts : (0.0025 / (0.10 - ts));

    float lc = gmCbrtNonNeg(scale * rl);
    float mc = gmCbrtNonNeg(scale * rm);
    float sc = gmCbrtNonNeg(scale * rs);

    float Lreg = 0.2104542553 * lc + 0.7936177850 * mc - 0.0040720468 * sc;
    float aval = 1.9779984951 * lc - 2.4285922050 * mc + 0.4505937099 * sc;
    float bval = 0.0259040371 * lc + 0.7827717662 * mc - 0.8086757660 * sc;

    float lpc = gmCbrtNonNeg(lp);
    float mpc = gmCbrtNonNeg(mp);
    float spc = gmCbrtNonNeg(sp);
    float Lpos = 0.2104542553 * lpc + 0.7936177850 * mpc - 0.0040720468 * spc;

    float uL = Lreg / max(Lpos, 1e-12);
    float Leff = (uL >= 1.0)
        ? Lreg
        : Lpos * (0.93 + 0.07 / (1.0 + (1.0 - uL) / 0.07));

    float chromaSq = aval * aval + bval * bval;
    float chroma = (chromaSq > 0.0) ? sqrt(chromaSq) : 0.0;
    if (!(chroma > 1e-7 * max(Leff, 1e-12))) {
        if (mn >= 0.0) return col;
        GM_V3 grayRgb = gmOklabToTargetRgb(Leff, 0.0, 0.0, invR0, invR1, invR2);
        return max(grayRgb, GM_V3C(0.0, 0.0, 0.0));
    }

    float ca = aval / chroma;
    float cb = bval / chroma;
    float sMax = gmOkSMax(ca, cb, invR0, invR1, invR2);
    float ratio = chroma / max(Leff * sMax, 1e-12);

    if (mn >= 0.0 && ratio <= 0.90) return col;

    float rNew = 0.90;
    if (ratio > 0.90) {
        float uR = min((ratio - 0.90) / 0.10, 1e6);
        float q = gmCbrtNonNeg(1.0 + uR * sqrt(uR));
        rNew = 0.90 + 0.10 * (uR / (q * q));
    }
    float cNew = rNew * Leff * sMax;

    GM_V3 mapped = gmOklabToTargetRgb(Leff, cNew * ca, cNew * cb, invR0, invR1, invR2);
    return max(mapped, GM_V3C(0.0, 0.0, 0.0));
}

GM_FN GM_V3 gmCompressSceneSrgb(GM_V3 col) {
    return gmCompressSceneWithM1(
        col,
        GM_V3C(0.4122214708,  0.5363325363,  0.0514459929),
        GM_V3C(0.2119034982,  0.6806995451,  0.1073969566),
        GM_V3C(0.0883024619,  0.2817188376,  0.6299787005),
        GM_V3C( 4.0767416613, -3.3077115904,  0.2309699287),
        GM_V3C(-1.2684380041,  2.6097574007, -0.3413193963),
        GM_V3C(-0.0041960865, -0.7034186145,  1.7076147009)
    );
}

GM_FN GM_V3 gmCompressSceneForGamut(GM_V3 col, uint targetGamut) {
    GM_V3 m1R0 = GM_V3C(0.4122214708,  0.5363325363,  0.0514459929);
    GM_V3 m1R1 = GM_V3C(0.2119034982,  0.6806995451,  0.1073969566);
    GM_V3 m1R2 = GM_V3C(0.0883024619,  0.2817188376,  0.6299787005);
    GM_V3 invR0 = GM_V3C( 4.0767416613, -3.3077115904,  0.2309699287);
    GM_V3 invR1 = GM_V3C(-1.2684380041,  2.6097574007, -0.3413193963);
    GM_V3 invR2 = GM_V3C(-0.0041960865, -0.7034186145,  1.7076147009);
    if (targetGamut == 1u) {
        m1R0 = GM_V3C(0.4813798544, 0.4621183697, 0.0565017758);
        m1R1 = GM_V3C(0.2288319449, 0.6532168128, 0.1179512422);
        m1R2 = GM_V3C(0.0839457557, 0.2241652689, 0.6918889754);
        invR0 = GM_V3C( 3.1277689867, -2.2571357955,  0.1293668086);
        invR1 = GM_V3C(-1.0910090474,  2.4133317583, -0.3223227107);
        invR2 = GM_V3C(-0.0260108132, -0.5080413257,  1.5340521389);
    } else if (targetGamut == 2u) {
        m1R0 = GM_V3C(0.5764322615, 0.3699132211, 0.0536545174);
        m1R1 = GM_V3C(0.2963164739, 0.5916761266, 0.1120073994);
        m1R2 = GM_V3C(0.1234782548, 0.2194986958, 0.6570230494);
        invR0 = GM_V3C( 2.5540368479, -1.6219762026,  0.0679393546);
        invR1 = GM_V3C(-1.2684380041,  2.6097574007, -0.3413193963);
        invR2 = GM_V3C(-0.0562347472, -0.5670418341,  1.6232765812);
    } else if (targetGamut == 3u) {
        m1R0 = GM_V3C(0.7154424272, 0.3527978350, -0.0682402623);
        m1R1 = GM_V3C(0.2744081529, 0.6678051474,  0.0577866996);
        m1R2 = GM_V3C(0.1097832179, 0.1862005159,  0.7040162663);
        invR0 = GM_V3C( 1.7383710577, -0.9879649045,  0.2495938467);
        invR1 = GM_V3C(-0.7070394029,  1.9343467487, -0.2273073456);
        invR2 = GM_V3C(-0.0840788343, -0.3575405970,  1.4416194312);
    }
    return gmCompressSceneWithM1(col, m1R0, m1R1, m1R2, invR0, invR1, invR2);
}

GM_FN GM_V3 gmLinearSrgbToTarget(GM_V3 col, uint targetGamut) {
    if (targetGamut == 1u) {
        return GM_V3C(
            0.822594106 * col.x + 0.177525222 * col.y - 0.000119479 * col.z,
            0.033199582 * col.x + 0.966767907 * col.y + 0.000032819 * col.z,
            0.017089067 * col.x + 0.072411507 * col.y + 0.910499394 * col.z
        );
    }
    if (targetGamut == 2u) {
        return GM_V3C(
            0.715162575 * col.x + 0.284837186 * col.y,
            col.y,
            0.041170489 * col.y + 0.958829522 * col.z
        );
    }
    if (targetGamut == 3u) {
        return GM_V3C(
            0.529345930 * col.x + 0.330072820 * col.y + 0.140581265 * col.z,
            0.098374397 * col.x + 0.873461008 * col.y + 0.028164698 * col.z,
            0.016883194 * col.x + 0.117672488 * col.y + 0.865444303 * col.z
        );
    }
    return col;
}

GM_FN GM_V3 gmTargetGamutLuma(uint targetGamut) {
    if (targetGamut == 1u) return GM_V3C(0.2289746, 0.6917385, 0.0792869);
    if (targetGamut == 2u) return GM_V3C(0.2973610, 0.6273550, 0.0752840);
    if (targetGamut == 3u) return GM_V3C(0.2880402, 0.7118741, 0.0000857);
    return GM_V3C(0.2126, 0.7152, 0.0722);
}

GM_FN GM_V3 gmPreEncodeSrgb(GM_V3 col) {
    return clamp(col, GM_V3C(0.0, 0.0, 0.0), GM_V3C(1.0, 1.0, 1.0));
}

GM_FN GM_V3 gmPreEncodeForGamut(GM_V3 col, uint targetGamut) {
    return gmPreEncodeSrgb(col);
}
)shader" + R"undef(
#undef GM_FN
#undef GM_LOOP
#undef GM_V3
#undef GM_V3C
#undef GM_ISFINITE3
)undef";
}

} // namespace sony2fuji
