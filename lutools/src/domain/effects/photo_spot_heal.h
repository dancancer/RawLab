#pragma once

#include "domain/geometry/photo_geometry.h"
#include "sony2fuji/common.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sony2fuji {

constexpr size_t kSpotHealMaxItems = 128;
constexpr size_t kSpotHealMaxPointsPerStroke = 256;
constexpr size_t kSpotHealMaxTotalPoints = 8192;
constexpr size_t kSpotHealMaxIdBytes = 64;
constexpr float kSpotHealMinRadius = 0.0005f;
constexpr float kSpotHealMaxRadius = 0.25f;

enum class SpotHealMode : uint32_t {
    Heal = 0,
    Clone = 1
};

enum class SpotHealShape : uint32_t {
    Circle = 0,
    Stroke = 1
};

enum class SpotHealSourceMode : uint32_t {
    Auto = 0,
    Manual = 1
};

// Normalized uncropped oriented source image coordinate in [0, 1]^2.
struct SpotHealPoint {
    float x = 0.5f;
    float y = 0.5f;

    bool valid() const;
    bool operator==(const SpotHealPoint& other) const noexcept {
        return x == other.x && y == other.y;
    }
};

struct SpotHealItem {
    std::string id;
    SpotHealMode mode = SpotHealMode::Heal;
    SpotHealShape shape = SpotHealShape::Circle;
    SpotHealSourceMode sourceMode = SpotHealSourceMode::Auto;
    bool enabled = true;
    float radius = 0.01f;   // [kSpotHealMinRadius, kSpotHealMaxRadius], normalized to source long edge
    float feather = 50.0f;  // [0, 100]
    float opacity = 100.0f; // [0, 100]
    SpotHealPoint target{0.5f, 0.5f};
    SpotHealPoint source{0.5f, 0.5f};
    std::vector<SpotHealPoint> points; // empty for Circle; 2..kSpotHealMaxPointsPerStroke for Stroke

    bool valid() const;
    bool active() const noexcept { return enabled && opacity > 0.0f; }
    bool operator==(const SpotHealItem& other) const noexcept;
};

struct SpotHealOptions {
    std::vector<SpotHealItem> items;

    bool valid() const;
    bool active() const noexcept;
    bool isDefault() const noexcept { return items.empty(); }
    size_t totalStrokePoints() const noexcept;

    bool operator==(const SpotHealOptions& other) const noexcept {
        return items == other.items;
    }
};

enum class SpotHealTargetKind : uint8_t {
    FullFrame = 0,
    RoiGuide = 1
};

// Host-resolved normalized source offset shared identically by CPU, Metal, D3D11, and GLES 3.1.
// Anchor rule:
// - SpotHealSourceMode::Manual: anchor C = item.target for BOTH Circle and Stroke
//   so (du, dv) = (item.source.x - item.target.x, item.source.y - item.target.y).
// - SpotHealSourceMode::Auto: C = item.target (Circle) or bounding-box midpoint of points (Stroke),
//   and (du, dv) = (S.x - C.x, S.y - C.y) from deterministic 3-ring x 16-angle search on <= 512px guide.
struct ResolvedSpotHealItem {
    bool active = false;
    float du = 0.0f;
    float dv = 0.0f;
};

struct SpotHealAuxPatch {
    float normX0 = 0.0f;
    float normY0 = 0.0f;
    float normX1 = 1.0f;
    float normY1 = 1.0f;
    int width = 0;
    int height = 0;
    std::vector<RGB> pixels; // tightly packed RGB working linear sRGB
};

struct SpotHealAuxPatchSet {
    std::vector<SpotHealAuxPatch> patches;
    bool empty() const noexcept { return patches.empty(); }
};

uint64_t fnvHashSpotHeal(const SpotHealOptions& options) noexcept;

inline bool spotHealRectsOverlap(const RoiSubRect& a, const RoiSubRect& b) noexcept {
    return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

inline bool spotHealRectContains(const RoiSubRect& outer, const RoiSubRect& inner) noexcept {
    return inner.x0 >= outer.x0 && inner.y0 >= outer.y0 && inner.x1 <= outer.x1 && inner.y1 <= outer.y1;
}

int spotHealItemHaloPx(const SpotHealItem& item, int canvasW, int canvasH) noexcept;
int computeSpotHealRoiHalo(const SpotHealOptions& options, int canvasW, int canvasH) noexcept;
RoiSubRect spotHealItemTargetRect(const SpotHealItem& item, int canvasW, int canvasH, int extraPad) noexcept;
RoiSubRect spotHealItemSourceRect(
    const SpotHealItem& item,
    const ResolvedSpotHealItem& resolved,
    int canvasW,
    int canvasH,
    double workScale = 1.0
) noexcept;

ImageData downsampleSpotHealGuide(
    const RGB* pixels,
    int srcWidth,
    int srcHeight,
    uint32_t dstWidth,
    uint32_t dstHeight
);

void resolveSpotHealSources(
    const ImageData& linearGuide,
    const SpotHealOptions& options,
    const SubRectMap& guideRoi,
    std::vector<ResolvedSpotHealItem>& outResolved
);

// Thin single-source coordinate projection wrappers delegating to photo_geometry.
bool projectSpotHealPointOutputToSource(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const SpotHealPoint& outputNorm,
    SpotHealPoint& outSourceNorm
);
bool projectSpotHealPointSourceToOutput(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const SpotHealPoint& sourceNorm,
    SpotHealPoint& outOutputNorm
);

void applySpotHeal(ImageData& image, const SpotHealOptions& options, bool unbounded = false);
void applySpotHeal(
    ImageData& image,
    const SpotHealOptions& options,
    const SubRectMap& roiMap,
    const std::vector<ResolvedSpotHealItem>* resolvedItems,
    const SpotHealAuxPatchSet* auxPatches = nullptr,
    bool unbounded = false
);

} // namespace sony2fuji
