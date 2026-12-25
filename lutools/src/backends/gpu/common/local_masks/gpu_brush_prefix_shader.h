#pragma once

#include "backends/gpu/common/local_masks/gpu_brush_prefix_pool.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace sony2fuji {

template <typename StrokeT, typename PointT, typename BoundsFn>
inline void lmPackSingleBrushStroke(
    const BrushStroke& stroke, size_t& ioPtCursor, const LocalMaskPreparedAnchors* precomputedAnchors,
    float fullWorkW, float fullWorkH, std::vector<StrokeT>& gpuStrokes, std::vector<PointT>& gpuPoints,
    bool& outAnyAutoMask, float outBbox[4], BoundsFn&& boundsFn
) {
    StrokeT gs{};
    const float inner = 1.0f - std::clamp(stroke.feather * 0.01f, 0.0f, 1.0f);
    gs.invRadius = 1.0f / std::max(stroke.radius, 1.0e-5f);
    gs.inner = inner;
    gs.invFeatherSpan = 1.0f / std::max(1.0f - inner, 1.0e-4f);
    gs.flowNorm = std::clamp(stroke.flow * 0.01f, 0.0f, 1.0f);
    gs.densityNorm = std::clamp(stroke.density * 0.01f, 0.0f, 1.0f);
    gs.erase = stroke.erase ? 1u : 0u;
    gs.autoMask = stroke.autoMask ? 1u : 0u;
    gs.pointOffset = static_cast<uint32_t>(gpuPoints.size());
    gs.pointCount = static_cast<uint32_t>(stroke.points.size());
    boundsFn(stroke, fullWorkW, fullWorkH, gs.bbox);
    std::memcpy(outBbox, gs.bbox, sizeof(gs.bbox));
    if (stroke.autoMask) outAnyAutoMask = true;
    for (const auto& pt : stroke.points) {
        PointT gp{};
        gp.x = pt.x; gp.y = pt.y;
        if (precomputedAnchors != nullptr && (ioPtCursor * 4u + 3u) < precomputedAnchors->rgbaLum.size()) {
            gp.anchorR = precomputedAnchors->rgbaLum[ioPtCursor * 4u + 0u];
            gp.anchorG = precomputedAnchors->rgbaLum[ioPtCursor * 4u + 1u];
            gp.anchorB = precomputedAnchors->rgbaLum[ioPtCursor * 4u + 2u];
            gp.anchorLum = precomputedAnchors->rgbaLum[ioPtCursor * 4u + 3u];
        }
        ++ioPtCursor;
        gpuPoints.push_back(gp);
    }
    gpuStrokes.push_back(gs);
}

