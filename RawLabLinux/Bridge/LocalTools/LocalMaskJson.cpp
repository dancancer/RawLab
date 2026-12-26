#include "LocalMaskTypes.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <optional>

namespace rawlab {
namespace {

inline float normZeroF(float v) noexcept { return v == 0.0f ? 0.0f : v; }

inline float clampF(double v, float lo, float hi, float fallback) noexcept {
    if (!std::isfinite(v)) return fallback;
    return normZeroF(static_cast<float>(std::clamp(v, static_cast<double>(lo), static_cast<double>(hi))));
}

inline QJsonObject pointToJson(const MaskPoint& p) {
    return QJsonObject{
        {QStringLiteral("x"), static_cast<double>(normZeroF(p.x))},
        {QStringLiteral("y"), static_cast<double>(normZeroF(p.y))}
    };
}

inline QVariantMap pointToMap(const MaskPoint& p) {
    return QVariantMap{
        {QStringLiteral("x"), static_cast<double>(normZeroF(p.x))},
        {QStringLiteral("y"), static_cast<double>(normZeroF(p.y))}
    };
}

inline MaskPoint pointFromJson(const QJsonObject& obj, float lo, float hi, float defX, float defY) {
    return MaskPoint{
        clampF(obj.value(QStringLiteral("x")).toDouble(defX), lo, hi, defX),
        clampF(obj.value(QStringLiteral("y")).toDouble(defY), lo, hi, defY)
    };
}

inline QString kindToWire(MaskComponentKind k) {
    switch (k) {
        case MaskComponentKind::LinearGradient: return QStringLiteral("linear_gradient");
        case MaskComponentKind::RadialGradient: return QStringLiteral("radial_gradient");
        case MaskComponentKind::Brush: return QStringLiteral("brush");
        case MaskComponentKind::LuminanceRange: return QStringLiteral("luminance_range");
        case MaskComponentKind::ColorRange: return QStringLiteral("color_range");
        case MaskComponentKind::LowSatProtect: return QStringLiteral("low_sat_protect");
        case MaskComponentKind::Raster: return QStringLiteral("raster");
    }
    return QStringLiteral("radial_gradient");
}

inline bool kindFromWire(const QString& s, MaskComponentKind& out) {
    if (s == QStringLiteral("linear_gradient")) { out = MaskComponentKind::LinearGradient; return true; }
    if (s == QStringLiteral("radial_gradient")) { out = MaskComponentKind::RadialGradient; return true; }
    if (s == QStringLiteral("brush")) { out = MaskComponentKind::Brush; return true; }
    if (s == QStringLiteral("luminance_range")) { out = MaskComponentKind::LuminanceRange; return true; }
    if (s == QStringLiteral("color_range")) { out = MaskComponentKind::ColorRange; return true; }
    if (s == QStringLiteral("low_sat_protect")) { out = MaskComponentKind::LowSatProtect; return true; }
    if (s == QStringLiteral("raster")) { out = MaskComponentKind::Raster; return true; }
    return false;
}

bool isBase64Text(QStringView data) noexcept {
    if (data.size() < 4 || data.size() > static_cast<qsizetype>(kLocalMaskMaxRasterDataChars) || data.size() % 4 != 0) {
        return false;
    }
    if (data.endsWith(u'=')) data.chop(1);
    if (data.endsWith(u'=')) data.chop(1);
    return std::all_of(data.cbegin(), data.cend(), [](QChar ch) {
        const char16_t c = ch.unicode();
        return (c >= u'A' && c <= u'Z') || (c >= u'a' && c <= u'z') || (c >= u'0' && c <= u'9') || c == u'+' || c == u'/';
    });
}

uint32_t rasterSideFromJson(const QJsonValue& value) noexcept {
    const double side = value.toDouble(0.0);
    return side >= 1.0 && side <= kLocalMaskMaxRasterSide && side == std::floor(side) ? static_cast<uint32_t>(side) : 0u;
}

// 没有这个字段时是整张照片；不合规时返回空。lutools 用单精度计算，所以宽高也按单精度检查。
std::optional<std::array<float, 4>> rasterRectFromJson(const QJsonValue& value) {
    std::array<float, 4> rect{0.0f, 0.0f, 1.0f, 1.0f};
    if (value.isUndefined()) return rect;
    const QJsonArray edges = value.toArray();
    if (edges.size() != 4) return std::nullopt;
    for (qsizetype i = 0; i < 4; ++i) {
        const double edge = edges.at(i).toDouble(-1.0);
        if (!(edge >= 0.0 && edge <= 1.0)) return std::nullopt;
        rect[static_cast<size_t>(i)] = static_cast<float>(edge);
    }
    if (rect[2] - rect[0] < kLocalMaskMinRasterRectSide || rect[3] - rect[1] < kLocalMaskMinRasterRectSide) return std::nullopt;
    return rect;
}

inline QString opToWire(MaskBooleanOp op) {
    switch (op) {
        case MaskBooleanOp::Add: return QStringLiteral("add");
        case MaskBooleanOp::Subtract: return QStringLiteral("subtract");
        case MaskBooleanOp::Intersect: return QStringLiteral("intersect");
    }
    return QStringLiteral("add");
}

inline MaskBooleanOp opFromWire(const QString& s) {
    if (s == QStringLiteral("subtract")) return MaskBooleanOp::Subtract;
    if (s == QStringLiteral("intersect")) return MaskBooleanOp::Intersect;
    return MaskBooleanOp::Add;
}

}  // namespace

QJsonObject LinearGradientMaskParams::toJson() const {
    const auto n = normalized();
    return QJsonObject{
        {QStringLiteral("start"), pointToJson(n.start)},
        {QStringLiteral("end"), pointToJson(n.end)},
        {QStringLiteral("feather"), static_cast<double>(n.feather)}
    };
}

QVariantMap LinearGradientMaskParams::toVariantMap() const {
    const auto n = normalized();
    return QVariantMap{
        {QStringLiteral("start"), pointToMap(n.start)},
        {QStringLiteral("end"), pointToMap(n.end)},
        {QStringLiteral("feather"), static_cast<double>(n.feather)}
    };
}

LinearGradientMaskParams LinearGradientMaskParams::fromJson(const QJsonObject& obj) {
    LinearGradientMaskParams p{};
    if (obj.value(QStringLiteral("start")).isObject()) {
        p.start = pointFromJson(obj.value(QStringLiteral("start")).toObject(), kLocalMaskMinCoord, kLocalMaskMaxCoord, 0.5f, 0.2f);
    }
    if (obj.value(QStringLiteral("end")).isObject()) {
        p.end = pointFromJson(obj.value(QStringLiteral("end")).toObject(), kLocalMaskMinCoord, kLocalMaskMaxCoord, 0.5f, 0.8f);
    }
    p.feather = clampF(obj.value(QStringLiteral("feather")).toDouble(100.0), 0.0f, 100.0f, 100.0f);
    return p.normalized();
}

QJsonObject RadialGradientMaskParams::toJson() const {
    const auto n = normalized();
    return QJsonObject{
        {QStringLiteral("center"), pointToJson(n.center)},
        {QStringLiteral("radius_x"), std::max(0.0001, static_cast<double>(n.radiusX))},
        {QStringLiteral("radius_y"), std::max(0.0001, static_cast<double>(n.radiusY))},
        {QStringLiteral("rotation_deg"), static_cast<double>(n.rotationDeg)},
        {QStringLiteral("feather"), static_cast<double>(n.feather)},
        {QStringLiteral("midpoint"), static_cast<double>(n.midpoint)}
    };
}

QVariantMap RadialGradientMaskParams::toVariantMap() const {
    const auto n = normalized();
    return QVariantMap{
        {QStringLiteral("center"), pointToMap(n.center)},
        {QStringLiteral("radiusX"), static_cast<double>(n.radiusX)},
        {QStringLiteral("radiusY"), static_cast<double>(n.radiusY)},
        {QStringLiteral("rotationDeg"), static_cast<double>(n.rotationDeg)},
        {QStringLiteral("feather"), static_cast<double>(n.feather)},
        {QStringLiteral("midpoint"), static_cast<double>(n.midpoint)}
    };
}

RadialGradientMaskParams RadialGradientMaskParams::fromJson(const QJsonObject& obj) {
    RadialGradientMaskParams p{};
    if (obj.value(QStringLiteral("center")).isObject()) {
        p.center = pointFromJson(obj.value(QStringLiteral("center")).toObject(), kLocalMaskMinCoord, kLocalMaskMaxCoord, 0.5f, 0.5f);
    }
    p.radiusX = clampF(obj.value(QStringLiteral("radius_x")).toDouble(obj.value(QStringLiteral("radiusX")).toDouble(0.25)),
                       kLocalMaskMinRadialRadius, kLocalMaskMaxRadialRadius, 0.25f);
    p.radiusY = clampF(obj.value(QStringLiteral("radius_y")).toDouble(obj.value(QStringLiteral("radiusY")).toDouble(0.25)),
                       kLocalMaskMinRadialRadius, kLocalMaskMaxRadialRadius, 0.25f);
    p.rotationDeg = clampF(obj.value(QStringLiteral("rotation_deg")).toDouble(obj.value(QStringLiteral("rotationDeg")).toDouble(0.0)),
                           -180.0f, 180.0f, 0.0f);
    p.feather = clampF(obj.value(QStringLiteral("feather")).toDouble(50.0), 0.0f, 100.0f, 50.0f);
    p.midpoint = clampF(obj.value(QStringLiteral("midpoint")).toDouble(50.0), 0.0f, 100.0f, 50.0f);
    return p.normalized();
}

QJsonObject BrushStrokeParams::toJson() const {
    const auto n = normalized();
    QJsonArray pts;
    for (const auto& pt : n.points) pts.append(pointToJson(pt));
    return QJsonObject{
        {QStringLiteral("radius"), static_cast<double>(n.radius)},
        {QStringLiteral("feather"), static_cast<double>(n.feather)},
        {QStringLiteral("flow"), static_cast<double>(n.flow)},
        {QStringLiteral("density"), static_cast<double>(n.density)},
        {QStringLiteral("auto_mask"), n.autoMask},
        {QStringLiteral("erase"), n.erase},
        {QStringLiteral("points"), pts}
    };
}

QVariantMap BrushStrokeParams::toVariantMap() const {
    const auto n = normalized();
    QVariantList pts;
    pts.reserve(static_cast<qsizetype>(n.points.size()));
    for (const auto& pt : n.points) pts.append(pointToMap(pt));
    return QVariantMap{
        {QStringLiteral("radius"), static_cast<double>(n.radius)},
        {QStringLiteral("feather"), static_cast<double>(n.feather)},
        {QStringLiteral("flow"), static_cast<double>(n.flow)},
        {QStringLiteral("density"), static_cast<double>(n.density)},
        {QStringLiteral("autoMask"), n.autoMask},
        {QStringLiteral("erase"), n.erase},
        {QStringLiteral("points"), pts}
    };
}

BrushStrokeParams BrushStrokeParams::fromJson(const QJsonObject& obj) {
    BrushStrokeParams s{};
    s.radius = clampF(obj.value(QStringLiteral("radius")).toDouble(0.03), kLocalMaskMinBrushRadius, kLocalMaskMaxBrushRadius, 0.03f);
    s.feather = clampF(obj.value(QStringLiteral("feather")).toDouble(50.0), 0.0f, 100.0f, 50.0f);
    s.flow = clampF(obj.value(QStringLiteral("flow")).toDouble(100.0), 0.0f, 100.0f, 100.0f);
    s.density = clampF(obj.value(QStringLiteral("density")).toDouble(100.0), 0.0f, 100.0f, 100.0f);
    s.autoMask = obj.contains(QStringLiteral("auto_mask"))
        ? obj.value(QStringLiteral("auto_mask")).toBool(false)
        : obj.value(QStringLiteral("autoMask")).toBool(false);
    s.erase = obj.value(QStringLiteral("erase")).toBool(false);
    const QJsonArray pts = obj.value(QStringLiteral("points")).toArray();
    for (const QJsonValue& v : pts) {
        if (!v.isObject()) continue;
        s.points.push_back(pointFromJson(v.toObject(), kLocalMaskBrushMinCoord, kLocalMaskBrushMaxCoord, 0.5f, 0.5f));
        if (s.points.size() >= kLocalMaskMaxPointsPerStroke) break;
    }
    return s.normalized();
}

QJsonObject BrushMaskParams::toJson() const {
    const auto n = normalized();
    QJsonArray arr;
    for (const auto& s : n.strokes) {
        if (!s.points.empty()) arr.append(s.toJson());
    }
    return QJsonObject{{QStringLiteral("strokes"), arr}};
}

QVariantMap BrushMaskParams::toVariantMap() const {
    const auto n = normalized();
    QVariantList arr;
    arr.reserve(static_cast<qsizetype>(n.strokes.size()));
    for (const auto& s : n.strokes) arr.append(s.toVariantMap());
    return QVariantMap{
        {QStringLiteral("strokes"), arr},
        {QStringLiteral("strokeCount"), static_cast<int>(n.strokes.size())}
    };
}

BrushMaskParams BrushMaskParams::fromJson(const QJsonObject& obj) {
    BrushMaskParams b{};
    const QJsonArray arr = obj.value(QStringLiteral("strokes")).toArray();
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        BrushStrokeParams s = BrushStrokeParams::fromJson(v.toObject());
        if (!s.points.empty()) b.strokes.push_back(std::move(s));
        if (b.strokes.size() >= kLocalMaskMaxStrokesPerBrush) break;
    }
    return b.normalized();
}

