#pragma once

#include <string>

namespace sony2fuji {

enum class GlesEawKernel : int {
    NormalizeOpponent = 0,
    FilterScale = 1,
    EnergyReduce1 = 2,
    EnergyReduce2 = 3,
    ExtractPatch = 4,
    InvOpponentAndDiff = 5,
    GaussianBlurH = 6,
    GaussianBlurV = 7,
    RestoreCenter = 8,
    Count = 9
};

inline std::string glesEawShaderSource(GlesEawKernel kernel) {
    static const char* kCommon = R"glsl(#version 310 es
precision highp float;
precision highp int;

layout(local_size_x = 128) in;

layout(std140, binding = 0) uniform EawParams {
    uvec4 u0; // srcWidth, inWidth, inHeight, outWidth
    uvec4 u1; // outHeight, regionX, regionY, flags
    ivec4 i0; // offsetX, offsetY, restoredOffsetX, restoredOffsetY
    uvec4 u2; // step, restoredWidth, restoredHeight, count
    uvec4 u3; // outStrideWidth, outBaseX, outBaseY, extra
    vec4 normA;
    vec4 normB;
    vec4 normR;
    vec4 sqrtB;
    vec4 invVar;
    vec4 thresholds;
    vec4 opp;
};

layout(std430, binding = 0) readonly buffer BufIn0 { float bufIn0[]; };
layout(std430, binding = 1) readonly buffer BufIn1 { float bufIn1[]; };
layout(std430, binding = 2) buffer BufOut0 { float bufOut0[]; };
layout(std430, binding = 3) buffer BufOut1 { float bufOut1[]; };

const float kEawTaps[5] = float[5](1.0, 4.0, 6.0, 4.0, 1.0);
const float kEawGauss25[25] = float[25](
    4.46113445e-05, 0.000160094773, 0.000514107582, 0.00147732475, 0.00379877002,
    0.00874087773,  0.0179974996,   0.0331599899,   0.0546715781,  0.0806592032,
    0.106485695,    0.125797987,    0.132984534,    0.125797987,   0.106485695,
    0.0806592032,   0.0546715781,   0.0331599899,   0.0179974996,  0.00874087773,
    0.00379877002,  0.00147732475,  0.000514107582, 0.000160094773, 4.46113445e-05
);

int eawReflect101(int index, int length) {
    if (length <= 1) return 0;
    int period = 2 * (length - 1);
    index = index % period;
    if (index < 0) index += period;
    return index < length ? index : period - index;
}

vec3 eawNormalize(vec3 v, vec3 a, vec3 b, vec3 r) {
    vec3 res;
    res.x = v.x >= 0.0 ? (2.0 * v.x) / (sqrt(a.x * v.x + b.x) + r.x) : v.x / r.x;
    res.y = v.y >= 0.0 ? (2.0 * v.y) / (sqrt(a.y * v.y + b.y) + r.y) : v.y / r.y;
    res.z = v.z >= 0.0 ? (2.0 * v.z) / (sqrt(a.z * v.z + b.z) + r.z) : v.z / r.z;
    return res;
}

vec2 eawTwoProd(float a, float b) {
    float p = a * b;
    if (abs(a) >= 1e15 || abs(b) >= 1e15) return vec2(p, 0.0);
    float cA = 4097.0 * a;
    float aHi = cA - (cA - a);
    float aLo = a - aHi;
    float cB = 4097.0 * b;
    float bHi = cB - (cB - b);
    float bLo = b - bHi;
    float err = ((aHi * bHi - p) + aHi * bLo + aLo * bHi) + aLo * bLo;
    return vec2(p, err);
}

vec2 eawTwoSum(float a, float b) {
    float s = a + b;
    float v = s - a;
    float e = (a - (s - v)) + (b - v);
    return vec2(s, e);
}

vec2 eawDfAdd(vec2 x, vec2 y) {
    vec2 s = eawTwoSum(x.x, y.x);
    s.y += x.y + y.y;
    return eawTwoSum(s.x, s.y);
}
)glsl";

