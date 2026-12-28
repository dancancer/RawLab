#include "SpotHealTypes.h"
#include "LocalMaskTypes.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rawlab {
namespace {

inline float normZeroF(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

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

inline SpotHealPoint clampPt(const SpotHealPoint& p) noexcept {
    return SpotHealPoint{clampF(p.x, 0.0f, 1.0f, 0.5f), clampF(p.y, 0.0f, 1.0f, 0.5f)};
}

inline QJsonObject ptToJson(const SpotHealPoint& p) {
    QJsonObject o;
    o.insert(QStringLiteral("x"), static_cast<double>(normZeroF(p.x)));
    o.insert(QStringLiteral("y"), static_cast<double>(normZeroF(p.y)));
    return o;
}

inline QVariantMap ptToMap(const SpotHealPoint& p) {
    QVariantMap m;
    m.insert(QStringLiteral("x"), static_cast<double>(normZeroF(p.x)));
    m.insert(QStringLiteral("y"), static_cast<double>(normZeroF(p.y)));
    return m;
}

inline SpotHealPoint ptFromJson(const QJsonObject& o) {
    return SpotHealPoint{
        clampF(o.value(QStringLiteral("x")).toDouble(0.5), 0.0f, 1.0f, 0.5f),
        clampF(o.value(QStringLiteral("y")).toDouble(0.5), 0.0f, 1.0f, 0.5f)
    };
}

}  // namespace

std::vector<SpotHealPoint> decimateSpotHealStrokePoints(const std::vector<SpotHealPoint>& points, size_t maxPoints) {
    if (points.size() <= maxPoints || maxPoints == 0u) return points;
    if (maxPoints == 1u) return {points.front()};
    if (maxPoints == 2u) return {points.front(), points.back()};
    std::vector<SpotHealPoint> out;
    out.reserve(maxPoints);
    out.push_back(points.front());
    const double step = static_cast<double>(points.size() - 1u) / static_cast<double>(maxPoints - 1u);
    for (size_t i = 1u; i + 1u < maxPoints; ++i) {
        size_t idx = static_cast<size_t>(std::llround(static_cast<double>(i) * step));
        idx = std::clamp<size_t>(idx, 1u, points.size() - 2u);
        out.push_back(points[idx]);
    }
    out.push_back(points.back());
    return out;
}

bool SpotHealPoint::operator==(const SpotHealPoint& other) const noexcept {
    return floatBitsEq(x, other.x) && floatBitsEq(y, other.y);
}

SpotHealItemState SpotHealItemState::normalized(size_t maxStrokePoints) const {
    SpotHealItemState out{};
    out.id = sanitizeLocalEditUtf8(id, kSpotHealMaxIdBytes);
    out.mode = (mode == SpotHealMode::Clone) ? SpotHealMode::Clone : SpotHealMode::Heal;
    out.shape = (shape == SpotHealShape::Stroke) ? SpotHealShape::Stroke : SpotHealShape::Circle;
    out.sourceMode = (sourceMode == SpotHealSourceMode::Manual) ? SpotHealSourceMode::Manual : SpotHealSourceMode::Auto;
    out.enabled = enabled;
    out.radius = clampF(radius, kSpotHealMinRadius, kSpotHealMaxRadius, 0.018f);
    out.feather = clampF(feather, 0.0f, 100.0f, 50.0f);
    out.opacity = clampF(opacity, 0.0f, 100.0f, 100.0f);
    out.target = clampPt(target);
    // Keep source valid [0,1] even in Auto mode so lutools SpotHealItem::valid() always passes in RFB1.
    out.source = (out.sourceMode == SpotHealSourceMode::Manual) ? clampPt(source) : SpotHealPoint{0.5f, 0.5f};

    if (out.shape == SpotHealShape::Stroke) {
        const size_t limit = std::min(maxStrokePoints, kSpotHealMaxPointsPerStroke);
        if (points.size() >= 2u && limit >= 2u) {
            const auto dec = (points.size() > limit) ? decimateSpotHealStrokePoints(points, limit) : points;
            out.points.reserve(dec.size());
            for (const auto& pt : dec) {
                out.points.push_back(clampPt(pt));
            }
            // Keep target synced to stroke centroid/start if needed while preserving user target.
        } else {
            out.shape = SpotHealShape::Circle;
            out.points.clear();
        }
    } else {
        out.points.clear();
    }
    return out;
}

QJsonObject SpotHealItemState::toJson() const {
    const auto n = normalized();
    QJsonObject obj;
    if (!n.id.empty()) obj.insert(QStringLiteral("id"), QString::fromStdString(n.id));
    obj.insert(QStringLiteral("mode"), n.mode == SpotHealMode::Clone ? QStringLiteral("clone") : QStringLiteral("heal"));
    obj.insert(QStringLiteral("shape"), n.shape == SpotHealShape::Stroke ? QStringLiteral("stroke") : QStringLiteral("circle"));
    obj.insert(QStringLiteral("source_mode"), n.sourceMode == SpotHealSourceMode::Manual ? QStringLiteral("manual") : QStringLiteral("auto"));
    obj.insert(QStringLiteral("enabled"), n.enabled);
    obj.insert(QStringLiteral("radius"), static_cast<double>(n.radius));
    obj.insert(QStringLiteral("feather"), static_cast<double>(n.feather));
    obj.insert(QStringLiteral("opacity"), static_cast<double>(n.opacity));
    obj.insert(QStringLiteral("target"), ptToJson(n.target));
    // IMPORTANT: lutools rejects "source" in JSON when source_mode == "auto".
    if (n.sourceMode == SpotHealSourceMode::Manual) {
        obj.insert(QStringLiteral("source"), ptToJson(n.source));
    }
    // IMPORTANT: lutools rejects "points" in JSON when shape == "circle".
    if (n.shape == SpotHealShape::Stroke && n.points.size() >= 2u) {
        QJsonArray pts;
        for (const auto& pt : n.points) pts.append(ptToJson(pt));
        obj.insert(QStringLiteral("points"), pts);
    }
    return obj;
}

QVariantMap SpotHealItemState::toVariantMap() const {
    const auto n = normalized();
    QVariantMap m;
    m.insert(QStringLiteral("id"), QString::fromStdString(n.id));
    m.insert(QStringLiteral("mode"), static_cast<int>(n.mode));
    m.insert(QStringLiteral("shape"), static_cast<int>(n.shape));
    m.insert(QStringLiteral("sourceMode"), static_cast<int>(n.sourceMode));
    m.insert(QStringLiteral("enabled"), n.enabled);
    m.insert(QStringLiteral("radius"), static_cast<double>(n.radius));
    m.insert(QStringLiteral("feather"), static_cast<double>(n.feather));
    m.insert(QStringLiteral("opacity"), static_cast<double>(n.opacity));
    m.insert(QStringLiteral("target"), ptToMap(n.target));
    m.insert(QStringLiteral("source"), ptToMap(n.source));
    QVariantList pts;
    pts.reserve(static_cast<qsizetype>(n.points.size()));
    for (const auto& pt : n.points) pts.append(ptToMap(pt));
    m.insert(QStringLiteral("points"), pts);
    return m;
}

SpotHealItemState SpotHealItemState::fromJson(const QJsonObject& obj, bool* ok) {
    SpotHealItemState item{};
    const QString modeStr = obj.value(QStringLiteral("mode")).toString();
    if (modeStr == QStringLiteral("heal")) item.mode = SpotHealMode::Heal;
    else if (modeStr == QStringLiteral("clone")) item.mode = SpotHealMode::Clone;
    else { if (ok) *ok = false; return item; }

    const QString shapeStr = obj.value(QStringLiteral("shape")).toString();
    if (shapeStr == QStringLiteral("circle")) item.shape = SpotHealShape::Circle;
    else if (shapeStr == QStringLiteral("stroke")) item.shape = SpotHealShape::Stroke;
    else { if (ok) *ok = false; return item; }

    const QString srcModeStr = obj.contains(QStringLiteral("source_mode"))
        ? obj.value(QStringLiteral("source_mode")).toString()
        : obj.value(QStringLiteral("sourceMode")).toString();
    if (srcModeStr == QStringLiteral("auto")) item.sourceMode = SpotHealSourceMode::Auto;
    else if (srcModeStr == QStringLiteral("manual")) item.sourceMode = SpotHealSourceMode::Manual;
    else { if (ok) *ok = false; return item; }

    item.id = sanitizeLocalEditUtf8(obj.value(QStringLiteral("id")).toString().toStdString(), kSpotHealMaxIdBytes);
    item.enabled = !obj.contains(QStringLiteral("enabled")) || obj.value(QStringLiteral("enabled")).toBool(true);
    item.radius = clampF(obj.value(QStringLiteral("radius")).toDouble(0.018), kSpotHealMinRadius, kSpotHealMaxRadius, 0.018f);
    item.feather = clampF(obj.value(QStringLiteral("feather")).toDouble(50.0), 0.0f, 100.0f, 50.0f);
    item.opacity = clampF(obj.value(QStringLiteral("opacity")).toDouble(100.0), 0.0f, 100.0f, 100.0f);
    if (obj.value(QStringLiteral("target")).isObject()) {
        item.target = ptFromJson(obj.value(QStringLiteral("target")).toObject());
    }
    if (item.sourceMode == SpotHealSourceMode::Manual && obj.value(QStringLiteral("source")).isObject()) {
        item.source = ptFromJson(obj.value(QStringLiteral("source")).toObject());
    } else {
        item.source = SpotHealPoint{0.5f, 0.5f};
    }
    if (item.shape == SpotHealShape::Stroke) {
        const QJsonArray pts = obj.value(QStringLiteral("points")).toArray();
        for (const QJsonValue& pv : pts) {
            if (!pv.isObject()) continue;
            item.points.push_back(ptFromJson(pv.toObject()));
            if (item.points.size() >= kSpotHealMaxPointsPerStroke) break;
        }
    }
    if (ok) *ok = true;
    return item.normalized();
}

bool SpotHealItemState::operator==(const SpotHealItemState& other) const noexcept {
    const auto a = normalized();
    const auto b = other.normalized();
    return a.id == b.id && a.mode == b.mode && a.shape == b.shape &&
           a.sourceMode == b.sourceMode && a.enabled == b.enabled &&
           floatBitsEq(a.radius, b.radius) && floatBitsEq(a.feather, b.feather) &&
           floatBitsEq(a.opacity, b.opacity) && a.target == b.target &&
           a.source == b.source && a.points == b.points;
}

size_t SpotHealStackState::totalStrokePoints() const noexcept {
    size_t total = 0u;
    for (const auto& item : items) total += item.points.size();
    return total;
}

SpotHealStackState SpotHealStackState::normalized() const {
    SpotHealStackState out{};
    size_t budget = kSpotHealMaxTotalPoints;
    for (const auto& item : items) {
        if (out.items.size() >= kSpotHealMaxItems) break;
        SpotHealItemState ni = item.normalized(budget);
        const size_t used = ni.points.size();
        budget = (used < budget) ? (budget - used) : 0u;
        out.items.push_back(std::move(ni));
    }
    return out;
}

QJsonObject SpotHealStackState::toJson() const {
    const auto n = normalized();
    QJsonArray arr;
    for (const auto& item : n.items) arr.append(item.toJson());
    QJsonObject obj;
    obj.insert(QStringLiteral("items"), arr);
    return obj;
}

QVariantList SpotHealStackState::toVariantList() const {
    const auto n = normalized();
    QVariantList list;
    list.reserve(static_cast<qsizetype>(n.items.size()));
    for (const auto& item : n.items) list.append(item.toVariantMap());
    return list;
}

SpotHealStackState SpotHealStackState::fromJson(const QJsonObject& obj) {
    SpotHealStackState stack{};
    const QJsonArray arr = obj.value(QStringLiteral("items")).toArray();
    for (const QJsonValue& iv : arr) {
        if (!iv.isObject()) continue;
        bool itemOk = false;
        SpotHealItemState item = SpotHealItemState::fromJson(iv.toObject(), &itemOk);
        if (itemOk) stack.items.push_back(std::move(item));
        if (stack.items.size() >= kSpotHealMaxItems) break;
    }
    return stack.normalized();
}

bool SpotHealStackState::operator==(const SpotHealStackState& other) const noexcept {
    return normalized().items == other.normalized().items;
}

}  // namespace rawlab
