#pragma once

#include "backends/gpu/common/local_masks/photo_dehaze_v5_shader.h"
#include "backends/gpu/common/photo_tone_shader.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "backends/gpu/common/local_masks/gpu_brush_prefix_shader.h"
#include "backends/gpu/common/photo_tone_curve_shader.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace sony2fuji {

constexpr uint32_t kLocalMaskGpuHeaderWords = 16u;
constexpr uint32_t kLocalMaskGpuLayerWords = 300u;
constexpr uint32_t kLocalMaskGpuComponentWords = 20u;
constexpr uint32_t kLocalMaskGpuStrokeWords = 16u;
constexpr uint32_t kLocalMaskGpuPointWords = 8u;

enum class LocalMaskGpuPassMode : uint32_t {
    NonSpatial = 0u,
    PrepSrgb = 1u,
    BlurH = 2u,
    BlurVApply = 3u,
    Denoise5x5 = 4u,
    SpatialBlend = 5u,
    SampleAnchors = 6u,
    PostLookDehaze = 7u,
    PostLookContrast = 8u,
    SaveWeight = 9u,
    PostLookTexture = 10u,
    PostLookClarity = 11u,
};

enum class LocalMaskGpuBlurKind : uint32_t {
    DehazeMin = 0u,
    ClarityGaussian = 1u,
    TextureGaussian = 2u,
    SharpenGaussian = 3u,
};

struct alignas(16) LocalMaskGpuHeader {
    float invWorkWidth = 1.0f;
    float invWorkHeight = 1.0f;
    float sxScale = 1.0f;
    float syScale = 1.0f;

    float roiRect[4]{0.0f, 0.0f, 1.0f, 1.0f}; // offsetX, offsetY, scaleX, scaleY

    uint32_t layerCount = 0u;
    uint32_t layersWordOffset = kLocalMaskGpuHeaderWords;
    uint32_t componentsWordOffset = 0u;
    uint32_t strokesWordOffset = 0u;

    uint32_t pointsWordOffset = 0u;
    uint32_t totalWords = 0u;
    uint32_t totalPoints = 0u;
    uint32_t flags = 0u; // bit0=autoMask, bit1=spatial, bit2=unbounded(v4), bit3=basicV5, bit4=displayInput, bit5=hasBasicField
};
static_assert(sizeof(LocalMaskGpuHeader) == 64, "LocalMaskGpuHeader layout");
static_assert(sizeof(LocalMaskGpuHeader) == kLocalMaskGpuHeaderWords * 4u, "LocalMaskGpuHeader words");

struct alignas(16) LocalMaskGpuLayer {
    float adjustments[24]{};
    float curveRanges[32][4]{};
    float curveTangents[32][4]{};

    uint32_t componentOffset = 0u;
    uint32_t componentCount = 0u;
    uint32_t inverted = 0u;
    uint32_t hasSpatialOps = 0u;

    uint32_t curveCount = 0u;
    uint32_t tightBboxValid = 0u;
    float amountNorm = 1.0f;
    uint32_t spatialFlags = 0u; // bit0=dehaze, bit1=denoise, bit2=clarity, bit3=texture, bit4=sharpening

    float bbox[4]{0.0f, 0.0f, 1.0f, 1.0f};
    float basicToneV5[7]{};          // 292..298: sLo, sSpan, sCoeff, hLo, hSpan, hCoeff, displayMix
    uint32_t basicToneFieldDims = 0u; // 299: low16=fieldW, high16=fieldH (0 => inactive)
};
static_assert(sizeof(LocalMaskGpuLayer) == 1200, "LocalMaskGpuLayer layout");
static_assert(sizeof(LocalMaskGpuLayer) == kLocalMaskGpuLayerWords * 4u, "LocalMaskGpuLayer words");

struct alignas(16) LocalMaskGpuComponent {
    uint32_t kind = 0u;
    uint32_t op = 0u;
    uint32_t inverted = 0u;
    uint32_t strokeCount = 0u;

    float opacityNorm = 1.0f;
    uint32_t strokeOffset = 0u;  // brush: 首个 stroke 序号；raster: 像素数据在描述符里的字偏移
    uint32_t rasterWidth = 0u;
    uint32_t rasterHeight = 0u;

    float p0[4]{};
    float p1[4]{};
    float p2[4]{};
};
static_assert(sizeof(LocalMaskGpuComponent) == 80, "LocalMaskGpuComponent layout");
static_assert(sizeof(LocalMaskGpuComponent) == kLocalMaskGpuComponentWords * 4u, "LocalMaskGpuComponent words");

struct alignas(16) LocalMaskGpuStroke {
    float invRadius = 33.333333f;
    float inner = 0.5f;
    float flowNorm = 1.0f;
    float densityNorm = 1.0f;

    uint32_t erase = 0u;
    uint32_t autoMask = 0u;
    uint32_t pointOffset = 0u;
    uint32_t pointCount = 0u;

    float bbox[4]{0.0f, 0.0f, 1.0f, 1.0f};
    float invFeatherSpan = 2.0f;
    uint32_t _pad0 = 0u;
    uint32_t _pad1 = 0u;
    uint32_t _pad2 = 0u;
};
static_assert(sizeof(LocalMaskGpuStroke) == 64, "LocalMaskGpuStroke layout");
static_assert(sizeof(LocalMaskGpuStroke) == kLocalMaskGpuStrokeWords * 4u, "LocalMaskGpuStroke words");

struct alignas(16) LocalMaskGpuPoint {
    float x = 0.0f;
    float y = 0.0f;
    float anchorR = 0.0f;
    float anchorG = 0.0f;

    float anchorB = 0.0f;
    float anchorLum = 0.0f;
    float _pad0 = 0.0f;
    float _pad1 = 0.0f;
};
static_assert(sizeof(LocalMaskGpuPoint) == 32, "LocalMaskGpuPoint layout");
static_assert(sizeof(LocalMaskGpuPoint) == kLocalMaskGpuPointWords * 4u, "LocalMaskGpuPoint words");

struct alignas(16) LocalMaskDispatchParams {
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t rowOffset = 0u;
    uint32_t rows = 0u;

    uint32_t srcRowOffset = 0u;
    uint32_t auxRowOffset = 0u;
    uint32_t layerIndex = 0u;
    uint32_t passMode = 0u;

    uint32_t blurKind = 0u;
    uint32_t blurRadius = 0u;
    float blurSigma = 1.0f;
    uint32_t auxRows = 0u;

    uint32_t srcRows = 0u;
    uint32_t dstWidth = 0u;
    uint32_t dstHeight = 0u;
    uint32_t totalPoints = 0u;
};
static_assert(sizeof(LocalMaskDispatchParams) == 64, "LocalMaskDispatchParams layout");

struct LocalMaskGpuLayerDispatchMeta {
    bool hasSpatialOps = false;
    bool hasDehaze = false;
    bool hasDenoise = false;
    bool hasClarity = false;
    bool hasTexture = false;
    bool hasSharpening = false;
    uint32_t dehazeRadius = 4u;
    float claritySigma = 3.0f;
    uint32_t clarityRadius = 9u;
    float textureSigma = 1.0f;
    uint32_t textureRadius = 3u;
    float sharpenSigma = 0.8f;
    uint32_t sharpenRadius = 3u;
    uint32_t directBrushPoints = 0u;
    bool hasStage6Work = true;
    int savedWeightSlot = -1;
};

struct LocalMaskGpuPackResult {
    std::vector<uint32_t> words;
    std::vector<LocalMaskGpuLayerDispatchMeta> layers;
    uint32_t totalPoints = 0u;
    uint32_t savedWeightLayerCount = 0u;
    bool anyAutoMask = false;
    bool anySpatialOps = false;
    uint64_t descriptorHash = 0u;
};

