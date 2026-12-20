#pragma once

#include "backends/gpu/common/hdr_gpu_shader_common.h"

#include <string>

namespace sony2fuji::hdr {

namespace detail {

inline std::string glesHdrPreamble() {
    return std::string(R"glsl(#version 310 es
precision highp float;
precision highp int;

#define HDR_F2 vec2
#define HDR_F3 vec3
#define HDR_F4 vec4
#define HDR_U2 uvec2
#define HDR_U3 uvec3
#define HDR_U4 uvec4
#define HDR_I2 ivec2
#define HDR_F2_C(x, y) vec2((x), (y))
#define HDR_F3_C(x, y, z) vec3((x), (y), (z))
#define HDR_F4_C(x, y, z, w) vec4((x), (y), (z), (w))
#define HDR_U3_C(x, y, z) uvec3((x), (y), (z))
#define HDR_U4_C(x, y, z, w) uvec4((x), (y), (z), (w))
#define HDR_I2_C(x, y) ivec2((x), (y))
#define HDR_MIX(a, b, t) mix((a), (b), (t))
#define HDR_MOD(x, y) mod((x), (y))
#define HDR_F2U(x) floatBitsToUint(x)
#define HDR_U2F(x) uintBitsToFloat(x)
#define HDR_LOOP

layout(local_size_x = 128) in;

layout(std430, binding = 0) readonly buffer SrcRgb { float srcRgb[]; };
layout(std430, binding = 1) buffer DstRgb { float dstRgb[]; };
layout(std430, binding = 2) readonly buffer AuxRgb { float auxRgb[]; };
layout(std430, binding = 3) readonly buffer SrcF1 { float srcF1[]; };
layout(std430, binding = 4) buffer DstF1 { float dstF1[]; };
layout(std430, binding = 5) readonly buffer AuxF1 { float auxF1[]; };
layout(std430, binding = 6) buffer FlagsBuf { uint outFlags[]; };
layout(std430, binding = 7) writeonly buffer WordsOut { uint outWords[]; };

layout(std140, binding = 0) uniform EditParamsUbo {
    uvec4 editDims;
    uvec4 editMeta;
    uvec4 editGeom;
    uvec4 editFlags0;
    uvec4 editFlags1;
    uvec4 editFlags2;
    vec4 editWbExp;
    vec4 editTone0;
    vec4 editTone1;
    vec4 editRendition;
    vec4 editLookScalars;
    vec4 editDomainMin;
    vec4 editDomainMax;
    vec4 editHslHue[2];
    vec4 editHslSat[2];
    vec4 editHslLight[2];
    vec4 editGradingCoef[4];
    vec4 editGradingMix;
    vec4 editGradingParams;
};

layout(std140, binding = 1) uniform CurveParamsUbo {
    uvec4 curveCounts;
    uvec4 curveFlags;
    vec4 parametricAmps;
    vec4 parametricSplits;
    vec4 curveRanges[128];
    vec4 curveTangents[128];
};

layout(std140, binding = 2) uniform PassParamsUbo {
    uvec4 p0;
    uvec4 p1;
    vec4 f0;
    vec4 f1;
    vec4 f2;
    vec4 f3;
    vec4 f4;
};

layout(std140, binding = 3) uniform DispatchParamsUbo {
    uvec4 dispatchInfo; // x = gridX, y = dstRowOffset, z = srcPixelOffset, w = bandRows
};

vec3 glesReadRgb(uint idx) {
    uint base = idx * 3u;
    return vec3(srcRgb[base], srcRgb[base + 1u], srcRgb[base + 2u]);
}
vec3 glesReadAuxRgb(uint idx) {
    uint base = idx * 3u;
    return vec3(auxRgb[base], auxRgb[base + 1u], auxRgb[base + 2u]);
}
void glesWriteRgb(uint idx, vec3 v) {
    uint base = idx * 3u;
    dstRgb[base] = v.x;
    dstRgb[base + 1u] = v.y;
    dstRgb[base + 2u] = v.z;
}

#define HDR_CURVE_RANGES(idx) curveRanges[(idx)]
#define HDR_CURVE_TANGENTS(idx) curveTangents[(idx)]
#define HDR_CURVE_CTX_DECL
#define HDR_CURVE_CTX_ARG
#define HDR_LUT_SIZE editFlags2.x
#define HDR_LUT_SAMPLE(idx) glesReadAuxRgb((idx))
#define HDR_LUT_CTX_DECL
#define HDR_LUT_CTX_ARG
#define HDR_SPATIAL_CTX_DECL
#define HDR_SPATIAL_CTX_ARG
)glsl") + hdrCommonMathShaderBody() + R"glsl(
#define HDR_LOAD_RGB(idx) glesReadRgb((idx) - dispatchInfo.z)
#define HDR_LOAD_F1(idx) srcF1[(idx) - dispatchInfo.z]
)glsl" + hdrCommonSpatialShaderBody();
}

} // namespace detail

inline const std::string& glesHdrEditShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
shared float gsLocalMax[128];
void main() {
    uint tid = gl_LocalInvocationID.x;
    uint wgid = gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x;
    uint gid = wgid * 128u + tid;
    gsLocalMax[tid] = 0.0;

    uint dstW = editDims.z;
    uint dstH = (dispatchInfo.w != 0u) ? dispatchInfo.w : editDims.w;
    if (gid < dstW * dstH) {
        uint dx = gid % dstW;
        uint dy = gid / dstW;
        uint sx = dx;
        uint sy = dy;
        if (editMeta.z != 0u) {
            uint cx = dx + editMeta.w;
            uint cy = dy + editGeom.x;
            uint rotW = ((editGeom.y & 1u) != 0u) ? editDims.y : editDims.x;
            uint rotH = ((editGeom.y & 1u) != 0u) ? editDims.x : editDims.y;
            if (editGeom.z != 0u) cx = (rotW - 1u) - cx;
            if (editGeom.w != 0u) cy = (rotH - 1u) - cy;
            uint qt = editGeom.y & 3u;
            if (qt == 0u) { sx = cx; sy = cy; }
            else if (qt == 1u) { sx = cy; sy = (editDims.y - 1u) - cx; }
            else if (qt == 2u) { sx = (editDims.x - 1u) - cx; sy = (editDims.y - 1u) - cy; }
            else { sx = (editDims.x - 1u) - cy; sy = cx; }
        }
        vec3 px = glesReadRgb(sy * editDims.x + sx);
        if (!hdrIsFinite3(px)) {
            outFlags[0] = 1u;
            px = vec3(0.0, 0.0, 0.0);
        } else {
            px = px * (editWbExp.xyz * editWbExp.w);
            if (editMeta.y != 0u) {
                px = hdrApplyHdrToneAndSat(px, editTone0.x, editTone0.y, editTone0.z, editTone0.w);
            } else {
                px = hdrApplySdrToneAndSat(px, editTone0.x, editTone0.y, editTone0.z, editTone0.w);
            }
            if (editFlags0.x != 0u) {
                px = hdrApplyToneV2(
                    px, editTone1.x, editTone1.y,
                    curveCounts, curveFlags, parametricAmps, parametricSplits);
            }
            if (editTone1.w != 0.0) {
                px = hdrApplyVibrance(px, editTone1.w);
            }
            if (editFlags1.x != 0u) {
                px = hdrApplyHsl(
                    px,
                    editHslHue[0], editHslHue[1],
                    editHslSat[0], editHslSat[1],
                    editHslLight[0], editHslLight[1]);
            }
            if (editFlags1.y != 0u) {
                px = hdrApplyColorGrading(
                    px,
                    editGradingCoef[0].xyz, editGradingCoef[1].xyz,
                    editGradingCoef[2].xyz, editGradingCoef[3].xyz,
                    editGradingMix,
                    editGradingParams.x, editGradingParams.y,
                    editFlags1.z != 0u);
            }
            if (editFlags1.w != 0u) {
                px = hdrApplyLookExtrapolated(
                    px,
                    editLookScalars.x, editLookScalars.y, editLookScalars.z,
                    editDomainMin.xyz, editDomainMax.xyz);
            }
            if (editFlags2.y != 0u) {
                px = hdrApplyPeakLimit(px, editRendition.x);
            }
            if (editMeta.y == 0u && (editFlags2.w & 2u) != 0u) {
                px = hdrApplySdrToneAndSat(
                    px * editRendition.y,
                    editRendition.z, 0.0, 0.0, editRendition.w);
            }
            if (!hdrIsFinite3(px)) {
                outFlags[1] = 1u;
                px = vec3(0.0, 0.0, 0.0);
            }
        }
        glesWriteRgb(gid, px);
        if (editFlags2.z != 0u) {
            gsLocalMax[tid] = max(0.0, hdrLuminance(px));
        }
    }
    if (editFlags2.z != 0u) {
        barrier();
        for (uint stride = 64u; stride > 0u; stride >>= 1u) {
            if (tid < stride) {
                gsLocalMax[tid] = max(gsLocalMax[tid], gsLocalMax[tid + stride]);
            }
            barrier();
        }
        if (tid == 0u) {
            dstF1[wgid] = gsLocalMax[0];
        }
    }
}
)glsl";
    return s;
}

