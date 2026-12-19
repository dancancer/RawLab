#pragma once

namespace sony2fuji {

// 共享滤波主体（compute_denoise_shader.h）的 float 缓冲适配层，供 d3d11_denoise.cpp 的独立滤波设备使用；
// 放在头文件里让 d3d11_shader_tests 能冷编译它。照片渲染器的 RGB/代理适配层在 d3d11_photo.h。
inline const char* d3d11FilterFloatShaderPrefix() noexcept {
    return R"hlsl(
#define V3 float3
cbuffer Parameters : register(b0) {
    uint width, height, step, level;
    uint channels, radius, stage, count;
    float sigma, strength, epsilon;
    uint direction;
    uint sourceRow, outputRow, baseIndex, firmThreshold;
    float4 vignette, grain;
    float4 roiRect;
    uint4 roiFullSize;
};
StructuredBuffer<float> sourceA : register(t0);
StructuredBuffer<float> sourceB : register(t1);
RWStructuredBuffer<float> outputA : register(u0);
RWStructuredBuffer<float> outputB : register(u1);
float readA(uint i) { return sourceA[i]; }
float readB(uint i) { return sourceB[i]; }
void writeA(uint i, float value) { outputA[i] = value; }
void writeB(uint i, float value) { outputB[i] = value; }
)hlsl";
}

} // namespace sony2fuji
