#pragma once

static const char* kMetalEawShaderSource = R"metal(
#include <metal_stdlib>
using namespace metal;

struct EawParams {
    uint4 u0; // srcWidth, inWidth, inHeight, outWidth
    uint4 u1; // outHeight, regionX, regionY, flags
    int4  i0; // offsetX, offsetY, restoredOffsetX, restoredOffsetY
    uint4 u2; // step, restoredWidth, restoredHeight, count
    uint4 u3; // outStrideWidth, outBaseX, outBaseY, extra
    float4 normA;
    float4 normB;
    float4 normR;
    float4 sqrtB;
    float4 invVar;
    float4 thresholds;
    float4 opp;
};

constant float kEawTaps[5] = {1.0f, 4.0f, 6.0f, 4.0f, 1.0f};
constant float kEawGauss25[25] = {
    4.46113445e-05f, 0.000160094773f, 0.000514107582f, 0.00147732475f, 0.00379877002f,
    0.00874087773f,  0.0179974996f,   0.0331599899f,   0.0546715781f,  0.0806592032f,
    0.106485695f,    0.125797987f,    0.132984534f,    0.125797987f,   0.106485695f,
    0.0806592032f,   0.0546715781f,   0.0331599899f,   0.0179974996f,  0.00874087773f,
    0.00379877002f,  0.00147732475f,  0.000514107582f, 0.000160094773f, 4.46113445e-05f
};

inline int eawReflect101(int index, int length) {
    if (length <= 1) return 0;
    const int period = 2 * (length - 1);
    index = index % period;
    if (index < 0) index += period;
    return index < length ? index : period - index;
}

inline float eawIeeeDiv(float num, float den) {
    float q = precise::divide(num, den);
    return q + precise::divide(fma(-q, den, num), den);
}

inline float eawIeeeSqrt(float x) {
    if (x <= 0.0f) return 0.0f;
    float s = precise::sqrt(x);
    return s + eawIeeeDiv(fma(-s, s, x), 2.0f * s);
}

inline float3 eawNormalize(float3 v, float3 a, float3 b, float3 r) {
#pragma clang fp contract(off)
    float3 res;
    res.x = v.x >= 0.0f ? eawIeeeDiv(2.0f * v.x, eawIeeeSqrt(a.x * v.x + b.x) + r.x) : eawIeeeDiv(v.x, r.x);
    res.y = v.y >= 0.0f ? eawIeeeDiv(2.0f * v.y, eawIeeeSqrt(a.y * v.y + b.y) + r.y) : eawIeeeDiv(v.y, r.y);
    res.z = v.z >= 0.0f ? eawIeeeDiv(2.0f * v.z, eawIeeeSqrt(a.z * v.z + b.z) + r.z) : eawIeeeDiv(v.z, r.z);
    return res;
}

inline float2 eawTwoProd(float a, float b) {
    float p = a * b;
    float err = fma(a, b, -p);
    return float2(p, err);
}

inline float2 eawTwoSum(float a, float b) {
    float s = a + b;
    float v = s - a;
    float e = (a - (s - v)) + (b - v);
    return float2(s, e);
}

inline float2 eawDfAdd(float2 x, float2 y) {
    float2 s = eawTwoSum(x.x, y.x);
    s.y += x.y + y.y;
    return eawTwoSum(s.x, s.y);
}

