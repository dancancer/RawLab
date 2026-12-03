#pragma once

namespace sony2fuji {

inline constexpr const char* kMetalLutShaderSource = R"metal(
#include <metal_stdlib>
using namespace metal;
struct Params { uint pixel_count; uint lut_size; };
kernel void apply_lut(texture3d<float, access::sample> lut [[texture(0)]],
                      device packed_float3* pixels [[buffer(0)]],
                      constant Params& params [[buffer(1)]],
                      uint gid [[thread_position_in_grid]]) {
    if (gid >= params.pixel_count) return;
    packed_float3 input = pixels[gid];
    float3 color = clamp(float3(input), 0.0f, 1.0f);
    float size = float(params.lut_size);
    float3 uvw = (color * (size - 1.0f) + 0.5f) / size;
    constexpr sampler s(address::clamp_to_edge, filter::linear);
    float3 out = lut.sample(s, uvw).xyz;
    pixels[gid] = packed_float3(out);
}
)metal";

} // namespace sony2fuji