QJsonObject LuminanceRangeMaskParams::toJson() const {
    const auto n = normalized();
    return QJsonObject{
        {QStringLiteral("low"), static_cast<double>(n.low)},
        {QStringLiteral("high"), static_cast<double>(n.high)},
        {QStringLiteral("low_feather"), static_cast<double>(n.lowFeather)},
        {QStringLiteral("high_feather"), static_cast<double>(n.highFeather)}
    };
}

QVariantMap LuminanceRangeMaskParams::toVariantMap() const {
    const auto n = normalized();
    return QVariantMap{
        {QStringLiteral("low"), static_cast<double>(n.low)},
        {QStringLiteral("high"), static_cast<double>(n.high)},
        {QStringLiteral("lowFeather"), static_cast<double>(n.lowFeather)},
        {QStringLiteral("highFeather"), static_cast<double>(n.highFeather)}
    };
}

LuminanceRangeMaskParams LuminanceRangeMaskParams::fromJson(const QJsonObject& obj) {
    LuminanceRangeMaskParams p{};
    p.low = clampF(obj.value(QStringLiteral("low")).toDouble(0.25), 0.0f, 1.0f, 0.25f);
    p.high = clampF(obj.value(QStringLiteral("high")).toDouble(0.75), 0.0f, 1.0f, 0.75f);
    p.lowFeather = clampF(obj.value(QStringLiteral("low_feather")).toDouble(obj.value(QStringLiteral("lowFeather")).toDouble(0.1)), 0.0f, 1.0f, 0.1f);
    p.highFeather = clampF(obj.value(QStringLiteral("high_feather")).toDouble(obj.value(QStringLiteral("highFeather")).toDouble(0.1)), 0.0f, 1.0f, 0.1f);
    return p.normalized();
}

