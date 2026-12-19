#pragma once

#include "backends/gpu/common/photo_film_optics_shader.h"
#include <string>

static const char* kPhotoEffectsShaderSource = R"metal(
struct EffectsParams {
    uint width, height;
    float vignetteAmount, vignetteMidpoint, vignetteRoundness, vignetteFeather, vignetteHighlights;
    float grainAmount, grainSize, grainRoughness;
    uint grainToneCurve, grainFormatPreset;
    uint rowOffset, rows;
    uint fullWidth, fullHeight;
    float roiOffsetX, roiOffsetY, roiScaleX, roiScaleY;
};

float effectsSmooth(float value) {
    value = clamp(value, 0.f, 1.f);
    return value * value * (3 - 2 * value);
}

uint grainHash(uint value) {
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

float grainNormal(int x, int y, uint seed) {
    const uint a = grainHash(uint(x) ^ grainHash(uint(y) + seed));
    const uint b = grainHash(a ^ 0x9e3779b9u);
    return (float((a & 65535u) + (a >> 16) + (b & 65535u) + (b >> 16)) /
        65535.f - 2.f) * 1.7320508f;
}

float grainNoise(float x, float y, uint seed) {
    const int ix = int(floor(x)), iy = int(floor(y));
    const float fx = effectsSmooth(x - ix), fy = effectsSmooth(y - iy);
    const float top = grainNormal(ix, iy, seed) * (1 - fx) + grainNormal(ix + 1, iy, seed) * fx;
    const float bottom = grainNormal(ix, iy + 1, seed) * (1 - fx) + grainNormal(ix + 1, iy + 1, seed) * fx;
    const float variance = ((1 - fx) * (1 - fx) + fx * fx) * ((1 - fy) * (1 - fy) + fy * fy);
    return (top * (1 - fy) + bottom * fy) / sqrt(variance);
}

float effectsLuminance(float3 pixel) {
    return clamp(0.2126f * pixel.r + 0.7152f * pixel.g + 0.0722f * pixel.b, 0.f, 1.f);
}

kernel void photoEffects(
    constant EffectsParams& params [[buffer(0)]],
    device const packed_float3* source [[buffer(1)]],
    device packed_float3* destination [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= params.width * params.rows) return;
    const uint lx = gid % params.width, ly = gid / params.width + params.rowOffset;
    const uint effW = params.fullWidth > 0u ? params.fullWidth : params.width;
    const uint effH = params.fullHeight > 0u ? params.fullHeight : params.height;
    uint x = lx, y = ly;
    if (params.fullWidth > 0u && params.fullHeight > 0u) {
        const float u = params.roiOffsetX + ((float(lx) + 0.5f) / float(params.width)) * params.roiScaleX;
        const float v = params.roiOffsetY + ((float(ly) + 0.5f) / float(params.height)) * params.roiScaleY;
        x = uint(clamp(int(floor(u * float(effW))), 0, int(effW) - 1));
        y = uint(clamp(int(floor(v * float(effH))), 0, int(effH) - 1));
    }
    float3 pixel = float3(source[gid]);
    if (params.vignetteAmount != 0) {
        const float circle = max(0.f, params.vignetteRoundness / 100);
        const float shortSide = float(min(effW, effH));
        const float axisX = (float(effW) * (1 - circle) + shortSide * circle) * 0.5f;
        const float axisY = (float(effH) * (1 - circle) + shortSide * circle) * 0.5f;
        const float power = 2 + max(0.f, -params.vignetteRoundness / 100) * 6;
        const float radius = 0.35f + params.vignetteMidpoint * 0.01f;
        const float feather = params.vignetteFeather / 100;
        const float inner = radius * (1 - feather * 0.8f);
        const float outer = radius + feather * 0.4f;
        const float transition = max(outer - inner, 2.f / shortSide);
        const float nx = abs((float(x) + 0.5f - float(effW) * 0.5f) / axisX);
        const float ny = abs((float(y) + 0.5f - float(effH) * 0.5f) / axisY);
        const float distance = power == 2 ? sqrt(nx * nx + ny * ny) :
            pow(pow(nx, power) + pow(ny, power), 1 / power);
        float mask = effectsSmooth((distance - inner) / transition);
        if (params.vignetteAmount < 0)
            mask *= 1 - params.vignetteHighlights / 100 * effectsSmooth((effectsLuminance(pixel) - 0.5f) * 2);
        const float gain = exp2(-abs(params.vignetteAmount) * 0.03f * mask);
        pixel = params.vignetteAmount < 0 ? pixel * gain : 1 - (1 - pixel) * gain;
    }
    if (params.grainAmount > 0) {
        const uint fmtPreset = params.grainFormatPreset & 0x7FFFFFFFu;
        const bool unbounded = (params.grainFormatPreset & 0x80000000u) != 0u;
        const float effSize = resolveGrainSize(params.grainSize, fmtPreset);
        const float effRough = resolveGrainRoughness(params.grainRoughness, fmtPreset);
        const float grainScale = 0.7f + effSize * 0.055f;
        const float rough = effRough * 0.007f;
        const float normalization = 1 / sqrt((1 - rough) * (1 - rough) + rough * rough);
        const float u = (x + 0.5f) / grainScale, v = (y + 0.5f) / grainScale;
        const float fine = grainNoise(u, v, 0x243f6a88u);
        const float coarse = grainNoise(u * 0.47f + 17.3f, v * 0.47f + 31.7f, 0x85a308d3u);
        const float noise = ((1 - rough) * fine + rough * coarse) * normalization;
        const float luma = effectsLuminance(pixel);
        const float weight = grainToneWeight(luma, params.grainToneCurve);
        const float delta = noise * params.grainAmount * 0.0012f * weight;
        pixel = unbounded ? (pixel + delta) : clamp(pixel + delta, 0.f, 1.f);
    }
    destination[gid] = packed_float3(pixel);
}
)metal";

inline std::string metalEffectsCombinedShaderSource() {
    return std::string("#include <metal_stdlib>\nusing namespace metal;\n#define V3 float3\n") +
        sony2fuji::kFilmOpticsSharedShaderBody + kPhotoEffectsShaderSource;
}
