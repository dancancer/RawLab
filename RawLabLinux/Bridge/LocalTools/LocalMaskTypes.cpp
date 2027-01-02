#include "LocalMaskTypes.h"

#include <QTextBoundaryFinder>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rawlab {
namespace {

inline float normZeroF(float v) noexcept { return v == 0.0f ? 0.0f : v; }

inline bool floatBitsEq(float a, float b) noexcept {
    uint32_t ua = 0u;
    uint32_t ub = 0u;
    const float na = normZeroF(a);
    const float nb = normZeroF(b);
    std::memcpy(&ua, &na, sizeof(ua));
    std::memcpy(&ub, &nb, sizeof(ub));
    return ua == ub;
}

inline float clampF(double v, float lo, float hi, float fallback) noexcept {
    if (!std::isfinite(v)) return fallback;
    return normZeroF(static_cast<float>(std::clamp(v, static_cast<double>(lo), static_cast<double>(hi))));
}

inline float clampHueDeg(double raw) noexcept {
    if (!std::isfinite(raw)) return 0.0f;
    double w = std::fmod(raw, 360.0);
    if (w < 0.0) w += 360.0;
    if (w >= 360.0) w = 0.0;
    float f = normZeroF(static_cast<float>(w));
    if (!std::isfinite(f) || f < 0.0f || f >= 360.0f) f = 0.0f;
    return f;
}

inline MaskPoint clampPoint(const MaskPoint& p, float lo, float hi, float defX = 0.5f, float defY = 0.5f) noexcept {
    return MaskPoint{clampF(p.x, lo, hi, defX), clampF(p.y, lo, hi, defY)};
}

}  // namespace

std::string sanitizeLocalEditUtf8(std::string_view raw, size_t maxBytes) {
    if (raw.empty() || maxBytes == 0u) return {};
    std::string out;
    out.reserve(std::min(raw.size(), maxBytes));
    size_t i = 0u;
    while (i < raw.size()) {
        const unsigned char b0 = static_cast<unsigned char>(raw[i]);
        if (b0 < 0x80u) {
            ++i;
            if (b0 < 32u || b0 == 127u) continue;
            if (out.size() + 1u > maxBytes) break;
            out.push_back(static_cast<char>(b0));
            continue;
        }
        size_t seqLen = 0u;
        uint32_t cp = 0u;
        if ((b0 & 0xE0u) == 0xC0u) { seqLen = 2u; cp = b0 & 0x1Fu; }
        else if ((b0 & 0xF0u) == 0xE0u) { seqLen = 3u; cp = b0 & 0x0Fu; }
        else if ((b0 & 0xF8u) == 0xF0u) { seqLen = 4u; cp = b0 & 0x07u; }
        else { ++i; continue; }
        if (i + seqLen > raw.size()) break;
        bool valid = true;
        for (size_t k = 1u; k < seqLen; ++k) {
            const unsigned char bk = static_cast<unsigned char>(raw[i + k]);
            if ((bk & 0xC0u) != 0x80u) { valid = false; break; }
            cp = (cp << 6u) | (bk & 0x3Fu);
        }
        if (!valid ||
            (seqLen == 2u && cp < 0x80u) ||
            (seqLen == 3u && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))) ||
            (seqLen == 4u && (cp < 0x10000u || cp > 0x10FFFFu))) {
            ++i;
            continue;
        }
        if (out.size() + seqLen > maxBytes) break;
        out.append(raw.data() + i, seqLen);
        i += seqLen;
    }
    return out;
}

