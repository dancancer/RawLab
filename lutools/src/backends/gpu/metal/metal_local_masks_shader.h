#pragma once

#include "backends/gpu/common/local_masks/gpu_brush_prefix_shader.h"

#include <string>

namespace sony2fuji {

inline std::string metalLocalMasksKernelsSource() {
    return std::string(R"metal(
kernel void localMasksExecute(
    constant LocalMaskDispatchParams& lmP [[buffer(0)]],
    device const packed_float3* lmSrc [[buffer(1)]],
    device packed_float3* lmDst [[buffer(2)]],
    device const packed_float3* lmAux [[buffer(3)]],
    device const uint* lmDesc [[buffer(4)]],
    device const float* lmPrefix [[buffer(5)]],
    device const float* lmBasicField [[buffer(6)]],
    device float* lmWeights [[buffer(7)]],
    uint tid [[thread_position_in_grid]]) {
    uint count = lmP.width * lmP.height;
    uint gid = lmP.rowOffset + tid;
    if (gid >= count || (lmP.srcRows > 0u && gid >= lmP.srcRows)) return;
    int x = int(gid % lmP.width), y = int(gid / lmP.width);
    float3 out = float3(0.0f);
    if (lmP.passMode == 2u) out = lmBlurHPixel(x, y, lmP.blurKind, int(lmP.blurRadius), lmP.blurSigma, lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP);
    else if (lmP.passMode == 3u) out = lmBlurVApplyPixel(x, y, lmP.layerIndex, lmP.blurKind, int(lmP.blurRadius), lmP.blurSigma, lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP);
    else if (lmP.passMode == 4u) out = lmDenoise5x5Pixel(x, y, lmP.layerIndex, lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP);
    else out = lmCombinedLayerPixel(x, y, lmP.width, lmP.height, lmP.layerIndex, lmP.passMode, lmDesc, lmSrc, lmAux, lmPrefix, lmBasicField, lmWeights, lmP);
    if (lmP.passMode == 9u) { lmWeights[lmP.blurRadius + gid] = out.x; return; }
    lmDst[gid] = packed_float3(out);
}
kernel void localMasksSampleAnchors(
    constant LocalMaskDispatchParams& lmP [[buffer(0)]],
    device const packed_float3* lmSrc [[buffer(1)]],
    device uint* lmDescRW [[buffer(2)]],
    uint gid [[thread_position_in_grid]]) {
    if (gid >= lmP.totalPoints) return;
    uint pBase = lmDescRW[12u] + gid * 8u;
    device const float* noPrefix = nullptr;
    device float* noWeights = nullptr;
    float4 anc = lmSampleAnchorColor(as_type<float>(lmDescRW[pBase + 0u]), as_type<float>(lmDescRW[pBase + 1u]), lmP.width, lmP.height, lmDescRW, lmSrc, lmSrc, noPrefix, noPrefix, noWeights, lmP);
    lmDescRW[pBase + 2u] = as_type<uint>(anc.x); lmDescRW[pBase + 3u] = as_type<uint>(anc.y);
    lmDescRW[pBase + 4u] = as_type<uint>(anc.z); lmDescRW[pBase + 5u] = as_type<uint>(anc.w);
}
)metal") + metalBrushPrefixKernelSource();
}

} // namespace sony2fuji
