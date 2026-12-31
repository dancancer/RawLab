#include "domain/recipe/params_binary_tlv.h"
#include "domain/recipe/capture_sharpening_recipe.h"
#include "domain/recipe/local_masks_recipe.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstring>
#include <limits>

namespace sony2fuji::tlv {
namespace {

inline void writeU16LE(std::vector<uint8_t>& dst, uint16_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

inline void writeU32LE(std::vector<uint8_t>& dst, uint32_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

inline void writeI32LE(std::vector<uint8_t>& dst, int32_t v) {
    uint32_t raw = 0;
    std::memcpy(&raw, &v, sizeof(raw));
    writeU32LE(dst, raw);
}

inline void writeF32LE(std::vector<uint8_t>& dst, float v) {
    uint32_t raw = 0;
    std::memcpy(&raw, &v, sizeof(raw));
    writeU32LE(dst, raw);
}

inline void writeF64LE(std::vector<uint8_t>& dst, double v) {
    uint64_t raw = 0;
    std::memcpy(&raw, &v, sizeof(raw));
    for (int i = 0; i < 8; ++i) {
        dst.push_back(static_cast<uint8_t>((raw >> (i * 8)) & 0xFFu));
    }
}

inline uint16_t readU16LE(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t readU32LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline int32_t readI32LE(const uint8_t* p) noexcept {
    const uint32_t raw = readU32LE(p);
    int32_t out = 0;
    std::memcpy(&out, &raw, sizeof(out));
    return out;
}

inline float readF32LE(const uint8_t* p) noexcept {
    const uint32_t raw = readU32LE(p);
    float out = 0.0f;
    std::memcpy(&out, &raw, sizeof(out));
    return out;
}

inline double readF64LE(const uint8_t* p) noexcept {
    uint64_t raw = 0;
    for (int i = 0; i < 8; ++i) {
        raw |= static_cast<uint64_t>(p[i]) << (i * 8);
    }
    double out = 0.0;
    std::memcpy(&out, &raw, sizeof(out));
    return out;
}

inline float normalizeSignedZero(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

inline double normalizeSignedZero(double v) noexcept {
    return v == 0.0 ? 0.0 : v;
}

bool isValidUtf8NoNul(const uint8_t* data, size_t len) noexcept {
    if (len > kMaxStringBytes) return false;
    if (len > 0 && std::memchr(data, '\0', len) != nullptr) return false;
    size_t i = 0;
    while (i < len) {
        const uint8_t c = data[i];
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
        if (i + extra >= len) return false;
        for (size_t k = 1; k <= extra; ++k) {
            const uint8_t cc = data[i + k];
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

bool isLowerHex64(const std::string& value) noexcept {
    return value.size() == 64 &&
        std::all_of(value.begin(), value.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
}

bool isValidSdrSchemaVersion(uint32_t v) noexcept {
    return (v >= 1u && v <= 5u) || v == 7u || v == 17u || v == 18u ||
           v == 20u || v == 21u || v == 22u || v == 23u || v == 24u || v == 25u || v == 26u || v == 27u || v == 28u ||
           v == kPreviewDisplaySchemaVersion;
}

inline constexpr uint32_t kLocalMasksBlobVersion = 1u;
inline constexpr uint32_t kSpotHealBlobVersion = 1u;

struct BlobCursor {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t pos = 0;

    size_t remaining() const noexcept { return size - pos; }
    bool readU8(uint8_t& out) noexcept {
        if (remaining() < 1u) return false;
        out = data[pos++];
        return true;
    }
    bool readBool(bool& out) noexcept {
        uint8_t v = 0;
        if (!readU8(v) || v > 1u) return false;
        out = v != 0u;
        return true;
    }
    bool readU32(uint32_t& out) noexcept {
        if (remaining() < 4u) return false;
        out = readU32LE(data + pos);
        pos += 4u;
        return true;
    }
    bool readF32(float& out) noexcept {
        if (remaining() < 4u) return false;
        const float v = readF32LE(data + pos);
        pos += 4u;
        if (!std::isfinite(v)) return false;
        out = normalizeSignedZero(v);
        return true;
    }
    bool readF64(double& out) noexcept {
        if (remaining() < 8u) return false;
        const double v = readF64LE(data + pos);
        pos += 8u;
        if (!std::isfinite(v)) return false;
        out = normalizeSignedZero(v);
        return true;
    }
    bool readLabel(std::string& out, size_t maxBytes) {
        uint32_t len = 0;
        if (!readU32(len) || len > maxBytes || remaining() < len) return false;
        std::string tmp(reinterpret_cast<const char*>(data + pos), len);
        pos += len;
        if (!validLocalEditUtf8(tmp, maxBytes)) return false;
        out = std::move(tmp);
        return true;
    }
};

void writeLabel(std::vector<uint8_t>& buf, const std::string& s) {
    writeU32LE(buf, static_cast<uint32_t>(s.size()));
    if (!s.empty()) {
        buf.insert(buf.end(), s.begin(), s.end());
    }
}

bool decodeLocalMasksBlob(const uint8_t* payload, size_t len, LocalMaskStackOptions& out) {
    BlobCursor cur{payload, len, 0};
    uint32_t blobVer = 0;
    uint32_t layerCount = 0;
    if (!cur.readU32(blobVer) || blobVer != kLocalMasksBlobVersion ||
        !cur.readU32(layerCount) || layerCount > kLocalMaskMaxLayers) {
        return false;
    }
    LocalMaskStackOptions parsed{};
    parsed.layers.reserve(layerCount);
    size_t totalBrushPoints = 0;
    RasterMaskBudget rasterBudget;

    for (uint32_t li = 0; li < layerCount; ++li) {
        LocalMaskLayer layer{};
        uint8_t flags = 0;
        uint32_t compCount = 0;
        if (!cur.readLabel(layer.id, kLocalMaskMaxIdBytes) ||
            !cur.readLabel(layer.name, kLocalMaskMaxNameBytes) ||
            !cur.readU8(flags) || (flags & ~0x03u) != 0u ||
            !cur.readF32(layer.amount) ||
            !cur.readU32(compCount) || compCount > kLocalMaskMaxComponentsPerLayer) {
            return false;
        }
        layer.enabled = (flags & 0x01u) != 0u;
        layer.inverted = (flags & 0x02u) != 0u;
        layer.components.reserve(compCount);

        for (uint32_t ci = 0; ci < compCount; ++ci) {
            MaskComponent comp{};
            uint32_t kindRaw = 0;
            uint32_t opRaw = 0;
            uint8_t cflags = 0;
            if (!cur.readLabel(comp.id, kLocalMaskMaxIdBytes) ||
                !cur.readU32(kindRaw) || kindRaw > static_cast<uint32_t>(MaskComponentKind::Raster) ||
                !cur.readU32(opRaw) || opRaw > static_cast<uint32_t>(MaskBooleanOp::Intersect) ||
                !cur.readU8(cflags) || (cflags & ~0x03u) != 0u ||
                !cur.readF32(comp.opacity)) {
                return false;
            }
            comp.kind = static_cast<MaskComponentKind>(kindRaw);
            comp.op = static_cast<MaskBooleanOp>(opRaw);
            comp.enabled = (cflags & 0x01u) != 0u;
            comp.inverted = (cflags & 0x02u) != 0u;

            switch (comp.kind) {
                case MaskComponentKind::LinearGradient:
                    if (!cur.readF32(comp.linear.start.x) || !cur.readF32(comp.linear.start.y) ||
                        !cur.readF32(comp.linear.end.x) || !cur.readF32(comp.linear.end.y) ||
                        !cur.readF32(comp.linear.feather)) {
                        return false;
                    }
                    break;
                case MaskComponentKind::RadialGradient:
                    if (!cur.readF32(comp.radial.center.x) || !cur.readF32(comp.radial.center.y) ||
                        !cur.readF32(comp.radial.radiusX) || !cur.readF32(comp.radial.radiusY) ||
                        !cur.readF32(comp.radial.rotationDeg) || !cur.readF32(comp.radial.feather) ||
                        !cur.readF32(comp.radial.midpoint)) {
                        return false;
                    }
                    break;
                case MaskComponentKind::Brush: {
                    uint32_t strokeCount = 0;
                    if (!cur.readU32(strokeCount) || strokeCount > kLocalMaskMaxStrokesPerBrush) return false;
                    comp.brush.strokes.reserve(strokeCount);
                    for (uint32_t si = 0; si < strokeCount; ++si) {
                        BrushStroke bs{};
                        uint8_t sflags = 0;
                        uint32_t ptCount = 0;
                        if (!cur.readF32(bs.radius) || !cur.readF32(bs.feather) ||
                            !cur.readF32(bs.flow) || !cur.readF32(bs.density) ||
                            !cur.readU8(sflags) || (sflags & ~0x03u) != 0u ||
                            !cur.readU32(ptCount) || ptCount == 0u || ptCount > kLocalMaskMaxPointsPerStroke) {
                            return false;
                        }
                        if (ptCount > kLocalMaskMaxTotalBrushPoints - totalBrushPoints ||
                            cur.remaining() < static_cast<size_t>(ptCount) * 8u) {
                            return false;
                        }
                        totalBrushPoints += ptCount;
                        bs.autoMask = (sflags & 0x01u) != 0u;
                        bs.erase = (sflags & 0x02u) != 0u;
                        bs.points.reserve(ptCount);
                        for (uint32_t pi = 0; pi < ptCount; ++pi) {
                            MaskPoint pt{};
                            if (!cur.readF32(pt.x) || !cur.readF32(pt.y)) return false;
                            bs.points.push_back(pt);
                        }
                        comp.brush.strokes.push_back(std::move(bs));
                    }
                    break;
                }
                case MaskComponentKind::LuminanceRange:
                    if (!cur.readF32(comp.luminanceRange.low) || !cur.readF32(comp.luminanceRange.high) ||
                        !cur.readF32(comp.luminanceRange.lowFeather) || !cur.readF32(comp.luminanceRange.highFeather)) {
                        return false;
                    }
                    break;
                case MaskComponentKind::ColorRange:
                    if (!cur.readF32(comp.colorRange.srcHue) || !cur.readF32(comp.colorRange.srcSaturation) ||
                        !cur.readF32(comp.colorRange.srcLuminance) || !cur.readF32(comp.colorRange.range) ||
                        !cur.readF32(comp.colorRange.hueRange) || !cur.readF32(comp.colorRange.satRange) ||
                        !cur.readF32(comp.colorRange.lumRange)) {
                        return false;
                    }
                    break;
                case MaskComponentKind::LowSatProtect:
                    if (!cur.readF32(comp.lowSatProtect.threshold) || !cur.readF32(comp.lowSatProtect.feather) ||
                        !cur.readF32(comp.lowSatProtect.strength)) return false;
                    break;
                case MaskComponentKind::Raster:
                    if (!decodeRasterMaskBlob(cur.data, cur.size, cur.pos, rasterBudget, comp.raster)) return false;
                    break;
            }
            layer.components.push_back(std::move(comp));
        }

        auto& adj = layer.adjustments;
        uint32_t curveMode = 0;
        uint32_t curveCount = 0;
        if (!cur.readF32(adj.exposureEv) || !cur.readF32(adj.contrast) ||
            !cur.readF32(adj.highlights) || !cur.readF32(adj.shadows) ||
            !cur.readF32(adj.blackPoint) || !cur.readF32(adj.whitePoint) ||
            !cur.readF32(adj.temperature) || !cur.readF32(adj.tint) ||
            !cur.readF32(adj.saturation) || !cur.readF32(adj.hueShift) ||
            !cur.readF32(adj.texture) || !cur.readF32(adj.clarity) ||
            !cur.readF32(adj.dehaze) || !cur.readF32(adj.sharpening) ||
            !cur.readF32(adj.denoise) ||
            !cur.readU32(curveMode) || curveMode > 1u ||
            !cur.readU32(curveCount) || curveCount > kToneCurveMaxPoints) {
            return false;
        }
        adj.toneCurve.mode = static_cast<ToneCurveMode>(curveMode);
        adj.toneCurve.count = curveCount;
        if (adj.toneCurve.mode == ToneCurveMode::Legacy && curveCount != 0u) return false;
        if (cur.remaining() < static_cast<size_t>(curveCount) * 16u) return false;
        for (uint32_t pi = 0; pi < curveCount; ++pi) {
            if (!cur.readF64(adj.toneCurve.points[pi].x) || !cur.readF64(adj.toneCurve.points[pi].y)) {
                return false;
            }
        }
        parsed.layers.push_back(std::move(layer));
    }

    if (cur.remaining() != 0u || !parsed.valid()) return false;
    out = std::move(parsed);
    return true;
}

bool decodeSpotHealBlob(const uint8_t* payload, size_t len, SpotHealOptions& out) {
    BlobCursor cur{payload, len, 0};
    uint32_t blobVer = 0;
    uint32_t itemCount = 0;
    if (!cur.readU32(blobVer) || blobVer != kSpotHealBlobVersion ||
        !cur.readU32(itemCount) || itemCount > kSpotHealMaxItems) {
        return false;
    }
    SpotHealOptions parsed{};
    parsed.items.reserve(itemCount);
    size_t totalPoints = 0;

    for (uint32_t i = 0; i < itemCount; ++i) {
        SpotHealItem item{};
        uint8_t modeRaw = 0;
        uint8_t shapeRaw = 0;
        uint8_t srcModeRaw = 0;
        bool enabled = true;
        uint32_t ptCount = 0;
        if (!cur.readLabel(item.id, kSpotHealMaxIdBytes) ||
            !cur.readU8(modeRaw) || modeRaw > 1u ||
            !cur.readU8(shapeRaw) || shapeRaw > 1u ||
            !cur.readU8(srcModeRaw) || srcModeRaw > 1u ||
            !cur.readBool(enabled) ||
            !cur.readF32(item.radius) || !cur.readF32(item.feather) || !cur.readF32(item.opacity) ||
            !cur.readF32(item.target.x) || !cur.readF32(item.target.y) ||
            !cur.readF32(item.source.x) || !cur.readF32(item.source.y) ||
            !cur.readU32(ptCount) || ptCount > kSpotHealMaxPointsPerStroke) {
            return false;
        }
        item.mode = static_cast<SpotHealMode>(modeRaw);
        item.shape = static_cast<SpotHealShape>(shapeRaw);
        item.sourceMode = static_cast<SpotHealSourceMode>(srcModeRaw);
        item.enabled = enabled;
        if (ptCount > kSpotHealMaxTotalPoints - totalPoints ||
            cur.remaining() < static_cast<size_t>(ptCount) * 8u) {
            return false;
        }
        totalPoints += ptCount;
        item.points.reserve(ptCount);
        for (uint32_t pi = 0; pi < ptCount; ++pi) {
            SpotHealPoint pt{};
            if (!cur.readF32(pt.x) || !cur.readF32(pt.y)) return false;
            item.points.push_back(pt);
        }
        parsed.items.push_back(std::move(item));
    }

    if (cur.remaining() != 0u || !parsed.valid()) return false;
    out = std::move(parsed);
    return true;
}

CanonicalEditState makeCanonicalDefaults(FrameMode mode) {
    CanonicalEditState state{};
    if (mode == FrameMode::Hdr) {
        state.isHdr = true;
        state.schemaVersion = 16u;
        state.hdr.processingVersion = kHdrProcessingV2GradingCurveVersion;
    } else {
        state.isHdr = false;
        state.schemaVersion = 17u;
    }
    return state;
}

}

FrameBuilder::FrameBuilder(FrameOp op, FrameMode mode)
    : op_(op), mode_(mode) {}

void FrameBuilder::addRawRecord(uint16_t tag, uint8_t valueType, uint8_t flags, const void* data, uint32_t len) {
    writeU16LE(payload_, tag);
    payload_.push_back(valueType);
    payload_.push_back(flags);
    writeU32LE(payload_, len);
    if (len > 0 && data != nullptr) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        payload_.insert(payload_.end(), bytes, bytes + len);
    }
    ++recordCount_;
}

void FrameBuilder::addBool(Tag tag, bool value) {
    const uint8_t b = value ? 1u : 0u;
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(ValueType::Bool), 0u, &b, 1u);
}

void FrameBuilder::addU32(Tag tag, uint32_t value) {
    std::vector<uint8_t> buf;
    buf.reserve(4);
    writeU32LE(buf, value);
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(ValueType::U32), 0u, buf.data(), 4u);
}

void FrameBuilder::addI32(Tag tag, int32_t value) {
    std::vector<uint8_t> buf;
    buf.reserve(4);
    writeI32LE(buf, value);
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(ValueType::I32), 0u, buf.data(), 4u);
}

void FrameBuilder::addF32(Tag tag, float value) {
    std::vector<uint8_t> buf;
    buf.reserve(4);
    writeF32LE(buf, value);
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(ValueType::F32), 0u, buf.data(), 4u);
}

void FrameBuilder::addF64(Tag tag, double value) {
    std::vector<uint8_t> buf;
    buf.reserve(8);
    writeF64LE(buf, value);
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(ValueType::F64), 0u, buf.data(), 8u);
}

void FrameBuilder::addUtf8(Tag tag, std::string_view value) {
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(ValueType::Utf8), 0u,
                 value.data(), static_cast<uint32_t>(value.size()));
}

void FrameBuilder::addBlob(Tag tag, const void* data, size_t size) {
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(ValueType::Blob), 0u,
                 data, static_cast<uint32_t>(size));
}

void FrameBuilder::addNull(Tag tag, ValueType valueType) {
    addRawRecord(static_cast<uint16_t>(tag), static_cast<uint8_t>(valueType), kFlagIsNull, nullptr, 0u);
}

void FrameBuilder::addToneCurve(Tag tag, const ToneCurveConfig& curve) {
    std::vector<uint8_t> buf;
    buf.reserve(8u + curve.count * 16u);
    writeU32LE(buf, static_cast<uint32_t>(curve.mode));
    writeU32LE(buf, curve.count);
    for (uint32_t i = 0; i < curve.count && i < kToneCurveMaxPoints; ++i) {
        writeF64LE(buf, curve.points[i].x);
        writeF64LE(buf, curve.points[i].y);
    }
    addBlob(tag, buf.data(), buf.size());
}

void FrameBuilder::addParametricCurve(const ToneCurveParametricConfig& p) {
    std::vector<uint8_t> buf;
    buf.reserve(28u);
    writeF32LE(buf, p.highlights);
    writeF32LE(buf, p.lights);
    writeF32LE(buf, p.darks);
    writeF32LE(buf, p.shadows);
    writeF32LE(buf, p.splitShadow);
    writeF32LE(buf, p.splitMidtone);
    writeF32LE(buf, p.splitHighlight);
    addBlob(Tag::ParametricCurve, buf.data(), buf.size());
}

void FrameBuilder::addGradingWheel(Tag tag, const ColorGradingWheel& w) {
    std::vector<uint8_t> buf;
    buf.reserve(12u);
    writeF32LE(buf, w.hue);
    writeF32LE(buf, w.saturation);
    writeF32LE(buf, w.luminance);
    addBlob(tag, buf.data(), buf.size());
}

void FrameBuilder::addHslAll(const HslOptions& hsl) {
    std::vector<uint8_t> buf;
    buf.reserve(96u);
    for (float v : hsl.hue) writeF32LE(buf, v);
    for (float v : hsl.saturation) writeF32LE(buf, v);
    for (float v : hsl.lightness) writeF32LE(buf, v);
    addBlob(Tag::HslAll, buf.data(), buf.size());
}

void FrameBuilder::addPointColor(const PointColorOptions& pc) {
    std::vector<uint8_t> buf;
    buf.reserve(4u + pc.swatchCount * 48u);
    writeU32LE(buf, pc.swatchCount);
    for (uint32_t i = 0; i < pc.swatchCount && i < kPointColorMaxSwatches; ++i) {
        const auto& s = pc.swatches[i];
        writeF32LE(buf, s.srcHue);
        writeF32LE(buf, s.srcSaturation);
        writeF32LE(buf, s.srcLuminance);
        writeF32LE(buf, s.hueShift);
        writeF32LE(buf, s.saturationShift);
        writeF32LE(buf, s.luminanceShift);
        writeF32LE(buf, s.variance);
        writeF32LE(buf, s.range);
        writeF32LE(buf, s.hueRange);
        writeF32LE(buf, s.satRange);
        writeF32LE(buf, s.lumRange);
        buf.push_back(s.enabled ? 1u : 0u);
        buf.push_back(0u);
        buf.push_back(0u);
        buf.push_back(0u);
    }
    addBlob(Tag::PointColor, buf.data(), buf.size());
}

void FrameBuilder::addSelectiveColor(const SelectiveColorOptions& sc) {
    std::vector<uint8_t> buf;
    buf.reserve(148u);
    writeU32LE(buf, static_cast<uint32_t>(sc.method));
    for (const auto& band : sc.bands) {
        writeF32LE(buf, band.cyan);
        writeF32LE(buf, band.magenta);
        writeF32LE(buf, band.yellow);
        writeF32LE(buf, band.black);
    }
    addBlob(Tag::SelectiveColor, buf.data(), buf.size());
}

void FrameBuilder::addBwMixer(const BwMixerOptions& bw) {
    std::vector<uint8_t> buf;
    buf.reserve(32u);
    for (float w : bw.weights) writeF32LE(buf, w);
    addBlob(Tag::BwMixer, buf.data(), buf.size());
}

void FrameBuilder::addLocalMasks(const LocalMaskStackOptions& localMasks) {
    std::vector<uint8_t> buf;
    writeU32LE(buf, kLocalMasksBlobVersion);
    writeU32LE(buf, static_cast<uint32_t>(localMasks.layers.size()));
    for (const auto& layer : localMasks.layers) {
        writeLabel(buf, layer.id);
        writeLabel(buf, layer.name);
        const uint8_t flags = (layer.enabled ? 0x01u : 0u) | (layer.inverted ? 0x02u : 0u);
        buf.push_back(flags);
        writeF32LE(buf, layer.amount);
        writeU32LE(buf, static_cast<uint32_t>(layer.components.size()));
        for (const auto& comp : layer.components) {
            writeLabel(buf, comp.id);
            writeU32LE(buf, static_cast<uint32_t>(comp.kind));
            writeU32LE(buf, static_cast<uint32_t>(comp.op));
            const uint8_t cflags = (comp.enabled ? 0x01u : 0u) | (comp.inverted ? 0x02u : 0u);
            buf.push_back(cflags);
            writeF32LE(buf, comp.opacity);
            switch (comp.kind) {
                case MaskComponentKind::LinearGradient:
                    writeF32LE(buf, comp.linear.start.x);
                    writeF32LE(buf, comp.linear.start.y);
                    writeF32LE(buf, comp.linear.end.x);
                    writeF32LE(buf, comp.linear.end.y);
                    writeF32LE(buf, comp.linear.feather);
                    break;
                case MaskComponentKind::RadialGradient:
                    writeF32LE(buf, comp.radial.center.x);
                    writeF32LE(buf, comp.radial.center.y);
                    writeF32LE(buf, comp.radial.radiusX);
                    writeF32LE(buf, comp.radial.radiusY);
                    writeF32LE(buf, comp.radial.rotationDeg);
                    writeF32LE(buf, comp.radial.feather);
                    writeF32LE(buf, comp.radial.midpoint);
                    break;
                case MaskComponentKind::Brush:
                    writeU32LE(buf, static_cast<uint32_t>(comp.brush.strokes.size()));
                    for (const auto& bs : comp.brush.strokes) {
                        writeF32LE(buf, bs.radius);
                        writeF32LE(buf, bs.feather);
                        writeF32LE(buf, bs.flow);
                        writeF32LE(buf, bs.density);
                        const uint8_t sflags = (bs.autoMask ? 0x01u : 0u) | (bs.erase ? 0x02u : 0u);
                        buf.push_back(sflags);
                        writeU32LE(buf, static_cast<uint32_t>(bs.points.size()));
                        for (const auto& pt : bs.points) {
                            writeF32LE(buf, pt.x);
                            writeF32LE(buf, pt.y);
                        }
                    }
                    break;
                case MaskComponentKind::LuminanceRange:
                    writeF32LE(buf, comp.luminanceRange.low);
                    writeF32LE(buf, comp.luminanceRange.high);
                    writeF32LE(buf, comp.luminanceRange.lowFeather);
                    writeF32LE(buf, comp.luminanceRange.highFeather);
                    break;
                case MaskComponentKind::ColorRange:
                    writeF32LE(buf, comp.colorRange.srcHue);
                    writeF32LE(buf, comp.colorRange.srcSaturation);
                    writeF32LE(buf, comp.colorRange.srcLuminance);
                    writeF32LE(buf, comp.colorRange.range);
                    writeF32LE(buf, comp.colorRange.hueRange);
                    writeF32LE(buf, comp.colorRange.satRange);
                    writeF32LE(buf, comp.colorRange.lumRange);
                    break;
                case MaskComponentKind::LowSatProtect:
                    writeF32LE(buf, comp.lowSatProtect.threshold);
                    writeF32LE(buf, comp.lowSatProtect.feather);
                    writeF32LE(buf, comp.lowSatProtect.strength);
                    break;
                case MaskComponentKind::Raster: appendRasterMaskBlob(buf, comp.raster); break;
            }
        }
        const auto& adj = layer.adjustments;
        writeF32LE(buf, adj.exposureEv);
        writeF32LE(buf, adj.contrast);
        writeF32LE(buf, adj.highlights);
        writeF32LE(buf, adj.shadows);
        writeF32LE(buf, adj.blackPoint);
        writeF32LE(buf, adj.whitePoint);
        writeF32LE(buf, adj.temperature);
        writeF32LE(buf, adj.tint);
        writeF32LE(buf, adj.saturation);
        writeF32LE(buf, adj.hueShift);
        writeF32LE(buf, adj.texture);
        writeF32LE(buf, adj.clarity);
        writeF32LE(buf, adj.dehaze);
        writeF32LE(buf, adj.sharpening);
        writeF32LE(buf, adj.denoise);
        writeU32LE(buf, static_cast<uint32_t>(adj.toneCurve.mode));
        const uint32_t cnt = adj.toneCurve.mode == ToneCurveMode::Custom ? adj.toneCurve.count : 0u;
        writeU32LE(buf, cnt);
        for (uint32_t pi = 0; pi < cnt && pi < kToneCurveMaxPoints; ++pi) {
            writeF64LE(buf, adj.toneCurve.points[pi].x);
            writeF64LE(buf, adj.toneCurve.points[pi].y);
        }
    }
    addBlob(Tag::LocalMasks, buf.data(), buf.size());
}

void FrameBuilder::addSpotHeal(const SpotHealOptions& spotHeal) {
    std::vector<uint8_t> buf;
    writeU32LE(buf, kSpotHealBlobVersion);
    writeU32LE(buf, static_cast<uint32_t>(spotHeal.items.size()));
    for (const auto& item : spotHeal.items) {
        writeLabel(buf, item.id);
        buf.push_back(static_cast<uint8_t>(item.mode));
        buf.push_back(static_cast<uint8_t>(item.shape));
        buf.push_back(static_cast<uint8_t>(item.sourceMode));
        buf.push_back(item.enabled ? 1u : 0u);
        writeF32LE(buf, item.radius);
        writeF32LE(buf, item.feather);
        writeF32LE(buf, item.opacity);
        writeF32LE(buf, item.target.x);
        writeF32LE(buf, item.target.y);
        writeF32LE(buf, item.source.x);
        writeF32LE(buf, item.source.y);
        writeU32LE(buf, static_cast<uint32_t>(item.points.size()));
        for (const auto& pt : item.points) {
            writeF32LE(buf, pt.x);
            writeF32LE(buf, pt.y);
        }
    }
    addBlob(Tag::SpotHeal, buf.data(), buf.size());
}

void FrameBuilder::addWavelet(const WaveletDenoiseOptions& wavelet) {
    std::vector<uint8_t> buf;
    buf.reserve(16u);
    writeU32LE(buf, wavelet.enabled ? 1u : 0u);
    writeF32LE(buf, wavelet.luma);
    writeF32LE(buf, wavelet.chroma);
    writeF32LE(buf, wavelet.coarse);
    addBlob(Tag::WaveletDenoise, buf.data(), buf.size());
}

std::vector<uint8_t> FrameBuilder::build() const {
    std::vector<uint8_t> out;
    out.reserve(kFrameHeaderBytes + payload_.size());
    out.insert(out.end(), kFrameMagic, kFrameMagic + 4);
    writeU16LE(out, kWireVersion);
    const uint16_t modeFlags = static_cast<uint16_t>(op_) |
                               (mode_ == FrameMode::Hdr ? kModeKindBit : 0u);
    writeU16LE(out, modeFlags);
    writeU32LE(out, recordCount_);
    writeU32LE(out, static_cast<uint32_t>(payload_.size()));
    out.insert(out.end(), payload_.begin(), payload_.end());
    return out;
}

std::vector<uint8_t> encodeFullSnapshot(const CanonicalEditState& state) {
    FrameBuilder fb(FrameOp::FullSnapshot, state.isHdr ? FrameMode::Hdr : FrameMode::Sdr);

    fb.addU32(Tag::SchemaVersion, hasRasterMask(state.localMasks) ? std::max<uint32_t>(kRasterMaskSchemaVersion, state.schemaVersion) : state.schemaVersion);
    if (!state.isHdr) {
        fb.addU32(Tag::ProcessingVersion, static_cast<uint32_t>(state.processingVersion));
        fb.addU32(Tag::X3fMode, static_cast<uint32_t>(state.x3fMode));
        appendCaptureSharpeningTlv(fb, state.rawDetail, state.captureSharpening, false);
        fb.addBool(Tag::RasterInput, state.rasterInput);
    }
    fb.addUtf8(Tag::InputPath, state.inputPath);
    fb.addUtf8(Tag::OutputPath, state.outputPath);
    fb.addU32(Tag::OutputFormat, static_cast<uint32_t>(state.outputFormat));
    fb.addU32(Tag::JpegQuality, state.jpegQuality);
    fb.addU32(Tag::OutputLongEdge, state.outputLongEdge);
    fb.addU32(Tag::OutputSharpening, static_cast<uint32_t>(state.outputSharpening));
    if (!state.isHdr && (state.outputFormat == RenderOutputFormat::TIFF ||
                         state.tiffCompression != TiffCompression::Deflate)) {
        fb.addU32(Tag::TiffCompression, static_cast<uint32_t>(state.tiffCompression));
    }
    if (!state.isHdr && state.exportColorSpace != ExportColorSpace::sRGB) {
        fb.addU32(Tag::ExportColorSpace, static_cast<uint32_t>(state.exportColorSpace));
    }
    if (!state.isHdr && state.inputProfile.active()) {
        const auto& ip = state.inputProfile;
        fb.addU32(Tag::InputProfileSource, static_cast<uint32_t>(ip.source));
        if (ip.path.empty()) fb.addNull(Tag::InputProfilePath, ValueType::Utf8);
        else fb.addUtf8(Tag::InputProfilePath, ip.path);
        if (ip.sha256.empty()) fb.addNull(Tag::InputProfileSha256, ValueType::Utf8);
        else fb.addUtf8(Tag::InputProfileSha256, ip.sha256);
        if (ip.profileName.empty()) fb.addNull(Tag::InputProfileName, ValueType::Utf8);
        else fb.addUtf8(Tag::InputProfileName, ip.profileName);
        if (ip.uniqueCameraModel.empty()) fb.addNull(Tag::InputProfileCameraModel, ValueType::Utf8);
        else fb.addUtf8(Tag::InputProfileCameraModel, ip.uniqueCameraModel);
        if (ip.source == CanonicalInputProfileSource::DngEmbedded) {
            fb.addU32(Tag::InputProfileDngIndex, ip.dngProfileIndex);
        }
        const uint32_t ipFlags =
            (ip.hueSatMap ? 1u : 0u) |
            (ip.lookTable ? 2u : 0u) |
            (ip.toneCurve ? 4u : 0u);
        fb.addU32(Tag::InputProfileFlags, ipFlags);
    }

    if (state.lookPath.empty()) {
        fb.addNull(Tag::LookPath, ValueType::Utf8);
    } else {
        fb.addUtf8(Tag::LookPath, state.lookPath);
    }
    fb.addF32(Tag::LookStrength, state.lookStrength);

    if (!state.isHdr) {
        fb.addBool(Tag::MasterRecipeActive, state.masterRecipe.active);
        fb.addF32(Tag::MasterRecipeStrength, state.masterRecipe.strength);
        fb.addBool(Tag::MasterRecipeCustomWb, state.masterRecipe.customWb);
        fb.addF32(Tag::MasterRecipeTempKelvin, state.masterRecipe.temperatureKelvin);
        fb.addF32(Tag::MasterRecipeTint, state.masterRecipe.tint);
        fb.addU32(Tag::MasterRecipeWbPolicy, static_cast<uint32_t>(state.masterRecipe.uncalibratedFallback));
    }

    fb.addF32(Tag::ExposureEv, state.exposureEv);
    if (!state.isHdr) {
        fb.addU32(Tag::ExposureMode, static_cast<uint32_t>(state.exposureMode));
        fb.addF32(Tag::Brightness, state.brightness);
    }
    fb.addF32(Tag::Contrast, state.contrast);
    fb.addF32(Tag::Highlights, state.highlights);
    fb.addF32(Tag::Shadows, state.shadows);
    fb.addF32(Tag::SCurve, state.sCurve);
    fb.addToneCurve(Tag::ToneCurveMaster, state.toneCurve);
    fb.addToneCurve(Tag::ToneCurveRed, state.channelCurves[0]);
    fb.addToneCurve(Tag::ToneCurveGreen, state.channelCurves[1]);
    fb.addToneCurve(Tag::ToneCurveBlue, state.channelCurves[2]);
    fb.addBool(Tag::CurveApplyToLuminosity, state.curveApplyToLuminosity);
    fb.addParametricCurve(state.parametricCurve);
    fb.addF32(Tag::ToneBlackPoint, state.toneControls.blackPoint);
    fb.addF32(Tag::ToneWhitePoint, state.toneControls.whitePoint);
    fb.addF32(Tag::ColorVibrance, state.toneControls.vibrance);

    if (!state.isHdr) {
        fb.addU32(Tag::WbMode, static_cast<uint32_t>(state.whiteBalanceMode));
        fb.addF32(Tag::WbTempKelvin, state.temperatureKelvin);
        fb.addF32(Tag::WbTint, state.tint);
    }
    fb.addF32(Tag::Saturation, state.saturation);
    fb.addGradingWheel(Tag::GradingShadows, state.colorGrading.wheels[0]);
    fb.addGradingWheel(Tag::GradingMidtones, state.colorGrading.wheels[1]);
    fb.addGradingWheel(Tag::GradingHighlights, state.colorGrading.wheels[2]);
    fb.addGradingWheel(Tag::GradingGlobal, state.colorGrading.global);
    fb.addF32(Tag::GradingBlending, state.colorGrading.blending);
    fb.addF32(Tag::GradingBalance, state.colorGrading.balance);
    fb.addHslAll(state.hsl);

    if (!state.isHdr) {
        fb.addF32(Tag::CalShadowTint, state.calibration.shadowTint);
        fb.addF32(Tag::CalRedHue, state.calibration.redHue);
        fb.addF32(Tag::CalRedSat, state.calibration.redSaturation);
        fb.addF32(Tag::CalGreenHue, state.calibration.greenHue);
        fb.addF32(Tag::CalGreenSat, state.calibration.greenSaturation);
        fb.addF32(Tag::CalBlueHue, state.calibration.blueHue);
        fb.addF32(Tag::CalBlueSat, state.calibration.blueSaturation);
        fb.addPointColor(state.pointColor);
        fb.addSelectiveColor(state.selectiveColor);
        fb.addBool(Tag::BwEnabled, state.bw.enabled);
        fb.addBwMixer(state.bw);
    }

    fb.addF32(Tag::VignetteAmount, state.effects.vignetteAmount);
    fb.addF32(Tag::VignetteMidpoint, state.effects.vignetteMidpoint);
    fb.addF32(Tag::VignetteRoundness, state.effects.vignetteRoundness);
    fb.addF32(Tag::VignetteFeather, state.effects.vignetteFeather);
    fb.addF32(Tag::VignetteHighlights, state.effects.vignetteHighlights);
    fb.addF32(Tag::GrainAmount, state.effects.grainAmount);
    fb.addF32(Tag::GrainSize, state.effects.grainSize);
    fb.addF32(Tag::GrainRoughness, state.effects.grainRoughness);
    if (!state.isHdr) {
        fb.addU32(Tag::GrainToneCurve, static_cast<uint32_t>(state.effects.grainToneCurve));
        fb.addU32(Tag::GrainFormatPreset, static_cast<uint32_t>(state.effects.grainFormatPreset));
    }

    if (!state.isHdr) {
        fb.addF32(Tag::AtmosphereClarity, state.atmosphere.clarity);
        fb.addF32(Tag::AtmosphereDehaze, state.atmosphere.dehaze);
        fb.addF32(Tag::AtmosphereTexture, state.atmosphere.texture);
        fb.addF32(Tag::HalationAmount, state.filmOptics.halationAmount);
        fb.addF32(Tag::HalationThreshold, state.filmOptics.halationThreshold);
        fb.addF32(Tag::HalationRadius, state.filmOptics.halationRadius);
        fb.addF32(Tag::HalationHue, state.filmOptics.halationHue);
        fb.addF32(Tag::BloomAmount, state.filmOptics.bloomAmount);
        fb.addF32(Tag::BloomThreshold, state.filmOptics.bloomThreshold);
        fb.addF32(Tag::BloomRadius, state.filmOptics.bloomRadius);

        fb.addF32(Tag::Sharpening, state.sharpening);
        fb.addBool(Tag::SharpenV2Luminance, state.sharpenV2.luminanceV2);
        fb.addF32(Tag::SharpenV2Radius, state.sharpenV2.radius);
        fb.addF32(Tag::SharpenV2Detail, state.sharpenV2.detail);
        fb.addF32(Tag::SharpenV2Masking, state.sharpenV2.masking);
        fb.addI32(Tag::RawNoiseReduction, state.rawNoiseReduction);
        fb.addI32(Tag::ChromaDenoise, state.chromaDenoise);
        fb.addWavelet(state.wavelet);
        if (state.hasAiDenoiseBlend) {
            fb.addF32(Tag::AiDenoiseBlend, state.aiDenoiseBlend);
        }
        if (state.hasAiDenoiseMode) {
            fb.addU32(Tag::AiDenoiseMode, static_cast<uint32_t>(state.aiDenoiseMode));
        }
    }

    fb.addF32(Tag::CropX, state.geometry.crop_x);
    fb.addF32(Tag::CropY, state.geometry.crop_y);
    fb.addF32(Tag::CropWidth, state.geometry.crop_width);
    fb.addF32(Tag::CropHeight, state.geometry.crop_height);
    fb.addI32(Tag::QuarterTurns, state.geometry.quarter_turns);
    fb.addBool(Tag::FlipHorizontal, state.geometry.flip_horizontal);
    fb.addBool(Tag::FlipVertical, state.geometry.flip_vertical);
    fb.addF32(Tag::StraightenDegrees, state.geometry.straighten_degrees);
    fb.addF32(Tag::PerspectiveHorizontal, state.geometry.perspective_horizontal);
    fb.addF32(Tag::PerspectiveVertical, state.geometry.perspective_vertical);

    if (!state.isHdr) {
        fb.addBool(Tag::LensDistortion, state.lensDistortion);
        fb.addBool(Tag::LensTca, state.lensTca);
        fb.addBool(Tag::LensVignetting, state.lensVignetting);
        fb.addBool(Tag::LensAutoCrop, state.lensAutoCrop);
        if (state.lensProfileId.empty()) {
            fb.addNull(Tag::LensProfileId, ValueType::Utf8);
        } else {
            fb.addUtf8(Tag::LensProfileId, state.lensProfileId);
        }
        fb.addF32(Tag::DefringePurpleAmount, state.defringe.purpleAmount);
        fb.addF32(Tag::DefringePurpleHue, state.defringe.purpleHue);
        fb.addF32(Tag::DefringeGreenAmount, state.defringe.greenAmount);
        fb.addF32(Tag::DefringeGreenHue, state.defringe.greenHue);
        if (!state.localMasks.isDefault()) {
            fb.addLocalMasks(state.localMasks);
        }
        if (!state.spotHeal.isDefault()) {
            fb.addSpotHeal(state.spotHeal);
        }
    } else {
        fb.addU32(Tag::HdrProcessingVersion, state.hdr.processingVersion);
        uint32_t inputTypeCode = 0;
        if (state.hdr.inputType == "raw") inputTypeCode = 1;
        else if (state.hdr.inputType == "proraw") inputTypeCode = 2;
        fb.addU32(Tag::HdrInputType, inputTypeCode);
        fb.addF32(Tag::HdrRelativeTemp, state.hdr.relativeTemperature);
        fb.addF32(Tag::HdrRelativeTint, state.hdr.relativeTint);
        fb.addF32(Tag::HdrPeakLimitEv, state.hdr.peakLimitEV);
        fb.addF32(Tag::HdrSdrExposureEv, state.hdr.sdrExposureEV);
        fb.addF32(Tag::HdrSdrContrast, state.hdr.sdrContrast);
        fb.addF32(Tag::HdrSdrSaturation, state.hdr.sdrSaturation);
        fb.addF32(Tag::HdrSharpening, state.hdr.sharpening);
        fb.addF32(Tag::HdrClarity, state.hdr.clarity);
        fb.addF32(Tag::HdrDehaze, state.hdr.dehaze);
        fb.addF32(Tag::HdrDenoise, state.hdr.denoise);
        if (state.hdr.lookSha256.empty()) {
            fb.addNull(Tag::HdrLookSha256, ValueType::Utf8);
        } else {
            fb.addUtf8(Tag::HdrLookSha256, state.hdr.lookSha256);
        }
        fb.addBool(Tag::HdrOutputEnabled, state.hdr.hdrOutput);
        fb.addU32(Tag::HdrBaseColor, static_cast<uint32_t>(state.hdr.baseColor));

        fb.addBool(Tag::HdrCamDevPresent, state.hdr.hasCameraDevelopment);
        if (state.hdr.hasCameraDevelopment) {
            const auto& dev = state.hdr.cameraDevelopment;
            fb.addU32(Tag::HdrCamDevWbMode, static_cast<uint32_t>(dev.whiteBalance));
            fb.addF32(Tag::HdrCamDevTemperature, dev.temperature);
            fb.addF32(Tag::HdrCamDevTint, dev.tint);
            fb.addU32(Tag::HdrCamDevExposureRef, static_cast<uint32_t>(dev.exposureReference));
            fb.addU32(Tag::HdrCamDevFbddLevel, dev.fbddLevel);
            fb.addBool(Tag::HdrCamDevLensDistortion, dev.lensDistortion);
            fb.addBool(Tag::HdrCamDevLensTca, dev.lensTca);
            fb.addBool(Tag::HdrCamDevLensVignetting, dev.lensVignetting);
            fb.addBool(Tag::HdrCamDevLensAutoCrop, dev.lensAutoCrop);
            if (dev.lensProfileId.empty()) {
                fb.addNull(Tag::HdrCamDevLensProfileId, ValueType::Utf8);
            } else {
                fb.addUtf8(Tag::HdrCamDevLensProfileId, dev.lensProfileId);
            }
            if (dev.cameraProfilePath.empty()) {
                fb.addNull(Tag::HdrCamDevCameraProfilePath, ValueType::Utf8);
            } else {
                fb.addUtf8(Tag::HdrCamDevCameraProfilePath, dev.cameraProfilePath);
            }
            if (dev.cameraProfileSha256.empty()) {
                fb.addNull(Tag::HdrCamDevCameraProfileSha256, ValueType::Utf8);
            } else {
                fb.addUtf8(Tag::HdrCamDevCameraProfileSha256, dev.cameraProfileSha256);
            }
            fb.addBool(Tag::HdrCamDevUseAi, dev.useAi);
            if (dev.hasProcessingVersion) {
                fb.addU32(Tag::HdrCamDevProcessingVersion, static_cast<uint32_t>(dev.processingVersion));
            } else {
                fb.addNull(Tag::HdrCamDevProcessingVersion, ValueType::U32);
            }
            appendCaptureSharpeningTlv(fb, dev.rawDetail, dev.captureSharpening, true);
        }
    }
    return fb.build();
}

bool decodeEditStateBinaryFrame(
    const void* frameBytes,
    size_t byteSize,
    bool hasCommittedState,
    const CanonicalEditState& committedState,
    CanonicalEditState& outState,
    FrameOp& outOp,
    std::string* error
) {
    auto fail = [&](const char* message) {
        if (error) *error = message;
        return false;
    };

    if (!frameBytes || byteSize < kFrameHeaderBytes || byteSize > kMaxFrameBytes) {
        return fail("Invalid RFB1 frame pointer or size");
    }

    const auto* bytes = static_cast<const uint8_t*>(frameBytes);
    if (std::memcmp(bytes, kFrameMagic, 4) != 0) {
        return fail("Invalid RFB1 magic");
    }
    const uint16_t wireVersion = readU16LE(bytes + 4);
    if (wireVersion != kWireVersion) {
        return fail("Unsupported RFB1 wire version");
    }
    const uint16_t modeFlags = readU16LE(bytes + 6);
    if ((modeFlags & ~kModeAllowedMask) != 0u) {
        return fail("Reserved RFB1 mode flags must be zero");
    }
    const uint16_t opRaw = modeFlags & kModeOpMask;
    if (opRaw > 1u) {
        return fail("Unsupported RFB1 mode op");
    }
    const FrameOp op = static_cast<FrameOp>(opRaw);
    const FrameMode mode = (modeFlags & kModeKindBit) != 0u ? FrameMode::Hdr : FrameMode::Sdr;
    const bool isHdr = (mode == FrameMode::Hdr);

    const uint32_t recordCount = readU32LE(bytes + 8);
    const uint32_t payloadBytes = readU32LE(bytes + 12);
    if (static_cast<size_t>(payloadBytes) > kMaxFrameBytes - kFrameHeaderBytes ||
        kFrameHeaderBytes + static_cast<size_t>(payloadBytes) != byteSize) {
        return fail("RFB1 payload_bytes mismatch");
    }

    if (op == FrameOp::IncrementalPatch && hasCommittedState && committedState.isHdr != isHdr) {
        return fail("RFB1 incremental patch mode mismatch with committed session state");
    }

    CanonicalEditState candidate = (op == FrameOp::IncrementalPatch && hasCommittedState)
        ? committedState : makeCanonicalDefaults(mode);
    candidate.captureSharpening = resolveEffectiveCaptureSharpening(candidate.rawDetail, candidate.captureSharpening);
    candidate.rawDetail = candidate.captureSharpening.enabled;
    candidate.hdr.cameraDevelopment.captureSharpening = resolveEffectiveCaptureSharpening(
        candidate.hdr.cameraDevelopment.rawDetail, candidate.hdr.cameraDevelopment.captureSharpening);
    candidate.hdr.cameraDevelopment.rawDetail = candidate.hdr.cameraDevelopment.captureSharpening.enabled;

    std::bitset<0x0B00> seenTags;
    bool sawSchemaVersion = false, sawHdrProcessingVersion = false, sawHdrInputType = false, sawExposureMode = false;
    bool sawHslIndividual = false, sawHslAll = false, sawCamDevFalse = false, sawCamDevField = false;
    bool sawRawDetail = false, sawCsFlags = false, sawHdrRawDetail = false, sawHdrCsFlags = false;
    size_t offset = kFrameHeaderBytes;
    for (uint32_t recIdx = 0; recIdx < recordCount; ++recIdx) {
        if (byteSize - offset < kRecordHeaderBytes) return fail("Truncated RFB1 record header");
        const uint16_t tag = readU16LE(bytes + offset);
        const uint8_t valueType = bytes[offset + 2];
        const uint8_t flags = bytes[offset + 3];
        const uint32_t valueLen = readU32LE(bytes + offset + 4);
        offset += kRecordHeaderBytes;
        if ((flags & ~kFlagIsNull) != 0u) return fail("Reserved RFB1 record flags must be zero");
        const bool isNull = (flags & kFlagIsNull) != 0u;
        if (isNull && valueLen != 0u) return fail("RFB1 IS_NULL record must have zero length");
        if (valueType > static_cast<uint8_t>(ValueType::Blob)) return fail("Unknown RFB1 value_type");
        if (static_cast<size_t>(valueLen) > byteSize - offset) return fail("Truncated RFB1 record payload");
        const uint8_t* payload = bytes + offset;
        offset += valueLen;
        if (tag >= seenTags.size()) return fail("Unknown RFB1 tag");
        if (seenTags.test(tag)) return fail("Duplicate RFB1 tag");
        seenTags.set(tag);

        const auto expectType = [&](ValueType expected, bool nullable) -> bool {
            if (valueType != static_cast<uint8_t>(expected)) return false;
            if (isNull && !nullable) return false;
            return true;
        };
        const auto readBoolVal = [&](bool& dst) -> bool {
            if (!expectType(ValueType::Bool, false) || valueLen != 1u) return false;
            if (payload[0] > 1u) return false;
            dst = payload[0] != 0u;
            return true;
        };
        const auto readU32Val = [&](uint32_t& dst) -> bool {
            if (!expectType(ValueType::U32, false) || valueLen != 4u) return false;
            dst = readU32LE(payload);
            return true;
        };
        const auto readI32Val = [&](int32_t& dst) -> bool {
            if (!expectType(ValueType::I32, false) || valueLen != 4u) return false;
            dst = readI32LE(payload);
            return true;
        };
        const auto readF32Val = [&](float& dst, float lo, float hi) -> bool {
            if (!expectType(ValueType::F32, false) || valueLen != 4u) return false;
            const float v = readF32LE(payload);
            if (!std::isfinite(v) || v < lo || v > hi) return false;
            dst = normalizeSignedZero(v);
            return true;
        };
        const auto readUtf8Val = [&](std::string& dst, bool nullable) -> bool {
            if (!expectType(ValueType::Utf8, nullable)) return false;
            if (isNull) {
                dst.clear();
                return true;
            }
            if (!isValidUtf8NoNul(payload, valueLen)) return false;
            dst.assign(reinterpret_cast<const char*>(payload), valueLen);
            return true;
        };

        const Tag t = static_cast<Tag>(tag);

        if (!isHdr && tag >= 0x0700u && tag <= 0x081Fu) {
            return fail("HDR-only tag rejected in SDR frame");
        }
        if (isHdr) {
            const bool sdrOnly =
                t == Tag::ProcessingVersion ||
                t == Tag::X3fMode ||
                t == Tag::RawDetail ||
                t == Tag::TiffCompression ||
                t == Tag::ExportColorSpace ||
                (tag >= 0x000Eu && tag <= 0x0019u) ||
                t == Tag::RasterInput ||
                (tag >= 0x0102u && tag <= 0x0107u) ||
                t == Tag::ExposureMode ||
                t == Tag::Brightness ||
                (tag >= 0x0300u && tag <= 0x0302u) ||
                (tag >= 0x0330u && tag <= 0x033Bu) ||
                (tag >= 0x0408u && tag <= 0x0416u) ||
                (tag >= 0x0500u && tag <= 0x0508u) ||
                (tag >= 0x0610u && tag <= 0x0618u) ||
                (tag >= 0x0A00u && tag <= 0x0A1Fu);
            if (sdrOnly) {
                return fail("SDR-only tag rejected in HDR frame");
            }
        }

        switch (t) {
        case Tag::SchemaVersion: {
            uint32_t v = 0;
            if (!readU32Val(v)) return fail("Invalid TAG_SCHEMA_VERSION");
            if (isHdr) {
                const uint32_t hdrVer = hdrProcessingVersionForSchema(v);
                if (hdrVer == 0u) return fail("Invalid HDR schema_version");
                candidate.schemaVersion = v;
                if (!sawHdrProcessingVersion) {
                    candidate.hdr.processingVersion = hdrVer;
                }
            } else {
                if (!isValidSdrSchemaVersion(v)) return fail("Invalid SDR schema_version");
                candidate.schemaVersion = v;
            }
            sawSchemaVersion = true;
            break;
        }
        case Tag::ProcessingVersion: {
            uint32_t v = 0;
            if (!readU32Val(v)) return fail("Invalid TAG_PROCESSING_VERSION");
            if (!validProcessingVersion(static_cast<int64_t>(v))) return fail("Out-of-range processing_version");
            const auto pv = static_cast<ProcessingVersion>(v);
            candidate.processingVersion = pv;
            candidate.wavelet.processingVersion = pv;
            break;
        }
        case Tag::X3fMode: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1u) return fail("Invalid TAG_X3F_MODE");
            candidate.x3fMode = static_cast<X3fMode>(v);
            break;
        }
        case Tag::RawDetail: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1u) return fail("Invalid TAG_RAW_DETAIL");
            const bool enabled = (v == 1u);
            if (sawCsFlags && candidate.captureSharpening.enabled != enabled) return fail("TAG_RAW_DETAIL conflicts with capture_sharpening flags");
            candidate.rawDetail = enabled;
            candidate.captureSharpening.enabled = enabled;
            sawRawDetail = true;
            break;
        }
        case Tag::CaptureSharpeningFlags: case Tag::CaptureSharpeningRadius: case Tag::CaptureSharpeningThreshold:
        case Tag::CaptureSharpeningIterations: case Tag::CaptureSharpeningCornerBoost: {
            const char* csErr = nullptr;
            if (!decodeCaptureSharpeningTlvTag(tag, valueType, isNull, payload, valueLen, false,
                    sawRawDetail, sawCsFlags, candidate.rawDetail, candidate.captureSharpening, csErr))
                return fail(csErr);
            break;
        }
        case Tag::InputPath: {
            if (!readUtf8Val(candidate.inputPath, false)) return fail("Invalid TAG_INPUT_PATH");
            break;
        }
        case Tag::RasterInput: {
            if (!readBoolVal(candidate.rasterInput)) return fail("Invalid TAG_RASTER_INPUT");
            break;
        }
        case Tag::OutputPath: {
            if (!readUtf8Val(candidate.outputPath, false)) return fail("Invalid TAG_OUTPUT_PATH");
            break;
        }
        case Tag::OutputFormat: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 5u) return fail("Invalid TAG_OUTPUT_FORMAT");
            const auto fmt = static_cast<RenderOutputFormat>(v);
            if (isHdr && fmt != RenderOutputFormat::JPEG &&
                fmt != RenderOutputFormat::PNG && fmt != RenderOutputFormat::DNG) {
                return fail("Invalid HDR TAG_OUTPUT_FORMAT");
            }
            candidate.outputFormat = fmt;
            break;
        }
        case Tag::TiffCompression: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1u) return fail("Invalid TAG_TIFF_COMPRESSION");
            candidate.tiffCompression = static_cast<TiffCompression>(v);
            break;
        }
        case Tag::ExportColorSpace: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 3u) return fail("Invalid TAG_EXPORT_COLOR_SPACE");
            candidate.exportColorSpace = static_cast<ExportColorSpace>(v);
            break;
        }
        case Tag::InputProfileSource: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 2u) return fail("Invalid TAG_INPUT_PROFILE_SOURCE");
            const auto src = static_cast<CanonicalInputProfileSource>(v);
            if (src == CanonicalInputProfileSource::None) {
                candidate.inputProfile = CanonicalInputProfile{};
            } else {
                candidate.inputProfile.source = src;
            }
            break;
        }
        case Tag::InputProfilePath: {
            std::string s;
            if (!readUtf8Val(s, true)) return fail("Invalid TAG_INPUT_PROFILE_PATH");
            candidate.inputProfile.path = std::move(s);
            break;
        }
        case Tag::InputProfileSha256: {
            std::string s;
            if (!readUtf8Val(s, true)) return fail("Invalid TAG_INPUT_PROFILE_SHA256");
            if (!s.empty() && !isLowerHex64(s)) return fail("Invalid TAG_INPUT_PROFILE_SHA256 digest");
            candidate.inputProfile.sha256 = std::move(s);
            break;
        }
        case Tag::InputProfileName: {
            std::string s;
            if (!readUtf8Val(s, true)) return fail("Invalid TAG_INPUT_PROFILE_NAME");
            candidate.inputProfile.profileName = std::move(s);
            break;
        }
        case Tag::InputProfileCameraModel: {
            std::string s;
            if (!readUtf8Val(s, true)) return fail("Invalid TAG_INPUT_PROFILE_CAMERA_MODEL");
            candidate.inputProfile.uniqueCameraModel = std::move(s);
            break;
        }
        case Tag::InputProfileDngIndex: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1024u) return fail("Invalid TAG_INPUT_PROFILE_DNG_INDEX");
            candidate.inputProfile.dngProfileIndex = v;
            break;
        }
        case Tag::InputProfileFlags: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 7u) return fail("Invalid TAG_INPUT_PROFILE_FLAGS");
            candidate.inputProfile.hueSatMap = (v & 1u) != 0u;
            candidate.inputProfile.lookTable = (v & 2u) != 0u;
            candidate.inputProfile.toneCurve = (v & 4u) != 0u;
            break;
        }
        case Tag::JpegQuality: {
            uint32_t v = 0;
            if (!readU32Val(v) || v < 1u || v > 100u) return fail("Invalid TAG_JPEG_QUALITY");
            candidate.jpegQuality = v;
            break;
        }
        case Tag::OutputLongEdge: {
            uint32_t v = 0;
            if (!readU32Val(v)) return fail("Invalid TAG_OUTPUT_LONG_EDGE");
            if (isHdr && v > 65535u) return fail("HDR output_long_edge out of range");
            candidate.outputLongEdge = v;
            break;
        }
        case Tag::OutputSharpening: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > static_cast<uint32_t>(OutputSharpening::High)) {
                return fail("Invalid TAG_OUTPUT_SHARPENING");
            }
            candidate.outputSharpening = static_cast<OutputSharpening>(v);
            break;
        }
        case Tag::LookPath: {
            if (!readUtf8Val(candidate.lookPath, true)) return fail("Invalid TAG_LOOK_PATH");
            break;
        }
        case Tag::LookStrength: {
            if (!readF32Val(candidate.lookStrength, 0.0f, 2.0f)) return fail("Invalid TAG_LOOK_STRENGTH");
            break;
        }
        case Tag::MasterRecipeActive: {
            if (!readBoolVal(candidate.masterRecipe.active)) return fail("Invalid TAG_MASTER_RECIPE_ACTIVE");
            break;
        }
        case Tag::MasterRecipeStrength: {
            if (!readF32Val(candidate.masterRecipe.strength, 0.0f, 2.0f)) return fail("Invalid TAG_MASTER_RECIPE_STRENGTH");
            break;
        }
        case Tag::MasterRecipeCustomWb: {
            if (!readBoolVal(candidate.masterRecipe.customWb)) return fail("Invalid TAG_MASTER_RECIPE_CUSTOM_WB");
            break;
        }
        case Tag::MasterRecipeTempKelvin: {
            if (!readF32Val(candidate.masterRecipe.temperatureKelvin, 2000.0f, 50000.0f)) {
                return fail("Invalid TAG_MASTER_RECIPE_TEMP_KELVIN");
            }
            break;
        }
        case Tag::MasterRecipeTint: {
            if (!readF32Val(candidate.masterRecipe.tint, -150.0f, 150.0f)) return fail("Invalid TAG_MASTER_RECIPE_TINT");
            break;
        }
        case Tag::MasterRecipeWbPolicy: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1u) return fail("Invalid TAG_MASTER_RECIPE_WB_POLICY");
            candidate.masterRecipe.uncalibratedFallback = static_cast<UncalibratedWbPolicy>(v);
            break;
        }
        case Tag::ExposureEv: {
            const float limit = isHdr ? 4.0f : 20.0f;
            if (!readF32Val(candidate.exposureEv, -limit, limit)) return fail("Invalid TAG_EXPOSURE_EV");
            break;
        }
        case Tag::ExposureMode: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 3u) return fail("Invalid TAG_EXPOSURE_MODE");
            candidate.exposureMode = static_cast<RawExposureMode>(v);
            sawExposureMode = true;
            break;
        }
        case Tag::Brightness: {
            if (!expectType(ValueType::F32, false) || valueLen != 4u) return fail("Invalid TAG_BRIGHTNESS");
            const float v = readF32LE(payload);
            if (!std::isfinite(v) || v <= 0.0f) return fail("Out-of-range TAG_BRIGHTNESS");
            candidate.brightness = v;
            break;
        }
        case Tag::Contrast: {
            if (!readF32Val(candidate.contrast, 0.0f, 2.0f)) return fail("Invalid TAG_CONTRAST");
            break;
        }
        case Tag::Highlights: {
            if (!readF32Val(candidate.highlights, -1.0f, 1.0f)) return fail("Invalid TAG_HIGHLIGHTS");
            break;
        }
        case Tag::Shadows: {
            if (!readF32Val(candidate.shadows, -1.0f, 1.0f)) return fail("Invalid TAG_SHADOWS");
            break;
        }
        case Tag::SCurve: {
            if (!readF32Val(candidate.sCurve, -1.0f, 1.0f)) return fail("Invalid TAG_S_CURVE");
            break;
        }
        case Tag::ToneCurveMaster:
        case Tag::ToneCurveRed:
        case Tag::ToneCurveGreen:
        case Tag::ToneCurveBlue: {
            if (!expectType(ValueType::Blob, false) || valueLen < 8u) {
                return fail("Invalid TAG_TONE_CURVE header");
            }
            const uint32_t modeRaw = readU32LE(payload);
            const uint32_t count = readU32LE(payload + 4);
            if (modeRaw > 1u || count > kToneCurveMaxPoints) {
                return fail("Invalid TAG_TONE_CURVE mode or count");
            }
            if (modeRaw == 0u && count != 0u) {
                return fail("Legacy tone curve must have 0 points");
            }
            if (modeRaw == 1u && count < 2u) {
                return fail("Custom tone curve must have at least 2 points");
            }
            if (static_cast<size_t>(valueLen) != 8u + static_cast<size_t>(count) * 16u) {
                return fail("TAG_TONE_CURVE payload length mismatch");
            }
            ToneCurveConfig cfg{};
            cfg.mode = static_cast<ToneCurveMode>(modeRaw);
            cfg.count = count;
            for (uint32_t i = 0; i < count; ++i) {
                const double px = readF64LE(payload + 8u + static_cast<size_t>(i) * 16u);
                const double py = readF64LE(payload + 8u + static_cast<size_t>(i) * 16u + 8u);
                if (!std::isfinite(px) || !std::isfinite(py)) {
                    return fail("Nonfinite tone curve control point");
                }
                cfg.points[i] = {normalizeSignedZero(px), normalizeSignedZero(py)};
            }
            if (t == Tag::ToneCurveMaster) candidate.toneCurve = cfg;
            else if (t == Tag::ToneCurveRed) candidate.channelCurves[0] = cfg;
            else if (t == Tag::ToneCurveGreen) candidate.channelCurves[1] = cfg;
            else candidate.channelCurves[2] = cfg;
            break;
        }
        case Tag::CurveApplyToLuminosity: {
            if (!readBoolVal(candidate.curveApplyToLuminosity)) return fail("Invalid TAG_CURVE_APPLY_TO_LUMINOSITY");
            break;
        }
        case Tag::ParametricCurve: {
            if (!expectType(ValueType::Blob, false) || valueLen != 28u) {
                return fail("Invalid TAG_PARAMETRIC_CURVE");
            }
            ToneCurveParametricConfig p{};
            p.highlights = normalizeSignedZero(readF32LE(payload + 0));
            p.lights = normalizeSignedZero(readF32LE(payload + 4));
            p.darks = normalizeSignedZero(readF32LE(payload + 8));
            p.shadows = normalizeSignedZero(readF32LE(payload + 12));
            p.splitShadow = normalizeSignedZero(readF32LE(payload + 16));
            p.splitMidtone = normalizeSignedZero(readF32LE(payload + 20));
            p.splitHighlight = normalizeSignedZero(readF32LE(payload + 24));
            if (!p.valid()) return fail("Out-of-range TAG_PARAMETRIC_CURVE");
            candidate.parametricCurve = p;
            break;
        }
        case Tag::ToneBlackPoint: {
            if (!readF32Val(candidate.toneControls.blackPoint, -1.0f, 1.0f)) return fail("Invalid TAG_TONE_BLACK_POINT");
            break;
        }
        case Tag::ToneWhitePoint: {
            if (!readF32Val(candidate.toneControls.whitePoint, -1.0f, 1.0f)) return fail("Invalid TAG_TONE_WHITE_POINT");
            break;
        }
        case Tag::ColorVibrance: {
            if (!readF32Val(candidate.toneControls.vibrance, -1.0f, 1.0f)) return fail("Invalid TAG_COLOR_VIBRANCE");
            break;
        }
        case Tag::WbMode: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 4u) return fail("Invalid TAG_WB_MODE");
            candidate.whiteBalanceMode = static_cast<RenderWhiteBalanceMode>(v);
            break;
        }
        case Tag::WbTempKelvin: {
            if (!expectType(ValueType::F32, true)) return fail("Invalid TAG_WB_TEMP_KELVIN");
            if (isNull) {
                candidate.temperatureKelvin = 6500.0f;
            } else if (!readF32Val(candidate.temperatureKelvin, 2000.0f, 50000.0f)) {
                return fail("Out-of-range TAG_WB_TEMP_KELVIN");
            }
            break;
        }
        case Tag::WbTint: {
            if (!expectType(ValueType::F32, true)) return fail("Invalid TAG_WB_TINT");
            if (isNull) {
                candidate.tint = 0.0f;
            } else if (!readF32Val(candidate.tint, -150.0f, 150.0f)) {
                return fail("Out-of-range TAG_WB_TINT");
            }
            break;
        }
        case Tag::Saturation: {
            if (!readF32Val(candidate.saturation, 0.0f, 2.0f)) return fail("Invalid TAG_SATURATION");
            break;
        }
        case Tag::GradingShadows:
        case Tag::GradingMidtones:
        case Tag::GradingHighlights:
        case Tag::GradingGlobal: {
            if (!expectType(ValueType::Blob, false) || valueLen != 12u) {
                return fail("Invalid TAG_GRADING_*");
            }
            ColorGradingWheel w{};
            w.hue = normalizeSignedZero(readF32LE(payload + 0));
            w.saturation = normalizeSignedZero(readF32LE(payload + 4));
            w.luminance = normalizeSignedZero(readF32LE(payload + 8));
            if (w.hue == 360.0f) w.hue = 0.0f;
            if (!std::isfinite(w.hue) || w.hue < 0.0f || w.hue >= 360.0f ||
                !std::isfinite(w.saturation) || w.saturation < 0.0f || w.saturation > 100.0f ||
                !std::isfinite(w.luminance) || w.luminance < -100.0f || w.luminance > 100.0f) {
                return fail("Out-of-range TAG_GRADING_*");
            }
            if (t == Tag::GradingShadows) candidate.colorGrading.wheels[0] = w;
            else if (t == Tag::GradingMidtones) candidate.colorGrading.wheels[1] = w;
            else if (t == Tag::GradingHighlights) candidate.colorGrading.wheels[2] = w;
            else candidate.colorGrading.global = w;
            break;
        }
        case Tag::GradingBlending: {
            if (!readF32Val(candidate.colorGrading.blending, 0.0f, 100.0f)) return fail("Invalid TAG_GRADING_BLENDING");
            break;
        }
        case Tag::GradingBalance: {
            if (!readF32Val(candidate.colorGrading.balance, -100.0f, 100.0f)) return fail("Invalid TAG_GRADING_BALANCE");
            break;
        }
        case Tag::HslHueRed:
        case Tag::HslHueOrange:
        case Tag::HslHueYellow:
        case Tag::HslHueGreen:
        case Tag::HslHueAqua:
        case Tag::HslHueBlue:
        case Tag::HslHuePurple:
        case Tag::HslHueMagenta: {
            if (sawHslAll) return fail("Cannot mix TAG_HSL_ALL with individual HSL tags");
            sawHslIndividual = true;
            const size_t idx = tag - static_cast<uint16_t>(Tag::HslHueRed);
            if (!readF32Val(candidate.hsl.hue[idx], -100.0f, 100.0f)) return fail("Invalid TAG_HSL_HUE_*");
            break;
        }
        case Tag::HslSatRed:
        case Tag::HslSatOrange:
        case Tag::HslSatYellow:
        case Tag::HslSatGreen:
        case Tag::HslSatAqua:
        case Tag::HslSatBlue:
        case Tag::HslSatPurple:
        case Tag::HslSatMagenta: {
            if (sawHslAll) return fail("Cannot mix TAG_HSL_ALL with individual HSL tags");
            sawHslIndividual = true;
            const size_t idx = tag - static_cast<uint16_t>(Tag::HslSatRed);
            if (!readF32Val(candidate.hsl.saturation[idx], -100.0f, 100.0f)) return fail("Invalid TAG_HSL_SAT_*");
            break;
        }
        case Tag::HslLumRed:
        case Tag::HslLumOrange:
        case Tag::HslLumYellow:
        case Tag::HslLumGreen:
        case Tag::HslLumAqua:
        case Tag::HslLumBlue:
        case Tag::HslLumPurple:
        case Tag::HslLumMagenta: {
            if (sawHslAll) return fail("Cannot mix TAG_HSL_ALL with individual HSL tags");
            sawHslIndividual = true;
            const size_t idx = tag - static_cast<uint16_t>(Tag::HslLumRed);
            if (!readF32Val(candidate.hsl.lightness[idx], -100.0f, 100.0f)) return fail("Invalid TAG_HSL_LUM_*");
            break;
        }
        case Tag::HslAll: {
            if (sawHslIndividual) return fail("Cannot mix TAG_HSL_ALL with individual HSL tags");
            if (!expectType(ValueType::Blob, false) || valueLen != 96u) return fail("Invalid TAG_HSL_ALL");
            sawHslAll = true;
            HslOptions h{};
            for (size_t i = 0; i < 8; ++i) {
                h.hue[i] = normalizeSignedZero(readF32LE(payload + i * 4));
                h.saturation[i] = normalizeSignedZero(readF32LE(payload + 32 + i * 4));
                h.lightness[i] = normalizeSignedZero(readF32LE(payload + 64 + i * 4));
            }
            if (!h.valid()) return fail("Out-of-range TAG_HSL_ALL");
            candidate.hsl = h;
            break;
        }
        case Tag::CalShadowTint:
            if (!readF32Val(candidate.calibration.shadowTint, -100.0f, 100.0f)) return fail("Invalid TAG_CAL_SHADOW_TINT");
            break;
        case Tag::CalRedHue:
            if (!readF32Val(candidate.calibration.redHue, -100.0f, 100.0f)) return fail("Invalid TAG_CAL_RED_HUE");
            break;
        case Tag::CalRedSat:
            if (!readF32Val(candidate.calibration.redSaturation, -100.0f, 100.0f)) return fail("Invalid TAG_CAL_RED_SAT");
            break;
        case Tag::CalGreenHue:
            if (!readF32Val(candidate.calibration.greenHue, -100.0f, 100.0f)) return fail("Invalid TAG_CAL_GREEN_HUE");
            break;
        case Tag::CalGreenSat:
            if (!readF32Val(candidate.calibration.greenSaturation, -100.0f, 100.0f)) return fail("Invalid TAG_CAL_GREEN_SAT");
            break;
        case Tag::CalBlueHue:
            if (!readF32Val(candidate.calibration.blueHue, -100.0f, 100.0f)) return fail("Invalid TAG_CAL_BLUE_HUE");
            break;
        case Tag::CalBlueSat:
            if (!readF32Val(candidate.calibration.blueSaturation, -100.0f, 100.0f)) return fail("Invalid TAG_CAL_BLUE_SAT");
            break;
        case Tag::PointColor: {
            if (!expectType(ValueType::Blob, false) || valueLen < 4u) return fail("Invalid TAG_POINT_COLOR");
            const uint32_t count = readU32LE(payload);
            if (count > kPointColorMaxSwatches ||
                static_cast<size_t>(valueLen) != 4u + static_cast<size_t>(count) * 48u) {
                return fail("Invalid TAG_POINT_COLOR size or count");
            }
            PointColorOptions pc{};
            pc.swatchCount = count;
            for (uint32_t i = 0; i < count; ++i) {
                const uint8_t* sp = payload + 4u + static_cast<size_t>(i) * 48u;
                auto& s = pc.swatches[i];
                s.srcHue = normalizeSignedZero(readF32LE(sp + 0));
                if (s.srcHue == 360.0f) s.srcHue = 0.0f;
                s.srcSaturation = normalizeSignedZero(readF32LE(sp + 4));
                s.srcLuminance = normalizeSignedZero(readF32LE(sp + 8));
                s.hueShift = normalizeSignedZero(readF32LE(sp + 12));
                s.saturationShift = normalizeSignedZero(readF32LE(sp + 16));
                s.luminanceShift = normalizeSignedZero(readF32LE(sp + 20));
                s.variance = normalizeSignedZero(readF32LE(sp + 24));
                s.range = normalizeSignedZero(readF32LE(sp + 28));
                s.hueRange = normalizeSignedZero(readF32LE(sp + 32));
                s.satRange = normalizeSignedZero(readF32LE(sp + 36));
                s.lumRange = normalizeSignedZero(readF32LE(sp + 40));
                if (sp[44] > 1u || sp[45] != 0u || sp[46] != 0u || sp[47] != 0u) {
                    return fail("Invalid TAG_POINT_COLOR swatch flags/padding");
                }
                s.enabled = sp[44] != 0u;
            }
            if (!pc.valid()) return fail("Out-of-range TAG_POINT_COLOR");
            candidate.pointColor = pc;
            break;
        }
        case Tag::SelectiveColor: {
            if (!expectType(ValueType::Blob, false) || valueLen != 148u) return fail("Invalid TAG_SELECTIVE_COLOR");
            const uint32_t methodRaw = readU32LE(payload);
            if (methodRaw > 1u) return fail("Invalid TAG_SELECTIVE_COLOR method");
            SelectiveColorOptions sc{};
            sc.method = static_cast<SelectiveColorMethod>(methodRaw);
            for (size_t i = 0; i < kSelectiveColorBandCount; ++i) {
                const uint8_t* bp = payload + 4u + i * 16u;
                sc.bands[i].cyan = normalizeSignedZero(readF32LE(bp + 0));
                sc.bands[i].magenta = normalizeSignedZero(readF32LE(bp + 4));
                sc.bands[i].yellow = normalizeSignedZero(readF32LE(bp + 8));
                sc.bands[i].black = normalizeSignedZero(readF32LE(bp + 12));
            }
            if (!sc.valid()) return fail("Out-of-range TAG_SELECTIVE_COLOR");
            candidate.selectiveColor = sc;
            break;
        }
        case Tag::BwEnabled: {
            if (!readBoolVal(candidate.bw.enabled)) return fail("Invalid TAG_BW_ENABLED");
            break;
        }
        case Tag::BwMixer: {
            if (!expectType(ValueType::Blob, false) || valueLen != 32u) return fail("Invalid TAG_BW_MIXER");
            for (size_t i = 0; i < kBwMixerChannelCount; ++i) {
                candidate.bw.weights[i] = normalizeSignedZero(readF32LE(payload + i * 4));
            }
            if (!candidate.bw.valid()) return fail("Out-of-range TAG_BW_MIXER");
            break;
        }
        case Tag::VignetteAmount:
            if (!readF32Val(candidate.effects.vignetteAmount, -100.0f, 100.0f)) return fail("Invalid TAG_VIGNETTE_AMOUNT");
            break;
        case Tag::VignetteMidpoint:
            if (!readF32Val(candidate.effects.vignetteMidpoint, 0.0f, 100.0f)) return fail("Invalid TAG_VIGNETTE_MIDPOINT");
            break;
        case Tag::VignetteRoundness:
            if (!readF32Val(candidate.effects.vignetteRoundness, -100.0f, 100.0f)) return fail("Invalid TAG_VIGNETTE_ROUNDNESS");
            break;
        case Tag::VignetteFeather:
            if (!readF32Val(candidate.effects.vignetteFeather, 0.0f, 100.0f)) return fail("Invalid TAG_VIGNETTE_FEATHER");
            break;
        case Tag::VignetteHighlights:
            if (!readF32Val(candidate.effects.vignetteHighlights, 0.0f, 100.0f)) return fail("Invalid TAG_VIGNETTE_HIGHLIGHTS");
            break;
        case Tag::GrainAmount: {
            if (!readF32Val(candidate.effects.grainAmount, 0.0f, 100.0f)) return fail("Invalid TAG_GRAIN_AMOUNT");
            break;
        }
        case Tag::GrainSize: {
            if (!readF32Val(candidate.effects.grainSize, 0.0f, 100.0f)) return fail("Invalid TAG_GRAIN_SIZE");
            break;
        }
        case Tag::GrainRoughness: {
            if (!readF32Val(candidate.effects.grainRoughness, 0.0f, 100.0f)) return fail("Invalid TAG_GRAIN_ROUGHNESS");
            break;
        }
        case Tag::GrainToneCurve: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1u) return fail("Invalid TAG_GRAIN_TONE_CURVE");
            candidate.effects.grainToneCurve = static_cast<GrainToneCurve>(v);
            break;
        }
        case Tag::GrainFormatPreset: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 2u) return fail("Invalid TAG_GRAIN_FORMAT_PRESET");
            candidate.effects.grainFormatPreset = static_cast<GrainFormatPreset>(v);
            break;
        }
        case Tag::AtmosphereClarity: {
            if (!readF32Val(candidate.atmosphere.clarity, -1.0f, 1.0f)) return fail("Invalid TAG_ATMOSPHERE_CLARITY");
            break;
        }
        case Tag::AtmosphereDehaze: {
            if (!readF32Val(candidate.atmosphere.dehaze, -1.0f, 1.0f)) return fail("Invalid TAG_ATMOSPHERE_DEHAZE");
            break;
        }
        case Tag::AtmosphereTexture: {
            if (!readF32Val(candidate.atmosphere.texture, -1.0f, 1.0f)) return fail("Invalid TAG_ATMOSPHERE_TEXTURE");
            break;
        }
        case Tag::HalationAmount: {
            if (!readF32Val(candidate.filmOptics.halationAmount, 0.0f, 100.0f)) return fail("Invalid TAG_HALATION_AMOUNT");
            break;
        }
        case Tag::HalationThreshold: {
            if (!readF32Val(candidate.filmOptics.halationThreshold, 0.0f, 100.0f)) return fail("Invalid TAG_HALATION_THRESHOLD");
            break;
        }
        case Tag::HalationRadius: {
            if (!readF32Val(candidate.filmOptics.halationRadius, 0.0f, 100.0f)) return fail("Invalid TAG_HALATION_RADIUS");
            break;
        }
        case Tag::HalationHue: {
            if (!readF32Val(candidate.filmOptics.halationHue, -100.0f, 100.0f)) return fail("Invalid TAG_HALATION_HUE");
            break;
        }
        case Tag::BloomAmount: {
            if (!readF32Val(candidate.filmOptics.bloomAmount, 0.0f, 100.0f)) return fail("Invalid TAG_BLOOM_AMOUNT");
            break;
        }
        case Tag::BloomThreshold: {
            if (!readF32Val(candidate.filmOptics.bloomThreshold, 0.0f, 100.0f)) return fail("Invalid TAG_BLOOM_THRESHOLD");
            break;
        }
        case Tag::BloomRadius: {
            if (!readF32Val(candidate.filmOptics.bloomRadius, 0.0f, 100.0f)) return fail("Invalid TAG_BLOOM_RADIUS");
            break;
        }
        case Tag::Sharpening: {
            if (!readF32Val(candidate.sharpening, 0.0f, 2.0f)) return fail("Invalid TAG_SHARPENING");
            break;
        }
        case Tag::SharpenV2Luminance: {
            if (!readBoolVal(candidate.sharpenV2.luminanceV2)) return fail("Invalid TAG_SHARPEN_V2_LUMINANCE");
            break;
        }
        case Tag::SharpenV2Radius: {
            if (!readF32Val(candidate.sharpenV2.radius, 0.5f, 3.0f)) return fail("Invalid TAG_SHARPEN_V2_RADIUS");
            break;
        }
        case Tag::SharpenV2Detail: {
            if (!readF32Val(candidate.sharpenV2.detail, 0.0f, 100.0f)) return fail("Invalid TAG_SHARPEN_V2_DETAIL");
            break;
        }
        case Tag::SharpenV2Masking: {
            if (!readF32Val(candidate.sharpenV2.masking, 0.0f, 100.0f)) return fail("Invalid TAG_SHARPEN_V2_MASKING");
            break;
        }
        case Tag::RawNoiseReduction: {
            int32_t v = 0;
            if (!readI32Val(v) || v < 0 || v > 2) return fail("Invalid TAG_RAW_NOISE_REDUCTION");
            candidate.rawNoiseReduction = v;
            break;
        }
        case Tag::ChromaDenoise: {
            if (!expectType(ValueType::I32, true)) return fail("Invalid TAG_CHROMA_DENOISE");
            if (isNull) {
                candidate.chromaDenoise = 0;
            } else {
                int32_t v = 0;
                if (!readI32Val(v) || v < 0 || v > 2) return fail("Out-of-range TAG_CHROMA_DENOISE");
                candidate.chromaDenoise = v;
            }
            break;
        }
        case Tag::WaveletDenoise: {
            if (!expectType(ValueType::Blob, true)) return fail("Invalid TAG_WAVELET_DENOISE");
            if (isNull) {
                candidate.wavelet = WaveletDenoiseOptions{false, 0.0f, 46.0f, 50.0f, candidate.processingVersion};
            } else {
                if (valueLen != 16u) return fail("Invalid TAG_WAVELET_DENOISE blob length");
                const uint32_t en = readU32LE(payload + 0);
                if (en > 1u) return fail("Invalid TAG_WAVELET_DENOISE enabled flag");
                WaveletDenoiseOptions w{};
                w.enabled = en != 0u;
                w.luma = normalizeSignedZero(readF32LE(payload + 4));
                w.chroma = normalizeSignedZero(readF32LE(payload + 8));
                w.coarse = normalizeSignedZero(readF32LE(payload + 12));
                w.processingVersion = candidate.processingVersion;
                if (!validWaveletDenoiseOptions(w)) return fail("Out-of-range TAG_WAVELET_DENOISE");
                candidate.wavelet = w;
            }
            break;
        }
        case Tag::AiDenoiseBlend: {
            if (!readF32Val(candidate.aiDenoiseBlend, 0.0f, 1.0f)) return fail("Invalid TAG_AI_DENOISE_BLEND");
            candidate.hasAiDenoiseBlend = true;
            break;
        }
        case Tag::AiDenoiseMode: {
            uint32_t mode = 0;
            if (!readU32Val(mode) || mode > 1u) return fail("Invalid TAG_AI_DENOISE_MODE");
            candidate.aiDenoiseMode = static_cast<uint8_t>(mode);
            candidate.hasAiDenoiseMode = true;
            break;
        }
        case Tag::CropX: {
            if (!readF32Val(candidate.geometry.crop_x, 0.0f, 1.0f)) return fail("Invalid TAG_CROP_X");
            break;
        }
        case Tag::CropY: {
            if (!readF32Val(candidate.geometry.crop_y, 0.0f, 1.0f)) return fail("Invalid TAG_CROP_Y");
            break;
        }
        case Tag::CropWidth: {
            if (!readF32Val(candidate.geometry.crop_width, 0.0f, 1.0f) || candidate.geometry.crop_width <= 0.0f) {
                return fail("Invalid TAG_CROP_WIDTH");
            }
            break;
        }
        case Tag::CropHeight: {
            if (!readF32Val(candidate.geometry.crop_height, 0.0f, 1.0f) || candidate.geometry.crop_height <= 0.0f) {
                return fail("Invalid TAG_CROP_HEIGHT");
            }
            break;
        }
        case Tag::QuarterTurns: {
            int32_t v = 0;
            if (!readI32Val(v) || v < 0 || v > 3) return fail("Invalid TAG_QUARTER_TURNS");
            candidate.geometry.quarter_turns = v;
            break;
        }
        case Tag::FlipHorizontal: {
            if (!readBoolVal(candidate.geometry.flip_horizontal)) return fail("Invalid TAG_FLIP_HORIZONTAL");
            break;
        }
        case Tag::FlipVertical: {
            if (!readBoolVal(candidate.geometry.flip_vertical)) return fail("Invalid TAG_FLIP_VERTICAL");
            break;
        }
        case Tag::StraightenDegrees: {
            if (!readF32Val(candidate.geometry.straighten_degrees, -45.0f, 45.0f)) {
                return fail("Invalid TAG_STRAIGHTEN_DEGREES");
            }
            break;
        }
        case Tag::PerspectiveHorizontal: {
            if (!readF32Val(candidate.geometry.perspective_horizontal, -1.0f, 1.0f)) {
                return fail("Invalid TAG_PERSPECTIVE_HORIZONTAL");
            }
            break;
        }
        case Tag::PerspectiveVertical: {
            if (!readF32Val(candidate.geometry.perspective_vertical, -1.0f, 1.0f)) {
                return fail("Invalid TAG_PERSPECTIVE_VERTICAL");
            }
            break;
        }
        case Tag::LensDistortion: {
            if (!readBoolVal(candidate.lensDistortion)) return fail("Invalid TAG_LENS_DISTORTION");
            break;
        }
        case Tag::LensTca: {
            if (!readBoolVal(candidate.lensTca)) return fail("Invalid TAG_LENS_TCA");
            break;
        }
        case Tag::LensVignetting: {
            if (!readBoolVal(candidate.lensVignetting)) return fail("Invalid TAG_LENS_VIGNETTING");
            break;
        }
        case Tag::LensAutoCrop: {
            if (!readBoolVal(candidate.lensAutoCrop)) return fail("Invalid TAG_LENS_AUTO_CROP");
            break;
        }
        case Tag::LensProfileId: {
            if (!readUtf8Val(candidate.lensProfileId, true)) return fail("Invalid TAG_LENS_PROFILE_ID");
            if (!candidate.lensProfileId.empty() && !validProfileId(candidate.lensProfileId)) {
                return fail("Invalid lens_profile_id characters");
            }
            break;
        }
        case Tag::DefringePurpleAmount: {
            if (!readF32Val(candidate.defringe.purpleAmount, 0.0f, 20.0f)) return fail("Invalid TAG_DEFRINGE_PURPLE_AMT");
            break;
        }
        case Tag::DefringePurpleHue: {
            if (!readF32Val(candidate.defringe.purpleHue, 0.0f, 100.0f)) return fail("Invalid TAG_DEFRINGE_PURPLE_HUE");
            break;
        }
        case Tag::DefringeGreenAmount: {
            if (!readF32Val(candidate.defringe.greenAmount, 0.0f, 20.0f)) return fail("Invalid TAG_DEFRINGE_GREEN_AMT");
            break;
        }
        case Tag::DefringeGreenHue: {
            if (!readF32Val(candidate.defringe.greenHue, 0.0f, 100.0f)) return fail("Invalid TAG_DEFRINGE_GREEN_HUE");
            break;
        }
        case Tag::HdrProcessingVersion: {
            uint32_t v = 0;
            if (!readU32Val(v) || v < kHdrProcessingVersion || v > kHdrProcessingFreeCurveXVersion) {
                return fail("Invalid TAG_HDR_PROCESSING_VERSION");
            }
            if (sawSchemaVersion && hdrProcessingVersionForSchema(candidate.schemaVersion) != v) {
                return fail("HDR schema_version conflicts with hdr.processing_version");
            }
            candidate.hdr.processingVersion = v;
            if (!sawSchemaVersion) {
                candidate.schemaVersion = schemaVersionForHdrProcessing(v);
            }
            sawHdrProcessingVersion = true;
            break;
        }
        case Tag::HdrInputType: {
            uint32_t v = 0;
            if (!readU32Val(v) || v > 2u) return fail("Invalid TAG_HDR_INPUT_TYPE");
            candidate.hdr.inputType = (v == 0u) ? "hdr_raster" : (v == 1u ? "raw" : "proraw");
            sawHdrInputType = true;
            break;
        }
        case Tag::HdrRelativeTemp: {
            if (!readF32Val(candidate.hdr.relativeTemperature, 2000.0f, 50000.0f)) {
                return fail("Invalid TAG_HDR_RELATIVE_TEMP");
            }
            break;
        }
        case Tag::HdrRelativeTint: {
            if (!readF32Val(candidate.hdr.relativeTint, -150.0f, 150.0f)) {
                return fail("Invalid TAG_HDR_RELATIVE_TINT");
            }
            break;
        }
        case Tag::HdrPeakLimitEv: {
            if (!readF32Val(candidate.hdr.peakLimitEV, 0.0f, 6.0f)) return fail("Invalid TAG_HDR_PEAK_LIMIT_EV");
            break;
        }
        case Tag::HdrSdrExposureEv: {
            if (!readF32Val(candidate.hdr.sdrExposureEV, -4.0f, 4.0f)) return fail("Invalid TAG_HDR_SDR_EXPOSURE_EV");
            break;
        }
        case Tag::HdrSdrContrast: {
            if (!readF32Val(candidate.hdr.sdrContrast, -1.0f, 1.0f)) return fail("Invalid TAG_HDR_SDR_CONTRAST");
            break;
        }
        case Tag::HdrSdrSaturation: {
            if (!readF32Val(candidate.hdr.sdrSaturation, -1.0f, 1.0f)) return fail("Invalid TAG_HDR_SDR_SATURATION");
            break;
        }
        case Tag::HdrSharpening: {
            if (!readF32Val(candidate.hdr.sharpening, 0.0f, 2.0f)) return fail("Invalid TAG_HDR_SHARPENING");
            break;
        }
        case Tag::HdrClarity: {
            if (!readF32Val(candidate.hdr.clarity, -1.0f, 1.0f)) return fail("Invalid TAG_HDR_CLARITY");
            break;
        }
        case Tag::HdrDehaze: {
            if (!readF32Val(candidate.hdr.dehaze, -1.0f, 1.0f)) return fail("Invalid TAG_HDR_DEHAZE");
            break;
        }
        case Tag::HdrDenoise: {
            if (!readF32Val(candidate.hdr.denoise, 0.0f, 1.0f)) return fail("Invalid TAG_HDR_DENOISE");
            break;
        }
        case Tag::HdrLookSha256: {
            if (!readUtf8Val(candidate.hdr.lookSha256, true)) return fail("Invalid TAG_HDR_LOOK_SHA256");
            if (!candidate.hdr.lookSha256.empty() && !isLowerHex64(candidate.hdr.lookSha256)) {
                return fail("TAG_HDR_LOOK_SHA256 must be 64 lowercase hex characters");
            }
            break;
        }
        case Tag::HdrOutputEnabled: {
            if (!readBoolVal(candidate.hdr.hdrOutput)) return fail("Invalid TAG_HDR_OUTPUT_ENABLED");
            break;
        }
        case Tag::HdrBaseColor: {
            uint32_t v = 0;
            if (!readU32Val(v) || (v != 1u && v != 2u)) return fail("Invalid TAG_HDR_BASE_COLOR");
            candidate.hdr.baseColor = static_cast<HdrBaseColor>(v);
            break;
        }
        case Tag::HdrCamDevPresent: {
            bool present = false;
            if (!readBoolVal(present)) return fail("Invalid TAG_HDR_CAMDEV_PRESENT");
            if (!present) {
                if (sawCamDevField) return fail("TAG_HDR_CAMDEV_PRESENT=false conflicts with camera_development tags");
                sawCamDevFalse = true;
                candidate.hdr.hasCameraDevelopment = false;
                candidate.hdr.cameraDevelopment = {};
            } else {
                candidate.hdr.hasCameraDevelopment = true;
            }
            break;
        }
        case Tag::HdrCamDevWbMode: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1u) return fail("Invalid TAG_HDR_CAMDEV_WB_MODE");
            candidate.hdr.hasCameraDevelopment = true;
            candidate.hdr.cameraDevelopment.whiteBalance = static_cast<CameraDevelopmentWbMode>(v);
            break;
        }
        case Tag::HdrCamDevTemperature: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            if (!expectType(ValueType::F32, false) || valueLen != 4u) return fail("Invalid TAG_HDR_CAMDEV_TEMPERATURE");
            const float v = normalizeSignedZero(readF32LE(payload));
            if (!std::isfinite(v) || (v != 0.0f && (v < 2000.0f || v > 50000.0f))) {
                return fail("Out-of-range TAG_HDR_CAMDEV_TEMPERATURE");
            }
            candidate.hdr.hasCameraDevelopment = true;
            candidate.hdr.cameraDevelopment.temperature = v;
            break;
        }
        case Tag::HdrCamDevTint: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readF32Val(candidate.hdr.cameraDevelopment.tint, -150.0f, 150.0f)) {
                return fail("Invalid TAG_HDR_CAMDEV_TINT");
            }
            break;
        }
        case Tag::HdrCamDevExposureRef: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1u) return fail("Invalid TAG_HDR_CAMDEV_EXPOSURE_REF");
            candidate.hdr.hasCameraDevelopment = true;
            candidate.hdr.cameraDevelopment.exposureReference = static_cast<CameraDevelopmentExposureRef>(v);
            break;
        }
        case Tag::HdrCamDevFbddLevel: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            uint32_t v = 0;
            if (!readU32Val(v) || v > 2u) return fail("Invalid TAG_HDR_CAMDEV_FBDD_LEVEL");
            candidate.hdr.hasCameraDevelopment = true;
            candidate.hdr.cameraDevelopment.fbddLevel = v;
            break;
        }
        case Tag::HdrCamDevLensDistortion: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readBoolVal(candidate.hdr.cameraDevelopment.lensDistortion)) {
                return fail("Invalid TAG_HDR_CAMDEV_LENS_DISTORTION");
            }
            break;
        }
        case Tag::HdrCamDevLensTca: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readBoolVal(candidate.hdr.cameraDevelopment.lensTca)) {
                return fail("Invalid TAG_HDR_CAMDEV_LENS_TCA");
            }
            break;
        }
        case Tag::HdrCamDevLensVignetting: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readBoolVal(candidate.hdr.cameraDevelopment.lensVignetting)) {
                return fail("Invalid TAG_HDR_CAMDEV_LENS_VIGNETTING");
            }
            break;
        }
        case Tag::HdrCamDevLensAutoCrop: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readBoolVal(candidate.hdr.cameraDevelopment.lensAutoCrop)) {
                return fail("Invalid TAG_HDR_CAMDEV_LENS_AUTO_CROP");
            }
            break;
        }
        case Tag::HdrCamDevLensProfileId: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readUtf8Val(candidate.hdr.cameraDevelopment.lensProfileId, true)) {
                return fail("Invalid TAG_HDR_CAMDEV_LENS_PROFILE_ID");
            }
            if (!candidate.hdr.cameraDevelopment.lensProfileId.empty() &&
                !validProfileId(candidate.hdr.cameraDevelopment.lensProfileId)) {
                return fail("Invalid camera_development lens_profile_id");
            }
            break;
        }
        case Tag::HdrCamDevCameraProfilePath: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readUtf8Val(candidate.hdr.cameraDevelopment.cameraProfilePath, true)) {
                return fail("Invalid TAG_HDR_CAMDEV_CAMERA_PROFILE_PATH");
            }
            break;
        }
        case Tag::HdrCamDevCameraProfileSha256: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readUtf8Val(candidate.hdr.cameraDevelopment.cameraProfileSha256, true)) {
                return fail("Invalid TAG_HDR_CAMDEV_CAMERA_PROFILE_SHA256");
            }
            if (!candidate.hdr.cameraDevelopment.cameraProfileSha256.empty() &&
                !isLowerHex64(candidate.hdr.cameraDevelopment.cameraProfileSha256)) {
                return fail("TAG_HDR_CAMDEV_CAMERA_PROFILE_SHA256 must be lowercase hex SHA-256");
            }
            break;
        }
        case Tag::HdrCamDevUseAi: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            if (!readBoolVal(candidate.hdr.cameraDevelopment.useAi)) return fail("Invalid TAG_HDR_CAMDEV_USE_AI");
            break;
        }
        case Tag::HdrCamDevProcessingVersion: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            if (!expectType(ValueType::U32, true)) return fail("Invalid TAG_HDR_CAMDEV_PROCESSING_VERSION");
            candidate.hdr.hasCameraDevelopment = true;
            if (isNull) {
                candidate.hdr.cameraDevelopment.hasProcessingVersion = false;
                candidate.hdr.cameraDevelopment.processingVersion = ProcessingVersion::Legacy;
            } else {
                uint32_t v = 0;
                if (!readU32Val(v)) return fail("Invalid TAG_HDR_CAMDEV_PROCESSING_VERSION");
                if (!validProcessingVersion(static_cast<int64_t>(v))) return fail("Out-of-range camera_development processing_version");
                const auto pv = static_cast<ProcessingVersion>(v);
                candidate.hdr.cameraDevelopment.hasProcessingVersion = true;
                candidate.hdr.cameraDevelopment.processingVersion = pv;
            }
            break;
        }
        case Tag::HdrCamDevRawDetail: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            uint32_t v = 0;
            if (!readU32Val(v) || v > 1u) return fail("Invalid TAG_HDR_CAMDEV_RAW_DETAIL");
            const bool enabled = (v == 1u);
            if (sawHdrCsFlags && candidate.hdr.cameraDevelopment.captureSharpening.enabled != enabled)
                return fail("TAG_HDR_CAMDEV_RAW_DETAIL conflicts with capture_sharpening flags");
            candidate.hdr.hasCameraDevelopment = true;
            candidate.hdr.cameraDevelopment.rawDetail = enabled;
            candidate.hdr.cameraDevelopment.captureSharpening.enabled = enabled;
            sawHdrRawDetail = true;
            break;
        }
        case Tag::HdrCamDevCaptureSharpeningFlags: case Tag::HdrCamDevCaptureSharpeningRadius:
        case Tag::HdrCamDevCaptureSharpeningThreshold: case Tag::HdrCamDevCaptureSharpeningIterations:
        case Tag::HdrCamDevCaptureSharpeningCornerBoost: {
            if (sawCamDevFalse) return fail("camera_development tag conflicts with TAG_HDR_CAMDEV_PRESENT=false");
            sawCamDevField = true;
            candidate.hdr.hasCameraDevelopment = true;
            const char* csErr = nullptr;
            if (!decodeCaptureSharpeningTlvTag(tag, valueType, isNull, payload, valueLen, true,
                    sawHdrRawDetail, sawHdrCsFlags, candidate.hdr.cameraDevelopment.rawDetail,
                    candidate.hdr.cameraDevelopment.captureSharpening, csErr))
                return fail(csErr);
            break;
        }
        case Tag::LocalMasks: {
            if (!expectType(ValueType::Blob, true)) return fail("Invalid TAG_LOCAL_MASKS");
            if (isNull) {
                candidate.localMasks.layers.clear();
            } else {
                LocalMaskStackOptions parsedMasks{};
                if (!decodeLocalMasksBlob(payload, valueLen, parsedMasks)) {
                    return fail("Invalid TAG_LOCAL_MASKS payload");
                }
                candidate.localMasks = std::move(parsedMasks);
            }
            break;
        }
        case Tag::SpotHeal: {
            if (!expectType(ValueType::Blob, true)) return fail("Invalid TAG_SPOT_HEAL");
            if (isNull) {
                candidate.spotHeal.items.clear();
            } else {
                SpotHealOptions parsedHeal{};
                if (!decodeSpotHealBlob(payload, valueLen, parsedHeal)) {
                    return fail("Invalid TAG_SPOT_HEAL payload");
                }
                candidate.spotHeal = std::move(parsedHeal);
            }
            break;
        }
        default:
            return fail("Unknown RFB1 tag");
        }
    }

    if (offset != byteSize) {
        return fail("Trailing bytes after RFB1 record_count");
    }

    if (!isHdr) {
        if (candidate.rasterInput && !sawExposureMode &&
            (op == FrameOp::FullSnapshot || !hasCommittedState)) {
            candidate.exposureMode = RawExposureMode::Sensor;
        }
        if (sawSchemaVersion && candidate.schemaVersion < kRasterMaskSchemaVersion && hasRasterMask(candidate.localMasks))
            return fail("Raster local masks require schema_version 28");
        if (candidate.whiteBalanceMode == RenderWhiteBalanceMode::Camera) {
            candidate.temperatureKelvin = 6500.0f;
            candidate.tint = 0.0f;
        }
        ValidatedSdrEditState validated{};
        if (!candidate.validateSdr(validated)) {
            return fail("SDR validation failed for RFB1 frame");
        }
        candidate.geometry = validated.geometry;
        candidate.wavelet = validated.wavelet;
    } else {
        if (candidate.hdr.hasCameraDevelopment && !sawHdrInputType &&
            candidate.hdr.inputType == "hdr_raster") {
            candidate.hdr.inputType = "raw";
        }
        std::string hdrError;
        if (!candidate.validateHdr(&hdrError)) {
            if (error) *error = std::move(hdrError);
            return false;
        }
        candidate.geometry.crop_width = std::min(candidate.geometry.crop_width, 1.0f - candidate.geometry.crop_x);
        candidate.geometry.crop_height = std::min(candidate.geometry.crop_height, 1.0f - candidate.geometry.crop_y);
    }

    outState = std::move(candidate);
    outOp = op;
    if (error) error->clear();
    return true;
}

}