std::string duplicatedMaskLayerName(std::string_view baseName, std::string_view suffix, size_t maxBytes) {
    const auto clampGraphemes = [](std::string_view raw, size_t limit) -> std::string {
        const std::string clean = sanitizeLocalEditUtf8(raw, raw.size());
        const QString trimmed = QString::fromUtf8(clean.data(), static_cast<qsizetype>(clean.size())).trimmed();
        if (trimmed.isEmpty() || limit == 0u) return {};
        const QByteArray fullUtf8 = trimmed.toUtf8();
        if (static_cast<size_t>(fullUtf8.size()) <= limit) return fullUtf8.toStdString();

        // 按字素簇截断，避免拆断中文字符或组合表情符号。
        QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, trimmed);
        qsizetype lastFit = 0;
        for (qsizetype pos = finder.toNextBoundary(); pos != -1; pos = finder.toNextBoundary()) {
            const QByteArray prefixUtf8 = trimmed.left(pos).toUtf8();
            if (static_cast<size_t>(prefixUtf8.size()) > limit) break;
            lastFit = pos;
        }
        return trimmed.left(lastFit).trimmed().toUtf8().toStdString();
    };

    const std::string cleanSuffix = clampGraphemes(suffix, maxBytes);
    const std::string cleanBase = clampGraphemes(baseName, maxBytes);
    if (cleanSuffix.empty()) return cleanBase;
    if (cleanBase.empty()) return cleanSuffix;
    const std::string joined = cleanBase + " " + cleanSuffix;
    if (joined.size() <= maxBytes) return joined;
    const std::string tail = " " + cleanSuffix;
    if (tail.size() >= maxBytes) return cleanSuffix;
    const std::string truncatedBase = clampGraphemes(cleanBase, maxBytes - tail.size());
    if (truncatedBase.empty()) return cleanSuffix;
    return truncatedBase + tail;
}

std::string generateLocalEditId(std::string_view prefix) {
    const QString hex = QUuid::createUuid().toString(QUuid::Id128).left(12);
    std::string combined;
    combined.reserve(prefix.size() + 13u);
    combined.append(prefix);
    if (!prefix.empty()) combined.push_back('_');
    combined.append(hex.toStdString());
    return sanitizeLocalEditUtf8(combined, kLocalMaskMaxIdBytes);
}

bool MaskPoint::operator==(const MaskPoint& other) const noexcept {
    return floatBitsEq(x, other.x) && floatBitsEq(y, other.y);
}

LinearGradientMaskParams LinearGradientMaskParams::normalized() const noexcept {
    LinearGradientMaskParams out{};
    out.start = clampPoint(start, kLocalMaskMinCoord, kLocalMaskMaxCoord, 0.5f, 0.2f);
    out.end = clampPoint(end, kLocalMaskMinCoord, kLocalMaskMaxCoord, 0.5f, 0.8f);
    out.feather = clampF(feather, 0.0f, 100.0f, 100.0f);
    return out;
}

bool LinearGradientMaskParams::operator==(const LinearGradientMaskParams& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return a.start == b.start && a.end == b.end && floatBitsEq(a.feather, b.feather);
}

RadialGradientMaskParams RadialGradientMaskParams::normalized() const noexcept {
    RadialGradientMaskParams out{};
    out.center = clampPoint(center, kLocalMaskMinCoord, kLocalMaskMaxCoord, 0.5f, 0.5f);
    out.radiusX = clampF(radiusX, kLocalMaskMinRadialRadius, kLocalMaskMaxRadialRadius, 0.25f);
    out.radiusY = clampF(radiusY, kLocalMaskMinRadialRadius, kLocalMaskMaxRadialRadius, 0.25f);
    out.rotationDeg = clampF(rotationDeg, -180.0f, 180.0f, 0.0f);
    out.feather = clampF(feather, 0.0f, 100.0f, 50.0f);
    out.midpoint = clampF(midpoint, 0.0f, 100.0f, 50.0f);
    return out;
}

bool RadialGradientMaskParams::operator==(const RadialGradientMaskParams& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return a.center == b.center && floatBitsEq(a.radiusX, b.radiusX) && floatBitsEq(a.radiusY, b.radiusY) &&
           floatBitsEq(a.rotationDeg, b.rotationDeg) && floatBitsEq(a.feather, b.feather) &&
           floatBitsEq(a.midpoint, b.midpoint);
}

BrushStrokeParams BrushStrokeParams::normalized(size_t maxPoints) const {
    BrushStrokeParams out{};
    out.radius = clampF(radius, kLocalMaskMinBrushRadius, kLocalMaskMaxBrushRadius, 0.03f);
    out.feather = clampF(feather, 0.0f, 100.0f, 50.0f);
    out.flow = clampF(flow, 0.0f, 100.0f, 100.0f);
    out.density = clampF(density, 0.0f, 100.0f, 100.0f);
    out.autoMask = autoMask;
    out.erase = erase;
    if (maxPoints == 0u || points.empty()) return out;
    const size_t limit = std::min(maxPoints, kLocalMaskMaxPointsPerStroke);
    std::vector<MaskPoint> dec = (points.size() > limit) ? decimateMaskStrokePoints(points, limit) : points;
    out.points.reserve(dec.size());
    for (const auto& pt : dec) {
        out.points.push_back(clampPoint(pt, kLocalMaskBrushMinCoord, kLocalMaskBrushMaxCoord, 0.5f, 0.5f));
    }
    return out;
}

