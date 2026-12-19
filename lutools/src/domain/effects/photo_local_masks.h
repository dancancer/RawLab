#pragma once

#include "domain/geometry/photo_geometry.h"
#include "domain/tone/photo_tone_curve.h"
#include "sony2fuji/common.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sony2fuji {

constexpr size_t kLocalMaskMaxLayers = 16;
constexpr size_t kLocalMaskMaxComponentsPerLayer = 16;
constexpr size_t kLocalMaskMaxStrokesPerBrush = 128;
constexpr size_t kLocalMaskMaxPointsPerStroke = 512;
constexpr size_t kLocalMaskMaxTotalBrushPoints = 32768;
constexpr size_t kLocalMaskMaxIdBytes = 64;
constexpr size_t kLocalMaskMaxNameBytes = 128;

// Gradient handles / radial centers may extend off-canvas so diagonal or edge-feathered
// gradients stay natural; [0, 1]^2 is the uncropped oriented source image rectangle.
constexpr float kLocalMaskMinCoord = -2.0f;
constexpr float kLocalMaskMaxCoord = 3.0f;
constexpr float kLocalMaskBrushMinCoord = -1.0f;
constexpr float kLocalMaskBrushMaxCoord = 2.0f;
constexpr float kLocalMaskMinRadialRadius = 1.0e-4f;
constexpr float kLocalMaskMaxRadialRadius = 4.0f;
constexpr float kLocalMaskMinBrushRadius = 0.0005f;
constexpr float kLocalMaskMaxBrushRadius = 0.5f;

enum class MaskBooleanOp : uint32_t {
    Add = 0,
    Subtract = 1,
    Intersect = 2
};

enum class MaskComponentKind : uint32_t {
    LinearGradient = 0,
    RadialGradient = 1,
    Brush = 2,
    LuminanceRange = 3,
    ColorRange = 4,
    LowSatProtect = 5
};

// Normalized uncropped oriented source image coordinate; [0, 1]^2 covers the source canvas.
struct MaskPoint {
    float x = 0.5f;
    float y = 0.5f;

    bool validInRange(float lo, float hi) const noexcept;
    bool operator==(const MaskPoint& other) const noexcept {
        return x == other.x && y == other.y;
    }
};

struct LinearGradientMask {
    MaskPoint start{0.5f, 0.0f}; // full mask side (weight = 1)
    MaskPoint end{0.5f, 1.0f};   // zero mask side (weight = 0)
    float feather = 100.0f;      // [0, 100] smoothness curve across transition

    bool valid() const;
    bool operator==(const LinearGradientMask& other) const noexcept {
        return start == other.start && end == other.end && feather == other.feather;
    }
};

struct RadialGradientMask {
    MaskPoint center{0.5f, 0.5f};
    float radiusX = 0.25f;      // [kLocalMaskMinRadialRadius, kLocalMaskMaxRadialRadius]
    float radiusY = 0.25f;      // [kLocalMaskMinRadialRadius, kLocalMaskMaxRadialRadius]
    float rotationDeg = 0.0f;   // [-180, 180], clockwise in source canvas
    float feather = 50.0f;      // [0, 100], dual-ring inner-to-outer falloff width
    float midpoint = 50.0f;     // [0, 100], falloff midpoint within feather ring

    bool valid() const;
    bool operator==(const RadialGradientMask& other) const noexcept {
        return center == other.center && radiusX == other.radiusX && radiusY == other.radiusY &&
               rotationDeg == other.rotationDeg && feather == other.feather &&
               midpoint == other.midpoint;
    }
};

struct BrushStroke {
    float radius = 0.03f;   // [kLocalMaskMinBrushRadius, kLocalMaskMaxBrushRadius], normalized to source long edge
    float feather = 50.0f;  // [0, 100]
    float flow = 100.0f;    // [0, 100]
    float density = 100.0f; // [0, 100]
    bool autoMask = false;  // edge-aware weighting
    bool erase = false;     // subtractive stroke within this brush sub-component
    std::vector<MaskPoint> points; // 1..kLocalMaskMaxPointsPerStroke in [kLocalMaskBrushMinCoord, kLocalMaskBrushMaxCoord]

    bool valid() const;
    bool operator==(const BrushStroke& other) const noexcept {
        return radius == other.radius && feather == other.feather &&
               flow == other.flow && density == other.density &&
               autoMask == other.autoMask && erase == other.erase &&
               points == other.points;
    }
};

struct BrushMask {
    std::vector<BrushStroke> strokes; // 0..kLocalMaskMaxStrokesPerBrush

    bool valid() const;
    size_t totalPoints() const noexcept;
    bool operator==(const BrushMask& other) const noexcept {
        return strokes == other.strokes;
    }
};

