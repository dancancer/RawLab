#pragma once

#include <string>

namespace rawlab::analog {

inline constexpr const char* kD3D11AnalogShaderCommon = R"HLSL(
// ============================================================================
// RawLab Analog Direct3D 11 HLSL Compute Shaders (cs_5_0)
// Matches metal_analog_shaders.h and CPU reference math 1:1.
// ============================================================================

float analogSmoothstep(float e0, float e1, float x) {
    float t = saturate((x - e0) / max(e1 - e0, 1e-6f));
    return t * t * (3.0f - 2.0f * t);
}

float luma709(float3 c) {
    return max(0.0f, 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b);
}

int wrapIndex(int idx, int limit, uint edgeMode, out float edgeScale) {
    edgeScale = 1.0f;
    if (idx >= 0 && idx < limit) return idx;
    if (edgeMode == 2u) { // Vignette
        edgeScale = 0.0f;
        return clamp(idx, 0, limit - 1);
    }
    if (edgeMode == 1u) { // Repeated
        return clamp(idx, 0, limit - 1);
    }
    // Mirrored
    if (limit <= 1) return 0;
    int period = 2 * (limit - 1);
    int m = idx % period;
    if (m < 0) m += period;
    return m < limit ? m : (period - m);
}

float srgbEncode(float x) {
    x = saturate(x);
    return x <= 0.0031308f ? (12.92f * x) : (1.055f * pow(x, 1.0f / 2.4f) - 0.055f);
}

float rawlabNeutralDisplay(float x) {
    if (x <= 0.0f) return 0.0f;
    const float g = 0.1845f;
    float lin = 1.0f / (1.0f + ((1.0f - g) / g) * pow(g / x, 1.5f));
    return srgbEncode(lin);
}

float linearToAcescct(float x) {
    x = max(0.0f, x);
    if (x <= 0.0078125f) {
        return 10.5402377416545f * x + 0.0729055341958355f;
    }
    return saturate((log2(x) + 9.72f) * (1.0f / 17.52f));
}

float3 linearSrgbToRec2020(float3 c) {
    return float3(
        max(0.0f, 0.6274039f * c.r + 0.3292830f * c.g + 0.0433131f * c.b),
        max(0.0f, 0.0690973f * c.r + 0.9195404f * c.g + 0.0113623f * c.b),
        max(0.0f, 0.0163914f * c.r + 0.0880133f * c.g + 0.8955953f * c.b)
    );
}

float3 rec2020ToLinearSrgb(float3 c) {
    return float3(
        max(0.0f,  1.6604910f * c.r - 0.5876411f * c.g - 0.0728499f * c.b),
        max(0.0f, -0.1245505f * c.r + 1.1328999f * c.g - 0.0083494f * c.b),
        max(0.0f, -0.0181508f * c.r - 0.1005789f * c.g + 1.1187297f * c.b)
    );
}

float acescctToCineonNormalized(float c) {
    float lin = (c <= 0.155251141552511f)
        ? ((c - 0.0729055341958355f) / 10.5402377416545f)
        : exp2(c * 17.52f - 9.72f);
    float logLin = log10(max(lin, 1e-6f));
    return saturate((logLin + 2.5f) * (1.0f / 4.0f));
}

float3 applyParametricLab(float3 c, float labVib, float labDen, float labSep) {
    if (abs(labVib) > 1e-4f) {
        float avg = (c.r + c.g + c.b) * (1.0f / 3.0f);
        float sat = saturate(max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b)));
        float gain = (labVib >= 0.0f) ? (1.0f + labVib * (0.55f - 0.35f * sat)) : (1.0f + labVib * 0.65f);
        c = saturate(float3(avg, avg, avg) + (c - float3(avg, avg, avg)) * gain);
    }
    if (abs(labDen) > 1e-4f) {
        float gamma = exp2(0.35f * labDen);
        c.r = c.r <= 1e-6f ? 0.0f : pow(saturate(c.r), gamma);
        c.g = c.g <= 1e-6f ? 0.0f : pow(saturate(c.g), gamma);
        c.b = c.b <= 1e-6f ? 0.0f : pow(saturate(c.b), gamma);
    }
    if (abs(labSep) > 1e-4f) {
        float avg = (c.r + c.g + c.b) * (1.0f / 3.0f);
        float gain = 1.0f + 0.35f * labSep;
        c = saturate(float3(avg, avg, avg) + (c - float3(avg, avg, avg)) * gain);
    }
    return c;
}

float3 sampleLut3DTetrahedral(Texture3D<float4> lut, float3 rgb) {
    uint uw = 0, uh = 0, ud = 0;
    lut.GetDimensions(uw, uh, ud);
    int n = int(uw);
    float nm1 = float(n - 1);
    float fr = saturate(rgb.r) * nm1;
    float fg = saturate(rgb.g) * nm1;
    float fb = saturate(rgb.b) * nm1;

    int r0 = min(int(fr), n - 1);
    int g0 = min(int(fg), n - 1);
    int b0 = min(int(fb), n - 1);
    int r1 = min(r0 + 1, n - 1);
    int g1 = min(g0 + 1, n - 1);
    int b1 = min(b0 + 1, n - 1);

    float dr = fr - float(r0);
    float dg = fg - float(g0);
    float db = fb - float(b0);

    float3 c000 = lut.Load(int4(r0, g0, b0, 0)).rgb;
    float3 c111 = lut.Load(int4(r1, g1, b1, 0)).rgb;
    float3 ca = float3(0.0f, 0.0f, 0.0f);
    float3 cb = float3(0.0f, 0.0f, 0.0f);
    float wa = 0.0f, wb = 0.0f, wc = 0.0f, wd = 0.0f;

    if (dr >= dg) {
        if (dg >= db) {
            ca = lut.Load(int4(r1, g0, b0, 0)).rgb;
            cb = lut.Load(int4(r1, g1, b0, 0)).rgb;
            wa = 1.0f - dr; wb = dr - dg; wc = dg - db; wd = db;
        } else if (dr >= db) {
            ca = lut.Load(int4(r1, g0, b0, 0)).rgb;
            cb = lut.Load(int4(r1, g0, b1, 0)).rgb;
            wa = 1.0f - dr; wb = dr - db; wc = db - dg; wd = dg;
        } else {
            ca = lut.Load(int4(r0, g0, b1, 0)).rgb;
            cb = lut.Load(int4(r1, g0, b1, 0)).rgb;
            wa = 1.0f - db; wb = db - dr; wc = dr - dg; wd = dg;
        }
    } else {
        if (db >= dg) {
            ca = lut.Load(int4(r0, g0, b1, 0)).rgb;
            cb = lut.Load(int4(r0, g1, b1, 0)).rgb;
            wa = 1.0f - db; wb = db - dg; wc = dg - dr; wd = dr;
        } else if (db >= dr) {
            ca = lut.Load(int4(r0, g1, b0, 0)).rgb;
            cb = lut.Load(int4(r0, g1, b1, 0)).rgb;
            wa = 1.0f - dg; wb = dg - db; wc = db - dr; wd = dr;
        } else {
            ca = lut.Load(int4(r0, g1, b0, 0)).rgb;
            cb = lut.Load(int4(r1, g1, b0, 0)).rgb;
            wa = 1.0f - dg; wb = dg - dr; wc = dr - db; wd = db;
        }
    }
    return c000 * wa + ca * wb + cb * wc + c111 * wd;
}

