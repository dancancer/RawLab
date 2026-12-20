#pragma once

#include "backends/gpu/common/hdr_gpu_shader_common.h"

#include <string>

namespace sony2fuji::hdr {

inline const std::string& metalHdrShaderSource() {
    static const std::string source = std::string(R"metal(
#include <metal_stdlib>
using namespace metal;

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
#define HDR_MIX(a, b, t) mix((a), (b), (t))
#define HDR_MOD(x, y) fmod((x), (y))
#define HDR_F2U(x) as_type<uint>(x)
#define HDR_U2F(x) as_type<float>(x)
#define HDR_LOOP

struct MetalHdrEditParams {
    uint4 dims;
    uint4 meta;
    uint4 geom;
    uint4 flags0;
    uint4 flags1;
    uint4 flags2;
    float4 wbExp;
    float4 tone0;
    float4 tone1;
    float4 rendition;
    float4 lookScalars;
    float4 domainMin;
    float4 domainMax;
    float4 hslHue[2];
    float4 hslSat[2];
    float4 hslLight[2];
    float4 gradingCoef[4];
    float4 gradingMix;
    float4 gradingParams;
};

struct MetalHdrCurveParams {
    uint4 counts;
    uint4 flags;
    float4 parametricAmps;
    float4 parametricSplits;
    float4 ranges[128];
    float4 tangents[128];
};

struct MetalHdrGeomParams {
    uint4 dims;
    uint4 xform;
    float4 crop;
    float4 coeffs;
    float4 canvas;
};

struct MetalHdrResampleParams {
    uint4 dims;
};

struct MetalHdrDetailParams {
    uint4 dims;
    float4 scalars;
    float4 extra;
};

struct MetalHdrEffectsParams {
    uint4 dims;
    uint4 flags;
    float4 vignette;
    float4 vignetteEx;
    float4 grain;
    float4 grainEx;
    float4 extra;
};

struct MetalHdrDisplayParams {
    uint4 dims;
    uint4 strides;
    float4 headroom;
};

)metal") + R"metal(
#define HDR_CURVE_RANGES(idx) curveBuf.ranges[idx]
#define HDR_CURVE_TANGENTS(idx) curveBuf.tangents[idx]
#define HDR_CURVE_CTX_DECL , constant MetalHdrCurveParams& curveBuf
#define HDR_CURVE_CTX_ARG , curveBuf
#define HDR_LUT_SIZE lutSize
#define HDR_LUT_SAMPLE(idx) float3(lutBuf[idx])
#define HDR_LUT_CTX_DECL , device const packed_float3* lutBuf, uint lutSize
#define HDR_LUT_CTX_ARG , lutBuf, lutSize
#define HDR_SPATIAL_CTX_DECL , device const packed_float3* spatialSrc, device const float* stopsBuf, uint srcPixelOffset
#define HDR_SPATIAL_CTX_ARG , spatialSrc, stopsBuf, srcPixelOffset
)metal" + hdrCommonMathShaderBody() + R"metal(

inline float3 metalLoadRgb(device const packed_float3* buf, uint idx) {
    return float3(buf[idx]);
}
inline float metalLoadF1(device const float* buf, uint idx) {
    return buf[idx];
}

#define HDR_LOAD_RGB(idx) metalLoadRgb(spatialSrc, (idx) - srcPixelOffset)
#define HDR_LOAD_F1(idx) metalLoadF1(stopsBuf, (idx) - srcPixelOffset)
)metal" + hdrCommonSpatialShaderBody() + R"metal(

kernel void hdr_edit_kernel(
    device const packed_float3* src [[buffer(0)]],
    device packed_float3* dst [[buffer(1)]],
    device const packed_float3* lutBuf [[buffer(2)]],
    constant MetalHdrEditParams& editParams [[buffer(3)]],
    constant MetalHdrCurveParams& curveBuf [[buffer(4)]],
    device atomic_uint* errFlags [[buffer(5)]],
    device float* groupPeaks [[buffer(6)]],
    constant uint4& band [[buffer(7)]],
    uint gid [[thread_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]],
    uint tpg [[threads_per_threadgroup]],
    uint wgid [[threadgroup_position_in_grid]]) {
    threadgroup float localMax[256];
    localMax[tid] = 0.0f;

    uint dstW = editParams.dims.z;
    uint dstH = (band.z != 0u) ? band.z : editParams.dims.w;
    uint total = dstW * dstH;
    if (gid < total) {
        uint dx = gid % dstW;
        uint dy = gid / dstW;
        uint sx = dx;
        uint sy = dy;
        if (editParams.meta.z != 0u) {
            uint cx = dx + editParams.meta.w;
            uint cy = dy + editParams.geom.x;
            uint rotW = ((editParams.geom.y & 1u) != 0u) ? editParams.dims.y : editParams.dims.x;
            uint rotH = ((editParams.geom.y & 1u) != 0u) ? editParams.dims.x : editParams.dims.y;
            if (editParams.geom.z != 0u) cx = (rotW - 1u) - cx;
            if (editParams.geom.w != 0u) cy = (rotH - 1u) - cy;
            uint qt = editParams.geom.y & 3u;
            if (qt == 0u) { sx = cx; sy = cy; }
            else if (qt == 1u) { sx = cy; sy = (editParams.dims.y - 1u) - cx; }
            else if (qt == 2u) { sx = (editParams.dims.x - 1u) - cx; sy = (editParams.dims.y - 1u) - cy; }
            else { sx = (editParams.dims.x - 1u) - cy; sy = cx; }
        }
        float3 px = float3(src[sy * editParams.dims.x + sx]);
        if (!hdrIsFinite3(px)) {
            atomic_store_explicit(&errFlags[0], 1u, memory_order_relaxed);
            px = float3(0.0f);
        } else {
            px = px * (editParams.wbExp.xyz * editParams.wbExp.w);
            if (editParams.meta.y != 0u) {
                px = hdrApplyHdrToneAndSat(px, editParams.tone0.x, editParams.tone0.y, editParams.tone0.z, editParams.tone0.w);
            } else {
                px = hdrApplySdrToneAndSat(px, editParams.tone0.x, editParams.tone0.y, editParams.tone0.z, editParams.tone0.w);
            }
            if (editParams.flags0.x != 0u) {
                px = hdrApplyToneV2(
                    px, editParams.tone1.x, editParams.tone1.y,
                    curveBuf.counts, curveBuf.flags,
                    curveBuf.parametricAmps, curveBuf.parametricSplits,
                    curveBuf);
            }
            if (editParams.tone1.w != 0.0f) {
                px = hdrApplyVibrance(px, editParams.tone1.w);
            }
            if (editParams.flags1.x != 0u) {
                px = hdrApplyHsl(
                    px,
                    editParams.hslHue[0], editParams.hslHue[1],
                    editParams.hslSat[0], editParams.hslSat[1],
                    editParams.hslLight[0], editParams.hslLight[1]);
            }
            if (editParams.flags1.y != 0u) {
                px = hdrApplyColorGrading(
                    px,
                    editParams.gradingCoef[0].xyz, editParams.gradingCoef[1].xyz,
                    editParams.gradingCoef[2].xyz, editParams.gradingCoef[3].xyz,
                    editParams.gradingMix,
                    editParams.gradingParams.x, editParams.gradingParams.y,
                    editParams.flags1.z != 0u);
            }
            if (editParams.flags1.w != 0u) {
                px = hdrApplyLookExtrapolated(
                    px,
                    editParams.lookScalars.x, editParams.lookScalars.y, editParams.lookScalars.z,
                    editParams.domainMin.xyz, editParams.domainMax.xyz,
                    lutBuf, editParams.flags2.x);
            }
            if (editParams.flags2.y != 0u) {
                px = hdrApplyPeakLimit(px, editParams.rendition.x);
            }
            if (editParams.meta.y == 0u && (editParams.flags2.w & 2u) != 0u) {
                px = hdrApplySdrToneAndSat(
                    px * editParams.rendition.y,
                    editParams.rendition.z, 0.0f, 0.0f, editParams.rendition.w);
            }
            if (!hdrIsFinite3(px)) {
                atomic_store_explicit(&errFlags[1], 1u, memory_order_relaxed);
                px = float3(0.0f);
            }
        }
        dst[gid] = packed_float3(px);
        if (editParams.flags2.z != 0u) {
            localMax[tid] = max(0.0f, hdrLuminance(px));
        }
    }
    if (editParams.flags2.z != 0u) {
        threadgroup_barrier(mem_flags::mem_threadgroup);
        for (uint stride = tpg >> 1u; stride > 0u; stride >>= 1u) {
            if (tid < stride) {
                localMax[tid] = max(localMax[tid], localMax[tid + stride]);
            }
            threadgroup_barrier(mem_flags::mem_threadgroup);
        }
        if (tid == 0u) {
            groupPeaks[wgid] = localMax[0];
        }
    }
}

kernel void hdr_geometry_kernel(
    device const packed_float3* spatialSrc [[buffer(0)]],
    device packed_float3* dst [[buffer(1)]],
    constant MetalHdrGeomParams& gp [[buffer(2)]],
    device const float* stopsBuf [[buffer(3)]],
    constant uint4& band [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    uint dstW = gp.dims.z;
    uint bandH = (band.z != 0u) ? band.z : gp.dims.w;
    if (gid >= dstW * bandH) return;
    uint dx = gid % dstW;
    uint dy = gid / dstW + band.x;
    float3 px = hdrApplyGeometryAt(
        dx, dy,
        gp.dims.x, gp.dims.y,
        gp.xform.x, gp.xform.y, gp.xform.z,
        gp.crop.x, gp.crop.y, gp.crop.z, gp.crop.w,
        gp.coeffs.x, gp.coeffs.y, gp.coeffs.z, gp.coeffs.w,
        gp.canvas.y, gp.canvas.z,
        spatialSrc, stopsBuf, band.y);
    dst[gid] = packed_float3(px);
}

kernel void hdr_resample_h_kernel(
    device const packed_float3* spatialSrc [[buffer(0)]],
    device packed_float3* dst [[buffer(1)]],
    constant MetalHdrResampleParams& rp [[buffer(2)]],
    device const float* stopsBuf [[buffer(3)]],
    constant uint4& band [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    uint dstW = rp.dims.z;
    uint bandH = (band.z != 0u) ? band.z : rp.dims.y;
    if (gid >= dstW * bandH) return;
    uint dx = gid % dstW;
    uint dy = gid / dstW;
    dst[gid] = packed_float3(hdrResampleHorizontalAt(dx, dy, rp.dims.x, dstW, spatialSrc, stopsBuf, band.y));
}

kernel void hdr_resample_v_kernel(
    device const packed_float3* spatialSrc [[buffer(0)]],
    device packed_float3* dst [[buffer(1)]],
    constant MetalHdrResampleParams& rp [[buffer(2)]],
    device const float* stopsBuf [[buffer(3)]],
    constant uint4& band [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    uint dstW = rp.dims.z;
    uint dstH = rp.dims.w;
    uint bandH = (band.z != 0u) ? band.z : dstH;
    if (gid >= dstW * bandH) return;
    uint dx = gid % dstW;
    uint dy = gid / dstW + band.x;
    dst[gid] = packed_float3(hdrResampleVerticalAt(dx, dy, dstW, rp.dims.y, dstH, spatialSrc, stopsBuf, band.y));
}

kernel void hdr_detail_stops_kernel(
    device const packed_float3* src [[buffer(0)]],
    device float* stopsDst [[buffer(1)]],
    constant MetalHdrDetailParams& dp [[buffer(2)]],
    constant uint4& band [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    uint bandH = (band.z != 0u) ? band.z : dp.dims.y;
    uint total = dp.dims.x * bandH;
    if (gid >= total) return;
    stopsDst[gid] = hdrDetailLogLuminance(float3(src[gid]));
}

kernel void hdr_detail_veil_sample_kernel(
    device const packed_float3* spatialSrc [[buffer(0)]],
    device float* veilOut [[buffer(1)]],
    constant MetalHdrDetailParams& dp [[buffer(2)]],
    device const float* stopsBuf [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    uint w = dp.dims.x;
    uint h = dp.dims.y;
    uint step = max(1u, (max(w, h) + 127u) / 128u);
    uint sw = max(1u, (w + step - 1u) / step);
    uint sh = max(1u, (h + step - 1u) / step);
    if (gid >= sw * sh) return;
    uint sx = min(w - 1u, (gid % sw) * step);
    uint sy = min(h - 1u, (gid / sw) * step);
    float lum = hdrLuminance(float3(spatialSrc[sy * w + sx]));
    veilOut[gid] = clamp(lum, 0.0f, 0.3f);
}

kernel void hdr_detail_apply_kernel(
    device const packed_float3* spatialSrc [[buffer(0)]],
    device packed_float3* dst [[buffer(1)]],
    device const float* stopsBuf [[buffer(2)]],
    constant MetalHdrDetailParams& dp [[buffer(3)]],
    constant uint4& band [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    uint w = dp.dims.x;
    uint h = dp.dims.y;
    uint bandH = (band.z != 0u) ? band.z : h;
    if (gid >= w * bandH) return;
    int x = int(gid % w);
    int y = int(gid / w + band.x);
    dst[gid] = packed_float3(hdrApplyDetailPixel(
        x, y, w, h, int(dp.dims.z),
        dp.scalars.x, dp.scalars.y, dp.scalars.z, dp.scalars.w,
        dp.extra.x, dp.extra.y,
        spatialSrc, stopsBuf, band.y));
}

kernel void hdr_effects_kernel(
    device const packed_float3* src [[buffer(0)]],
    device packed_float3* dst [[buffer(1)]],
    constant MetalHdrEffectsParams& fx [[buffer(2)]],
    constant uint4& band [[buffer(3)]],
    uint gid [[thread_position_in_grid]]) {
    uint w = fx.dims.x;
    uint h = fx.dims.y;
    uint bandH = (band.z != 0u) ? band.z : h;
    if (gid >= w * bandH) return;
    uint x = gid % w;
    uint y = gid / w + band.x;
    dst[gid] = packed_float3(hdrApplyExtendedEffects(
        float3(src[gid]),
        x, y, w, h,
        fx.dims.z, fx.dims.w,
        fx.vignetteEx.y, fx.vignetteEx.z, fx.vignetteEx.w, fx.grainEx.w,
        fx.vignette, fx.vignetteEx.x,
        fx.grain, fx.flags.w,
        fx.extra.x));
}

kernel void hdr_output_sharpen_kernel(
    device const packed_float3* spatialSrc [[buffer(0)]],
    device packed_float3* dst [[buffer(1)]],
    constant MetalHdrDetailParams& dp [[buffer(2)]],
    device const float* stopsBuf [[buffer(3)]],
    constant uint4& band [[buffer(4)]],
    uint gid [[thread_position_in_grid]]) {
    uint w = dp.dims.x;
    uint h = dp.dims.y;
    uint bandH = (band.z != 0u) ? band.z : h;
    if (gid >= w * bandH) return;
    int x = int(gid % w);
    int y = int(gid / w + band.x);
    dst[gid] = packed_float3(hdrApplyOutputSharpenPixel(x, y, w, h, dp.extra.z, dp.extra.y, spatialSrc, stopsBuf, band.y));
}

kernel void hdr_analyze_luminance_kernel(
    device const packed_float3* src [[buffer(0)]],
    device atomic_uint* bins [[buffer(1)]],
    device float* groupPeaks [[buffer(2)]],
    constant MetalHdrDisplayParams& dp [[buffer(3)]],
    constant uint4& band [[buffer(4)]],
    uint gid [[thread_position_in_grid]],
    uint tid [[thread_position_in_threadgroup]],
    uint tpg [[threads_per_threadgroup]],
    uint wgid [[threadgroup_position_in_grid]]) {
    threadgroup atomic_uint localBins[258];
    threadgroup float localMax[256];
    for (uint i = tid; i < 258u; i += tpg) {
        atomic_store_explicit(&localBins[i], 0u, memory_order_relaxed);
    }
    localMax[tid] = 1.0f;
    threadgroup_barrier(mem_flags::mem_threadgroup);

    uint total = (band.z != 0u) ? (dp.dims.x * band.z) : dp.dims.z;
    if (gid < total) {
        float3 px = float3(src[gid]);
        if (!hdrIsFinite3(px)) {
            atomic_store_explicit(&localBins[257], 1u, memory_order_relaxed);
        } else {
            float lum = hdrLuminance(px);
            float ev = lum > 0.0f ? log2(lum) : -8.0f;
            int bin = clamp(int((clamp(ev, -8.0f, 8.0f) + 8.0f) * 16.0f), 0, 255);
            atomic_fetch_add_explicit(&localBins[uint(bin)], 1u, memory_order_relaxed);
            if (lum > 1.0f) {
                atomic_fetch_add_explicit(&localBins[256], 1u, memory_order_relaxed);
            }
            localMax[tid] = max(1.0f, lum);
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);
    for (uint i = tid; i < 258u; i += tpg) {
        uint val = atomic_load_explicit(&localBins[i], memory_order_relaxed);
        if (val != 0u) {
            if (i == 257u) {
                atomic_store_explicit(&bins[i], 1u, memory_order_relaxed);
            } else {
                atomic_fetch_add_explicit(&bins[i], val, memory_order_relaxed);
            }
        }
    }
    for (uint stride = tpg >> 1u; stride > 0u; stride >>= 1u) {
        if (tid < stride) {
            localMax[tid] = max(localMax[tid], localMax[tid + stride]);
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
    if (tid == 0u) {
        groupPeaks[wgid] = localMax[0];
    }
}

kernel void hdr_map_display_kernel(
    device const packed_float3* hdrBuf [[buffer(0)]],
    device const packed_float3* sdrBuf [[buffer(1)]],
    device uchar* outBytes [[buffer(2)]],
    device atomic_uint* errFlags [[buffer(3)]],
    constant MetalHdrDisplayParams& dp [[buffer(4)]],
    constant uint4& band [[buffer(5)]],
    uint gid [[thread_position_in_grid]]) {
    uint w = dp.dims.x;
    uint bandH = (band.z != 0u) ? band.z : dp.dims.y;
    if (gid >= w * bandH) return;
    uint x = gid % w;
    uint y = gid / w;
    uint globalIdx = (y + band.x) * w + x;
    float3 hdrPx = float3(hdrBuf[gid]);
    float3 sdrPx = float3(sdrBuf[gid]);
    if (!hdrIsFinite3(hdrPx) || !hdrIsFinite3(sdrPx)) {
        atomic_fetch_min_explicit(&errFlags[0], globalIdx, memory_order_relaxed);
        return;
    }
    float3 c = hdrMapDisplayColor(
        hdrPx, sdrPx, dp.dims.w, dp.headroom.x, dp.headroom.y, dp.headroom.z);
    uint strideBytes = dp.strides.x;
    if ((dp.dims.w & 16u) != 0u) {
        uint off = y * strideBytes + x * 4u;
        outBytes[off + 0u] = uchar(hdrLinearToSrgbUint8(c.z));
        outBytes[off + 1u] = uchar(hdrLinearToSrgbUint8(c.y));
        outBytes[off + 2u] = uchar(hdrLinearToSrgbUint8(c.x));
        outBytes[off + 3u] = uchar(255);
    } else {
        if (abs(c.x) > 65504.0f || abs(c.y) > 65504.0f || abs(c.z) > 65504.0f) {
            atomic_fetch_min_explicit(&errFlags[1], globalIdx, memory_order_relaxed);
            return;
        }
        uint r16 = hdrFloatToHalf(c.x);
        uint g16 = hdrFloatToHalf(c.y);
        uint b16 = hdrFloatToHalf(c.z);
        uint off = y * strideBytes + x * 8u;
        device ushort* out16 = (device ushort*)(outBytes + off);
        out16[0] = ushort(r16);
        out16[1] = ushort(g16);
        out16[2] = ushort(b16);
        out16[3] = ushort(0x3c00u);
    }
}

kernel void hdr_map_display_texture_kernel(
    device const packed_float3* hdrBuf [[buffer(0)]],
    device const packed_float3* sdrBuf [[buffer(1)]],
    texture2d<float, access::write> outTex [[texture(0)]],
    device atomic_uint* errFlags [[buffer(2)]],
    constant MetalHdrDisplayParams& dp [[buffer(3)]],
    constant uint4& band [[buffer(4)]],
    uint2 gid [[thread_position_in_grid]]) {
    uint w = dp.dims.x;
    uint bandH = (band.z != 0u) ? band.z : dp.dims.y;
    if (gid.x >= w || gid.y >= bandH) return;
    uint localIdx = gid.y * w + gid.x;
    uint globalY = gid.y + band.x;
    uint globalIdx = globalY * w + gid.x;
    float3 hdrPx = float3(hdrBuf[localIdx]);
    float3 sdrPx = float3(sdrBuf[localIdx]);
    if (!hdrIsFinite3(hdrPx) || !hdrIsFinite3(sdrPx)) {
        atomic_fetch_min_explicit(&errFlags[0], globalIdx, memory_order_relaxed);
        return;
    }
    float3 c = hdrMapDisplayColor(
        hdrPx, sdrPx, dp.dims.w, dp.headroom.x, dp.headroom.y, dp.headroom.z);
    if ((dp.dims.w & 16u) != 0u) {
        float r = float(hdrLinearToSrgbUint8(c.x)) / 255.0f;
        float g = float(hdrLinearToSrgbUint8(c.y)) / 255.0f;
        float b = float(hdrLinearToSrgbUint8(c.z)) / 255.0f;
        outTex.write(float4(r, g, b, 1.0f), uint2(gid.x, globalY));
    } else {
        if (abs(c.x) > 65504.0f || abs(c.y) > 65504.0f || abs(c.z) > 65504.0f) {
            atomic_fetch_min_explicit(&errFlags[1], globalIdx, memory_order_relaxed);
            return;
        }
        outTex.write(float4(c.x, c.y, c.z, 1.0f), uint2(gid.x, globalY));
    }
}
)metal";
    return source;
}

} // namespace sony2fuji::hdr
