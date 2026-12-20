#pragma once

#include "backends/gpu/common/hdr_gpu_shader_common.h"

#include <string>

namespace sony2fuji::hdr {

inline const std::string& d3d11HdrShaderSource() {
    static const std::string source = std::string(R"hlsl(
#define HDR_F2 float2
#define HDR_F3 float3
#define HDR_F4 float4
#define HDR_U2 uint2
#define HDR_U3 uint3
#define HDR_U4 uint4
#define HDR_I2 int2
#define HDR_F2_C(x, y) float2((x), (y))
#define HDR_F3_C(x, y, z) float3((x), (y), (z))
#define HDR_F4_C(x, y, z, w) float4((x), (y), (z), (w))
#define HDR_U3_C(x, y, z) uint3((x), (y), (z))
#define HDR_U4_C(x, y, z, w) uint4((x), (y), (z), (w))
#define HDR_I2_C(x, y) int2((x), (y))
#define HDR_MIX(a, b, t) lerp((a), (b), (t))
#define HDR_MOD(x, y) fmod((x), (y))
#define HDR_F2U(x) asuint(x)
#define HDR_U2F(x) asfloat(x)
#define HDR_LOOP [loop]

cbuffer EditParamsCb : register(b0) {
    uint4 editDims;
    uint4 editMeta;
    uint4 editGeom;
    uint4 editFlags0;
    uint4 editFlags1;
    uint4 editFlags2;
    float4 editWbExp;
    float4 editTone0;
    float4 editTone1;
    float4 editRendition;
    float4 editLookScalars;
    float4 editDomainMin;
    float4 editDomainMax;
    float4 editHslHue[2];
    float4 editHslSat[2];
    float4 editHslLight[2];
    float4 editGradingCoef[4];
    float4 editGradingMix;
    float4 editGradingParams;
};

cbuffer CurveParamsCb : register(b1) {
    uint4 curveCounts;
    uint4 curveFlags;
    float4 parametricAmps;
    float4 parametricSplits;
    float4 curveRanges[128];
    float4 curveTangents[128];
};

cbuffer GeomParamsCb : register(b2) {
    uint4 geomDims;
    uint4 geomXform;
    float4 geomCrop;
    float4 geomCoeffs;
    float4 geomCanvas;
};

cbuffer ResampleParamsCb : register(b3) {
    uint4 resampleDims;
};

cbuffer DetailParamsCb : register(b4) {
    uint4 detailDims;
    float4 detailScalars;
    float4 detailExtra;
};

cbuffer EffectsParamsCb : register(b5) {
    uint4 fxDims;
    uint4 fxFlags;
    float4 fxVignette;
    float4 fxVignetteEx;
    float4 fxGrain;
    float4 fxGrainEx;
    float4 fxExtra;
};

cbuffer DisplayParamsCb : register(b6) {
    uint4 dispDims;
    uint4 dispStrides;
    float4 dispHeadroom;
};

cbuffer DispatchParamsCb : register(b7) {
    uint4 dispatchGrid; // x = numGroupsX, y = dstRowOffset, z = srcPixelOffset, w = bandRows (0 = full height)
};

StructuredBuffer<float3> srcRgb : register(t0);
StructuredBuffer<float3> auxRgb : register(t1);
StructuredBuffer<float> srcF1 : register(t2);
StructuredBuffer<float> auxF1 : register(t3);

RWStructuredBuffer<float3> dstRgb : register(u0);
RWStructuredBuffer<float> dstF1 : register(u1);
RWStructuredBuffer<uint> outFlags : register(u2);
RWByteAddressBuffer outBytes : register(u3);

#define HDR_CURVE_RANGES(idx) curveRanges[(idx)]
#define HDR_CURVE_TANGENTS(idx) curveTangents[(idx)]
#define HDR_CURVE_CTX_DECL
#define HDR_CURVE_CTX_ARG
#define HDR_LUT_SIZE editFlags2.x
#define HDR_LUT_SAMPLE(idx) auxRgb[(idx)]
#define HDR_LUT_CTX_DECL
#define HDR_LUT_CTX_ARG
#define HDR_SPATIAL_CTX_DECL
#define HDR_SPATIAL_CTX_ARG
)hlsl") + hdrCommonMathShaderBody() + R"hlsl(
#define HDR_LOAD_RGB(idx) srcRgb[(idx) - dispatchGrid.z]
#define HDR_LOAD_F1(idx) srcF1[(idx) - dispatchGrid.z]
)hlsl" + hdrCommonSpatialShaderBody() + R"hlsl(

groupshared float gsLocalMax[256];
groupshared uint gsLocalBins[258];

[numthreads(256, 1, 1)]
void hdr_edit_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint tid = gtId.x;
    uint wgid = groupId.y * dispatchGrid.x + groupId.x;
    uint gid = wgid * 256u + tid;
    gsLocalMax[tid] = 0.0;

    uint dstW = editDims.z;
    uint dstH = editDims.w;
    uint bandH = dispatchGrid.w != 0u ? dispatchGrid.w : dstH;
    if (gid < dstW * bandH) {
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
        float3 px = srcRgb[sy * editDims.x + sx];
        if (!hdrIsFinite3(px)) {
            outFlags[0] = 1u;
            px = float3(0.0, 0.0, 0.0);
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
                px = float3(0.0, 0.0, 0.0);
            }
        }
        dstRgb[gid] = px;
        if (editFlags2.z != 0u) {
            gsLocalMax[tid] = max(0.0, hdrLuminance(px));
        }
    }
    if (editFlags2.z != 0u) {
        GroupMemoryBarrierWithGroupSync();
        for (uint stride = 128u; stride > 0u; stride >>= 1u) {
            if (tid < stride) {
                gsLocalMax[tid] = max(gsLocalMax[tid], gsLocalMax[tid + stride]);
            }
            GroupMemoryBarrierWithGroupSync();
        }
        if (tid == 0u) {
            dstF1[wgid] = gsLocalMax[0];
        }
    }
}

[numthreads(256, 1, 1)]
void hdr_geometry_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint dstW = geomDims.z;
    uint dstH = geomDims.w;
    uint bandH = dispatchGrid.w != 0u ? dispatchGrid.w : dstH;
    if (gid >= dstW * bandH) return;
    uint dy = dispatchGrid.y + (gid / dstW);
    dstRgb[gid] = hdrApplyGeometryAt(
        gid % dstW, dy,
        geomDims.x, geomDims.y,
        geomXform.x, geomXform.y, geomXform.z,
        geomCrop.x, geomCrop.y, geomCrop.z, geomCrop.w,
        geomCoeffs.x, geomCoeffs.y, geomCoeffs.z, geomCoeffs.w,
        geomCanvas.y, geomCanvas.z);
}

