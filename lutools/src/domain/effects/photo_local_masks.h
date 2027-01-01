#pragma once

#include "domain/color/photo_gamut.h"
#include "domain/effects/raster_mask.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/tone/photo_tone_curve.h"
#include "sony2fuji/common.h"
#include "sony2fuji/processing_version.h"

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
    LowSatProtect = 5,
    Raster = 6
};

struct MaskPoint {
    float x = 0.5f;
    float y = 0.5f;

    bool validInRange(float lo, float hi) const noexcept;
    bool operator==(const MaskPoint& other) const noexcept {
        return x == other.x && y == other.y;
    }
};

struct LinearGradientMask {
    MaskPoint start{0.5f, 0.0f};
    MaskPoint end{0.5f, 1.0f};
    float feather = 100.0f;

    bool valid() const;
    bool operator==(const LinearGradientMask& other) const noexcept {
        return start == other.start && end == other.end && feather == other.feather;
    }
};

struct RadialGradientMask {
    MaskPoint center{0.5f, 0.5f};
    float radiusX = 0.25f;
    float radiusY = 0.25f;
    float rotationDeg = 0.0f;
    float feather = 50.0f;
    float midpoint = 50.0f;

    bool valid() const;
    bool operator==(const RadialGradientMask& other) const noexcept {
        return center == other.center && radiusX == other.radiusX && radiusY == other.radiusY &&
               rotationDeg == other.rotationDeg && feather == other.feather &&
               midpoint == other.midpoint;
    }
};

struct BrushStroke {
    float radius = 0.03f;
    float feather = 50.0f;
    float flow = 100.0f;
    float density = 100.0f;
    bool autoMask = false;
    bool erase = false;
    std::vector<MaskPoint> points;

    bool valid() const;
    bool operator==(const BrushStroke& other) const noexcept {
        return radius == other.radius && feather == other.feather &&
               flow == other.flow && density == other.density &&
               autoMask == other.autoMask && erase == other.erase &&
               points == other.points;
    }
};

struct BrushMask {
    std::vector<BrushStroke> strokes;

    bool valid() const;
    size_t totalPoints() const noexcept;
    bool operator==(const BrushMask& other) const noexcept {
        return strokes == other.strokes;
    }
};

struct LuminanceRangeMask {
    float low = 0.0f;
    float high = 1.0f;
    float lowFeather = 0.1f;
    float highFeather = 0.1f;

    bool valid() const;
    bool operator==(const LuminanceRangeMask& other) const noexcept {
        return low == other.low && high == other.high &&
               lowFeather == other.lowFeather && highFeather == other.highFeather;
    }
};

struct ColorRangeMask {
    float srcHue = 0.0f;
    float srcSaturation = 0.5f;
    float srcLuminance = 0.5f;
    float range = 50.0f;
    float hueRange = 50.0f;
    float satRange = 50.0f;
    float lumRange = 50.0f;

    bool valid() const;
    bool operator==(const ColorRangeMask& other) const noexcept {
        return srcHue == other.srcHue && srcSaturation == other.srcSaturation &&
               srcLuminance == other.srcLuminance && range == other.range &&
               hueRange == other.hueRange && satRange == other.satRange &&
               lumRange == other.lumRange;
    }
};

struct LowSatProtectMask {
    float threshold = 0.35f;
    float feather = 0.25f;
    float strength = 100.0f;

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
    float opacity = 100.0f;

    LinearGradientMask linear{};
    RadialGradientMask radial{};
    BrushMask brush{};
    LuminanceRangeMask luminanceRange{};
    ColorRangeMask colorRange{};
    LowSatProtectMask lowSatProtect{};
    RasterMask raster{};

    bool valid() const;
    size_t brushPointCount() const noexcept {
        return kind == MaskComponentKind::Brush ? brush.totalPoints() : 0u;
    }
    bool operator==(const MaskComponent& other) const noexcept;
};