inline uint32_t lmFloatToBits(float v) noexcept {
    uint32_t bits = 0u;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

template <typename StructT>
inline void lmAppendStructWords(const StructT& s, std::vector<uint32_t>& outWords) {
    static_assert((sizeof(StructT) % 4u) == 0u, "Struct size must be word-aligned");
    const size_t base = outWords.size();
    outWords.resize(base + sizeof(StructT) / 4u);
    std::memcpy(outWords.data() + base, &s, sizeof(StructT));
}

inline void lmComputeBrushStrokeBounds(
    const BrushStroke& stroke,
    float fullWorkW,
    float fullWorkH,
    float outBbox[4]
) noexcept {
    if (stroke.points.empty()) {
        outBbox[0] = 1.0f;
        outBbox[1] = 1.0f;
        outBbox[2] = 0.0f;
        outBbox[3] = 0.0f;
        return;
    }
    const float refDim = std::max(fullWorkW, fullWorkH);
    const float rx = stroke.radius * (refDim / std::max(fullWorkW, 1.0f)) + 1.0e-4f;
    const float ry = stroke.radius * (refDim / std::max(fullWorkH, 1.0f)) + 1.0e-4f;
    float minX = stroke.points[0].x;
    float maxX = stroke.points[0].x;
    float minY = stroke.points[0].y;
    float maxY = stroke.points[0].y;
    for (size_t i = 1; i < stroke.points.size(); ++i) {
        minX = std::min(minX, stroke.points[i].x);
        maxX = std::max(maxX, stroke.points[i].x);
        minY = std::min(minY, stroke.points[i].y);
        maxY = std::max(maxY, stroke.points[i].y);
    }
    outBbox[0] = minX - rx;
    outBbox[1] = minY - ry;
    outBbox[2] = maxX + rx;
    outBbox[3] = maxY + ry;
}

inline bool packLocalMasksGpuDescriptor(
    const LocalMaskStackOptions& options,
    const LocalMaskPreparedAnchors* precomputedAnchors,
    int workW,
    int workH,
    const float roiRect[4],
    LocalMaskGpuPackResult& out,
    bool unbounded = false,
    const GpuBrushPrefixFramePlan* brushPlan = nullptr,
    bool basicV5 = false,
    const LocalMaskBasicV5GpuContext* basicV5Ctx = nullptr,
    const LocalMaskDehazeV5GpuContext* dehazeV5Ctx = nullptr
) {
    out = LocalMaskGpuPackResult{};
    if (workW <= 0 || workH <= 0 || !options.valid() || !options.active()) {
        return false;
    }
    const bool postLookDehazeMode = (dehazeV5Ctx != nullptr && dehazeV5Ctx->hasField());
    const bool postLookContrastMode = (dehazeV5Ctx != nullptr && dehazeV5Ctx->isPostLookContrast());
    const bool postLookTextureMode = (dehazeV5Ctx != nullptr && dehazeV5Ctx->isPostLookTexture());
    const bool postLookClarityMode = (dehazeV5Ctx != nullptr && dehazeV5Ctx->isPostLookClarity());
    const bool postLookMode = postLookDehazeMode || postLookContrastMode || postLookTextureMode || postLookClarityMode;

    const float roiOffsetX = roiRect ? roiRect[0] : 0.0f;
    const float roiOffsetY = roiRect ? roiRect[1] : 0.0f;
    const float roiScaleX = (roiRect && roiRect[2] > 1.0e-6f) ? roiRect[2] : 1.0f;
    const float roiScaleY = (roiRect && roiRect[3] > 1.0e-6f) ? roiRect[3] : 1.0f;
    const float fullWorkW = static_cast<float>(workW) / std::max(roiScaleX, 1.0e-6f);
    const float fullWorkH = static_cast<float>(workH) / std::max(roiScaleY, 1.0e-6f);
    const float refDim = std::max(fullWorkW, fullWorkH);

    std::vector<LocalMaskGpuLayer> gpuLayers;
    std::vector<LocalMaskGpuComponent> gpuComponents;
    std::vector<LocalMaskGpuStroke> gpuStrokes;
    std::vector<LocalMaskGpuPoint> gpuPoints;
    std::vector<const RasterMaskImage*> rasterImages;
    size_t anchorCursor = 0u;
    size_t activeLayerIdx = 0u;
    int nextWeightSlot = 0;

    for (const auto& layer : options.layers) {
        if (!layer.active()) continue;
        const GpuBrushLayerPlan* lp = (brushPlan && activeLayerIdx < brushPlan->layers.size()) ? &brushPlan->layers[activeLayerIdx] : nullptr;
        ++activeLayerIdx;
        const auto& adj = layer.adjustments;
        const int wSlot = (basicV5 && (adj.dehaze != 0.0f || adj.contrast != 0.0f || adj.clarity != 0.0f || adj.texture != 0.0f) && localMaskLayerReadsPixelColor(layer))
            ? nextWeightSlot++ : -1;
        const bool hasStage6Work = !basicV5 || adj.activeIgnoringPostLookV5();
        if (postLookDehazeMode ? (adj.dehaze == 0.0f)
            : (postLookContrastMode ? (adj.contrast == 0.0f)
            : (postLookClarityMode ? (adj.clarity == 0.0f)
            : (postLookTextureMode ? (adj.texture == 0.0f) : (!hasStage6Work && wSlot < 0))))) {
            anchorCursor += layer.brushPointCount();
            continue;
        }
        LocalMaskGpuLayer gl{};
        LocalMaskGpuLayerDispatchMeta meta{};
        meta.hasStage6Work = hasStage6Work;
        meta.savedWeightSlot = wSlot;

        float wbR = 1.0f, wbG = 1.0f, wbB = 1.0f;
        computeLocalMaskWbGains(adj.temperature, adj.tint, wbR, wbG, wbB);
        gl.adjustments[0] = std::exp2(adj.exposureEv); gl.adjustments[1] = wbR;
        gl.adjustments[2] = wbG; gl.adjustments[3] = wbB;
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

        meta.hasDehaze = !postLookMode && hasStage6Work && !basicV5 && adj.dehaze != 0.0f;
        meta.hasDenoise = !postLookMode && hasStage6Work && adj.denoise > 0.0f;
        meta.hasClarity = !postLookMode && !basicV5 && hasStage6Work && adj.clarity != 0.0f;
        meta.hasTexture = !postLookMode && !basicV5 && hasStage6Work && adj.texture != 0.0f;
        meta.hasSharpening = !postLookMode && hasStage6Work && adj.sharpening != 0.0f;
        meta.hasSpatialOps = meta.hasDehaze || meta.hasDenoise || meta.hasClarity || meta.hasTexture || meta.hasSharpening;
        meta.dehazeRadius = static_cast<uint32_t>(dehazeRadius);
        meta.claritySigma = claritySigma;
        meta.clarityRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::ceil(3.0f * claritySigma))));
        meta.textureSigma = textureSigma;
        meta.textureRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::ceil(3.0f * textureSigma))));
        meta.sharpenSigma = sharpenSigma;
        meta.sharpenRadius = static_cast<uint32_t>(std::max(1, static_cast<int>(std::ceil(3.0f * sharpenSigma))));

        const bool useSavedWeightHere = postLookMode && dehazeV5Ctx->useSavedWeights && wSlot >= 0;
        const uint32_t encodedSlotP1 = useSavedWeightHere
            ? (static_cast<uint32_t>(dehazeV5Ctx->bandedWeightSlot0 ? 0 : wSlot) + 1u) : 0u;
        gl.spatialFlags = (meta.hasDehaze ? 1u : 0u) |
                          (meta.hasDenoise ? 2u : 0u) |
                          (meta.hasClarity ? 4u : 0u) |
                          (meta.hasTexture ? 8u : 0u) |
                          (meta.hasSharpening ? 16u : 0u) |
                          (encodedSlotP1 << 8u);
        gl.hasSpatialOps = meta.hasSpatialOps ? 1u : 0u;
        gl.inverted = layer.inverted ? 1u : 0u;
        gl.amountNorm = std::clamp(layer.amount * 0.01f, 0.0f, 1.0f);
        gl.componentOffset = static_cast<uint32_t>(gpuComponents.size());

        bool tightCandidate = !layer.inverted && !useSavedWeightHere, hasBoundedComp = false;
        float bboxMinX = 1.0f, bboxMinY = 1.0f, bboxMaxX = 0.0f, bboxMaxY = 0.0f;
        auto expandBbox = [&](float x0, float y0, float x1, float y1) {
            if (x1 < x0 || y1 < y0) return;
            if (!hasBoundedComp) { bboxMinX = x0; bboxMinY = y0; bboxMaxX = x1; bboxMaxY = y1; hasBoundedComp = true; }
            else { bboxMinX = std::min(bboxMinX, x0); bboxMinY = std::min(bboxMinY, y0); bboxMaxX = std::max(bboxMaxX, x1); bboxMaxY = std::max(bboxMaxY, y1); }
        };

        if (useSavedWeightHere) {
            anchorCursor += layer.brushPointCount();
        } else for (size_t ci = 0; ci < layer.components.size(); ++ci) {
            const auto& comp = layer.components[ci];
            if (!comp.enabled || comp.opacity <= 0.0f) continue;
            if (comp.inverted) tightCandidate = false;
            if (comp.kind == MaskComponentKind::Brush) {
                const size_t compPtBase = anchorCursor;
                anchorCursor += comp.brush.totalPoints();
                lmPackBrushComponentToGpu(comp, ci, compPtBase, lp, precomputedAnchors, fullWorkW, fullWorkH,
                    roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, gpuComponents, gpuStrokes, gpuPoints,
                    out.anyAutoMask, meta.directBrushPoints, lmComputeBrushStrokeBounds, expandBbox);
                continue;
            }
            LocalMaskGpuComponent gc{};
            gc.kind = static_cast<uint32_t>(comp.kind);
            gc.op = static_cast<uint32_t>(comp.op);
            gc.inverted = comp.inverted ? 1u : 0u;
            gc.opacityNorm = std::clamp(comp.opacity * 0.01f, 0.0f, 1.0f);

            switch (comp.kind) {
            case MaskComponentKind::LinearGradient: {
                tightCandidate = false;
                const float dx = comp.linear.end.x - comp.linear.start.x;
                const float dy = comp.linear.end.y - comp.linear.start.y;
                const float len2 = dx * dx + dy * dy;
                const float halfSpan = 0.5f * std::max(std::clamp(comp.linear.feather * 0.01f, 0.0f, 1.0f), 1.0e-4f);
                gc.p0[0] = comp.linear.start.x; gc.p0[1] = comp.linear.start.y; gc.p0[2] = dx; gc.p0[3] = dy;
                gc.p1[0] = (len2 > 1.0e-10f) ? (1.0f / len2) : 0.0f; gc.p1[1] = 0.5f - halfSpan;
                gc.p1[2] = 1.0f / std::max(2.0f * halfSpan, 1.0e-4f); gc.p1[3] = (len2 > 1.0e-10f) ? 1.0f : 0.0f;
                break;
            }
            case MaskComponentKind::RadialGradient: {
                const float rad = comp.radial.rotationDeg * (3.14159265358979323846f / 180.0f);
                const float cosA = std::cos(rad), sinA = std::sin(rad);
                const float rx = std::max(comp.radial.radiusX, 1.0e-4f), ry = std::max(comp.radial.radiusY, 1.0e-4f);
                const float inner = 1.0f - std::clamp(comp.radial.feather * 0.01f, 0.0f, 1.0f);
                const float midExp = std::log(0.5f) / std::log(std::clamp(comp.radial.midpoint * 0.01f, 0.05f, 0.95f));
                gc.p0[0] = comp.radial.center.x; gc.p0[1] = comp.radial.center.y;
                gc.p0[2] = 1.0f / rx; gc.p0[3] = 1.0f / ry;
                gc.p1[0] = cosA; gc.p1[1] = sinA; gc.p1[2] = inner; gc.p1[3] = midExp;
                gc.p2[0] = 1.0f / std::max(1.0f - inner, 1.0e-4f);
                const float hx = std::sqrt(rx * rx * cosA * cosA + ry * ry * sinA * sinA) + 1.0e-4f;
                const float hy = std::sqrt(rx * rx * sinA * sinA + ry * ry * cosA * cosA) + 1.0e-4f;
                expandBbox(comp.radial.center.x - hx, comp.radial.center.y - hy,
                           comp.radial.center.x + hx, comp.radial.center.y + hy);
                break;
            }
            case MaskComponentKind::Brush:
                break;
            case MaskComponentKind::LuminanceRange: {
                tightCandidate = false;
                const float low = comp.luminanceRange.low, high = comp.luminanceRange.high;
                const float lowF = comp.luminanceRange.lowFeather, highF = comp.luminanceRange.highFeather;
                const float loE0 = std::max(0.0f, low - lowF), hiE1 = std::min(1.0f, high + highF);
                gc.p0[0] = low; gc.p0[1] = high; gc.p0[2] = lowF; gc.p0[3] = highF;
                gc.p1[0] = loE0; gc.p1[1] = (lowF > 0.0f && low > loE0) ? (1.0f / (low - loE0)) : 0.0f;
                gc.p1[2] = high; gc.p1[3] = (highF > 0.0f && hiE1 > high) ? (1.0f / (hiE1 - high)) : 0.0f;
                break;
            }
            case MaskComponentKind::ColorRange: {
                tightCandidate = false;
                const float rangeScale = 0.25f + 1.50f * (comp.colorRange.range * 0.01f);
                const float hueHalf = std::max(4.0f, (5.0f + 0.55f * comp.colorRange.hueRange) * rangeScale);
                const float satHalf = std::max(0.05f, (0.08f + 0.44f * (comp.colorRange.satRange * 0.01f)) * rangeScale);
                const float lumHalf = std::max(0.05f, (0.08f + 0.44f * (comp.colorRange.lumRange * 0.01f)) * rangeScale);
                gc.p0[0] = comp.colorRange.srcHue; gc.p0[1] = comp.colorRange.srcSaturation;
                gc.p0[2] = comp.colorRange.srcLuminance; gc.p0[3] = 1.0f / hueHalf;
                gc.p1[0] = 1.0f / satHalf; gc.p1[1] = 1.0f / lumHalf;
                break;
            }
            case MaskComponentKind::LowSatProtect: {
                tightCandidate = false;
                gc.p0[0] = comp.lowSatProtect.threshold;
                gc.p0[1] = 1.0f / std::max(comp.lowSatProtect.feather, 1.0e-4f);
                gc.p0[2] = std::clamp(comp.lowSatProtect.strength * 0.01f, 0.0f, 1.0f);
                break;
            }
            case MaskComponentKind::Raster: {
                const RasterMaskImage& image = *comp.raster.image;
                gc.strokeOffset = static_cast<uint32_t>(rasterImages.size());  // 布局确定后改写为字偏移
                gc.rasterWidth = image.gridWidth; gc.rasterHeight = image.gridHeight;
                std::copy_n(image.origin, 2, gc.p0); std::copy_n(image.scale, 2, gc.p0 + 2);
                std::copy_n(image.area, 4, gc.p1);
                expandBbox(image.bounds[0], image.bounds[1], image.bounds[2], image.bounds[3]);
                rasterImages.push_back(&image);
                break;
            }
            }
            gpuComponents.push_back(gc);
        }

        gl.componentCount = static_cast<uint32_t>(gpuComponents.size()) - gl.componentOffset;
        // 不能收紧时沿用 LocalMaskGpuLayer 默认的整幅范围；没有可限定的组件时 bboxMin/Max 保持初值，即空盒。
        if (tightCandidate) {
            gl.tightBboxValid = 1u;
            gl.bbox[0] = bboxMinX;
            gl.bbox[1] = bboxMinY;
            gl.bbox[2] = bboxMaxX;
            gl.bbox[3] = bboxMaxY;
        }

        if (meta.hasSpatialOps) {
            out.anySpatialOps = true;
        }
        gpuLayers.push_back(gl);
        out.layers.push_back(meta);
    }

    if (gpuLayers.empty()) {
        return false;
    }

    LocalMaskGpuHeader hdr{};
    hdr.invWorkWidth = 1.0f / static_cast<float>(std::max(workW, 1));
    hdr.invWorkHeight = 1.0f / static_cast<float>(std::max(workH, 1));
    hdr.sxScale = fullWorkW / std::max(refDim, 1.0f);
    hdr.syScale = fullWorkH / std::max(refDim, 1.0f);
    hdr.roiRect[0] = roiOffsetX;
    hdr.roiRect[1] = roiOffsetY;
    hdr.roiRect[2] = roiScaleX;
    hdr.roiRect[3] = roiScaleY;
    hdr.layerCount = static_cast<uint32_t>(gpuLayers.size());
    hdr.layersWordOffset = kLocalMaskGpuHeaderWords;
    hdr.componentsWordOffset = hdr.layersWordOffset + hdr.layerCount * kLocalMaskGpuLayerWords;
    hdr.strokesWordOffset = hdr.componentsWordOffset +
        static_cast<uint32_t>(gpuComponents.size()) * kLocalMaskGpuComponentWords;
    hdr.pointsWordOffset = hdr.strokesWordOffset +
        static_cast<uint32_t>(gpuStrokes.size()) * kLocalMaskGpuStrokeWords;
    hdr.totalWords = hdr.pointsWordOffset +
        static_cast<uint32_t>(gpuPoints.size()) * kLocalMaskGpuPointWords;
    for (auto& c : gpuComponents) {
        if (c.kind == static_cast<uint32_t>(MaskComponentKind::Raster)) {
            const size_t rasterWords = rasterImages[c.strokeOffset]->packedWordCount();
            c.strokeOffset = hdr.totalWords;
            hdr.totalWords += static_cast<uint32_t>(rasterWords);
        }
    }
    hdr.totalPoints = static_cast<uint32_t>(gpuPoints.size());
    const bool hasBasicFieldFlag = !postLookMode && basicV5 && basicV5Ctx != nullptr && basicV5Ctx->hasField();
    hdr.flags = (out.anyAutoMask ? 1u : 0u) | (out.anySpatialOps ? 2u : 0u) |
        (unbounded ? 4u : 0u) | (basicV5 ? 8u : 0u) |
        ((hasBasicFieldFlag && basicV5Ctx->displayInput) ? 16u : 0u) | (hasBasicFieldFlag ? 32u : 0u) |
        (postLookMode ? (((static_cast<uint32_t>(dehazeV5Ctx->targetGamut) & 3u) << 7u) |
                         (postLookTextureMode ? 4096u : (postLookClarityMode ? 8192u : (postLookContrastMode ? 1024u : 2048u)))) : 0u);

    out.totalPoints = hdr.totalPoints;
    out.savedWeightLayerCount = static_cast<uint32_t>(nextWeightSlot);
    out.words.reserve(hdr.totalWords);
    lmAppendStructWords(hdr, out.words);
    for (const auto& l : gpuLayers) lmAppendStructWords(l, out.words);
    for (const auto& c : gpuComponents) lmAppendStructWords(c, out.words);
    for (const auto& s : gpuStrokes) lmAppendStructWords(s, out.words);
    for (const auto& p : gpuPoints) lmAppendStructWords(p, out.words);

    uint64_t h = 14695981039346656037ULL;
    for (uint32_t w : out.words) {
        h ^= static_cast<uint64_t>(w);
        h *= 1099511628211ULL;
    }
    for (const RasterMaskImage* image : rasterImages) {
        h = (h ^ image->contentHash) * 1099511628211ULL;
        image->appendPackedWords(out.words);
    }
    if (brushPlan) {
        h = (h ^ brushPlan->prefixCacheKeyHash) * 1099511628211ULL;
    }
    out.descriptorHash = h;
    return true;
}