struct LuminanceRangeMask {
    float low = 0.0f;          // [0, 1], low <= high
    float high = 1.0f;         // [0, 1]
    float lowFeather = 0.1f;   // [0, 1], roll-off width below low
    float highFeather = 0.1f;  // [0, 1], roll-off width above high

    bool valid() const;
    bool operator==(const LuminanceRangeMask& other) const noexcept {
        return low == other.low && high == other.high &&
               lowFeather == other.lowFeather && highFeather == other.highFeather;
    }
};

// Reuses the 3D HSB tolerance conventions of PointColorSwatch.
struct ColorRangeMask {
    float srcHue = 0.0f;        // [0, 360)
    float srcSaturation = 0.5f; // [0, 1]
    float srcLuminance = 0.5f;  // [0, 1]
    float range = 50.0f;        // [0, 100]
    float hueRange = 50.0f;     // [0, 100]
    float satRange = 50.0f;     // [0, 100]
    float lumRange = 50.0f;     // [0, 100]

    bool valid() const;
    bool operator==(const ColorRangeMask& other) const noexcept {
        return srcHue == other.srcHue && srcSaturation == other.srcSaturation &&
               srcLuminance == other.srcLuminance && range == other.range &&
               hueRange == other.hueRange && satRange == other.satRange &&
               lumRange == other.lumRange;
    }
};

struct LowSatProtectMask {
    float threshold = 0.35f; // [0, 1], full weight below this saturation
    float feather = 0.25f;   // [0, 1], smooth roll-off width above threshold
    float strength = 100.0f; // [0, 100]

    bool valid() const;
    bool operator==(const LowSatProtectMask& other) const noexcept {
        return threshold == other.threshold && feather == other.feather &&
               strength == other.strength;
    }
};

struct MaskComponent {
    std::string id;
    MaskComponentKind kind = MaskComponentKind::LinearGradient;
    MaskBooleanOp op = MaskBooleanOp::Add;
    bool enabled = true;
    bool inverted = false;
    float opacity = 100.0f; // [0, 100]

    LinearGradientMask linear{};
    RadialGradientMask radial{};
    BrushMask brush{};
    LuminanceRangeMask luminanceRange{};
    ColorRangeMask colorRange{};
    LowSatProtectMask lowSatProtect{};

    bool valid() const;
    size_t brushPointCount() const noexcept {
        return kind == MaskComponentKind::Brush ? brush.totalPoints() : 0u;
    }
    bool operator==(const MaskComponent& other) const noexcept;
};

// Local operators applied per mask layer (zero-identity defaults).
struct LocalMaskAdjustments {
    float exposureEv = 0.0f;   // [-4, 4]
    float contrast = 0.0f;     // [-1, 1]
    float highlights = 0.0f;   // [-1, 1]
    float shadows = 0.0f;      // [-1, 1]
    float blackPoint = 0.0f;   // [-1, 1]
    float whitePoint = 0.0f;   // [-1, 1]
    float temperature = 0.0f;  // [-100, 100] local relative warmth delta
    float tint = 0.0f;         // [-100, 100] local relative green/magenta delta
    ToneCurveConfig toneCurve{}; // free endpoints when Custom
    float saturation = 0.0f;   // [-1, 1]
    float hueShift = 0.0f;     // [-180, 180] degrees
    float texture = 0.0f;      // [-1, 1]
    float clarity = 0.0f;      // [-1, 1]
    float dehaze = 0.0f;       // [-1, 1]
    float sharpening = 0.0f;   // [-1, 1]
    float denoise = 0.0f;      // [0, 1]

    bool valid() const;
    bool active() const;
    bool gpuSupported() const;
    bool hasSpatialOps() const noexcept {
        return dehaze != 0.0f || denoise > 0.0f || clarity != 0.0f ||
               texture != 0.0f || sharpening != 0.0f;
    }
    bool operator==(const LocalMaskAdjustments& other) const noexcept;
};

struct LocalMaskLayer {
    std::string id;
    std::string name;
    bool enabled = true;
    bool inverted = false;
    float amount = 100.0f; // [0, 100]
    std::vector<MaskComponent> components; // 0..kLocalMaskMaxComponentsPerLayer
    LocalMaskAdjustments adjustments{};

    bool valid() const;
    bool active() const;
    bool maskActive() const;
    bool gpuSupported() const;
    bool needsGuide(bool forOverlay = false) const;
    size_t brushPointCount() const noexcept;
    bool operator==(const LocalMaskLayer& other) const noexcept;
};

struct LocalMaskStackOptions {
    std::vector<LocalMaskLayer> layers; // 0..kLocalMaskMaxLayers