template <typename CompT, typename StrokeT, typename PointT, typename BoundsFn, typename ExpandFn>
inline void lmPackBrushComponentToGpu(
    const MaskComponent& comp, size_t ci, size_t compPtBase, const GpuBrushLayerPlan* lp,
    const LocalMaskPreparedAnchors* precomputedAnchors, float fullWorkW, float fullWorkH,
    float roiOffsetX, float roiOffsetY, float roiScaleX, float roiScaleY,
    std::vector<CompT>& gpuComponents, std::vector<StrokeT>& gpuStrokes, std::vector<PointT>& gpuPoints,
    bool& outAnyAutoMask, uint32_t& ioDirectBrushPoints, BoundsFn&& boundsFn, ExpandFn&& expandBbox
) {
    if (lp && ci < lp->sourceCompSkipped.size()) {
        if (lp->sourceCompSkipped[ci]) return;
        for (uint32_t pi = lp->sourceCompPlanBegin[ci]; pi < lp->sourceCompPlanEnd[ci]; ++pi) {
            const auto& pc = lp->components[pi];
            CompT gc{};
            gc.kind = static_cast<uint32_t>(MaskComponentKind::Brush);
            gc.op = pc.op; gc.inverted = pc.inverted; gc.opacityNorm = pc.opacityNorm;
            gc.strokeOffset = static_cast<uint32_t>(gpuStrokes.size());
            if (pc.hasPrefix && pc.bx1 > pc.bx0 && pc.by1 > pc.by0) {
                gc.rasterWidth = pc.prefixOffsetFloats;
                gc.rasterHeight = static_cast<uint32_t>(pc.bx1 - pc.bx0);
                const uint32_t box[4]{static_cast<uint32_t>(pc.bx0), static_cast<uint32_t>(pc.by0),
                                      static_cast<uint32_t>(pc.bx1), static_cast<uint32_t>(pc.by1)};
                std::memcpy(gc.p0, box, sizeof(box));
                if (pc.hasTightBbox) expandBbox(pc.tightBbox[0], pc.tightBbox[1], pc.tightBbox[2], pc.tightBbox[3]);
            }
            if (pc.suffixSource) {
                size_t runCursor = pc.suffixPointStartOffset, nextSrc = 0u;
                for (size_t si : pc.suffixStrokeIndices) {
                    while (nextSrc < si) runCursor += pc.suffixSource->strokes[nextSrc++].points.size();
                    float sb[4]{};
                    lmPackSingleBrushStroke(pc.suffixSource->strokes[si], runCursor, precomputedAnchors,
                        fullWorkW, fullWorkH, gpuStrokes, gpuPoints, outAnyAutoMask, sb, boundsFn);
                    if (!pc.suffixSource->strokes[si].erase && !pc.suffixSource->strokes[si].points.empty()) {
                        expandBbox(sb[0], sb[1], sb[2], sb[3]);
                    }
                    ioDirectBrushPoints += static_cast<uint32_t>(pc.suffixSource->strokes[si].points.size());
                    nextSrc = si + 1u;
                }
            }
            gc.strokeCount = static_cast<uint32_t>(gpuStrokes.size()) - gc.strokeOffset;
            gpuComponents.push_back(gc);
        }
        return;
    }
    CompT gc{};
    gc.kind = static_cast<uint32_t>(MaskComponentKind::Brush);
    gc.op = static_cast<uint32_t>(comp.op);
    gc.inverted = comp.inverted ? 1u : 0u;
    gc.opacityNorm = std::clamp(comp.opacity * 0.01f, 0.0f, 1.0f);
    gc.strokeOffset = static_cast<uint32_t>(gpuStrokes.size());
    size_t ptCursor = compPtBase;
    for (const auto& stroke : comp.brush.strokes) {
        float sb[4]{};
        boundsFn(stroke, fullWorkW, fullWorkH, sb);
        if (sb[2] < roiOffsetX || sb[0] > roiOffsetX + roiScaleX ||
            sb[3] < roiOffsetY || sb[1] > roiOffsetY + roiScaleY) {
            ptCursor += stroke.points.size();
            continue;
        }
        lmPackSingleBrushStroke(stroke, ptCursor, precomputedAnchors, fullWorkW, fullWorkH,
            gpuStrokes, gpuPoints, outAnyAutoMask, sb, boundsFn);
        if (!stroke.erase && !stroke.points.empty()) expandBbox(sb[0], sb[1], sb[2], sb[3]);
        ioDirectBrushPoints += static_cast<uint32_t>(stroke.points.size());
    }
    gc.strokeCount = static_cast<uint32_t>(gpuStrokes.size()) - gc.strokeOffset;
    gpuComponents.push_back(gc);
}

