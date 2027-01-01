#pragma once

#include "backends/gpu/common/photo_log_shader.h"
#include "domain/color/photo_gamut.h"
#include "domain/tone/photo_display_v5_exposure.h"

#include <array>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace sony2fuji {

// Single-source GPU shader generator for v5 display-input (JPG/TIFF/normal X3F) exposure & WB.
// Emits the exact 20-knot PCHIP curve (forward unE + 2-Newton log2-domain inverse reE),
// linear sRGB <-> ProPhoto(D50) matrices from photo_gamut.h, and optional Bradford LMS
// matrices for combined multi-layer local masks. Zero extra GPU buffers or samplers required.
inline std::string displayV5ExposureShader(
    ShaderDialect dialect,
    const char* prefix = "dv5",
    bool includeMaskHelper = false
) {
    const auto& cd = displayV5CurveData();
    const auto& s2p = targetToProPhotoMatrix(TargetGamut::sRGB);
    const auto& p2s = proPhotoToTargetMatrix(TargetGamut::sRGB);
    const bool isMetal = (dialect == ShaderDialect::Metal);
    const bool isGlsl = (dialect == ShaderDialect::Glsl);
    const std::string lp = (dialect == ShaderDialect::Hlsl) ? "[loop] " : "";
    const std::string p(prefix);
    const std::string q = isMetal ? "inline " : "";
    const std::string v = isGlsl ? "vec3" : "float3";
    const std::string arrPrefix = isMetal ? "constant float " : (isGlsl ? "const float " : "static const float ");

    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::scientific << std::setprecision(9);

    auto emitFloatArray = [&](const char* name, const double* vals, int count) {
        ss << arrPrefix << p << name << "[" << count << "] = ";
        if (isGlsl) ss << "float[" << count << "](";
        else ss << "{";
        for (int i = 0; i < count; ++i) {
            if (i > 0) ss << ", ";
            ss << vals[i];
        }
        ss << (isGlsl ? ");\n" : "};\n");
    };

    ss << "\n";
    emitFloatArray("KE", cd.knotsE.data(), DisplayV5CurveData::kKnotCount);
    emitFloatArray("KH", cd.knotsH.data(), DisplayV5CurveData::kKnotCount);
    emitFloatArray("KC1", cd.c1.data(), DisplayV5CurveData::kSegCount);
    emitFloatArray("KC2", cd.c2.data(), DisplayV5CurveData::kSegCount);
    emitFloatArray("KC3", cd.c3.data(), DisplayV5CurveData::kSegCount);

    auto emitMat3Fn = [&](const char* fnName, const std::array<double, 9>& m) {
        ss << q << v << " " << p << fnName << "(" << v << " c) {\n"
           << "    return " << v << "(\n"
           << "        " << m[0] << " * c.x + " << m[1] << " * c.y + " << m[2] << " * c.z,\n"
           << "        " << m[3] << " * c.x + " << m[4] << " * c.y + " << m[5] << " * c.z,\n"
           << "        " << m[6] << " * c.x + " << m[7] << " * c.y + " << m[8] << " * c.z);\n"
           << "}\n";
    };
    auto gamutToArr = [](const GamutMat3& g) -> std::array<double, 9> {
        return {
            g[0][0], g[0][1], g[0][2],
            g[1][0], g[1][1], g[1][2],
            g[2][0], g[2][1], g[2][2]
        };
    };

    emitMat3Fn("S2P", gamutToArr(s2p));
    emitMat3Fn("P2S", gamutToArr(p2s));
    if (includeMaskHelper) {
        emitMat3Fn("BX", displayV5BradfordFromProPhotoMatrix());
        emitMat3Fn("InvBX", displayV5ProPhotoFromBradfordMatrix());
    }

    ss << q << "float " << p << "SrgbEnc01(float y) {\n"
       << "    if (!(y > 0.0)) return 0.0;\n"
       << "    if (y >= 1.0) return 1.0;\n"
       << "    return (y <= 0.0031308) ? (y * 12.92) : (1.055 * pow(y, 0.416666657) - 0.055);\n"
       << "}\n"
       << q << "float " << p << "SrgbDec01(float e) {\n"
       << "    if (!(e > 0.0)) return 0.0;\n"
       << "    if (e >= 1.0) return 1.0;\n"
       << "    return (e <= 0.04045) ? (e / 12.92) : pow((e + 0.055) / 1.055, 2.4);\n"
       << "}\n"
       << q << "float " << p << "UnE(float y) {\n"
       << "    if (!(y > 0.0)) return 0.0;\n"
       << "    if (y >= 1.0) return " << cd.xiMax << ";\n"
       << "    float e = " << p << "SrgbEnc01(y);\n"
       << "    int lo = 0;\n"
       << "    int hi = 18;\n"
       << "    " << lp << "while (lo < hi) {\n"
       << "        int mid = (lo + hi + 1) >> 1;\n"
       << "        if (" << p << "KE[mid] <= e) lo = mid; else hi = mid - 1;\n"
       << "    }\n"
       << "    float dt = e - " << p << "KE[lo];\n"
       << "    float hv = ((" << p << "KC3[lo] * dt + " << p << "KC2[lo]) * dt + " << p << "KC1[lo]) * dt + " << p << "KH[lo];\n"
       << "    return max(exp2(hv) - " << cd.xi0 << ", 0.0);\n"
       << "}\n"
       << q << "float " << p << "ReE(float x) {\n"
       << "    if (!(x > 0.0)) return 0.0;\n"
       << "    if (x >= " << cd.xiMax << ") return 1.0;\n"
       << "    float hv = clamp(log2(x + " << cd.xi0 << "), " << cd.h0 << ", " << cd.hMax << ");\n"
       << "    int lo = 0;\n"
       << "    int hi = 18;\n"
       << "    " << lp << "while (lo < hi) {\n"
       << "        int mid = (lo + hi + 1) >> 1;\n"
       << "        if (" << p << "KH[mid] <= hv) lo = mid; else hi = mid - 1;\n"
       << "    }\n"
       << "    float dx = " << p << "KE[lo + 1] - " << p << "KE[lo];\n"
       << "    float dt = (hv - " << p << "KH[lo]) / max(" << p << "KH[lo + 1] - " << p << "KH[lo], 1.0e-6) * dx;\n"
       << "    " << lp << "for (int it = 0; it < 2; ++it) {\n"
       << "        float fv = ((" << p << "KC3[lo] * dt + " << p << "KC2[lo]) * dt + " << p << "KC1[lo]) * dt + " << p << "KH[lo] - hv;\n"
       << "        float df = (3.0 * " << p << "KC3[lo] * dt + 2.0 * " << p << "KC2[lo]) * dt + " << p << "KC1[lo];\n"
       << "        dt = clamp(dt - fv / max(df, 1.0e-6), 0.0, dx);\n"
       << "    }\n"
       << "    return " << p << "SrgbDec01(" << p << "KE[lo] + dt);\n"
       << "}\n"
       << q << v << " " << p << "HueCurve(" << v << " x, bool inv) {\n"
       << "    float mx = max(x.x, max(x.y, x.z));\n"
       << "    float mn = min(x.x, min(x.y, x.z));\n"
       << "    float a = 0.0;\n"
       << "    float c = 0.0;\n"
       << "    int k = 0;\n"
       << "    " << lp << "while (k < 2) {\n"
       << "        float qv = (k == 0) ? mx : mn;\n"
       << "        float rv = inv ? " << p << "ReE(qv) : " << p << "UnE(qv);\n"
       << "        if (k == 0) a = rv; else c = rv;\n"
       << "        k += 1;\n"
       << "    }\n"
       << "    float span = mx - mn;\n"
       << "    return span > 1.0e-9 ? (" << v << "(c, c, c) + (x - " << v << "(mn, mn, mn)) * ((a - c) / span)) : " << v << "(a, a, a);\n"
       << "}\n";

    if (!includeMaskHelper) {
        ss << q << v << " " << p << "ApplyDisplayV5ExpWb(" << v << " linSrgb, " << v << " m0, " << v << " m1, " << v << " m2) {\n"
           << "    " << v << " pp = max(" << p << "S2P(linSrgb), " << v << "(0.0, 0.0, 0.0));\n"
           << "    " << v << " s = " << p << "HueCurve(pp, false);\n"
           << "    " << v << " sAdj = max(" << v << "(dot(m0, s), dot(m1, s), dot(m2, s)), " << v << "(0.0, 0.0, 0.0));\n"
           << "    return " << p << "P2S(" << p << "HueCurve(sAdj, true));\n"
           << "}\n";
    } else {
        ss << q << v << " " << p << "ApplyDisplayV5MaskExpWb(" << v << " linSrgb, float sumEv, " << v << " sumLogG) {\n"
           << "    " << v << " pp = max(" << p << "S2P(linSrgb), " << v << "(0.0, 0.0, 0.0));\n"
           << "    " << v << " s = " << p << "HueCurve(pp, false);\n"
           << "    if (sumLogG.x != 0.0 || sumLogG.y != 0.0 || sumLogG.z != 0.0) {\n"
           << "        " << v << " lms = " << p << "BX(s) * exp2(sumLogG);\n"
           << "        s = " << p << "InvBX(lms);\n"
           << "    }\n"
           << "    " << v << " sAdj = max(s * exp2(sumEv), " << v << "(0.0, 0.0, 0.0));\n"
           << "    return " << p << "P2S(" << p << "HueCurve(sAdj, true));\n"
           << "}\n";
    }
    return ss.str();
}

}