QJsonObject ColorRangeMaskParams::toJson() const {
    const auto n = normalized();
    return QJsonObject{
        {QStringLiteral("src_hue"), static_cast<double>(n.srcHue)},
        {QStringLiteral("src_saturation"), static_cast<double>(n.srcSaturation)},
        {QStringLiteral("src_luminance"), static_cast<double>(n.srcLuminance)},
        {QStringLiteral("range"), static_cast<double>(n.range)},
        {QStringLiteral("hue_range"), static_cast<double>(n.hueRange)},
        {QStringLiteral("sat_range"), static_cast<double>(n.satRange)},
        {QStringLiteral("lum_range"), static_cast<double>(n.lumRange)}
    };
}

QVariantMap ColorRangeMaskParams::toVariantMap() const {
    const auto n = normalized();
    return QVariantMap{
        {QStringLiteral("srcHue"), static_cast<double>(n.srcHue)},
        {QStringLiteral("srcSaturation"), static_cast<double>(n.srcSaturation)},
        {QStringLiteral("srcLuminance"), static_cast<double>(n.srcLuminance)},
        {QStringLiteral("range"), static_cast<double>(n.range)},
        {QStringLiteral("hueRange"), static_cast<double>(n.hueRange)},
        {QStringLiteral("satRange"), static_cast<double>(n.satRange)},
        {QStringLiteral("lumRange"), static_cast<double>(n.lumRange)}
    };
}