bool BrushStrokeParams::operator==(const BrushStrokeParams& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return floatBitsEq(a.radius, b.radius) && floatBitsEq(a.feather, b.feather) &&
           floatBitsEq(a.flow, b.flow) && floatBitsEq(a.density, b.density) &&
           a.autoMask == b.autoMask && a.erase == b.erase && a.points == b.points;
}

size_t BrushMaskParams::pointCount() const noexcept {
    size_t total = 0u;
    for (const auto& s : strokes) total += s.points.size();
    return total;
}

BrushMaskParams BrushMaskParams::normalized(size_t remainingPointBudget) const {
    BrushMaskParams out{};
    size_t budget = remainingPointBudget;
    for (const auto& s : strokes) {
        if (out.strokes.size() >= kLocalMaskMaxStrokesPerBrush || budget == 0u) break;
        if (s.points.empty()) continue;
        BrushStrokeParams clean = s.normalized(std::min(budget, kLocalMaskMaxPointsPerStroke));
        if (clean.points.empty()) continue;
        budget -= clean.points.size();
        out.strokes.push_back(std::move(clean));
    }
    return out;
}

bool BrushMaskParams::operator==(const BrushMaskParams& other) const noexcept {
    return normalized().strokes == other.normalized().strokes;
}

LuminanceRangeMaskParams LuminanceRangeMaskParams::normalized() const noexcept {
    LuminanceRangeMaskParams out{};
    out.low = clampF(low, 0.0f, 1.0f, 0.25f);
    out.high = clampF(high, 0.0f, 1.0f, 0.75f);
    if (out.low > out.high) std::swap(out.low, out.high);
    out.lowFeather = clampF(lowFeather, 0.0f, 1.0f, 0.1f);
    out.highFeather = clampF(highFeather, 0.0f, 1.0f, 0.1f);
    return out;
}

bool LuminanceRangeMaskParams::operator==(const LuminanceRangeMaskParams& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return floatBitsEq(a.low, b.low) && floatBitsEq(a.high, b.high) &&
           floatBitsEq(a.lowFeather, b.lowFeather) && floatBitsEq(a.highFeather, b.highFeather);
}

ColorRangeMaskParams ColorRangeMaskParams::normalized() const noexcept {
    ColorRangeMaskParams out{};
    out.srcHue = clampHueDeg(srcHue);
    out.srcSaturation = clampF(srcSaturation, 0.0f, 1.0f, 0.5f);
    out.srcLuminance = clampF(srcLuminance, 0.0f, 1.0f, 0.5f);
    out.range = clampF(range, 0.0f, 100.0f, 50.0f);
    out.hueRange = clampF(hueRange, 0.0f, 100.0f, 50.0f);
    out.satRange = clampF(satRange, 0.0f, 100.0f, 50.0f);
    out.lumRange = clampF(lumRange, 0.0f, 100.0f, 50.0f);
    return out;
}

bool ColorRangeMaskParams::operator==(const ColorRangeMaskParams& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return floatBitsEq(a.srcHue, b.srcHue) && floatBitsEq(a.srcSaturation, b.srcSaturation) &&
           floatBitsEq(a.srcLuminance, b.srcLuminance) && floatBitsEq(a.range, b.range) &&
           floatBitsEq(a.hueRange, b.hueRange) && floatBitsEq(a.satRange, b.satRange) &&
           floatBitsEq(a.lumRange, b.lumRange);
}

LowSatProtectMaskParams LowSatProtectMaskParams::normalized() const noexcept {
    LowSatProtectMaskParams out{};
    out.threshold = clampF(threshold, 0.0f, 1.0f, 0.35f);
    out.feather = clampF(feather, 0.0f, 1.0f, 0.25f);
    out.strength = clampF(strength, 0.0f, 100.0f, 100.0f);
    return out;
}

bool LowSatProtectMaskParams::operator==(const LowSatProtectMaskParams& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return floatBitsEq(a.threshold, b.threshold) && floatBitsEq(a.feather, b.feather) &&
           floatBitsEq(a.strength, b.strength);
}