[numthreads(256, 1, 1)]
void hdr_resample_h_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint dstW = resampleDims.z;
    uint srcH = resampleDims.y;
    uint bandH = dispatchGrid.w != 0u ? dispatchGrid.w : srcH;
    if (gid >= dstW * bandH) return;
    dstRgb[gid] = hdrResampleHorizontalAt(gid % dstW, gid / dstW, resampleDims.x, dstW);
}

[numthreads(256, 1, 1)]
void hdr_resample_v_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint dstW = resampleDims.z;
    uint dstH = resampleDims.w;
    uint bandH = dispatchGrid.w != 0u ? dispatchGrid.w : dstH;
    if (gid >= dstW * bandH) return;
    uint dy = dispatchGrid.y + (gid / dstW);
    dstRgb[gid] = hdrResampleVerticalAt(gid % dstW, dy, dstW, resampleDims.y, dstH);
}

[numthreads(256, 1, 1)]
void hdr_detail_stops_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint bandH = dispatchGrid.w != 0u ? dispatchGrid.w : detailDims.y;
    if (gid >= detailDims.x * bandH) return;
    dstF1[gid] = hdrDetailLogLuminance(srcRgb[gid]);
}

[numthreads(256, 1, 1)]
void hdr_detail_veil_sample_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint w = detailDims.x;
    uint h = detailDims.y;
    uint step = max(1u, (max(w, h) + 127u) / 128u);
    uint sw = max(1u, (w + step - 1u) / step);
    uint sh = max(1u, (h + step - 1u) / step);
    if (gid >= sw * sh) return;
    uint sx = min(w - 1u, (gid % sw) * step);
    uint sy = min(h - 1u, (gid / sw) * step);
    dstF1[gid] = clamp(hdrLuminance(srcRgb[sy * w + sx]), 0.0, 0.3);
}

[numthreads(256, 1, 1)]
void hdr_detail_apply_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint w = detailDims.x;
    uint h = detailDims.y;
    uint bandH = dispatchGrid.w != 0u ? dispatchGrid.w : h;
    if (gid >= w * bandH) return;
    uint gy = dispatchGrid.y + (gid / w);
    dstRgb[gid] = hdrApplyDetailPixel(
        int(gid % w), int(gy), w, h, int(detailDims.z),
        detailScalars.x, detailScalars.y, detailScalars.z, detailScalars.w,
        detailExtra.x, detailExtra.y);
}