ColorRangeMaskParams ColorRangeMaskParams::fromJson(const QJsonObject& obj) {
    ColorRangeMaskParams p{};
    p.srcHue = static_cast<float>(obj.value(QStringLiteral("src_hue")).toDouble(obj.value(QStringLiteral("srcHue")).toDouble(0.0)));
    p.srcSaturation = clampF(obj.value(QStringLiteral("src_saturation")).toDouble(obj.value(QStringLiteral("srcSaturation")).toDouble(0.5)), 0.0f, 1.0f, 0.5f);
    p.srcLuminance = clampF(obj.value(QStringLiteral("src_luminance")).toDouble(obj.value(QStringLiteral("srcLuminance")).toDouble(0.5)), 0.0f, 1.0f, 0.5f);
    p.range = clampF(obj.value(QStringLiteral("range")).toDouble(50.0), 0.0f, 100.0f, 50.0f);
    p.hueRange = clampF(obj.value(QStringLiteral("hue_range")).toDouble(obj.value(QStringLiteral("hueRange")).toDouble(50.0)), 0.0f, 100.0f, 50.0f);
    p.satRange = clampF(obj.value(QStringLiteral("sat_range")).toDouble(obj.value(QStringLiteral("satRange")).toDouble(50.0)), 0.0f, 100.0f, 50.0f);
    p.lumRange = clampF(obj.value(QStringLiteral("lum_range")).toDouble(obj.value(QStringLiteral("lumRange")).toDouble(50.0)), 0.0f, 100.0f, 50.0f);
    return p.normalized();
}

QJsonObject LowSatProtectMaskParams::toJson() const {
    const auto n = normalized();
    return QJsonObject{
        {QStringLiteral("threshold"), static_cast<double>(n.threshold)},
        {QStringLiteral("feather"), static_cast<double>(n.feather)},
        {QStringLiteral("strength"), static_cast<double>(n.strength)}
    };
}

QVariantMap LowSatProtectMaskParams::toVariantMap() const {
    const auto n = normalized();
    return QVariantMap{
        {QStringLiteral("threshold"), static_cast<double>(n.threshold)},
        {QStringLiteral("feather"), static_cast<double>(n.feather)},
        {QStringLiteral("strength"), static_cast<double>(n.strength)}
    };
}

