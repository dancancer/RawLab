#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/effects/photo_texture_v5.h"

#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace sony2fuji {

// Shared BasicV5 texture pixel-eval & unroll/recompress shader snippet (dialect-agnostic: MSL/GLSL/HLSL).
// Reuses prefix+"DehazeV5Decode", prefix+"DehazeV5Encode", prefix+"DehazeV5ToPP",
// prefix+"DehazeV5FromPP" already emitted by photoDehazeV5ShaderBody().
inline std::string photoTextureV5EvalShaderBody(
    const char* prefix,
    const char* fnQual,
    const char* vec3Type,
    const char* vec3Ctor
) {
    using K = TextureV5Constants;
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::fixed << std::setprecision(9);
    const std::string p(prefix), q(fnQual), v(vec3Type), vc(vec3Ctor);
    ss << "\n" << q << v << " " << p << "TexV5Eval(" << v << " enc, float A, " << v
       << " B, float gain, uint gamut) {\n"
       << "    if (gain == 0.0) return enc;\n"
       << "    " << v << " z3 = " << vc << "(0.0, 0.0, 0.0), o3 = " << vc << "(1.0, 1.0, 1.0), w3 = " << vc << "(" << K::kWhite << ", " << K::kWhite << ", " << K::kWhite << ");\n"
       << "    bool bounded = (enc.x >= 0.0 && enc.x <= 1.0 && enc.y >= 0.0 && enc.y <= 1.0 && enc.z >= 0.0 && enc.z <= 1.0);\n"
       << "    " << v << " lin = " << vc << "(" << p << "DehazeV5Decode(enc.x), " << p << "DehazeV5Decode(enc.y), " << p << "DehazeV5Decode(enc.z));\n"
       << "    " << v << " pp = clamp(" << p << "DehazeV5ToPP(lin, gamut), z3, o3);\n"
       << "    " << v << " arg = max((" << (K::kK * K::kT) << " * pp) / (" << vc << "(" << K::kOneMinusT << ", " << K::kOneMinusT << ", " << K::kOneMinusT << ") + " << K::kT << " * (o3 - pp)), " << vc << "(1e-30, 1e-30, 1e-30));\n"
       << "    " << v << " u = min(" << K::kGray << " * exp2(0.666666667 * log2(arg)), w3);\n"
       << "    " << v << " d3 = " << vc << "(" << K::kOffsetD << ", " << K::kOffsetD << ", " << K::kOffsetD << ");\n"
       << "    " << v << " c = log2((u + d3) * " << (1.0f / K::kGray) << ");\n"
       << "    " << v << " cp = min(c + (c - c * A - B) * gain, " << vc << "(7.0, 7.0, 7.0));\n"
       << "    " << v << " up = clamp(" << K::kGray << " * exp2(cp) - d3, z3, w3);\n"
       << "    " << v << " u15 = up * sqrt(up);\n"
       << "    " << v << " ppOut = min((u15 * " << K::kInvT << ") / (u15 + " << vc << "(" << K::kC << ", " << K::kC << ", " << K::kC << ")), o3);\n"
       << "    " << v << " linOut = " << p << "DehazeV5FromPP(ppOut, gamut);\n"
       << "    if (bounded) linOut = clamp(linOut, z3, o3);\n"
       << "    " << v << " outPx = " << vc << "(" << p << "DehazeV5Encode(linOut.x), " << p << "DehazeV5Encode(linOut.y), " << p << "DehazeV5Encode(linOut.z));\n"
       << "    return bounded ? clamp(outPx, z3, o3) : outPx;\n"
       << "}\n";
    return ss.str();
}

