#pragma once

#include "domain/effects/photo_spot_heal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace sony2fuji {

struct alignas(16) SpotHealGpuHeader {
    uint32_t width = 0;         // word 0
    uint32_t height = 0;        // word 1
    uint32_t itemCount = 0;     // word 2
    uint32_t activeItemIdx = 0; // word 3

    uint32_t itemsWordOffset = 0;   // word 4
    uint32_t pointsWordOffset = 0;  // word 5
    uint32_t patchesWordOffset = 0; // word 6
    uint32_t patchCount = 0;        // word 7

    float roiOffsetX = 0.0f; // word 8
    float roiOffsetY = 0.0f; // word 9
    float roiScaleX = 1.0f;  // word 10
    float roiScaleY = 1.0f;  // word 11

    float sxScale = 1.0f;    // word 12 (host-derived fullWorkW / refDim)
    float syScale = 1.0f;    // word 13 (host-derived fullWorkH / refDim)
    uint32_t roiActive = 0;  // word 14
    uint32_t flags = 0;      // word 15 (bit 0 = unboundedIntermediates (v4))

    float invWidth = 1.0f;     // word 16 (host-derived 1 / width)
    float invHeight = 1.0f;    // word 17 (host-derived 1 / height)
    float invRoiScaleX = 1.0f; // word 18 (host-derived 1 / max(roiScaleX, 1e-6))
    float invRoiScaleY = 1.0f; // word 19 (host-derived 1 / max(roiScaleY, 1e-6))
};
static_assert(sizeof(SpotHealGpuHeader) == 80, "SpotHealGpuHeader layout");

struct alignas(16) SpotHealGpuItem {
    uint32_t mode = 0;        // word 0 (0=Heal, 1=Clone)
    uint32_t shape = 0;       // word 1 (0=Circle, 1=Stroke)
    uint32_t pointOffset = 0; // word 2 (index into SpotHealGpuPoint[])
    uint32_t pointCount = 0;  // word 3

    float invRadius = 100.0f;    // word 4 (host-derived 1 / max(radius, 1e-6))
    float inner = 0.5f;          // word 5 (1 - featherNorm)
    float invFeatherSpan = 2.0f; // word 6 (host-derived 1 / max(1 - inner, 1e-5))
    float opacityNorm = 1.0f;    // word 7

    float du = 0.0f;          // word 8
    float dv = 0.0f;          // word 9
    float targetX = 0.5f;     // word 10
    float targetY = 0.5f;     // word 11

    float rBgU = 0.01f;       // word 12 (host-derived rBg / fullWorkW)
    float rBgV = 0.01f;       // word 13 (host-derived rBg / fullWorkH)
    float invOpacity = 1.0f;  // word 14 (host-derived 1 / max(opacityNorm, 1e-4))
    uint32_t _pad0 = 0;       // word 15

    uint32_t bboxX0 = 0;      // word 16
    uint32_t bboxY0 = 0;      // word 17
    uint32_t bboxX1 = 0;      // word 18
    uint32_t bboxY1 = 0;      // word 19
};
static_assert(sizeof(SpotHealGpuItem) == 80, "SpotHealGpuItem layout");

struct alignas(16) SpotHealGpuPoint {
    float x = 0.0f;
    float y = 0.0f;
    float _pad0 = 0.0f;
    float _pad1 = 0.0f;
};
static_assert(sizeof(SpotHealGpuPoint) == 16, "SpotHealGpuPoint layout");

