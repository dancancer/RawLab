#include "ToneCurveInteraction.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace rawlab {
namespace {

double defaultMonotonicClock() noexcept {
    using Clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

double normDistanceSq(const ToneCurvePoint& pt, double x, double y, double tolX, double tolY) noexcept {
    const double dx = (pt.x - x) / tolX;
    const double dy = (pt.y - y) / tolY;
    return dx * dx + dy * dy;
}

bool pointsMatchWithTolerance(
    const std::vector<ToneCurvePoint>& a,
    const std::vector<ToneCurvePoint>& b,
    double tol = 1e-6
) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::abs(a[i].x - b[i].x) > tol || std::abs(a[i].y - b[i].y) > tol) {
            return false;
        }
    }
    return true;
}

}  // namespace

ToneCurveChannel tabToChannel(ToneCurveTab tab) noexcept {
    switch (tab) {
        case ToneCurveTab::Red: return ToneCurveChannel::Red;
        case ToneCurveTab::Green: return ToneCurveChannel::Green;
        case ToneCurveTab::Blue: return ToneCurveChannel::Blue;
        case ToneCurveTab::Parametric:
        case ToneCurveTab::PointRgb:
        default: return ToneCurveChannel::Rgb;
    }
}

bool isParametricTab(ToneCurveTab tab) noexcept {
    return tab == ToneCurveTab::Parametric;
}

ToneCurveTab preferredInitialToneCurveTab(const ToneCurveState& curve, double legacyPercent) noexcept {
    const bool pointModified = !curve.master.isIdentity() ||
                               (curve.master.mode == ToneCurveMode::Legacy && std::abs(legacyPercent) > 1e-6);
    const bool paramModified = !curve.parametric.isDefault();
    return (paramModified && !pointModified && curve.areChannelsDefault())
        ? ToneCurveTab::Parametric
        : ToneCurveTab::PointRgb;
}

ToneCurveShape toneCurvePresetShape(ToneCurvePointPreset preset) {
    switch (preset) {
        case ToneCurvePointPreset::MediumContrast: {
            ToneCurveShape s{};
            s.mode = ToneCurveMode::Custom;
            s.points = {
                {0.0 / 255.0, 0.0 / 255.0},
                {32.0 / 255.0, 22.0 / 255.0},
                {64.0 / 255.0, 56.0 / 255.0},
                {128.0 / 255.0, 128.0 / 255.0},
                {192.0 / 255.0, 196.0 / 255.0},
                {255.0 / 255.0, 255.0 / 255.0},
            };
            return s;
        }
        case ToneCurvePointPreset::StrongContrast: {
            ToneCurveShape s{};
            s.mode = ToneCurveMode::Custom;
            s.points = {
                {0.0 / 255.0, 0.0 / 255.0},
                {32.0 / 255.0, 16.0 / 255.0},
                {64.0 / 255.0, 50.0 / 255.0},
                {128.0 / 255.0, 128.0 / 255.0},
                {192.0 / 255.0, 202.0 / 255.0},
                {255.0 / 255.0, 255.0 / 255.0},
            };
            return s;
        }
        case ToneCurvePointPreset::Linear:
        case ToneCurvePointPreset::Custom:
        default:
            return ToneCurveShape::legacy();
    }
}

ToneCurvePointPreset detectToneCurvePointPreset(const ToneCurveShape& shape, double legacyPercent) noexcept {
    if (shape.mode == ToneCurveMode::Legacy) {
        return std::abs(legacyPercent) <= 1e-6 ? ToneCurvePointPreset::Linear : ToneCurvePointPreset::Custom;
    }
    if (shape.points.size() == 2u && shape.isIdentity()) {
        return ToneCurvePointPreset::Linear;
    }
    if (pointsMatchWithTolerance(shape.points, toneCurvePresetShape(ToneCurvePointPreset::MediumContrast).points)) {
        return ToneCurvePointPreset::MediumContrast;
    }
    if (pointsMatchWithTolerance(shape.points, toneCurvePresetShape(ToneCurvePointPreset::StrongContrast).points)) {
        return ToneCurvePointPreset::StrongContrast;
    }
    return ToneCurvePointPreset::Custom;
}