inline std::string photoTextureV5SpatialApplyShader() {
    return R"shader(
SP_FN SP_V3 spTextureV5ApplyPixel(int x, int y SP_CTX_DECL) {
    SP_V3 enc = SP_SRC(x, y);
    if (!SP_FINITE(enc) || SP_STRENGTH == 0.0) return enc;
    uint gw = SP_FLAGS.y, gh = SP_FLAGS.z;
    if (gw == 0u || gh == 0u) return enc;
    float s = float(max(1u, (SP_FLAGS.x >> 4u) & 255u));
    uint gamut = SP_FLAGS.x & 3u;
    float fx = clamp((SP_AIRLIGHT.x + float(x) + 0.5) / s - 0.5 - SP_AIRLIGHT.z, 0.0, float(gw - 1u));
    float fy = clamp((SP_AIRLIGHT.y + float(y) + 0.5) / s - 0.5 - SP_AIRLIGHT.w, 0.0, float(gh - 1u));
    uint x0 = uint(floor(fx)), y0 = uint(floor(fy));
    uint x1 = min(x0 + 1u, gw - 1u), y1 = min(y0 + 1u, gh - 1u);
    float tx = fx - float(x0), ty = fy - float(y0);
    float w00 = (1.0 - tx) * (1.0 - ty), w10 = tx * (1.0 - ty), w01 = (1.0 - tx) * ty, w11 = tx * ty;
    uint bOff = SP_FLAGS.w;
    uint i00 = bOff + (y0 * gw + x0) * 4u, i10 = bOff + (y0 * gw + x1) * 4u;
    uint i01 = bOff + (y1 * gw + x0) * 4u, i11 = bOff + (y1 * gw + x1) * 4u;
    float A = SP_FIELD(i00) * w00 + SP_FIELD(i10) * w10 + SP_FIELD(i01) * w01 + SP_FIELD(i11) * w11;
    SP_V3 B = SP_V3C(
        SP_FIELD(i00 + 1u) * w00 + SP_FIELD(i10 + 1u) * w10 + SP_FIELD(i01 + 1u) * w01 + SP_FIELD(i11 + 1u) * w11,
        SP_FIELD(i00 + 2u) * w00 + SP_FIELD(i10 + 2u) * w10 + SP_FIELD(i01 + 2u) * w01 + SP_FIELD(i11 + 2u) * w11,
        SP_FIELD(i00 + 3u) * w00 + SP_FIELD(i10 + 3u) * w10 + SP_FIELD(i01 + 3u) * w01 + SP_FIELD(i11 + 3u) * w11);
    return spTexV5Eval(enc, A, B, SP_STRENGTH, gamut);
}
)shader";
}

// Shared helper for GPU atmo program BasicV5 texture downsampling.
inline std::string photoAtmoTexV5HelpersShader(
    const char* fnQual,
    const char* vec3Type,
    const char* vec3Ctor
) {
    using K = TextureV5Constants;
    std::ostringstream ss;
    ss.imbue(std::locale::classic());
    ss << std::fixed << std::setprecision(9);
    const std::string q(fnQual), v(vec3Type), vc(vec3Ctor);
    ss << "\n" << q << "float atmoTexV5Decode(float x) {\n"
       << "    float a = abs(x);\n"
       << "    float lin = (a <= 0.04045) ? (a / 12.92) : pow((a + 0.055) / 1.055, 2.4);\n"
       << "    return x < 0.0 ? -lin : lin;\n"
       << "}\n"
       << q << "float atmoTexV5Unroll(float y) {\n"
       << "    if (y <= 0.0) return 0.0;\n"
       << "    if (y >= 1.0) return " << K::kWhite << ";\n"
       << "    float t = y * " << K::kT << ";\n"
       << "    float denom = " << K::kOneMinusT << " + " << K::kT << " * (1.0 - y);\n"
       << "    float arg = max((" << K::kK << " * t) / denom, 1e-30);\n"
       << "    return min(" << K::kGray << " * exp2(0.666666667 * log2(arg)), " << K::kWhite << ");\n"
       << "}\n"
       << q << v << " atmoTexV5ToUnrolledPP(" << v << " enc, uint gamut) {\n"
       << "    " << v << " lin = " << vc << "(atmoTexV5Decode(enc.x), atmoTexV5Decode(enc.y), atmoTexV5Decode(enc.z));\n"
       << "    " << v << " pp;\n";
    for (int gi = 0; gi < 4; ++gi) {
        const auto g = static_cast<TargetGamut>(gi);
        const auto& m = targetToProPhotoMatrix(g);
        ss << (gi == 0 ? "    if (gamut == 0u) " : (gi < 3 ? "    else if (gamut == " + std::to_string(gi) + "u) " : "    else "))
           << "pp = " << vc << "("
           << m[0][0] << " * lin.x + " << m[0][1] << " * lin.y + " << m[0][2] << " * lin.z, "
           << m[1][0] << " * lin.x + " << m[1][1] << " * lin.y + " << m[1][2] << " * lin.z, "
           << m[2][0] << " * lin.x + " << m[2][1] << " * lin.y + " << m[2][2] << " * lin.z);\n";
    }
    ss << "    pp = max(pp, " << vc << "(0.0, 0.0, 0.0));\n"
       << "    return " << vc << "(atmoTexV5Unroll(pp.x), atmoTexV5Unroll(pp.y), atmoTexV5Unroll(pp.z));\n"
       << "}\n";
    return ss.str();
}