kernel void eawNormalizeOpponent(
    constant EawParams& p [[buffer(0)]],
    device const float* srcRgb [[buffer(1)]],
    device float* coarse [[buffer(2)]],
    uint i [[thread_position_in_grid]])
{
#pragma clang fp contract(off)
    const uint outW = p.u0.w;
    const uint outH = p.u1.x;
    if (i >= outW * outH) return;
    const uint x = i % outW;
    const uint y = i / outW;
    const uint srcIdx = ((p.u1.z + y) * p.u0.x + (p.u1.y + x)) * 3u;
    const float3 v = float3(srcRgb[srcIdx], srcRgb[srcIdx + 1u], srcRgb[srcIdx + 2u]);
    const float3 n = eawNormalize(v, p.normA.xyz, p.normB.xyz, p.normR.xyz);
    const float oa = p.opp.x;
    const float ob = p.opp.y;
    const float oc = p.opp.z;
    const float3 o = float3(
        oa * n.x + oa * n.y + oa * n.z,
        ob * n.x - ob * n.z,
        oc * n.x - 2.0f * oc * n.y + oc * n.z);
    const uint dstIdx = i * 3u;
    coarse[dstIdx] = o.x;
    coarse[dstIdx + 1u] = o.y;
    coarse[dstIdx + 2u] = o.z;
}

kernel void eawFilterScale(
    constant EawParams& p [[buffer(0)]],
    device const float* coarse [[buffer(1)]],
    device float* nextBuf [[buffer(2)]],
    device float* detailBuf [[buffer(3)]],
    device float* filteredBuf [[buffer(4)]],
    uint i [[thread_position_in_grid]])
{
    const uint outW = p.u0.w;
    const uint outH = p.u1.x;
    if (i >= outW * outH) return;
    const int inW = int(p.u0.y);
    const int inH = int(p.u0.z);
    const int x = int(i % outW);
    const int y = int(i / outW);
    const int sx = x + p.i0.x;
    const int sy = y + p.i0.y;
    const int step = int(p.u2.x);
    const uint cIdx = uint(sy * inW + sx) * 3u;
    const float3 c = float3(coarse[cIdx], coarse[cIdx + 1u], coarse[cIdx + 2u]);
    const float3 iv = p.invVar.xyz;

    float3 sum = float3(0.0f);
    float weightSum = 0.0f;
    for (int ky = 0; ky < 5; ++ky) {
        const int ry = clamp(sy + (ky - 2) * step, 0, inH - 1);
        const float kyTap = kEawTaps[ky] * (1.0f / 256.0f);
        for (int kx = 0; kx < 5; ++kx) {
            const float tapW = kyTap * kEawTaps[kx];
            if (ky == 2 && kx == 2) {
                sum = fma(c, float3(tapW), sum);
                weightSum += tapW;
                continue;
            }
            const int rx = clamp(sx + (kx - 2) * step, 0, inW - 1);
            const uint nIdx = uint(ry * inW + rx) * 3u;
            const float3 n = float3(coarse[nIdx], coarse[nIdx + 1u], coarse[nIdx + 2u]);
            const float3 d = c - n;
            const float dist = (d.x * d.x) * iv.x + (d.y * d.y) * iv.y + (d.z * d.z) * iv.z;
            const float edgeArg = max(0.0f, 0.02f * dist - 9.0f);
            const float w = (edgeArg == 0.0f) ? tapW : (tapW * precise::exp2(-edgeArg));
            sum = fma(n, float3(w), sum);
            weightSum += w;
        }
    }

    const float invW = eawIeeeDiv(1.0f, weightSum);
    const float3 outVal = sum * invW;
    const float3 detVal = c - outVal;
    const uint dstIdx = i * 3u;
    nextBuf[dstIdx] = outVal.x;
    nextBuf[dstIdx + 1u] = outVal.y;
    nextBuf[dstIdx + 2u] = outVal.z;

    const uint flags = p.u1.w;
    if ((flags & 1u) != 0u) {
        detailBuf[dstIdx] = detVal.x;
        detailBuf[dstIdx + 1u] = detVal.y;
        detailBuf[dstIdx + 2u] = detVal.z;
    }
    if ((flags & 2u) != 0u) {
        const int rx = x - p.i0.z;
        const int ry = y - p.i0.w;
        const int rw = int(p.u2.y);
        const int rh = int(p.u2.z);
        if (rx >= 0 && rx < rw && ry >= 0 && ry < rh) {
            const float3 t = p.thresholds.xyz;
            const float3 s = float3(
                (detVal.x >= 0.0f ? 1.0f : -1.0f) * max(0.0f, abs(detVal.x) - t.x),
                (detVal.y >= 0.0f ? 1.0f : -1.0f) * max(0.0f, abs(detVal.y) - t.y),
                (detVal.z >= 0.0f ? 1.0f : -1.0f) * max(0.0f, abs(detVal.z) - t.z));
            const uint fIdx = uint(ry * rw + rx) * 3u;
            float3 cur = (flags & 4u) != 0u
                ? s
                : (float3(filteredBuf[fIdx], filteredBuf[fIdx + 1u], filteredBuf[fIdx + 2u]) + s);
            if ((flags & 8u) != 0u) {
                cur += outVal;
            }
            filteredBuf[fIdx] = cur.x;
            filteredBuf[fIdx + 1u] = cur.y;
            filteredBuf[fIdx + 2u] = cur.z;
        }
    }
}