// ============================================================================
// Pure-integer deterministic PCG3D dye-cloud grain (bit-exact with CPU/Metal)
// ============================================================================
uint3 pcg3d(uint3 v) {
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v;
}

float3 hashDyeGaussian3(int ix, int iy, uint seed) {
    const float kInv24 = 1.0f / 16777216.0f;
    uint ux = asuint(ix);
    uint uy = asuint(iy);
    uint3 u0 = pcg3d(uint3(ux, uy, seed));
    uint3 u1 = pcg3d(uint3(ux, uy, seed ^ 0x9E3779B9u));
    uint3 u2 = pcg3d(uint3(ux, uy, seed ^ 0x85EBCA6Bu));
    float3 fa = float3(u0 >> 8u) * kInv24;
    float3 fb = float3(u1 >> 8u) * kInv24;
    float3 fc = float3(u2 >> 8u) * kInv24;
    return (fa + fb + fc - 1.5f) * 2.0f;
}

float3 sampleDyeOctave(float px, float py, uint seed) {
    float fx = floor(px);
    float fy = floor(py);
    int ix = int(fx);
    int iy = int(fy);
    float tx = px - fx;
    float ty = py - fy;
    float ux = tx * tx * tx * (tx * (tx * 6.0f - 15.0f) + 10.0f);
    float uy = ty * ty * ty * (ty * (ty * 6.0f - 15.0f) + 10.0f);

    float3 n00 = hashDyeGaussian3(ix, iy, seed);
    float3 n10 = hashDyeGaussian3(ix + 1, iy, seed);
    float3 n01 = hashDyeGaussian3(ix, iy + 1, seed);
    float3 n11 = hashDyeGaussian3(ix + 1, iy + 1, seed);

    float3 x0 = lerp(n00, n10, ux);
    float3 x1 = lerp(n01, n11, ux);
    return lerp(x0, x1, uy) * 1.41421356f;
}

float exposureGrainGain(float ev, float density, bool isReversal, float exposureCoupling) {
    float boundaryGuard = analogSmoothstep(0.005f, 0.06f, density) *
                          (1.0f - analogSmoothstep(0.90f, 0.995f, density));
    float zone = 1.0f;
    if (!isReversal) {
        float underT = analogSmoothstep(0.0f, 2.8f, -ev);
        float blackT = analogSmoothstep(-6.0f, -3.6f, ev);
        float overT  = analogSmoothstep(0.4f, 4.0f, ev);
        float underBoost = 1.0f + 0.78f * underT;
        float blackFloor = 0.18f + 0.82f * blackT;
        float overDecay  = 1.0f - 0.84f * overT;
        zone = underBoost * blackFloor * overDecay;
    } else {
        float underT = analogSmoothstep(0.0f, 2.0f, -ev);
        float blackT = analogSmoothstep(-5.2f, -3.2f, ev);
        float overT  = analogSmoothstep(0.2f, 2.8f, ev);
        float underBoost = 1.0f + 0.12f * underT;
        float blackFloor = 0.18f + 0.82f * blackT;
        float overDecay  = 1.0f - 0.96f * overT;
        zone = underBoost * blackFloor * overDecay;
    }
    float coupled = 1.0f + (zone - 1.0f) * exposureCoupling;
    return max(0.0f, coupled) * boundaryGuard;
}
)HLSL";

inline constexpr const char* kD3D11AnalogShaderDiffusion = R"HLSL(
// ============================================================================
// Diffusion Kernels
// ============================================================================
#ifdef KERNEL_SCATTER
cbuffer ScatterCB : register(b0) {
    uint4 u0; // width, height, recoveryEnabled, asuint(recoveryRing)
    float4 f0; // recoverySat, clipStart, boostStops, boostGain
};
StructuredBuffer<float3> srcBuf : register(t0);
RWTexture2D<float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    uint width = u0.x;
    uint height = u0.y;
    if (dtid.x >= width || dtid.y >= height) return;
    uint idx = dtid.y * width + dtid.x;
    float3 c = srcBuf[idx];
    uint recoveryEnabled = u0.z;
    int recoveryRing = int(u0.w);
    float recoverySat = f0.x;
    float clipStart = f0.y;
    float boostStops = f0.z;
    float boostGain = f0.w;

    if (boostStops <= 1e-4f && recoveryEnabled == 0u) {
        dstTex[dtid.xy] = float4(clamp(c, -65000.0f, 65000.0f), 1.0f);
        return;
    }
    float3 rgb = max(c, 0.0f);
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    if (peak > clipStart * 0.84f) {
        float clipMask = analogSmoothstep(clipStart * 0.84f, clipStart, peak);
        if (recoveryEnabled != 0u && clipMask > 1e-3f) {
            static const int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
            static const int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
            float3 csum = float3(0.0f, 0.0f, 0.0f);
            float wsum = 0.0f;
            int w = int(width);
            int h = int(height);
            [unroll]
            for (int k = 0; k < 8; ++k) {
                int sx = clamp(int(dtid.x) + kDx[k] * recoveryRing, 0, w - 1);
                int sy = clamp(int(dtid.y) + kDy[k] * recoveryRing, 0, h - 1);
                float3 n = max(srcBuf[uint(sy) * width + uint(sx)], 0.0f);
                float np = max(n.r, max(n.g, n.b));
                float unclipped = 1.0f - analogSmoothstep(clipStart * 0.70f, clipStart * 1.00f, np);
                float nl = luma709(n);
                if (unclipped > 1e-3f && nl > 1e-4f) {
                    float wt = unclipped * nl;
                    csum += (n / nl) * wt;
                    wsum += wt;
                }
            }
            if (wsum > 1e-4f) {
                float l = luma709(rgb);
                float3 rec = l * (1.0f + (csum / wsum - 1.0f) * recoverySat);
                rgb = lerp(rgb, max(rec, 0.0f), clipMask);
            }
        }
        if (boostStops > 1e-4f) {
            float mult = 1.0f + (boostGain - 1.0f) * clipMask;
            rgb = min(rgb * mult, 65000.0f);
        }
        c = rgb;
    }
    dstTex[dtid.xy] = float4(clamp(c, -65000.0f, 65000.0f), 1.0f);
}
#endif