// Metal atmo-library kernels for BasicV5 texture coarse 1/s field construction.
// Parameter packing in AtmoFieldParams:
//   srcWidth/srcHeight = input dims, aw/ah = gridW/gridH, totalPixels = gridW*gridH,
//   radius = q, basicV3 = (s & 0xFFu) | ((gamut & 3u) << 8u),
//   pad0 = originX, topCount = originY, numGroups = gx0, epsilon = float(gy0).
inline std::string photoTextureV5MetalAtmoKernels() {
    return photoAtmoTexV5HelpersShader("inline ", "float3", "float3") + R"msl(
kernel void atmoTexV5Downsample(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const packed_float3* src [[buffer(1)]],
    device float4* outCL [[buffer(2)]],
    device float* outL2 [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int lx = int(gid % p.aw), ly = int(gid / p.aw);
    int s = max(1, int(p.basicV3 & 255u));
    uint gamut = (p.basicV3 >> 8u) & 3u;
    int cxBase = (int(p.numGroups) + lx) * s - int(p.pad0);
    int cyBase = (int(p.epsilon + 0.5f) + ly) * s - int(p.topCount);
    int sw = int(p.srcWidth), sh = int(p.srcHeight);
    float4 sumCL = float4(0.0f); float sumL2 = 0.0f;
    float invG = 5.420054201f, D = 0.001953125f;
    for (int dy = 0; dy < s; ++dy) {
        int py = clamp(cyBase + dy, 0, sh - 1);
        uint rowBase = uint(py) * p.srcWidth;
        for (int dx = 0; dx < s; ++dx) {
            int px = clamp(cxBase + dx, 0, sw - 1);
            float3 enc = float3(src[rowBase + uint(px)]);
            float3 u = atmoTexV5ToUnrolledPP(enc, gamut);
            float3 c = float3(log2((u.x + D) * invG), log2((u.y + D) * invG), log2((u.z + D) * invG));
            float L = log2((0.288f * u.x + 0.712f * u.y + D) * invG);
            sumCL += float4(c, L); sumL2 += L * L;
        }
    }
    float invArea = 1.0f / float(s * s);
    outCL[gid] = sumCL * invArea; outL2[gid] = sumL2 * invArea;
}
kernel void atmoTexV5BoxH(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float4* inCL [[buffer(1)]],
    device const float* inL2 [[buffer(2)]],
    device float4* outCL [[buffer(3)]],
    device float* outL2 [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw), y = int(gid / p.aw), r = int(p.radius), w = int(p.aw);
    uint rowBase = uint(y) * p.aw;
    float4 sumCL = float4(0.0f); float sumL2 = 0.0f;
    for (int k = -r; k <= r; ++k) {
        uint idx = rowBase + uint(clamp(x + k, 0, w - 1));
        sumCL += inCL[idx]; sumL2 += inL2[idx];
    }
    float invW = 1.0f / float(2 * r + 1);
    outCL[gid] = sumCL * invW; outL2[gid] = sumL2 * invW;
}
kernel void atmoTexV5VarPrepV(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float4* inCL [[buffer(1)]],
    device const float* inL2 [[buffer(2)]],
    device float4* outAB [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw), y = int(gid / p.aw), r = int(p.radius), h = int(p.ah);
    float4 sumCL = float4(0.0f); float sumL2 = 0.0f;
    for (int k = -r; k <= r; ++k) {
        uint idx = uint(clamp(y + k, 0, h - 1)) * p.aw + uint(x);
        sumCL += inCL[idx]; sumL2 += inL2[idx];
    }
    float invW = 1.0f / float(2 * r + 1);
    float4 mCL = sumCL * invW; float mL2 = sumL2 * invW;
    float v = max(0.0f, mL2 - mCL.w * mCL.w);
    float a = v / (v + 0.4f);
    outAB[gid] = float4(a, (1.0f - a) * mCL.xyz);
}
kernel void atmoTexV5FinalH(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float4* src [[buffer(1)]],
    device float4* dst [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw), y = int(gid / p.aw), r = int(p.radius), w = int(p.aw);
    uint rowBase = uint(y) * p.aw;
    float4 sum = float4(0.0f);
    for (int k = -r; k <= r; ++k) sum += src[rowBase + uint(clamp(x + k, 0, w - 1))];
    dst[gid] = sum / float(2 * r + 1);
}
kernel void atmoTexV5FinalV(
    constant AtmoFieldParams& p [[buffer(0)]],
    device const float4* src [[buffer(1)]],
    device float* outField [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= p.totalPixels) return;
    int x = int(gid % p.aw), y = int(gid / p.aw), r = int(p.radius), h = int(p.ah);
    float4 sum = float4(0.0f);
    for (int k = -r; k <= r; ++k) sum += src[uint(clamp(y + k, 0, h - 1)) * p.aw + uint(x)];
    float4 avg = sum / float(2 * r + 1);
    uint base = gid * 4u;
    outField[base] = avg.x; outField[base + 1u] = avg.y; outField[base + 2u] = avg.z; outField[base + 3u] = avg.w;
}
)msl";
}