size_t MaskComponentState::brushPointCount() const noexcept {
    return kind == MaskComponentKind::Brush ? brush.pointCount() : 0u;
}

MaskComponentState MaskComponentState::normalized(size_t remainingPointBudget) const {
    MaskComponentState out{};
    out.id = sanitizeLocalEditUtf8(id, kLocalMaskMaxIdBytes);
    out.kind = kind;
    out.op = op;
    out.enabled = enabled;
    out.inverted = inverted;
    out.opacity = clampF(opacity, 0.0f, 100.0f, 100.0f);
    switch (kind) {
        case MaskComponentKind::LinearGradient: out.linear = linear.normalized(); break;
        case MaskComponentKind::RadialGradient: out.radial = radial.normalized(); break;
        case MaskComponentKind::Brush: out.brush = brush.normalized(remainingPointBudget); break;
        case MaskComponentKind::LuminanceRange: out.luminanceRange = luminanceRange.normalized(); break;
        case MaskComponentKind::ColorRange: out.colorRange = colorRange.normalized(); break;
        case MaskComponentKind::LowSatProtect: out.lowSatProtect = lowSatProtect.normalized(); break;
        case MaskComponentKind::Raster: out.raster = raster; break;
    }
    return out;
}

bool MaskComponentState::operator==(const MaskComponentState& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    if (a.id != b.id || a.kind != b.kind || a.op != b.op ||
        a.enabled != b.enabled || a.inverted != b.inverted || !floatBitsEq(a.opacity, b.opacity)) {
        return false;
    }
    switch (a.kind) {
        case MaskComponentKind::LinearGradient: return a.linear == b.linear;
        case MaskComponentKind::RadialGradient: return a.radial == b.radial;
        case MaskComponentKind::Brush: return a.brush == b.brush;
        case MaskComponentKind::LuminanceRange: return a.luminanceRange == b.luminanceRange;
        case MaskComponentKind::ColorRange: return a.colorRange == b.colorRange;
        case MaskComponentKind::LowSatProtect: return a.lowSatProtect == b.lowSatProtect;
        case MaskComponentKind::Raster:
            return a.raster == b.raster || (a.raster && b.raster && a.raster->json == b.raster->json);
    }
    return true;
}

bool LocalAdjustmentsState::isDefault() const noexcept {
    const auto n = normalized();
    return n.exposureEv == 0.0f && n.contrast == 0.0f && n.highlights == 0.0f && n.shadows == 0.0f &&
           n.blackPoint == 0.0f && n.whitePoint == 0.0f && n.temperature == 0.0f && n.tint == 0.0f &&
           n.saturation == 0.0f && n.hueShift == 0.0f && n.texture == 0.0f && n.clarity == 0.0f &&
           n.dehaze == 0.0f && n.sharpening == 0.0f && n.denoise == 0.0f && n.toneCurve.isIdentity();
}

bool LocalAdjustmentsState::active() const noexcept {
    if (exposureEv != 0.0f || contrast != 0.0f || highlights != 0.0f || shadows != 0.0f ||
        blackPoint != 0.0f || whitePoint != 0.0f || temperature != 0.0f || tint != 0.0f ||
        saturation != 0.0f || hueShift != 0.0f || texture != 0.0f || clarity != 0.0f ||
        dehaze != 0.0f || sharpening != 0.0f || denoise != 0.0f) {
        return true;
    }
    // 核心对曲线逐点精确比较，不能用带容差的 isIdentity()。
    if (toneCurve.mode != ToneCurveMode::Custom || !toneCurve.isValid()) return false;
    const auto& pts = toneCurve.points;
    return pts.front().x != 0.0 || pts.back().x != 1.0 ||
           std::any_of(pts.begin(), pts.end(), [](const ToneCurvePoint& p) { return p.x != p.y; });
}