ToneCurveShape toneCurveFromLegacySCurve(double percent, bool isHdr) {
    if (!std::isfinite(percent) || std::abs(percent) <= 1e-6) {
        return ToneCurveShape::identityCustom();
    }
    ToneCurveShape s{};
    s.mode = ToneCurveMode::Custom;
    if (isHdr) {
        const double offset = std::clamp(percent, -100.0, 100.0) / 1600.0;
        s.points = {
            {0.0, 0.0},
            {0.25, std::clamp(0.25 - offset, 0.0, 1.0)},
            {0.5, 0.5},
            {0.75, std::clamp(0.75 + offset, 0.0, 1.0)},
            {1.0, 1.0},
        };
        return s;
    }
    const double t = std::clamp(percent / 100.0, -1.0, 1.0);
    const double cs = (t >= 0.0 ? 1.0 : -1.0) * std::pow(std::abs(t), 1.2);
    const double lift = cs * 0.2;
    const double mid = cs * 0.05;
    const double p1 = std::clamp(0.25 - lift, 0.0, 1.0);
    const double p2 = std::clamp(std::clamp(0.5 + mid, 0.0, 1.0), p1, 1.0);
    const double p3 = std::clamp(std::clamp(0.75 + lift, 0.0, 1.0), p2, 1.0);
    s.points = {
        {0.0, 0.0},
        {0.25, p1},
        {0.5, p2},
        {0.75, p3},
        {1.0, 1.0},
    };
    return s;
}

double evaluateSdrLegacySCurve(double x, double percent) noexcept {
    const double v = std::clamp(std::isfinite(x) ? x : 0.0, 0.0, 1.0);
    if (!std::isfinite(percent) || std::abs(percent) <= 1e-6) {
        return v;
    }
    const float t = static_cast<float>(std::clamp(percent / 100.0, -1.0, 1.0));
    const float sign = t >= 0.0f ? 1.0f : -1.0f;
    const float cs = sign * std::pow(std::abs(t), 1.2f);
    const double p1 = static_cast<double>(std::clamp(0.25f - cs * 0.2f, 0.0f, 1.0f));
    const double p2 = static_cast<double>(std::clamp(0.50f + cs * 0.05f, 0.0f, 1.0f));
    const double p3 = static_cast<double>(std::clamp(0.75f + cs * 0.2f, 0.0f, 1.0f));
    if (v <= 0.25) return p1 * (v / 0.25);
    if (v <= 0.50) return p1 + (p2 - p1) * ((v - 0.25) / 0.25);
    if (v <= 0.75) return p2 + (p3 - p2) * ((v - 0.50) / 0.25);
    return p3 + (1.0 - p3) * ((v - 0.75) / 0.25);
}

std::vector<ToneCurvePoint> sampleDisplayToneCurve(
    const ToneCurveState& state,
    ToneCurveChannel channel,
    bool includeParametric,
    double legacyPercent,
    bool isHdr,
    int sampleCount
) {
    const int n = std::clamp(sampleCount, 2, 4097);
    const ToneCurveShape& rawShape = state.shape(channel);
    const bool hasLegacyS = (channel == ToneCurveChannel::Rgb &&
                             rawShape.mode == ToneCurveMode::Legacy &&
                             std::abs(legacyPercent) > 1e-6);

    if (hasLegacyS && !isHdr) {
        if (includeParametric && !state.parametric.isIdentity()) {
            ToneCurveState paramOnly{};
            paramOnly.parametric = state.parametric;
            std::vector<ToneCurvePoint> samples = sampleDisplayToneCurve(
                paramOnly, ToneCurveChannel::Rgb, true, 0.0, false, n
            );
            for (auto& pt : samples) {
                pt.y = evaluateSdrLegacySCurve(pt.y, legacyPercent);
            }
            return samples;
        }
        std::vector<ToneCurvePoint> out;
        out.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) {
            const double x = static_cast<double>(i) / static_cast<double>(n - 1);
            out.push_back({x, evaluateSdrLegacySCurve(x, legacyPercent)});
        }
        return out;
    }

    const ToneCurveShape evalShape = hasLegacyS
        ? toneCurveFromLegacySCurve(legacyPercent, true)
        : ((rawShape.mode == ToneCurveMode::Custom && rawShape.isValid())
               ? rawShape
               : ToneCurveShape::identityCustom());
    const sony2fuji_tone_curve_config curveCfg = evalShape.toNativeConfig();
    const bool useParam = includeParametric && (channel == ToneCurveChannel::Rgb);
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
        useParam ? &paramCfg : nullptr,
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