    switch (kernel) {
    case GlesEawKernel::NormalizeOpponent:
        return std::string(kCommon) + R"glsl(
void main() {
    uint i = u3.w + gl_GlobalInvocationID.x;
    uint outW = u0.w;
    uint outH = u1.x;
    if (i >= outW * outH) return;
    uint x = i % outW;
    uint y = i / outW;
    uint srcIdx = ((u1.z + y) * u0.x + (u1.y + x)) * 3u;
    vec3 v = vec3(bufIn0[srcIdx], bufIn0[srcIdx + 1u], bufIn0[srcIdx + 2u]);
    vec3 n = eawNormalize(v, normA.xyz, normB.xyz, normR.xyz);
    float oa = opp.x;
    float ob = opp.y;
    float oc = opp.z;
    vec3 o = vec3(
        oa * n.x + oa * n.y + oa * n.z,
        ob * n.x - ob * n.z,
        oc * n.x - 2.0 * oc * n.y + oc * n.z);
    uint dstIdx = i * 3u;
    bufOut0[dstIdx] = o.x;
    bufOut0[dstIdx + 1u] = o.y;
    bufOut0[dstIdx + 2u] = o.z;
}
)glsl";
    case GlesEawKernel::FilterScale:
        return std::string(kCommon) + R"glsl(
void main() {
    uint i = u3.w + gl_GlobalInvocationID.x;
    uint outW = u0.w;
    uint outH = u1.x;
    if (i >= outW * outH) return;
    int inW = int(u0.y);
    int inH = int(u0.z);
    int x = int(i % outW);
    int y = int(i / outW);
    int sx = x + i0.x;
    int sy = y + i0.y;
    int stepVal = int(u2.x);
    uint cIdx = uint(sy * inW + sx) * 3u;
    vec3 c = vec3(bufIn0[cIdx], bufIn0[cIdx + 1u], bufIn0[cIdx + 2u]);
    vec3 iv = invVar.xyz;

    vec3 sum = vec3(0.0);
    float weightSum = 0.0;
    for (int ky = 0; ky < 5; ++ky) {
        int ry = clamp(sy + (ky - 2) * stepVal, 0, inH - 1);
        float ty = kEawTaps[ky] * (1.0 / 256.0);
        for (int kx = 0; kx < 5; ++kx) {
            int rx = clamp(sx + (kx - 2) * stepVal, 0, inW - 1);
            uint nIdx = uint(ry * inW + rx) * 3u;
            vec3 n = vec3(bufIn0[nIdx], bufIn0[nIdx + 1u], bufIn0[nIdx + 2u]);
            vec3 d = c - n;
            float dist = (d.x * d.x) * iv.x + (d.y * d.y) * iv.y + (d.z * d.z) * iv.z;
            float edgeArg = max(0.0, 0.02 * dist - 9.0);
            float w = ty * kEawTaps[kx] * exp2(-edgeArg);
            sum += n * w;
            weightSum += w;
        }
    }

    float invW = 1.0 / weightSum;
    vec3 outVal = sum * invW;
    vec3 detVal = c - outVal;
    uint dstIdx = i * 3u;
    bufOut0[dstIdx] = outVal.x;
    bufOut0[dstIdx + 1u] = outVal.y;
    bufOut0[dstIdx + 2u] = outVal.z;

    uint flags = u1.w;
    if ((flags & 1u) != 0u) {
        bufOut1[dstIdx] = detVal.x;
        bufOut1[dstIdx + 1u] = detVal.y;
        bufOut1[dstIdx + 2u] = detVal.z;
    }
    if ((flags & 2u) != 0u) {
        int rx = x - i0.z;
        int ry = y - i0.w;
        int rw = int(u2.y);
        int rh = int(u2.z);
        if (rx >= 0 && rx < rw && ry >= 0 && ry < rh) {
            vec3 t = thresholds.xyz;
            vec3 s = vec3(
                (detVal.x >= 0.0 ? 1.0 : -1.0) * max(0.0, abs(detVal.x) - t.x),
                (detVal.y >= 0.0 ? 1.0 : -1.0) * max(0.0, abs(detVal.y) - t.y),
                (detVal.z >= 0.0 ? 1.0 : -1.0) * max(0.0, abs(detVal.z) - t.z));
            uint fIdx = uint(ry * rw + rx) * 3u;
            vec3 cur = (flags & 4u) != 0u
                ? s
                : (vec3(bufOut1[fIdx], bufOut1[fIdx + 1u], bufOut1[fIdx + 2u]) + s);
            if ((flags & 8u) != 0u) {
                cur += outVal;
            }
            bufOut1[fIdx] = cur.x;
            bufOut1[fIdx + 1u] = cur.y;
            bufOut1[fIdx + 2u] = cur.z;
        }
    }
}
)glsl";
    case GlesEawKernel::EnergyReduce1:
        return std::string(kCommon) + R"glsl(
