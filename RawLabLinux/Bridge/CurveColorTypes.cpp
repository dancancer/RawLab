#include "CurveColorTypes.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rawlab {
namespace {

inline float normZeroF(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

inline double normZeroD(double v) noexcept {
    return v == 0.0 ? 0.0 : v;
}

inline double round4(double v) noexcept {
    return normZeroD(std::round(v * 10000.0) / 10000.0);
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

inline bool doubleBitsEq(double a, double b) noexcept {
    uint64_t ua = 0u;
    uint64_t ub = 0u;
    const double na = normZeroD(a);
    const double nb = normZeroD(b);
    std::memcpy(&ua, &na, sizeof(ua));
    std::memcpy(&ub, &nb, sizeof(ub));
    return ua == ub;
}

inline float clampFiniteF(double v, float lo, float hi, float fallback) noexcept {
    if (!std::isfinite(v)) return fallback;
    return normZeroF(static_cast<float>(std::clamp(v, static_cast<double>(lo), static_cast<double>(hi))));
}

inline float normalizeHueDeg(double raw) noexcept {
    if (!std::isfinite(raw)) return 0.0f;
    double wrapped = std::fmod(raw, 360.0);
    if (wrapped < 0.0) wrapped += 360.0;
    if (wrapped >= 360.0 || round4(wrapped) >= 360.0) {
        wrapped = 0.0;
    }
    const float f = normZeroF(static_cast<float>(wrapped));
    if (f < 0.0f || f >= 360.0f || round4(static_cast<double>(f)) >= 360.0) {
        return 0.0f;
    }
    return f;
}

}  // namespace

bool ToneCurvePoint::operator==(const ToneCurvePoint& other) const noexcept {
    return doubleBitsEq(x, other.x) && doubleBitsEq(y, other.y);
}

ToneCurveShape ToneCurveShape::identityCustom() {
    ToneCurveShape s{};
    s.mode = ToneCurveMode::Custom;
    s.points = {{0.0, 0.0}, {1.0, 1.0}};
    return s;
}

bool ToneCurveShape::isIdentity() const noexcept {
    if (mode == ToneCurveMode::Legacy) return true;
    if (hasUnpinnedEndpoints()) return false;
    for (const auto& pt : points) {
        if (std::abs(pt.x - pt.y) > 1e-9) return false;
    }
    return true;
}

bool ToneCurveShape::isValid() const noexcept {
    if (mode == ToneCurveMode::Legacy) {
        return points.empty();
    }
    if (points.size() < kMinCustomPoints || points.size() > kMaxCustomPoints) {
        return false;
    }
    for (size_t i = 0; i < points.size(); ++i) {
        const auto& p = points[i];
        if (!std::isfinite(p.x) || !std::isfinite(p.y) ||
            p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0) {
            return false;
        }
        if (i > 0 && !(points[i - 1].x < p.x && points[i - 1].y <= p.y)) {
            return false;
        }
    }
    return true;
}

bool ToneCurveShape::hasUnpinnedEndpoints() const noexcept {
    if (mode != ToneCurveMode::Custom || points.size() < 2u) return false;
    return points.front().x != 0.0 || points.front().y != 0.0 ||
           points.back().x != 1.0 || points.back().y != 1.0;
}

bool ToneCurveShape::hasFreeEndpointX() const noexcept {
    if (mode != ToneCurveMode::Custom || points.size() < 2u) return false;
    return points.front().x != 0.0 || points.back().x != 1.0;
}

bool ToneCurveShape::isInterior(int index) const noexcept {
    return mode == ToneCurveMode::Custom && index > 0 && index + 1 < static_cast<int>(points.size());
}

ToneCurveShape ToneCurveShape::normalized() const {
    if (mode == ToneCurveMode::Legacy) {
        return legacy();
    }
    ToneCurveShape clean = *this;
    for (auto& p : clean.points) {
        p.x = normZeroD(p.x);
        p.y = normZeroD(p.y);
    }
    return clean.isValid() ? clean : legacy();
}

ToneCurveShape ToneCurveShape::inserting(double x, double y, int* outIndex) const {
    ToneCurveShape base = (mode == ToneCurveMode::Custom && isValid()) ? *this : identityCustom();
    if (!std::isfinite(x) || !std::isfinite(y)) {
        if (outIndex) *outIndex = -1;
        return base;
    }
    const double cx = normZeroD(std::clamp(x, 0.0, 1.0));
    const double cy = normZeroD(std::clamp(y, 0.0, 1.0));
    for (size_t i = 0; i < base.points.size(); ++i) {
        if (std::abs(base.points[i].x - cx) < 1e-6) {
            if (outIndex) *outIndex = static_cast<int>(i);
            return base;
        }
    }
    if (base.points.size() >= kMaxCustomPoints) {
        if (outIndex) *outIndex = -1;
        return base;
    }
    size_t pos = 0u;
    while (pos < base.points.size() && base.points[pos].x < cx) {
        ++pos;
    }
    const double minY = (pos > 0u) ? base.points[pos - 1u].y : 0.0;
    const double maxY = (pos < base.points.size()) ? base.points[pos].y : 1.0;
    base.points.insert(base.points.begin() + static_cast<ptrdiff_t>(pos), {cx, normZeroD(std::clamp(cy, minY, maxY))});
    if (outIndex) *outIndex = static_cast<int>(pos);
    return base.isValid() ? base : *this;
}

ToneCurveShape ToneCurveShape::moving(int index, double x, double y) const {
    if (mode != ToneCurveMode::Custom || !isValid() ||
        index < 0 || index >= static_cast<int>(points.size()) ||
        !std::isfinite(x) || !std::isfinite(y)) {
        return *this;
    }
    constexpr double kMinXGap = 1e-4;
    ToneCurveShape next = *this;
    const size_t idx = static_cast<size_t>(index);
    const size_t last = next.points.size() - 1u;
    double lowX = 0.0;
    double highX = 1.0;
    double lowY = 0.0;
    double highY = 1.0;
    if (idx > 0u) {
        lowX = std::min(1.0, std::max(std::nextafter(next.points[idx - 1u].x, 1.0), next.points[idx - 1u].x + kMinXGap));
        lowY = next.points[idx - 1u].y;
    }
    if (idx < last) {
        highX = std::max(0.0, std::min(std::nextafter(next.points[idx + 1u].x, 0.0), next.points[idx + 1u].x - kMinXGap));
        highY = next.points[idx + 1u].y;
    }
    if (lowX > highX) {
        lowX = (idx > 0u) ? std::nextafter(next.points[idx - 1u].x, 1.0) : 0.0;
        highX = (idx < last) ? std::nextafter(next.points[idx + 1u].x, 0.0) : 1.0;
        if (lowX > highX) return *this;
    }
    next.points[idx].x = normZeroD(std::clamp(x, lowX, highX));
    next.points[idx].y = normZeroD(std::clamp(y, lowY, highY));
    return next.isValid() ? next : *this;
}

ToneCurveShape ToneCurveShape::removing(int index) const {
    if (!isInterior(index)) return *this;
    ToneCurveShape next = *this;
    next.points.erase(next.points.begin() + index);
    return next.isValid() ? next : *this;
}

sony2fuji_tone_curve_config ToneCurveShape::toNativeConfig() const noexcept {
    sony2fuji_tone_curve_config cfg{};
    cfg.version = SONY2FUJI_TONE_CURVE_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    if (mode == ToneCurveMode::Custom && isValid()) {
        cfg.mode = SONY2FUJI_CURVE_CUSTOM;
        cfg.count = static_cast<uint32_t>(points.size());
        for (size_t i = 0; i < points.size() && i < SONY2FUJI_TONE_CURVE_MAX_POINTS; ++i) {
            cfg.points[i].x = points[i].x;
            cfg.points[i].y = points[i].y;
        }
    } else {
        cfg.mode = SONY2FUJI_CURVE_LEGACY;
        cfg.count = 0u;
    }
    return cfg;
}

QJsonObject ToneCurveShape::toJson() const {
    const ToneCurveShape clean = normalized();
    QJsonObject obj;
    obj.insert(QStringLiteral("mode"), clean.mode == ToneCurveMode::Custom ? QStringLiteral("custom") : QStringLiteral("legacy"));
    QJsonArray arr;
    for (const auto& pt : clean.points) {
        QJsonArray pair;
        pair.append(pt.x);
        pair.append(pt.y);
        arr.append(pair);
    }
    obj.insert(QStringLiteral("points"), arr);
    return obj;
}

QVariantList ToneCurveShape::toVariantPoints() const {
    QVariantList out;
    out.reserve(static_cast<qsizetype>(points.size()));
    for (const auto& pt : points) {
        QVariantMap m;
        m.insert(QStringLiteral("x"), pt.x);
        m.insert(QStringLiteral("y"), pt.y);
        out.append(m);
    }
    return out;
}

ToneCurveShape ToneCurveShape::fromJson(const QJsonObject& obj, bool* ok) {
    if (ok) *ok = false;
    const QString modeStr = obj.value(QStringLiteral("mode")).toString();
    if (modeStr == QStringLiteral("legacy")) {
        if (ok) *ok = true;
        return legacy();
    }
    if (modeStr != QStringLiteral("custom") || !obj.value(QStringLiteral("points")).isArray()) {
        return legacy();
    }
    ToneCurveShape out{};
    out.mode = ToneCurveMode::Custom;
    const QJsonArray pts = obj.value(QStringLiteral("points")).toArray();
    if (pts.size() < static_cast<qsizetype>(kMinCustomPoints) ||
        pts.size() > static_cast<qsizetype>(kMaxCustomPoints)) {
        return legacy();
    }
    out.points.reserve(static_cast<size_t>(pts.size()));
    for (const QJsonValue& val : pts) {
        if (!val.isArray()) return legacy();
        const QJsonArray pair = val.toArray();
        if (pair.size() != 2 || !pair[0].isDouble() || !pair[1].isDouble()) return legacy();
        out.points.push_back({normZeroD(pair[0].toDouble()), normZeroD(pair[1].toDouble())});
    }
    if (!out.isValid()) return legacy();
    if (ok) *ok = true;
    return out;
}

bool ToneCurveShape::operator==(const ToneCurveShape& other) const noexcept {
    const ToneCurveShape a = normalized();
    const ToneCurveShape b = other.normalized();
    return a.mode == b.mode && a.points == b.points;
}

bool ToneCurveParametricState::isDefault() const noexcept {
    return isIdentity() &&
           std::abs(splitShadow - kSplitShadowDefault) < 1e-5f &&
           std::abs(splitMidtone - kSplitMidtoneDefault) < 1e-5f &&
           std::abs(splitHighlight - kSplitHighlightDefault) < 1e-5f;
}

bool ToneCurveParametricState::isIdentity() const noexcept {
    return std::abs(highlights) < 1e-5f &&
           std::abs(lights) < 1e-5f &&
           std::abs(darks) < 1e-5f &&
           std::abs(shadows) < 1e-5f;
}

bool ToneCurveParametricState::isValid() const noexcept {
    return std::isfinite(highlights) && highlights >= kBandMin && highlights <= kBandMax &&
           std::isfinite(lights) && lights >= kBandMin && lights <= kBandMax &&
           std::isfinite(darks) && darks >= kBandMin && darks <= kBandMax &&
           std::isfinite(shadows) && shadows >= kBandMin && shadows <= kBandMax &&
           std::isfinite(splitShadow) && splitShadow >= kSplitShadowMin && splitShadow <= kSplitShadowMax &&
           std::isfinite(splitMidtone) && splitMidtone >= kSplitMidtoneMin && splitMidtone <= kSplitMidtoneMax &&
           std::isfinite(splitHighlight) && splitHighlight >= kSplitHighlightMin && splitHighlight <= kSplitHighlightMax &&
           static_cast<double>(splitShadow) + kSplitMinGap <= static_cast<double>(splitMidtone) + 1e-7 &&
           static_cast<double>(splitMidtone) + kSplitMinGap <= static_cast<double>(splitHighlight) + 1e-7;
}

ToneCurveParametricState ToneCurveParametricState::normalized() const noexcept {
    ToneCurveParametricState p{};
    p.highlights = clampFiniteF(highlights, kBandMin, kBandMax, 0.0f);
    p.lights = clampFiniteF(lights, kBandMin, kBandMax, 0.0f);
    p.darks = clampFiniteF(darks, kBandMin, kBandMax, 0.0f);
    p.shadows = clampFiniteF(shadows, kBandMin, kBandMax, 0.0f);
    double s0 = round4(std::clamp(std::isfinite(splitShadow) ? static_cast<double>(splitShadow) : 0.25, 0.05, 0.45));
    double s1 = round4(std::clamp(std::isfinite(splitMidtone) ? static_cast<double>(splitMidtone) : 0.50, 0.25, 0.75));
    double s2 = round4(std::clamp(std::isfinite(splitHighlight) ? static_cast<double>(splitHighlight) : 0.75, 0.55, 0.95));
    auto r4f = [](double v) noexcept { return round4(static_cast<double>(static_cast<float>(v))); };
    auto enforceGap = [&](double& lo, double& hi, double loMin, double hiMax) noexcept {
        if (r4f(lo) + 0.02 > r4f(hi)) {
            hi = std::min(hiMax, round4(r4f(lo) + 0.02));
            while (r4f(lo) + 0.02 > r4f(hi) && round4(hi + 0.0001) <= hiMax) hi = round4(hi + 0.0001);
            while (r4f(lo) + 0.02 > r4f(hi) && round4(lo - 0.0001) >= loMin) lo = round4(lo - 0.0001);
        }
    };
    enforceGap(s0, s1, 0.05, 0.75);
    enforceGap(s1, s2, 0.25, 0.95);
    p.splitShadow = static_cast<float>(s0);
    p.splitMidtone = static_cast<float>(s1);
    p.splitHighlight = static_cast<float>(s2);
    return p;
}

sony2fuji_tone_curve_parametric_config ToneCurveParametricState::toNativeConfig() const noexcept {
    const ToneCurveParametricState p = normalized();
    sony2fuji_tone_curve_parametric_config cfg{};
    cfg.version = SONY2FUJI_TONE_CURVE_PARAMETRIC_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.highlights = p.highlights;
    cfg.lights = p.lights;
    cfg.darks = p.darks;
    cfg.shadows = p.shadows;
    cfg.split_shadow = p.splitShadow;
    cfg.split_midtone = p.splitMidtone;
    cfg.split_highlight = p.splitHighlight;
    cfg.reserved = 0u;
    return cfg;
}

QJsonObject ToneCurveParametricState::toJson() const {
    const ToneCurveParametricState p = normalized();
    QJsonObject obj;
    obj.insert(QStringLiteral("highlights"), round4(p.highlights));
    obj.insert(QStringLiteral("lights"), round4(p.lights));
    obj.insert(QStringLiteral("darks"), round4(p.darks));
    obj.insert(QStringLiteral("shadows"), round4(p.shadows));
    obj.insert(QStringLiteral("split_shadow"), round4(p.splitShadow));
    obj.insert(QStringLiteral("split_midtone"), round4(p.splitMidtone));
    obj.insert(QStringLiteral("split_highlight"), round4(p.splitHighlight));
    return obj;
}

ToneCurveParametricState ToneCurveParametricState::fromJson(const QJsonObject& obj) {
    ToneCurveParametricState p{};
    p.highlights = clampFiniteF(obj.value(QStringLiteral("highlights")).toDouble(0.0), kBandMin, kBandMax, 0.0f);
    p.lights = clampFiniteF(obj.value(QStringLiteral("lights")).toDouble(0.0), kBandMin, kBandMax, 0.0f);
    p.darks = clampFiniteF(obj.value(QStringLiteral("darks")).toDouble(0.0), kBandMin, kBandMax, 0.0f);
    p.shadows = clampFiniteF(obj.value(QStringLiteral("shadows")).toDouble(0.0), kBandMin, kBandMax, 0.0f);
    p.splitShadow = static_cast<float>(obj.value(QStringLiteral("split_shadow")).toDouble(0.25));
    p.splitMidtone = static_cast<float>(obj.value(QStringLiteral("split_midtone")).toDouble(0.50));
    p.splitHighlight = static_cast<float>(obj.value(QStringLiteral("split_highlight")).toDouble(0.75));
    return p.normalized();
}

bool ToneCurveParametricState::operator==(const ToneCurveParametricState& other) const noexcept {
    const ToneCurveParametricState a = normalized();
    const ToneCurveParametricState b = other.normalized();
    return floatBitsEq(a.highlights, b.highlights) &&
           floatBitsEq(a.lights, b.lights) &&
           floatBitsEq(a.darks, b.darks) &&
           floatBitsEq(a.shadows, b.shadows) &&
           floatBitsEq(a.splitShadow, b.splitShadow) &&
           floatBitsEq(a.splitMidtone, b.splitMidtone) &&
           floatBitsEq(a.splitHighlight, b.splitHighlight);
}

bool ToneCurveState::isDefault() const noexcept {
    return master.isDefault() && areChannelsDefault() && !applyToLuminosity && parametric.isDefault();
}

bool ToneCurveState::areChannelsDefault() const noexcept {
    return red.isDefault() && green.isDefault() && blue.isDefault();
}

bool ToneCurveState::hasV2Extensions() const noexcept {
    return applyToLuminosity || !parametric.isDefault() ||
           master.hasUnpinnedEndpoints() || red.hasUnpinnedEndpoints() ||
           green.hasUnpinnedEndpoints() || blue.hasUnpinnedEndpoints();
}

bool ToneCurveState::hasFreeEndpointX() const noexcept {
    return master.hasFreeEndpointX() || red.hasFreeEndpointX() ||
           green.hasFreeEndpointX() || blue.hasFreeEndpointX();
}

const ToneCurveShape& ToneCurveState::shape(ToneCurveChannel ch) const noexcept {
    switch (ch) {
        case ToneCurveChannel::Red: return red;
        case ToneCurveChannel::Green: return green;
        case ToneCurveChannel::Blue: return blue;
        case ToneCurveChannel::Rgb:
        default: return master;
    }
}

ToneCurveShape& ToneCurveState::shapeMut(ToneCurveChannel ch) noexcept {
    switch (ch) {
        case ToneCurveChannel::Red: return red;
        case ToneCurveChannel::Green: return green;
        case ToneCurveChannel::Blue: return blue;
        case ToneCurveChannel::Rgb:
        default: return master;
    }
}

ToneCurveState ToneCurveState::normalized() const {
    ToneCurveState out{};
    out.master = master.normalized();
    out.red = red.normalized();
    out.green = green.normalized();
    out.blue = blue.normalized();
    out.applyToLuminosity = applyToLuminosity;
    out.parametric = parametric.normalized();
    return out;
}

QJsonObject ToneCurveState::toStoreJson() const {
    const ToneCurveState clean = normalized();
    QJsonObject obj = clean.master.toJson();
    if (!clean.areChannelsDefault()) {
        QJsonObject channels;
        channels.insert(QStringLiteral("red"), clean.red.toJson());
        channels.insert(QStringLiteral("green"), clean.green.toJson());
        channels.insert(QStringLiteral("blue"), clean.blue.toJson());
        obj.insert(QStringLiteral("channels"), channels);
    }
    if (clean.applyToLuminosity) {
        obj.insert(QStringLiteral("apply_to_luminosity"), true);
    }
    if (!clean.parametric.isDefault()) {
        obj.insert(QStringLiteral("parametric"), clean.parametric.toJson());
    }
    return obj;
}

ToneCurveState ToneCurveState::fromStoreJson(const QJsonObject& obj) {
    ToneCurveState out{};
    out.master = ToneCurveShape::fromJson(obj);
    if (obj.value(QStringLiteral("channels")).isObject()) {
        const QJsonObject ch = obj.value(QStringLiteral("channels")).toObject();
        if (ch.value(QStringLiteral("red")).isObject()) {
            out.red = ToneCurveShape::fromJson(ch.value(QStringLiteral("red")).toObject());
        }
        if (ch.value(QStringLiteral("green")).isObject()) {
            out.green = ToneCurveShape::fromJson(ch.value(QStringLiteral("green")).toObject());
        }
        if (ch.value(QStringLiteral("blue")).isObject()) {
            out.blue = ToneCurveShape::fromJson(ch.value(QStringLiteral("blue")).toObject());
        }
    }
    out.applyToLuminosity = obj.value(QStringLiteral("apply_to_luminosity")).toBool(false) ||
                            obj.value(QStringLiteral("applyToLuminosity")).toBool(false);
    if (obj.value(QStringLiteral("parametric")).isObject()) {
        out.parametric = ToneCurveParametricState::fromJson(obj.value(QStringLiteral("parametric")).toObject());
    }
    return out.normalized();
}

bool ToneCurveState::operator==(const ToneCurveState& other) const noexcept {
    const ToneCurveState a = normalized();
    const ToneCurveState b = other.normalized();
    return a.master == b.master && a.red == b.red && a.green == b.green && a.blue == b.blue &&
           a.applyToLuminosity == b.applyToLuminosity && a.parametric == b.parametric;
}

std::vector<ToneCurvePoint> sampleToneCurvePolyline(
    const ToneCurveState& state,
    ToneCurveChannel channel,
    int sampleCount
) {
    const int n = std::clamp(sampleCount, 2, 4097);
    const ToneCurveShape& rawShape = state.shape(channel);
    const ToneCurveShape evalShape = (rawShape.mode == ToneCurveMode::Custom && rawShape.isValid())
        ? rawShape
        : ToneCurveShape::identityCustom();
    const sony2fuji_tone_curve_config curveCfg = evalShape.toNativeConfig();
    const bool useParametric = (channel == ToneCurveChannel::Rgb);
    const sony2fuji_tone_curve_parametric_config paramCfg = state.parametric.toNativeConfig();

    std::vector<double> xs(static_cast<size_t>(n), 0.0);
    std::vector<double> ys(static_cast<size_t>(n), 0.0);
    for (int i = 0; i < n; ++i) {
        const double x = static_cast<double>(i) / static_cast<double>(n - 1);
        xs[static_cast<size_t>(i)] = x;
        ys[static_cast<size_t>(i)] = x;
    }

    const sony2fuji_status st = sony2fuji_sample_tone_curve_v2(
        &curveCfg,
        useParametric ? &paramCfg : nullptr,
        xs.data(),
        ys.data(),
        static_cast<uint32_t>(n)
    );
    std::vector<ToneCurvePoint> out;
    out.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const double x = xs[static_cast<size_t>(i)];
        const double y = (st == SONY2FUJI_STATUS_OK && std::isfinite(ys[static_cast<size_t>(i)]))
            ? std::clamp(ys[static_cast<size_t>(i)], 0.0, 1.0)
            : x;
        out.push_back({x, y});
    }
    return out;
}

bool HslState::isDefault() const noexcept {
    for (int i = 0; i < kChannelCount; ++i) {
        if (!isChannelDefault(i)) return false;
    }
    return true;
}

bool HslState::isAxisDefault(HslAxis axis) const noexcept {
    const auto& arr = (axis == HslAxis::Hue) ? hue : ((axis == HslAxis::Saturation) ? saturation : lightness);
    for (float v : arr) {
        if (std::abs(v) > 1e-4f) return false;
    }
    return true;
}

bool HslState::isChannelDefault(int channel) const noexcept {
    if (channel < 0 || channel >= kChannelCount) return true;
    const size_t idx = static_cast<size_t>(channel);
    return std::abs(hue[idx]) <= 1e-4f &&
           std::abs(saturation[idx]) <= 1e-4f &&
           std::abs(lightness[idx]) <= 1e-4f;
}

float HslState::value(HslAxis axis, int channel) const noexcept {
    if (channel < 0 || channel >= kChannelCount) return 0.0f;
    const size_t idx = static_cast<size_t>(channel);
    switch (axis) {
        case HslAxis::Hue: return hue[idx];
        case HslAxis::Saturation: return saturation[idx];
        case HslAxis::Lightness:
        default: return lightness[idx];
    }
}

void HslState::setValue(HslAxis axis, int channel, float v) noexcept {
    if (channel < 0 || channel >= kChannelCount) return;
    const size_t idx = static_cast<size_t>(channel);
    const float clamped = clampFiniteF(v, -100.0f, 100.0f, 0.0f);
    switch (axis) {
        case HslAxis::Hue: hue[idx] = clamped; break;
        case HslAxis::Saturation: saturation[idx] = clamped; break;
        case HslAxis::Lightness:
        default: lightness[idx] = clamped; break;
    }
}

void HslState::resetAxis(HslAxis axis) noexcept {
    switch (axis) {
        case HslAxis::Hue: hue.fill(0.0f); break;
        case HslAxis::Saturation: saturation.fill(0.0f); break;
        case HslAxis::Lightness:
        default: lightness.fill(0.0f); break;
    }
}

void HslState::resetChannel(int channel) noexcept {
    if (channel < 0 || channel >= kChannelCount) return;
    const size_t idx = static_cast<size_t>(channel);
    hue[idx] = 0.0f;
    saturation[idx] = 0.0f;
    lightness[idx] = 0.0f;
}

HslState HslState::normalized() const noexcept {
    HslState out{};
    for (size_t i = 0; i < 8u; ++i) {
        out.hue[i] = clampFiniteF(hue[i], -100.0f, 100.0f, 0.0f);
        out.saturation[i] = clampFiniteF(saturation[i], -100.0f, 100.0f, 0.0f);
        out.lightness[i] = clampFiniteF(lightness[i], -100.0f, 100.0f, 0.0f);
    }
    return out;
}

QJsonObject HslState::toStoreJson() const {
    const HslState clean = normalized();
    auto toArr = [](const std::array<float, 8>& src) {
        QJsonArray arr;
        for (float v : src) arr.append(round4(v));
        return arr;
    };
    QJsonObject obj;
    obj.insert(QStringLiteral("hue"), toArr(clean.hue));
    obj.insert(QStringLiteral("saturation"), toArr(clean.saturation));
    obj.insert(QStringLiteral("lightness"), toArr(clean.lightness));
    return obj;
}

HslState HslState::fromStoreJson(const QJsonObject& obj) {
    HslState out{};
    auto readArr = [](const QJsonArray& arr, std::array<float, 8>& dst) {
        for (int i = 0; i < 8 && i < arr.size(); ++i) {
            dst[static_cast<size_t>(i)] = clampFiniteF(arr.at(i).toDouble(0.0), -100.0f, 100.0f, 0.0f);
        }
    };
    if (obj.value(QStringLiteral("hue")).isArray()) {
        readArr(obj.value(QStringLiteral("hue")).toArray(), out.hue);
    }
    if (obj.value(QStringLiteral("saturation")).isArray()) {
        readArr(obj.value(QStringLiteral("saturation")).toArray(), out.saturation);
    }
    if (obj.value(QStringLiteral("lightness")).isArray()) {
        readArr(obj.value(QStringLiteral("lightness")).toArray(), out.lightness);
    }
    return out.normalized();
}

bool HslState::operator==(const HslState& other) const noexcept {
    const HslState a = normalized();
    const HslState b = other.normalized();
    for (size_t i = 0; i < 8u; ++i) {
        if (!floatBitsEq(a.hue[i], b.hue[i]) ||
            !floatBitsEq(a.saturation[i], b.saturation[i]) ||
            !floatBitsEq(a.lightness[i], b.lightness[i])) {
            return false;
        }
    }
    return true;
}

bool ColorGradingWheelState::isDefault() const noexcept {
    return std::abs(hue) < 1e-5f && std::abs(saturation) < 1e-5f && std::abs(luminance) < 1e-5f;
}

bool ColorGradingWheelState::isIdentity() const noexcept {
    return std::abs(saturation) < 1e-5f && std::abs(luminance) < 1e-5f;
}

ColorGradingWheelState ColorGradingWheelState::normalized() const noexcept {
    ColorGradingWheelState out{};
    out.hue = normalizeHueDeg(hue);
    out.saturation = clampFiniteF(saturation, 0.0f, 100.0f, 0.0f);
    out.luminance = clampFiniteF(luminance, -100.0f, 100.0f, 0.0f);
    return out;
}

QJsonObject ColorGradingWheelState::toJson(bool includeZeroLuminance) const {
    const ColorGradingWheelState clean = normalized();
    double h = round4(clean.hue);
    if (h >= 360.0 || h < 0.0) h = 0.0;
    QJsonObject obj;
    obj.insert(QStringLiteral("hue"), h);
    obj.insert(QStringLiteral("saturation"), round4(clean.saturation));
    if (includeZeroLuminance || std::abs(clean.luminance) > 1e-5f) {
        obj.insert(QStringLiteral("luminance"), round4(clean.luminance));
    }
    return obj;
}

QVariantMap ColorGradingWheelState::toVariantMap() const {
    const ColorGradingWheelState clean = normalized();
    QVariantMap m;
    m.insert(QStringLiteral("hue"), static_cast<double>(clean.hue));
    m.insert(QStringLiteral("saturation"), static_cast<double>(clean.saturation));
    m.insert(QStringLiteral("luminance"), static_cast<double>(clean.luminance));
    m.insert(QStringLiteral("modified"), !clean.isDefault());
    return m;
}

ColorGradingWheelState ColorGradingWheelState::fromJson(const QJsonObject& obj) {
    ColorGradingWheelState out{};
    out.hue = normalizeHueDeg(obj.value(QStringLiteral("hue")).toDouble(0.0));
    out.saturation = clampFiniteF(obj.value(QStringLiteral("saturation")).toDouble(0.0), 0.0f, 100.0f, 0.0f);
    out.luminance = clampFiniteF(obj.value(QStringLiteral("luminance")).toDouble(0.0), -100.0f, 100.0f, 0.0f);
    return out.normalized();
}

bool ColorGradingWheelState::operator==(const ColorGradingWheelState& other) const noexcept {
    const ColorGradingWheelState a = normalized();
    const ColorGradingWheelState b = other.normalized();
    return floatBitsEq(a.hue, b.hue) &&
           floatBitsEq(a.saturation, b.saturation) &&
           floatBitsEq(a.luminance, b.luminance);
}

bool ColorGradingState::isDefault() const noexcept {
    return shadows.isDefault() && midtones.isDefault() && highlights.isDefault() &&
           global.isDefault() &&
           std::abs(blending - kDefaultBlending) < 1e-5f &&
           std::abs(balance - kDefaultBalance) < 1e-5f;
}

bool ColorGradingState::hasV2Extensions() const noexcept {
    return !global.isDefault() ||
           std::abs(blending - kDefaultBlending) > 1e-5f ||
           std::abs(balance - kDefaultBalance) > 1e-5f ||
           std::abs(shadows.luminance) > 1e-5f ||
           std::abs(midtones.luminance) > 1e-5f ||
           std::abs(highlights.luminance) > 1e-5f;
}

const ColorGradingWheelState& ColorGradingState::wheel(ColorGradingZone zone) const noexcept {
    switch (zone) {
        case ColorGradingZone::Shadows: return shadows;
        case ColorGradingZone::Midtones: return midtones;
        case ColorGradingZone::Highlights: return highlights;
        case ColorGradingZone::Global:
        default: return global;
    }
}

ColorGradingWheelState& ColorGradingState::wheelMut(ColorGradingZone zone) noexcept {
    switch (zone) {
        case ColorGradingZone::Shadows: return shadows;
        case ColorGradingZone::Midtones: return midtones;
        case ColorGradingZone::Highlights: return highlights;
        case ColorGradingZone::Global:
        default: return global;
    }
}

ColorGradingState ColorGradingState::normalized() const noexcept {
    ColorGradingState out{};
    out.shadows = shadows.normalized();
    out.midtones = midtones.normalized();
    out.highlights = highlights.normalized();
    out.global = global.normalized();
    out.blending = clampFiniteF(blending, 0.0f, 100.0f, kDefaultBlending);
    out.balance = clampFiniteF(balance, -100.0f, 100.0f, kDefaultBalance);
    return out;
}

QJsonObject ColorGradingState::toStoreJson() const {
    const ColorGradingState clean = normalized();
    QJsonObject obj;
    obj.insert(QStringLiteral("shadows"), clean.shadows.toJson(true));
    obj.insert(QStringLiteral("midtones"), clean.midtones.toJson(true));
    obj.insert(QStringLiteral("highlights"), clean.highlights.toJson(true));
    if (!clean.global.isDefault()) {
        obj.insert(QStringLiteral("global"), clean.global.toJson(true));
    }
    if (std::abs(clean.blending - kDefaultBlending) > 1e-5f) {
        obj.insert(QStringLiteral("blending"), round4(clean.blending));
    }
    if (std::abs(clean.balance - kDefaultBalance) > 1e-5f) {
        obj.insert(QStringLiteral("balance"), round4(clean.balance));
    }
    return obj;
}

ColorGradingState ColorGradingState::fromStoreJson(const QJsonObject& obj) {
    ColorGradingState out{};
    if (obj.value(QStringLiteral("shadows")).isObject()) {
        out.shadows = ColorGradingWheelState::fromJson(obj.value(QStringLiteral("shadows")).toObject());
    }
    if (obj.value(QStringLiteral("midtones")).isObject()) {
        out.midtones = ColorGradingWheelState::fromJson(obj.value(QStringLiteral("midtones")).toObject());
    }
    if (obj.value(QStringLiteral("highlights")).isObject()) {
        out.highlights = ColorGradingWheelState::fromJson(obj.value(QStringLiteral("highlights")).toObject());
    }
    if (obj.value(QStringLiteral("global")).isObject()) {
        out.global = ColorGradingWheelState::fromJson(obj.value(QStringLiteral("global")).toObject());
    }
    out.blending = clampFiniteF(obj.value(QStringLiteral("blending")).toDouble(kDefaultBlending), 0.0f, 100.0f, kDefaultBlending);
    out.balance = clampFiniteF(obj.value(QStringLiteral("balance")).toDouble(kDefaultBalance), -100.0f, 100.0f, kDefaultBalance);
    return out.normalized();
}

bool ColorGradingState::operator==(const ColorGradingState& other) const noexcept {
    const ColorGradingState a = normalized();
    const ColorGradingState b = other.normalized();
    return a.shadows == b.shadows && a.midtones == b.midtones && a.highlights == b.highlights &&
           a.global == b.global && floatBitsEq(a.blending, b.blending) && floatBitsEq(a.balance, b.balance);
}

}  // namespace rawlab