#ifdef KERNEL_DOWNSAMPLE_H
cbuffer DownsampleCB : register(b0) {
    int4 dims; // srcWidth, srcHeight, dstWidth, dstHeight
    uint4 cfg; // edgeMode, 0, 0, 0
};
Texture2D<float4> srcTex : register(t0);
RWTexture2D<float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (int(dtid.x) >= dims.z || int(dtid.y) >= dims.y) return;
    static const float k5[5] = {1.0f / 16.0f, 4.0f / 16.0f, 6.0f / 16.0f, 4.0f / 16.0f, 1.0f / 16.0f};
    int cx = int(dtid.x) * 2;
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (int d = -2; d <= 2; ++d) {
        float es = 1.0f;
        int sx = wrapIndex(cx + d, dims.x, cfg.x, es);
        sum += srcTex.Load(int3(sx, int(dtid.y), 0)).rgb * (k5[d + 2] * es);
    }
    dstTex[dtid.xy] = float4(sum, 1.0f);
}
#endif

#ifdef KERNEL_DOWNSAMPLE_V
cbuffer DownsampleCB : register(b0) {
    int4 dims; // srcWidth, srcHeight, dstWidth, dstHeight
    uint4 cfg; // edgeMode, 0, 0, 0
};
Texture2D<float4> srcTex : register(t0);
RWTexture2D<float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (int(dtid.x) >= dims.z || int(dtid.y) >= dims.w) return;
    static const float k5[5] = {1.0f / 16.0f, 4.0f / 16.0f, 6.0f / 16.0f, 4.0f / 16.0f, 1.0f / 16.0f};
    int cy = int(dtid.y) * 2;
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (int d = -2; d <= 2; ++d) {
        float es = 1.0f;
        int sy = wrapIndex(cy + d, dims.y, cfg.x, es);
        sum += srcTex.Load(int3(int(dtid.x), sy, 0)).rgb * (k5[d + 2] * es);
    }
    dstTex[dtid.xy] = float4(sum, 1.0f);
}
#endif

#if defined(KERNEL_BLUR_H) || defined(KERNEL_BLUR_V)
cbuffer BlurCB : register(b0) {
    int4 dims; // width, height, radius, edgeMode
    float4 cfg; // mirrorGain, 0, 0, 0
    float4 weights[17];
};
Texture2D<float4> srcTex : register(t0);
RWTexture2D<float4> dstTex : register(u0);

float readWeight(int idx) {
    float4 v = weights[idx >> 2];
    int lane = idx & 3;
    return lane == 0 ? v.x : (lane == 1 ? v.y : (lane == 2 ? v.z : v.w));
}

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (int(dtid.x) >= dims.x || int(dtid.y) >= dims.y) return;
    int radius = dims.z;
    uint edgeMode = uint(dims.w);
    float mirrorGain = cfg.x;
    float3 sum = srcTex.Load(int3(int(dtid.x), int(dtid.y), 0)).rgb * readWeight(0);
#ifdef KERNEL_BLUR_H
    int x = int(dtid.x);
    for (int d = 1; d <= radius; ++d) {
        float w = readWeight(d);
        int rx1 = x - d;
        float es1 = 1.0f;
        int sx1 = wrapIndex(rx1, dims.x, edgeMode, es1);
        float m1 = (rx1 < 0 || rx1 >= dims.x) ? mirrorGain : 1.0f;
        sum += srcTex.Load(int3(sx1, int(dtid.y), 0)).rgb * (w * es1 * m1);

        int rx2 = x + d;
        float es2 = 1.0f;
        int sx2 = wrapIndex(rx2, dims.x, edgeMode, es2);
        float m2 = (rx2 < 0 || rx2 >= dims.x) ? mirrorGain : 1.0f;
        sum += srcTex.Load(int3(sx2, int(dtid.y), 0)).rgb * (w * es2 * m2);
    }
#else
    int y = int(dtid.y);
    for (int d = 1; d <= radius; ++d) {
        float w = readWeight(d);
        int ry1 = y - d;
        float es1 = 1.0f;
        int sy1 = wrapIndex(ry1, dims.y, edgeMode, es1);
        float m1 = (ry1 < 0 || ry1 >= dims.y) ? mirrorGain : 1.0f;
        sum += srcTex.Load(int3(int(dtid.x), sy1, 0)).rgb * (w * es1 * m1);

        int ry2 = y + d;
        float es2 = 1.0f;
        int sy2 = wrapIndex(ry2, dims.y, edgeMode, es2);
        float m2 = (ry2 < 0 || ry2 >= dims.y) ? mirrorGain : 1.0f;
        sum += srcTex.Load(int3(int(dtid.x), sy2, 0)).rgb * (w * es2 * m2);
    }
#endif
    dstTex[dtid.xy] = float4(sum, 1.0f);
}
#endif

#ifdef KERNEL_DIFF_COMPOSITE
cbuffer DiffCompCB : register(b0) {
    uint4 dims; // width, height, scaleCount, sameSizeMask
    float4 direct;
    float4 w0;
    float4 w1;
    float4 w2;
    float4 w3;
};
Texture2D<float4> sc0 : register(t0);
Texture2D<float4> sc1 : register(t1);
Texture2D<float4> sc2 : register(t2);
Texture2D<float4> sc3 : register(t3);
SamplerState linSamp : register(s0);
RWStructuredBuffer<float3> linBuf : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= dims.x || dtid.y >= dims.y) return;
    float2 uv = (float2(dtid.xy) + 0.5f) / float2(float(dims.x), float(dims.y));
    float3 scatter = float3(0.0f, 0.0f, 0.0f);
    if (dims.z > 0u) {
        float3 s = ((dims.w & 1u) != 0u) ? sc0.Load(int3(dtid.xy, 0)).rgb : sc0.SampleLevel(linSamp, uv, 0.0f).rgb;
        scatter += s * w0.rgb;
    }
    if (dims.z > 1u) {
        float3 s = ((dims.w & 2u) != 0u) ? sc1.Load(int3(dtid.xy, 0)).rgb : sc1.SampleLevel(linSamp, uv, 0.0f).rgb;
        scatter += s * w1.rgb;
    }
    if (dims.z > 2u) {
        float3 s = ((dims.w & 4u) != 0u) ? sc2.Load(int3(dtid.xy, 0)).rgb : sc2.SampleLevel(linSamp, uv, 0.0f).rgb;
        scatter += s * w2.rgb;
    }
    if (dims.z > 3u) {
        float3 s = ((dims.w & 8u) != 0u) ? sc3.Load(int3(dtid.xy, 0)).rgb : sc3.SampleLevel(linSamp, uv, 0.0f).rgb;
        scatter += s * w3.rgb;
    }
    uint idx = dtid.y * dims.x + dtid.x;
    linBuf[idx] = linBuf[idx] * direct.rgb + scatter;
}
#endif
)HLSL";