LowSatProtectMaskParams LowSatProtectMaskParams::fromJson(const QJsonObject& obj) {
    LowSatProtectMaskParams p{};
    p.threshold = clampF(obj.value(QStringLiteral("threshold")).toDouble(0.35), 0.0f, 1.0f, 0.35f);
    p.feather = clampF(obj.value(QStringLiteral("feather")).toDouble(0.25), 0.0f, 1.0f, 0.25f);
    p.strength = clampF(obj.value(QStringLiteral("strength")).toDouble(100.0), 0.0f, 100.0f, 100.0f);
    return p.normalized();
}

std::shared_ptr<const RasterMaskParams> RasterMaskParams::fromJson(const QJsonObject& obj) {
    static const QStringList kKeys = {
        QStringLiteral("width"), QStringLiteral("height"), QStringLiteral("encoding"),
        QStringLiteral("data"), QStringLiteral("source"), QStringLiteral("feather"),
        QStringLiteral("rect")
    };
    auto out = std::make_shared<RasterMaskParams>();
    out->json = obj;
    const uint32_t width = rasterSideFromJson(obj.value(QStringLiteral("width")));
    const uint32_t height = rasterSideFromJson(obj.value(QStringLiteral("height")));
    const QString data = obj.value(QStringLiteral("data")).toString();
    const QJsonValue sourceValue = obj.value(QStringLiteral("source"));
    const QString source = sourceValue.toString();
    const QJsonValue feather = obj.value(QStringLiteral("feather"));
    const auto rect = rasterRectFromJson(obj.value(QStringLiteral("rect")));
    const QStringList keys = obj.keys();
    const bool valid = width != 0u && height != 0u && rect &&
        obj.value(QStringLiteral("encoding")).toString() == QStringLiteral("zlib-r8") && isBase64Text(data) &&
        (sourceValue.isUndefined() || sourceValue.isString()) &&
        (feather.isUndefined() || (feather.isDouble() && feather.toDouble() >= 0.0 && feather.toDouble() <= 100.0)) &&
        source.size() <= static_cast<qsizetype>(kLocalMaskMaxRasterSourceBytes) &&
        std::all_of(source.cbegin(), source.cend(), [](QChar c) { return c >= u' ' && c <= u'~'; }) &&
        std::all_of(keys.cbegin(), keys.cend(), [](const QString& key) { return kKeys.contains(key); });
    if (valid) {
        out->width = width;
        out->height = height;
        out->dataChars = static_cast<size_t>(data.size());
        out->rect = *rect;
        // 与核心存储一致：覆盖整张图的 [0,0,1,1] 不写 rect 字段。
        if (*rect == std::array<float, 4>{0.0f, 0.0f, 1.0f, 1.0f}) {
            out->json.remove(QStringLiteral("rect"));
        }
    }
    return out;
}

std::shared_ptr<const RasterMaskParams> RasterMaskParams::feathered(double value) const {
    auto out = std::make_shared<RasterMaskParams>(*this);
    const double clean = std::isfinite(value) ? std::clamp(value, 0.0, 100.0) : 0.0;
    if (clean > 0.0) out->json.insert(QStringLiteral("feather"), clean);
    else out->json.remove(QStringLiteral("feather"));
    return out;
}

QJsonObject MaskComponentState::toJson() const {
    const auto n = normalized();
    QJsonObject obj;
    if (!n.id.empty()) obj.insert(QStringLiteral("id"), QString::fromStdString(n.id));
    obj.insert(QStringLiteral("kind"), kindToWire(n.kind));
    obj.insert(QStringLiteral("op"), opToWire(n.op));
    obj.insert(QStringLiteral("enabled"), n.enabled);
    obj.insert(QStringLiteral("inverted"), n.inverted);
    obj.insert(QStringLiteral("opacity"), static_cast<double>(n.opacity));
    switch (n.kind) {
        case MaskComponentKind::LinearGradient: obj.insert(QStringLiteral("linear"), n.linear.toJson()); break;
        case MaskComponentKind::RadialGradient: obj.insert(QStringLiteral("radial"), n.radial.toJson()); break;
        case MaskComponentKind::Brush: obj.insert(QStringLiteral("brush"), n.brush.toJson()); break;
        case MaskComponentKind::LuminanceRange: obj.insert(QStringLiteral("luminance_range"), n.luminanceRange.toJson()); break;
        case MaskComponentKind::ColorRange: obj.insert(QStringLiteral("color_range"), n.colorRange.toJson()); break;
        case MaskComponentKind::LowSatProtect: obj.insert(QStringLiteral("low_sat_protect"), n.lowSatProtect.toJson()); break;
        case MaskComponentKind::Raster: obj.insert(QStringLiteral("raster"), n.raster ? n.raster->json : QJsonObject{}); break;
    }
    return obj;
}

