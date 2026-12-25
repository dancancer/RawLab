#include "../Rfb1Encoder.h"

#include <cstring>
#include <vector>

namespace rawlab {
namespace {

inline constexpr uint32_t kLocalMasksBlobVersion = 1u;
inline constexpr uint32_t kSpotHealBlobVersion = 1u;

inline float normZeroF(float v) noexcept { return v == 0.0f ? 0.0f : v; }
inline double normZeroD(double v) noexcept { return v == 0.0 ? 0.0 : v; }

inline void writeU32LE(std::vector<uint8_t>& dst, uint32_t v) {
    dst.push_back(static_cast<uint8_t>(v & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    dst.push_back(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

inline void writeF32LE(std::vector<uint8_t>& dst, float v) {
    const float clean = normZeroF(v);
    uint32_t raw = 0u;
    std::memcpy(&raw, &clean, sizeof(raw));
    writeU32LE(dst, raw);
}

inline void writeF64LE(std::vector<uint8_t>& dst, double v) {
    const double clean = normZeroD(v);
    uint64_t raw = 0u;
    std::memcpy(&raw, &clean, sizeof(raw));
    for (int i = 0; i < 8; ++i) {
        dst.push_back(static_cast<uint8_t>((raw >> (i * 8)) & 0xFFu));
    }
}

inline void writeLabel(std::vector<uint8_t>& dst, const std::string& label) {
    writeU32LE(dst, static_cast<uint32_t>(label.size()));
    dst.insert(dst.end(), label.begin(), label.end());
}

void writeMaskComponent(std::vector<uint8_t>& buf, const MaskComponentState& comp) {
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
        case MaskComponentKind::Raster: {
            const QJsonObject raster = comp.raster ? comp.raster->json : QJsonObject{};
            writeU32LE(buf, comp.raster ? comp.raster->width : 0u);
            writeU32LE(buf, comp.raster ? comp.raster->height : 0u);
            writeF32LE(buf, static_cast<float>(raster.value(QStringLiteral("feather")).toDouble()));
            const std::array<float, 4> rect = comp.raster ? comp.raster->rect : std::array<float, 4>{};
            for (const float edge : rect) writeF32LE(buf, edge);
            writeLabel(buf, raster.value(QStringLiteral("source")).toString().toStdString());
            writeLabel(buf, raster.value(QStringLiteral("data")).toString().toStdString());
            break;
        }
    }
}

void writeLocalAdjustments(std::vector<uint8_t>& buf, const LocalAdjustmentsState& adj) {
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
    const ToneCurveShape tc = adj.toneCurve.normalized();
    writeU32LE(buf, static_cast<uint32_t>(tc.mode));
    const uint32_t cnt = (tc.mode == ToneCurveMode::Custom)
        ? static_cast<uint32_t>(std::min<size_t>(tc.points.size(), ToneCurveShape::kMaxCustomPoints))
        : 0u;
    writeU32LE(buf, cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        writeF64LE(buf, tc.points[i].x);
        writeF64LE(buf, tc.points[i].y);
    }
}

}  // namespace

void Rfb1FrameBuilder::addLocalMasks(const LocalMaskStackState& localMasks) {
    const LocalMaskStackState clean = localMasks.normalized();
    std::vector<uint8_t> buf;
    writeU32LE(buf, kLocalMasksBlobVersion);
    writeU32LE(buf, static_cast<uint32_t>(clean.layers.size()));
    for (const auto& layer : clean.layers) {
        writeLabel(buf, layer.id);
        writeLabel(buf, layer.name);
        const uint8_t flags = (layer.enabled ? 0x01u : 0u) | (layer.inverted ? 0x02u : 0u);
        buf.push_back(flags);
        writeF32LE(buf, layer.amount);
        writeU32LE(buf, static_cast<uint32_t>(layer.components.size()));
        for (const auto& comp : layer.components) {
            writeMaskComponent(buf, comp);
        }
        writeLocalAdjustments(buf, layer.adjustments);
    }
    addBlob(Rfb1Tag::LocalMasks, buf.data(), static_cast<uint32_t>(buf.size()));
}

void Rfb1FrameBuilder::addSpotHeal(const SpotHealStackState& spotHeal) {
    const SpotHealStackState clean = spotHeal.normalized();
    std::vector<uint8_t> buf;
    writeU32LE(buf, kSpotHealBlobVersion);
    writeU32LE(buf, static_cast<uint32_t>(clean.items.size()));
    for (const auto& item : clean.items) {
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
    addBlob(Rfb1Tag::SpotHeal, buf.data(), static_cast<uint32_t>(buf.size()));
}

void appendFullLocalTools(Rfb1FrameBuilder& fb, const SdrDevelopParams& p) {
    if (!p.localMasks.isDefault()) {
        fb.addLocalMasks(p.localMasks);
    }
    if (!p.spotHeal.isDefault()) {
        fb.addSpotHeal(p.spotHeal);
    }
}

void appendLocalToolsPatch(Rfb1FrameBuilder& fb, const SdrDevelopParams& a, const SdrDevelopParams& b) {
    if (a.localMasks != b.localMasks) {
        if (b.localMasks.isDefault()) {
            fb.addNull(Rfb1Tag::LocalMasks, Rfb1ValueType::Blob);
        } else {
            fb.addLocalMasks(b.localMasks);
        }
    }
    if (a.spotHeal != b.spotHeal) {
        if (b.spotHeal.isDefault()) {
            fb.addNull(Rfb1Tag::SpotHeal, Rfb1ValueType::Blob);
        } else {
            fb.addSpotHeal(b.spotHeal);
        }
    }
}

}  // namespace rawlab