struct LocalMaskAdjustments {
    float exposureEv = 0.0f;
    float contrast = 0.0f;
    float highlights = 0.0f;
    float shadows = 0.0f;
    float blackPoint = 0.0f;
    float whitePoint = 0.0f;
    float temperature = 0.0f;
    float tint = 0.0f;
    ToneCurveConfig toneCurve{};
    float saturation = 0.0f;
    float hueShift = 0.0f;
    float texture = 0.0f;
    float clarity = 0.0f;
    float dehaze = 0.0f;
    float sharpening = 0.0f;
    float denoise = 0.0f;

    bool valid() const;
    bool active() const;
    bool hasExposureOrWb() const noexcept {
        return exposureEv != 0.0f || temperature != 0.0f || tint != 0.0f;
    }
    bool activeIgnoringDehaze() const;
    bool activeIgnoringPostLookV5() const;
    bool activeIgnoringPostLookAndExpWbV5() const;
    bool activeBeforeClarityV5() const { return dehaze != 0.0f || contrast != 0.0f || activeIgnoringPostLookV5(); }
    bool activeBeforeTextureV5() const { return clarity != 0.0f || activeBeforeClarityV5(); }
    bool gpuSupported() const;
    bool hasSpatialOps() const noexcept {
        return dehaze != 0.0f || denoise > 0.0f || clarity != 0.0f ||
               texture != 0.0f || sharpening != 0.0f;
    }
    bool hasSpatialOpsIgnoringPostLookV5() const noexcept {
        return denoise > 0.0f || sharpening != 0.0f;
    }
    bool operator==(const LocalMaskAdjustments& other) const noexcept;
};

struct LocalMaskLayer {
    std::string id;
    std::string name;
    bool enabled = true;
    bool inverted = false;
    float amount = 100.0f;
    std::vector<MaskComponent> components;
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
    std::vector<LocalMaskLayer> layers;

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
    std::vector<float> rgbaLum;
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

bool validLocalEditUtf8(const std::string& text, size_t maxBytes) noexcept;

uint64_t hashLocalMaskStack(const LocalMaskStackOptions& options) noexcept;
uint64_t hashLocalMaskStackPreLook(const LocalMaskStackOptions& options, bool basicV5) noexcept;
uint64_t hashLocalMaskStackBeforeClarityV5(const LocalMaskStackOptions& options, bool basicV5) noexcept;
uint64_t hashLocalMaskStackBeforeTextureV5(const LocalMaskStackOptions& options, bool basicV5) noexcept;
int computeLocalMaskRoiHalo(const LocalMaskStackOptions& options, int canvasW, int canvasH, bool basicV5 = false);
void computeLocalMaskWbGains(float temperature, float tint, float& outR, float& outG, float& outB) noexcept;

LocalMaskPreparedAnchors prepareLocalMaskAnchors(
    const ImageData& stage4Image,
    const LocalMaskStackOptions& options,
    const SubRectMap* roiMap = nullptr,
    bool includeInactiveAdjustments = false
);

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

struct BasicToneV3Field;
struct ClarityField;
struct DehazeAnalysis;
struct TextureV5Field;

struct LocalMaskSavedWeights {
    int width = 0;
    int height = 0;
    int layerCount = 0;
    std::vector<int> layerSlot; // indexed by active layer order; -1 if layer does not save weights
    std::vector<uint16_t> data; // layerCount * width * height; q = round(clamp(w,0,1) * 65535)

