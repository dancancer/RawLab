#pragma once

namespace sony2fuji {

// 共享表面呈现（vs/ps）与 8 位统计（cs），d3d11_photo.cpp 使用；放在头文件里让 d3d11_shader_tests 能冷编译它。
inline const char* kD3DSurfaceShaderSource = R"hlsl(
cbuffer SurfaceCb : register(b0) {
    uint surfWidth;
    uint surfHeight;
    uint surfIncludeClipping;
    uint surfDispatchGroupsX;
};
StructuredBuffer<float3> srcRgb : register(t0);
RWStructuredBuffer<uint> dstTotals : register(u0);
RWByteAddressBuffer dstClipping : register(u1);

uint surfaceQuantizeTpdfChannel(float value, uint x, uint y) {
    if (!(value > 0.0)) return 0u;
    if (value >= 1.0) return 255u;
    uint h = x * 0x9E3779B1u ^ y * 0x85EBCA77u;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    float u1 = float(h & 0xFFFFu) * (1.0 / 65536.0);
    float u2 = float(h >> 16) * (1.0 / 65536.0);
    float dither = (u1 - u2) * 0.498;
    int q = int(value * 255.0 + dither + 0.5);
    return uint(clamp(q, 0, 255));
}

void surfaceVs(uint id : SV_VertexID, out float4 pos : SV_POSITION) {
    float2 uv = float2((id << 1) & 2u, id & 2u);
    pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float4 surfacePs(float4 pos : SV_POSITION) : SV_TARGET {
    uint x = min(uint(pos.x), surfWidth - 1u);
    uint y = min(uint(pos.y), surfHeight - 1u);
    float3 px = srcRgb[y * surfWidth + x];
    float r = float(surfaceQuantizeTpdfChannel(px.x, x, y)) / 255.0;
    float g = float(surfaceQuantizeTpdfChannel(px.y, x, y)) / 255.0;
    float b = float(surfaceQuantizeTpdfChannel(px.z, x, y)) / 255.0;
    return float4(r, g, b, 1.0);
}

groupshared uint gsTotals[770];

[numthreads(256, 1, 1)]
void surfaceStatsCs(uint3 groupId : SV_GroupID, uint3 gtId : SV_GroupThreadID) {
    uint tid = gtId.x;
    for (uint i = tid; i < 770u; i += 256u) {
        gsTotals[i] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    uint totalPixels = surfWidth * surfHeight;
    uint gid = (groupId.y * surfDispatchGroupsX + groupId.x) * 256u + tid;
    if (gid < totalPixels) {
        uint x = gid % surfWidth;
        uint y = gid / surfWidth;
        float3 px = srcRgb[gid];
        uint r = surfaceQuantizeTpdfChannel(px.x, x, y);
        uint g = surfaceQuantizeTpdfChannel(px.y, x, y);
        uint b = surfaceQuantizeTpdfChannel(px.z, x, y);
        uint dummy = 0u;
        InterlockedAdd(gsTotals[r], 1u, dummy);
        InterlockedAdd(gsTotals[256u + g], 1u, dummy);
        InterlockedAdd(gsTotals[512u + b], 1u, dummy);
        uint packedMask = 0u;
        if (r == 255u || g == 255u || b == 255u) {
            InterlockedAdd(gsTotals[769], 1u, dummy);
            packedMask = 255u | (160u << 24u);
        } else if (r == 0u && g == 0u && b == 0u) {
            InterlockedAdd(gsTotals[768], 1u, dummy);
            packedMask = (130u << 8u) | (255u << 16u) | (160u << 24u);
        }
        if (surfIncludeClipping != 0u) {
            dstClipping.Store(gid * 4u, packedMask);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint j = tid; j < 770u; j += 256u) {
        uint v = gsTotals[j];
        if (v != 0u) {
            uint dummy = 0u;
            InterlockedAdd(dstTotals[j], v, dummy);
        }
    }
}
)hlsl";

} // namespace sony2fuji
