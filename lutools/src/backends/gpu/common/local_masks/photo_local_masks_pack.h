#pragma once

#include "backends/gpu/common/local_masks/photo_dehaze_v5_shader.h"
#include "backends/gpu/common/photo_tone_curve_shader.h"
#include "backends/gpu/common/photo_tone_shader.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/tone/photo_display_v5_exposure.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace sony2fuji {

template <typename GpuLayerT, typename MetaT>
inline bool lmPackLayerAdjustments(
    const LocalMaskAdjustments& adj,
    float refDim,
    bool basicV5,
    bool v5DisplayExpWbMode,
    bool layerExpWb,
    bool postLookMode,
    bool postLookDehazeMode,
    bool postLookClarityMode,
    bool postLookTextureMode,
    const LocalMaskBasicV5GpuContext* basicV5Ctx,
    const LocalMaskDehazeV5GpuContext* dehazeV5Ctx,
    GpuLayerT& gl,
    MetaT& meta
) {
    if (v5DisplayExpWbMode) {
        if (layerExpWb) {
            const auto logG = displayV5BradfordLog2ConeGains(adj.temperature, adj.tint);
            gl.adjustments[0] = adj.exposureEv;
            gl.adjustments[1] = logG[0];
            gl.adjustments[2] = logG[1];
            gl.adjustments[3] = logG[2];
        } else {
            gl.adjustments[0] = 0.0f;
            gl.adjustments[1] = 0.0f;
            gl.adjustments[2] = 0.0f;
            gl.adjustments[3] = 0.0f;
        }
    } else {
        float wbR = 1.0f, wbG = 1.0f, wbB = 1.0f;
        computeLocalMaskWbGains(adj.temperature, adj.tint, wbR, wbG, wbB);
        gl.adjustments[0] = std::exp2(adj.exposureEv);
        gl.adjustments[1] = wbR;
        gl.adjustments[2] = wbG;
        gl.adjustments[3] = wbB;
    }
    gl.adjustments[4] = adj.dehaze; gl.adjustments[5] = adj.highlights;
    gl.adjustments[6] = adj.shadows; gl.adjustments[7] = adj.whitePoint;
    gl.adjustments[8] = adj.blackPoint; gl.adjustments[9] = adj.contrast;
    const bool layerBasicV5Tone = !postLookMode && packLocalMaskBasicV5ToneParams(
        adj.highlights, adj.shadows, basicV5, basicV5Ctx, gl.basicToneV5, gl.basicToneFieldDims);
    if (postLookDehazeMode) packLocalMaskDehazeV5LayerParams(adj.dehaze, *dehazeV5Ctx, gl.basicToneV5, gl.basicToneFieldDims);
    else if (postLookClarityMode) packLocalMaskClarityV5LayerParams(adj.clarity, *dehazeV5Ctx, gl.basicToneV5, gl.basicToneFieldDims);
    else if (postLookTextureMode) packLocalMaskTextureV5LayerParams(adj.texture, *dehazeV5Ctx, gl.basicToneV5, gl.basicToneFieldDims);
    gl.adjustments[10] = std::max(0.0f,
        (1.0f + (layerBasicV5Tone ? 0.0f : 0.5f * adj.highlights) + 0.35f * adj.whitePoint) *
        (1.0f + (basicV5 ? 0.0f : 0.25f * adj.contrast)));
    gl.adjustments[11] = adj.hueShift; gl.adjustments[12] = adj.saturation;
    gl.adjustments[13] = adj.denoise; gl.adjustments[14] = adj.clarity;
    gl.adjustments[15] = adj.texture; gl.adjustments[16] = adj.sharpening;
    const float claritySigma = std::clamp(refDim * 0.014f, 3.0f, 32.0f);
    const float textureSigma = std::clamp(refDim * 0.0022f, 1.0f, 8.0f);
    const float sharpenSigma = std::clamp(refDim * 0.0012f, 0.8f, 3.0f);
    const int dehazeRadius = std::clamp(static_cast<int>(std::lround(refDim * 0.008f)), 4, 24);
    gl.adjustments[17] = claritySigma; gl.adjustments[18] = textureSigma; gl.adjustments[19] = sharpenSigma;
    const float denoiseSr = 0.04f + 0.14f * std::clamp(adj.denoise, 0.0f, 1.0f);
    gl.adjustments[20] = 0.5f / (denoiseSr * denoiseSr);
    if (basicV5) { const auto cv5 = basicContrastV5Params(adj.contrast); gl.adjustments[21] = cv5.exponent; gl.adjustments[22] = cv5.pivotScale; }
    else { gl.adjustments[21] = adj.temperature; gl.adjustments[22] = adj.tint; }
    gl.adjustments[23] = static_cast<float>(dehazeRadius);
    if (adj.toneCurve.mode == ToneCurveMode::Custom) {
        const ToneCurve curve(adj.toneCurve, ToneCurveEndpoints::Free);
        if (!curve.gpuSupported()) return false;
        if (curve.active()) {
            const ToneCurveGpuParameters tcGpu = toneCurveGpuParameters(curve);
            gl.curveCount = tcGpu.count;
            std::memcpy(gl.curveRanges, tcGpu.ranges, sizeof(gl.curveRanges));
            std::memcpy(gl.curveTangents, tcGpu.tangents, sizeof(gl.curveTangents));
            for (uint32_t ci = 0u; ci < gl.curveCount; ++ci) {
                gl.curveTangents[ci][2] = 1.0f / std::max(gl.curveRanges[ci][1] - gl.curveRanges[ci][0], 1.0e-7f);
            }
        }
    }
    meta.hasDehaze = !postLookMode && meta.hasStage6Work && !basicV5 && adj.dehaze != 0.0f;
    meta.hasDenoise = !postLookMode && meta.hasStage6Work && adj.denoise > 0.0f;
    meta.hasClarity = !postLookMode && !basicV5 && meta.hasStage6Work && adj.clarity != 0.0f;
    meta.hasTexture = !postLookMode && !basicV5 && meta.hasStage6Work && adj.texture != 0.0f;
    meta.hasSharpening = !postLookMode && meta.hasStage6Work && adj.sharpening != 0.0f;
    meta.hasSpatialOps = meta.hasDehaze || meta.hasDenoise || meta.hasClarity || meta.hasTexture || meta.hasSharpening;
    meta.dehazeRadius = static_cast<uint32_t>(dehazeRadius);
    meta.claritySigma = claritySigma;
    meta.clarityRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::ceil(3.0f * claritySigma))));
    meta.textureSigma = textureSigma;
    meta.textureRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::ceil(3.0f * textureSigma))));
    meta.sharpenSigma = sharpenSigma;
    meta.sharpenRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::ceil(3.0f * sharpenSigma))));
    return true;
}

} // namespace sony2fuji