double evaluateSinglePointCurveY(
    const ToneCurveShape& shape,
    double x,
    double legacyPercent,
    bool isHdr
) noexcept {
    const double clamped = std::clamp(std::isfinite(x) ? x : 0.0, 0.0, 1.0);
    if (shape.mode == ToneCurveMode::Legacy) {
        if (std::abs(legacyPercent) <= 1e-6) return clamped;
        if (isHdr) {
            const ToneCurveShape hdrShape = toneCurveFromLegacySCurve(legacyPercent, true);
            return evaluateSinglePointCurveY(hdrShape, clamped, 0.0, false);
        }
        return evaluateSdrLegacySCurve(clamped, legacyPercent);
    }
    if (!shape.isValid()) return clamped;
    const sony2fuji_tone_curve_config cfg = shape.toNativeConfig();
    double input = clamped;
    double output = clamped;
    const sony2fuji_status st = sony2fuji_sample_tone_curve_v2(&cfg, nullptr, &input, &output, 1u);
    return (st == SONY2FUJI_STATUS_OK && std::isfinite(output)) ? std::clamp(output, 0.0, 1.0) : clamped;
}

double interpolateSampledCurveY(const std::vector<ToneCurvePoint>& samples, double x) noexcept {
    const double clamped = std::clamp(std::isfinite(x) ? x : 0.0, 0.0, 1.0);
    if (samples.size() < 2u) return clamped;
    const double scaled = clamped * static_cast<double>(samples.size() - 1u);
    const size_t lo = std::min(samples.size() - 2u, static_cast<size_t>(std::max(0.0, std::floor(scaled))));
    const double frac = scaled - static_cast<double>(lo);
    return samples[lo].y + (samples[lo + 1u].y - samples[lo].y) * frac;
}

ToneCurveShape collapseIdentityTwoPointShape(const ToneCurveShape& shape, bool hasActiveLegacy) {
    if (!hasActiveLegacy &&
        shape.mode == ToneCurveMode::Custom &&
        shape.points.size() == 2u &&
        shape.isIdentity()) {
        return ToneCurveShape::legacy();
    }
    return shape;
}

int normToSdrByte(double norm) noexcept {
    if (!std::isfinite(norm)) return 0;
    const double scaled = std::clamp(norm, 0.0, 1.0) * 255.0;
    // 消除连续方向键步进 (±1/255, ±10/255) 在 .5 半整数边界产生的 ~3e-14 IEEE-754 负向舍入误差。
    const long r = static_cast<long>(std::floor(scaled + 0.5 + 1e-11));
    return static_cast<int>(std::clamp(r, 0L, 255L));
}

double sdrByteToNorm(int byteVal) noexcept {
    return std::clamp(static_cast<double>(byteVal) / 255.0, 0.0, 1.0);
}

double normToHdrEv(double norm) noexcept {
    if (!std::isfinite(norm)) return 0.0;
    const double ev = -8.0 + std::clamp(norm, 0.0, 1.0) * 16.0;
    return std::abs(ev) < 0.005 ? 0.0 : ev;
}

double hdrEvToNorm(double ev) noexcept {
    if (!std::isfinite(ev)) return 0.5;
    return std::clamp((ev + 8.0) / 16.0, 0.0, 1.0);
}

