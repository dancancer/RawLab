#pragma once

#include "core/photo_geometry.h"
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

// Wave 0 contract stub: exact zero-value bypass until Wave 1B (#779).
void applySpotHeal(ImageData& image, const SpotHealOptions& options);

} // namespace sony2fuji