shared float sHi[384];
shared float sLo[384];

void main() {
    uint wgId = gl_WorkGroupID.x;
    uint tid = gl_LocalInvocationID.x;
    uint gid = gl_GlobalInvocationID.x;

    vec2 e0 = vec2(0.0);
    vec2 e1 = vec2(0.0);
    vec2 e2 = vec2(0.0);
    uint cnt = u2.w;
    if (gid < cnt) {
        uint cw = u0.w;
        uint lx = gid % cw;
        uint ly = gid / cw;
        uint dx = lx + uint(i0.x);
        uint dy = ly + uint(i0.y);
        uint idx = (dy * u0.y + dx) * 3u;
        float d0 = bufIn0[idx];
        float d1 = bufIn0[idx + 1u];
        float d2 = bufIn0[idx + 2u];
        e0 = eawTwoProd(d0, d0);
        e1 = eawTwoProd(d1, d1);
        e2 = eawTwoProd(d2, d2);
    }

    uint base = tid * 3u;
    sHi[base] = e0.x; sLo[base] = e0.y;
    sHi[base + 1u] = e1.x; sLo[base + 1u] = e1.y;
    sHi[base + 2u] = e2.x; sLo[base + 2u] = e2.y;
    memoryBarrierShared();
    barrier();

    for (uint stride = 64u; stride > 0u; stride >>= 1u) {
        if (tid < stride) {
            uint other = (tid + stride) * 3u;
            for (uint c = 0u; c < 3u; ++c) {
                vec2 sum = eawDfAdd(
                    vec2(sHi[base + c], sLo[base + c]),
                    vec2(sHi[other + c], sLo[other + c]));
                sHi[base + c] = sum.x;
                sLo[base + c] = sum.y;
            }
        }
        memoryBarrierShared();
        barrier();
    }

    if (tid == 0u) {
        uint outBase = wgId * 6u;
        bufOut0[outBase] = sHi[0]; bufOut0[outBase + 1u] = sLo[0];
        bufOut0[outBase + 2u] = sHi[1]; bufOut0[outBase + 3u] = sLo[1];
        bufOut0[outBase + 4u] = sHi[2]; bufOut0[outBase + 5u] = sLo[2];
    }
}
)glsl";
    case GlesEawKernel::EnergyReduce2:
        return std::string(kCommon) + R"glsl(
shared float sHi[384];
shared float sLo[384];