// 跨 Metal / GLES / D3D11 共享的画笔前缀构建着色器主体（与 lmEvalComponentWeight 同源数学）。
inline std::string photoLocalMasksBrushPrefixShaderBody() {
    return std::string(R"lm(
LM_FN void lmRunBrushPrefixBuildJob(uint jobIndex, uint gid LM_CTX_DECL) {
    uint jobsOff = LM_DESC_U(9u);
    uint jBase = jobsOff + jobIndex * 16u;
    uint opKind = LM_DESC_U(jBase + 0u);
    uint dstOff = LM_DESC_U(jBase + 1u);
    int dstBx0 = int(LM_DESC_U(jBase + 2u)), dstBy0 = int(LM_DESC_U(jBase + 3u));
    uint dstBw = LM_DESC_U(jBase + 4u), dstBh = LM_DESC_U(jBase + 5u);
    uint srcOff = LM_DESC_U(jBase + 6u);
    int srcBx0 = int(LM_DESC_U(jBase + 7u)), srcBy0 = int(LM_DESC_U(jBase + 8u));
    uint srcBw = LM_DESC_U(jBase + 9u), srcBh = LM_DESC_U(jBase + 10u);
    int bBx0 = int(LM_DESC_U(jBase + 11u)), bBy0 = int(LM_DESC_U(jBase + 12u));
    uint bBw = LM_DESC_U(jBase + 13u);
    if (bBw == 0u) return;
    int ix = bBx0 + int(gid % bBw);
    int iy = bBy0 + int(gid / bBw);
    if (ix < dstBx0 || ix >= dstBx0 + int(dstBw) || iy < dstBy0 || iy >= dstBy0 + int(dstBh)) return;
    uint dstIdx = dstOff + uint(iy - dstBy0) * dstBw + uint(ix - dstBx0);
    if (opKind == 0u) {
        float v = 0.0;
        if (srcBw != 0u && ix >= srcBx0 && ix < srcBx0 + int(srcBw) && iy >= srcBy0 && iy < srcBy0 + int(srcBh)) {
            v = LM_PREFIX_LOAD_RW(srcOff + uint(iy - srcBy0) * srcBw + uint(ix - srcBx0));
        }
        LM_PREFIX_STORE_RW(dstIdx, v);
        return;
    }
    if (opKind == 2u) {
        if (srcBw != 0u && ix >= srcBx0 && ix < srcBx0 + int(srcBw) && iy >= srcBy0 && iy < srcBy0 + int(srcBh)) {
            float s = LM_PREFIX_LOAD_RW(srcOff + uint(iy - srcBy0) * srcBw + uint(ix - srcBx0));
            float cw = clamp(s * LM_DESC_F(jBase + 14u), 0.0, 1.0);
            float cur = LM_PREFIX_LOAD_RW(dstIdx);
            LM_PREFIX_STORE_RW(dstIdx, 1.0 - (1.0 - cur) * (1.0 - cw));
        }
        return;
    }
    uint width = LM_DESC_U(0u), height = LM_DESC_U(1u);
    float u = LM_DESC_F(4u) + ((float(ix) + 0.5) / float(max(width, 1u))) * LM_DESC_F(6u);
    float v = LM_DESC_F(5u) + ((float(iy) + 0.5) / float(max(height, 1u))) * LM_DESC_F(7u);
    float scaleX = LM_DESC_F(12u), scaleY = LM_DESC_F(13u);
    float px = u * scaleX, py = v * scaleY;
    uint strokesOff = LM_DESC_U(10u), pointsOff = LM_DESC_U(11u);
    uint sBegin = LM_DESC_U(jBase + 14u), sCount = LM_DESC_U(jBase + 15u);
    float alpha = LM_PREFIX_LOAD_RW(dstIdx);
    for (uint si = 0u; si < sCount; ++si) {
        uint sBase = strokesOff + (sBegin + si) * 16u;
        float bx0 = LM_DESC_F(sBase + 8u), by0 = LM_DESC_F(sBase + 9u);
        float bx1 = LM_DESC_F(sBase + 10u), by1 = LM_DESC_F(sBase + 11u);
        uint ptCount = LM_DESC_U(sBase + 7u);
        if (ptCount > 0u && u >= bx0 && u <= bx1 && v >= by0 && v <= by1) {
            float invRadius = LM_DESC_F(sBase + 0u), inner = LM_DESC_F(sBase + 1u);
            float flowNorm = LM_DESC_F(sBase + 2u), densityNorm = LM_DESC_F(sBase + 3u);
            uint isErase = LM_DESC_U(sBase + 4u), ptOffset = LM_DESC_U(sBase + 6u);
            float invSpan = LM_DESC_F(sBase + 12u);
            float radius = 1.0 / max(invRadius, 1.0e-6);
            float cutoff2 = radius * radius * 1.0001;
            float minD2 = cutoff2;
            if (ptCount == 1u) {
                uint pBase = pointsOff + ptOffset * 8u;
                float dx = px - LM_DESC_F(pBase + 0u) * scaleX;
                float dy = py - LM_DESC_F(pBase + 1u) * scaleY;
                minD2 = min(minD2, dx * dx + dy * dy);
            } else {
                uint pBase = pointsOff + ptOffset * 8u;
                float ax = LM_DESC_F(pBase + 0u) * scaleX, ay = LM_DESC_F(pBase + 1u) * scaleY;
                for (uint pi = 0u; pi + 1u < ptCount; ++pi) {
                    uint p1Base = pBase + 8u;
                    float bx = LM_DESC_F(p1Base + 0u) * scaleX, by = LM_DESC_F(p1Base + 1u) * scaleY;
                    if (px >= min(ax, bx) - radius && px <= max(ax, bx) + radius &&
                        py >= min(ay, by) - radius && py <= max(ay, by) + radius) {
                        float abx = bx - ax, aby = by - ay;
                        float ab2 = abx * abx + aby * aby;
                        float invAb2 = (ab2 > 1.0e-12) ? (1.0 / ab2) : 0.0;
                        float tSeg = clamp(((px - ax) * abx + (py - ay) * aby) * invAb2, 0.0, 1.0);
                        float dx = px - (ax + tSeg * abx), dy = py - (ay + tSeg * aby);
                        minD2 = min(minD2, dx * dx + dy * dy);
                    }
                    ax = bx; ay = by; pBase = p1Base;
                }
            }
            float strokeMax = 0.0;
            if (minD2 < cutoff2) {
                float dNorm = sqrt(minD2) * invRadius;
                float tF = clamp((dNorm - inner) * invSpan, 0.0, 1.0);
                strokeMax = (dNorm >= 1.0) ? 0.0 : ((dNorm <= inner) ? 1.0 : 0.5 * (1.0 + cos(3.1415926535897932 * tF)));
            }
            float strokeVal = min(densityNorm, clamp(strokeMax * flowNorm * densityNorm, 0.0, 1.0));
            alpha = (isErase == 0u) ? (1.0 - (1.0 - alpha) * (1.0 - strokeVal)) : (alpha * (1.0 - strokeVal));
        }
    }
    LM_PREFIX_STORE_RW(dstIdx, clamp(alpha, 0.0, 1.0));
}
)lm");
}