struct alignas(16) SpotHealGpuPatchDesc {
    float srcNormX0 = 0.0f; // word 0
    float srcNormY0 = 0.0f; // word 1
    float srcNormX1 = 1.0f; // word 2
    float srcNormY1 = 1.0f; // word 3
    uint32_t pixelOffset = 0; // word 4
    uint32_t width = 0;       // word 5
    uint32_t height = 0;      // word 6
    uint32_t _pad0 = 0;       // word 7
    float invSpanX = 1.0f;    // word 8 (host-derived 1 / max(x1 - x0, 1e-6))
    float invSpanY = 1.0f;    // word 9 (host-derived 1 / max(y1 - y0, 1e-6))
    float _pad1 = 0.0f;       // word 10
    float _pad2 = 0.0f;       // word 11
};
static_assert(sizeof(SpotHealGpuPatchDesc) == 48, "SpotHealGpuPatchDesc layout");

struct PackedSpotHealGpuDescriptor {
    std::vector<uint32_t> descWords;
    std::vector<float> auxPixels;
    std::vector<SpotHealGpuItem> items;
    uint64_t hash = 0;
    bool valid = false;
};

namespace detail_spot_heal_gpu {

inline void appendStructWords(std::vector<uint32_t>& out, const void* ptr, size_t byteCount) {
    const size_t wordCount = byteCount / 4u;
    const size_t oldSize = out.size();
    out.resize(oldSize + wordCount);
    std::memcpy(out.data() + oldSize, ptr, byteCount);
}

inline void fnv64MixWords(uint64_t& h, const uint32_t* words, size_t count) noexcept {
    const auto* p = reinterpret_cast<const uint8_t*>(words);
    const size_t bytes = count * sizeof(uint32_t);
    for (size_t i = 0; i < bytes; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
}

} // namespace detail_spot_heal_gpu

inline PackedSpotHealGpuDescriptor packSpotHealGpuDescriptor(
    uint32_t width,
    uint32_t height,
    const SubRectMap& roiMap,
    const SpotHealOptions& options,
    const std::vector<ResolvedSpotHealItem>& resolved,
    const SpotHealAuxPatchSet* auxPatches = nullptr,
    bool unbounded = false
) {
    PackedSpotHealGpuDescriptor packed;
    if (width == 0 || height == 0 || !options.valid() || !options.active()) {
        return packed;
    }
    if (resolved.size() != options.items.size()) {
        return packed;
    }

    const bool roiActive = roiMap.active();
    const float roiOffsetX = roiActive ? static_cast<float>(roiMap.sourceX0 / static_cast<double>(roiMap.fullWidth)) : 0.0f;
    const float roiOffsetY = roiActive ? static_cast<float>(roiMap.sourceY0 / static_cast<double>(roiMap.fullHeight)) : 0.0f;
    const float roiScaleX = roiActive ? std::max(1e-6f, static_cast<float>(roiMap.sourceSpanX / static_cast<double>(roiMap.fullWidth))) : 1.0f;
    const float roiScaleY = roiActive ? std::max(1e-6f, static_cast<float>(roiMap.sourceSpanY / static_cast<double>(roiMap.fullHeight))) : 1.0f;
    const float fullWorkW = static_cast<float>(width) / roiScaleX;
    const float fullWorkH = static_cast<float>(height) / roiScaleY;
    const float refDim = std::max(1.0f, std::max(fullWorkW, fullWorkH));

    std::vector<SpotHealGpuPoint> gpuPoints;
    std::vector<SpotHealGpuPatchDesc> gpuPatches;

    for (size_t i = 0; i < options.items.size(); ++i) {
        const SpotHealItem& item = options.items[i];
        const ResolvedSpotHealItem& res = resolved[i];
        if (!item.active() || !res.active) continue;

        float minU = item.target.x;
        float maxU = item.target.x;
        float minV = item.target.y;
        float maxV = item.target.y;
        if (item.shape == SpotHealShape::Stroke && !item.points.empty()) {
            minU = maxU = item.points[0].x;
            minV = maxV = item.points[0].y;
            for (const auto& pt : item.points) {
                minU = std::min(minU, pt.x);
                maxU = std::max(maxU, pt.x);
                minV = std::min(minV, pt.y);
                maxV = std::max(maxV, pt.y);
            }
        }
        const float rPx = std::max(1.0f, item.radius * refDim);
        const float marginU = (rPx + 2.0f) / fullWorkW;
        const float marginV = (rPx + 2.0f) / fullWorkH;
        const int x0 = std::max(0, static_cast<int>(std::floor(((minU - marginU) - roiOffsetX) / roiScaleX * static_cast<float>(width))));
        const int x1 = std::min(static_cast<int>(width), static_cast<int>(std::ceil(((maxU + marginU) - roiOffsetX) / roiScaleX * static_cast<float>(width))));
        const int y0 = std::max(0, static_cast<int>(std::floor(((minV - marginV) - roiOffsetY) / roiScaleY * static_cast<float>(height))));
        const int y1 = std::min(static_cast<int>(height), static_cast<int>(std::ceil(((maxV + marginV) - roiOffsetY) / roiScaleY * static_cast<float>(height))));
        if (x0 >= x1 || y0 >= y1) continue;

        const float inner = 1.0f - std::clamp(item.feather * 0.01f, 0.0f, 1.0f);
        const float opacityNorm = std::clamp(item.opacity * 0.01f, 0.0f, 1.0f);
        const float rBg = std::clamp(1.5f * rPx, 6.0f, 64.0f);
        SpotHealGpuItem gi{};
        gi.mode = static_cast<uint32_t>(item.mode);
        gi.shape = static_cast<uint32_t>(item.shape);
        gi.pointOffset = static_cast<uint32_t>(gpuPoints.size());
        gi.pointCount = static_cast<uint32_t>(item.points.size());
        gi.invRadius = 1.0f / std::max(item.radius, 1e-6f);
        gi.inner = inner;
        gi.invFeatherSpan = 1.0f / std::max(1.0f - inner, 1e-5f);
        gi.opacityNorm = opacityNorm;
        gi.du = res.du;
        gi.dv = res.dv;
        gi.targetX = item.target.x;
        gi.targetY = item.target.y;
        gi.rBgU = rBg / fullWorkW;
        gi.rBgV = rBg / fullWorkH;
        gi.invOpacity = 1.0f / std::max(opacityNorm, 1e-4f);
        gi.bboxX0 = static_cast<uint32_t>(x0);
        gi.bboxY0 = static_cast<uint32_t>(y0);
        gi.bboxX1 = static_cast<uint32_t>(x1);
        gi.bboxY1 = static_cast<uint32_t>(y1);
        packed.items.push_back(gi);

        for (const auto& pt : item.points) {
            SpotHealGpuPoint gp{};
            gp.x = pt.x;
            gp.y = pt.y;
            gpuPoints.push_back(gp);
        }
    }

    if (packed.items.empty()) {
        packed.valid = true;
        return packed;
    }

    if (auxPatches != nullptr && !auxPatches->empty()) {
        static_assert(sizeof(RGB) == 3u * sizeof(float), "RGB must be tightly packed 3 floats");
        uint32_t pixelOffset = 0;
        for (const auto& patch : auxPatches->patches) {
            if (patch.width <= 0 || patch.height <= 0) continue;
            const size_t pixelCount = static_cast<size_t>(patch.width) * static_cast<size_t>(patch.height);
            if (patch.pixels.size() < pixelCount) continue;
            SpotHealGpuPatchDesc pd{};
            pd.srcNormX0 = patch.normX0;
            pd.srcNormY0 = patch.normY0;
            pd.srcNormX1 = patch.normX1;
            pd.srcNormY1 = patch.normY1;
            pd.pixelOffset = pixelOffset;
            pd.width = static_cast<uint32_t>(patch.width);
            pd.height = static_cast<uint32_t>(patch.height);
            pd.invSpanX = 1.0f / std::max(patch.normX1 - patch.normX0, 1e-6f);
            pd.invSpanY = 1.0f / std::max(patch.normY1 - patch.normY0, 1e-6f);
            gpuPatches.push_back(pd);
            const auto* floatPtr = reinterpret_cast<const float*>(patch.pixels.data());
            packed.auxPixels.insert(packed.auxPixels.end(), floatPtr, floatPtr + pixelCount * 3u);
            pixelOffset += static_cast<uint32_t>(pixelCount);
        }
    }

    SpotHealGpuHeader header{};
    header.width = width;
    header.height = height;
    header.itemCount = static_cast<uint32_t>(packed.items.size());
    header.activeItemIdx = 0;
    header.itemsWordOffset = static_cast<uint32_t>(sizeof(SpotHealGpuHeader) / 4u);
    header.pointsWordOffset = header.itemsWordOffset + static_cast<uint32_t>(packed.items.size() * (sizeof(SpotHealGpuItem) / 4u));
    header.patchesWordOffset = header.pointsWordOffset + static_cast<uint32_t>(gpuPoints.size() * (sizeof(SpotHealGpuPoint) / 4u));
    header.patchCount = static_cast<uint32_t>(gpuPatches.size());
    header.roiOffsetX = roiOffsetX;
    header.roiOffsetY = roiOffsetY;
    header.roiScaleX = roiScaleX;
    header.roiScaleY = roiScaleY;
    header.sxScale = fullWorkW / refDim;
    header.syScale = fullWorkH / refDim;
    header.roiActive = roiActive ? 1u : 0u;
    header.flags = unbounded ? 1u : 0u;
    header.invWidth = 1.0f / static_cast<float>(width);
    header.invHeight = 1.0f / static_cast<float>(height);
    header.invRoiScaleX = 1.0f / std::max(roiScaleX, 1e-6f);
    header.invRoiScaleY = 1.0f / std::max(roiScaleY, 1e-6f);

    packed.descWords.reserve(header.patchesWordOffset + gpuPatches.size() * (sizeof(SpotHealGpuPatchDesc) / 4u));
    detail_spot_heal_gpu::appendStructWords(packed.descWords, &header, sizeof(header));
    for (const auto& gi : packed.items) {
        detail_spot_heal_gpu::appendStructWords(packed.descWords, &gi, sizeof(gi));
    }
    for (const auto& gp : gpuPoints) {
        detail_spot_heal_gpu::appendStructWords(packed.descWords, &gp, sizeof(gp));
    }
    for (const auto& pd : gpuPatches) {
        detail_spot_heal_gpu::appendStructWords(packed.descWords, &pd, sizeof(pd));
    }

    uint64_t h = 14695981039346656037ULL;
    detail_spot_heal_gpu::fnv64MixWords(h, packed.descWords.data(), packed.descWords.size());
    if (!packed.auxPixels.empty()) {
        detail_spot_heal_gpu::fnv64MixWords(
            h,
            reinterpret_cast<const uint32_t*>(packed.auxPixels.data()),
            packed.auxPixels.size()
        );
    }
    packed.hash = h;
    packed.valid = true;
    return packed;
}

enum class SpotHealShaderDialect {
    Metal = 0,
    Hlsl = 1,
    Glsl = 2
};

inline std::string spotHealShaderBody(SpotHealShaderDialect dialect) {
    const bool isMetal = (dialect == SpotHealShaderDialect::Metal);
    const bool isHlsl = (dialect == SpotHealShaderDialect::Hlsl);

    std::string s;
    if (isMetal) {
        s += R"metal(
#define SH_FN inline
#define SH_F(word) as_type<float>(word)
#define SH_DESC_ARGS , device const uint* shDesc, device const float* shAux, uint shHasAux
#define SH_PASS_DESC , shDesc, shAux, shHasAux
#define SH_SRC_ARGS , device const packed_float3* shSrc
#define SH_PASS_SRC , shSrc
#define SH_READ_MAIN_RGB(pixIdx) float3(shSrc[(pixIdx)])
constant float kShRingCos8[8] = {
    1.0f, 0.7071067811865475f, 0.0f, -0.7071067811865475f,
    -1.0f, -0.7071067811865475f, 0.0f, 0.7071067811865475f
};
constant float kShRingSin8[8] = {
    0.0f, 0.7071067811865475f, 1.0f, 0.7071067811865475f,
    0.0f, -0.7071067811865475f, -1.0f, -0.7071067811865475f
};
#define SH_RING_COS(k) kShRingCos8[(k)]
#define SH_RING_SIN(k) kShRingSin8[(k)]
)metal";
    } else if (isHlsl) {
        s += R"hlsl(
#define SH_FN
#define SH_F(word) asfloat(word)
#define SH_DESC_ARGS
#define SH_PASS_DESC
#define SH_SRC_ARGS
#define SH_PASS_SRC
#define SH_READ_MAIN_RGB(pixIdx) shSrc[(pixIdx)]
#define SH_RING_COS(k) cos(float(k) * 0.7853981633974483f)
#define SH_RING_SIN(k) sin(float(k) * 0.7853981633974483f)
)hlsl";
    } else {
        s += R"glsl(
#define SH_FN
#define SH_F(word) uintBitsToFloat(word)
#define SH_DESC_ARGS
#define SH_PASS_DESC
#define SH_SRC_ARGS
#define SH_PASS_SRC
#define SH_READ_MAIN_RGB(pixIdx) vec3(shSrc[(pixIdx) * 3u], shSrc[(pixIdx) * 3u + 1u], shSrc[(pixIdx) * 3u + 2u])
#define SH_RING_COS(k) cos(float(k) * 0.7853981633974483f)
#define SH_RING_SIN(k) sin(float(k) * 0.7853981633974483f)
)glsl";
    }

    const std::string v2 = (dialect == SpotHealShaderDialect::Glsl) ? "vec2" : "float2";
    const std::string v3 = (dialect == SpotHealShaderDialect::Glsl) ? "vec3" : "float3";

    s += "#define SH_V2 " + v2 + "\n";
    s += "#define SH_V3 " + v3 + "\n";
    s += R"sh(
