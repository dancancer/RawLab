#pragma once

namespace sony2fuji {

inline constexpr const char* kMetalLutShaderSource = R"metal(
#include <metal_stdlib>
using namespace metal;
struct Params { uint pixel_count; uint lut_size; };
kernel void apply_lut(texture3d<float, access::read> lut [[texture(0)]],
                      device packed_float3* pixels [[buffer(0)]],
                      constant Params& params [[buffer(1)]],
                      uint gid [[thread_position_in_grid]]) {
    if (gid >= params.pixel_count || params.lut_size < 2u) return;
    packed_float3 input = pixels[gid];
    float3 color = clamp(float3(input), 0.0f, 1.0f);
    uint last = params.lut_size - 1u;
    float3 coord = color * float(last);
    uint r0 = min(uint(floor(coord.r)), last);
    uint g0 = min(uint(floor(coord.g)), last);
    uint b0 = min(uint(floor(coord.b)), last);
    uint r1 = min(r0 + 1u, last);
    uint g1 = min(g0 + 1u, last);
    uint b1 = min(b0 + 1u, last);
    float dr = coord.r - float(r0);
    float dg = coord.g - float(g0);
    float db = coord.b - float(b0);
    float3 c000 = lut.read(uint3(r0, g0, b0)).xyz;
    float3 c001 = lut.read(uint3(r0, g0, b1)).xyz;
    float3 c010 = lut.read(uint3(r0, g1, b0)).xyz;
    float3 c011 = lut.read(uint3(r0, g1, b1)).xyz;
    float3 c100 = lut.read(uint3(r1, g0, b0)).xyz;
    float3 c101 = lut.read(uint3(r1, g0, b1)).xyz;
    float3 c110 = lut.read(uint3(r1, g1, b0)).xyz;
    float3 c111 = lut.read(uint3(r1, g1, b1)).xyz;
    float3 c00 = mix(c000, c001, db);
    float3 c01 = mix(c010, c011, db);
    float3 c10 = mix(c100, c101, db);
    float3 c11 = mix(c110, c111, db);
    float3 c0 = mix(c00, c01, dg);
    float3 c1 = mix(c10, c11, dg);
    pixels[gid] = packed_float3(mix(c0, c1, dr));
}
)metal";

} // namespace sony2fuji