inline std::string metalBrushPrefixKernelSource() {
    return std::string(R"metal(
#define LM_FN inline
#define LM_DESC_U(idx) lmDesc[(idx)]
#define LM_DESC_F(idx) as_type<float>(lmDesc[(idx)])
#define LM_CTX_DECL , device const uint* lmDesc, device float* lmPrefixRW
#define LM_CTX_ARG , lmDesc, lmPrefixRW
#define LM_PREFIX_LOAD_RW(idx) lmPrefixRW[(idx)]
#define LM_PREFIX_STORE_RW(idx, val) lmPrefixRW[(idx)] = (val)
)metal") + photoLocalMasksBrushPrefixShaderBody() + R"metal(
#undef LM_FN
#undef LM_DESC_U
#undef LM_DESC_F
#undef LM_CTX_DECL
#undef LM_CTX_ARG
#undef LM_PREFIX_LOAD_RW
#undef LM_PREFIX_STORE_RW
kernel void localMasksBuildBrushPrefix(
    constant LocalMaskDispatchParams& lmP [[buffer(0)]],
    device const uint* lmDesc [[buffer(1)]],
    device float* lmPrefixRW [[buffer(2)]],
    uint tid [[thread_position_in_grid]]) {
    if (tid >= lmP.totalPoints) return;
    lmRunBrushPrefixBuildJob(lmP.layerIndex, lmP.rowOffset + tid, lmDesc, lmPrefixRW);
}
)metal";
}

inline std::string d3d11BrushPrefixKernelSource() {
    return std::string(R"hlsl(
#define LM_FN
#define LM_DESC_U(idx) lmDesc[(idx)]
#define LM_DESC_F(idx) asfloat(lmDesc[(idx)])
#define LM_CTX_DECL
#define LM_CTX_ARG
#define LM_PREFIX_LOAD_RW(idx) lmPrefixRW[(idx)]
#define LM_PREFIX_STORE_RW(idx, val) lmPrefixRW[(idx)] = (val)
)hlsl") + photoLocalMasksBrushPrefixShaderBody() + R"hlsl(
#undef LM_FN
#undef LM_DESC_U
#undef LM_DESC_F
#undef LM_CTX_DECL
#undef LM_CTX_ARG
#undef LM_PREFIX_LOAD_RW
#undef LM_PREFIX_STORE_RW
[numthreads(128, 1, 1)]
void localMasksBuildBrushPrefix(uint3 id : SV_DispatchThreadID) {
    if (id.x >= lmTotalPoints) return;
    lmRunBrushPrefixBuildJob(lmLayerIndex, lmBaseIndex + id.x);
}
)hlsl";
}

} // namespace sony2fuji