QString formatToneCurveCoordinate(double norm, bool isHdr, bool signedPositive) {
    if (!std::isfinite(norm)) return QStringLiteral("—");
    if (isHdr) {
        const double ev = normToHdrEv(norm);
        const double rounded = std::round(ev * 100.0) / 100.0;
        const double clean = std::abs(rounded) < 0.005 ? 0.0 : rounded;
        const QString body = QString::number(clean, 'f', 2);
        return (signedPositive && clean > 0.0) ? (QStringLiteral("+") + body + QStringLiteral(" EV"))
                                               : (body + QStringLiteral(" EV"));
    }
    return QString::number(normToSdrByte(norm));
}

ToneCurvePointSession::ToneCurvePointSession(std::function<double()> clock)
    : clock_(clock ? std::move(clock) : std::function<double()>(defaultMonotonicClock)) {}

double ToneCurvePointSession::nowSeconds() const noexcept {
    return clock_ ? clock_() : defaultMonotonicClock();
}

void ToneCurvePointSession::configure(ToneCurvePointCallbacks callbacks) {
    const bool scopeChanged = (!cb_.scope.isEmpty() && cb_.scope != callbacks.scope);
    const bool disabled = (callbacks.isEnabled && !callbacks.isEnabled());
    if (scopeChanged || disabled) {
        armedDelete_.reset();
        cancel();
    }
    cb_ = std::move(callbacks);
}

bool ToneCurvePointSession::isOutsideDeleteBounds(double x, double y) noexcept {
    constexpr double m = kDragOutDeleteMargin;
    return x < -m || x > 1.0 + m || y < -m || y > 1.0 + m;
}

int ToneCurvePointSession::selectionAfterRemoving(int index, const ToneCurveShape& nextShape) noexcept {
    if (nextShape.isIdentity() || nextShape.points.empty()) return -1;
    return std::min(index, std::max(0, static_cast<int>(nextShape.points.size()) - 1));
}

void ToneCurvePointSession::setFine(bool fine) noexcept {
    if (!active_.has_value() || active_->isFine == fine) return;
    if (!active_->removedByDragOut) {
        active_->anchorPoint = active_->latestPoint;
        active_->anchorPointerX = active_->lastPointerX;
        active_->anchorPointerY = active_->lastPointerY;
    }
    active_->isFine = fine;
}

int ToneCurvePointSession::hitPointIndex(double x, double y, double toleranceX, double toleranceY) const noexcept {
    if (!cb_.readShape || !std::isfinite(x) || !std::isfinite(y) || toleranceX <= 0.0 || toleranceY <= 0.0) {
        return -1;
    }
    const ToneCurveShape raw = cb_.readShape();
    const double legacyPct = (cb_.allowLegacyConversion && cb_.readLegacyPercent) ? cb_.readLegacyPercent() : 0.0;
    if (raw.mode == ToneCurveMode::Legacy && std::abs(legacyPct) > 1e-6) {
        return -1;
    }
    const ToneCurveShape current = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    int best = -1;
    double bestDist = 1.0;
    for (size_t i = 0; i < current.points.size(); ++i) {
        const double d = normDistanceSq(current.points[i], x, y, toleranceX, toleranceY);
        if (d <= 1.0 && (best < 0 || d < bestDist)) {
            best = static_cast<int>(i);
            bestDist = d;
        }
    }
    return best;
}

int ToneCurvePointSession::hitInteriorPointIndex(double x, double y, double toleranceX, double toleranceY) const noexcept {
    if (!cb_.readShape) return -1;
    const ToneCurveShape current = cb_.readShape();
    if (current.mode != ToneCurveMode::Custom) return -1;
    const int idx = hitPointIndex(x, y, toleranceX, toleranceY);
    return current.isInterior(idx) ? idx : -1;
}