LocalAdjustmentsState LocalAdjustmentsState::normalized() const {
    LocalAdjustmentsState out{};
    out.exposureEv = clampF(exposureEv, -4.0f, 4.0f, 0.0f);
    out.contrast = clampF(contrast, -1.0f, 1.0f, 0.0f);
    out.highlights = clampF(highlights, -1.0f, 1.0f, 0.0f);
    out.shadows = clampF(shadows, -1.0f, 1.0f, 0.0f);
    out.blackPoint = clampF(blackPoint, -1.0f, 1.0f, 0.0f);
    out.whitePoint = clampF(whitePoint, -1.0f, 1.0f, 0.0f);
    out.temperature = clampF(temperature, -100.0f, 100.0f, 0.0f);
    out.tint = clampF(tint, -100.0f, 100.0f, 0.0f);
    out.saturation = clampF(saturation, -1.0f, 1.0f, 0.0f);
    out.hueShift = clampF(hueShift, -180.0f, 180.0f, 0.0f);
    out.texture = clampF(texture, -1.0f, 1.0f, 0.0f);
    out.clarity = clampF(clarity, -1.0f, 1.0f, 0.0f);
    out.dehaze = clampF(dehaze, -1.0f, 1.0f, 0.0f);
    out.sharpening = clampF(sharpening, -1.0f, 1.0f, 0.0f);
    out.denoise = clampF(denoise, 0.0f, 1.0f, 0.0f);
    out.toneCurve = toneCurve.normalized();
    return out;
}

bool LocalAdjustmentsState::operator==(const LocalAdjustmentsState& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return floatBitsEq(a.exposureEv, b.exposureEv) && floatBitsEq(a.contrast, b.contrast) &&
           floatBitsEq(a.highlights, b.highlights) && floatBitsEq(a.shadows, b.shadows) &&
           floatBitsEq(a.blackPoint, b.blackPoint) && floatBitsEq(a.whitePoint, b.whitePoint) &&
           floatBitsEq(a.temperature, b.temperature) && floatBitsEq(a.tint, b.tint) &&
           floatBitsEq(a.saturation, b.saturation) && floatBitsEq(a.hueShift, b.hueShift) &&
           floatBitsEq(a.texture, b.texture) && floatBitsEq(a.clarity, b.clarity) &&
           floatBitsEq(a.dehaze, b.dehaze) && floatBitsEq(a.sharpening, b.sharpening) &&
           floatBitsEq(a.denoise, b.denoise) && a.toneCurve == b.toneCurve;
}

bool LocalMaskLayerState::active() const noexcept {
    if (!enabled || amount <= 0.0f) return false;
    const bool maskActive = inverted || std::any_of(components.begin(), components.end(),
        [](const MaskComponentState& c) { return c.enabled && c.opacity > 0.0f; });
    return maskActive && adjustments.active();
}

size_t LocalMaskLayerState::brushPointCount() const noexcept {
    size_t total = 0u;
    for (const auto& c : components) total += c.brushPointCount();
    return total;
}

LocalMaskLayerState LocalMaskLayerState::normalized(size_t remainingPointBudget) const {
    LocalMaskLayerState out{};
    out.id = sanitizeLocalEditUtf8(id, kLocalMaskMaxIdBytes);
    out.name = sanitizeLocalEditUtf8(name, kLocalMaskMaxNameBytes);
    out.enabled = enabled;
    out.inverted = inverted;
    out.amount = clampF(amount, 0.0f, 100.0f, 100.0f);
    size_t budget = remainingPointBudget;
    for (const auto& c : components) {
        if (out.components.size() >= kLocalMaskMaxComponentsPerLayer) break;
        MaskComponentState nc = c.normalized(budget);
        const size_t used = nc.brushPointCount();
        budget = (used < budget) ? (budget - used) : 0u;
        out.components.push_back(std::move(nc));
    }
    out.adjustments = adjustments.normalized();
    return out;
}

bool LocalMaskLayerState::operator==(const LocalMaskLayerState& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return a.id == b.id && a.name == b.name && a.enabled == b.enabled &&
           a.inverted == b.inverted && floatBitsEq(a.amount, b.amount) &&
           a.components == b.components && a.adjustments == b.adjustments;
}

size_t LocalMaskStackState::totalBrushPoints() const noexcept {
    size_t total = 0u;
    for (const auto& l : layers) total += l.brushPointCount();
    return total;
}

bool LocalMaskStackState::hasRaster() const noexcept {
    for (const auto& l : layers) {
        for (const auto& c : l.components) {
            if (c.kind == MaskComponentKind::Raster) return true;
        }
    }
    return false;
}