    bool empty() const noexcept { return layerCount <= 0 || width <= 0 || height <= 0 || data.empty(); }
    void allocate(int w, int h, int count) {
        width = w; height = h; layerCount = count;
        data.assign(static_cast<size_t>(std::max(0, count)) * static_cast<size_t>(std::max(0, w)) *
                    static_cast<size_t>(std::max(0, h)), 0u);
    }
    uint16_t* plane(int slot) noexcept {
        return data.data() + static_cast<size_t>(slot) * static_cast<size_t>(width) * static_cast<size_t>(height);
    }
    const uint16_t* plane(int slot) const noexcept {
        return data.data() + static_cast<size_t>(slot) * static_cast<size_t>(width) * static_cast<size_t>(height);
    }
};

inline bool localMasksNeedBasicV5Field(ProcessingVersion version, const LocalMaskStackOptions& options) noexcept {
    if (!usesBasicV5Controls(version) || !options.active()) return false;
    for (const auto& layer : options.layers) {
        if (layer.active() && (layer.adjustments.highlights != 0.0f || layer.adjustments.shadows != 0.0f)) return true;
    }
    return false;
}

inline bool localMasksNeedBasicV5Dehaze(ProcessingVersion version, const LocalMaskStackOptions& options) noexcept {
    if (!usesBasicV5Controls(version) || !options.valid()) return false;
    for (const auto& layer : options.layers) {
        if (layer.maskActive() && layer.adjustments.dehaze != 0.0f) return true;
    }
    return false;
}

inline bool localMasksNeedBasicV5Contrast(ProcessingVersion version, const LocalMaskStackOptions& options) noexcept {
    if (!usesBasicV5Controls(version) || !options.valid()) return false;
    for (const auto& layer : options.layers) {
        if (layer.maskActive() && layer.adjustments.contrast != 0.0f) return true;
    }
    return false;
}

inline bool localMasksNeedBasicV5Texture(ProcessingVersion version, const LocalMaskStackOptions& options) noexcept {
    if (!usesBasicV5Controls(version) || !options.valid()) return false;
    for (const auto& layer : options.layers) {
        if (layer.maskActive() && layer.adjustments.texture != 0.0f) return true;
    }
    return false;
}

inline bool localMasksNeedBasicV5Clarity(ProcessingVersion version, const LocalMaskStackOptions& options) noexcept {
    if (!usesBasicV5Controls(version) || !options.valid()) return false;
    for (const auto& layer : options.layers) {
        if (layer.maskActive() && layer.adjustments.clarity != 0.0f) return true;
    }
    return false;
}

inline bool localMasksNeedBasicV5PostLook(ProcessingVersion version, const LocalMaskStackOptions& options) noexcept {
    return localMasksNeedBasicV5Dehaze(version, options) || localMasksNeedBasicV5Contrast(version, options) ||
           localMasksNeedBasicV5Clarity(version, options) || localMasksNeedBasicV5Texture(version, options);
}

inline bool localMaskLayerReadsPixelColor(const LocalMaskLayer& layer) noexcept {
    for (const auto& comp : layer.components) {
        if (!comp.enabled || comp.opacity <= 0.0f) continue;
        if (comp.kind == MaskComponentKind::LuminanceRange || comp.kind == MaskComponentKind::ColorRange ||
            comp.kind == MaskComponentKind::LowSatProtect) return true;
        if (comp.kind == MaskComponentKind::Brush) {
            for (const auto& st : comp.brush.strokes) {
                if (st.autoMask && !st.points.empty()) return true;
            }
        }
    }
    return false;
}

inline bool localMaskStackHasDisplayV5ExpWb(
    ProcessingVersion version,
    const LocalMaskStackOptions& options,
    bool displayInput
) noexcept {
    if (!displayInput || !usesBasicV5Controls(version) || !options.valid()) return false;
    for (const auto& layer : options.layers) {
        if (layer.active() && layer.adjustments.hasExposureOrWb()) return true;
    }
    return false;
}

inline bool localMaskLayerNeedsSavedWeightV5(
    ProcessingVersion version,
    const LocalMaskLayer& layer,
    bool stackHasDisplayV5ExpWb = false
) noexcept {
    if (!usesBasicV5Controls(version) || !layer.maskActive() || !localMaskLayerReadsPixelColor(layer)) {
        return false;
    }
    const bool hasPostLook = layer.adjustments.dehaze != 0.0f || layer.adjustments.contrast != 0.0f ||
                             layer.adjustments.clarity != 0.0f || layer.adjustments.texture != 0.0f;
    if (hasPostLook) return true;
    return stackHasDisplayV5ExpWb && layer.adjustments.activeIgnoringPostLookAndExpWbV5();
}

inline uint32_t countSavedWeightLayersV5(
    ProcessingVersion version,
    const LocalMaskStackOptions& options,
    bool displayInput = false
) noexcept {
    if (!usesBasicV5Controls(version) || !options.valid()) return 0u;
    const bool stackHasExpWb = localMaskStackHasDisplayV5ExpWb(version, options, displayInput);
    uint32_t count = 0u;
    for (const auto& layer : options.layers) {
        if (localMaskLayerNeedsSavedWeightV5(version, layer, stackHasExpWb)) ++count;
    }
    return count;
}

inline bool localMasksPostLookV5ReadsColor(
    ProcessingVersion version,
    const LocalMaskStackOptions& options,
    bool displayInput = false
) noexcept {
    return countSavedWeightLayersV5(version, options, displayInput) > 0u;
}

inline bool localMasksHavePreLookWork(ProcessingVersion version, const LocalMaskStackOptions& options) noexcept {
    if (!options.active()) return false;
    if (!usesBasicV5Controls(version)) return true;
    for (const auto& layer : options.layers) {
        if (layer.maskActive() && (layer.adjustments.activeIgnoringPostLookV5() ||
            localMaskLayerNeedsSavedWeightV5(version, layer))) return true;
    }
    return false;
}

void applyLocalMasksPostLookDehazeV5(
    ImageData& image,
    const LocalMaskStackOptions& options,
    const DehazeAnalysis& dehazeAnalysis,
    const SubRectMap& roiMap = {},
    const LocalMaskPreparedAnchors* precomputedAnchors = nullptr,
    const LocalMaskSavedWeights* savedWeights = nullptr
);

void applyLocalMasksPostLookContrastV5(
    ImageData& image,
    const LocalMaskStackOptions& options,
    TargetGamut targetGamut = TargetGamut::sRGB,
    const SubRectMap& roiMap = {},
    const LocalMaskPreparedAnchors* precomputedAnchors = nullptr,
    const LocalMaskSavedWeights* savedWeights = nullptr
);

void applyLocalMasksPostLookTextureV5(
    ImageData& image,
    const LocalMaskStackOptions& options,
    int origWidth = 0,
    int origHeight = 0,
    TargetGamut targetGamut = TargetGamut::sRGB,
    const SubRectMap& roiMap = {},
    const LocalMaskPreparedAnchors* precomputedAnchors = nullptr,
    const LocalMaskSavedWeights* savedWeights = nullptr,
    TextureV5Field* cache = nullptr
);

void applyLocalMasksPostLookClarityV5(
    ImageData& image,
    const LocalMaskStackOptions& options,
    const ClarityField& clarityField,
    const SubRectMap& roiMap = {},
    const LocalMaskPreparedAnchors* precomputedAnchors = nullptr,
    const LocalMaskSavedWeights* savedWeights = nullptr
);

void applyLocalMasks(ImageData& image, const LocalMaskStackOptions& options, bool unbounded = false, bool basicV5 = false,
                     const BasicToneV3Field* basicField = nullptr, bool displayInput = false);
void applyLocalMasks(
    ImageData& image,
    const LocalMaskStackOptions& options,
    const SubRectMap& roiMap,
    const LocalMaskPreparedAnchors* precomputedAnchors,
    bool unbounded = false,
    bool basicV5 = false,
    const BasicToneV3Field* basicField = nullptr,
    bool displayInput = false,
    LocalMaskSavedWeights* savedWeightsOut = nullptr
);

bool evaluateLocalMaskOverlayWeights(
    const ImageData& stage4Image,
    const LocalMaskStackOptions& options,
    int32_t layerIndex,
    const char* layerId,
    const SubRectMap& roiMap,
    const LocalMaskPreparedAnchors* precomputedAnchors,
    std::vector<float>& outWeights
);

}