bool ToneCurvePointSession::begin(double x, double y, double toleranceX, double toleranceY, bool fine) {
    justDeletedOnBegin_ = false;
    if (active_.has_value() || !cb_.readShape || (cb_.isEnabled && !cb_.isEnabled()) ||
        !std::isfinite(x) || !std::isfinite(y) || toleranceX <= 0.0 || toleranceY <= 0.0 ||
        (cb_.prepare && !cb_.prepare())) {
        return false;
    }

    const double timestamp = nowSeconds();
    const std::optional<ArmedDelete> armed = armedDelete_;
    armedDelete_.reset();

    const ToneCurveShape rawOriginal = cb_.readShape();
    const double legacyPct = (cb_.allowLegacyConversion && cb_.readLegacyPercent) ? cb_.readLegacyPercent() : 0.0;
    const bool convertedLegacy = (rawOriginal.mode == ToneCurveMode::Legacy && std::abs(legacyPct) > 1e-6);
    const ToneCurveShape original = (rawOriginal.mode == ToneCurveMode::Legacy)
        ? (convertedLegacy ? toneCurveFromLegacySCurve(legacyPct, cb_.isHdr) : ToneCurveShape::identityCustom())
        : rawOriginal;

    if (!convertedLegacy && armed.has_value() && armed->scope == cb_.scope &&
        timestamp >= armed->time && (timestamp - armed->time) <= kDoubleTapDeleteInterval &&
        armed->index >= 0 && armed->index < static_cast<int>(original.points.size()) &&
        original.isInterior(armed->index) &&
        original.points[static_cast<size_t>(armed->index)] == armed->point &&
        normDistanceSq(armed->point, x, y, toleranceX, toleranceY) <= 1.0) {
        const ToneCurveShape removed = original.removing(armed->index);
        if (removed == original || (cb_.beginTransaction && !cb_.beginTransaction())) {
            if (cb_.cancelTransaction) cb_.cancelTransaction();
            return false;
        }
        const ToneCurveShape stored = collapseIdentityTwoPointShape(removed, false);
        if (cb_.changeShape) cb_.changeShape(stored, false);
        if (cb_.selectPoint) cb_.selectPoint(selectionAfterRemoving(armed->index, stored));
        if (cb_.endTransaction) cb_.endTransaction();
        justDeletedOnBegin_ = true;
        return false;
    }

    int bestIdx = -1;
    double bestDist = 1.0;
    for (size_t i = 0; i < original.points.size(); ++i) {
        const double d = normDistanceSq(original.points[i], x, y, toleranceX, toleranceY);
        if (d <= 1.0 && (bestIdx < 0 || d < bestDist)) {
            bestIdx = static_cast<int>(i);
            bestDist = d;
        }
    }

    ToneCurveShape initial = original;
    int index = -1;
    bool hitExistingNode = false;
    bool hitExistingInterior = false;
    if (bestIdx >= 0) {
        index = bestIdx;
        hitExistingNode = true;
        hitExistingInterior = !convertedLegacy && original.isInterior(bestIdx);
    } else {
        const double clampedX = std::clamp(x, 0.0, 1.0);
        const double curveY = convertedLegacy
            ? evaluateSinglePointCurveY(rawOriginal, clampedX, legacyPct, cb_.isHdr)
            : evaluateSinglePointCurveY(original, clampedX, 0.0, cb_.isHdr);
        int insertedIdx = -1;
        initial = original.inserting(clampedX, curveY, &insertedIdx);
        if (initial == original || insertedIdx < 0) {
            return false;
        }
        index = insertedIdx;
    }

    const ToneCurvePoint startPt = initial.points[static_cast<size_t>(index)];
    // 旧 S 曲线命中 5 个节点之一且未移动前：不换算、不记撤销。
    if (convertedLegacy && hitExistingNode) {
        Drag d{};
        d.rawOriginal = rawOriginal;
        d.initial = initial;
        d.index = index;
        d.startX = x;
        d.startY = y;
        d.anchorPoint = startPt;
        d.anchorPointerX = x;
        d.anchorPointerY = y;
        d.lastPointerX = x;
        d.lastPointerY = y;
        d.latestPoint = startPt;
        d.startTime = timestamp;
        d.isFine = fine;
        d.pendingLegacyMaterialization = true;
        d.transactionBegun = false;
        active_ = d;
        return true;
    }

    if (hitExistingNode && !convertedLegacy) {
        // 命中现有控制点时先选中，等真正发生移动再开启撤销事务，避免纯点击选中触发多余渲染。
        if (cb_.selectPoint) cb_.selectPoint(index);
        Drag d{};
        d.rawOriginal = rawOriginal;
        d.initial = initial;
        d.index = index;
        d.startX = x;
        d.startY = y;
        d.anchorPoint = startPt;
        d.anchorPointerX = x;
        d.anchorPointerY = y;
        d.lastPointerX = x;
        d.lastPointerY = y;
        d.latestPoint = startPt;
        d.startTime = timestamp;
        d.isFine = fine;
        d.hitExistingInterior = hitExistingInterior;
        d.transactionBegun = false;
        active_ = d;
        return true;
    }

    if (cb_.beginTransaction && !cb_.beginTransaction()) {
        if (cb_.cancelTransaction) cb_.cancelTransaction();
        return false;
    }
    if (convertedLegacy && cb_.clearLegacy) {
        cb_.clearLegacy();
    }
    if (cb_.selectPoint) cb_.selectPoint(index);
    Drag d{};
    d.rawOriginal = rawOriginal;
    d.initial = initial;
    d.index = index;
    d.startX = x;
    d.startY = y;
    d.anchorPoint = startPt;
    d.anchorPointerX = x;
    d.anchorPointerY = y;
    d.lastPointerX = x;
    d.lastPointerY = y;
    d.latestPoint = startPt;
    d.startTime = timestamp;
    d.isFine = fine;
    d.transactionBegun = true;
    active_ = d;
    if (initial != rawOriginal && cb_.changeShape) {
        cb_.changeShape(initial, true);
    }
    return true;
}