QVariantMap MaskComponentState::toVariantMap() const {
    const auto n = normalized();
    QVariantMap m;
    m.insert(QStringLiteral("id"), QString::fromStdString(n.id));
    m.insert(QStringLiteral("kind"), static_cast<int>(n.kind));
    m.insert(QStringLiteral("kindWire"), kindToWire(n.kind));
    m.insert(QStringLiteral("op"), static_cast<int>(n.op));
    m.insert(QStringLiteral("enabled"), n.enabled);
    m.insert(QStringLiteral("inverted"), n.inverted);
    m.insert(QStringLiteral("opacity"), static_cast<double>(n.opacity));
    switch (n.kind) {
        case MaskComponentKind::LinearGradient: m.insert(QStringLiteral("linear"), n.linear.toVariantMap()); break;
        case MaskComponentKind::RadialGradient: m.insert(QStringLiteral("radial"), n.radial.toVariantMap()); break;
        case MaskComponentKind::Brush: m.insert(QStringLiteral("brush"), n.brush.toVariantMap()); break;
        case MaskComponentKind::LuminanceRange: m.insert(QStringLiteral("luminanceRange"), n.luminanceRange.toVariantMap()); break;
        case MaskComponentKind::ColorRange: m.insert(QStringLiteral("colorRange"), n.colorRange.toVariantMap()); break;
        case MaskComponentKind::LowSatProtect: m.insert(QStringLiteral("lowSatProtect"), n.lowSatProtect.toVariantMap()); break;
        case MaskComponentKind::Raster:  // 整段蒙版数据不送进 QML
            m.insert(QStringLiteral("rasterFeather"), n.raster ? n.raster->feather() : 0.0);
            break;
    }
    return m;
}

MaskComponentState MaskComponentState::fromJson(const QJsonObject& obj, bool* ok) {
    MaskComponentState c{};
    MaskComponentKind parsedKind = MaskComponentKind::RadialGradient;
    if (!kindFromWire(obj.value(QStringLiteral("kind")).toString(), parsedKind)) {
        if (ok) *ok = false;
        return c;
    }
    c.kind = parsedKind;
    c.id = sanitizeLocalEditUtf8(obj.value(QStringLiteral("id")).toString().toStdString(), kLocalMaskMaxIdBytes);
    c.op = opFromWire(obj.value(QStringLiteral("op")).toString());
    c.enabled = !obj.contains(QStringLiteral("enabled")) || obj.value(QStringLiteral("enabled")).toBool(true);
    c.inverted = obj.value(QStringLiteral("inverted")).toBool(false);
    c.opacity = clampF(obj.value(QStringLiteral("opacity")).toDouble(100.0), 0.0f, 100.0f, 100.0f);
    switch (c.kind) {
        case MaskComponentKind::LinearGradient: c.linear = LinearGradientMaskParams::fromJson(obj.value(QStringLiteral("linear")).toObject()); break;
        case MaskComponentKind::RadialGradient: c.radial = RadialGradientMaskParams::fromJson(obj.value(QStringLiteral("radial")).toObject()); break;
        case MaskComponentKind::Brush: c.brush = BrushMaskParams::fromJson(obj.value(QStringLiteral("brush")).toObject()); break;
        case MaskComponentKind::LuminanceRange:
            c.luminanceRange = LuminanceRangeMaskParams::fromJson(
                obj.value(QStringLiteral("luminance_range")).isObject() ? obj.value(QStringLiteral("luminance_range")).toObject() : obj.value(QStringLiteral("luminanceRange")).toObject());
            break;
        case MaskComponentKind::ColorRange:
            c.colorRange = ColorRangeMaskParams::fromJson(
                obj.value(QStringLiteral("color_range")).isObject() ? obj.value(QStringLiteral("color_range")).toObject() : obj.value(QStringLiteral("colorRange")).toObject());
            break;
        case MaskComponentKind::LowSatProtect:
            c.lowSatProtect = LowSatProtectMaskParams::fromJson(
                obj.value(QStringLiteral("low_sat_protect")).isObject() ? obj.value(QStringLiteral("low_sat_protect")).toObject() : obj.value(QStringLiteral("lowSatProtect")).toObject());
            break;
        case MaskComponentKind::Raster:
            c.raster = RasterMaskParams::fromJson(obj.value(QStringLiteral("raster")).toObject());
            break;
    }
    if (ok) *ok = true;
    return c.normalized();
}

