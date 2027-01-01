#pragma once

#include <string>

namespace sony2fuji {

// Shared BasicV5 continuous pixel-edge-aligned area-average resizer for Metal (MSL),
// OpenGL ES (GLSL 310 es), and Direct3D 11 (HLSL SM5).
// Uses the exact same interval-overlap weight rule as base/area_resample.h and atmoAnalysisImage:
//   - Shrink axis (dst < src): [coord * scale, (coord + 1) * scale], weight = min(hi, i+1) - max(lo, i)
//   - Equal / upscale axis (dst >= src): corner-aligned bilinear (unchanged from v1-v4).
inline std::string photoResizeV5ShaderBody(
    const char* fnQual,
    const char* v3Type,
    const char* extraDecl,
    const char* loopAttr,
    const char* readExpr
) {
    const std::string q(fnQual);
    const std::string v3(v3Type);
    const std::string ex(extraDecl);
    const std::string lp(loopAttr);
    const std::string rd(readExpr);
    return q + v3 + " resizeAreaV5(" + ex + "uint x, uint y, uint srcW, uint srcH, uint dstW, uint dstH) {\n"
        "    bool shrinkX = dstW < srcW;\n"
        "    bool shrinkY = dstH < srcH;\n"
        "    float sx = shrinkX ? float(srcW) / float(dstW) : 1.0;\n"
        "    float sy = shrinkY ? float(srcH) / float(dstH) : 1.0;\n"
        "    float left = shrinkX ? float(x) * sx : 0.0;\n"
        "    float right = shrinkX ? ((x + 1u == dstW) ? float(srcW) : min(float(srcW), float(x + 1u) * sx)) : 0.0;\n"
        "    float top = shrinkY ? float(y) * sy : 0.0;\n"
        "    float bottom = shrinkY ? ((y + 1u == dstH) ? float(srcH) : min(float(srcH), float(y + 1u) * sy)) : 0.0;\n"
        "    float px = (!shrinkX && dstW > 1u) ? clamp(float(x) * float(srcW - 1u) / float(dstW - 1u), 0.0, float(srcW - 1u)) : 0.0;\n"
        "    float py = (!shrinkY && dstH > 1u) ? clamp(float(y) * float(srcH - 1u) / float(dstH - 1u), 0.0, float(srcH - 1u)) : 0.0;\n"
        "    int ix0 = shrinkX ? clamp(int(floor(left)), 0, int(srcW) - 1) : int(floor(px));\n"
        "    int ix1 = shrinkX ? clamp(int(ceil(right)), ix0 + 1, int(srcW)) : min(ix0 + 2, int(srcW));\n"
        "    int iy0 = shrinkY ? clamp(int(floor(top)), 0, int(srcH) - 1) : int(floor(py));\n"
        "    int iy1 = shrinkY ? clamp(int(ceil(bottom)), iy0 + 1, int(srcH)) : min(iy0 + 2, int(srcH));\n"
        "    float tx = shrinkX ? 0.0 : (px - float(ix0));\n"
        "    float ty = shrinkY ? 0.0 : (py - float(iy0));\n"
        "    if (!shrinkX && (ix0 + 1 >= int(srcW) || tx == 0.0)) ix1 = ix0 + 1;\n"
        "    if (!shrinkY && (iy0 + 1 >= int(srcH) || ty == 0.0)) iy1 = iy0 + 1;\n"
        "    " + v3 + " sum = " + v3 + "(0.0, 0.0, 0.0);\n"
        "    float wYTotal = 0.0;\n"
        "    " + lp + "for (int iy = iy0; iy < iy1; ++iy) {\n"
        "        float wy = shrinkY ? max(0.0, min(bottom, float(iy + 1)) - max(top, float(iy)))\n"
        "                           : ((iy == iy0) ? (1.0 - ty) : ty);\n"
        "        if (wy <= 0.0) continue;\n"
        "        " + v3 + " rowSum = " + v3 + "(0.0, 0.0, 0.0);\n"
        "        float wXTotal = 0.0;\n"
        "        " + lp + "for (int ix = ix0; ix < ix1; ++ix) {\n"
        "            float wx = shrinkX ? max(0.0, min(right, float(ix + 1)) - max(left, float(ix)))\n"
        "                               : ((ix == ix0) ? (1.0 - tx) : tx);\n"
        "            if (wx <= 0.0) continue;\n"
        "            rowSum += (" + rd + ") * wx;\n"
        "            wXTotal += wx;\n"
        "        }\n"
        "        if (wXTotal > 0.0) {\n"
        "            sum += (rowSum / wXTotal) * wy;\n"
        "            wYTotal += wy;\n"
        "        }\n"
        "    }\n"
        "    return wYTotal > 0.0 ? (sum / wYTotal) : " + v3 + "(0.0, 0.0, 0.0);\n"
        "}\n";
}

}