inline constexpr const char* kD3D11AnalogShaderFilm = R"HLSL(
// ============================================================================
// Film Emulsion Kernels (A2 Spatial, A4 Coupled Grain)
// ============================================================================
float3 linearSrgbToXyz(float3 c) {
    return float3(
        0.4124564f * c.r + 0.3575761f * c.g + 0.1804375f * c.b,
        0.2126729f * c.r + 0.7151522f * c.g + 0.0721750f * c.b,
        0.0193339f * c.r + 0.1191920f * c.g + 0.9503041f * c.b
    );
}

#ifdef KERNEL_FILM_PREP
cbuffer FilmPrepCB : register(b0) {
    uint4 u0; // width, height, hasUvTable, uvGridN
    float4 f0; // userExpScale, rawWbGainR, rawWbGainG, rawWbGainB
};
StructuredBuffer<float3> linIn : register(t0);
Texture2D<float4> uvTableTex : register(t1);
RWTexture2D<float4> outExposure : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u0.x || dtid.y >= u0.y) return;
    uint idx = dtid.y * u0.x + dtid.x;
    float3 lin = max(linIn[idx] * f0.x, 0.0f);
    float3 H;
    if (u0.z != 0u && u0.w >= 8u) {
        float3 xyz = linearSrgbToXyz(lin);
        float y = max(0.0f, xyz.y);
        float denom = xyz.x + 15.0f * xyz.y + 3.0f * xyz.z;
        float u = (denom > 1e-8f) ? (4.0f * xyz.x / denom) : 0.19783001f;
        float v = (denom > 1e-8f) ? (9.0f * xyz.y / denom) : 0.46831999f;
        int n = int(u0.w);
        float scale = float(n - 1) / 0.65f;
        float fx = clamp(u * scale, 0.0f, float(n - 1));
        float fy = clamp(v * scale, 0.0f, float(n - 1));
        int x0 = min(int(fx), n - 1);
        int y0 = min(int(fy), n - 1);
        int x1 = min(x0 + 1, n - 1);
        int y1 = min(y0 + 1, n - 1);
        float tx = fx - float(x0);
        float ty = fy - float(y0);
        float3 c00 = uvTableTex.Load(int3(x0, y0, 0)).rgb;
        float3 c10 = uvTableTex.Load(int3(x1, y0, 0)).rgb;
        float3 c01 = uvTableTex.Load(int3(x0, y1, 0)).rgb;
        float3 c11 = uvTableTex.Load(int3(x1, y1, 0)).rgb;
        float3 uvSample = lerp(lerp(c00, c10, tx), lerp(c01, c11, tx), ty);
        float du = u - 0.19783001f;
        float dv = v - 0.46831999f;
        float neutralBlend = exp(-(du * du + dv * dv) * (1.0f / (0.0025f * 0.0025f)));
        uvSample = lerp(uvSample, float3(1.0f, 1.0f, 1.0f), neutralBlend);
        H = max(y * uvSample * f0.yzw, 0.0f);
    } else {
        H = linearSrgbToRec2020(lin);
    }
    outExposure[dtid.xy] = float4(H, 1.0f);
}
#endif

#ifdef KERNEL_HALATION_COMP
cbuffer HalCompCB : register(b0) {
    uint4 u0; // width, height, 0, 0
    float4 redW; // wR0, wR1, wR2, amount
    float4 greenW; // wG0, wG1, wG2, blueLeak
    float4 uvR[3];
    float4 uvG[3];
    float4 pad0;
    float4 pad1;
};
Texture2D<float4> linInTex : register(t0);
Texture2D<float4> r0 : register(t1);
Texture2D<float4> r1 : register(t2);
Texture2D<float4> r2 : register(t3);
Texture2D<float4> g0 : register(t4);
Texture2D<float4> g1 : register(t5);
Texture2D<float4> g2 : register(t6);
SamplerState linSamp : register(s0);
RWTexture2D<float4> linOutTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u0.x || dtid.y >= u0.y) return;
    float2 fxy = float2(dtid.xy) + 0.5f;
    float hR = r0.SampleLevel(linSamp, fxy * uvR[0].xy + uvR[0].zw, 0.0f).r * redW.x +
               r1.SampleLevel(linSamp, fxy * uvR[1].xy + uvR[1].zw, 0.0f).r * redW.y +
               r2.SampleLevel(linSamp, fxy * uvR[2].xy + uvR[2].zw, 0.0f).r * redW.z;
    float hG = g0.SampleLevel(linSamp, fxy * uvG[0].xy + uvG[0].zw, 0.0f).r * greenW.x +
               g1.SampleLevel(linSamp, fxy * uvG[1].xy + uvG[1].zw, 0.0f).r * greenW.y +
               g2.SampleLevel(linSamp, fxy * uvG[2].xy + uvG[2].zw, 0.0f).r * greenW.z;
    float3 c = max(linInTex.Load(int3(dtid.xy, 0)).rgb, 0.0f);
    if (hR > 1e-6f || hG > 1e-6f) {
        float amount = redW.w;
        float mask = 1.0f / (1.0f + 0.88f * max(c.r, c.g));
        c.r += amount * mask * hR;
        c.g += amount * mask * hG;
        c.b += amount * mask * (hG * greenW.w);
    }
    linOutTex[dtid.xy] = float4(c, 1.0f);
}
#endif