void main() {
    uint tid = gl_LocalInvocationID.x;
    vec2 acc0 = vec2(0.0);
    vec2 acc1 = vec2(0.0);
    vec2 acc2 = vec2(0.0);
    uint numWg = u2.w;
    for (uint i = tid; i < numWg; i += 128u) {
        uint pBase = i * 6u;
        acc0 = eawDfAdd(acc0, vec2(bufIn0[pBase], bufIn0[pBase + 1u]));
        acc1 = eawDfAdd(acc1, vec2(bufIn0[pBase + 2u], bufIn0[pBase + 3u]));
        acc2 = eawDfAdd(acc2, vec2(bufIn0[pBase + 4u], bufIn0[pBase + 5u]));
    }

    uint base = tid * 3u;
    sHi[base] = acc0.x; sLo[base] = acc0.y;
    sHi[base + 1u] = acc1.x; sLo[base + 1u] = acc1.y;
    sHi[base + 2u] = acc2.x; sLo[base + 2u] = acc2.y;
    memoryBarrierShared();
    barrier();

    for (uint stride = 64u; stride > 0u; stride >>= 1u) {
        if (tid < stride) {
            uint other = (tid + stride) * 3u;
            for (uint c = 0u; c < 3u; ++c) {
                vec2 sum = eawDfAdd(
                    vec2(sHi[base + c], sLo[base + c]),
                    vec2(sHi[other + c], sLo[other + c]));
                sHi[base + c] = sum.x;
                sLo[base + c] = sum.y;
            }
        }
        memoryBarrierShared();
        barrier();
    }

    if (tid == 0u) {
        uint outBase = u3.w;
        bufOut0[outBase] = sHi[0]; bufOut0[outBase + 1u] = sLo[0];
        bufOut0[outBase + 2u] = sHi[1]; bufOut0[outBase + 3u] = sLo[1];
        bufOut0[outBase + 4u] = sHi[2]; bufOut0[outBase + 5u] = sLo[2];
    }
}
)glsl";
    case GlesEawKernel::ExtractPatch:
        return std::string(kCommon) + R"glsl(
void main() {
    uint i = gl_GlobalInvocationID.x;
    uint copyW = u0.w;
    uint copyH = u1.x;
    if (i >= copyW * copyH) return;
    uint x = i % copyW;
    uint y = i / copyW;
    uint sx = x + uint(i0.x);
    uint sy = y + uint(i0.y);
    uint srcIdx = (sy * u0.y + sx) * 3u;
    uint dx = x + u3.y;
    uint dy = y + u3.z;
    uint dstIdx = u3.w + (dy * 64u + dx) * 3u;
    bufOut0[dstIdx] = bufIn0[srcIdx];
    bufOut0[dstIdx + 1u] = bufIn0[srcIdx + 1u];
    bufOut0[dstIdx + 2u] = bufIn0[srcIdx + 2u];
}
)glsl";
    case GlesEawKernel::InvOpponentAndDiff:
        return std::string(kCommon) + R"glsl(
void main() {
    uint i = u3.w + gl_GlobalInvocationID.x;
    uint rw = u2.y;
    uint rh = u2.z;
    if (i >= rw * rh) return;
    uint x = i % rw;
    uint y = i / rw;
    uint fIdx = i * 3u;
    vec3 f = vec3(bufIn0[fIdx], bufIn0[fIdx + 1u], bufIn0[fIdx + 2u]);
    float oa = opp.x;
    float ob = opp.y;
    float oc = opp.z;
    vec3 n = vec3(
        oa * f.x + ob * f.y + oc * f.z,
        oa * f.x - 2.0 * oc * f.z,
        oa * f.x - ob * f.y + oc * f.z);
    bufOut0[fIdx] = n.x;
    bufOut0[fIdx + 1u] = n.y;
    bufOut0[fIdx + 2u] = n.z;

    uint srcIdx = ((u1.z + y) * u0.x + (u1.y + x)) * 3u;
    vec3 v = vec3(bufIn1[srcIdx], bufIn1[srcIdx + 1u], bufIn1[srcIdx + 2u]);
    vec3 origNorm = eawNormalize(v, normA.xyz, normB.xyz, normR.xyz);
    vec3 d = origNorm - n;
    bufOut1[fIdx] = d.x * d.x;
    bufOut1[fIdx + 1u] = d.y * d.y;
    bufOut1[fIdx + 2u] = d.z * d.z;
}
)glsl";
    case GlesEawKernel::GaussianBlurH:
        return std::string(kCommon) + R"glsl(