void ToneCurvePointSession::move(double x, double y, std::optional<bool> fine) {
    if (!active_.has_value()) return;
    Drag& drag = *active_;
    if (fine.has_value() && drag.isFine != *fine) {
        if (!drag.removedByDragOut) {
            drag.anchorPoint = drag.latestPoint;
            drag.anchorPointerX = drag.lastPointerX;
            drag.anchorPointerY = drag.lastPointerY;
        }
        drag.isFine = *fine;
    }
    drag.lastPointerX = x;
    drag.lastPointerY = y;
    if (std::hypot(x - drag.startX, y - drag.startY) > kSignificantMoveThreshold) {
        drag.movedSignificantly = true;
    }

    if (!drag.transactionBegun) {
        if (x == drag.startX && y == drag.startY) {
            return;
        }
        if (cb_.beginTransaction && !cb_.beginTransaction()) {
            active_.reset();
            if (cb_.cancelTransaction) cb_.cancelTransaction();
            return;
        }
        if (drag.pendingLegacyMaterialization) {
            if (cb_.clearLegacy) cb_.clearLegacy();
            if (cb_.selectPoint) cb_.selectPoint(drag.index);
            drag.pendingLegacyMaterialization = false;
        }
        drag.transactionBegun = true;
    }

    if (drag.initial.isInterior(drag.index) && isOutsideDeleteBounds(x, y)) {
        const ToneCurveShape removed = drag.initial.removing(drag.index);
        const ToneCurveShape stored = collapseIdentityTwoPointShape(removed, false);
        drag.removedByDragOut = true;
        if (cb_.selectPoint) cb_.selectPoint(selectionAfterRemoving(drag.index, stored));
        if (cb_.changeShape) cb_.changeShape(stored, true);
        return;
    }

    const bool wasRemoved = drag.removedByDragOut;
    drag.removedByDragOut = false;
    const double targetX = drag.anchorPoint.x + (x - drag.anchorPointerX) * drag.scale();
    const double targetY = drag.anchorPoint.y + (y - drag.anchorPointerY) * drag.scale();
    const ToneCurveShape moved = drag.initial.moving(drag.index, targetX, targetY);
    drag.latestPoint = moved.points[static_cast<size_t>(drag.index)];
    if (wasRemoved && cb_.selectPoint) {
        cb_.selectPoint(drag.index);
    }
    if (cb_.changeShape) {
        cb_.changeShape(collapseIdentityTwoPointShape(moved, false), true);
    }
}