#ifdef KERNEL_STOCK_GRAIN
cbuffer StockGrainCB : register(b0) {
    uint4 u0; // width, height, useC2C, runGrain
    uint4 u1; // isReversal, isMono, grainSeed, clumpSeed
    uint4 u2; // hasExtGrainCurves, 0, 0, 0
    float4 f0; // stockExpScale, normScaleX, normScaleY, grainsPerShort
    float4 f1; // fineNyquist, clumpNyquist, subPixelClumpBoost, ampBase
    float4 f2; // baseClump, baseChroma, exposureCoupling, 0
    float4 f3; // chMulR, chMulG, chMulB, 0
    float4 f4; // roiOriginX, roiStepX, roiDenomX, 0
    float4 f5; // roiOriginY, roiStepY, roiDenomY, 0
    float4 grainCurves[12];
};
Texture2D<float4> linTex : register(t0);
Texture3D<float4> stockLut : register(t1);
Texture3D<float4> cctToCineonLut : register(t2);
RWTexture2D<float4> densityTex : register(u0);

float sampleGrainCurve16(int baseIdx, float d) {
    float k = saturate(d) * 15.0f;
    int k0 = min(int(k), 14);
    float t = k - float(k0);
    int i0 = baseIdx + k0;
    int i1 = i0 + 1;
    float4 v0 = grainCurves[i0 >> 2];
    float4 v1 = grainCurves[i1 >> 2];
    int l0 = i0 & 3;
    int l1 = i1 & 3;
    float a = (l0 == 0) ? v0.x : ((l0 == 1) ? v0.y : ((l0 == 2) ? v0.z : v0.w));
    float b = (l1 == 0) ? v1.x : ((l1 == 1) ? v1.y : ((l1 == 2) ? v1.z : v1.w));
    return a + (b - a) * t;
}

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u0.x || dtid.y >= u0.y) return;
    float3 lin = max(linTex.Load(int3(dtid.xy, 0)).rgb, 0.0f);
    float3 r2020 = lin * f0.x;
    float3 cct = float3(
        linearToAcescct(r2020.r),
        linearToAcescct(r2020.g),
        linearToAcescct(r2020.b)
    );
    float3 d = sampleLut3DTetrahedral(stockLut, cct);
    if ((u0.z & 1u) != 0u) {
        if ((u0.z & 2u) != 0u) {
            d = float3(acescctToCineonNormalized(d.r), acescctToCineonNormalized(d.g), acescctToCineonNormalized(d.b));
        } else {
            d = sampleLut3DTetrahedral(cctToCineonLut, d);
        }
    }
    if (u0.w != 0u) {
        float luma = 0.2126f * lin.r + 0.7152f * lin.g + 0.0722f * lin.b;
        float lumaEv = log2(max(luma, 1e-6f) * (1.0f / 0.18f));
        float3 ev = 0.70f * lumaEv + 0.30f * float3(
            log2(max(lin.r, 1e-6f) * (1.0f / 0.18f)),
            log2(max(lin.g, 1e-6f) * (1.0f / 0.18f)),
            log2(max(lin.b, 1e-6f) * (1.0f / 0.18f))
        );
        ev = clamp(ev, -7.0f, 5.0f);
        float evLuma = 0.2126f * ev.r + 0.7152f * ev.g + 0.0722f * ev.b;

        // Full-frame position, so a viewport render places the same grain as the whole frame.
        float u = (f4.x + (float(dtid.x) + 0.5f) * f4.y) / f4.z;
        float v = (f5.x + (float(dtid.y) + 0.5f) * f5.y) / f5.z;
        float fx = u * f0.y * f0.w;
        float fy = v * f0.z * f0.w;

        float3 fine = sampleDyeOctave(fx, fy, u1.z);
        float cx = (fx * 0.7986355f - fy * 0.6018150f) * (1.0f / 1.75f);
        float cy = (fx * 0.6018150f + fy * 0.7986355f) * (1.0f / 1.75f);
        float3 clump = sampleDyeOctave(cx, cy, u1.w);

        bool isRev = (u1.x != 0u);
        bool isMono = (u1.y != 0u);
        float underShadowT = (!isRev) ? analogSmoothstep(0.5f, 3.0f, -evLuma) * f2.z : 0.0f;
        float clumpW = clamp(f2.x + 0.12f * underShadowT, 0.10f, 0.42f);
        float fineW = 1.0f - clumpW;
        float localChroma = isMono ? 0.0f : min(1.0f, f2.y + 0.10f * underShadowT);

        float cEff = (clumpW + f1.z) * f1.y;
        float fEff = fineW * f1.x;
        float3 t = fine * fEff + clump * cEff;
        float sharedVal = 0.299f * t.r + 0.587f * t.g + 0.114f * t.b;
        float3 gr = isMono
            ? float3(sharedVal, sharedVal, sharedVal)
            : (float3(sharedVal, sharedVal, sharedVal) + (t - sharedVal) * localChroma) * f3.rgb;

        float gainR = 0.0f, gainG = 0.0f, gainB = 0.0f;
        if (isMono) {
            float gMono = exposureGrainGain(evLuma, d.g, isRev, f2.z);
            if (u2.x != 0u) {
                gMono *= (1.0f + (sampleGrainCurve16(16, d.g) - 1.0f) * 0.65f);
            }
            gainR = gainG = gainB = gMono;
        } else {
            gainR = exposureGrainGain(ev.r, d.r, isRev, f2.z);
            gainG = exposureGrainGain(ev.g, d.g, isRev, f2.z);
            gainB = exposureGrainGain(ev.b, d.b, isRev, f2.z);
            if (u2.x != 0u) {
                gainR *= (1.0f + (sampleGrainCurve16(0, d.r) - 1.0f) * 0.65f);
                gainG *= (1.0f + (sampleGrainCurve16(16, d.g) - 1.0f) * 0.65f);
                gainB *= (1.0f + (sampleGrainCurve16(32, d.b) - 1.0f) * 0.65f);
            }
        }

        d = saturate(d + gr * f1.w * float3(gainR, gainG, gainB));
    }
    densityTex[dtid.xy] = float4(d, 1.0f);
}
#endif

#ifdef KERNEL_ACUTANCE_SUB
cbuffer AcutanceCB : register(b0) {
    uint4 u0; // width, height, 0, 0
    float4 f0; // amount, ringing, 0, 0
};
Texture2D<float4> aTex : register(t0);
Texture2D<float4> bTex : register(t1);
RWTexture2D<float4> outTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u0.x || dtid.y >= u0.y) return;
    float3 hi = aTex.Load(int3(dtid.xy, 0)).rgb - bTex.Load(int3(dtid.xy, 0)).rgb;
    outTex[dtid.xy] = float4(hi, 1.0f);
}
#endif