    bool valid() const;
    bool active() const;
    bool gpuSupported() const;
    bool needsGuide(bool forOverlay = false) const;
    bool isDefault() const noexcept { return layers.empty(); }
    size_t totalBrushPoints() const noexcept;

    bool operator==(const LocalMaskStackOptions& other) const noexcept {
        return layers == other.layers;
    }
};

struct LocalMaskPreparedAnchors {
    std::vector<float> rgbaLum; // 4 floats (R, G, B, Luma) per brush point in deterministic active layer/component/stroke/point order
    uint64_t stackHash = 0;
    bool includesInactiveAdjustments = false;

    bool empty() const noexcept { return rgbaLum.empty(); }
    bool valid() const noexcept { return (rgbaLum.size() % 4u) == 0u; }
};

enum class LocalMaskCacheTargetKind : uint8_t {
    FullFrame = 0,
    RoiGuide = 1
};

struct LocalMaskPreparedCacheKey {
    uint64_t sourceIdentityKey = 0;
    LocalMaskCacheTargetKind targetKind = LocalMaskCacheTargetKind::FullFrame;
    int workingWidth = 0;
    int workingHeight = 0;
    uint64_t appearanceKey = 0;
    uint64_t spotHealHash = 0;
    uint64_t localMasksHash = 0;
    uint64_t calibHash = 0;
    uint64_t basicToneHash = 0;
    uint64_t defringeHash = 0;
    uint64_t analogDiffusionHash = 0;

    bool operator==(const LocalMaskPreparedCacheKey& other) const noexcept {
        return sourceIdentityKey == other.sourceIdentityKey &&
               targetKind == other.targetKind &&
               workingWidth == other.workingWidth &&
               workingHeight == other.workingHeight &&
               appearanceKey == other.appearanceKey &&
               spotHealHash == other.spotHealHash &&
               localMasksHash == other.localMasksHash &&
               calibHash == other.calibHash &&
               basicToneHash == other.basicToneHash &&
               defringeHash == other.defringeHash &&
               analogDiffusionHash == other.analogDiffusionHash;
    }
};

struct LocalMaskPreparedCache {
    bool valid = false;
    LocalMaskPreparedCacheKey key{};
    LocalMaskPreparedAnchors anchors{};

    const LocalMaskPreparedAnchors* find(const LocalMaskPreparedCacheKey& k) const noexcept {
        if (!valid || !(key == k)) return nullptr;
        return &anchors;
    }
    void store(const LocalMaskPreparedCacheKey& k, LocalMaskPreparedAnchors a) {
        key = k;
        anchors = std::move(a);
        valid = true;
    }
    void reset() noexcept {
        valid = false;
        key = LocalMaskPreparedCacheKey{};
        anchors = LocalMaskPreparedAnchors{};
    }
};

// Shared UTF-8 control-character-free validator used by mask/spot labels and IDs.
bool validLocalEditUtf8(const std::string& text, size_t maxBytes) noexcept;

uint64_t hashLocalMaskStack(const LocalMaskStackOptions& options) noexcept;
int computeLocalMaskRoiHalo(const LocalMaskStackOptions& options, int canvasW, int canvasH);
void computeLocalMaskWbGains(float temperature, float tint, float& outR, float& outG, float& outB) noexcept;

LocalMaskPreparedAnchors prepareLocalMaskAnchors(
    const ImageData& stage4Image,
    const LocalMaskStackOptions& options,
    const SubRectMap* roiMap = nullptr,
    bool includeInactiveAdjustments = false
);

// Thin single-source coordinate projection wrappers delegating to photo_geometry.
bool projectMaskPointOutputToSource(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const MaskPoint& outputNorm,
    MaskPoint& outSourceNorm
);
bool projectMaskPointSourceToOutput(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const MaskPoint& sourceNorm,
    MaskPoint& outOutputNorm
);

void applyLocalMasks(ImageData& image, const LocalMaskStackOptions& options, bool unbounded = false);
void applyLocalMasks(
    ImageData& image,
    const LocalMaskStackOptions& options,
    const SubRectMap& roiMap,
    const LocalMaskPreparedAnchors* precomputedAnchors,
    bool unbounded = false
);

// Evaluates uncropped stage-[5] scalar mask weights [0, 1] for view-only overlay preview.
bool evaluateLocalMaskOverlayWeights(
    const ImageData& stage4Image,
    const LocalMaskStackOptions& options,
    int32_t layerIndex,
    const char* layerId,
    const SubRectMap& roiMap,
    const LocalMaskPreparedAnchors* precomputedAnchors,
    std::vector<float>& outWeights
);

} // namespace sony2fuji
