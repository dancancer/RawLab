#pragma once

namespace rawlab::analog {

inline constexpr const char* kGlesAnalogCommonPrefix = R"GLSL(#version 310 es
precision highp float;
precision highp int;
precision highp sampler2D;
precision highp sampler3D;

layout(local_size_x = 16, local_size_y = 16) in;

float analogSmoothstep(float e0, float e1, float x) {
    float t = clamp((x - e0) / max(e1 - e0, 1e-6), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

float luma709(vec3 c) {
    return max(0.0, 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b);
}

int wrapIndex(int idx, int limit, uint edgeMode, out float edgeScale) {
    edgeScale = 1.0;
    if (idx >= 0 && idx < limit) return idx;
    if (edgeMode == 2u) {
        edgeScale = 0.0;
        return clamp(idx, 0, limit - 1);
    }
    if (edgeMode == 1u) {
        return clamp(idx, 0, limit - 1);
    }
    if (limit <= 1) return 0;
    int period = 2 * (limit - 1);
    int m = idx % period;
    if (m < 0) m += period;
    return m < limit ? m : (period - m);
}

float srgbEncode(float x) {
    x = clamp(x, 0.0, 1.0);
    return x <= 0.0031308 ? (12.92 * x) : (1.055 * pow(x, 1.0 / 2.4) - 0.055);
}

float rawlabNeutralDisplay(float x) {
    if (x <= 0.0) return 0.0;
    const float g = 0.1845;
    float lin = 1.0 / (1.0 + ((1.0 - g) / g) * pow(g / x, 1.5));
    return srgbEncode(lin);
}

float linearToAcescct(float x) {
    x = max(0.0, x);
    if (x <= 0.0078125) {
        return 10.5402377416545 * x + 0.0729055341958355;
    }
    return clamp((log2(x) + 9.72) * (1.0 / 17.52), 0.0, 1.0);
}

vec3 linearSrgbToRec2020(vec3 c) {
    return vec3(
        max(0.0, 0.6274039 * c.r + 0.3292830 * c.g + 0.0433131 * c.b),
        max(0.0, 0.0690973 * c.r + 0.9195404 * c.g + 0.0113623 * c.b),
        max(0.0, 0.0163914 * c.r + 0.0880133 * c.g + 0.8955953 * c.b)
    );
}

vec3 rec2020ToLinearSrgb(vec3 c) {
    return vec3(
        max(0.0,  1.6604910 * c.r - 0.5876411 * c.g - 0.0728499 * c.b),
        max(0.0, -0.1245505 * c.r + 1.1328999 * c.g - 0.0083494 * c.b),
        max(0.0, -0.0181508 * c.r - 0.1005789 * c.g + 1.1187297 * c.b)
    );
}

vec3 linearSrgbToXyz(vec3 c) {
    return vec3(
        0.4124564 * c.r + 0.3575761 * c.g + 0.1804375 * c.b,
        0.2126729 * c.r + 0.7151522 * c.g + 0.0721750 * c.b,
        0.0193339 * c.r + 0.1191920 * c.g + 0.9503041 * c.b
    );
}

float acescctToCineonNormalized(float c) {
    float lin = (c <= 0.155251141552511)
        ? ((c - 0.0729055341958355) / 10.5402377416545)
        : exp2(c * 17.52 - 9.72);
    float logLin = log(max(lin, 1e-6)) * 0.4342944819032518;
    return clamp((logLin + 2.5) * (1.0 / 4.0), 0.0, 1.0);
}

vec3 applyParametricLab(vec3 c, float labVib, float labDen, float labSep) {
    if (abs(labVib) > 1e-4) {
        float avg = (c.r + c.g + c.b) * (1.0 / 3.0);
        float sat = clamp(max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b)), 0.0, 1.0);
        float gain = (labVib >= 0.0) ? (1.0 + labVib * (0.55 - 0.35 * sat)) : (1.0 + labVib * 0.65);
        c = clamp(vec3(avg) + (c - vec3(avg)) * gain, vec3(0.0), vec3(1.0));
    }
    if (abs(labDen) > 1e-4) {
        float gamma = exp2(0.35 * labDen);
        c.r = c.r <= 1e-6 ? 0.0 : pow(clamp(c.r, 0.0, 1.0), gamma);
        c.g = c.g <= 1e-6 ? 0.0 : pow(clamp(c.g, 0.0, 1.0), gamma);
        c.b = c.b <= 1e-6 ? 0.0 : pow(clamp(c.b, 0.0, 1.0), gamma);
    }
    if (abs(labSep) > 1e-4) {
        float avg = (c.r + c.g + c.b) * (1.0 / 3.0);
        float gain = 1.0 + 0.35 * labSep;
        c = clamp(vec3(avg) + (c - vec3(avg)) * gain, vec3(0.0), vec3(1.0));
    }
    return c;
}

vec3 sampleLut3DTetrahedral(sampler3D lut, vec3 rgb) {
    int n = textureSize(lut, 0).x;
    float nm1 = float(n - 1);
    float fr = clamp(rgb.r, 0.0, 1.0) * nm1;
    float fg = clamp(rgb.g, 0.0, 1.0) * nm1;
    float fb = clamp(rgb.b, 0.0, 1.0) * nm1;

    int r0 = min(int(fr), n - 1);
    int g0 = min(int(fg), n - 1);
    int b0 = min(int(fb), n - 1);
    int r1 = min(r0 + 1, n - 1);
    int g1 = min(g0 + 1, n - 1);
    int b1 = min(b0 + 1, n - 1);

    float dr = fr - float(r0);
    float dg = fg - float(g0);
    float db = fb - float(b0);

    vec3 c000 = texelFetch(lut, ivec3(r0, g0, b0), 0).rgb;
    vec3 c111 = texelFetch(lut, ivec3(r1, g1, b1), 0).rgb;
    vec3 ca = vec3(0.0);
    vec3 cb = vec3(0.0);
    float wa = 0.0, wb = 0.0, wc = 0.0, wd = 0.0;

    if (dr >= dg) {
        if (dg >= db) {
            ca = texelFetch(lut, ivec3(r1, g0, b0), 0).rgb;
            cb = texelFetch(lut, ivec3(r1, g1, b0), 0).rgb;
            wa = 1.0 - dr; wb = dr - dg; wc = dg - db; wd = db;
        } else if (dr >= db) {
            ca = texelFetch(lut, ivec3(r1, g0, b0), 0).rgb;
            cb = texelFetch(lut, ivec3(r1, g0, b1), 0).rgb;
            wa = 1.0 - dr; wb = dr - db; wc = db - dg; wd = dg;
        } else {
            ca = texelFetch(lut, ivec3(r0, g0, b1), 0).rgb;
            cb = texelFetch(lut, ivec3(r1, g0, b1), 0).rgb;
            wa = 1.0 - db; wb = db - dr; wc = dr - dg; wd = dg;
        }
    } else {
        if (db >= dg) {
            ca = texelFetch(lut, ivec3(r0, g0, b1), 0).rgb;
            cb = texelFetch(lut, ivec3(r0, g1, b1), 0).rgb;
            wa = 1.0 - db; wb = db - dg; wc = dg - dr; wd = dr;
        } else if (db >= dr) {
            ca = texelFetch(lut, ivec3(r0, g1, b0), 0).rgb;
            cb = texelFetch(lut, ivec3(r0, g1, b1), 0).rgb;
            wa = 1.0 - dg; wb = dg - db; wc = db - dr; wd = dr;
        } else {
            ca = texelFetch(lut, ivec3(r0, g1, b0), 0).rgb;
            cb = texelFetch(lut, ivec3(r1, g1, b0), 0).rgb;
            wa = 1.0 - dg; wb = dg - dr; wc = dr - db; wd = db;
        }
    }
    return c000 * wa + ca * wb + cb * wc + c111 * wd;
}

uvec3 pcg3d(uvec3 v) {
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

vec3 hashDyeGaussian3(int ix, int iy, uint seed) {
    const float kInv24 = 1.0 / 16777216.0;
    uint ux = uint(ix);
    uint uy = uint(iy);
    uvec3 u0 = pcg3d(uvec3(ux, uy, seed));
    uvec3 u1 = pcg3d(uvec3(ux, uy, seed ^ 0x9E3779B9u));
    uvec3 u2 = pcg3d(uvec3(ux, uy, seed ^ 0x85EBCA6Bu));
    vec3 fa = vec3(u0 >> 8u) * kInv24;
    vec3 fb = vec3(u1 >> 8u) * kInv24;
    vec3 fc = vec3(u2 >> 8u) * kInv24;
    return (fa + fb + fc - 1.5) * 2.0;
}

vec3 sampleDyeOctave(float px, float py, uint seed) {
    float fx = floor(px);
    float fy = floor(py);
    int ix = int(fx);
    int iy = int(fy);
    float tx = px - fx;
    float ty = py - fy;
    float ux = tx * tx * tx * (tx * (tx * 6.0 - 15.0) + 10.0);
    float uy = ty * ty * ty * (ty * (ty * 6.0 - 15.0) + 10.0);

    vec3 n00 = hashDyeGaussian3(ix, iy, seed);
    vec3 n10 = hashDyeGaussian3(ix + 1, iy, seed);
    vec3 n01 = hashDyeGaussian3(ix, iy + 1, seed);
    vec3 n11 = hashDyeGaussian3(ix + 1, iy + 1, seed);

    vec3 x0 = mix(n00, n10, ux);
    vec3 x1 = mix(n01, n11, ux);
    return mix(x0, x1, uy) * 1.41421356;
}

float exposureGrainGain(float ev, float density, bool isReversal, float exposureCoupling) {
    float boundaryGuard = analogSmoothstep(0.005, 0.06, density) *
                          (1.0 - analogSmoothstep(0.90, 0.995, density));
    float zone = 1.0;
    if (!isReversal) {
        float underT = analogSmoothstep(0.0, 2.8, -ev);
        float blackT = analogSmoothstep(-6.0, -3.6, ev);
        float overT  = analogSmoothstep(0.4, 4.0, ev);
        float underBoost = 1.0 + 0.78 * underT;
        float blackFloor = 0.18 + 0.82 * blackT;
        float overDecay  = 1.0 - 0.84 * overT;
        zone = underBoost * blackFloor * overDecay;
    } else {
        float underT = analogSmoothstep(0.0, 2.0, -ev);
        float blackT = analogSmoothstep(-5.2, -3.2, ev);
        float overT  = analogSmoothstep(0.2, 2.8, ev);
        float underBoost = 1.0 + 0.12 * underT;
        float blackFloor = 0.18 + 0.82 * blackT;
        float overDecay  = 1.0 - 0.96 * overT;
        zone = underBoost * blackFloor * overDecay;
    }
    float coupled = 1.0 + (zone - 1.0) * exposureCoupling;
    return max(0.0, coupled) * boundaryGuard;
}

float negScanTone(float u) {
    if (u <= 0.55) return max(0.0, u);
    float ex = u - 0.55;
    return min(1.0, 0.55 + ex / (1.0 + ex * 1.45));
}

vec3 evalNegScanLinear(
    vec3 c,
    vec4 row0,
    vec4 row1,
    vec4 row2,
    vec4 invGHi_pad,
    vec4 invGSh_pad,
    vec4 blkFloor_pad,
    vec4 scanGain_pad,
    uint isMono,
    vec3 autoGain
) {
    vec3 dc = vec3(c.r - row0.w, c.g - row1.w, c.b - row2.w);
    vec3 d = vec3(dot(row0.xyz, dc), dot(row1.xyz, dc), dot(row2.xyz, dc));
    vec3 w = vec3(
        analogSmoothstep(-0.06, 0.06, d.r),
        analogSmoothstep(-0.06, 0.06, d.g),
        analogSmoothstep(-0.06, 0.06, d.b)
    );
    vec3 g = mix(invGSh_pad.xyz, invGHi_pad.xyz, w);
    vec3 r0 = 0.18 * pow(vec3(10.0), clamp(d * g, vec3(-4.0), vec3(3.0)));
    vec3 e = max(vec3(0.0), r0 - blkFloor_pad.xyz) * scanGain_pad.xyz * autoGain;
    if (isMono != 0u) {
        float y = negScanTone(0.2126 * e.r + 0.7152 * e.g + 0.0722 * e.b);
        return vec3(y);
    }
    return vec3(negScanTone(e.r), negScanTone(e.g), negScanTone(e.b));
}
)GLSL";

inline constexpr const char* kGlesKernelScatter = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba16f, binding = 0) writeonly uniform highp image2D dstImg;
uniform uvec4 u0; // width, height, recoveryEnabled, uint(recoveryRing)
uniform vec4 f0;  // recoverySat, clipStart, boostStops, boostGain

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= u0.x || gid.y >= u0.y) return;
    ivec2 xy = ivec2(gid);
    vec3 c = texelFetch(srcTex, xy, 0).rgb;
    uint recoveryEnabled = u0.z;
    int recoveryRing = int(u0.w);
    float recoverySat = f0.x;
    float clipStart = f0.y;
    float boostStops = f0.z;
    float boostGain = f0.w;

    if (boostStops <= 1e-4 && recoveryEnabled == 0u) {
        imageStore(dstImg, xy, vec4(clamp(c, vec3(-65000.0), vec3(65000.0)), 1.0));
        return;
    }
    vec3 rgb = max(c, vec3(0.0));
    float peak = max(rgb.r, max(rgb.g, rgb.b));
    if (peak > clipStart * 0.84) {
        float clipMask = analogSmoothstep(clipStart * 0.84, clipStart, peak);
        if (recoveryEnabled != 0u && clipMask > 1e-3) {
            const int kDx[8] = int[8](-1, 0, 1, -1, 1, -1, 0, 1);
            const int kDy[8] = int[8](-1, -1, -1, 0, 0, 1, 1, 1);
            vec3 csum = vec3(0.0);
            float wsum = 0.0;
            int w = int(u0.x);
            int h = int(u0.y);
            for (int k = 0; k < 8; ++k) {
                int sx = clamp(xy.x + kDx[k] * recoveryRing, 0, w - 1);
                int sy = clamp(xy.y + kDy[k] * recoveryRing, 0, h - 1);
                vec3 n = max(texelFetch(srcTex, ivec2(sx, sy), 0).rgb, vec3(0.0));
                float np = max(n.r, max(n.g, n.b));
                float unclipped = 1.0 - analogSmoothstep(clipStart * 0.70, clipStart * 1.00, np);
                float nl = luma709(n);
                if (unclipped > 1e-3 && nl > 1e-4) {
                    float wt = unclipped * nl;
                    csum += (n / nl) * wt;
                    wsum += wt;
                }
            }
            if (wsum > 1e-4) {
                float l = luma709(rgb);
                vec3 rec = l * (1.0 + (csum / wsum - 1.0) * recoverySat);
                rgb = mix(rgb, max(rec, vec3(0.0)), clipMask);
            }
        }
        if (boostStops > 1e-4) {
            float mult = 1.0 + (boostGain - 1.0) * clipMask;
            rgb = min(rgb * mult, vec3(65000.0));
        }
        c = rgb;
    }
    imageStore(dstImg, xy, vec4(clamp(c, vec3(-65000.0), vec3(65000.0)), 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelDownsampleH = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba16f, binding = 0) writeonly uniform highp image2D dstImg;
uniform ivec4 dims; // srcWidth, srcHeight, dstWidth, dstHeight
uniform uint edgeMode;

void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (gid.x >= dims.z || gid.y >= dims.y) return;
    const float k5[5] = float[5](1.0 / 16.0, 4.0 / 16.0, 6.0 / 16.0, 4.0 / 16.0, 1.0 / 16.0);
    int cx = gid.x * 2;
    vec3 sum = vec3(0.0);
    for (int d = -2; d <= 2; ++d) {
        float es = 1.0;
        int sx = wrapIndex(cx + d, dims.x, edgeMode, es);
        sum += texelFetch(srcTex, ivec2(sx, gid.y), 0).rgb * (k5[d + 2] * es);
    }
    imageStore(dstImg, gid, vec4(sum, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelDownsampleV = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba16f, binding = 0) writeonly uniform highp image2D dstImg;
uniform ivec4 dims; // srcWidth, srcHeight, dstWidth, dstHeight
uniform uint edgeMode;

void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (gid.x >= dims.z || gid.y >= dims.w) return;
    const float k5[5] = float[5](1.0 / 16.0, 4.0 / 16.0, 6.0 / 16.0, 4.0 / 16.0, 1.0 / 16.0);
    int cy = gid.y * 2;
    vec3 sum = vec3(0.0);
    for (int d = -2; d <= 2; ++d) {
        float es = 1.0;
        int sy = wrapIndex(cy + d, dims.y, edgeMode, es);
        sum += texelFetch(srcTex, ivec2(gid.x, sy), 0).rgb * (k5[d + 2] * es);
    }
    imageStore(dstImg, gid, vec4(sum, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelBlurH = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba16f, binding = 0) writeonly uniform highp image2D dstImg;
uniform ivec4 dims; // width, height, radius, edgeMode
uniform float mirrorGain;
uniform float weights[65];

void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    int radius = dims.z;
    uint edgeMode = uint(dims.w);
    vec3 sum = texelFetch(srcTex, gid, 0).rgb * weights[0];
    for (int d = 1; d <= radius; ++d) {
        float w = weights[d];
        int rx1 = gid.x - d;
        float es1 = 1.0;
        int sx1 = wrapIndex(rx1, dims.x, edgeMode, es1);
        float m1 = (rx1 < 0 || rx1 >= dims.x) ? mirrorGain : 1.0;
        sum += texelFetch(srcTex, ivec2(sx1, gid.y), 0).rgb * (w * es1 * m1);

        int rx2 = gid.x + d;
        float es2 = 1.0;
        int sx2 = wrapIndex(rx2, dims.x, edgeMode, es2);
        float m2 = (rx2 < 0 || rx2 >= dims.x) ? mirrorGain : 1.0;
        sum += texelFetch(srcTex, ivec2(sx2, gid.y), 0).rgb * (w * es2 * m2);
    }
    imageStore(dstImg, gid, vec4(sum, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelBlurV = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba16f, binding = 0) writeonly uniform highp image2D dstImg;
uniform ivec4 dims; // width, height, radius, edgeMode
uniform float mirrorGain;
uniform float weights[65];

void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    int radius = dims.z;
    uint edgeMode = uint(dims.w);
    vec3 sum = texelFetch(srcTex, gid, 0).rgb * weights[0];
    for (int d = 1; d <= radius; ++d) {
        float w = weights[d];
        int ry1 = gid.y - d;
        float es1 = 1.0;
        int sy1 = wrapIndex(ry1, dims.y, edgeMode, es1);
        float m1 = (ry1 < 0 || ry1 >= dims.y) ? mirrorGain : 1.0;
        sum += texelFetch(srcTex, ivec2(gid.x, sy1), 0).rgb * (w * es1 * m1);

        int ry2 = gid.y + d;
        float es2 = 1.0;
        int sy2 = wrapIndex(ry2, dims.y, edgeMode, es2);
        float m2 = (ry2 < 0 || ry2 >= dims.y) ? mirrorGain : 1.0;
        sum += texelFetch(srcTex, ivec2(gid.x, sy2), 0).rgb * (w * es2 * m2);
    }
    imageStore(dstImg, gid, vec4(sum, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelBlur32FH = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D dstImg;
uniform ivec4 dims; // width, height, radius, edgeMode
uniform float mirrorGain;
uniform float weights[65];

void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    int radius = dims.z;
    uint edgeMode = uint(dims.w);
    vec3 sum = texelFetch(srcTex, gid, 0).rgb * weights[0];
    for (int d = 1; d <= radius; ++d) {
        float w = weights[d];
        int rx1 = gid.x - d;
        float es1 = 1.0;
        int sx1 = wrapIndex(rx1, dims.x, edgeMode, es1);
        float m1 = (rx1 < 0 || rx1 >= dims.x) ? mirrorGain : 1.0;
        sum += texelFetch(srcTex, ivec2(sx1, gid.y), 0).rgb * (w * es1 * m1);

        int rx2 = gid.x + d;
        float es2 = 1.0;
        int sx2 = wrapIndex(rx2, dims.x, edgeMode, es2);
        float m2 = (rx2 < 0 || rx2 >= dims.x) ? mirrorGain : 1.0;
        sum += texelFetch(srcTex, ivec2(sx2, gid.y), 0).rgb * (w * es2 * m2);
    }
    imageStore(dstImg, gid, vec4(sum, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelBlur32FV = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D dstImg;
uniform ivec4 dims; // width, height, radius, edgeMode
uniform float mirrorGain;
uniform float weights[65];

void main() {
    ivec2 gid = ivec2(gl_GlobalInvocationID.xy);
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    int radius = dims.z;
    uint edgeMode = uint(dims.w);
    vec3 sum = texelFetch(srcTex, gid, 0).rgb * weights[0];
    for (int d = 1; d <= radius; ++d) {
        float w = weights[d];
        int ry1 = gid.y - d;
        float es1 = 1.0;
        int sy1 = wrapIndex(ry1, dims.y, edgeMode, es1);
        float m1 = (ry1 < 0 || ry1 >= dims.y) ? mirrorGain : 1.0;
        sum += texelFetch(srcTex, ivec2(gid.x, sy1), 0).rgb * (w * es1 * m1);

        int ry2 = gid.y + d;
        float es2 = 1.0;
        int sy2 = wrapIndex(ry2, dims.y, edgeMode, es2);
        float m2 = (ry2 < 0 || ry2 >= dims.y) ? mirrorGain : 1.0;
        sum += texelFetch(srcTex, ivec2(gid.x, sy2), 0).rgb * (w * es2 * m2);
    }
    imageStore(dstImg, gid, vec4(sum, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelDiffComp = R"GLSL(
layout(binding = 0) uniform sampler2D sc0;
layout(binding = 1) uniform sampler2D sc1;
layout(binding = 2) uniform sampler2D sc2;
layout(binding = 3) uniform sampler2D sc3;
layout(binding = 4) uniform sampler2D directTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D dstImg;
uniform uvec4 dims; // width, height, scaleCount, sameSizeMask
uniform vec3 directW;
uniform vec3 w0;
uniform vec3 w1;
uniform vec3 w2;
uniform vec3 w3;

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    ivec2 xy = ivec2(gid);
    vec2 uv = (vec2(gid) + 0.5) / vec2(float(dims.x), float(dims.y));
    vec3 scatter = vec3(0.0);
    if (dims.z > 0u) {
        vec3 s = ((dims.w & 1u) != 0u) ? texelFetch(sc0, xy, 0).rgb : textureLod(sc0, uv, 0.0).rgb;
        scatter += s * w0;
    }
    if (dims.z > 1u) {
        vec3 s = ((dims.w & 2u) != 0u) ? texelFetch(sc1, xy, 0).rgb : textureLod(sc1, uv, 0.0).rgb;
        scatter += s * w1;
    }
    if (dims.z > 2u) {
        vec3 s = ((dims.w & 4u) != 0u) ? texelFetch(sc2, xy, 0).rgb : textureLod(sc2, uv, 0.0).rgb;
        scatter += s * w2;
    }
    if (dims.z > 3u) {
        vec3 s = ((dims.w & 8u) != 0u) ? texelFetch(sc3, xy, 0).rgb : textureLod(sc3, uv, 0.0).rgb;
        scatter += s * w3;
    }
    vec3 direct = texelFetch(directTex, xy, 0).rgb;
    imageStore(dstImg, xy, vec4(direct * directW + scatter, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelCopy32F = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D dstImg;
uniform uvec2 dims;

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    ivec2 xy = ivec2(gid);
    imageStore(dstImg, xy, texelFetch(srcTex, xy, 0));
}
)GLSL";

inline constexpr const char* kGlesKernelFilmPrep = R"GLSL(
layout(binding = 0) uniform sampler2D linInTex;
layout(binding = 1) uniform sampler2D uvTableTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D outExposure;
uniform uvec4 u0; // width, height, hasUvTable, uvGridN
uniform vec4 f0;  // userExpScale, rawWbGainR, rawWbGainG, rawWbGainB

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= u0.x || gid.y >= u0.y) return;
    ivec2 xy = ivec2(gid);
    vec3 lin = max(texelFetch(linInTex, xy, 0).rgb * f0.x, vec3(0.0));
    vec3 H;
    if (u0.z != 0u && u0.w >= 8u) {
        vec3 xyz = linearSrgbToXyz(lin);
        float y = max(0.0, xyz.y);
        float denom = xyz.x + 15.0 * xyz.y + 3.0 * xyz.z;
        float u = (denom > 1e-8) ? (4.0 * xyz.x / denom) : 0.19783001;
        float v = (denom > 1e-8) ? (9.0 * xyz.y / denom) : 0.46831999;
        int n = int(u0.w);
        float scale = float(n - 1) / 0.65;
        float fx = clamp(u * scale, 0.0, float(n - 1));
        float fy = clamp(v * scale, 0.0, float(n - 1));
        int x0 = min(int(fx), n - 1);
        int y0 = min(int(fy), n - 1);
        int x1 = min(x0 + 1, n - 1);
        int y1 = min(y0 + 1, n - 1);
        float tx = fx - float(x0);
        float ty = fy - float(y0);
        vec3 c00 = texelFetch(uvTableTex, ivec2(x0, y0), 0).rgb;
        vec3 c10 = texelFetch(uvTableTex, ivec2(x1, y0), 0).rgb;
        vec3 c01 = texelFetch(uvTableTex, ivec2(x0, y1), 0).rgb;
        vec3 c11 = texelFetch(uvTableTex, ivec2(x1, y1), 0).rgb;
        vec3 uvSample = mix(mix(c00, c10, tx), mix(c01, c11, tx), ty);
        float du = u - 0.19783001;
        float dv = v - 0.46831999;
        float neutralBlend = exp(-(du * du + dv * dv) * (1.0 / (0.0025 * 0.0025)));
        uvSample = mix(uvSample, vec3(1.0), neutralBlend);
        H = max(y * uvSample * f0.yzw, vec3(0.0));
    } else {
        H = linearSrgbToRec2020(lin);
    }
    imageStore(outExposure, xy, vec4(H, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelMtfBlurH = R"GLSL(
layout(binding = 0) uniform sampler2D srcTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D dstImg;
uniform uvec4 u0; // width, height, radius, 0
uniform vec4 weights[17];

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= u0.x || gid.y >= u0.y) return;
    int w = int(u0.x);
    int rad = int(u0.z);
    int x = int(gid.x);
    int y = int(gid.y);
    vec3 sum = texelFetch(srcTex, ivec2(x, y), 0).rgb * weights[0].rgb;
    for (int d = 1; d <= rad; ++d) {
        vec3 wk = weights[d].rgb;
        int sx1 = clamp(x - d, 0, w - 1);
        int sx2 = clamp(x + d, 0, w - 1);
        sum += (texelFetch(srcTex, ivec2(sx1, y), 0).rgb + texelFetch(srcTex, ivec2(sx2, y), 0).rgb) * wk;
    }
    imageStore(dstImg, ivec2(x, y), vec4(sum, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelMtfBlurV = R"GLSL(
layout(binding = 0) uniform sampler2D srcBlurH;
layout(binding = 1) uniform sampler2D origTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D dstImg;
uniform uvec4 u0; // width, height, radius, 0
uniform float mtfStrength;
uniform vec4 weights[17];

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= u0.x || gid.y >= u0.y) return;
    int h = int(u0.y);
    int rad = int(u0.z);
    int x = int(gid.x);
    int y = int(gid.y);
    vec3 sum = texelFetch(srcBlurH, ivec2(x, y), 0).rgb * weights[0].rgb;
    for (int d = 1; d <= rad; ++d) {
        vec3 wk = weights[d].rgb;
        int sy1 = clamp(y - d, 0, h - 1);
        int sy2 = clamp(y + d, 0, h - 1);
        sum += (texelFetch(srcBlurH, ivec2(x, sy1), 0).rgb + texelFetch(srcBlurH, ivec2(x, sy2), 0).rgb) * wk;
    }
    vec3 orig = texelFetch(origTex, ivec2(x, y), 0).rgb;
    vec3 outRgb = max(orig + (sum - orig) * mtfStrength, vec3(0.0));
    imageStore(dstImg, ivec2(x, y), vec4(outRgb, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelFilmPierceCanvas = R"GLSL(
layout(binding = 0) uniform sampler2D expTex;
layout(rgba16f, binding = 0) writeonly uniform highp image2D canvasImg;
uniform uvec4 u0; // srcWidth, srcHeight, dstWidth, dstHeight
uniform uint canvasDiv;
uniform vec4 f0;  // halThreshold, halKnee, 0, 0

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= u0.z || gid.y >= u0.w) return;
    uint x0 = gid.x * canvasDiv;
    uint y0 = gid.y * canvasDiv;
    uint x1 = min(u0.x, x0 + canvasDiv);
    uint y1 = min(u0.y, y0 + canvasDiv);
    float sum = 0.0;
    float cnt = 0.0;
    for (uint y = y0; y < y1; ++y) {
        for (uint x = x0; x < x1; ++x) {
            vec3 c = max(texelFetch(expTex, ivec2(int(x), int(y)), 0).rgb, vec3(0.0));
            float lum = 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b;
            float maxCh = max(c.r, max(c.g, c.b));
            float sig = max(lum, maxCh * 0.64);
            float soft = clamp(sig - f0.x + f0.y, 0.0, 2.0 * f0.y);
            float ex = min(65000.0, (soft * soft) / (4.0 * f0.y + 1e-5) + max(0.0, sig - f0.x - f0.y));
            sum += ex;
            cnt += 1.0;
        }
    }
    float avg = sum / max(cnt, 1.0);
    imageStore(canvasImg, ivec2(gid), vec4(avg, avg, avg, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelHalationComp = R"GLSL(
layout(binding = 0) uniform sampler2D linInTex;
layout(binding = 1) uniform sampler2D r0;
layout(binding = 2) uniform sampler2D r1;
layout(binding = 3) uniform sampler2D r2;
layout(binding = 4) uniform sampler2D g0;
layout(binding = 5) uniform sampler2D g1;
layout(binding = 6) uniform sampler2D g2;
layout(rgba32f, binding = 0) writeonly uniform highp image2D linOutImg;
uniform uvec2 dims;
uniform vec4 redW;   // wR0, wR1, wR2, amount
uniform vec4 greenW; // wG0, wG1, wG2, blueLeak
uniform vec4 uvR[3];
uniform vec4 uvG[3];

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    ivec2 xy = ivec2(gid);
    vec2 fxy = vec2(gid) + 0.5;
    float hR = textureLod(r0, fxy * uvR[0].xy + uvR[0].zw, 0.0).r * redW.x +
               textureLod(r1, fxy * uvR[1].xy + uvR[1].zw, 0.0).r * redW.y +
               textureLod(r2, fxy * uvR[2].xy + uvR[2].zw, 0.0).r * redW.z;
    float hG = textureLod(g0, fxy * uvG[0].xy + uvG[0].zw, 0.0).r * greenW.x +
               textureLod(g1, fxy * uvG[1].xy + uvG[1].zw, 0.0).r * greenW.y +
               textureLod(g2, fxy * uvG[2].xy + uvG[2].zw, 0.0).r * greenW.z;
    vec3 c = max(texelFetch(linInTex, xy, 0).rgb, vec3(0.0));
    if (hR > 1e-6 || hG > 1e-6) {
        float amount = redW.w;
        float mask = 1.0 / (1.0 + 0.88 * max(c.r, c.g));
        c.r += amount * mask * hR;
        c.g += amount * mask * hG;
        c.b += amount * mask * (hG * greenW.w);
    }
    imageStore(linOutImg, xy, vec4(c, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelStockGrain = R"GLSL(
layout(binding = 0) uniform sampler2D linTex;
layout(binding = 1) uniform sampler3D stockLut;
layout(binding = 2) uniform sampler3D cctToCineonLut;
layout(rgba32f, binding = 0) writeonly uniform highp image2D densityImg;
uniform uvec4 u0; // width, height, useC2C, runGrain
uniform uvec4 u1; // isReversal, isMono, grainSeed, clumpSeed
uniform uint hasExtGrainCurves;
uniform vec4 f0;  // stockExpScale, normScaleX, normScaleY, grainsPerShort
uniform vec4 f1;  // fineNyquist, clumpNyquist, subPixelClumpBoost, ampBase
uniform vec4 f2;  // baseClump, baseChroma, exposureCoupling, 0
uniform vec4 f3;  // chMulR, chMulG, chMulB, 0
uniform vec4 f4;  // roiOriginX, roiStepX, roiDenomX, 0
uniform vec4 f5;  // roiOriginY, roiStepY, roiDenomY, 0
uniform float grainCurves[48];

float sampleGrainCurve16(int baseIdx, float d) {
    float k = clamp(d, 0.0, 1.0) * 15.0;
    int k0 = min(int(k), 14);
    float t = k - float(k0);
    float v0 = grainCurves[baseIdx + k0];
    float v1 = grainCurves[baseIdx + k0 + 1];
    return v0 + (v1 - v0) * t;
}

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= u0.x || gid.y >= u0.y) return;
    ivec2 xy = ivec2(gid);
    vec3 lin = max(texelFetch(linTex, xy, 0).rgb, vec3(0.0));
    vec3 r2020 = lin * f0.x;
    vec3 cct = vec3(
        linearToAcescct(r2020.r),
        linearToAcescct(r2020.g),
        linearToAcescct(r2020.b)
    );
    vec3 d = sampleLut3DTetrahedral(stockLut, cct);
    if ((u0.z & 1u) != 0u) {
        if ((u0.z & 2u) != 0u) {
            d = vec3(acescctToCineonNormalized(d.r), acescctToCineonNormalized(d.g), acescctToCineonNormalized(d.b));
        } else {
            d = sampleLut3DTetrahedral(cctToCineonLut, d);
        }
    }
    if (u0.w != 0u) {
        float luma = 0.2126 * lin.r + 0.7152 * lin.g + 0.0722 * lin.b;
        float lumaEv = log2(max(luma, 1e-6) * (1.0 / 0.18));
        vec3 ev = 0.70 * lumaEv + 0.30 * vec3(
            log2(max(lin.r, 1e-6) * (1.0 / 0.18)),
            log2(max(lin.g, 1e-6) * (1.0 / 0.18)),
            log2(max(lin.b, 1e-6) * (1.0 / 0.18))
        );
        ev = clamp(ev, vec3(-7.0), vec3(5.0));
        float evLuma = 0.2126 * ev.r + 0.7152 * ev.g + 0.0722 * ev.b;

        // Full-frame position, so a viewport render places the same grain as the whole frame.
        float u = (f4.x + (float(gid.x) + 0.5) * f4.y) / f4.z;
        float v = (f5.x + (float(gid.y) + 0.5) * f5.y) / f5.z;
        float fx = u * f0.y * f0.w;
        float fy = v * f0.z * f0.w;

        vec3 fine = sampleDyeOctave(fx, fy, u1.z);
        float cx = (fx * 0.7986355 - fy * 0.6018150) * (1.0 / 1.75);
        float cy = (fx * 0.6018150 + fy * 0.7986355) * (1.0 / 1.75);
        vec3 clump = sampleDyeOctave(cx, cy, u1.w);

        bool isRev = (u1.x != 0u);
        bool isMono = (u1.y != 0u);
        float underShadowT = (!isRev) ? analogSmoothstep(0.5, 3.0, -evLuma) * f2.z : 0.0;
        float clumpW = clamp(f2.x + 0.12 * underShadowT, 0.10, 0.42);
        float fineW = 1.0 - clumpW;
        float localChroma = isMono ? 0.0 : min(1.0, f2.y + 0.10 * underShadowT);

        float cEff = (clumpW + f1.z) * f1.y;
        float fEff = fineW * f1.x;
        vec3 t = fine * fEff + clump * cEff;
        float sharedVal = 0.299 * t.r + 0.587 * t.g + 0.114 * t.b;
        vec3 gr = isMono
            ? vec3(sharedVal)
            : (vec3(sharedVal) + (t - vec3(sharedVal)) * localChroma) * f3.rgb;

        float gainR = 0.0, gainG = 0.0, gainB = 0.0;
        if (isMono) {
            float gMono = exposureGrainGain(evLuma, d.g, isRev, f2.z);
            if (hasExtGrainCurves != 0u) {
                gMono *= (1.0 + (sampleGrainCurve16(16, d.g) - 1.0) * 0.65);
            }
            gainR = gainG = gainB = gMono;
        } else {
            gainR = exposureGrainGain(ev.r, d.r, isRev, f2.z);
            gainG = exposureGrainGain(ev.g, d.g, isRev, f2.z);
            gainB = exposureGrainGain(ev.b, d.b, isRev, f2.z);
            if (hasExtGrainCurves != 0u) {
                gainR *= (1.0 + (sampleGrainCurve16(0, d.r) - 1.0) * 0.65);
                gainG *= (1.0 + (sampleGrainCurve16(16, d.g) - 1.0) * 0.65);
                gainB *= (1.0 + (sampleGrainCurve16(32, d.b) - 1.0) * 0.65);
            }
        }

        d = clamp(d + gr * f1.w * vec3(gainR, gainG, gainB), vec3(0.0), vec3(1.0));
    }
    imageStore(densityImg, xy, vec4(d, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelDirStep = R"GLSL(
layout(binding = 0) uniform sampler2D origTex;
layout(binding = 1) uniform sampler2D curTex;
layout(binding = 2) uniform sampler2D blurHalfTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D outImg;
uniform uvec2 dims;
uniform vec4 f0; // dirStrength, w0, wCross, blendOrig

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    ivec2 xy = ivec2(gid);
    float hw = float((dims.x + 1u) / 2u);
    float hh = float((dims.y + 1u) / 2u);
    vec2 uv = vec2((float(gid.x) * 0.5 + 0.5) / hw, (float(gid.y) * 0.5 + 0.5) / hh);
    vec3 b = textureLod(blurHalfTex, uv, 0.0).rgb;
    vec3 cur = texelFetch(curTex, xy, 0).rgb;
    vec3 orig = texelFetch(origTex, xy, 0).rgb;
    vec3 diff = cur - b;
    vec3 delta = f0.y * diff - f0.z * 0.5 * vec3(diff.g + diff.b, diff.r + diff.b, diff.r + diff.g);
    vec3 base = mix(cur, orig, f0.w);
    vec3 res = clamp(base + f0.x * (1.0 - f0.w) * delta, vec3(0.0), vec3(1.0));
    imageStore(outImg, xy, vec4(res, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelAcutanceSub = R"GLSL(
layout(binding = 0) uniform sampler2D aTex;
layout(binding = 1) uniform sampler2D bTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D outImg;
uniform uvec2 dims;

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    ivec2 xy = ivec2(gid);
    vec3 hi = texelFetch(aTex, xy, 0).rgb - texelFetch(bTex, xy, 0).rgb;
    imageStore(outImg, xy, vec4(hi, 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelAcutanceApply = R"GLSL(
layout(binding = 0) uniform sampler2D baseTex;
layout(binding = 1) uniform sampler2D hiTex;
layout(binding = 2) uniform sampler2D hiBlurTex;
layout(rgba32f, binding = 0) writeonly uniform highp image2D outImg;
uniform uvec2 dims;
uniform vec2 cfg; // amount, ringing

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= dims.x || gid.y >= dims.y) return;
    ivec2 xy = ivec2(gid);
    vec3 base = texelFetch(baseTex, xy, 0).rgb;
    vec3 hi = texelFetch(hiTex, xy, 0).rgb;
    if (cfg.y > 1e-4) {
        float hw = float((dims.x + 1u) / 2u);
        float hh = float((dims.y + 1u) / 2u);
        vec2 uv = vec2((float(gid.x) * 0.5 + 0.5) / hw, (float(gid.y) * 0.5 + 0.5) / hh);
        vec3 hb = textureLod(hiBlurTex, uv, 0.0).rgb;
        hi += cfg.y * (hi - hb);
    }
    imageStore(outImg, xy, vec4(clamp(base + hi * cfg.x, vec3(0.0), vec3(1.0)), 1.0));
}
)GLSL";

inline constexpr const char* kGlesKernelScanAutoWb = R"GLSL(
layout(binding = 0) uniform sampler2D densityTex;
layout(std430, binding = 0) writeonly buffer AutoGainOutBuf {
    vec4 outAutoGain[];
};
uniform uvec4 u0; // width, height, isV4, isMono
uniform vec4 scanRow0;
uniform vec4 scanRow1;
uniform vec4 scanRow2;
uniform vec4 invGammaHi_pad;
uniform vec4 invGammaSh_pad;
uniform vec4 blackFloor_pad;
uniform vec4 scanGain_pad;
uniform vec4 labParams;

shared vec4 sNear[64];
shared vec4 sHi[64];
shared vec2 sStats[64]; // (vegCnt, brightCnt)

void main() {
    uvec2 lid = gl_LocalInvocationID.xy;
    if (lid.x < 8u && lid.y < 8u) {
        uint tid1d = lid.y * 8u + lid.x;
        vec3 nrSum = vec3(0.0);
        float nrCnt = 0.0;
        vec3 hiSum = vec3(0.0);
        float hiCnt = 0.0;
        float vegCnt = 0.0;
        float brightCnt = 0.0;
        uint w = u0.x;
        uint h = u0.y;
        for (uint sy = 0u; sy < 2u; ++sy) {
            uint gy = lid.y * 2u + sy;
            uint py = min(h - 1u, (gy * 2u + 1u) * h / 32u);
            for (uint sx = 0u; sx < 2u; ++sx) {
                uint gx = lid.x * 2u + sx;
                uint px = min(w - 1u, (gx * 2u + 1u) * w / 32u);
                vec3 c = texelFetch(densityTex, ivec2(int(px), int(py)), 0).rgb;
                if (u0.z != 0u) {
                    c = applyParametricLab(c, labParams.x, labParams.y, labParams.z);
                }
                vec3 s = evalNegScanLinear(c, scanRow0, scanRow1, scanRow2,
                                           invGammaHi_pad, invGammaSh_pad,
                                           blackFloor_pad, scanGain_pad, u0.w, vec3(1.0));
                float mn = min(s.r, min(s.g, s.b));
                float mx = max(s.r, max(s.g, s.b));
                float y = 0.2126 * s.r + 0.7152 * s.g + 0.0722 * s.b;
                float ratio = mx / max(mn, 1e-4);
                if (y >= 0.08) {
                    brightCnt += 1.0;
                }
                bool isDeepGreen = (s.g > s.r * 1.14) && (s.g > s.b * 1.12) && (y >= 0.03);
                bool isSunlitGrass = (s.g >= s.r * 0.95) && (s.g > s.b * 1.24) &&
                                     (s.r > s.b * 1.14) && (y >= 0.04);
                if (isDeepGreen || isSunlitGrass) {
                    vegCnt += 1.0;
                    continue;
                }
                if (y >= 0.08 && y <= 0.85 && ratio < 1.20) {
                    nrSum += s;
                    nrCnt += 1.0;
                }
                if (y >= 0.45 && y <= 0.95 && ratio < 1.22) {
                    hiSum += s;
                    hiCnt += 1.0;
                }
            }
        }
        sNear[tid1d] = vec4(nrSum, nrCnt);
        sHi[tid1d] = vec4(hiSum, hiCnt);
        sStats[tid1d] = vec2(vegCnt, brightCnt);
    }
    barrier();
    if (lid.x == 0u && lid.y == 0u) {
        vec4 totNear = vec4(0.0);
        vec4 totHi = vec4(0.0);
        vec2 totStats = vec2(0.0);
        for (uint i = 0u; i < 64u; ++i) {
            totNear += sNear[i];
            totHi += sHi[i];
            totStats += sStats[i];
        }
        float vegFrac = totStats.x / 256.0;
        float brightFrac = totStats.y / 256.0;
        vec3 best = vec3(1.0);
        if (brightFrac >= 0.15 && u0.w == 0u) {
            float bestCast = 1e9;
            if (totNear.w >= 10.0) {
                vec3 m = max(totNear.rgb / totNear.w, vec3(1e-4));
                if (!(vegFrac > 0.10 && m.g > min(m.r, m.b) * 1.03 && m.g >= m.r * 0.99)) {
                    float yl = 0.2126 * m.r + 0.7152 * m.g + 0.0722 * m.b;
                    vec3 gN = clamp(vec3(yl) / m, vec3(0.92), vec3(1.09));
                    if (!(vegFrac > 0.10 && gN.g < max(gN.r, gN.b) * 0.98)) {
                        float cN = abs(log(max(gN.r / max(gN.g, 1e-4), 1e-4))) +
                                   abs(log(max(gN.b / max(gN.g, 1e-4), 1e-4)));
                        best = gN;
                        bestCast = cN;
                    }
                }
            }
            if (totHi.w >= 10.0) {
                vec3 m = max(totHi.rgb / totHi.w, vec3(1e-4));
                if (!(vegFrac > 0.10 && m.g > min(m.r, m.b) * 1.03 && m.g >= m.r * 0.99)) {
                    float yl = 0.2126 * m.r + 0.7152 * m.g + 0.0722 * m.b;
                    vec3 gH = clamp(vec3(yl) / m, vec3(0.92), vec3(1.09));
                    if (!(vegFrac > 0.10 && gH.g < max(gH.r, gH.b) * 0.98)) {
                        float cH = abs(log(max(gH.r / max(gH.g, 1e-4), 1e-4))) +
                                   abs(log(max(gH.b / max(gH.g, 1e-4), 1e-4)));
                        if (cH < bestCast) best = gH;
                    }
                }
            }
            if (brightFrac < 0.30) {
                float wLuma = (brightFrac - 0.15) / 0.15;
                best = mix(vec3(1.0), best, wLuma);
            }
        }
        outAutoGain[0] = vec4(best, 1.0);
    }
}
)GLSL";

inline constexpr const char* kGlesKernelFilmFinish = R"GLSL(
layout(binding = 0) uniform sampler2D rawLinTex;
layout(binding = 1) uniform sampler2D densityTex;
layout(binding = 2) uniform sampler3D vibLut;
layout(binding = 3) uniform sampler3D denLut;
layout(binding = 4) uniform sampler3D sepLut;
layout(binding = 5) uniform sampler3D printLut;
layout(binding = 6) uniform sampler3D rec709Lut;
layout(std430, binding = 0) readonly buffer AutoGainInBuf {
    vec4 inAutoGain[];
};
layout(rgba32f, binding = 0) writeonly uniform highp image2D displayOutImg;
uniform uvec4 u0; // width, height, hasVib, hasDen
uniform uvec4 u1; // hasSep, hasPrint, displayInput, outputMode
uniform uvec4 u2; // useAutoWb, isMonochrome, 0, 0
uniform vec4 f0;  // absVib, absDen, absSep, strength
uniform vec4 scanRow0;
uniform vec4 scanRow1;
uniform vec4 scanRow2;
uniform vec4 invGammaHi_pad;
uniform vec4 invGammaSh_pad;
uniform vec4 blackFloor_pad;
uniform vec4 scanGain_pad;

void main() {
    uvec2 gid = gl_GlobalInvocationID.xy;
    if (gid.x >= u0.x || gid.y >= u0.y) return;
    ivec2 xy = ivec2(gid);
    bool isDispIn = (u1.z & 1u) != 0u;
    bool isV4 = (u1.z & 2u) != 0u;
    bool printIsLinSrgb = (u1.z & 4u) != 0u;
    if (f0.w <= 1e-5) {
        vec3 lr = texelFetch(rawLinTex, xy, 0).rgb;
        vec3 neutral = isDispIn
            ? vec3(srgbEncode(lr.r), srgbEncode(lr.g), srgbEncode(lr.b))
            : vec3(rawlabNeutralDisplay(lr.r), rawlabNeutralDisplay(lr.g), rawlabNeutralDisplay(lr.b));
        imageStore(displayOutImg, xy, vec4(clamp(neutral, vec3(0.0), vec3(1.0)), 1.0));
        return;
    }
    vec3 c = texelFetch(densityTex, xy, 0).rgb;
    if (isV4) {
        c = applyParametricLab(c, f0.x, f0.y, f0.z);
    } else {
        if (u0.z != 0u) c = mix(c, sampleLut3DTetrahedral(vibLut, c), f0.x);
        if (u0.w != 0u) c = mix(c, sampleLut3DTetrahedral(denLut, c), f0.y);
        if (u1.x != 0u) c = mix(c, sampleLut3DTetrahedral(sepLut, c), f0.z);
    }

    vec3 filmDisplay;
    if (u1.w != 0u) {
        vec3 autoGain = (u2.x != 0u) ? inAutoGain[0].rgb : vec3(1.0);
        vec3 linScan = evalNegScanLinear(c, scanRow0, scanRow1, scanRow2,
                                         invGammaHi_pad, invGammaSh_pad,
                                         blackFloor_pad, scanGain_pad, u2.y, autoGain);
        filmDisplay = vec3(srgbEncode(linScan.r), srgbEncode(linScan.g), srgbEncode(linScan.b));
    } else if (u1.y != 0u) {
        vec3 printOut = sampleLut3DTetrahedral(printLut, c);
        if (isV4) {
            vec3 linSrgb = printIsLinSrgb ? printOut : rec2020ToLinearSrgb(printOut);
            filmDisplay = vec3(srgbEncode(linSrgb.r), srgbEncode(linSrgb.g), srgbEncode(linSrgb.b));
        } else {
            filmDisplay = sampleLut3DTetrahedral(rec709Lut, printOut);
        }
    } else {
        filmDisplay = vec3(srgbEncode(c.r), srgbEncode(c.g), srgbEncode(c.b));
    }
    if (u2.y != 0u) {
        filmDisplay = vec3(filmDisplay.g);
    }

    if (f0.w >= 0.9999) {
        imageStore(displayOutImg, xy, vec4(clamp(filmDisplay, vec3(0.0), vec3(1.0)), 1.0));
    } else {
        vec3 lr = texelFetch(rawLinTex, xy, 0).rgb;
        vec3 neutral = isDispIn
            ? vec3(srgbEncode(lr.r), srgbEncode(lr.g), srgbEncode(lr.b))
            : vec3(rawlabNeutralDisplay(lr.r), rawlabNeutralDisplay(lr.g), rawlabNeutralDisplay(lr.b));
        vec3 outRgb = clamp(mix(neutral, filmDisplay, f0.w), vec3(0.0), vec3(1.0));
        imageStore(displayOutImg, xy, vec4(outRgb, 1.0));
    }
}
)GLSL";

} // namespace rawlab::analog