#ifdef KERNEL_ACUTANCE_APPLY
cbuffer AcutanceCB : register(b0) {
    uint4 u0; // width, height, 0, 0
    float4 f0; // amount, ringing, 0, 0
};
Texture2D<float4> baseTex : register(t0);
Texture2D<float4> hiTex : register(t1);
Texture2D<float4> hiBlurTex : register(t2);
SamplerState linSamp : register(s0);
RWTexture2D<float4> outTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u0.x || dtid.y >= u0.y) return;
    float3 base = baseTex.Load(int3(dtid.xy, 0)).rgb;
    float3 hi = hiTex.Load(int3(dtid.xy, 0)).rgb;
    if (f0.y > 1e-4f) {
        float hw = float((u0.x + 1u) / 2u);
        float hh = float((u0.y + 1u) / 2u);
        float2 uv = float2((float(dtid.x) * 0.5f + 0.5f) / hw, (float(dtid.y) * 0.5f + 0.5f) / hh);
        float3 hb = hiBlurTex.SampleLevel(linSamp, uv, 0.0f).rgb;
        hi += f0.y * (hi - hb);
    }
    outTex[dtid.xy] = float4(saturate(base + hi * f0.x), 1.0f);
}
#endif
)HLSL";

// Split A2 Spatial kernels into their own HLSL chunk to stay well below MSVC's 16KB C2026 limit.
inline constexpr const char* kD3D11AnalogShaderFilmSpatial = R"HLSL(
#ifdef KERNEL_MTF_BLUR_H
cbuffer MtfBlurCB : register(b0) {
    int4 dims; // width, height, radius, 0
    float4 cfg; // mtfStrength, 0, 0, 0
    float4 weights[17];
};
Texture2D<float4> srcTex : register(t0);
RWTexture2D<float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (int(dtid.x) >= dims.x || int(dtid.y) >= dims.y) return;
    int x = int(dtid.x);
    float3 sum = srcTex.Load(int3(x, int(dtid.y), 0)).rgb * weights[0].rgb;
    for (int d = 1; d <= dims.z; ++d) {
        float3 wk = weights[d].rgb;
        int sx1 = clamp(x - d, 0, dims.x - 1);
        int sx2 = clamp(x + d, 0, dims.x - 1);
        sum += (srcTex.Load(int3(sx1, int(dtid.y), 0)).rgb + srcTex.Load(int3(sx2, int(dtid.y), 0)).rgb) * wk;
    }
    dstTex[dtid.xy] = float4(sum, 1.0f);
}
#endif

#ifdef KERNEL_MTF_BLUR_V
cbuffer MtfBlurCB : register(b0) {
    int4 dims; // width, height, radius, 0
    float4 cfg; // mtfStrength, 0, 0, 0
    float4 weights[17];
};
Texture2D<float4> srcBlurH : register(t0);
Texture2D<float4> origTex : register(t1);
RWTexture2D<float4> dstTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (int(dtid.x) >= dims.x || int(dtid.y) >= dims.y) return;
    int y = int(dtid.y);
    float3 sum = srcBlurH.Load(int3(int(dtid.x), y, 0)).rgb * weights[0].rgb;
    for (int d = 1; d <= dims.z; ++d) {
        float3 wk = weights[d].rgb;
        int sy1 = clamp(y - d, 0, dims.y - 1);
        int sy2 = clamp(y + d, 0, dims.y - 1);
        sum += (srcBlurH.Load(int3(int(dtid.x), sy1, 0)).rgb + srcBlurH.Load(int3(int(dtid.x), sy2, 0)).rgb) * wk;
    }
    float3 orig = origTex.Load(int3(int(dtid.x), y, 0)).rgb;
    dstTex[dtid.xy] = float4(max(orig + (sum - orig) * cfg.x, 0.0f), 1.0f);
}
#endif

#ifdef KERNEL_FILM_PIERCE_CANVAS
cbuffer FilmPierceCanvasCB : register(b0) {
    uint4 u0; // srcWidth, srcHeight, dstWidth, dstHeight
    uint4 u1; // canvasDiv, 0, 0, 0
    float4 f0; // halThreshold, halKnee, 0, 0
};
Texture2D<float4> expTex : register(t0);
RWTexture2D<float4> canvasTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u0.z || dtid.y >= u0.w) return;
    uint x0 = dtid.x * u1.x;
    uint y0 = dtid.y * u1.x;
    uint x1 = min(u0.x, x0 + u1.x);
    uint y1 = min(u0.y, y0 + u1.x);
    float sum = 0.0f;
    float cnt = 0.0f;
    for (uint y = y0; y < y1; ++y) {
        for (uint x = x0; x < x1; ++x) {
            float3 c = max(expTex.Load(int3(int(x), int(y), 0)).rgb, 0.0f);
            float lum = 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
            float maxCh = max(c.r, max(c.g, c.b));
            float sig = max(lum, maxCh * 0.64f);
            float soft = clamp(sig - f0.x + f0.y, 0.0f, 2.0f * f0.y);
            float ex = min(65000.0f, (soft * soft) / (4.0f * f0.y + 1e-5f) + max(0.0f, sig - f0.x - f0.y));
            sum += ex;
            cnt += 1.0f;
        }
    }
    float avg = sum / max(cnt, 1.0f);
    canvasTex[dtid.xy] = float4(avg, avg, avg, 1.0f);
}
#endif

#ifdef KERNEL_DIR_STEP
cbuffer DirStepCB : register(b0) {
    uint4 u0; // width, height, 0, 0
    float4 f0; // dirStrength, w0, wCross, blendOrig
};
Texture2D<float4> origTex : register(t0);
Texture2D<float4> curTex : register(t1);
Texture2D<float4> blurHalf : register(t2);
SamplerState linSamp : register(s0);
RWTexture2D<float4> outTex : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u0.x || dtid.y >= u0.y) return;
    float hw = float((u0.x + 1u) / 2u);
    float hh = float((u0.y + 1u) / 2u);
    float2 uv = float2((float(dtid.x) * 0.5f + 0.5f) / hw, (float(dtid.y) * 0.5f + 0.5f) / hh);
    float3 b = blurHalf.SampleLevel(linSamp, uv, 0.0f).rgb;
    float3 cur = curTex.Load(int3(dtid.xy, 0)).rgb;
    float3 orig = origTex.Load(int3(dtid.xy, 0)).rgb;
    float3 diff = cur - b;
    float3 delta = f0.y * diff - f0.z * 0.5f * float3(diff.g + diff.b, diff.r + diff.b, diff.r + diff.g);
    float3 base = lerp(cur, orig, f0.w);
    float3 res = saturate(base + f0.x * (1.0f - f0.w) * delta);
    outTex[dtid.xy] = float4(res, 1.0f);
}
#endif
)HLSL";