[numthreads(256, 1, 1)]
void hdr_effects_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint w = fxDims.x;
    uint h = fxDims.y;
    uint bandH = dispatchGrid.w != 0u ? dispatchGrid.w : h;
    if (gid >= w * bandH) return;
    uint gy = dispatchGrid.y + (gid / w);
    dstRgb[gid] = hdrApplyExtendedEffects(
        srcRgb[gid],
        gid % w, gy, w, h,
        fxDims.z, fxDims.w,
        fxVignetteEx.y, fxVignetteEx.z, fxVignetteEx.w, fxGrainEx.w,
        fxVignette, fxVignetteEx.x,
        fxGrain, fxFlags.w,
        fxExtra.x);
}

[numthreads(256, 1, 1)]
void hdr_output_sharpen_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint w = detailDims.x;
    uint h = detailDims.y;
    uint bandH = dispatchGrid.w != 0u ? dispatchGrid.w : h;
    if (gid >= w * bandH) return;
    uint gy = dispatchGrid.y + (gid / w);
    dstRgb[gid] = hdrApplyOutputSharpenPixel(
        int(gid % w), int(gy), w, h, detailExtra.z, detailExtra.y);
}

[numthreads(256, 1, 1)]
void hdr_analyze_luminance_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint tid = gtId.x;
    uint wgid = groupId.y * dispatchGrid.x + groupId.x;
    uint gid = wgid * 256u + tid;
    if (tid < 256u) {
        gsLocalBins[tid] = 0u;
    }
    if (tid < 2u) {
        gsLocalBins[256u + tid] = 0u;
    }
    gsLocalMax[tid] = 1.0;
    GroupMemoryBarrierWithGroupSync();

    if (gid < dispDims.z) {
        float3 px = srcRgb[gid];
        if (!hdrIsFinite3(px)) {
            uint dummy = 0u;
            InterlockedOr(gsLocalBins[257], 1u, dummy);
        } else {
            float lum = hdrLuminance(px);
            float ev = lum > 0.0 ? log2(lum) : -8.0;
            int bin = clamp(int((clamp(ev, -8.0, 8.0) + 8.0) * 16.0), 0, 255);
            uint dummy = 0u;
            InterlockedAdd(gsLocalBins[uint(bin)], 1u, dummy);
            if (lum > 1.0) {
                InterlockedAdd(gsLocalBins[256], 1u, dummy);
            }
            gsLocalMax[tid] = max(1.0, lum);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (tid < 256u) {
        uint v = gsLocalBins[tid];
        if (v != 0u) {
            uint dummy = 0u;
            InterlockedAdd(outFlags[tid], v, dummy);
        }
    }
    if (tid == 0u && gsLocalBins[256] != 0u) {
        uint dummy = 0u;
        InterlockedAdd(outFlags[256], gsLocalBins[256], dummy);
    }
    if (tid == 1u && gsLocalBins[257] != 0u) {
        outFlags[257] = 1u;
    }
    for (uint stride = 128u; stride > 0u; stride >>= 1u) {
        if (tid < stride) {
            gsLocalMax[tid] = max(gsLocalMax[tid], gsLocalMax[tid + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (tid == 0u) {
        dstF1[wgid] = gsLocalMax[0];
    }
}

[numthreads(256, 1, 1)]
void hdr_map_display_main(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint gid = (groupId.y * dispatchGrid.x + groupId.x) * 256u + gtId.x;
    uint w = dispDims.x;
    uint h = dispDims.y;
    if (gid >= w * h) return;
    uint x = gid % w;
    uint y = gid / w;
    float3 hdrPx = srcRgb[gid];
    float3 sdrPx = auxRgb[gid];
    if (!hdrIsFinite3(hdrPx) || !hdrIsFinite3(sdrPx)) {
        InterlockedMin(outFlags[0], gid);
        return;
    }
    float3 c = hdrMapDisplayColor(
        hdrPx, sdrPx, dispDims.w, dispHeadroom.x, dispHeadroom.y, dispHeadroom.z);
    uint strideBytes = dispStrides.x;
    if ((dispDims.w & 16u) != 0u) {
        uint b8 = hdrLinearToSrgbUint8(c.z);
        uint g8 = hdrLinearToSrgbUint8(c.y);
        uint r8 = hdrLinearToSrgbUint8(c.x);
        uint packed = b8 | (g8 << 8u) | (r8 << 16u) | (0xffu << 24u);
        outBytes.Store(y * strideBytes + x * 4u, packed);
    } else {
        if (abs(c.x) > 65504.0 || abs(c.y) > 65504.0 || abs(c.z) > 65504.0) {
            InterlockedMin(outFlags[1], gid);
            return;
        }
        uint r16 = hdrFloatToHalf(c.x);
        uint g16 = hdrFloatToHalf(c.y);
        uint b16 = hdrFloatToHalf(c.z);
        uint2 packed = uint2(r16 | (g16 << 16u), b16 | (0x3c00u << 16u));
        outBytes.Store2(y * strideBytes + x * 8u, packed);
    }
}
)hlsl";
    return source;
}

// 共享 DXGI HDR 表面的呈现着色器（d3d11_hdr.cpp 使用）；放在头文件里让 d3d11_shader_tests 能冷编译它。
inline const std::string& d3d11HdrDisplaySurfaceShaderSource() {
    static const std::string source = std::string(R"hlsl(
#define HDR_F2 float2
#define HDR_F3 float3
#define HDR_F4 float4
#define HDR_U2 uint2
#define HDR_U3 uint3
#define HDR_U4 uint4
#define HDR_I2 int2
#define HDR_F2_C(x, y) float2((x), (y))
#define HDR_F3_C(x, y, z) float3((x), (y), (z))
#define HDR_F4_C(x, y, z, w) float4((x), (y), (z), (w))
#define HDR_U3_C(x, y, z) uint3((x), (y), (z))
#define HDR_U4_C(x, y, z, w) uint4((x), (y), (z), (w))
#define HDR_I2_C(x, y) int2((x), (y))
#define HDR_MIX(a, b, t) lerp((a), (b), (t))
#define HDR_MOD(x, y) fmod((x), (y))
#define HDR_F2U(x) asuint(x)
#define HDR_U2F(x) asfloat(x)
#define HDR_LOOP [loop]
#define HDR_CURVE_RANGES(idx) float4(0.0, 0.0, 0.0, 0.0)
#define HDR_CURVE_TANGENTS(idx) float4(0.0, 0.0, 0.0, 0.0)
#define HDR_CURVE_CTX_DECL
#define HDR_CURVE_CTX_ARG
#define HDR_LUT_SIZE 0u
#define HDR_LUT_SAMPLE(idx) float3(0.0, 0.0, 0.0)
#define HDR_LUT_CTX_DECL
#define HDR_LUT_CTX_ARG
#define HDR_SPATIAL_CTX_DECL
#define HDR_SPATIAL_CTX_ARG
cbuffer DisplayParamsCb : register(b0) {
    uint4 dispDims;
    uint4 dispStrides;
    float4 dispHeadroom;
};
StructuredBuffer<float3> srcRgb : register(t0);
StructuredBuffer<float3> auxRgb : register(t1);
RWStructuredBuffer<uint> outFlags : register(u2);
)hlsl") + hdrCommonMathShaderBody() + R"hlsl(
void hdr_map_display_surface_vs(uint id : SV_VertexID, out float4 pos : SV_POSITION) {
    float2 uv = float2((id << 1) & 2u, id & 2u);
    pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}
float4 hdr_map_display_surface_ps(float4 pos : SV_POSITION) : SV_TARGET {
    uint w = dispDims.x;
    uint h = dispDims.y;
    uint x = min(uint(pos.x), w - 1u);
    uint y = min(uint(pos.y), h - 1u);
    uint gid = y * w + x;
    float3 hdrPx = srcRgb[gid];
    float3 sdrPx = auxRgb[gid];
    if (!hdrIsFinite3(hdrPx) || !hdrIsFinite3(sdrPx)) {
        InterlockedMin(outFlags[0], gid);
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    float3 c = hdrMapDisplayColor(hdrPx, sdrPx, dispDims.w, dispHeadroom.x, dispHeadroom.y, dispHeadroom.z);
    if ((dispDims.w & 16u) != 0u) {
        float r = float(hdrLinearToSrgbUint8(c.x)) / 255.0;
        float g = float(hdrLinearToSrgbUint8(c.y)) / 255.0;
        float b = float(hdrLinearToSrgbUint8(c.z)) / 255.0;
        return float4(r, g, b, 1.0);
    }
    if (abs(c.x) > 65504.0 || abs(c.y) > 65504.0 || abs(c.z) > 65504.0) {
        InterlockedMin(outFlags[1], gid);
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    return float4(c.x, c.y, c.z, 1.0);
}
)hlsl";
    return source;
}

} // namespace sony2fuji::hdr