// GLES atmo-program stages 16..20 for BasicV5 texture coarse 1/s field construction (4 SSBOs: buf0..buf3).
inline std::string photoTextureV5GlesAtmoStages() {
    return R"glsl(
    if (stage == 16u) {
        if (gid >= plane) return;
        int lx = int(gid % aw), ly = int(gid / aw);
        int s = max(1, int(atCfg.z & 255u)); uint gamut = (atCfg.z >> 8u) & 3u;
        int cxBase = (int(atExtra.y) + lx) * s - int(atExtra.x);
        int cyBase = (int(atExtra.z) + ly) * s - int(atCfg.w);
        int sw = int(atDims.x), sh = int(atDims.y);
        vec4 sumCL = vec4(0.0); float sumL2 = 0.0; float invG = 5.420054201, D = 0.001953125;
        for (int dy = 0; dy < s; ++dy) {
            uint rowBase = uint(clamp(cyBase + dy, 0, sh - 1)) * atDims.x;
            for (int dx = 0; dx < s; ++dx) {
                uint off = (rowBase + uint(clamp(cxBase + dx, 0, sw - 1))) * 3u;
                vec3 u = atmoTexV5ToUnrolledPP(vec3(buf0[off], buf0[off + 1u], buf0[off + 2u]), gamut);
                vec3 c = vec3(log2((u.x + D) * invG), log2((u.y + D) * invG), log2((u.z + D) * invG));
                float L = log2((0.288 * u.x + 0.712 * u.y + D) * invG);
                sumCL += vec4(c, L); sumL2 += L * L;
            }
        }
        float invArea = 1.0 / float(s * s);
        uint o4 = gid * 4u; vec4 avg = sumCL * invArea;
        buf1[o4] = avg.x; buf1[o4 + 1u] = avg.y; buf1[o4 + 2u] = avg.z; buf1[o4 + 3u] = avg.w;
        buf2[gid] = sumL2 * invArea; return;
    }
    if (stage == 17u) {
        if (gid >= plane) return;
        int x = int(gid % aw), y = int(gid / aw), r = int(atCfg.x), w = int(aw);
        uint rowBase = uint(y) * aw; vec4 sumCL = vec4(0.0); float sumL2 = 0.0;
        for (int k = -r; k <= r; ++k) {
            uint idx = rowBase + uint(clamp(x + k, 0, w - 1)); uint o4 = idx * 4u;
            sumCL += vec4(buf0[o4], buf0[o4 + 1u], buf0[o4 + 2u], buf0[o4 + 3u]); sumL2 += buf2[idx];
        }
        float invW = 1.0 / float(2 * r + 1); uint o4 = gid * 4u; vec4 avg = sumCL * invW;
        buf1[o4] = avg.x; buf1[o4 + 1u] = avg.y; buf1[o4 + 2u] = avg.z; buf1[o4 + 3u] = avg.w;
        buf3[gid] = floatBitsToUint(sumL2 * invW); return;
    }
    if (stage == 18u) {
        if (gid >= plane) return;
        int x = int(gid % aw), y = int(gid / aw), r = int(atCfg.x), h = int(ah);
        vec4 sumCL = vec4(0.0); float sumL2 = 0.0;
        for (int k = -r; k <= r; ++k) {
            uint idx = uint(clamp(y + k, 0, h - 1)) * aw + uint(x); uint o4 = idx * 4u;
            sumCL += vec4(buf0[o4], buf0[o4 + 1u], buf0[o4 + 2u], buf0[o4 + 3u]); sumL2 += uintBitsToFloat(buf3[idx]);
        }
        float invW = 1.0 / float(2 * r + 1); vec4 mCL = sumCL * invW; float mL2 = sumL2 * invW;
        float v = max(0.0, mL2 - mCL.w * mCL.w); float a = v / (v + 0.4); float oma = 1.0 - a;
        uint o4 = gid * 4u; buf1[o4] = a; buf1[o4 + 1u] = oma * mCL.x; buf1[o4 + 2u] = oma * mCL.y; buf1[o4 + 3u] = oma * mCL.z; return;
    }
    if (stage == 19u) {
        if (gid >= plane) return;
        int x = int(gid % aw), y = int(gid / aw), r = int(atCfg.x), w = int(aw);
        uint rowBase = uint(y) * aw; vec4 sum = vec4(0.0);
        for (int k = -r; k <= r; ++k) {
            uint o4 = (rowBase + uint(clamp(x + k, 0, w - 1))) * 4u;
            sum += vec4(buf0[o4], buf0[o4 + 1u], buf0[o4 + 2u], buf0[o4 + 3u]);
        }
        vec4 avg = sum / float(2 * r + 1); uint o4 = gid * 4u;
        buf1[o4] = avg.x; buf1[o4 + 1u] = avg.y; buf1[o4 + 2u] = avg.z; buf1[o4 + 3u] = avg.w; return;
    }
    if (stage == 20u) {
        if (gid >= plane) return;
        int x = int(gid % aw), y = int(gid / aw), r = int(atCfg.x), h = int(ah);
        vec4 sum = vec4(0.0);
        for (int k = -r; k <= r; ++k) {
            uint o4 = (uint(clamp(y + k, 0, h - 1)) * aw + uint(x)) * 4u;
            sum += vec4(buf0[o4], buf0[o4 + 1u], buf0[o4 + 2u], buf0[o4 + 3u]);
        }
        vec4 avg = sum / float(2 * r + 1); uint o4 = gid * 4u;
        buf1[o4] = avg.x; buf1[o4 + 1u] = avg.y; buf1[o4 + 2u] = avg.z; buf1[o4 + 3u] = avg.w; return;
    }
)glsl";
}