// Split Finish & Negative Scan into a dedicated HLSL chunk so every raw string literal stays well below MSVC's 16KB C2026 limit.
inline constexpr const char* kD3D11AnalogShaderFilmFinish = R"HLSL(
float negScanTone(float u) {
    if (u <= 0.55f) return max(0.0f, u);
    float ex = u - 0.55f;
    return min(1.0f, 0.55f + ex / (1.0f + ex * 1.45f));
}

float3 evalNegScanLinear(
    float3 c,
    float4 row0,
    float4 row1,
    float4 row2,
    float4 invGHi_pad,
    float4 invGSh_pad,
    float4 blkFloor_pad,
    float4 scanGain_pad,
    uint isMono,
    float3 autoGain
) {
    float3 dc = float3(c.r - row0.w, c.g - row1.w, c.b - row2.w);
    float3 d = float3(dot(row0.xyz, dc), dot(row1.xyz, dc), dot(row2.xyz, dc));
    float3 w = float3(
        analogSmoothstep(-0.06f, 0.06f, d.r),
        analogSmoothstep(-0.06f, 0.06f, d.g),
        analogSmoothstep(-0.06f, 0.06f, d.b)
    );
    float3 g = lerp(invGSh_pad.xyz, invGHi_pad.xyz, w);
    float3 r0 = 0.18f * pow(float3(10.0f, 10.0f, 10.0f), clamp(d * g, -4.0f, 3.0f));
    float3 e = max(float3(0.0f, 0.0f, 0.0f), r0 - blkFloor_pad.xyz) * scanGain_pad.xyz * autoGain;
    if (isMono != 0u) {
        float y = negScanTone(0.2126f * e.r + 0.7152f * e.g + 0.0722f * e.b);
        return float3(y, y, y);
    }
    return float3(negScanTone(e.r), negScanTone(e.g), negScanTone(e.b));
}

#ifdef KERNEL_SCAN_AUTOWB
cbuffer ScanAutoWbCB : register(b0) {
    uint4 u0; // width, height, isV4, isMono
    float4 scanRow0;
    float4 scanRow1;
    float4 scanRow2;
    float4 invGammaHi_pad;
    float4 invGammaSh_pad;
    float4 blackFloor_pad;
    float4 scanGain_pad;
    float4 labParams;
};
Texture2D<float4> densityTex : register(t0);
RWStructuredBuffer<float4> outAutoGain : register(u0);

groupshared float4 sNear[64];
groupshared float4 sHi[64];
groupshared float2 sStats[64]; // (vegCnt, brightCnt)

[numthreads(8, 8, 1)]
void main(uint3 gtid : SV_GroupThreadID) {
    uint tid1d = gtid.y * 8u + gtid.x;
    float3 nrSum = float3(0.0f, 0.0f, 0.0f);
    float nrCnt = 0.0f;
    float3 hiSum = float3(0.0f, 0.0f, 0.0f);
    float hiCnt = 0.0f;
    float vegCnt = 0.0f;
    float brightCnt = 0.0f;
    uint w = u0.x;
    uint h = u0.y;
    for (uint sy = 0u; sy < 2u; ++sy) {
        uint gy = gtid.y * 2u + sy;
        uint py = min(h - 1u, (gy * 2u + 1u) * h / 32u);
        for (uint sx = 0u; sx < 2u; ++sx) {
            uint gx = gtid.x * 2u + sx;
            uint px = min(w - 1u, (gx * 2u + 1u) * w / 32u);
            float3 c = densityTex.Load(int3(int(px), int(py), 0)).rgb;
            if (u0.z != 0u) {
                c = applyParametricLab(c, labParams.x, labParams.y, labParams.z);
            }
            float3 s = evalNegScanLinear(c, scanRow0, scanRow1, scanRow2,
                                         invGammaHi_pad, invGammaSh_pad,
                                         blackFloor_pad, scanGain_pad, u0.w, float3(1.0f, 1.0f, 1.0f));
            float mn = min(s.r, min(s.g, s.b));
            float mx = max(s.r, max(s.g, s.b));
            float y = 0.2126f * s.r + 0.7152f * s.g + 0.0722f * s.b;
            float ratio = mx / max(mn, 1e-4f);
            if (y >= 0.08f) {
                brightCnt += 1.0f;
            }
            bool isDeepGreen = (s.g > s.r * 1.14f) && (s.g > s.b * 1.12f) && (y >= 0.03f);
            bool isSunlitGrass = (s.g >= s.r * 0.95f) && (s.g > s.b * 1.24f) &&
                                 (s.r > s.b * 1.14f) && (y >= 0.04f);
            if (isDeepGreen || isSunlitGrass) {
                vegCnt += 1.0f;
                continue;
            }
            if (y >= 0.08f && y <= 0.85f && ratio < 1.20f) {
                nrSum += s;
                nrCnt += 1.0f;
            }
            if (y >= 0.45f && y <= 0.95f && ratio < 1.22f) {
                hiSum += s;
                hiCnt += 1.0f;
            }
        }
    }
    sNear[tid1d] = float4(nrSum, nrCnt);
    sHi[tid1d] = float4(hiSum, hiCnt);
    sStats[tid1d] = float2(vegCnt, brightCnt);
    GroupMemoryBarrierWithGroupSync();
    if (tid1d == 0u) {
        float4 totNear = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float4 totHi = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float2 totStats = float2(0.0f, 0.0f);
        for (uint i = 0u; i < 64u; ++i) {
            totNear += sNear[i];
            totHi += sHi[i];
            totStats += sStats[i];
        }
        float vegFrac = totStats.x / 256.0f;
        float brightFrac = totStats.y / 256.0f;
        float3 best = float3(1.0f, 1.0f, 1.0f);
        if (brightFrac >= 0.15f && u0.w == 0u) {
            float bestCast = 1e9f;
            if (totNear.w >= 10.0f) {
                float3 m = max(totNear.rgb / totNear.w, float3(1e-4f, 1e-4f, 1e-4f));
                if (!(vegFrac > 0.10f && m.g > min(m.r, m.b) * 1.03f && m.g >= m.r * 0.99f)) {
                    float yl = 0.2126f * m.r + 0.7152f * m.g + 0.0722f * m.b;
                    float3 gN = clamp(yl / m, 0.92f, 1.09f);
                    if (!(vegFrac > 0.10f && gN.g < max(gN.r, gN.b) * 0.98f)) {
                        float cN = abs(log(max(gN.r / max(gN.g, 1e-4f), 1e-4f))) +
                                   abs(log(max(gN.b / max(gN.g, 1e-4f), 1e-4f)));
                        best = gN;
                        bestCast = cN;
                    }
                }
            }
            if (totHi.w >= 10.0f) {
                float3 m = max(totHi.rgb / totHi.w, float3(1e-4f, 1e-4f, 1e-4f));
                if (!(vegFrac > 0.10f && m.g > min(m.r, m.b) * 1.03f && m.g >= m.r * 0.99f)) {
                    float yl = 0.2126f * m.r + 0.7152f * m.g + 0.0722f * m.b;
                    float3 gH = clamp(yl / m, 0.92f, 1.09f);
                    if (!(vegFrac > 0.10f && gH.g < max(gH.r, gH.b) * 0.98f)) {
                        float cH = abs(log(max(gH.r / max(gH.g, 1e-4f), 1e-4f))) +
                                   abs(log(max(gH.b / max(gH.g, 1e-4f), 1e-4f)));
                        if (cH < bestCast) best = gH;
                    }
                }
            }
            if (brightFrac < 0.30f) {
                float wLuma = (brightFrac - 0.15f) / 0.15f;
                best = lerp(float3(1.0f, 1.0f, 1.0f), best, wLuma);
            }
        }
        outAutoGain[0] = float4(best, 1.0f);
    }
}
#endif

