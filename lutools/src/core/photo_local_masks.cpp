#include "photo_local_masks.h"

#include <cmath>

namespace sony2fuji {
namespace {

inline bool inRange(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

bool toneCurveConfigEqual(const ToneCurveConfig& a, const ToneCurveConfig& b) noexcept {
    if (a.mode != b.mode) return false;
    if (a.mode == ToneCurveMode::Legacy) return true;
    if (a.count != b.count || a.count > kToneCurveMaxPoints) return false;
    for (uint32_t i = 0; i < a.count; ++i) {
        if (a.points[i].x != b.points[i].x || a.points[i].y != b.points[i].y) {
            return false;
        }
    }
    return true;
}

} // namespace

bool validLocalEditUtf8(const std::string& text, size_t maxBytes) noexcept {
    if (text.size() > maxBytes) return false;
    if (text.find('\0') != std::string::npos) return false;
    size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c < 0x20u || c == 0x7Fu) return false;
        if (c <= 0x7Fu) {
            ++i;
            continue;
        }
        size_t extra = 0;
        uint32_t cp = 0;
        if ((c & 0xE0u) == 0xC0u) {
            if (c < 0xC2u) return false; // overlong
            cp = c & 0x1Fu;
            extra = 1;
        } else if ((c & 0xF0u) == 0xE0u) {
            cp = c & 0x0Fu;
            extra = 2;
        } else if ((c & 0xF8u) == 0xF0u) {
            if (c > 0xF4u) return false;
            cp = c & 0x07u;
            extra = 3;
        } else {
            return false;
        }
        if (i + extra >= text.size()) return false;
        for (size_t k = 1; k <= extra; ++k) {
            const auto cc = static_cast<unsigned char>(text[i + k]);
            if ((cc & 0xC0u) != 0x80u) return false;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if ((extra == 2 && cp < 0x800u) ||
            (extra == 3 && (cp < 0x10000u || cp > 0x10FFFFu)) ||
            (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

bool MaskPoint::validInRange(float lo, float hi) const noexcept {
    return inRange(x, lo, hi) && inRange(y, lo, hi);
}

bool LinearGradientMask::valid() const {
    return start.validInRange(kLocalMaskMinCoord, kLocalMaskMaxCoord) &&
           end.validInRange(kLocalMaskMinCoord, kLocalMaskMaxCoord) &&
           inRange(feather, 0.0f, 100.0f);
}

bool RadialGradientMask::valid() const {
    return center.validInRange(kLocalMaskMinCoord, kLocalMaskMaxCoord) &&
           inRange(radiusX, kLocalMaskMinRadialRadius, kLocalMaskMaxRadialRadius) &&
           inRange(radiusY, kLocalMaskMinRadialRadius, kLocalMaskMaxRadialRadius) &&
           inRange(rotationDeg, -180.0f, 180.0f) &&
           inRange(feather, 0.0f, 100.0f) &&
           inRange(midpoint, 0.0f, 100.0f);
}

bool BrushStroke::valid() const {
    if (!inRange(radius, kLocalMaskMinBrushRadius, kLocalMaskMaxBrushRadius)) return false;
    if (!inRange(feather, 0.0f, 100.0f)) return false;
    if (!inRange(flow, 0.0f, 100.0f)) return false;
    if (!inRange(density, 0.0f, 100.0f)) return false;
    if (points.empty() || points.size() > kLocalMaskMaxPointsPerStroke) return false;
    for (const auto& pt : points) {
        if (!pt.validInRange(kLocalMaskBrushMinCoord, kLocalMaskBrushMaxCoord)) return false;
    }
    return true;
}

bool BrushMask::valid() const {
    if (strokes.size() > kLocalMaskMaxStrokesPerBrush) return false;
    size_t total = 0;
    for (const auto& s : strokes) {
        if (!s.valid()) return false;
        if (s.points.size() > kLocalMaskMaxTotalBrushPoints - total) return false;
        total += s.points.size();
    }
    return true;
}

size_t BrushMask::totalPoints() const noexcept {
    size_t total = 0;
    for (const auto& s : strokes) {
        total += s.points.size();
    }
    return total;
}

bool LuminanceRangeMask::valid() const {
    return inRange(low, 0.0f, 1.0f) &&
           inRange(high, 0.0f, 1.0f) &&
           low <= high &&
           inRange(lowFeather, 0.0f, 1.0f) &&
           inRange(highFeather, 0.0f, 1.0f);
}

bool ColorRangeMask::valid() const {
    return std::isfinite(srcHue) && srcHue >= 0.0f && srcHue < 360.0f &&
           inRange(srcSaturation, 0.0f, 1.0f) &&
           inRange(srcLuminance, 0.0f, 1.0f) &&
           inRange(range, 0.0f, 100.0f) &&
           inRange(hueRange, 0.0f, 100.0f) &&
           inRange(satRange, 0.0f, 100.0f) &&
           inRange(lumRange, 0.0f, 100.0f);
}

bool LowSatProtectMask::valid() const {
    return inRange(threshold, 0.0f, 1.0f) &&
           inRange(feather, 0.0f, 1.0f) &&
           inRange(strength, 0.0f, 100.0f);
}

bool MaskComponent::valid() const {
    if (!validLocalEditUtf8(id, kLocalMaskMaxIdBytes)) return false;
    if (op != MaskBooleanOp::Add && op != MaskBooleanOp::Subtract && op != MaskBooleanOp::Intersect) {
        return false;
    }
    if (!inRange(opacity, 0.0f, 100.0f)) return false;
    switch (kind) {
        case MaskComponentKind::LinearGradient: return linear.valid();
        case MaskComponentKind::RadialGradient: return radial.valid();
        case MaskComponentKind::Brush:          return brush.valid();
        case MaskComponentKind::LuminanceRange: return luminanceRange.valid();
        case MaskComponentKind::ColorRange:     return colorRange.valid();
        case MaskComponentKind::LowSatProtect:  return lowSatProtect.valid();
    }
    return false;
}

bool MaskComponent::operator==(const MaskComponent& other) const noexcept {
    if (id != other.id || kind != other.kind || op != other.op ||
        enabled != other.enabled || inverted != other.inverted ||
        opacity != other.opacity) {
        return false;
    }
    switch (kind) {
        case MaskComponentKind::LinearGradient: return linear == other.linear;
        case MaskComponentKind::RadialGradient: return radial == other.radial;
        case MaskComponentKind::Brush:          return brush == other.brush;
        case MaskComponentKind::LuminanceRange: return luminanceRange == other.luminanceRange;
        case MaskComponentKind::ColorRange:     return colorRange == other.colorRange;
        case MaskComponentKind::LowSatProtect:  return lowSatProtect == other.lowSatProtect;
    }
    return false;
}

bool LocalMaskAdjustments::valid() const {
    return inRange(exposureEv, -4.0f, 4.0f) &&
           inRange(contrast, -1.0f, 1.0f) &&
           inRange(highlights, -1.0f, 1.0f) &&
           inRange(shadows, -1.0f, 1.0f) &&
           inRange(blackPoint, -1.0f, 1.0f) &&
           inRange(whitePoint, -1.0f, 1.0f) &&
           inRange(temperature, -100.0f, 100.0f) &&
           inRange(tint, -100.0f, 100.0f) &&
           validToneCurve(toneCurve, ToneCurveEndpoints::Free) &&
           inRange(saturation, -1.0f, 1.0f) &&
           inRange(hueShift, -180.0f, 180.0f) &&
           inRange(texture, -1.0f, 1.0f) &&
           inRange(clarity, -1.0f, 1.0f) &&
           inRange(dehaze, -1.0f, 1.0f) &&
           inRange(sharpening, -1.0f, 1.0f) &&
           inRange(denoise, 0.0f, 1.0f);
}

bool LocalMaskAdjustments::active() const {
    if (exposureEv != 0.0f || contrast != 0.0f || highlights != 0.0f || shadows != 0.0f ||
        blackPoint != 0.0f || whitePoint != 0.0f || temperature != 0.0f || tint != 0.0f ||
        saturation != 0.0f || hueShift != 0.0f || texture != 0.0f || clarity != 0.0f ||
        dehaze != 0.0f || sharpening != 0.0f || denoise != 0.0f) {
        return true;
    }
    if (toneCurve.mode == ToneCurveMode::Custom && validToneCurve(toneCurve, ToneCurveEndpoints::Free)) {
        return ToneCurve(toneCurve, ToneCurveEndpoints::Free).active();
    }
    return false;
}

bool LocalMaskAdjustments::operator==(const LocalMaskAdjustments& other) const noexcept {
    return exposureEv == other.exposureEv &&
           contrast == other.contrast &&
           highlights == other.highlights &&
           shadows == other.shadows &&
           blackPoint == other.blackPoint &&
           whitePoint == other.whitePoint &&
           temperature == other.temperature &&
           tint == other.tint &&
           toneCurveConfigEqual(toneCurve, other.toneCurve) &&
           saturation == other.saturation &&
           hueShift == other.hueShift &&
           texture == other.texture &&
           clarity == other.clarity &&
           dehaze == other.dehaze &&
           sharpening == other.sharpening &&
           denoise == other.denoise;
}

bool LocalMaskLayer::valid() const {
    if (!validLocalEditUtf8(id, kLocalMaskMaxIdBytes)) return false;
    if (!validLocalEditUtf8(name, kLocalMaskMaxNameBytes)) return false;
    if (!inRange(amount, 0.0f, 100.0f)) return false;
    if (components.size() > kLocalMaskMaxComponentsPerLayer) return false;
    size_t totalPoints = 0;
    for (const auto& c : components) {
        if (!c.valid()) return false;
        const size_t pts = c.brushPointCount();
        if (pts > kLocalMaskMaxTotalBrushPoints - totalPoints) return false;
        totalPoints += pts;
    }
    return adjustments.valid();
}

bool LocalMaskLayer::active() const {
    if (!enabled || amount <= 0.0f || !adjustments.active()) return false;
    if (inverted) return true;
    for (const auto& c : components) {
        if (c.enabled && c.opacity > 0.0f) return true;
    }
    return false;
}

size_t LocalMaskLayer::brushPointCount() const noexcept {
    size_t total = 0;
    for (const auto& c : components) {
        total += c.brushPointCount();
    }
    return total;
}

bool LocalMaskLayer::operator==(const LocalMaskLayer& other) const noexcept {
    return id == other.id &&
           name == other.name &&
           enabled == other.enabled &&
           inverted == other.inverted &&
           amount == other.amount &&
           components == other.components &&
           adjustments == other.adjustments;
}

bool LocalMaskStackOptions::valid() const {
    if (layers.size() > kLocalMaskMaxLayers) return false;
    size_t totalPoints = 0;
    for (const auto& layer : layers) {
        if (!layer.valid()) return false;
        const size_t pts = layer.brushPointCount();
        if (pts > kLocalMaskMaxTotalBrushPoints - totalPoints) return false;
        totalPoints += pts;
    }
    return true;
}

bool LocalMaskStackOptions::active() const {
    for (const auto& layer : layers) {
        if (layer.active()) return true;
    }
    return false;
}

size_t LocalMaskStackOptions::totalBrushPoints() const noexcept {
    size_t total = 0;
    for (const auto& layer : layers) {
        total += layer.brushPointCount();
    }
    return total;
}

bool projectMaskPointOutputToSource(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const MaskPoint& outputNorm,
    MaskPoint& outSourceNorm
) {
    if (!std::isfinite(outputNorm.x) || !std::isfinite(outputNorm.y)) return false;
    double sx = 0.0;
    double sy = 0.0;
    if (!geometryOutputNormToSourceNorm(
            sourceWidth, sourceHeight, geometry,
            static_cast<double>(outputNorm.x), static_cast<double>(outputNorm.y), sx, sy)) {
        return false;
    }
    MaskPoint mapped{static_cast<float>(sx), static_cast<float>(sy)};
    if (!mapped.validInRange(kLocalMaskMinCoord, kLocalMaskMaxCoord)) return false;
    outSourceNorm = mapped;
    return true;
}

bool projectMaskPointSourceToOutput(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const MaskPoint& sourceNorm,
    MaskPoint& outOutputNorm
) {
    if (!sourceNorm.validInRange(kLocalMaskMinCoord, kLocalMaskMaxCoord)) return false;
    double ox = 0.0;
    double oy = 0.0;
    if (!geometrySourceNormToOutputNorm(
            sourceWidth, sourceHeight, geometry,
            static_cast<double>(sourceNorm.x), static_cast<double>(sourceNorm.y), ox, oy)) {
        return false;
    }
    if (!std::isfinite(ox) || !std::isfinite(oy)) return false;
    outOutputNorm = MaskPoint{static_cast<float>(ox), static_cast<float>(oy)};
    return true;
}

void applyLocalMasks(ImageData&, const LocalMaskStackOptions& options) {
    // Wave 0 contract freeze (#777): zero-value exact bypass and no-op stub until Wave 1A (#778).
    if (!options.valid() || !options.active()) return;
}

} // namespace sony2fuji