bool LocalMaskStackState::rastersFitBudget() const noexcept {
    size_t chars = 0u;
    size_t pixels = 0u;
    for (const auto& l : layers) {
        for (const auto& c : l.components) {
            if (c.kind != MaskComponentKind::Raster || !c.raster) continue;
            chars += c.raster->dataChars;
            pixels += static_cast<size_t>(c.raster->width) * c.raster->height;
        }
    }
    return chars <= kLocalMaskMaxStackRasterDataChars && pixels <= kLocalMaskMaxStackRasterPixels;
}

bool LocalMaskStackState::rastersValid() const noexcept {
    for (const auto& l : layers) {
        for (const auto& c : l.components) {
            if (c.kind == MaskComponentKind::Raster && !(c.raster && c.raster->isValid())) return false;
        }
    }
    return rastersFitBudget();
}

std::optional<LocalMaskStackState> LocalMaskStackState::isolatingLayer(std::string_view layerId) const {
    if (layerId.empty()) return std::nullopt;
    for (const auto& layer : layers) {
        if (layer.id != layerId) continue;
        LocalMaskLayerState isolated = layer;
        isolated.enabled = true;
        LocalMaskStackState out{};
        out.layers.push_back(std::move(isolated));
        return out;
    }
    return std::nullopt;
}

MaskDuplicateFailure LocalMaskStackState::duplicateLayer(
    size_t index,
    bool invert,
    std::string_view copySuffix,
    std::string_view fallbackName,
    LocalMaskStackState& outStack,
    size_t& outInsertedIndex
) const {
    if (index >= layers.size()) return MaskDuplicateFailure::LayerNotFound;
    if (layers.size() >= kLocalMaskMaxLayers) return MaskDuplicateFailure::LayerLimitReached;

    LocalMaskLayerState copy = layers[index];
    copy.id = generateLocalEditId("mask");
    const std::string_view base = copy.name.empty() ? fallbackName : std::string_view(copy.name);
    copy.name = duplicatedMaskLayerName(base, copySuffix, kLocalMaskMaxNameBytes);
    for (auto& comp : copy.components) {
        comp.id = generateLocalEditId("comp");
    }
    if (invert) {
        copy.inverted = !copy.inverted;
        copy.adjustments = LocalAdjustmentsState{};
        copy.amount = 100.0f;
    }

    LocalMaskStackState next = *this;
    const size_t insertIdx = index + 1u;
    next.layers.insert(next.layers.begin() + static_cast<std::ptrdiff_t>(insertIdx), std::move(copy));
    if (!next.fitsBudget()) return MaskDuplicateFailure::StackBudgetExceeded;
    outStack = std::move(next);
    outInsertedIndex = insertIdx;
    return MaskDuplicateFailure::None;
}

bool LocalMaskStackState::rendersSamePixels(const LocalMaskStackState& other) const {
    const auto parts = [](const LocalMaskStackState& stack) {
        std::vector<const LocalMaskLayerState*> active;
        std::vector<const RasterMaskParams*> rasters;
        for (const auto& l : stack.layers) {
            if (l.active()) active.push_back(&l);
            for (const auto& c : l.components) {
                if (c.kind == MaskComponentKind::Raster) rasters.push_back(c.raster.get());
            }
        }
        return std::pair{std::move(active), std::move(rasters)};
    };
    const auto [active, rasters] = parts(*this);
    const auto [otherActive, otherRasters] = parts(other);
    // 核心会因为任何一层的图像蒙版损坏或超限拒绝整张照片，不活动的图层也算。
    return rasters == otherRasters &&
           std::equal(active.begin(), active.end(), otherActive.begin(), otherActive.end(),
                      [](const LocalMaskLayerState* a, const LocalMaskLayerState* b) { return *a == *b; });
}

LocalMaskStackState LocalMaskStackState::normalized() const {
    LocalMaskStackState out{};
    size_t budget = kLocalMaskMaxTotalBrushPoints;
    for (const auto& l : layers) {
        if (out.layers.size() >= kLocalMaskMaxLayers) break;
        LocalMaskLayerState nl = l.normalized(budget);
        const size_t used = nl.brushPointCount();
        budget = (used < budget) ? (budget - used) : 0u;
        out.layers.push_back(std::move(nl));
    }
    return out;
}

bool LocalMaskStackState::operator==(const LocalMaskStackState& other) const noexcept {
    return normalized().layers == other.normalized().layers;
}

}  // namespace rawlab