// D3D11 HLSL atmo-program kernels for BasicV5 texture coarse 1/s field construction.
inline std::string photoTextureV5D3d11AtmoKernels() {
    return photoAtmoTexV5HelpersShader("", "float3", "float3") + R"hlsl(
[numthreads(128, 1, 1)]
void atmoTexV5Downsample(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int lx = int(gid % atDims.z), ly = int(gid / atDims.z);
    int s = max(1, int(atBasicV3 & 255u)); uint gamut = (atBasicV3 >> 8u) & 3u;
    int cxBase = (int(atNumGroups) + lx) * s - int(round(atEpsilon));
    int cyBase = (int(round(atMinTrans)) + ly) * s - int(atTopCount);
    int sw = int(atDims.x), sh = int(atDims.y);
    float4 sumCL = 0; float sumL2 = 0; float invG = 5.420054201, D = 0.001953125;
    for (int dy = 0; dy < s; ++dy) {
        uint rowBase = uint(clamp(cyBase + dy, 0, sh - 1)) * atDims.x;
        for (int dx = 0; dx < s; ++dx) {
            float3 u = atmoTexV5ToUnrolledPP(srcRgb[rowBase + uint(clamp(cxBase + dx, 0, sw - 1))], gamut);
            float3 c = float3(log2((u.x + D) * invG), log2((u.y + D) * invG), log2((u.z + D) * invG));
            float L = log2((0.288 * u.x + 0.712 * u.y + D) * invG);
            sumCL += float4(c, L); sumL2 += L * L;
        }
    }
    float invArea = 1.0 / float(s * s);
    dstF4[gid] = sumCL * invArea; dstF1[gid] = sumL2 * invArea;
}
[numthreads(128, 1, 1)]
void atmoTexV5BoxH(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z), y = int(gid / atDims.z), r = int(atRadius), w = int(atDims.z);
    uint rowBase = uint(y) * atDims.z; float4 sumCL = 0; float sumL2 = 0;
    for (int k = -r; k <= r; ++k) { uint idx = rowBase + uint(clamp(x + k, 0, w - 1)); sumCL += srcF4[idx]; sumL2 += srcF1[idx]; }
    float invW = 1.0 / float(2 * r + 1);
    dstF4[gid] = sumCL * invW; dstF1[gid] = sumL2 * invW;
}
[numthreads(128, 1, 1)]
void atmoTexV5VarPrepV(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z), y = int(gid / atDims.z), r = int(atRadius), h = int(atDims.w);
    float4 sumCL = 0; float sumL2 = 0;
    for (int k = -r; k <= r; ++k) { uint idx = uint(clamp(y + k, 0, h - 1)) * atDims.z + uint(x); sumCL += srcF4[idx]; sumL2 += srcF1[idx]; }
    float invW = 1.0 / float(2 * r + 1);
    float4 mCL = sumCL * invW; float mL2 = sumL2 * invW;
    float v = max(0.0, mL2 - mCL.w * mCL.w); float a = v / (v + 0.4);
    dstF4[gid] = float4(a, (1.0 - a) * mCL.xyz);
}
[numthreads(128, 1, 1)]
void atmoTexV5FinalH(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z), y = int(gid / atDims.z), r = int(atRadius), w = int(atDims.z);
    uint rowBase = uint(y) * atDims.z; float4 sum = 0;
    for (int k = -r; k <= r; ++k) sum += srcF4[rowBase + uint(clamp(x + k, 0, w - 1))];
    dstF4[gid] = sum / float(2 * r + 1);
}
[numthreads(128, 1, 1)]
void atmoTexV5FinalV(uint3 id : SV_DispatchThreadID) {
    uint gid = atBaseIndex + id.x;
    if (gid >= atTotalPixels) return;
    int x = int(gid % atDims.z), y = int(gid / atDims.z), r = int(atRadius), h = int(atDims.w);
    float4 sum = 0;
    for (int k = -r; k <= r; ++k) sum += srcF4[uint(clamp(y + k, 0, h - 1)) * atDims.z + uint(x)];
    float4 avg = sum / float(2 * r + 1); uint base = gid * 4u;
    dstF1[base] = avg.x; dstF1[base + 1u] = avg.y; dstF1[base + 2u] = avg.z; dstF1[base + 3u] = avg.w;
}
)hlsl";
}

} // namespace sony2fuji