#ifdef KERNEL_FILM_FINISH
cbuffer FilmFinishCB : register(b0) {
    uint4 u0; // width, height, hasVib, hasDen
    uint4 u1; // hasSep, hasPrint, displayInput, outputMode
    uint4 u2; // useAutoWb, isMonochrome, 0, 0
    float4 f0; // absVib, absDen, absSep, strength
    float4 scanRow0;
    float4 scanRow1;
    float4 scanRow2;
    float4 invGammaHi_pad;
    float4 invGammaSh_pad;
    float4 blackFloor_pad;
    float4 scanGain_pad;
};
StructuredBuffer<float3> rawLinIn : register(t0);
Texture2D<float4> densityTex : register(t1);
Texture3D<float4> vibLut : register(t2);
Texture3D<float4> denLut : register(t3);
Texture3D<float4> sepLut : register(t4);
Texture3D<float4> printLut : register(t5);
Texture3D<float4> rec709Lut : register(t6);
StructuredBuffer<float4> autoGainBuf : register(t7);
RWStructuredBuffer<float3> displayOut : register(u0);

[numthreads(16, 16, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    if (dtid.x >= u0.x || dtid.y >= u0.y) return;
    uint idx = dtid.y * u0.x + dtid.x;
    bool isDispIn = (u1.z & 1u) != 0u;
    bool isV4 = (u1.z & 2u) != 0u;
    bool printIsLinSrgb = (u1.z & 4u) != 0u;
    if (f0.w <= 1e-5f) {
        float3 lr = rawLinIn[idx];
        float3 neutral = isDispIn
            ? float3(srgbEncode(lr.r), srgbEncode(lr.g), srgbEncode(lr.b))
            : float3(rawlabNeutralDisplay(lr.r), rawlabNeutralDisplay(lr.g), rawlabNeutralDisplay(lr.b));
        displayOut[idx] = saturate(neutral);
        return;
    }
    float3 c = densityTex.Load(int3(dtid.xy, 0)).rgb;
    if (isV4) {
        c = applyParametricLab(c, f0.x, f0.y, f0.z);
    } else {
        if (u0.z != 0u) c = lerp(c, sampleLut3DTetrahedral(vibLut, c), f0.x);
        if (u0.w != 0u) c = lerp(c, sampleLut3DTetrahedral(denLut, c), f0.y);
        if (u1.x != 0u) c = lerp(c, sampleLut3DTetrahedral(sepLut, c), f0.z);
    }

    float3 filmDisplay;
    if (u1.w != 0u) {
        float3 autoGain = (u2.x != 0u) ? autoGainBuf[0].rgb : float3(1.0f, 1.0f, 1.0f);
        float3 linScan = evalNegScanLinear(c, scanRow0, scanRow1, scanRow2,
                                           invGammaHi_pad, invGammaSh_pad,
                                           blackFloor_pad, scanGain_pad, u2.y, autoGain);
        filmDisplay = float3(srgbEncode(linScan.r), srgbEncode(linScan.g), srgbEncode(linScan.b));
    } else if (u1.y != 0u) {
        float3 printOut = sampleLut3DTetrahedral(printLut, c);
        if (isV4) {
            float3 linSrgb = printIsLinSrgb ? printOut : rec2020ToLinearSrgb(printOut);
            filmDisplay = float3(srgbEncode(linSrgb.r), srgbEncode(linSrgb.g), srgbEncode(linSrgb.b));
        } else {
            filmDisplay = sampleLut3DTetrahedral(rec709Lut, printOut);
        }
    } else {
        filmDisplay = float3(srgbEncode(c.r), srgbEncode(c.g), srgbEncode(c.b));
    }
    if (u2.y != 0u) {
        filmDisplay = float3(filmDisplay.g, filmDisplay.g, filmDisplay.g);
    }

    if (f0.w >= 0.9999f) {
        displayOut[idx] = saturate(filmDisplay);
    } else {
        float3 lr = rawLinIn[idx];
        float3 neutral = isDispIn
            ? float3(srgbEncode(lr.r), srgbEncode(lr.g), srgbEncode(lr.b))
            : float3(rawlabNeutralDisplay(lr.r), rawlabNeutralDisplay(lr.g), rawlabNeutralDisplay(lr.b));
        displayOut[idx] = saturate(lerp(neutral, filmDisplay, f0.w));
    }
}
#endif
)HLSL";

inline std::string buildD3D11AnalogShaderSource() {
    std::string s;
    s.reserve(40960);
    s += kD3D11AnalogShaderCommon;
    s += '\n';
    s += kD3D11AnalogShaderDiffusion;
    s += '\n';
    s += kD3D11AnalogShaderFilm;
    s += '\n';
    s += kD3D11AnalogShaderFilmSpatial;
    s += '\n';
    s += kD3D11AnalogShaderFilmFinish;
    return s;
}

} // namespace rawlab::analog