SH_FN SH_V3 shMix3(SH_V3 a, SH_V3 b, float t) {
    return a + t * (b - a);
}

SH_FN float shEvalDistNorm(
    uint shape,
    uint pointOffset,
    uint pointCount,
    float invRadius,
    float targetX,
    float targetY,
    uint pointsWordOffset,
    float uFull,
    float vFull,
    float sxScale,
    float syScale
    SH_DESC_ARGS
) {
    float dist2 = 0.0f;
    if (shape == 0u || pointCount < 2u) {
        float dx = (uFull - targetX) * sxScale;
        float dy = (vFull - targetY) * syScale;
        dist2 = dx * dx + dy * dy;
    } else {
        float minDist2 = 1e30f;
        for (uint i = 0u; i + 1u < pointCount; ++i) {
            uint i0 = pointsWordOffset + (pointOffset + i) * 4u;
            uint i1 = pointsWordOffset + (pointOffset + i + 1u) * 4u;
            float ax = SH_F(shDesc[i0 + 0u]);
            float ay = SH_F(shDesc[i0 + 1u]);
            float bx = SH_F(shDesc[i1 + 0u]);
            float by = SH_F(shDesc[i1 + 1u]);
            float abx = (bx - ax) * sxScale;
            float aby = (by - ay) * syScale;
            float apx = (uFull - ax) * sxScale;
            float apy = (vFull - ay) * syScale;
            float abLen2 = max(abx * abx + aby * aby, 1e-12f);
            float invAbLen2 = 1.0f / abLen2;
            float t = clamp((apx * abx + apy * aby) * invAbLen2, 0.0f, 1.0f);
            float dx = apx - t * abx;
            float dy = apy - t * aby;
            minDist2 = min(minDist2, dx * dx + dy * dy);
        }
        dist2 = minDist2;
    }
    return sqrt(dist2) * invRadius;
}

