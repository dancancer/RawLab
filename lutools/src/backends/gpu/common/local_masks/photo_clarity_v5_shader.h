#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/effects/photo_clarity_v5.h"

#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace sony2fuji {

// Shared BasicV5 clarity pixel-eval shader snippet (dialect-agnostic: MSL/GLSL/HLSL).
// Reuses prefix+"DehazeV5Decode3", prefix+"DehazeV5Encode3", prefix+"DehazeV5ToPP",
// prefix+"DehazeV5FromPP" already emitted by photoDehazeV5ShaderBody().
inline std::string photoClarityV5EvalShaderBody(
    const char* prefix,
    const char* fnQual,
    const char* vec3Type,
    const char* vec3Ctor
) {
    using K = ClarityV5Constants;
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::fixed << std::setprecision(9);
    const std::string p(prefix), q(fnQual), v(vec3Type), vc(vec3Ctor);
    ss << "\n" << q << "float " << p << "ClarityV5Unroll1(float y) {\n"
       << "    float yc = clamp(y, 0.0, 1.0);\n"
       << "    float arg = max((" << (K::kK * K::kT) << " * yc) / (" << K::kOneMinusT << " + " << K::kT << " * (1.0 - yc)), 1e-30);\n"
       << "    return min(" << K::kGray << " * exp2(0.666666667 * log2(arg)), " << K::kWhite << ");\n"
       << "}\n"
       << q << v << " " << p << "V5ProPhotoEffect(" << v << " enc, uint mode, uint gamut, float p0, float p1, float p2, float p3, float p4, float p5, " << v << " air, bool isNeg) {\n"
       << "    " << v << " z3 = " << vc << "(0.0, 0.0, 0.0), o3 = " << vc << "(1.0, 1.0, 1.0), w3 = " << vc << "(" << K::kWhite << ", " << K::kWhite << ", " << K::kWhite << ");\n"
       << "    bool bounded = (enc.x >= 0.0 && enc.x <= 1.0 && enc.y >= 0.0 && enc.y <= 1.0 && enc.z >= 0.0 && enc.z <= 1.0);\n"
       << "    " << v << " lin = " << p << "DehazeV5Decode3(enc);\n"
       << "    " << v << " ppLin = max(" << p << "DehazeV5ToPP(lin, gamut), z3);\n"
       << "    " << v << " ppOut;\n"
       << "    if (mode == 0u) {\n"
       << "        " << v << " pp = " << p << "DehazeV5Encode3(ppLin);\n"
       << "        float h = clamp(p0 * (0.288 * pp.x + 0.712 * pp.y) + p1, 0.0, 1.0);\n"
       << "        float t = max(1.0 - p2 * pow(max(h, 1e-6), p3), 0.06);\n"
       << "        float k = isNeg ? t : (1.0 / t);\n"
       << "        ppOut = " << p << "DehazeV5Decode3(max(air + (pp - air) * k, z3));\n"
       << "    } else {\n"
       << "        " << v << " ppc = min(ppLin, o3);\n"
       << "        " << v << " arg = max((" << (K::kK * K::kT) << " * ppc) / (" << vc << "(" << K::kOneMinusT << ", " << K::kOneMinusT << ", " << K::kOneMinusT << ") + " << K::kT << " * (o3 - ppc)), " << vc << "(1e-30, 1e-30, 1e-30));\n"
       << "        " << v << " u = min(" << K::kGray << " * exp2(0.666666667 * log2(arg)), w3);\n"
       << "        " << v << " d3 = " << vc << "(" << K::kOffsetD << ", " << K::kOffsetD << ", " << K::kOffsetD << ");\n"
       << "        " << v << " up;\n"
       << "        if (mode == 1u) {\n"
       << "            float y = 0.288 * ppLin.x + 0.712 * ppLin.y;\n"
       << "            float Ly = log2((" << p << "ClarityV5Unroll1(y) + " << K::kOffsetD << ") * " << (1.0f / K::kGray) << ");\n"
       << "            float dL;\n"
       << "            if (!isNeg) {\n"
       << "                dL = p3 * (p0 * Ly + p1);\n"
       << "            } else {\n"
       << "                float yc = clamp(y, 0.0, 1.0);\n"
       << "                float e = (yc <= 0.0031308) ? (12.92 * yc) : (1.055 * pow(max(yc, 0.0031308), 0.416666657) - 0.055);\n"
       << "                float u6 = clamp(e, 0.0, 1.0) * 6.0;\n"
       << "                float w0 = " << K::kNegY[0] << ", w1 = " << K::kNegY[1] << ";\n"
       << "                if (u6 >= 5.0) { w0 = " << K::kNegY[5] << "; w1 = " << K::kNegY[6] << "; u6 -= 5.0; }\n"
       << "                else if (u6 >= 4.0) { w0 = " << K::kNegY[4] << "; w1 = " << K::kNegY[5] << "; u6 -= 4.0; }\n"
       << "                else if (u6 >= 3.0) { w0 = " << K::kNegY[3] << "; w1 = " << K::kNegY[4] << "; u6 -= 3.0; }\n"
       << "                else if (u6 >= 2.0) { w0 = " << K::kNegY[2] << "; w1 = " << K::kNegY[3] << "; u6 -= 2.0; }\n"
       << "                else if (u6 >= 1.0) { w0 = " << K::kNegY[1] << "; w1 = " << K::kNegY[2] << "; u6 -= 1.0; }\n"
       << "                float w = w0 + (w1 - w0) * clamp(u6, 0.0, 1.0);\n"
       << "                float e2 = clamp(e + p3 * (e - p2) * w, 0.0, 1.0);\n"
       << "                float y2 = (e2 <= 0.04045) ? (e2 / 12.92) : pow(max((e2 + 0.055) / 1.055, 0.04045), 2.4);\n"
       << "                dL = log2((" << p << "ClarityV5Unroll1(y2) + " << K::kOffsetD << ") * " << (1.0f / K::kGray) << ") - Ly;\n"
       << "            }\n"
       << "            up = clamp((u + d3) * exp2(clamp(dL, -20.0, 20.0)) - d3, z3, w3);\n"
       << "        } else {\n"
       << "            float L = log2((0.288 * u.x + 0.712 * u.y + " << K::kOffsetD << ") * " << (1.0f / K::kGray) << ");\n"
       << "            " << v << " lgU = log2(u + d3);\n"
       << "            float c1 = lgU.x - lgU.y, c2 = lgU.z - lgU.y;\n"
       << "            float Lp = min(L + (L - p0 * L - p1) * p5, 10.0);\n"
       << "            float c1p = clamp(c1 + (c1 - p2 * c1 - p3) * p5, -20.0, 20.0);\n"
       << "            float c2p = clamp(c2 + (c2 - p2 * c2 - p4) * p5, -20.0, 20.0);\n"
       << "            float k1 = exp2(c1p), k2 = exp2(c2p);\n"
       << "            float yp = max(0.0, " << K::kGray << " * exp2(Lp) - " << K::kOffsetD << ");\n"
       << "            float k = (yp + " << K::kOffsetD << ") / (0.288 * k1 + 0.712);\n"
       << "            up = clamp(" << vc << "(k * k1, k, k * k2) - d3, z3, w3);\n"
       << "        }\n"
       << "        " << v << " u15 = up * sqrt(up);\n"
       << "        ppOut = min((u15 * " << K::kInvT << ") / (u15 + " << vc << "(" << K::kC << ", " << K::kC << ", " << K::kC << ")), o3);\n"
       << "    }\n"
       << "    " << v << " linOut = " << p << "DehazeV5FromPP(ppOut, gamut);\n"
       << "    if (bounded) linOut = clamp(linOut, z3, o3);\n"
       << "    " << v << " outPx = " << p << "DehazeV5Encode3(linOut);\n"
       << "    return bounded ? clamp(outPx, z3, o3) : outPx;\n"
       << "}\n"
       << q << v << " " << p << "ClarityV5Eval(" << v << " enc, float aVal, float bVal, float mVal, float scaledAmt, bool isNeg, uint gamut) {\n"
       << "    if (scaledAmt == 0.0) return enc;\n"
       << "    return " << p << "V5ProPhotoEffect(enc, 1u, gamut, aVal, bVal, mVal, scaledAmt, 0.0, 0.0, " << vc << "(0.0, 0.0, 0.0), isNeg);\n"
       << "}\n";
    return ss.str();
}

