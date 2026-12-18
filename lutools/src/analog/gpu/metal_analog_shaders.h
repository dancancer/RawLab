#pragma once

namespace rawlab::analog {

inline constexpr const char* kMetalAnalogShaderSource = R"METAL(
#include <metal_stdlib>
using namespace metal;

inline float analogSmoothstep(float e0, float e1, float x) {
    float t = clamp((x - e0) / max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float luma709(float3 c) {
    return max(0.0f, 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b);
}

inline int wrapIndex(int idx, int limit, uint edgeMode, thread float& edgeScale) {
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

inline float srgbEncode(float x) {
    x = clamp(x, 0.0f, 1.0f);
    return x <= 0.0031308f ? (12.92f * x) : (1.055f * pow(x, 1.0f / 2.4f) - 0.055f);
}

inline float rawlabNeutralDisplay(float x) {
    if (x <= 0.0f) return 0.0f;
    const float g = 0.1845f;
    float lin = 1.0f / (1.0f + ((1.0f - g) / g) * pow(g / x, 1.5f));
    return srgbEncode(lin);
}

inline float linearToAcescct(float x) {
    x = max(0.0f, x);
    if (x <= 0.0078125f) {
        return 10.5402377416545f * x + 0.0729055341958355f;
    }
    return clamp((log2(x) + 9.72f) * (1.0f / 17.52f), 0.0f, 1.0f);
}

inline float3 linearSrgbToRec2020(float3 c) {
    return float3(
        max(0.0f, 0.6274039f * c.r + 0.3292830f * c.g + 0.0433131f * c.b),
        max(0.0f, 0.0690973f * c.r + 0.9195404f * c.g + 0.0113623f * c.b),
        max(0.0f, 0.0163914f * c.r + 0.0880133f * c.g + 0.8955953f * c.b)
    );
}

inline float3 rec2020ToLinearSrgb(float3 c) {
    return float3(
        max(0.0f,  1.6604910f * c.r - 0.5876411f * c.g - 0.0728499f * c.b),
        max(0.0f, -0.1245505f * c.r + 1.1328999f * c.g - 0.0083494f * c.b),
        max(0.0f, -0.0181508f * c.r - 0.1005789f * c.g + 1.1187297f * c.b)
    );
}

inline float acescctToCineonNormalized(float c) {
    float lin = (c <= 0.155251141552511f)
        ? ((c - 0.0729055341958355f) / 10.5402377416545f)
        : exp2(c * 17.52f - 9.72f);
    float logLin = log10(max(lin, 1e-6f));
    return clamp((logLin + 2.5f) * (1.0f / 4.0f), 0.0f, 1.0f);
}

inline float3 applyParametricLab(float3 c, float labVib, float labDen, float labSep) {
    if (abs(labVib) > 1e-4f) {
        float avg = (c.r + c.g + c.b) * (1.0f / 3.0f);
        float sat = clamp(max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b)), 0.0f, 1.0f);
        float gain = (labVib >= 0.0f) ? (1.0f + labVib * (0.55f - 0.35f * sat)) : (1.0f + labVib * 0.65f);
        c = clamp(float3(avg) + (c - float3(avg)) * gain, float3(0.0f), float3(1.0f));
    }
    if (abs(labDen) > 1e-4f) {
        float gamma = exp2(0.35f * labDen);
        c.r = c.r <= 1e-6f ? 0.0f : pow(clamp(c.r, 0.0f, 1.0f), gamma);
        c.g = c.g <= 1e-6f ? 0.0f : pow(clamp(c.g, 0.0f, 1.0f), gamma);
        c.b = c.b <= 1e-6f ? 0.0f : pow(clamp(c.b, 0.0f, 1.0f), gamma);
    }
    if (abs(labSep) > 1e-4f) {
        float avg = (c.r + c.g + c.b) * (1.0f / 3.0f);
        float gain = 1.0f + 0.35f * labSep;
        c = clamp(float3(avg) + (c - float3(avg)) * gain, float3(0.0f), float3(1.0f));
    }
    return c;
}

inline float3 sampleLut3DTetrahedral(texture3d<float, access::read> lut, float3 rgb) {
    int n = int(lut.get_width());
    float nm1 = float(n - 1);
    float fr = clamp(rgb.r, 0.0f, 1.0f) * nm1;
    float fg = clamp(rgb.g, 0.0f, 1.0f) * nm1;
    float fb = clamp(rgb.b, 0.0f, 1.0f) * nm1;

    int r0 = min(int(fr), n - 1);
    int g0 = min(int(fg), n - 1);
    int b0 = min(int(fb), n - 1);
    int r1 = min(r0 + 1, n - 1);
    int g1 = min(g0 + 1, n - 1);
    int b1 = min(b0 + 1, n - 1);

    float dr = fr - float(r0);
    float dg = fg - float(g0);
    float db = fb - float(b0);

    float3 c000 = lut.read(uint3(r0, g0, b0)).rgb;
    float3 c111 = lut.read(uint3(r1, g1, b1)).rgb;
    float3 ca = float3(0.0f);
    float3 cb = float3(0.0f);
    float wa = 0.0f, wb = 0.0f, wc = 0.0f, wd = 0.0f;

    if (dr >= dg) {
        if (dg >= db) {
            ca = lut.read(uint3(r1, g0, b0)).rgb;
            cb = lut.read(uint3(r1, g1, b0)).rgb;
            wa = 1.0f - dr; wb = dr - dg; wc = dg - db; wd = db;
        } else if (dr >= db) {
            ca = lut.read(uint3(r1, g0, b0)).rgb;
            cb = lut.read(uint3(r1, g0, b1)).rgb;
            wa = 1.0f - dr; wb = dr - db; wc = db - dg; wd = dg;
        } else {
            ca = lut.read(uint3(r0, g0, b1)).rgb;
            cb = lut.read(uint3(r1, g0, b1)).rgb;
            wa = 1.0f - db; wb = db - dr; wc = dr - dg; wd = dg;
        }
    } else {
        if (db >= dg) {
            ca = lut.read(uint3(r0, g0, b1)).rgb;
            cb = lut.read(uint3(r0, g1, b1)).rgb;
            wa = 1.0f - db; wb = db - dg; wc = dg - dr; wd = dr;
        } else if (db >= dr) {
            ca = lut.read(uint3(r0, g1, b0)).rgb;
            cb = lut.read(uint3(r0, g1, b1)).rgb;
            wa = 1.0f - dg; wb = dg - db; wc = db - dr; wd = dr;
        } else {
            ca = lut.read(uint3(r0, g1, b0)).rgb;
            cb = lut.read(uint3(r1, g1, b0)).rgb;
            wa = 1.0f - dg; wb = dg - dr; wc = dr - db; wd = db;
        }
    }
    return c000 * wa + ca * wb + cb * wc + c111 * wd;
}

// ============================================================================
// Pure-integer deterministic PCG3D dye-cloud grain (bit-exact with CPU)
// ============================================================================
inline uint3 pcg3d(uint3 v) {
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

inline float3 hashDyeGaussian3(int ix, int iy, uint seed) {
    const float kInv24 = 1.0f / 16777216.0f;
    uint ux = as_type<uint>(ix);
    uint uy = as_type<uint>(iy);
    uint3 u0 = pcg3d(uint3(ux, uy, seed));
    uint3 u1 = pcg3d(uint3(ux, uy, seed ^ 0x9E3779B9u));
    uint3 u2 = pcg3d(uint3(ux, uy, seed ^ 0x85EBCA6Bu));
    float3 fa = float3(u0 >> 8u) * kInv24;
    float3 fb = float3(u1 >> 8u) * kInv24;
    float3 fc = float3(u2 >> 8u) * kInv24;
    return (fa + fb + fc - 1.5f) * 2.0f;
}

inline float3 sampleDyeOctave(float px, float py, uint seed) {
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

    float3 x0 = mix(n00, n10, ux);
    float3 x1 = mix(n01, n11, ux);
    return mix(x0, x1, uy) * 1.41421356f;
}

inline float exposureGrainGain(float ev, float density, bool isReversal, float exposureCoupling) {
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

// ============================================================================
// Uniform parameter blocks (only uint/int/float fields for exact C++/MSL layout)
// ============================================================================
struct ScatterParams {
    uint width;
    uint height;
    uint recoveryEnabled;
    int recoveryRing;
    float recoverySat;
    float clipStart;
    float boostStops;
    float boostGain;
};

struct DownsampleParams {
    int srcWidth;
    int srcHeight;
    int dstWidth;
    int dstHeight;
    uint edgeMode;
};

struct BlurParams {
    int width;
    int height;
    int radius;
    uint edgeMode;
    float mirrorGain;
    float weights[65]; // symmetric Gaussian weights w[0..radius]
};

struct DiffCompositeParams {
    uint width;
    uint height;
    uint scaleCount;
    uint sameSizeMask; // bit k set if scale k texture has exact (width, height)
    float directR;
    float directG;
    float directB;
    float w0R; float w0G; float w0B;
    float w1R; float w1G; float w1B;
    float w2R; float w2G; float w2B;
    float w3R; float w3G; float w3B;
};

struct FilmPrepParams {
    uint width;
    uint height;
    uint hasUvTable;
    uint uvGridN;
    float userExpScale;
    float rawWbGainR;
    float rawWbGainG;
    float rawWbGainB;
};

struct FilmPierceCanvasParams {
    uint srcWidth;
    uint srcHeight;
    uint dstWidth;
    uint dstHeight;
    uint canvasDiv;
    uint pad0;
    float halThreshold;
    float halKnee;
};

struct MtfBlurParams {
    uint width;
    uint height;
    int radius;
    uint pad0;
    float mtfStrength;
    float pad1;
    float pad2;
    float pad3;
    float4 weights[17];
};

struct HalationCompositeParams {
    uint width;
    uint height;
    float amount;
    float blueLeak;
    float wR0; float wR1; float wR2; float pad2;
    float wG0; float wG1; float wG2; float pad3;
    float4 uvR[3];
    float4 uvG[3];
};

struct FilmStockGrainParams {
    uint width;
    uint height;
    uint useC2C;
    uint runGrain;
    uint isReversal;
    uint isMono;
    uint grainSeed;
    uint clumpSeed;
    uint hasExtGrainCurves;
    uint pad0;
    uint pad1;
    uint pad2;
    float stockExpScale;
    float normScaleX;
    float normScaleY;
    float grainsPerShort;
    float fineNyquist;
    float clumpNyquist;
    float subPixelClumpBoost;
    float ampBase;
    float baseClump;
    float baseChroma;
    float exposureCoupling;
    float chMulR;
    float chMulG;
    float chMulB;
    float roiOriginX;
    float roiStepX;
    float roiDenomX;
    float roiOriginY;
    float roiStepY;
    float roiDenomY;
    float grainCurves[48];
};

struct DirStepParams {
    uint width;
    uint height;
    uint pad0;
    uint pad1;
    float dirStrength;
    float w0;
    float wCross;
    float blendOrig;
};

struct AcutanceDiffParams {
    uint width;
    uint height;
    float amount;
    float ringing;
};

struct ScanAutoWbParams {
    uint width;
    uint height;
    uint isV4;
    uint isMono;
    float4 scanRow0;
    float4 scanRow1;
    float4 scanRow2;
    float4 invGammaHi_pad;
    float4 invGammaSh_pad;
    float4 blackFloor_pad;
    float4 scanGain_pad;
    float4 labParams;
};

struct FilmFinishParams {
    uint width;
    uint height;
    uint hasVib;
    uint hasDen;
    uint hasSep;
    uint hasPrint;
    uint displayInput;
    uint outputMode;
    uint useAutoWb;
    uint isMonochrome;
    uint pad0;
    uint pad1;
    float absVib;
    float absDen;
    float absSep;
    float strength;
    float4 scanRow0;
    float4 scanRow1;
    float4 scanRow2;
    float4 invGammaHi_pad;
    float4 invGammaSh_pad;
    float4 blackFloor_pad;
    float4 scanGain_pad;
};

// ============================================================================
// Diffusion Kernels
// ============================================================================
kernel void analogDiffusionScatterSource(
    constant ScatterParams& p [[buffer(0)]],
    device const packed_float3* srcBuf [[buffer(1)]],
    texture2d<float, access::write> dstTex [[texture(0)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    uint idx = gid.y * p.width + gid.x;
    float3 c = float3(srcBuf[idx]);
    if (p.boostStops <= 1e-4f && p.recoveryEnabled == 0u) {
        dstTex.write(float4(clamp(c, float3(-65000.0f), float3(65000.0f)), 1.0f), gid);
        return;
    }
    float3 rgb = max(c, float3(0.0f));
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    if (peak > p.clipStart * 0.84f) {
        float clipMask = analogSmoothstep(p.clipStart * 0.84f, p.clipStart, peak);
        if (p.recoveryEnabled != 0u && clipMask > 1e-3f) {
            const int kDx[8] = {-1, 0, 1, -1, 1, -1, 0, 1};
            const int kDy[8] = {-1, -1, -1, 0, 0, 1, 1, 1};
            float3 csum = float3(0.0f);
            float wsum = 0.0f;
            int w = int(p.width);
            int h = int(p.height);
            for (int k = 0; k < 8; ++k) {
                int sx = clamp(int(gid.x) + kDx[k] * p.recoveryRing, 0, w - 1);
                int sy = clamp(int(gid.y) + kDy[k] * p.recoveryRing, 0, h - 1);
                float3 n = max(float3(srcBuf[uint(sy) * p.width + uint(sx)]), float3(0.0f));
                float np = max(n.r, max(n.g, n.b));
                float unclipped = 1.0f - analogSmoothstep(p.clipStart * 0.70f, p.clipStart * 1.00f, np);
                float nl = luma709(n);
                if (unclipped > 1e-3f && nl > 1e-4f) {
                    float wt = unclipped * nl;
                    csum += (n / nl) * wt;
                    wsum += wt;
                }
            }
            if (wsum > 1e-4f) {
                float l = luma709(rgb);
                float3 rec = l * (1.0f + (csum / wsum - 1.0f) * p.recoverySat);
                rgb = mix(rgb, max(rec, float3(0.0f)), clipMask);
            }
        }
        if (p.boostStops > 1e-4f) {
            float mult = 1.0f + (p.boostGain - 1.0f) * clipMask;
            rgb = min(rgb * mult, float3(65000.0f));
        }
        c = rgb;
    }
    dstTex.write(float4(clamp(c, float3(-65000.0f), float3(65000.0f)), 1.0f), gid);
}

kernel void analogDownsampleH(
    constant DownsampleParams& p [[buffer(0)]],
    texture2d<float, access::read> srcTex [[texture(0)]],
    texture2d<float, access::write> dstTex [[texture(1)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (int(gid.x) >= p.dstWidth || int(gid.y) >= p.srcHeight) return;
    const float k5[5] = {1.0f / 16.0f, 4.0f / 16.0f, 6.0f / 16.0f, 4.0f / 16.0f, 1.0f / 16.0f};
    int cx = int(gid.x) * 2;
    float3 sum = float3(0.0f);
    for (int d = -2; d <= 2; ++d) {
        float es = 1.0f;
        int sx = wrapIndex(cx + d, p.srcWidth, p.edgeMode, es);
        sum += srcTex.read(uint2(uint(sx), gid.y)).rgb * (k5[d + 2] * es);
    }
    dstTex.write(float4(sum, 1.0f), gid);
}

kernel void analogDownsampleV(
    constant DownsampleParams& p [[buffer(0)]],
    texture2d<float, access::read> srcTex [[texture(0)]],
    texture2d<float, access::write> dstTex [[texture(1)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (int(gid.x) >= p.dstWidth || int(gid.y) >= p.dstHeight) return;
    const float k5[5] = {1.0f / 16.0f, 4.0f / 16.0f, 6.0f / 16.0f, 4.0f / 16.0f, 1.0f / 16.0f};
    int cy = int(gid.y) * 2;
    float3 sum = float3(0.0f);
    for (int d = -2; d <= 2; ++d) {
        float es = 1.0f;
        int sy = wrapIndex(cy + d, p.srcHeight, p.edgeMode, es);
        sum += srcTex.read(uint2(gid.x, uint(sy))).rgb * (k5[d + 2] * es);
    }
    dstTex.write(float4(sum, 1.0f), gid);
}

kernel void analogBlurH(
    constant BlurParams& p [[buffer(0)]],
    texture2d<float, access::read> srcTex [[texture(0)]],
    texture2d<float, access::write> dstTex [[texture(1)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (int(gid.x) >= p.width || int(gid.y) >= p.height) return;
    int x = int(gid.x);
    float3 sum = srcTex.read(gid).rgb * p.weights[0];
    for (int d = 1; d <= p.radius; ++d) {
        float w = p.weights[d];
        int rx1 = x - d;
        float es1 = 1.0f;
        int sx1 = wrapIndex(rx1, p.width, p.edgeMode, es1);
        float m1 = (rx1 < 0 || rx1 >= p.width) ? p.mirrorGain : 1.0f;
        sum += srcTex.read(uint2(uint(sx1), gid.y)).rgb * (w * es1 * m1);

        int rx2 = x + d;
        float es2 = 1.0f;
        int sx2 = wrapIndex(rx2, p.width, p.edgeMode, es2);
        float m2 = (rx2 < 0 || rx2 >= p.width) ? p.mirrorGain : 1.0f;
        sum += srcTex.read(uint2(uint(sx2), gid.y)).rgb * (w * es2 * m2);
    }
    dstTex.write(float4(sum, 1.0f), gid);
}

kernel void analogBlurV(
    constant BlurParams& p [[buffer(0)]],
    texture2d<float, access::read> srcTex [[texture(0)]],
    texture2d<float, access::write> dstTex [[texture(1)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (int(gid.x) >= p.width || int(gid.y) >= p.height) return;
    int y = int(gid.y);
    float3 sum = srcTex.read(gid).rgb * p.weights[0];
    for (int d = 1; d <= p.radius; ++d) {
        float w = p.weights[d];
        int ry1 = y - d;
        float es1 = 1.0f;
        int sy1 = wrapIndex(ry1, p.height, p.edgeMode, es1);
        float m1 = (ry1 < 0 || ry1 >= p.height) ? p.mirrorGain : 1.0f;
        sum += srcTex.read(uint2(gid.x, uint(sy1))).rgb * (w * es1 * m1);

        int ry2 = y + d;
        float es2 = 1.0f;
        int sy2 = wrapIndex(ry2, p.height, p.edgeMode, es2);
        float m2 = (ry2 < 0 || ry2 >= p.height) ? p.mirrorGain : 1.0f;
        sum += srcTex.read(uint2(gid.x, uint(sy2))).rgb * (w * es2 * m2);
    }
    dstTex.write(float4(sum, 1.0f), gid);
}

kernel void analogDiffusionComposite(
    constant DiffCompositeParams& p [[buffer(0)]],
    device packed_float3* linBuf [[buffer(1)]],
    texture2d<float, access::sample> sc0 [[texture(0)]],
    texture2d<float, access::sample> sc1 [[texture(1)]],
    texture2d<float, access::sample> sc2 [[texture(2)]],
    texture2d<float, access::sample> sc3 [[texture(3)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    constexpr sampler linSamp(coord::normalized, address::clamp_to_edge, filter::linear);
    float2 uv = (float2(gid) + 0.5f) / float2(float(p.width), float(p.height));

    float3 scatter = float3(0.0f);
    if (p.scaleCount > 0u) {
        float3 s = ((p.sameSizeMask & 1u) != 0u) ? sc0.read(gid).rgb : sc0.sample(linSamp, uv).rgb;
        scatter += s * float3(p.w0R, p.w0G, p.w0B);
    }
    if (p.scaleCount > 1u) {
        float3 s = ((p.sameSizeMask & 2u) != 0u) ? sc1.read(gid).rgb : sc1.sample(linSamp, uv).rgb;
        scatter += s * float3(p.w1R, p.w1G, p.w1B);
    }
    if (p.scaleCount > 2u) {
        float3 s = ((p.sameSizeMask & 4u) != 0u) ? sc2.read(gid).rgb : sc2.sample(linSamp, uv).rgb;
        scatter += s * float3(p.w2R, p.w2G, p.w2B);
    }
    if (p.scaleCount > 3u) {
        float3 s = ((p.sameSizeMask & 8u) != 0u) ? sc3.read(gid).rgb : sc3.sample(linSamp, uv).rgb;
        scatter += s * float3(p.w3R, p.w3G, p.w3B);
    }

    uint idx = gid.y * p.width + gid.x;
    float3 direct = float3(linBuf[idx]);
    float3 out = direct * float3(p.directR, p.directG, p.directB) + scatter;
    linBuf[idx] = packed_float3(out);
}

// ============================================================================
// Film Emulsion Kernels (A2 Spatial, A3 Negative Scan, A4 Coupled Grain)
// ============================================================================
inline float3 linearSrgbToXyz(float3 c) {
    return float3(
        0.4124564f * c.r + 0.3575761f * c.g + 0.1804375f * c.b,
        0.2126729f * c.r + 0.7151522f * c.g + 0.0721750f * c.b,
        0.0193339f * c.r + 0.1191920f * c.g + 0.9503041f * c.b
    );
}

kernel void analogFilmPrepLinear(
    constant FilmPrepParams& p [[buffer(0)]],
    device const packed_float3* linIn [[buffer(1)]],
    texture2d<float, access::read> uvTableTex [[texture(0)]],
    texture2d<float, access::write> outExposure [[texture(1)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    uint idx = gid.y * p.width + gid.x;
    float3 lin = max(float3(linIn[idx]) * p.userExpScale, float3(0.0f));
    float3 H;
    if (p.hasUvTable != 0u && p.uvGridN >= 8u) {
        float3 xyz = linearSrgbToXyz(lin);
        float y = max(0.0f, xyz.y);
        float denom = xyz.x + 15.0f * xyz.y + 3.0f * xyz.z;
        float u = (denom > 1e-8f) ? (4.0f * xyz.x / denom) : 0.19783001f;
        float v = (denom > 1e-8f) ? (9.0f * xyz.y / denom) : 0.46831999f;
        int n = int(p.uvGridN);
        float scale = float(n - 1) / 0.65f;
        float fx = clamp(u * scale, 0.0f, float(n - 1));
        float fy = clamp(v * scale, 0.0f, float(n - 1));
        int x0 = min(int(fx), n - 1);
        int y0 = min(int(fy), n - 1);
        int x1 = min(x0 + 1, n - 1);
        int y1 = min(y0 + 1, n - 1);
        float tx = fx - float(x0);
        float ty = fy - float(y0);
        float3 c00 = uvTableTex.read(uint2(x0, y0)).rgb;
        float3 c10 = uvTableTex.read(uint2(x1, y0)).rgb;
        float3 c01 = uvTableTex.read(uint2(x0, y1)).rgb;
        float3 c11 = uvTableTex.read(uint2(x1, y1)).rgb;
        float3 uvSample = mix(mix(c00, c10, tx), mix(c01, c11, tx), ty);
        float du = u - 0.19783001f;
        float dv = v - 0.46831999f;
        float neutralBlend = exp(-(du * du + dv * dv) * (1.0f / (0.0025f * 0.0025f)));
        uvSample = mix(uvSample, float3(1.0f), neutralBlend);
        H = max(y * uvSample * float3(p.rawWbGainR, p.rawWbGainG, p.rawWbGainB), float3(0.0f));
    } else {
        H = linearSrgbToRec2020(lin);
    }
    outExposure.write(float4(H, 1.0f), gid);
}

kernel void analogFilmMtfBlurH(
    constant MtfBlurParams& p [[buffer(0)]],
    texture2d<float, access::read> srcTex [[texture(0)]],
    texture2d<float, access::write> dstTex [[texture(1)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    int w = int(p.width);
    int x = int(gid.x);
    float3 sum = srcTex.read(gid).rgb * p.weights[0].rgb;
    for (int d = 1; d <= p.radius; ++d) {
        float3 wk = p.weights[d].rgb;
        int sx1 = clamp(x - d, 0, w - 1);
        int sx2 = clamp(x + d, 0, w - 1);
        sum += (srcTex.read(uint2(sx1, gid.y)).rgb + srcTex.read(uint2(sx2, gid.y)).rgb) * wk;
    }
    dstTex.write(float4(sum, 1.0f), gid);
}

kernel void analogFilmMtfBlurV(
    constant MtfBlurParams& p [[buffer(0)]],
    texture2d<float, access::read> srcBlurH [[texture(0)]],
    texture2d<float, access::read> origTex [[texture(1)]],
    texture2d<float, access::write> dstTex [[texture(2)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    int h = int(p.height);
    int y = int(gid.y);
    float3 sum = srcBlurH.read(gid).rgb * p.weights[0].rgb;
    for (int d = 1; d <= p.radius; ++d) {
        float3 wk = p.weights[d].rgb;
        int sy1 = clamp(y - d, 0, h - 1);
        int sy2 = clamp(y + d, 0, h - 1);
        sum += (srcBlurH.read(uint2(gid.x, sy1)).rgb + srcBlurH.read(uint2(gid.x, sy2)).rgb) * wk;
    }
    float3 orig = origTex.read(gid).rgb;
    float3 out = max(orig + (sum - orig) * p.mtfStrength, float3(0.0f));
    dstTex.write(float4(out, 1.0f), gid);
}

kernel void analogFilmPierceToCanvas(
    constant FilmPierceCanvasParams& p [[buffer(0)]],
    texture2d<float, access::read> expTex [[texture(0)]],
    texture2d<float, access::write> canvasTex [[texture(1)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.dstWidth || gid.y >= p.dstHeight) return;
    uint x0 = gid.x * p.canvasDiv;
    uint y0 = gid.y * p.canvasDiv;
    uint x1 = min(p.srcWidth, x0 + p.canvasDiv);
    uint y1 = min(p.srcHeight, y0 + p.canvasDiv);
    float sum = 0.0f;
    float cnt = 0.0f;
    for (uint y = y0; y < y1; ++y) {
        for (uint x = x0; x < x1; ++x) {
            float3 c = max(expTex.read(uint2(x, y)).rgb, float3(0.0f));
            float lum = 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
            float maxCh = max(c.r, max(c.g, c.b));
            float sig = max(lum, maxCh * 0.64f);
            float soft = clamp(sig - p.halThreshold + p.halKnee, 0.0f, 2.0f * p.halKnee);
            float ex = min(65000.0f, (soft * soft) / (4.0f * p.halKnee + 1e-5f) + max(0.0f, sig - p.halThreshold - p.halKnee));
            sum += ex;
            cnt += 1.0f;
        }
    }
    float avg = sum / max(cnt, 1.0f);
    canvasTex.write(float4(avg, avg, avg, 1.0f), gid);
}

kernel void analogFilmHalationComposite(
    constant HalationCompositeParams& p [[buffer(0)]],
    texture2d<float, access::read> linInTex [[texture(0)]],
    texture2d<float, access::sample> r0 [[texture(1)]],
    texture2d<float, access::sample> r1 [[texture(2)]],
    texture2d<float, access::sample> r2 [[texture(3)]],
    texture2d<float, access::sample> g0 [[texture(4)]],
    texture2d<float, access::sample> g1 [[texture(5)]],
    texture2d<float, access::sample> g2 [[texture(6)]],
    texture2d<float, access::write> linOutTex [[texture(7)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    constexpr sampler linSamp(coord::normalized, address::clamp_to_edge, filter::linear);
    float2 fxy = float2(gid) + 0.5f;

    float hR = r0.sample(linSamp, fxy * p.uvR[0].xy + p.uvR[0].zw).r * p.wR0 +
               r1.sample(linSamp, fxy * p.uvR[1].xy + p.uvR[1].zw).r * p.wR1 +
               r2.sample(linSamp, fxy * p.uvR[2].xy + p.uvR[2].zw).r * p.wR2;
    float hG = g0.sample(linSamp, fxy * p.uvG[0].xy + p.uvG[0].zw).r * p.wG0 +
               g1.sample(linSamp, fxy * p.uvG[1].xy + p.uvG[1].zw).r * p.wG1 +
               g2.sample(linSamp, fxy * p.uvG[2].xy + p.uvG[2].zw).r * p.wG2;

    float3 c = max(linInTex.read(gid).rgb, float3(0.0f));
    if (hR > 1e-6f || hG > 1e-6f) {
        float mask = 1.0f / (1.0f + 0.88f * max(c.r, c.g));
        c.r += p.amount * mask * hR;
        c.g += p.amount * mask * hG;
        c.b += p.amount * mask * (hG * p.blueLeak);
    }
    linOutTex.write(float4(c, 1.0f), gid);
}

inline float sampleGrainCurve16(constant float* curve, int baseIdx, float d) {
    float k = clamp(d, 0.0f, 1.0f) * 15.0f;
    int k0 = min(int(k), 14);
    float t = k - float(k0);
    float v0 = curve[baseIdx + k0];
    float v1 = curve[baseIdx + k0 + 1];
    return v0 + (v1 - v0) * t;
}

kernel void analogFilmStockAndGrain(
    constant FilmStockGrainParams& p [[buffer(0)]],
    texture2d<float, access::read> linTex [[texture(0)]],
    texture3d<float, access::read> stockLut [[texture(1)]],
    texture3d<float, access::read> cctToCineonLut [[texture(2)]],
    texture2d<float, access::write> densityTex [[texture(3)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    float3 lin = max(linTex.read(gid).rgb, float3(0.0f));

    float3 r2020 = lin * p.stockExpScale;
    float3 cct = float3(
        linearToAcescct(r2020.r),
        linearToAcescct(r2020.g),
        linearToAcescct(r2020.b)
    );
    float3 d = sampleLut3DTetrahedral(stockLut, cct);
    if ((p.useC2C & 1u) != 0u) {
        if ((p.useC2C & 2u) != 0u) {
            d = float3(acescctToCineonNormalized(d.r), acescctToCineonNormalized(d.g), acescctToCineonNormalized(d.b));
        } else {
            d = sampleLut3DTetrahedral(cctToCineonLut, d);
        }
    }

    if (p.runGrain != 0u) {
        float luma = 0.2126f * lin.r + 0.7152f * lin.g + 0.0722f * lin.b;
        float lumaEv = log2(max(luma, 1e-6f) * (1.0f / 0.18f));
        float3 ev = 0.70f * lumaEv + 0.30f * float3(
            log2(max(lin.r, 1e-6f) * (1.0f / 0.18f)),
            log2(max(lin.g, 1e-6f) * (1.0f / 0.18f)),
            log2(max(lin.b, 1e-6f) * (1.0f / 0.18f))
        );
        // Match CPU u8 EV quantization range [-7, +5] for exact parity
        ev = clamp(ev, float3(-7.0f), float3(5.0f));
        float evLuma = 0.2126f * ev.r + 0.7152f * ev.g + 0.0722f * ev.b;

        // Full-frame position, so a viewport render places the same grain as the whole frame.
        float u = (p.roiOriginX + (float(gid.x) + 0.5f) * p.roiStepX) / p.roiDenomX;
        float v = (p.roiOriginY + (float(gid.y) + 0.5f) * p.roiStepY) / p.roiDenomY;
        float fx = u * p.normScaleX * p.grainsPerShort;
        float fy = v * p.normScaleY * p.grainsPerShort;

        float3 fine = sampleDyeOctave(fx, fy, p.grainSeed);
        float cx = (fx * 0.7986355f - fy * 0.6018150f) * (1.0f / 1.75f);
        float cy = (fx * 0.6018150f + fy * 0.7986355f) * (1.0f / 1.75f);
        float3 clump = sampleDyeOctave(cx, cy, p.clumpSeed);

        bool isRev = (p.isReversal != 0u);
        bool isMono = (p.isMono != 0u);
        float underShadowT = (!isRev) ? analogSmoothstep(0.5f, 3.0f, -evLuma) * p.exposureCoupling : 0.0f;
        float clumpW = clamp(p.baseClump + 0.12f * underShadowT, 0.10f, 0.42f);
        float fineW = 1.0f - clumpW;
        float localChroma = isMono ? 0.0f : min(1.0f, p.baseChroma + 0.10f * underShadowT);

        float cEff = (clumpW + p.subPixelClumpBoost) * p.clumpNyquist;
        float fEff = fineW * p.fineNyquist;
        float3 t = fine * fEff + clump * cEff;
        float shared = 0.299f * t.r + 0.587f * t.g + 0.114f * t.b;
        float3 gr = isMono
            ? float3(shared)
            : (float3(shared) + (t - float3(shared)) * localChroma) * float3(p.chMulR, p.chMulG, p.chMulB);

        float gainR = 0.0f, gainG = 0.0f, gainB = 0.0f;
        if (isMono) {
            float gMono = exposureGrainGain(evLuma, d.g, isRev, p.exposureCoupling);
            if (p.hasExtGrainCurves != 0u) {
                gMono *= (1.0f + (sampleGrainCurve16(p.grainCurves, 16, d.g) - 1.0f) * 0.65f);
            }
            gainR = gainG = gainB = gMono;
        } else {
            gainR = exposureGrainGain(ev.r, d.r, isRev, p.exposureCoupling);
            gainG = exposureGrainGain(ev.g, d.g, isRev, p.exposureCoupling);
            gainB = exposureGrainGain(ev.b, d.b, isRev, p.exposureCoupling);
            if (p.hasExtGrainCurves != 0u) {
                gainR *= (1.0f + (sampleGrainCurve16(p.grainCurves, 0, d.r) - 1.0f) * 0.65f);
                gainG *= (1.0f + (sampleGrainCurve16(p.grainCurves, 16, d.g) - 1.0f) * 0.65f);
                gainB *= (1.0f + (sampleGrainCurve16(p.grainCurves, 32, d.b) - 1.0f) * 0.65f);
            }
        }

        d = clamp(d + gr * p.ampBase * float3(gainR, gainG, gainB), float3(0.0f), float3(1.0f));
    }

    densityTex.write(float4(d, 1.0f), gid);
}

kernel void analogFilmDirInhibitStep(
    constant DirStepParams& p [[buffer(0)]],
    texture2d<float, access::read> origTex [[texture(0)]],
    texture2d<float, access::read> curTex [[texture(1)]],
    texture2d<float, access::sample> blurHalf [[texture(2)]],
    texture2d<float, access::write> outTex [[texture(3)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    constexpr sampler linSamp(coord::normalized, address::clamp_to_edge, filter::linear);
    float hw = float((p.width + 1u) / 2u);
    float hh = float((p.height + 1u) / 2u);
    float2 uv = float2((float(gid.x) * 0.5f + 0.5f) / hw, (float(gid.y) * 0.5f + 0.5f) / hh);
    float3 b = blurHalf.sample(linSamp, uv).rgb;
    float3 cur = curTex.read(gid).rgb;
    float3 orig = origTex.read(gid).rgb;
    float3 diff = cur - b;
    float3 delta = p.w0 * diff - p.wCross * 0.5f * float3(diff.g + diff.b, diff.r + diff.b, diff.r + diff.g);
    float3 base = mix(cur, orig, p.blendOrig);
    float3 res = clamp(base + p.dirStrength * (1.0f - p.blendOrig) * delta, float3(0.0f), float3(1.0f));
    outTex.write(float4(res, 1.0f), gid);
}

kernel void analogAcutanceSubtract(
    constant AcutanceDiffParams& p [[buffer(0)]],
    texture2d<float, access::read> aTex [[texture(0)]],
    texture2d<float, access::read> bTex [[texture(1)]],
    texture2d<float, access::write> outTex [[texture(2)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    float3 hi = aTex.read(gid).rgb - bTex.read(gid).rgb;
    outTex.write(float4(hi, 1.0f), gid);
}

kernel void analogAcutanceApply(
    constant AcutanceDiffParams& p [[buffer(0)]],
    texture2d<float, access::read> baseTex [[texture(0)]],
    texture2d<float, access::read> hiTex [[texture(1)]],
    texture2d<float, access::sample> hiBlurHalfTex [[texture(2)]],
    texture2d<float, access::write> outTex [[texture(3)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    float3 base = baseTex.read(gid).rgb;
    float3 hi = hiTex.read(gid).rgb;
    if (p.ringing > 1e-4f) {
        constexpr sampler linSamp(coord::normalized, address::clamp_to_edge, filter::linear);
        float hw = float((p.width + 1u) / 2u);
        float hh = float((p.height + 1u) / 2u);
        float2 uv = float2((float(gid.x) * 0.5f + 0.5f) / hw, (float(gid.y) * 0.5f + 0.5f) / hh);
        float3 hb = hiBlurHalfTex.sample(linSamp, uv).rgb;
        hi += p.ringing * (hi - hb);
    }
    float3 out = clamp(base + hi * p.amount, float3(0.0f), float3(1.0f));
    outTex.write(float4(out, 1.0f), gid);
}

inline float negScanTone(float u) {
    if (u <= 0.55f) return max(0.0f, u);
    float ex = u - 0.55f;
    return min(1.0f, 0.55f + ex / (1.0f + ex * 1.45f));
}

inline float3 evalNegScanLinear(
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
    float3 g = mix(invGSh_pad.xyz, invGHi_pad.xyz, w);
    float3 r0 = 0.18f * pow(float3(10.0f), clamp(d * g, float3(-4.0f), float3(3.0f)));
    float3 e = max(float3(0.0f), r0 - blkFloor_pad.xyz) * scanGain_pad.xyz * autoGain;
    if (isMono != 0u) {
        float y = negScanTone(0.2126f * e.r + 0.7152f * e.g + 0.0722f * e.b);
        return float3(y, y, y);
    }
    return float3(negScanTone(e.r), negScanTone(e.g), negScanTone(e.b));
}

kernel void analogScanAutoWb(
    constant ScanAutoWbParams& p [[buffer(0)]],
    device float4* outAutoGain [[buffer(1)]],
    texture2d<float, access::read> densityTex [[texture(0)]],
    uint2 tid [[thread_position_in_threadgroup]]
) {
    threadgroup float4 sNear[64];
    threadgroup float4 sHi[64];
    threadgroup float2 sStats[64]; // (vegCnt, brightCnt)
    uint tid1d = tid.y * 8u + tid.x;
    float3 nrSum = float3(0.0f);
    float nrCnt = 0.0f;
    float3 hiSum = float3(0.0f);
    float hiCnt = 0.0f;
    float vegCnt = 0.0f;
    float brightCnt = 0.0f;
    uint w = p.width;
    uint h = p.height;
    for (uint sy = 0u; sy < 2u; ++sy) {
        uint gy = tid.y * 2u + sy;
        uint py = min(h - 1u, (gy * 2u + 1u) * h / 32u);
        for (uint sx = 0u; sx < 2u; ++sx) {
            uint gx = tid.x * 2u + sx;
            uint px = min(w - 1u, (gx * 2u + 1u) * w / 32u);
            float3 c = densityTex.read(uint2(px, py)).rgb;
            if (p.isV4 != 0u) {
                c = applyParametricLab(c, p.labParams.x, p.labParams.y, p.labParams.z);
            }
            float3 s = evalNegScanLinear(c, p.scanRow0, p.scanRow1, p.scanRow2,
                                         p.invGammaHi_pad, p.invGammaSh_pad,
                                         p.blackFloor_pad, p.scanGain_pad, p.isMono, float3(1.0f));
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
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (tid1d == 0u) {
        float4 totNear = float4(0.0f);
        float4 totHi = float4(0.0f);
        float2 totStats = float2(0.0f);
        for (uint i = 0u; i < 64u; ++i) {
            totNear += sNear[i];
            totHi += sHi[i];
            totStats += sStats[i];
        }
        float vegFrac = totStats.x / 256.0f;
        float brightFrac = totStats.y / 256.0f;
        float3 best = float3(1.0f);
        if (brightFrac >= 0.15f && p.isMono == 0u) {
            float bestCast = 1e9f;
            if (totNear.w >= 10.0f) {
                float3 m = max(totNear.rgb / totNear.w, float3(1e-4f));
                if (!(vegFrac > 0.10f && m.g > min(m.r, m.b) * 1.03f && m.g >= m.r * 0.99f)) {
                    float yl = 0.2126f * m.r + 0.7152f * m.g + 0.0722f * m.b;
                    float3 gN = clamp(yl / m, float3(0.92f), float3(1.09f));
                    if (!(vegFrac > 0.10f && gN.g < max(gN.r, gN.b) * 0.98f)) {
                        float cN = abs(log(max(gN.r / max(gN.g, 1e-4f), 1e-4f))) +
                                   abs(log(max(gN.b / max(gN.g, 1e-4f), 1e-4f)));
                        best = gN;
                        bestCast = cN;
                    }
                }
            }
            if (totHi.w >= 10.0f) {
                float3 m = max(totHi.rgb / totHi.w, float3(1e-4f));
                if (!(vegFrac > 0.10f && m.g > min(m.r, m.b) * 1.03f && m.g >= m.r * 0.99f)) {
                    float yl = 0.2126f * m.r + 0.7152f * m.g + 0.0722f * m.b;
                    float3 gH = clamp(yl / m, float3(0.92f), float3(1.09f));
                    if (!(vegFrac > 0.10f && gH.g < max(gH.r, gH.b) * 0.98f)) {
                        float cH = abs(log(max(gH.r / max(gH.g, 1e-4f), 1e-4f))) +
                                   abs(log(max(gH.b / max(gH.g, 1e-4f), 1e-4f)));
                        if (cH < bestCast) best = gH;
                    }
                }
            }
            if (brightFrac < 0.30f) {
                float wLuma = (brightFrac - 0.15f) / 0.15f;
                best = mix(float3(1.0f), best, wLuma);
            }
        }
        outAutoGain[0] = float4(best, 1.0f);
    }
}

kernel void analogFilmLabPrintFinish(
    constant FilmFinishParams& p [[buffer(0)]],
    device const packed_float3* rawLinIn [[buffer(1)]],
    device packed_float3* displayOut [[buffer(2)]],
    device const float4* autoGainBuf [[buffer(3)]],
    texture2d<float, access::read> densityTex [[texture(0)]],
    texture3d<float, access::read> vibLut [[texture(1)]],
    texture3d<float, access::read> denLut [[texture(2)]],
    texture3d<float, access::read> sepLut [[texture(3)]],
    texture3d<float, access::read> printLut [[texture(4)]],
    texture3d<float, access::read> rec709Lut [[texture(5)]],
    uint2 gid [[thread_position_in_grid]]
) {
    if (gid.x >= p.width || gid.y >= p.height) return;
    uint idx = gid.y * p.width + gid.x;
    bool isDispIn = (p.displayInput & 1u) != 0u;
    bool isV4 = (p.displayInput & 2u) != 0u;
    bool printIsLinSrgb = (p.displayInput & 4u) != 0u;
    if (p.strength <= 1e-5f) {
        float3 lr = float3(rawLinIn[idx]);
        float3 neutral = isDispIn
            ? float3(srgbEncode(lr.r), srgbEncode(lr.g), srgbEncode(lr.b))
            : float3(rawlabNeutralDisplay(lr.r), rawlabNeutralDisplay(lr.g), rawlabNeutralDisplay(lr.b));
        displayOut[idx] = packed_float3(clamp(neutral, float3(0.0f), float3(1.0f)));
        return;
    }
    float3 c = densityTex.read(gid).rgb;

    if (isV4) {
        c = applyParametricLab(c, p.absVib, p.absDen, p.absSep);
    } else {
        if (p.hasVib != 0u) {
            c = mix(c, sampleLut3DTetrahedral(vibLut, c), p.absVib);
        }
        if (p.hasDen != 0u) {
            c = mix(c, sampleLut3DTetrahedral(denLut, c), p.absDen);
        }
        if (p.hasSep != 0u) {
            c = mix(c, sampleLut3DTetrahedral(sepLut, c), p.absSep);
        }
    }

    float3 filmDisplay;
    if (p.outputMode != 0u) {
        float3 autoGain = (p.useAutoWb != 0u) ? autoGainBuf[0].rgb : float3(1.0f);
        float3 linScan = evalNegScanLinear(c, p.scanRow0, p.scanRow1, p.scanRow2,
                                           p.invGammaHi_pad, p.invGammaSh_pad,
                                           p.blackFloor_pad, p.scanGain_pad, p.isMonochrome, autoGain);
        filmDisplay = float3(srgbEncode(linScan.r), srgbEncode(linScan.g), srgbEncode(linScan.b));
    } else if (p.hasPrint != 0u) {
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
    if (p.isMonochrome != 0u) {
        filmDisplay = float3(filmDisplay.g);
    }

    if (p.strength >= 0.9999f) {
        displayOut[idx] = packed_float3(clamp(filmDisplay, float3(0.0f), float3(1.0f)));
    } else {
        float3 lr = float3(rawLinIn[idx]);
        float3 neutral = isDispIn
            ? float3(srgbEncode(lr.r), srgbEncode(lr.g), srgbEncode(lr.b))
            : float3(rawlabNeutralDisplay(lr.r), rawlabNeutralDisplay(lr.g), rawlabNeutralDisplay(lr.b));
        float3 out = clamp(mix(neutral, filmDisplay, p.strength), float3(0.0f), float3(1.0f));
        displayOut[idx] = packed_float3(out);
    }
}
)METAL";

} // namespace rawlab::analog
