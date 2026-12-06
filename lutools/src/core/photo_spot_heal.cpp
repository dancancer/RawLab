#include "photo_spot_heal.h"
#include "photo_local_masks.h"

#include <cmath>

namespace sony2fuji {
namespace {

bool inRange(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

} // namespace

bool SpotHealPoint::valid() const {
    return inRange(x, 0.0f, 1.0f) && inRange(y, 0.0f, 1.0f);
}

bool SpotHealItem::valid() const {
    if (!validLocalEditUtf8(id, kSpotHealMaxIdBytes)) return false;
    if (mode != SpotHealMode::Heal && mode != SpotHealMode::Clone) return false;
    if (shape != SpotHealShape::Circle && shape != SpotHealShape::Stroke) return false;
    if (sourceMode != SpotHealSourceMode::Auto && sourceMode != SpotHealSourceMode::Manual) return false;
    if (!inRange(radius, kSpotHealMinRadius, kSpotHealMaxRadius)) return false;
    if (!inRange(feather, 0.0f, 100.0f)) return false;
    if (!inRange(opacity, 0.0f, 100.0f)) return false;
    if (!target.valid()) return false;
    if (!source.valid()) return false;
    if (shape == SpotHealShape::Circle) {
        if (!points.empty()) return false;
    } else {
        if (points.size() < 2u || points.size() > kSpotHealMaxPointsPerStroke) return false;
        for (const auto& pt : points) {
            if (!pt.valid()) return false;
        }
    }
    return true;
}

bool SpotHealItem::operator==(const SpotHealItem& other) const noexcept {
    return id == other.id &&
           mode == other.mode &&
           shape == other.shape &&
           sourceMode == other.sourceMode &&
           enabled == other.enabled &&
           radius == other.radius &&
           feather == other.feather &&
           opacity == other.opacity &&
           target == other.target &&
           source == other.source &&
           points == other.points;
}

size_t SpotHealOptions::totalStrokePoints() const noexcept {
    size_t total = 0;
    for (const auto& item : items) {
        total += item.points.size();
    }
    return total;
}

bool SpotHealOptions::valid() const {
    if (items.size() > kSpotHealMaxItems) return false;
    size_t totalPoints = 0;
    for (const auto& item : items) {
        if (!item.valid()) return false;
        if (item.points.size() > kSpotHealMaxTotalPoints - totalPoints) return false;
        totalPoints += item.points.size();
    }
    return true;
}

bool SpotHealOptions::active() const noexcept {
    for (const auto& item : items) {
        if (item.active()) return true;
    }
    return false;
}

bool projectSpotHealPointOutputToSource(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const SpotHealPoint& outputNorm,
    SpotHealPoint& outSourceNorm
) {
    if (!std::isfinite(outputNorm.x) || !std::isfinite(outputNorm.y)) return false;
    double sx = 0.0;
    double sy = 0.0;
    if (!geometryOutputNormToSourceNorm(
            sourceWidth, sourceHeight, geometry,
            static_cast<double>(outputNorm.x), static_cast<double>(outputNorm.y), sx, sy)) {
        return false;
    }
    SpotHealPoint mapped{static_cast<float>(sx), static_cast<float>(sy)};
    if (!mapped.valid()) return false;
    outSourceNorm = mapped;
    return true;
}

bool projectSpotHealPointSourceToOutput(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const SpotHealPoint& sourceNorm,
    SpotHealPoint& outOutputNorm
) {
    if (!sourceNorm.valid()) return false;
    double ox = 0.0;
    double oy = 0.0;
    if (!geometrySourceNormToOutputNorm(
            sourceWidth, sourceHeight, geometry,
            static_cast<double>(sourceNorm.x), static_cast<double>(sourceNorm.y), ox, oy)) {
        return false;
    }
    if (!std::isfinite(ox) || !std::isfinite(oy)) return false;
    outOutputNorm = SpotHealPoint{static_cast<float>(ox), static_cast<float>(oy)};
    return true;
}

void applySpotHeal(ImageData&, const SpotHealOptions& options) {
    // Wave 0 contract freeze (#777): zero-value exact bypass and no-op stub until Wave 1B (#779).
    if (!options.valid() || !options.active()) return;
}

} // namespace sony2fuji