SH_FN float shEvalAlpha(
    uint shape,
    uint pointOffset,
    uint pointCount,
    float invRadius,
    float inner,
    float invFeatherSpan,
    float opacityNorm,
    float targetX,
    float targetY,
    uint pointsWordOffset,
    float uFull,
    float vFull,
    float sxScale,
    float syScale
    SH_DESC_ARGS
) {
    float dNorm = shEvalDistNorm(
        shape, pointOffset, pointCount, invRadius,
        targetX, targetY, pointsWordOffset,
        uFull, vFull, sxScale, syScale SH_PASS_DESC);
    float t = clamp((dNorm - inner) * invFeatherSpan, 0.0f, 1.0f);
    float w = (dNorm >= 1.0f)
        ? 0.0f
        : ((dNorm <= inner) ? 1.0f : 0.5f * (1.0f + cos(3.14159265358979323846f * t)));
    return opacityNorm * w;
}

SH_FN SH_V3 shBilinearMain(uint w, uint h, float nx, float ny SH_SRC_ARGS) {
    float x = clamp(nx * float(w) - 0.5f, 0.0f, float(w - 1u));
    float y = clamp(ny * float(h) - 0.5f, 0.0f, float(h - 1u));
    uint x0 = uint(floor(x));
    uint y0 = uint(floor(y));
    uint x1 = min(x0 + 1u, w - 1u);
    uint y1 = min(y0 + 1u, h - 1u);
    float fx = x - float(x0);
    float fy = y - float(y0);
    uint idx00 = (y0 * w + x0);
    uint idx10 = (y0 * w + x1);
    uint idx01 = (y1 * w + x0);
    uint idx11 = (y1 * w + x1);
    SH_V3 c00 = SH_READ_MAIN_RGB(idx00);
    SH_V3 c10 = SH_READ_MAIN_RGB(idx10);
    SH_V3 c01 = SH_READ_MAIN_RGB(idx01);
    SH_V3 c11 = SH_READ_MAIN_RGB(idx11);
    SH_V3 top = shMix3(c00, c10, fx);
    SH_V3 bot = shMix3(c01, c11, fx);
    return shMix3(top, bot, fy);
}