void ToneCurvePointSession::end() {
    if (!active_.has_value()) return;
    const Drag drag = *active_;
    active_.reset();

    if (drag.hitExistingInterior && !drag.movedSignificantly && !drag.removedByDragOut) {
        armedDelete_ = ArmedDelete{cb_.scope, drag.index, drag.latestPoint, drag.startTime};
    } else {
        armedDelete_.reset();
    }
    if (drag.transactionBegun && cb_.endTransaction) {
        cb_.endTransaction();
    }
}

void ToneCurvePointSession::cancel() {
    armedDelete_.reset();
    if (!active_.has_value()) return;
    const Drag drag = *active_;
    active_.reset();
    if (drag.transactionBegun && cb_.cancelTransaction) {
        cb_.cancelTransaction();
    }
}

void ToneCurvePointSession::abortWithoutRollback() noexcept {
    armedDelete_.reset();
    active_.reset();
}

bool ToneCurvePointSession::removePoint(int index) {
    cancel();
    armedDelete_.reset();
    if (!cb_.readShape || (cb_.isEnabled && !cb_.isEnabled()) || (cb_.prepare && !cb_.prepare())) {
        return false;
    }
    const ToneCurveShape original = cb_.readShape();
    if (original.mode != ToneCurveMode::Custom || !original.isInterior(index)) {
        return false;
    }
    const ToneCurveShape removed = original.removing(index);
    if (removed == original || (cb_.beginTransaction && !cb_.beginTransaction())) {
        if (cb_.cancelTransaction) cb_.cancelTransaction();
        return false;
    }
    const ToneCurveShape stored = collapseIdentityTwoPointShape(removed, false);
    if (cb_.changeShape) cb_.changeShape(stored, false);
    if (cb_.selectPoint) cb_.selectPoint(selectionAfterRemoving(index, stored));
    if (cb_.endTransaction) cb_.endTransaction();
    return true;
}

bool ToneCurvePointSession::key(double horizontal, double vertical, bool coarse, bool remove) {
    armedDelete_.reset();
    if (active_.has_value() || !cb_.readShape || !cb_.readSelected ||
        (cb_.isEnabled && !cb_.isEnabled()) || (cb_.prepare && !cb_.prepare())) {
        return false;
    }
    const int selected = cb_.readSelected();
    if (selected < 0) return false;

    const ToneCurveShape rawOriginal = cb_.readShape();
    const double legacyPct = (cb_.allowLegacyConversion && cb_.readLegacyPercent) ? cb_.readLegacyPercent() : 0.0;
    ToneCurveShape original = rawOriginal;
    if (rawOriginal.mode == ToneCurveMode::Legacy) {
        if (std::abs(legacyPct) > 1e-6) return false;
        original = ToneCurveShape::identityCustom();
    }
    if (original.mode != ToneCurveMode::Custom ||
        selected >= static_cast<int>(original.points.size())) {
        return false;
    }

    if (remove) {
        if (!original.isInterior(selected)) return false;
    } else if (horizontal == 0.0 && vertical == 0.0) {
        return false;
    }

    const ToneCurvePoint pt = original.points[static_cast<size_t>(selected)];
    const double step = coarse ? kCoarseKeyStep : kNormalKeyStep;
    const ToneCurveShape next = remove
        ? original.removing(selected)
        : original.moving(selected, pt.x + horizontal * step, pt.y + vertical * step);
    if (next == original || (cb_.beginTransaction && !cb_.beginTransaction())) {
        return false;
    }
    const ToneCurveShape stored = collapseIdentityTwoPointShape(next, false);
    if (cb_.changeShape) cb_.changeShape(stored, false);
    if (remove && cb_.selectPoint) {
        cb_.selectPoint(selectionAfterRemoving(selected, stored));
    } else if (stored.isIdentity() && stored.points.size() <= 2u && cb_.selectPoint) {
        cb_.selectPoint(-1);
    }
    if (cb_.endTransaction) cb_.endTransaction();
    return true;
}

}  // namespace rawlab