inline const std::string& glesHdrGeometryShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint dstW = p0.z;
    uint bandH = (dispatchInfo.w != 0u) ? dispatchInfo.w : p0.w;
    if (gid >= dstW * bandH) return;
    glesWriteRgb(gid, hdrApplyGeometryAt(
        gid % dstW, gid / dstW + dispatchInfo.y,
        p0.x, p0.y,
        p1.x, p1.y, p1.z,
        f0.x, f0.y, f0.z, f0.w,
        f1.x, f1.y, f1.z, f1.w,
        f2.y, f2.z));
}
)glsl";
    return s;
}

inline const std::string& glesHdrResampleHShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint dstW = p0.z;
    uint bandH = (dispatchInfo.w != 0u) ? dispatchInfo.w : p0.y;
    if (gid >= dstW * bandH) return;
    glesWriteRgb(gid, hdrResampleHorizontalAt(gid % dstW, gid / dstW, p0.x, dstW));
}
)glsl";
    return s;
}

inline const std::string& glesHdrResampleVShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint dstW = p0.z;
    uint dstH = p0.w;
    uint bandH = (dispatchInfo.w != 0u) ? dispatchInfo.w : dstH;
    if (gid >= dstW * bandH) return;
    glesWriteRgb(gid, hdrResampleVerticalAt(gid % dstW, gid / dstW + dispatchInfo.y, dstW, p0.y, dstH));
}
)glsl";
    return s;
}

inline const std::string& glesHdrDetailStopsShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint bandH = (dispatchInfo.w != 0u) ? dispatchInfo.w : p0.y;
    if (gid >= p0.x * bandH) return;
    dstF1[gid] = hdrDetailLogLuminance(glesReadRgb(gid));
}
)glsl";
    return s;
}

inline const std::string& glesHdrDetailBlurHShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint w = p0.x;
    uint h = p0.y;
    if (gid >= w * h) return;
    int x = int(gid % w);
    int y = int(gid / w);
    int r = int(p0.z);
    float sigma = max(1.0, float(r) * 0.5);
    float invTwoVar = 0.5 / (sigma * sigma);
    uint rowOff = uint(y) * w;
    float sum = 0.0;
    float wSum = 0.0;
    for (int k = -r; k <= r; ++k) {
        int nx = clamp(x + k, 0, int(w) - 1);
        float wt = exp(-float(k * k) * invTwoVar);
        sum += srcF1[rowOff + uint(nx)] * wt;
        wSum += wt;
    }
    dstF1[gid] = wSum > 0.0 ? (sum / wSum) : srcF1[gid];
}
)glsl";
    return s;
}

inline const std::string& glesHdrDetailBlurVShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint w = p0.x;
    uint h = p0.y;
    if (gid >= w * h) return;
    int x = int(gid % w);
    int y = int(gid / w);
    int r = int(p0.z);
    float sigma = max(1.0, float(r) * 0.5);
    float invTwoVar = 0.5 / (sigma * sigma);
    float sum = 0.0;
    float wSum = 0.0;
    for (int k = -r; k <= r; ++k) {
        int ny = clamp(y + k, 0, int(h) - 1);
        float wt = exp(-float(k * k) * invTwoVar);
        sum += srcF1[uint(ny) * w + uint(x)] * wt;
        wSum += wt;
    }
    dstF1[gid] = wSum > 0.0 ? (sum / wSum) : srcF1[gid];
}
)glsl";
    return s;
}

inline const std::string& glesHdrDetailVeilShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint w = p0.x;
    uint h = p0.y;
    uint step = max(1u, (max(w, h) + 127u) / 128u);
    uint sw = max(1u, (w + step - 1u) / step);
    uint sh = max(1u, (h + step - 1u) / step);
    if (gid >= sw * sh) return;
    uint sx = min(w - 1u, (gid % sw) * step);
    uint sy = min(h - 1u, (gid / sw) * step);
    dstF1[gid] = clamp(hdrLuminance(glesReadRgb(sy * w + sx)), 0.0, 0.3);
}
)glsl";
    return s;
}

inline const std::string& glesHdrDetailApplyShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint w = p0.x;
    uint h = p0.y;
    uint bandH = (dispatchInfo.w != 0u) ? dispatchInfo.w : h;
    if (gid >= w * bandH) return;
    glesWriteRgb(gid, hdrApplyDetailPixel(
        int(gid % w), int(gid / w + dispatchInfo.y), w, h, int(p0.z),
        f0.x, f0.y, f0.z, f0.w,
        f1.x, f1.y));
}
)glsl";
    return s;
}

inline const std::string& glesHdrEffectsShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint w = p0.x;
    uint h = p0.y;
    uint bandH = (dispatchInfo.w != 0u) ? dispatchInfo.w : h;
    if (gid >= w * bandH) return;
    glesWriteRgb(gid, hdrApplyExtendedEffects(
        glesReadRgb(gid),
        gid % w, gid / w + dispatchInfo.y, w, h,
        p0.z, p0.w,
        f1.y, f1.z, f1.w, f3.w,
        f0, f1.x,
        f2, p1.w,
        f4.x));
}
)glsl";
    return s;
}

inline const std::string& glesHdrOutputSharpenShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint w = p0.x;
    uint h = p0.y;
    uint bandH = (dispatchInfo.w != 0u) ? dispatchInfo.w : h;
    if (gid >= w * bandH) return;
    glesWriteRgb(gid, hdrApplyOutputSharpenPixel(
        int(gid % w), int(gid / w + dispatchInfo.y), w, h, f1.z, f1.y));
}
)glsl";
    return s;
}

inline const std::string& glesHdrAnalyzeLuminanceShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
shared uint gsLocalBins[258];
shared float gsLocalMax[128];
void main() {
    uint tid = gl_LocalInvocationID.x;
    uint wgid = gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x;
    uint gid = wgid * 128u + tid;
    gsLocalBins[tid] = 0u;
    gsLocalBins[tid + 128u] = 0u;
    if (tid < 2u) {
        gsLocalBins[256u + tid] = 0u;
    }
    gsLocalMax[tid] = 1.0;
    barrier();

    uint total = (dispatchInfo.w != 0u) ? (p0.x * dispatchInfo.w) : p0.z;
    if (gid < total) {
        vec3 px = glesReadRgb(gid);
        if (!hdrIsFinite3(px)) {
            atomicAdd(gsLocalBins[257], 1u);
        } else {
            float lum = hdrLuminance(px);
            float ev = lum > 0.0 ? log2(lum) : -8.0;
            int bin = clamp(int((clamp(ev, -8.0, 8.0) + 8.0) * 16.0), 0, 255);
            atomicAdd(gsLocalBins[uint(bin)], 1u);
            if (lum > 1.0) {
                atomicAdd(gsLocalBins[256], 1u);
            }
            gsLocalMax[tid] = max(1.0, lum);
        }
    }
    barrier();

    uint b0 = gsLocalBins[tid];
    if (b0 != 0u) atomicAdd(outFlags[tid], b0);
    uint b1 = gsLocalBins[tid + 128u];
    if (b1 != 0u) atomicAdd(outFlags[tid + 128u], b1);
    if (tid == 0u && gsLocalBins[256] != 0u) {
        atomicAdd(outFlags[256], gsLocalBins[256]);
    }
    if (tid == 1u && gsLocalBins[257] != 0u) {
        outFlags[257] = 1u;
    }
    for (uint stride = 64u; stride > 0u; stride >>= 1u) {
        if (tid < stride) {
            gsLocalMax[tid] = max(gsLocalMax[tid], gsLocalMax[tid + stride]);
        }
        barrier();
    }
    if (tid == 0u) {
        dstF1[wgid] = gsLocalMax[0];
    }
}
)glsl";
    return s;
}

inline const std::string& glesHdrMapDisplayShaderSource() {
    static const std::string s = detail::glesHdrPreamble() + R"glsl(
void main() {
    uint gid = (gl_WorkGroupID.y * dispatchInfo.x + gl_WorkGroupID.x) * 128u + gl_LocalInvocationID.x;
    uint w = p0.x;
    uint bandH = (dispatchInfo.w != 0u) ? dispatchInfo.w : p0.y;
    if (gid >= w * bandH) return;
    uint x = gid % w;
    uint y = gid / w;
    vec3 hdrPx = glesReadRgb(gid);
    vec3 sdrPx = glesReadAuxRgb(gid);
    if (!hdrIsFinite3(hdrPx) || !hdrIsFinite3(sdrPx)) {
        outFlags[0] = 1u;
        return;
    }
    vec3 c = hdrMapDisplayColor(hdrPx, sdrPx, p0.w, f0.x, f0.y, f0.z);
    uint strideWords = p1.x >> 2u;
    if ((p0.w & 16u) != 0u) {
        uint b8 = hdrLinearToSrgbUint8(c.z);
        uint g8 = hdrLinearToSrgbUint8(c.y);
        uint r8 = hdrLinearToSrgbUint8(c.x);
        outWords[y * strideWords + x] = b8 | (g8 << 8u) | (r8 << 16u) | (0xffu << 24u);
    } else {
        if (abs(c.x) > 65504.0 || abs(c.y) > 65504.0 || abs(c.z) > 65504.0) {
            outFlags[1] = 1u;
            return;
        }
        uint r16 = hdrFloatToHalf(c.x);
        uint g16 = hdrFloatToHalf(c.y);
        uint b16 = hdrFloatToHalf(c.z);
        uint wordOff = y * strideWords + x * 2u;
        outWords[wordOff] = r16 | (g16 << 16u);
        outWords[wordOff + 1u] = b16 | (0x3c00u << 16u);
    }
}
)glsl";
    return s;
}

} // namespace sony2fuji::hdr