SH_FN SH_V3 shSampleNormalized(
    uint w,
    uint h,
    float roiOffsetX,
    float roiOffsetY,
    float roiScaleX,
    float roiScaleY,
    float invRoiScaleX,
    float invRoiScaleY,
    uint roiActive,
    uint patchCount,
    uint patchesWordOffset,
    float uFull,
    float vFull
    SH_DESC_ARGS
    SH_SRC_ARGS
) {
    float uc = clamp(uFull, 0.0f, 1.0f);
    float vc = clamp(vFull, 0.0f, 1.0f);
    bool insideMain = (roiActive == 0u) ||
        (uc >= roiOffsetX && uc <= roiOffsetX + roiScaleX &&
         vc >= roiOffsetY && vc <= roiOffsetY + roiScaleY);
    bool sampledAux = false;
    SH_V3 outColor = SH_V3(0.0f, 0.0f, 0.0f);
)sh";

    if (isMetal) {
        s += R"sh(
    if (!insideMain && patchCount > 0u && shHasAux != 0u) {
)sh";
    } else {
        s += R"sh(
    if (!insideMain && patchCount > 0u) {
)sh";
    }

    s += R"sh(
        int bestIdx = -1;
        float bestMargin = -1e9f;
        for (uint p = 0u; p < patchCount; ++p) {
            uint pb = patchesWordOffset + p * 12u;
            float x0 = SH_F(shDesc[pb + 0u]);
            float y0 = SH_F(shDesc[pb + 1u]);
            float x1 = SH_F(shDesc[pb + 2u]);
            float y1 = SH_F(shDesc[pb + 3u]);
            if (uc >= x0 && uc <= x1 && vc >= y0 && vc <= y1) {
                float margin = min(min(uc - x0, x1 - uc), min(vc - y0, y1 - vc));
                if (bestIdx < 0 || margin > bestMargin) {
                    bestIdx = int(p);
                    bestMargin = margin;
                }
            }
        }
        if (bestIdx >= 0) {
            uint pb = patchesWordOffset + uint(bestIdx) * 12u;
            float px0 = SH_F(shDesc[pb + 0u]);
            float py0 = SH_F(shDesc[pb + 1u]);
            uint pixOff = shDesc[pb + 4u];
            uint pw = shDesc[pb + 5u];
            uint ph = shDesc[pb + 6u];
            float invSpanX = SH_F(shDesc[pb + 8u]);
            float invSpanY = SH_F(shDesc[pb + 9u]);
            float pnx = (uc - px0) * invSpanX;
            float pny = (vc - py0) * invSpanY;
            float x = clamp(pnx * float(pw) - 0.5f, 0.0f, float(pw - 1u));
            float y = clamp(pny * float(ph) - 0.5f, 0.0f, float(ph - 1u));
            uint x0 = uint(floor(x));
            uint y0 = uint(floor(y));
            uint x1 = min(x0 + 1u, pw - 1u);
            uint y1 = min(y0 + 1u, ph - 1u);
            float fx = x - float(x0);
            float fy = y - float(y0);
            uint i00 = (pixOff + y0 * pw + x0) * 3u;
            uint i10 = (pixOff + y0 * pw + x1) * 3u;
            uint i01 = (pixOff + y1 * pw + x0) * 3u;
            uint i11 = (pixOff + y1 * pw + x1) * 3u;
            SH_V3 c00 = SH_V3(shAux[i00], shAux[i00 + 1u], shAux[i00 + 2u]);
            SH_V3 c10 = SH_V3(shAux[i10], shAux[i10 + 1u], shAux[i10 + 2u]);
            SH_V3 c01 = SH_V3(shAux[i01], shAux[i01 + 1u], shAux[i01 + 2u]);
            SH_V3 c11 = SH_V3(shAux[i11], shAux[i11 + 1u], shAux[i11 + 2u]);
            outColor = shMix3(shMix3(c00, c10, fx), shMix3(c01, c11, fx), fy);
            sampledAux = true;
        }
    }
    if (!sampledAux) {
        float bx = (roiActive != 0u) ? (uc - roiOffsetX) * invRoiScaleX : uc;
        float by = (roiActive != 0u) ? (vc - roiOffsetY) * invRoiScaleY : vc;
        outColor = shBilinearMain(w, h, bx, by SH_PASS_SRC);
    }
    return outColor;
}