void main() {
    uint i = u3.w + gl_GlobalInvocationID.x;
    int w = int(u0.y);
    int h = int(u0.z);
    if (i >= uint(w * h)) return;
    int x = int(i) % w;
    int y = int(i) / w;
    vec3 acc = vec3(0.0);
    for (int k = 0; k < 25; ++k) {
        int rx = eawReflect101(x + k - 12, w);
        uint idx = uint(y * w + rx) * 3u;
        float wt = kEawGauss25[k];
        acc += vec3(bufIn0[idx], bufIn0[idx + 1u], bufIn0[idx + 2u]) * wt;
    }
    uint outIdx = i * 3u;
    bufOut0[outIdx] = acc.x;
    bufOut0[outIdx + 1u] = acc.y;
    bufOut0[outIdx + 2u] = acc.z;
}
)glsl";
    case GlesEawKernel::GaussianBlurV:
        return std::string(kCommon) + R"glsl(
void main() {
    uint i = u3.w + gl_GlobalInvocationID.x;
    int w = int(u0.y);
    int h = int(u0.z);
    if (i >= uint(w * h)) return;
    int x = int(i) % w;
    int y = int(i) / w;
    vec3 acc = vec3(0.0);
    for (int k = 0; k < 25; ++k) {
        int ry = eawReflect101(y + k - 12, h);
        uint idx = uint(ry * w + x) * 3u;
        float wt = kEawGauss25[k];
        acc += vec3(bufIn0[idx], bufIn0[idx + 1u], bufIn0[idx + 2u]) * wt;
    }
    uint outIdx = i * 3u;
    bufOut0[outIdx] = acc.x;
    bufOut0[outIdx + 1u] = acc.y;
    bufOut0[outIdx + 2u] = acc.z;
}
)glsl";
    case GlesEawKernel::RestoreCenter:
    default:
        return std::string(kCommon) + R"glsl(
void main() {
    uint i = u3.w + gl_GlobalInvocationID.x;
    uint cw = u0.w;
    uint ch = u1.x;
    if (i >= cw * ch) return;
    uint lx = i % cw;
    uint ly = i / cw;
    uint rx = lx + uint(i0.x);
    uint ry = ly + uint(i0.y);
    uint rIdx = (ry * u2.y + rx) * 3u;
    uint dstIdx = ((u3.z + ly) * u3.x + (u3.y + lx)) * 3u;

    vec3 n = vec3(bufIn0[rIdx], bufIn0[rIdx + 1u], bufIn0[rIdx + 2u]);
    vec3 v = vec3(bufIn1[rIdx], bufIn1[rIdx + 1u], bufIn1[rIdx + 2u]);
    vec3 a = normA.xyz;
    vec3 sb = sqrtB.xyz;

    float nArr[3] = float[3](n.x, n.y, n.z);
    float vArr[3] = float[3](v.x, v.y, v.z);
    float aArr[3] = float[3](a.x, a.y, a.z);
    float sbArr[3] = float[3](sb.x, sb.y, sb.z);
    float res[3];
    for (int c = 0; c < 3; ++c) {
        float variance = max(vArr[c], 0.0);
        float radius = sqrt(variance);
        float val = nArr[c];
        float linearVal = sbArr[c] * val;
        if (val >= radius) {
            res[c] = linearVal + 0.25 * aArr[c] * val * val + 0.25 * aArr[c] * variance;
        } else if (val <= -radius) {
            res[c] = linearVal;
        } else {
            float pos = val + radius;
            res[c] = linearVal + 0.125 * aArr[c] * pos * pos;
        }
    }

    bufOut0[dstIdx] = res[0];
    bufOut0[dstIdx + 1u] = res[1];
    bufOut0[dstIdx + 2u] = res[2];
}
)glsl";
    }
}

} // namespace sony2fuji