QJsonObject LocalAdjustmentsState::toJson() const {
    const auto n = normalized();
    QJsonObject obj;
    if (n.exposureEv != 0.0f) obj.insert(QStringLiteral("exposure_ev"), static_cast<double>(n.exposureEv));
    if (n.contrast != 0.0f) obj.insert(QStringLiteral("contrast"), static_cast<double>(n.contrast));
    if (n.highlights != 0.0f) obj.insert(QStringLiteral("highlights"), static_cast<double>(n.highlights));
    if (n.shadows != 0.0f) obj.insert(QStringLiteral("shadows"), static_cast<double>(n.shadows));
    if (n.blackPoint != 0.0f) obj.insert(QStringLiteral("black_point"), static_cast<double>(n.blackPoint));
    if (n.whitePoint != 0.0f) obj.insert(QStringLiteral("white_point"), static_cast<double>(n.whitePoint));
    if (n.temperature != 0.0f) obj.insert(QStringLiteral("temperature"), static_cast<double>(n.temperature));
    if (n.tint != 0.0f) obj.insert(QStringLiteral("tint"), static_cast<double>(n.tint));
    if (n.toneCurve.mode == ToneCurveMode::Custom) obj.insert(QStringLiteral("tone_curve"), n.toneCurve.toJson());
    if (n.saturation != 0.0f) obj.insert(QStringLiteral("saturation"), static_cast<double>(n.saturation));
    if (n.hueShift != 0.0f) obj.insert(QStringLiteral("hue_shift"), static_cast<double>(n.hueShift));
    if (n.texture != 0.0f) obj.insert(QStringLiteral("texture"), static_cast<double>(n.texture));
    if (n.clarity != 0.0f) obj.insert(QStringLiteral("clarity"), static_cast<double>(n.clarity));
    if (n.dehaze != 0.0f) obj.insert(QStringLiteral("dehaze"), static_cast<double>(n.dehaze));
    if (n.sharpening != 0.0f) obj.insert(QStringLiteral("sharpening"), static_cast<double>(n.sharpening));
    if (n.denoise != 0.0f) obj.insert(QStringLiteral("denoise"), static_cast<double>(n.denoise));
    return obj;
}

QVariantMap LocalAdjustmentsState::toVariantMap() const {
    const auto n = normalized();
    return QVariantMap{
        {QStringLiteral("exposureEv"), static_cast<double>(n.exposureEv)},
        {QStringLiteral("contrast"), static_cast<double>(n.contrast)},
        {QStringLiteral("highlights"), static_cast<double>(n.highlights)},
        {QStringLiteral("shadows"), static_cast<double>(n.shadows)},
        {QStringLiteral("blackPoint"), static_cast<double>(n.blackPoint)},
        {QStringLiteral("whitePoint"), static_cast<double>(n.whitePoint)},
        {QStringLiteral("temperature"), static_cast<double>(n.temperature)},
        {QStringLiteral("tint"), static_cast<double>(n.tint)},
        {QStringLiteral("saturation"), static_cast<double>(n.saturation)},
        {QStringLiteral("hueShift"), static_cast<double>(n.hueShift)},
        {QStringLiteral("texture"), static_cast<double>(n.texture)},
        {QStringLiteral("clarity"), static_cast<double>(n.clarity)},
        {QStringLiteral("dehaze"), static_cast<double>(n.dehaze)},
        {QStringLiteral("sharpening"), static_cast<double>(n.sharpening)},
        {QStringLiteral("denoise"), static_cast<double>(n.denoise)},
        {QStringLiteral("toneCurveCustom"), n.toneCurve.mode == ToneCurveMode::Custom},
        {QStringLiteral("toneCurvePoints"), n.toneCurve.toVariantPoints()},
        {QStringLiteral("isDefault"), n.isDefault()}
    };
}

LocalAdjustmentsState LocalAdjustmentsState::fromJson(const QJsonObject& obj) {
    LocalAdjustmentsState a{};
    auto rd = [&](const char* snake, const char* camel) {
        const QString sk = QString::fromLatin1(snake);
        if (obj.contains(sk)) return obj.value(sk).toDouble(0.0);
        if (camel != nullptr) return obj.value(QString::fromLatin1(camel)).toDouble(0.0);
        return 0.0;
    };
    a.exposureEv = clampF(rd("exposure_ev", "exposureEv"), -4.0f, 4.0f, 0.0f);
    a.contrast = clampF(rd("contrast", nullptr), -1.0f, 1.0f, 0.0f);
    a.highlights = clampF(rd("highlights", nullptr), -1.0f, 1.0f, 0.0f);
    a.shadows = clampF(rd("shadows", nullptr), -1.0f, 1.0f, 0.0f);
    a.blackPoint = clampF(rd("black_point", "blackPoint"), -1.0f, 1.0f, 0.0f);
    a.whitePoint = clampF(rd("white_point", "whitePoint"), -1.0f, 1.0f, 0.0f);
    a.temperature = clampF(rd("temperature", nullptr), -100.0f, 100.0f, 0.0f);
    a.tint = clampF(rd("tint", nullptr), -100.0f, 100.0f, 0.0f);
    a.saturation = clampF(rd("saturation", nullptr), -1.0f, 1.0f, 0.0f);
    a.hueShift = clampF(rd("hue_shift", "hueShift"), -180.0f, 180.0f, 0.0f);
    a.texture = clampF(rd("texture", nullptr), -1.0f, 1.0f, 0.0f);
    a.clarity = clampF(rd("clarity", nullptr), -1.0f, 1.0f, 0.0f);
    a.dehaze = clampF(rd("dehaze", nullptr), -1.0f, 1.0f, 0.0f);
    a.sharpening = clampF(rd("sharpening", nullptr), -1.0f, 1.0f, 0.0f);
    a.denoise = clampF(rd("denoise", nullptr), 0.0f, 1.0f, 0.0f);
    if (obj.value(QStringLiteral("tone_curve")).isObject()) {
        a.toneCurve = ToneCurveShape::fromJson(obj.value(QStringLiteral("tone_curve")).toObject());
    } else if (obj.value(QStringLiteral("toneCurve")).isObject()) {
        a.toneCurve = ToneCurveShape::fromJson(obj.value(QStringLiteral("toneCurve")).toObject());
    }
    return a.normalized();
}