// Cross-backend local masks shader body.
// Callers define before pasting this body:
//   LM_FN, LM_V2, LM_V3, LM_V4, LM_V2C(x,y), LM_V3C(x,y,z), LM_V4C(x,y,z,w),
//   LM_LERP(a,b,t), LM_DESC_U(idx), LM_DESC_F(idx),
//   LM_CTX_DECL, LM_CTX_ARG,
//   LM_SRC_LOAD(ix, iy), LM_AUX_LOAD(ix, iy)
inline std::string photoLocalMasksShaderBody(ShaderDialect dialect = ShaderDialect::Glsl) {
    std::string out;
    out.reserve(28000);
    out.append(R"lm(
LM_FN float lmClamp01(float x) {
    return clamp(x, 0.0, 1.0);
}
LM_FN LM_V3 lmClamp01_v3(LM_V3 v) {
    return clamp(v, LM_V3C(0.0, 0.0, 0.0), LM_V3C(1.0, 1.0, 1.0));
}
LM_FN float lmSmoothstep01(float t) {
    float c = clamp(t, 0.0, 1.0);
    return c * c * (3.0 - 2.0 * c);
}
LM_FN float lmExtLinearToSrgbScalar(float x) {
    return (x <= 0.0031308) ? (12.92 * x) : (1.055 * pow(max(x, 0.0031308), 1.0 / 2.4) - 0.055);
}
LM_FN float lmExtSrgbToLinearScalar(float v) {
    return (v <= 0.04045) ? (v / 12.92) : pow(max((v + 0.055) / 1.055, 0.04045 / 12.92 + 0.0001), 2.4);
}
LM_FN LM_V3 lmExtLinearToSrgb(LM_V3 c) {
    return LM_V3C(lmExtLinearToSrgbScalar(c.x), lmExtLinearToSrgbScalar(c.y), lmExtLinearToSrgbScalar(c.z));
}
LM_FN LM_V3 lmExtSrgbToLinear(LM_V3 c) {
    return LM_V3C(lmExtSrgbToLinearScalar(c.x), lmExtSrgbToLinearScalar(c.y), lmExtSrgbToLinearScalar(c.z));
}
LM_FN float lmRec709Luma(LM_V3 c) {
    return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z;
}
LM_FN float lmWrapHue360(float h) {
    float w = h - 360.0 * floor(h / 360.0);
    if (w < 0.0) w += 360.0;
    if (w >= 360.0) w -= 360.0;
    return w;
}
LM_FN LM_V3 lmRgbToHsb(LM_V3 rgb) {
    float r = lmClamp01(rgb.x);
    float g = lmClamp01(rgb.y);
    float b = lmClamp01(rgb.z);
    float maxC = max(r, max(g, b));
    float minC = min(r, min(g, b));
    float delta = maxC - minC;
    float bright = maxC;
    float sat = (maxC <= 0.0) ? 0.0 : (delta / maxC);
    float hue = 0.0;
    if (delta > 1.0e-6) {
        float seg = 0.0;
        if (maxC == r) {
            seg = (g - b) / delta + ((g < b) ? 6.0 : 0.0);
        } else if (maxC == g) {
            seg = (b - r) / delta + 2.0;
        } else {
            seg = (r - g) / delta + 4.0;
        }
        hue = lmWrapHue360(seg * 60.0);
    }
    return LM_V3C(hue, sat, bright);
}
LM_FN LM_V3 lmRgbToHsl(LM_V3 rgb) {
    float r = lmClamp01(rgb.x);
    float g = lmClamp01(rgb.y);
    float b = lmClamp01(rgb.z);
    float mx = max(r, max(g, b));
    float mn = min(r, min(g, b));
    float d = mx - mn;
    float l = 0.5 * (mx + mn);
    float s = (d <= 1.0e-6) ? 0.0 : (d / max(1.0 - abs(2.0 * l - 1.0), 1.0e-6));
    float h = 0.0;
    if (d > 1.0e-6) {
        float seg = 0.0;
        if (mx == r) {
            seg = (g - b) / d + ((g < b) ? 6.0 : 0.0);
        } else if (mx == g) {
            seg = (b - r) / d + 2.0;
        } else {
            seg = (r - g) / d + 4.0;
        }
        h = lmWrapHue360(seg * 60.0);
    }
    return LM_V3C(h, clamp(s, 0.0, 1.0), clamp(l, 0.0, 1.0));
}
LM_FN LM_V3 lmHslToRgb(LM_V3 hsl) {
    float h = lmWrapHue360(hsl.x);
    float s = lmClamp01(hsl.y);
    float l = lmClamp01(hsl.z);
    float C = (1.0 - abs(2.0 * l - 1.0)) * s;
    float hp = h / 60.0;
    float hMod2 = hp - 2.0 * floor(hp * 0.5);
    float X = C * (1.0 - abs(hMod2 - 1.0));
    float m = l - 0.5 * C;
    LM_V3 rgb1 = LM_V3C(0.0, 0.0, 0.0);
    if (hp < 1.0) rgb1 = LM_V3C(C, X, 0.0);
    else if (hp < 2.0) rgb1 = LM_V3C(X, C, 0.0);
    else if (hp < 3.0) rgb1 = LM_V3C(0.0, C, X);
    else if (hp < 4.0) rgb1 = LM_V3C(0.0, X, C);
    else if (hp < 5.0) rgb1 = LM_V3C(X, 0.0, C);
    else rgb1 = LM_V3C(C, 0.0, X);
    return lmClamp01_v3(LM_V3C(rgb1.x + m, rgb1.y + m, rgb1.z + m));
}
LM_FN float lmHsShadows(float value, float shadows) {
    if (shadows == 0.0) return value;
    float t = clamp(shadows, -1.0, 1.0);
    float gamma = (t > 0.0) ? (1.0 - t * 0.5) : (1.0 + (-t) * 0.5);
    return pow(max(clamp(value, 0.0, 1.0), 1.0e-7), gamma) * (value > 0.0 ? 1.0 : 0.0);
}
LM_FN float lmHsHighlights(float value, float highlights) {
    if (highlights == 0.0) return value;
    float t = clamp(highlights, -1.0, 1.0);
    float inv = 1.0 - clamp(value, 0.0, 1.0);
    float gamma = (t > 0.0) ? (1.0 - t * 0.5) : (1.0 + (-t) * 0.5);
    float p = (inv > 0.0) ? pow(inv, gamma) : 0.0;
    return 1.0 - p;
}
LM_FN LM_V3 lmApplyHighlightsShadows(LM_V3 pixel, float highlights, float shadows) {
    if (highlights == 0.0 && shadows == 0.0) return pixel;
    float luminance = lmRec709Luma(pixel);
    float adjusted = lmHsHighlights(lmHsShadows(luminance, shadows), highlights);
    if (luminance > 0.0) {
        float ratio = adjusted / luminance;
        return LM_V3C(pixel.x * ratio, pixel.y * ratio, pixel.z * ratio);
    }
    return LM_V3C(adjusted, adjusted, adjusted);
}
LM_FN LM_V3 lmApplyBlackWhite(LM_V3 pixel, float blackPoint, float whitePoint) {
    if (blackPoint == 0.0 && whitePoint == 0.0) return pixel;
    float y = lmRec709Luma(pixel);
    float bT = clamp(y * 2.85714286, 0.0, 1.0);
    float bSmooth = bT * bT * (3.0 - 2.0 * bT);
    float wT = clamp((y - 0.65) * 2.85714286, 0.0, 1.0);
    float wSmooth = wT * wT * (3.0 - 2.0 * wT);
    float offset = 0.20 * (blackPoint * (1.0 - bSmooth) + whitePoint * wSmooth);
    return lmClamp01_v3(LM_V3C(pixel.x + offset, pixel.y + offset, pixel.z + offset));
}
LM_FN float lmPchipSegment(float x, float x0, float invDx, float y0, float y1, float m0, float m1) {
    float t = clamp((x - x0) * invDx, 0.0, 1.0);
    float u = 1.0 - t;
    float y = (1.0 + 2.0 * t) * u * u * y0 + t * u * u * m0
        + t * t * (3.0 - 2.0 * t) * y1 - t * t * u * m1;
    return clamp(y, y0, y1);
}
LM_FN float lmEvalLayerCurveScalar(uint layerBase, uint curveCount, float v LM_CTX_DECL) {
    float x = lmClamp01(v);
    float xFirst = LM_DESC_F(layerBase + 24u), yFirst = LM_DESC_F(layerBase + 26u);
    uint lastBase = layerBase + 24u + (curveCount - 1u) * 4u;
    float xLast = LM_DESC_F(lastBase + 1u), yLast = LM_DESC_F(lastBase + 3u);
    float outY = x;
    if (x <= xFirst) {
        outY = yFirst;
    } else if (x >= xLast) {
        outY = yLast;
    } else {
        bool matched = false;
        for (uint i = 0u; i < curveCount; ++i) {
            uint rOff = layerBase + 24u + i * 4u;
            float x0 = LM_DESC_F(rOff + 0u), x1 = LM_DESC_F(rOff + 1u);
            if (!matched && (x <= x1 || (i + 1u) == curveCount)) {
                uint tOff = layerBase + 152u + i * 4u;
                outY = lmPchipSegment(x, x0, LM_DESC_F(tOff + 2u), LM_DESC_F(rOff + 2u),
                    LM_DESC_F(rOff + 3u), LM_DESC_F(tOff + 0u), LM_DESC_F(tOff + 1u));
                matched = true;
            }
        }
    }
    return outY;
}
)lm");
    out.append(basicContrastV5ColorShader("lm", "LM_FN ", "LM_V3", true));
    out.append(localMaskBasicToneV5Shader(dialect));
    out.append(localMaskDehazeV5ShaderSnippet());
    out.append(R"lm(
LM_FN LM_V2 lmSampleBasicToneField(float u, float v, uint fw, uint fh LM_CTX_DECL) {
    float fx = clamp(u * float(fw) - 0.5, 0.0, float(fw - 1u));
    float fy = clamp(v * float(fh) - 0.5, 0.0, float(fh - 1u));
    uint x0 = uint(floor(fx));
    uint y0 = uint(floor(fy));
    uint x1 = min(x0 + 1u, fw - 1u);
    uint y1 = min(y0 + 1u, fh - 1u);
    float tx = fx - float(x0);
    float ty = fy - float(y0);
    LM_V2 v00 = LM_BASIC_FIELD_SI(y0 * fw + x0);
    LM_V2 v10 = LM_BASIC_FIELD_SI(y0 * fw + x1);
    LM_V2 v01 = LM_BASIC_FIELD_SI(y1 * fw + x0);
    LM_V2 v11 = LM_BASIC_FIELD_SI(y1 * fw + x1);
    return LM_LERP(LM_LERP(v00, v10, tx), LM_LERP(v01, v11, tx), ty);
}
LM_FN LM_V3 lmApplyLayerBasicToneV5(LM_V3 expLin, uint layerBase, float u, float v LM_CTX_DECL) {
    uint flags = LM_DESC_U(15u);
    if ((flags & 32u) == 0u) return expLin;
    uint dims = LM_DESC_U(layerBase + 299u);
    if (dims == 0u) return expLin;
    uint fw = dims & 65535u;
    uint fh = dims >> 16u;
    LM_V2 si = lmSampleBasicToneField(u, v, fw, fh LM_CTX_ARG);
    return lmApplyBasicToneV5(expLin, si.x, si.y,
        LM_DESC_F(layerBase + 292u), LM_DESC_F(layerBase + 293u), LM_DESC_F(layerBase + 294u),
        LM_DESC_F(layerBase + 295u), LM_DESC_F(layerBase + 296u), LM_DESC_F(layerBase + 297u),
        LM_DESC_F(layerBase + 298u), (flags & 16u) != 0u);
}
LM_FN LM_V3 lmApplyToneAndColorPostDehaze(LM_V3 s, uint layerBase LM_CTX_DECL) {
    float highlights = LM_DESC_F(layerBase + 5u);
    float shadows = LM_DESC_F(layerBase + 6u);
    float whitePoint = LM_DESC_F(layerBase + 7u);
    float blackPoint = LM_DESC_F(layerBase + 8u);
    float contrast = LM_DESC_F(layerBase + 9u);
    float hueShift = LM_DESC_F(layerBase + 11u);
    float saturation = LM_DESC_F(layerBase + 12u);
    uint curveCount = LM_DESC_U(layerBase + 284u);

    if (LM_DESC_U(layerBase + 299u) == 0u) s = lmApplyHighlightsShadows(s, highlights, shadows);
    s = lmClamp01_v3(s);
    s = lmApplyBlackWhite(s, blackPoint, whitePoint);
    if (contrast != 0.0 && (LM_DESC_U(15u) & 8u) == 0u) {
        float cf = 1.0 + contrast * 0.6;
        s = lmClamp01_v3(LM_V3C((s.x - 0.5) * cf + 0.5, (s.y - 0.5) * cf + 0.5, (s.z - 0.5) * cf + 0.5));
    }
    if (curveCount > 0u) {
        s = LM_V3C(
            lmEvalLayerCurveScalar(layerBase, curveCount, s.x LM_CTX_ARG),
            lmEvalLayerCurveScalar(layerBase, curveCount, s.y LM_CTX_ARG),
            lmEvalLayerCurveScalar(layerBase, curveCount, s.z LM_CTX_ARG));
    }
    if (hueShift != 0.0 || saturation != 0.0) {
        LM_V3 hsl = lmRgbToHsl(s);
        hsl.x = lmWrapHue360(hsl.x + hueShift);
        hsl.y = lmClamp01(hsl.y * (1.0 + saturation));
        s = lmHslToRgb(hsl);
    }
    return s;
}
)lm");
    out.append(R"lm(
LM_FN float lmRasterTexel(uint wordOffset, uint w, uint h, int x, int y LM_CTX_DECL) {
    uint idx = uint(clamp(y, 0, int(h) - 1)) * w + uint(clamp(x, 0, int(w) - 1));
    return float((LM_DESC_U(wordOffset + (idx >> 2u)) >> ((idx & 3u) * 8u)) & 255u);
}
LM_FN float lmSampleRasterMask(uint compBase, float u, float v LM_CTX_DECL) {
    if (!(u >= LM_DESC_F(compBase + 12u) && u <= LM_DESC_F(compBase + 14u) &&
          v >= LM_DESC_F(compBase + 13u) && v <= LM_DESC_F(compBase + 15u))) return 0.0;
    uint wordOffset = LM_DESC_U(compBase + 5u), w = LM_DESC_U(compBase + 6u), h = LM_DESC_U(compBase + 7u);
    float x = (u - LM_DESC_F(compBase + 8u)) * LM_DESC_F(compBase + 10u) - 0.5;
    float y = (v - LM_DESC_F(compBase + 9u)) * LM_DESC_F(compBase + 11u) - 0.5;
    int ix = int(floor(x)), iy = int(floor(y));
    float tx = x - floor(x), ty = y - floor(y);
    float top = lmRasterTexel(wordOffset, w, h, ix, iy LM_CTX_ARG) * (1.0 - tx) + lmRasterTexel(wordOffset, w, h, ix + 1, iy LM_CTX_ARG) * tx;
    float bottom = lmRasterTexel(wordOffset, w, h, ix, iy + 1 LM_CTX_ARG) * (1.0 - tx) + lmRasterTexel(wordOffset, w, h, ix + 1, iy + 1 LM_CTX_ARG) * tx;
    return (top * (1.0 - ty) + bottom * ty) / 255.0;
}
LM_FN float lmEvalComponentWeight(
    uint compBase, int ix, int iy, float u, float v, float scaleX, float scaleY,
    LM_V3 srgb01, float luma, LM_V3 hsb, uint strokesWordOffset, uint pointsWordOffset LM_CTX_DECL
) {
    uint kind = LM_DESC_U(compBase + 0u);
    float outW = 0.0;
    if (kind == 0u) {
        float sx = LM_DESC_F(compBase + 8u);
        float sy = LM_DESC_F(compBase + 9u);
        float dx = LM_DESC_F(compBase + 10u);
        float dy = LM_DESC_F(compBase + 11u);
        float invLen2 = LM_DESC_F(compBase + 12u);
        float e0 = LM_DESC_F(compBase + 13u);
        float invSpan = LM_DESC_F(compBase + 14u);
        float valid = LM_DESC_F(compBase + 15u);
        float t = ((u - sx) * dx + (v - sy) * dy) * invLen2;
        outW = valid * (1.0 - lmSmoothstep01((t - e0) * invSpan));
    } else if (kind == 1u) {
        float cx = LM_DESC_F(compBase + 8u);
        float cy = LM_DESC_F(compBase + 9u);
        float invRadX = LM_DESC_F(compBase + 10u);
        float invRadY = LM_DESC_F(compBase + 11u);
        float cosA = LM_DESC_F(compBase + 12u);
        float sinA = LM_DESC_F(compBase + 13u);
        float inner = LM_DESC_F(compBase + 14u);
        float midExp = LM_DESC_F(compBase + 15u);
        float invSpan = LM_DESC_F(compBase + 16u);
        float dx = u - cx;
        float dy = v - cy;
        float ux = (dx * cosA + dy * sinA) * invRadX;
        float uy = (-dx * sinA + dy * cosA) * invRadY;
        float d = sqrt(ux * ux + uy * uy);
        float t = clamp((d - inner) * invSpan, 0.0, 1.0);
        float tMid = (t > 0.0) ? pow(t, midExp) : 0.0;
        float wFall = 0.5 * (1.0 + cos(3.1415926535897932 * tMid));
        outW = (d >= 1.0) ? 0.0 : ((d <= inner) ? 1.0 : wFall);
    } else if (kind == 2u) {
        uint strokeCount = LM_DESC_U(compBase + 3u), strokeOffset = LM_DESC_U(compBase + 5u);
        float px = u * scaleX, py = v * scaleY, brushAlpha = 0.0;
        uint preOff = LM_DESC_U(compBase + 6u), preW = LM_DESC_U(compBase + 7u);
        if (preW != 0u) {
            int bx0 = int(LM_DESC_U(compBase + 8u)), by0 = int(LM_DESC_U(compBase + 9u));
            int bx1 = int(LM_DESC_U(compBase + 10u)), by1 = int(LM_DESC_U(compBase + 11u));
            if (ix >= bx0 && ix < bx1 && iy >= by0 && iy < by1) {
                brushAlpha = LM_PREFIX_LOAD(preOff + uint(iy - by0) * preW + uint(ix - bx0));
            }
        }
        for (uint si = 0u; si < strokeCount; ++si) {
            uint sBase = strokesWordOffset + (strokeOffset + si) * 16u;
            float bx0 = LM_DESC_F(sBase + 8u), by0 = LM_DESC_F(sBase + 9u);
            float bx1 = LM_DESC_F(sBase + 10u), by1 = LM_DESC_F(sBase + 11u);
            uint ptCount = LM_DESC_U(sBase + 7u);
            if (ptCount > 0u && u >= bx0 && u <= bx1 && v >= by0 && v <= by1) {
                float invRadius = LM_DESC_F(sBase + 0u), inner = LM_DESC_F(sBase + 1u);
                float flowNorm = LM_DESC_F(sBase + 2u), densityNorm = LM_DESC_F(sBase + 3u);
                uint isErase = LM_DESC_U(sBase + 4u), autoMask = LM_DESC_U(sBase + 5u);
                uint ptOffset = LM_DESC_U(sBase + 6u);
                float invSpan = LM_DESC_F(sBase + 12u), strokeMax = 0.0;
                float radius = 1.0 / max(invRadius, 1.0e-6), cutoff2 = radius * radius * 1.0001, minD2 = cutoff2;
                uint segCount = (ptCount > 1u) ? (ptCount - 1u) : 1u;
                for (uint pi = 0u; pi < segCount; ++pi) {
                    uint p0Base = pointsWordOffset + (ptOffset + pi) * 8u;
                    uint p1Base = (ptCount > 1u) ? (p0Base + 8u) : p0Base;
                    float ax = LM_DESC_F(p0Base + 0u) * scaleX, ay = LM_DESC_F(p0Base + 1u) * scaleY;
                    float bx = LM_DESC_F(p1Base + 0u) * scaleX, by = LM_DESC_F(p1Base + 1u) * scaleY;
                    if (px >= min(ax, bx) - radius && px <= max(ax, bx) + radius &&
                        py >= min(ay, by) - radius && py <= max(ay, by) + radius) {
                        float abx = bx - ax, aby = by - ay, ab2 = abx * abx + aby * aby;
                        float tSeg = (ab2 > 1.0e-12) ? clamp(((px - ax) * abx + (py - ay) * aby) / ab2, 0.0, 1.0) : 0.0;
                        float dx = px - (ax + tSeg * abx), dy = py - (ay + tSeg * aby);
                        float d2 = dx * dx + dy * dy;
                        if (autoMask == 0u) {
                            minD2 = min(minD2, d2);
                        } else if (d2 < cutoff2) {
                            float dNorm = sqrt(d2) * invRadius;
                            if (dNorm < 1.0) {
                                float tF = clamp((dNorm - inner) * invSpan, 0.0, 1.0);
                                float wSpat = (dNorm <= inner) ? 1.0 : 0.5 * (1.0 + cos(3.1415926535897932 * tF));
                                LM_V3 a0 = LM_V3C(LM_DESC_F(p0Base + 2u), LM_DESC_F(p0Base + 3u), LM_DESC_F(p0Base + 4u));
                                LM_V3 a1 = LM_V3C(LM_DESC_F(p1Base + 2u), LM_DESC_F(p1Base + 3u), LM_DESC_F(p1Base + 4u));
                                LM_V3 dc = srgb01 - LM_LERP(a0, a1, tSeg);
                                float dL = luma - LM_LERP(LM_DESC_F(p0Base + 5u), LM_DESC_F(p1Base + 5u), tSeg);
                                float wEdge = exp(-(0.5 * dot(dc, dc) + 0.5 * dL * dL) * 25.51020408);
                                strokeMax = max(strokeMax, wSpat * wEdge);
                            }
                        }
                    }
                }
                if (autoMask == 0u && minD2 < cutoff2) {
                    float dNorm = sqrt(minD2) * invRadius;
                    if (dNorm < 1.0) {
                        float tF = clamp((dNorm - inner) * invSpan, 0.0, 1.0);
                        strokeMax = (dNorm <= inner) ? 1.0 : 0.5 * (1.0 + cos(3.1415926535897932 * tF));
                    }
                }
                float strokeVal = min(densityNorm, clamp(strokeMax * flowNorm * densityNorm, 0.0, 1.0));
                brushAlpha = (isErase == 0u) ? (1.0 - (1.0 - brushAlpha) * (1.0 - strokeVal)) : (brushAlpha * (1.0 - strokeVal));
            }
        }
        outW = clamp(brushAlpha, 0.0, 1.0);
    } else if (kind == 3u) {
        float low = LM_DESC_F(compBase + 8u);
        float high = LM_DESC_F(compBase + 9u);
        float lowF = LM_DESC_F(compBase + 10u);
        float highF = LM_DESC_F(compBase + 11u);
        float loE0 = LM_DESC_F(compBase + 12u);
        float loInv = LM_DESC_F(compBase + 13u);
        float hiE0 = LM_DESC_F(compBase + 14u);
        float hiInv = LM_DESC_F(compBase + 15u);
        float lo = (low <= 0.0) ? 1.0 : ((lowF <= 0.0 || loInv <= 0.0) ? (luma >= low ? 1.0 : 0.0) : lmSmoothstep01((luma - loE0) * loInv));
        float hi = (high >= 1.0) ? 1.0 : ((highF <= 0.0 || hiInv <= 0.0) ? (luma <= high ? 1.0 : 0.0) : (1.0 - lmSmoothstep01((luma - hiE0) * hiInv)));
        outW = clamp(lo * hi, 0.0, 1.0);
    } else if (kind == 4u) {
        float srcHue = LM_DESC_F(compBase + 8u);
        float srcSat = LM_DESC_F(compBase + 9u);
        float srcLum = LM_DESC_F(compBase + 10u);
        float invHueHalf = LM_DESC_F(compBase + 11u);
        float invSatHalf = LM_DESC_F(compBase + 12u);
        float invLumHalf = LM_DESC_F(compBase + 13u);
        float dh = abs(hsb.x - srcHue);
        if (dh > 180.0) dh = 360.0 - dh;
        float nh = min(1.0, dh * invHueHalf);
        float ns = min(1.0, abs(hsb.y - srcSat) * invSatHalf);
        float nl = min(1.0, abs(hsb.z - srcLum) * invLumHalf);
        float d = min(1.0, sqrt(nh * nh + ns * ns + nl * nl));
        outW = 1.0 - d * d * (3.0 - 2.0 * d);
    } else if (kind == 6u) {
        outW = lmSampleRasterMask(compBase, u, v LM_CTX_ARG);
    } else {
        float threshold = LM_DESC_F(compBase + 8u);
        float invFeather = LM_DESC_F(compBase + 9u);
        float strengthNorm = LM_DESC_F(compBase + 10u);
        float rawProt = (threshold >= 1.0) ? 1.0 : (1.0 - lmSmoothstep01((hsb.y - threshold) * invFeather));
        outW = clamp(rawProt * strengthNorm, 0.0, 1.0);
    }
    return outW;
}
)lm");
    out.append(R"lm(
LM_FN float lmEvalLayerWeight(
    uint layerIndex, int ix, int iy, float u, float v, LM_V3 baseLinearRgb LM_CTX_DECL
) {
    float scaleX = LM_DESC_F(2u);
    float scaleY = LM_DESC_F(3u);

    uint layersWordOffset = LM_DESC_U(9u);
    uint componentsWordOffset = LM_DESC_U(10u);
    uint strokesWordOffset = LM_DESC_U(11u);
    uint pointsWordOffset = LM_DESC_U(12u);

    uint layerBase = layersWordOffset + layerIndex * 300u;
    uint tightValid = LM_DESC_U(layerBase + 285u);
    bool inTight = true;
    if (tightValid != 0u) {
        float bx0 = LM_DESC_F(layerBase + 288u), by0 = LM_DESC_F(layerBase + 289u);
        float bx1 = LM_DESC_F(layerBase + 290u), by1 = LM_DESC_F(layerBase + 291u);
        inTight = (u >= bx0 && u <= bx1 && v >= by0 && v <= by1);
    }

    float outWeight = 0.0;
    if (inTight) {
        LM_V3 srgb01 = ((LM_DESC_U(15u) & 64u) != 0u) ? lmClamp01_v3(baseLinearRgb) : lmClamp01_v3(lmExtLinearToSrgb(baseLinearRgb));
        float luma = lmRec709Luma(srgb01);
        LM_V3 hsb = lmRgbToHsb(srgb01);

        uint compOffset = LM_DESC_U(layerBase + 280u), compCount = LM_DESC_U(layerBase + 281u);
        uint layerInv = LM_DESC_U(layerBase + 282u);
        float amountNorm = LM_DESC_F(layerBase + 286u);

        float layerAlpha = 0.0;
        bool hasFirst = false;
        for (uint ci = 0u; ci < compCount; ++ci) {
            uint cBase = componentsWordOffset + (compOffset + ci) * 20u;
            float rawW = lmEvalComponentWeight(
                cBase, ix, iy, u, v, scaleX, scaleY, srgb01, luma, hsb, strokesWordOffset, pointsWordOffset LM_CTX_ARG);
            if (LM_DESC_U(cBase + 2u) != 0u) rawW = 1.0 - rawW;
            float cw = clamp(rawW * LM_DESC_F(cBase + 4u), 0.0, 1.0);
            uint op = LM_DESC_U(cBase + 1u);
            if (!hasFirst) {
                layerAlpha = (op == 1u) ? 0.0 : cw;
                hasFirst = true;
            } else if (op == 0u) {
                layerAlpha = 1.0 - (1.0 - layerAlpha) * (1.0 - cw);
            } else if (op == 1u) {
                layerAlpha = layerAlpha * (1.0 - cw);
            } else {
                layerAlpha = layerAlpha * cw;
            }
        }
        if (!hasFirst) {
            outWeight = (layerInv != 0u) ? amountNorm : 0.0;
        } else {
            if (layerInv != 0u) layerAlpha = 1.0 - layerAlpha;
            outWeight = clamp(layerAlpha * amountNorm, 0.0, 1.0);
        }
    }
    return outWeight;
}
LM_FN LM_V3 lmCombinedLayerPixel(
    int x,
    int y,
    uint width,
    uint height,
    uint layerIndex,
    uint passMode
    LM_CTX_DECL
) {
    LM_V3 baseLin = LM_SRC_LOAD(x, y);
    uint layerBase = LM_DESC_U(9u) + layerIndex * 300u;
    float u = LM_DESC_F(4u) + (float(x) + 0.5) * LM_DESC_F(0u) * LM_DESC_F(6u);
    float v = LM_DESC_F(5u) + (float(y) + 0.5) * LM_DESC_F(1u) * LM_DESC_F(7u);
    uint wSlotP1 = (passMode == 7u || passMode == 8u || passMode == 10u || passMode == 11u) ? (LM_DESC_U(layerBase + 287u) >> 8u) : 0u;
    float finalW = (passMode == 1u) ? 1.0
        : ((wSlotP1 != 0u) ? LM_SAVED_WEIGHT_LOAD((wSlotP1 - 1u) * (width * height) + uint(y) * width + uint(x))
                           : lmEvalLayerWeight(layerIndex, x, y, u, v, baseLin LM_CTX_ARG));
    if (passMode == 9u) return LM_V3C(finalW, 0.0, 0.0);
    if (!(finalW > 1.0e-6)) return baseLin;
    if (passMode == 7u || passMode == 10u || passMode == 11u)
        return lmApplyLayerV5Post(baseLin, layerBase, x, y, u, v, finalW, passMode LM_CTX_ARG);
    if (passMode == 8u) {
        uint tgtGamut = (LM_DESC_U(15u) >> 7u) & 3u;
        LM_V3 cOut = lmBasicContrastV5Color(baseLin, LM_DESC_F(layerBase + 21u), LM_DESC_F(layerBase + 22u), tgtGamut);
        return LM_LERP(baseLin, cOut, finalW);
    }
    float expMul = LM_DESC_F(layerBase + 0u);
    LM_V3 wbGain = LM_V3C(LM_DESC_F(layerBase + 1u), LM_DESC_F(layerBase + 2u), LM_DESC_F(layerBase + 3u));
    LM_V3 expLin = LM_V3C(baseLin.x * expMul * wbGain.x, baseLin.y * expMul * wbGain.y, baseLin.z * expMul * wbGain.z);
    expLin = lmApplyLayerBasicToneV5(expLin, layerBase, u, v LM_CTX_ARG);
    LM_V3 extS = lmExtLinearToSrgb(expLin);
    LM_V3 s = lmClamp01_v3(extS);
    bool runTone = (passMode == 0u) || (passMode == 1u && LM_DESC_F(layerBase + 4u) == 0.0);
    if (runTone) s = lmApplyToneAndColorPostDehaze(s, layerBase LM_CTX_ARG);
    if (passMode == 1u) return s;
    LM_V3 hr = max(extS - LM_V3C(1.0, 1.0, 1.0), LM_V3C(0.0, 0.0, 0.0));
    bool keepNeg = (LM_DESC_U(15u) & 4u) != 0u;
    LM_V3 negRes = keepNeg ? min(extS, LM_V3C(0.0, 0.0, 0.0)) : LM_V3C(0.0, 0.0, 0.0);
    float hrScale = LM_DESC_F(layerBase + 10u);
    LM_V3 sAdj = (passMode == 0u) ? s : LM_AUX_LOAD(x, y);
    LM_V3 outExt = LM_V3C(sAdj.x + hr.x * hrScale + negRes.x, sAdj.y + hr.y * hrScale + negRes.y, sAdj.z + hr.z * hrScale + negRes.z);
    return LM_LERP(baseLin, lmExtSrgbToLinear(outExt), finalW);
}
)lm");
    out.append(R"lm(
LM_FN LM_V3 lmBlurHPixel(int x, int y, uint blurKind, int radius, float sigma LM_CTX_DECL) {
    if (blurKind == 0u) {
        float mn = 1.0;
        for (int dx = -radius; dx <= radius; ++dx) {
            LM_V3 p = LM_SRC_LOAD(x + dx, y);
            mn = min(mn, min(p.x, min(p.y, p.z)));
        }
        return LM_V3C(mn, mn, mn);
    }
    float invTwoS2 = 0.5 / max(sigma * sigma, 1.0e-4);
    LM_V3 accum = LM_V3C(0.0, 0.0, 0.0);
    float sumW = 0.0;
    for (int dx = -radius; dx <= radius; ++dx) {
        float d = float(dx);
        float w = exp(-d * d * invTwoS2);
        accum = accum + LM_SRC_LOAD(x + dx, y) * w;
        sumW += w;
    }
    return accum / max(sumW, 1.0e-6);
}
LM_FN LM_V3 lmBlurVApplyPixel(int x, int y, uint layerIndex, uint blurKind, int radius, float sigma LM_CTX_DECL) {
    uint layerBase = LM_DESC_U(9u) + layerIndex * 300u;
    LM_V3 s = LM_SRC_LOAD(x, y);
    if (blurKind == 0u) {
        float dark = 1.0;
        for (int dy = -radius; dy <= radius; ++dy) {
            LM_V3 pH = LM_AUX_LOAD(x, y + dy);
            dark = min(dark, pH.x);
        }
        float dehaze = LM_DESC_F(layerBase + 4u);
        if (dehaze > 0.0) {
            float t = max(0.15, 1.0 - dehaze * 0.85 * dark);
            s = lmClamp01_v3((s - LM_V3C(0.95, 0.95, 0.95)) / t + LM_V3C(0.95, 0.95, 0.95));
        } else if (dehaze < 0.0) {
            float k = (-dehaze) * 0.65 * (1.0 - dark);
            s = lmClamp01_v3(LM_LERP(s, LM_V3C(0.95, 0.95, 0.95), k));
        }
        return lmApplyToneAndColorPostDehaze(s, layerBase LM_CTX_ARG);
    }
    float invTwoS2 = 0.5 / max(sigma * sigma, 1.0e-4);
    LM_V3 accum = LM_V3C(0.0, 0.0, 0.0);
    float sumW = 0.0;
    for (int dy = -radius; dy <= radius; ++dy) {
        float d = float(dy);
        float w = exp(-d * d * invTwoS2);
        accum = accum + LM_AUX_LOAD(x, y + dy) * w;
        sumW += w;
    }
    LM_V3 blurred = accum / max(sumW, 1.0e-6);
    if (blurKind == 1u) {
        // clarity
        float clarity = LM_DESC_F(layerBase + 14u);
        float l = lmRec709Luma(s);
        float midtoneMask = 4.0 * l * (1.0 - l);
        LM_V3 detail = s - blurred;
        return lmClamp01_v3(s + detail * (clarity * 0.45 * midtoneMask));
    }
    if (blurKind == 2u) {
        // texture
        float textureAmt = LM_DESC_F(layerBase + 15u);
        return lmClamp01_v3(s + (s - blurred) * (textureAmt * 0.55));
    }
    // sharpening (blurKind == 3u)
    float sharpen = LM_DESC_F(layerBase + 16u);
    if (sharpen > 0.0) {
        LM_V3 detail = s - blurred;
        float mag = sqrt(dot(detail, detail));
        float mask = lmSmoothstep01((mag - 0.002) * 100.0);
        return lmClamp01_v3(s + detail * (sharpen * 1.25 * mask));
    }
    return lmClamp01_v3(LM_LERP(s, blurred, clamp(-sharpen, 0.0, 1.0)));
}
LM_FN LM_V3 lmDenoise5x5Pixel(int x, int y, uint layerIndex LM_CTX_DECL) {
    uint layerBase = LM_DESC_U(9u) + layerIndex * 300u;
    float denoise = clamp(LM_DESC_F(layerBase + 13u), 0.0, 1.0);
    LM_V3 center = LM_SRC_LOAD(x, y);
    LM_V3 res = center;
    if (denoise > 0.0) {
        float lCenter = lmRec709Luma(center);
        float invTwoSr2 = LM_DESC_F(layerBase + 20u);
        LM_V3 accum = LM_V3C(0.0, 0.0, 0.0);
        float sumW = 0.0;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                LM_V3 q = LM_SRC_LOAD(x + dx, y + dy);
                float dL = lmRec709Luma(q) - lCenter;
                float dist2 = float(dx * dx + dy * dy);
                float w = exp(-dist2 * 0.1953125 - (dL * dL) * invTwoSr2);
                accum = accum + q * w;
                sumW += w;
            }
        }
        LM_V3 filtered = accum / max(sumW, 1.0e-6);
        res = lmClamp01_v3(LM_LERP(center, filtered, denoise));
    }
    return res;
}
LM_FN LM_V4 lmSampleAnchorColor(float u, float v, uint width, uint height LM_CTX_DECL) {
    float wF = float(max(width, 1u));
    float hF = float(max(height, 1u));
    float fx = clamp(u, 0.0, 1.0) * wF - 0.5;
    float fy = clamp(v, 0.0, 1.0) * hF - 0.5;
    int x0 = int(floor(fx));
    int y0 = int(floor(fy));
    float tx = clamp(fx - float(x0), 0.0, 1.0);
    float ty = clamp(fy - float(y0), 0.0, 1.0);
    LM_V3 c00 = LM_SRC_LOAD(x0, y0);
    LM_V3 c10 = LM_SRC_LOAD(x0 + 1, y0);
    LM_V3 c01 = LM_SRC_LOAD(x0, y0 + 1);
    LM_V3 c11 = LM_SRC_LOAD(x0 + 1, y0 + 1);
    LM_V3 c0 = LM_LERP(c00, c10, tx);
    LM_V3 c1 = LM_LERP(c01, c11, tx);
    LM_V3 lin = LM_LERP(c0, c1, ty);
    LM_V3 srgb = ((LM_DESC_U(15u) & 64u) != 0u) ? lmClamp01_v3(lin) : lmClamp01_v3(lmExtLinearToSrgb(lin));
    float l = lmRec709Luma(srgb);
    return LM_V4C(srgb.x, srgb.y, srgb.z, l);
}
)lm");
    return out;
}

} // namespace sony2fuji