// Shared helper for GPU atmoAnalysisImage BasicV5 clarity downsample (per-pixel L and e before area average).
inline std::string photoAtmoClarityV5HelpersShader(
    const char* fnQual,
    const char* vec3Type,
    const char* vec3Ctor
) {
    using K = ClarityV5Constants;
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::fixed << std::setprecision(9);
    const std::string q(fnQual), v(vec3Type), vc(vec3Ctor);
    ss << "\n" << q << "float atmoClarityV5Decode(float x) {\n"
       << "    float a = abs(x);\n"
       << "    float lin = (a <= 0.04045) ? (a / 12.92) : pow((a + 0.055) / 1.055, 2.4);\n"
       << "    return (x < 0.0) ? -lin : lin;\n"
       << "}\n"
       << q << "float atmoClarityV5Luma(" << v << " lin, uint gamut) {\n"
       << "    " << v << " pp;\n";
    for (int gi = 0; gi < 4; ++gi) {
        const auto g = static_cast<TargetGamut>(gi);
        const auto& m = targetToProPhotoMatrix(g);
        ss << (gi == 0 ? "    if (gamut == 0u) " : (gi < 3 ? "    else if (gamut == " + std::to_string(gi) + "u) " : "    else "))
           << "pp = " << vc << "("
           << m[0][0] << " * lin.x + " << m[0][1] << " * lin.y + " << m[0][2] << " * lin.z, "
           << m[1][0] << " * lin.x + " << m[1][1] << " * lin.y + " << m[1][2] << " * lin.z, 0.0);\n";
    }
    ss << "    return 0.288 * max(pp.x, 0.0) + 0.712 * max(pp.y, 0.0);\n"
       << "}\n"
       << q << "float atmoClarityV5LogL(float y) {\n"
       << "    float yc = clamp(y, 0.0, 1.0);\n"
       << "    float arg = max((" << (K::kK * K::kT) << " * yc) / (" << K::kOneMinusT << " + " << K::kT << " * (1.0 - yc)), 1e-30);\n"
       << "    float u = min(" << K::kGray << " * exp2(0.666666667 * log2(arg)), " << K::kWhite << ");\n"
       << "    return log2((u + " << K::kOffsetD << ") * " << (1.0f / K::kGray) << ");\n"
       << "}\n";
    return ss.str();
}

} // namespace sony2fuji
