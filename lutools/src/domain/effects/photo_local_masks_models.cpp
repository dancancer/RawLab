#include "domain/effects/photo_local_masks.h"

#include <cmath>
#include <cstring>

namespace sony2fuji {
namespace {

inline bool inRange(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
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
            if (c < 0xC2u) return false;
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
    if (!inRange(radius, kLocalMaskMinBrushRadius, kLocalMaskMaxBrushRadius) ||
        !inRange(feather, 0.0f, 100.0f) || !inRange(flow, 0.0f, 100.0f) ||
        !inRange(density, 0.0f, 100.0f) || points.empty() || points.size() > kLocalMaskMaxPointsPerStroke) return false;
    for (const auto& pt : points) if (!pt.validInRange(kLocalMaskBrushMinCoord, kLocalMaskBrushMaxCoord)) return false;
    return true;
}

bool BrushMask::valid() const {
    if (strokes.size() > kLocalMaskMaxStrokesPerBrush) return false;
    size_t total = 0;
    for (const auto& s : strokes) {
        if (!s.valid() || s.points.size() > kLocalMaskMaxTotalBrushPoints - total) return false;
        total += s.points.size();
    }
    return true;
}

size_t BrushMask::totalPoints() const noexcept {
    size_t total = 0;
    for (const auto& s : strokes) total += s.points.size();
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
        case MaskComponentKind::Raster:         return raster.valid();
    }
    return false;
}

bool MaskComponent::operator==(const MaskComponent& other) const noexcept {
    if (id != other.id || kind != other.kind || op != other.op ||
        enabled != other.enabled || inverted != other.inverted || opacity != other.opacity) return false;
    switch (kind) {
        case MaskComponentKind::LinearGradient: return linear == other.linear;
        case MaskComponentKind::RadialGradient: return radial == other.radial;
        case MaskComponentKind::Brush:          return brush == other.brush;
        case MaskComponentKind::LuminanceRange: return luminanceRange == other.luminanceRange;
        case MaskComponentKind::ColorRange:     return colorRange == other.colorRange;
        case MaskComponentKind::LowSatProtect:  return lowSatProtect == other.lowSatProtect;
        case MaskComponentKind::Raster:         return raster == other.raster;
    }
    return false;
}

} // namespace sony2fuji