QJsonObject LocalMaskLayerState::toJson() const {
    const auto n = normalized();
    QJsonObject obj;
    if (!n.id.empty()) obj.insert(QStringLiteral("id"), QString::fromStdString(n.id));
    if (!n.name.empty()) obj.insert(QStringLiteral("name"), QString::fromStdString(n.name));
    obj.insert(QStringLiteral("enabled"), n.enabled);
    obj.insert(QStringLiteral("inverted"), n.inverted);
    obj.insert(QStringLiteral("amount"), static_cast<double>(n.amount));
    QJsonArray comps;
    for (const auto& c : n.components) comps.append(c.toJson());
    obj.insert(QStringLiteral("components"), comps);
    obj.insert(QStringLiteral("adjustments"), n.adjustments.toJson());
    return obj;
}

QVariantMap LocalMaskLayerState::toVariantMap() const {
    const auto n = normalized();
    QVariantList comps;
    comps.reserve(static_cast<qsizetype>(n.components.size()));
    for (const auto& c : n.components) comps.append(c.toVariantMap());
    return QVariantMap{
        {QStringLiteral("id"), QString::fromStdString(n.id)},
        {QStringLiteral("name"), QString::fromStdString(n.name)},
        {QStringLiteral("enabled"), n.enabled},
        {QStringLiteral("inverted"), n.inverted},
        {QStringLiteral("amount"), static_cast<double>(n.amount)},
        {QStringLiteral("components"), comps},
        {QStringLiteral("componentCount"), static_cast<int>(n.components.size())},
        {QStringLiteral("adjustments"), n.adjustments.toVariantMap()}
    };
}

LocalMaskLayerState LocalMaskLayerState::fromJson(const QJsonObject& obj, bool* ok) {
    LocalMaskLayerState l{};
    l.id = sanitizeLocalEditUtf8(obj.value(QStringLiteral("id")).toString().toStdString(), kLocalMaskMaxIdBytes);
    l.name = sanitizeLocalEditUtf8(obj.value(QStringLiteral("name")).toString().toStdString(), kLocalMaskMaxNameBytes);
    l.enabled = !obj.contains(QStringLiteral("enabled")) || obj.value(QStringLiteral("enabled")).toBool(true);
    l.inverted = obj.value(QStringLiteral("inverted")).toBool(false);
    l.amount = clampF(obj.value(QStringLiteral("amount")).toDouble(100.0), 0.0f, 100.0f, 100.0f);
    const QJsonArray comps = obj.value(QStringLiteral("components")).toArray();
    for (const QJsonValue& cv : comps) {
        if (!cv.isObject()) continue;
        bool compOk = false;
        MaskComponentState c = MaskComponentState::fromJson(cv.toObject(), &compOk);
        if (compOk) l.components.push_back(std::move(c));
        if (l.components.size() >= kLocalMaskMaxComponentsPerLayer) break;
    }
    if (obj.value(QStringLiteral("adjustments")).isObject()) {
        l.adjustments = LocalAdjustmentsState::fromJson(obj.value(QStringLiteral("adjustments")).toObject());
    }
    if (ok) *ok = true;
    return l.normalized();
}

QJsonObject LocalMaskStackState::toJson() const {
    const auto n = normalized();
    QJsonArray arr;
    for (const auto& l : n.layers) arr.append(l.toJson());
    return QJsonObject{{QStringLiteral("layers"), arr}};
}

QVariantList LocalMaskStackState::toVariantList() const {
    const auto n = normalized();
    QVariantList list;
    list.reserve(static_cast<qsizetype>(n.layers.size()));
    for (const auto& l : n.layers) list.append(l.toVariantMap());
    return list;
}

LocalMaskStackState LocalMaskStackState::fromJson(const QJsonObject& obj) {
    LocalMaskStackState stack{};
    const QJsonArray arr = obj.value(QStringLiteral("layers")).toArray();
    for (const QJsonValue& lv : arr) {
        if (!lv.isObject()) continue;
        bool layerOk = false;
        LocalMaskLayerState l = LocalMaskLayerState::fromJson(lv.toObject(), &layerOk);
        if (layerOk) stack.layers.push_back(std::move(l));
        if (stack.layers.size() >= kLocalMaskMaxLayers) break;
    }
    return stack.normalized();
}

}  // namespace rawlab