kernel void eawEnergyReduce1(
    constant EawParams& p [[buffer(0)]],
    device const float* detail [[buffer(1)]],
    device float* partial [[buffer(2)]],
    uint wgId [[threadgroup_position_in_grid]],
    uint tid [[thread_index_in_threadgroup]],
    uint gid [[thread_position_in_grid]])
{
    threadgroup float sHi[384];
    threadgroup float sLo[384];

    float2 e0 = float2(0.0f);
    float2 e1 = float2(0.0f);
    float2 e2 = float2(0.0f);
    const uint count = p.u2.w;
    if (gid < count) {
        const uint cw = p.u0.w;
        const uint lx = gid % cw;
        const uint ly = gid / cw;
        const uint dx = lx + uint(p.i0.x);
        const uint dy = ly + uint(p.i0.y);
        const uint idx = (dy * p.u0.y + dx) * 3u;
        const float d0 = detail[idx];
        const float d1 = detail[idx + 1u];
        const float d2 = detail[idx + 2u];
        e0 = eawTwoProd(d0, d0);
        e1 = eawTwoProd(d1, d1);
        e2 = eawTwoProd(d2, d2);
    }

    const uint base = tid * 3u;
    sHi[base] = e0.x; sLo[base] = e0.y;
    sHi[base + 1u] = e1.x; sLo[base + 1u] = e1.y;
    sHi[base + 2u] = e2.x; sLo[base + 2u] = e2.y;
    threadgroup_barrier(mem_flags::mem_threadgroup);

    for (uint stride = 64u; stride > 0u; stride >>= 1u) {
        if (tid < stride) {
            const uint other = (tid + stride) * 3u;
            for (uint c = 0u; c < 3u; ++c) {
                const float2 sum = eawDfAdd(
                    float2(sHi[base + c], sLo[base + c]),
                    float2(sHi[other + c], sLo[other + c]));
                sHi[base + c] = sum.x;
                sLo[base + c] = sum.y;
            }
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }

    if (tid == 0u) {
        const uint outBase = wgId * 6u;
        partial[outBase] = sHi[0]; partial[outBase + 1u] = sLo[0];
        partial[outBase + 2u] = sHi[1]; partial[outBase + 3u] = sLo[1];
        partial[outBase + 4u] = sHi[2]; partial[outBase + 5u] = sLo[2];
    }
}

kernel void eawEnergyReduce2(
    constant EawParams& p [[buffer(0)]],
    device const float* partial [[buffer(1)]],
    device float* tileEnergy [[buffer(2)]],
    uint tid [[thread_index_in_threadgroup]])
{
    threadgroup float sHi[384];
    threadgroup float sLo[384];

    float2 acc0 = float2(0.0f);
    float2 acc1 = float2(0.0f);
    float2 acc2 = float2(0.0f);
    const uint numWg = p.u2.w;
    for (uint i = tid; i < numWg; i += 128u) {
        const uint pBase = i * 6u;
        acc0 = eawDfAdd(acc0, float2(partial[pBase], partial[pBase + 1u]));
        acc1 = eawDfAdd(acc1, float2(partial[pBase + 2u], partial[pBase + 3u]));
        acc2 = eawDfAdd(acc2, float2(partial[pBase + 4u], partial[pBase + 5u]));
    }

    const uint base = tid * 3u;
    sHi[base] = acc0.x; sLo[base] = acc0.y;
    sHi[base + 1u] = acc1.x; sLo[base + 1u] = acc1.y;
    sHi[base + 2u] = acc2.x; sLo[base + 2u] = acc2.y;
    threadgroup_barrier(mem_flags::mem_threadgroup);

    for (uint stride = 64u; stride > 0u; stride >>= 1u) {
        if (tid < stride) {
            const uint other = (tid + stride) * 3u;
            for (uint c = 0u; c < 3u; ++c) {
                const float2 sum = eawDfAdd(
                    float2(sHi[base + c], sLo[base + c]),
                    float2(sHi[other + c], sLo[other + c]));
                sHi[base + c] = sum.x;
                sLo[base + c] = sum.y;
            }
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }

    if (tid == 0u) {
        const uint outBase = p.u3.w;
        tileEnergy[outBase] = sHi[0]; tileEnergy[outBase + 1u] = sLo[0];
        tileEnergy[outBase + 2u] = sHi[1]; tileEnergy[outBase + 3u] = sLo[1];
        tileEnergy[outBase + 4u] = sHi[2]; tileEnergy[outBase + 5u] = sLo[2];
    }
}

kernel void eawExtractPatch(
    constant EawParams& p [[buffer(0)]],
    device const float* detail [[buffer(1)]],
    device float* patchOut [[buffer(2)]],
    uint i [[thread_position_in_grid]])
{
    const uint copyW = p.u0.w;
    const uint copyH = p.u1.x;
    if (i >= copyW * copyH) return;
    const uint x = i % copyW;
    const uint y = i / copyW;
    const uint sx = x + uint(p.i0.x);
    const uint sy = y + uint(p.i0.y);
    const uint srcIdx = (sy * p.u0.y + sx) * 3u;
    const uint dx = x + p.u3.y;
    const uint dy = y + p.u3.z;
    const uint dstIdx = p.u3.w + (dy * 64u + dx) * 3u;
    patchOut[dstIdx] = detail[srcIdx];
    patchOut[dstIdx + 1u] = detail[srcIdx + 1u];
    patchOut[dstIdx + 2u] = detail[srcIdx + 2u];
}

kernel void eawInvOpponentAndDiff(
    constant EawParams& p [[buffer(0)]],
    device const float* filtered [[buffer(1)]],
    device const float* srcRgb [[buffer(2)]],
    device float* normOut [[buffer(3)]],
    device float* diffOut [[buffer(4)]],
    uint i [[thread_position_in_grid]])
{
#pragma clang fp contract(off)
    const uint rw = p.u2.y;
    const uint rh = p.u2.z;
    if (i >= rw * rh) return;
    const uint x = i % rw;
    const uint y = i / rw;
    const uint fIdx = i * 3u;
    const float3 f = float3(filtered[fIdx], filtered[fIdx + 1u], filtered[fIdx + 2u]);
    const float oa = p.opp.x;
    const float ob = p.opp.y;
    const float oc = p.opp.z;
    const float3 n = float3(
        oa * f.x + ob * f.y + oc * f.z,
        oa * f.x - 2.0f * oc * f.z,
        oa * f.x - ob * f.y + oc * f.z);
    normOut[fIdx] = n.x;
    normOut[fIdx + 1u] = n.y;
    normOut[fIdx + 2u] = n.z;

    const uint srcIdx = ((p.u1.z + y) * p.u0.x + (p.u1.y + x)) * 3u;
    const float3 v = float3(srcRgb[srcIdx], srcRgb[srcIdx + 1u], srcRgb[srcIdx + 2u]);
    const float3 origNorm = eawNormalize(v, p.normA.xyz, p.normB.xyz, p.normR.xyz);
    const float3 d = origNorm - n;
    diffOut[fIdx] = d.x * d.x;
    diffOut[fIdx + 1u] = d.y * d.y;
    diffOut[fIdx + 2u] = d.z * d.z;
}

kernel void eawGaussianBlurH(
    constant EawParams& p [[buffer(0)]],
    device const float* diffIn [[buffer(1)]],
    device float* tmpOut [[buffer(2)]],
    uint i [[thread_position_in_grid]])
{
    const int w = int(p.u0.y);
    const int h = int(p.u0.z);
    if (i >= uint(w * h)) return;
    const int x = int(i) % w;
    const int y = int(i) / w;
    float3 acc = float3(0.0f);
    for (int k = 0; k < 25; ++k) {
        const int rx = eawReflect101(x + k - 12, w);
        const uint idx = uint(y * w + rx) * 3u;
        const float wt = kEawGauss25[k];
        acc += float3(diffIn[idx], diffIn[idx + 1u], diffIn[idx + 2u]) * wt;
    }
    const uint outIdx = i * 3u;
    tmpOut[outIdx] = acc.x;
    tmpOut[outIdx + 1u] = acc.y;
    tmpOut[outIdx + 2u] = acc.z;
}

kernel void eawGaussianBlurV(
    constant EawParams& p [[buffer(0)]],
    device const float* tmpIn [[buffer(1)]],
    device float* varOut [[buffer(2)]],
    uint i [[thread_position_in_grid]])
{
    const int w = int(p.u0.y);
    const int h = int(p.u0.z);
    if (i >= uint(w * h)) return;
    const int x = int(i) % w;
    const int y = int(i) / w;
    float3 acc = float3(0.0f);
    for (int k = 0; k < 25; ++k) {
        const int ry = eawReflect101(y + k - 12, h);
        const uint idx = uint(ry * w + x) * 3u;
        const float wt = kEawGauss25[k];
        acc += float3(tmpIn[idx], tmpIn[idx + 1u], tmpIn[idx + 2u]) * wt;
    }
    const uint outIdx = i * 3u;
    varOut[outIdx] = acc.x;
    varOut[outIdx + 1u] = acc.y;
    varOut[outIdx + 2u] = acc.z;
}

kernel void eawRestoreCenter(
    constant EawParams& p [[buffer(0)]],
    device const float* normIn [[buffer(1)]],
    device const float* varIn [[buffer(2)]],
    device float* centerOut [[buffer(3)]],
    uint i [[thread_position_in_grid]])
{
    const uint cw = p.u0.w;
    const uint ch = p.u1.x;
    if (i >= cw * ch) return;
    const uint lx = i % cw;
    const uint ly = i / cw;
    const uint rx = lx + uint(p.i0.x);
    const uint ry = ly + uint(p.i0.y);
    const uint rIdx = (ry * p.u2.y + rx) * 3u;
    const uint dstIdx = ((p.u3.z + ly) * p.u3.x + (p.u3.y + lx)) * 3u;

    const float3 n = float3(normIn[rIdx], normIn[rIdx + 1u], normIn[rIdx + 2u]);
    const float3 v = float3(varIn[rIdx], varIn[rIdx + 1u], varIn[rIdx + 2u]);
    const float3 a = p.normA.xyz;
    const float3 sb = p.sqrtB.xyz;

    float3 res;
    for (int c = 0; c < 3; ++c) {
        const float variance = max(v[c], 0.0f);
        const float radius = eawIeeeSqrt(variance);
        const float val = n[c];
        const float linear = sb[c] * val;
        if (val >= radius) {
            res[c] = linear + 0.25f * a[c] * val * val + 0.25f * a[c] * variance;
        } else if (val <= -radius) {
            res[c] = linear;
        } else {
            const float pos = val + radius;
            res[c] = linear + 0.125f * a[c] * pos * pos;
        }
    }

    centerOut[dstIdx] = res.x;
    centerOut[dstIdx + 1u] = res.y;
    centerOut[dstIdx + 2u] = res.z;
}
)metal";