SH_FN SH_V3 shComputePixel(uint px, uint py, uint activeItemIdx SH_DESC_ARGS SH_SRC_ARGS) {
    uint w = shDesc[0u];
    uint h = shDesc[1u];
    uint itemsWordOffset = shDesc[4u];
    uint pointsWordOffset = shDesc[5u];
    uint patchesWordOffset = shDesc[6u];
    uint patchCount = shDesc[7u];
    float roiOffsetX = SH_F(shDesc[8u]);
    float roiOffsetY = SH_F(shDesc[9u]);
    float roiScaleX = SH_F(shDesc[10u]);
    float roiScaleY = SH_F(shDesc[11u]);
    float sxScale = SH_F(shDesc[12u]);
    float syScale = SH_F(shDesc[13u]);
    uint roiActive = shDesc[14u];
    float invWidth = SH_F(shDesc[16u]);
    float invHeight = SH_F(shDesc[17u]);
    float invRoiScaleX = SH_F(shDesc[18u]);
    float invRoiScaleY = SH_F(shDesc[19u]);

    uint itemBase = itemsWordOffset + activeItemIdx * 20u;
    uint mode = shDesc[itemBase + 0u];
    uint shape = shDesc[itemBase + 1u];
    uint pointOffset = shDesc[itemBase + 2u];
    uint pointCount = shDesc[itemBase + 3u];
    float invRadius = SH_F(shDesc[itemBase + 4u]);
    float inner = SH_F(shDesc[itemBase + 5u]);
    float invFeatherSpan = SH_F(shDesc[itemBase + 6u]);
    float opacityNorm = SH_F(shDesc[itemBase + 7u]);
    float du = SH_F(shDesc[itemBase + 8u]);
    float dv = SH_F(shDesc[itemBase + 9u]);
    float targetX = SH_F(shDesc[itemBase + 10u]);
    float targetY = SH_F(shDesc[itemBase + 11u]);
    float rBgU = SH_F(shDesc[itemBase + 12u]);
    float rBgV = SH_F(shDesc[itemBase + 13u]);
    float invOpacity = SH_F(shDesc[itemBase + 14u]);

    uint pixIdx = (py * w + px);
    SH_V3 dstPix = SH_READ_MAIN_RGB(pixIdx);

    float uFull = roiOffsetX + ((float(px) + 0.5f) * invWidth) * roiScaleX;
    float vFull = roiOffsetY + ((float(py) + 0.5f) * invHeight) * roiScaleY;

    float alpha = shEvalAlpha(
        shape, pointOffset, pointCount, invRadius, inner, invFeatherSpan, opacityNorm,
        targetX, targetY, pointsWordOffset,
        uFull, vFull, sxScale, syScale SH_PASS_DESC);

    // Keep control flow uniform across all lanes inside bbox (avoiding divergent early returns
    // that trigger #695 SIMD-group miscompilation on hosted x86_64 paravirtual Metal GPUs).
    SH_V3 srcSample = shSampleNormalized(
        w, h, roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, invRoiScaleX, invRoiScaleY,
        roiActive, patchCount, patchesWordOffset, uFull + du, vFull + dv SH_PASS_DESC SH_PASS_SRC);

    SH_V3 blended = srcSample;
    if (mode == 0u) {
        SH_V3 dstBg = SH_V3(0.0f, 0.0f, 0.0f);
        SH_V3 srcBg = SH_V3(0.0f, 0.0f, 0.0f);
        float wSum = 0.0f;
        for (int k = 0; k < 8; ++k) {
            float pkU = uFull + rBgU * SH_RING_COS(k);
            float pkV = vFull + rBgV * SH_RING_SIN(k);
            float alphaTap = shEvalAlpha(
                shape, pointOffset, pointCount, invRadius, inner, invFeatherSpan, opacityNorm,
                targetX, targetY, pointsWordOffset,
                pkU, pkV, sxScale, syScale SH_PASS_DESC);
            float wk = max(0.05f, 1.0f - alphaTap * invOpacity);
            SH_V3 dTap = shSampleNormalized(
                w, h, roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, invRoiScaleX, invRoiScaleY,
                roiActive, patchCount, patchesWordOffset, pkU, pkV SH_PASS_DESC SH_PASS_SRC);
            SH_V3 sTap = shSampleNormalized(
                w, h, roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, invRoiScaleX, invRoiScaleY,
                roiActive, patchCount, patchesWordOffset, pkU + du, pkV + dv SH_PASS_DESC SH_PASS_SRC);
            dstBg += wk * dTap;
            srcBg += wk * sTap;
            wSum += wk;
        }
        float invWSum = 1.0f / max(wSum, 1e-6f);
        dstBg *= invWSum;
        srcBg *= invWSum;
        SH_V3 healRaw = dstBg + (srcSample - srcBg);
        bool keepNeg = (shDesc[15u] & 1u) != 0u;
        blended = keepNeg ? healRaw : max(SH_V3(0.0f, 0.0f, 0.0f), healRaw);
    }
    return (alpha > 0.0f) ? shMix3(dstPix, blended, alpha) : dstPix;
}
)sh";

    return s;
}

} // namespace sony2fuji
