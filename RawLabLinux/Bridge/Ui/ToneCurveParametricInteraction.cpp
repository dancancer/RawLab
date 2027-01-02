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

double round4(double v) noexcept {
    const double r = std::round(v * 10000.0) / 10000.0;
    return r == 0.0 ? 0.0 : r;
}

double r4f(double v) noexcept {
    return round4(static_cast<double>(static_cast<float>(v)));
}

}  // namespace

double parametricNominalAmplitude(ToneCurveParametricBand band) noexcept {
    switch (band) {
        case ToneCurveParametricBand::Shadows:
        case ToneCurveParametricBand::Highlights:
            return 0.12;
        case ToneCurveParametricBand::Darks:
        case ToneCurveParametricBand::Lights:
        default:
            return 0.15;
    }
}

ToneCurveParametricBand parametricBandAt(const ToneCurveParametricState& param, double x) noexcept {
    if (x < static_cast<double>(param.splitShadow)) return ToneCurveParametricBand::Shadows;
    if (x < static_cast<double>(param.splitMidtone)) return ToneCurveParametricBand::Darks;
    if (x < static_cast<double>(param.splitHighlight)) return ToneCurveParametricBand::Lights;
    return ToneCurveParametricBand::Highlights;
}

std::pair<double, double> parametricBandInterval(
    const ToneCurveParametricState& param,
    ToneCurveParametricBand band
) noexcept {
    switch (band) {
        case ToneCurveParametricBand::Shadows:
            return {0.0, static_cast<double>(param.splitShadow)};
        case ToneCurveParametricBand::Darks:
            return {static_cast<double>(param.splitShadow), static_cast<double>(param.splitMidtone)};
        case ToneCurveParametricBand::Lights:
            return {static_cast<double>(param.splitMidtone), static_cast<double>(param.splitHighlight)};
        case ToneCurveParametricBand::Highlights:
        default:
            return {static_cast<double>(param.splitHighlight), 1.0};
    }
}

double parametricBandValue(const ToneCurveParametricState& param, ToneCurveParametricBand band) noexcept {
    switch (band) {
        case ToneCurveParametricBand::Shadows: return static_cast<double>(param.shadows);
        case ToneCurveParametricBand::Darks: return static_cast<double>(param.darks);
        case ToneCurveParametricBand::Lights: return static_cast<double>(param.lights);
        case ToneCurveParametricBand::Highlights:
        default: return static_cast<double>(param.highlights);
    }
}

ToneCurveParametricState settingParametricBand(
    const ToneCurveParametricState& param,
    ToneCurveParametricBand band,
    double value
) noexcept {
    if (!std::isfinite(value)) return param;
    const float clamped = static_cast<float>(std::clamp(value, -100.0, 100.0));
    ToneCurveParametricState copy = param;
    switch (band) {
        case ToneCurveParametricBand::Shadows: copy.shadows = clamped; break;
        case ToneCurveParametricBand::Darks: copy.darks = clamped; break;
        case ToneCurveParametricBand::Lights: copy.lights = clamped; break;
        case ToneCurveParametricBand::Highlights: copy.highlights = clamped; break;
    }
    return copy;
}

bool areParametricSplitsDefault(const ToneCurveParametricState& param) noexcept {
    return std::abs(param.splitShadow - ToneCurveParametricState::kSplitShadowDefault) < 1e-5f &&
           std::abs(param.splitMidtone - ToneCurveParametricState::kSplitMidtoneDefault) < 1e-5f &&
           std::abs(param.splitHighlight - ToneCurveParametricState::kSplitHighlightDefault) < 1e-5f;
}

double parametricSplitDefault(ToneCurveParametricSplit split) noexcept {
    switch (split) {
        case ToneCurveParametricSplit::Shadow: return 0.25;
        case ToneCurveParametricSplit::Midtone: return 0.50;
        case ToneCurveParametricSplit::Highlight:
        default: return 0.75;
    }
}

double parametricSplitValue(const ToneCurveParametricState& param, ToneCurveParametricSplit split) noexcept {
    switch (split) {
        case ToneCurveParametricSplit::Shadow: return static_cast<double>(param.splitShadow);
        case ToneCurveParametricSplit::Midtone: return static_cast<double>(param.splitMidtone);
        case ToneCurveParametricSplit::Highlight:
        default: return static_cast<double>(param.splitHighlight);
    }
}

std::pair<double, double> parametricAllowedSplitRange(
    const ToneCurveParametricState& param,
    ToneCurveParametricSplit split
) noexcept {
    constexpr double kGap = 0.02;
    switch (split) {
        case ToneCurveParametricSplit::Shadow: {
            const double hi = std::max(0.05, std::min(0.45, r4f(param.splitMidtone) - kGap));
            return {0.05, hi};
        }
        case ToneCurveParametricSplit::Midtone: {
            const double lo = std::min(0.75, std::max(0.25, r4f(param.splitShadow) + kGap));
            const double hi = std::max(lo, std::min(0.75, r4f(param.splitHighlight) - kGap));
            return {lo, hi};
        }
        case ToneCurveParametricSplit::Highlight:
        default: {
            const double lo = std::min(0.95, std::max(0.55, r4f(param.splitMidtone) + kGap));
            return {lo, 0.95};
        }
    }
}

ToneCurveParametricState settingParametricSplit(
    const ToneCurveParametricState& param,
    ToneCurveParametricSplit split,
    double value
) noexcept {
    if (!std::isfinite(value)) return param;
    const auto [lo, hi] = parametricAllowedSplitRange(param, split);
    double clean = round4(std::clamp(value, lo, hi));
    ToneCurveParametricState copy = param;
    switch (split) {
        case ToneCurveParametricSplit::Shadow: {
            const double mid = r4f(param.splitMidtone);
            while (r4f(clean) + 0.02 > mid && clean > 0.05) clean = std::max(0.05, round4(clean - 0.0001));
            copy.splitShadow = static_cast<float>(clean);
            break;
        }
        case ToneCurveParametricSplit::Midtone: {
            const double sh = r4f(param.splitShadow);
            const double hiSplit = r4f(param.splitHighlight);
            while (sh + 0.02 > r4f(clean) && clean < 0.75) clean = std::min(0.75, round4(clean + 0.0001));
            while (r4f(clean) + 0.02 > hiSplit && clean > 0.25) clean = std::max(0.25, round4(clean - 0.0001));
            copy.splitMidtone = static_cast<float>(clean);
            break;
        }
        case ToneCurveParametricSplit::Highlight: {
            const double mid = r4f(param.splitMidtone);
            while (mid + 0.02 > r4f(clean) && clean < 0.95) clean = std::min(0.95, round4(clean + 0.0001));
            copy.splitHighlight = static_cast<float>(clean);
            break;
        }
    }
    return copy.isValid() ? copy : param;
}

ToneCurveParametricState resettingParametricSplit(
    const ToneCurveParametricState& param,
    ToneCurveParametricSplit split
) noexcept {
    return settingParametricSplit(param, split, parametricSplitDefault(split));
}

ToneCurveParametricState resettingParametricBands(const ToneCurveParametricState& param) noexcept {
    ToneCurveParametricState copy = param;
    copy.highlights = 0.0f;
    copy.lights = 0.0f;
    copy.darks = 0.0f;
    copy.shadows = 0.0f;
    return copy;
}

ToneCurveParametricState resettingParametricSplits(const ToneCurveParametricState& param) noexcept {
    ToneCurveParametricState copy = param;
    copy.splitShadow = ToneCurveParametricState::kSplitShadowDefault;
    copy.splitMidtone = ToneCurveParametricState::kSplitMidtoneDefault;
    copy.splitHighlight = ToneCurveParametricState::kSplitHighlightDefault;
    return copy;
}

ToneCurveParametricSession::ToneCurveParametricSession(std::function<double()> clock)
    : clock_(clock ? std::move(clock) : std::function<double()>(defaultMonotonicClock)) {}

double ToneCurveParametricSession::nowSeconds() const noexcept {
    return clock_ ? clock_() : defaultMonotonicClock();
}

void ToneCurveParametricSession::configure(ToneCurveParametricCallbacks callbacks) {
    const bool scopeChanged = (!cb_.scope.isEmpty() && cb_.scope != callbacks.scope);
    const bool disabled = (callbacks.isEnabled && !callbacks.isEnabled());
    if (scopeChanged || disabled) {
        armedReset_.reset();
        cancel();
    }
    cb_ = std::move(callbacks);
}

void ToneCurveParametricSession::setFine(bool fine) noexcept {
    if (!active_.has_value() || active_->isFine == fine) return;
    active_->anchorValue = active_->latestValue;
    active_->anchorPointer = active_->isSplit ? active_->lastPointerX : active_->lastPointerY;
    active_->isFine = fine;
}

std::optional<ToneCurveParametricSplit> ToneCurveParametricSession::hitSplit(
    double x,
    double y,
    double toleranceX,
    double splitHitMaxY
) const noexcept {
    if (!cb_.readParametric || !std::isfinite(x) || !std::isfinite(y) ||
        toleranceX <= 0.0 || y > splitHitMaxY) {
        return std::nullopt;
    }
    const ToneCurveParametricState param = cb_.readParametric();
    constexpr ToneCurveParametricSplit kAll[3] = {
        ToneCurveParametricSplit::Shadow,
        ToneCurveParametricSplit::Midtone,
        ToneCurveParametricSplit::Highlight
    };
    std::optional<ToneCurveParametricSplit> best;
    double bestDist = toleranceX;
    for (ToneCurveParametricSplit sp : kAll) {
        const double d = std::abs(parametricSplitValue(param, sp) - x);
        if (d <= toleranceX && (!best.has_value() || d < bestDist)) {
            best = sp;
            bestDist = d;
        }
    }
    return best;
}

bool ToneCurveParametricSession::begin(
    double x,
    double y,
    double toleranceX,
    double splitHitMaxY,
    bool fine
) {
    justResetOnBegin_ = false;
    if (active_.has_value() || !cb_.readParametric || (cb_.isEnabled && !cb_.isEnabled()) ||
        !std::isfinite(x) || !std::isfinite(y) || toleranceX <= 0.0 ||
        (cb_.prepare && !cb_.prepare())) {
        return false;
    }

    const double timestamp = nowSeconds();
    const std::optional<ArmedSplitReset> armed = armedReset_;
    armedReset_.reset();
    const ToneCurveParametricState original = cb_.readParametric();

    if (const auto split = hitSplit(x, y, toleranceX, splitHitMaxY)) {
        if (armed.has_value() && armed->scope == cb_.scope && armed->split == *split &&
            timestamp >= armed->time && (timestamp - armed->time) <= kDoubleTapResetInterval) {
            const ToneCurveParametricState reset = resettingParametricSplit(original, *split);
            if (cb_.selectSplit) cb_.selectSplit(static_cast<int>(*split));
            if (reset != original) {
                if (cb_.beginTransaction && !cb_.beginTransaction()) {
                    if (cb_.cancelTransaction) cb_.cancelTransaction();
                    return false;
                }
                if (cb_.changeParametric) cb_.changeParametric(reset, false);
                if (cb_.endTransaction) cb_.endTransaction();
            }
            justResetOnBegin_ = true;
            return false;
        }
        if (cb_.selectSplit) cb_.selectSplit(static_cast<int>(*split));
        if (cb_.activeBandChanged) cb_.activeBandChanged(-1);
        const double startVal = parametricSplitValue(original, *split);
        Drag d{};
        d.initial = original;
        d.isSplit = true;
        d.split = *split;
        d.initialExactValue = startVal;
        d.startX = x;
        d.startY = y;
        d.anchorValue = startVal;
        d.anchorPointer = x;
        d.lastPointerX = x;
        d.lastPointerY = y;
        d.latestValue = startVal;
        d.startTime = timestamp;
        d.isFine = fine;
        d.transactionBegun = false;
        active_ = d;
        return true;
    }

    const double clampedX = std::clamp(x, 0.0, 1.0);
    const ToneCurveParametricBand band = parametricBandAt(original, clampedX);
    if (cb_.selectSplit) cb_.selectSplit(-1);
    if (cb_.activeBandChanged) cb_.activeBandChanged(static_cast<int>(band));
    const double startVal = parametricBandValue(original, band);
    Drag d{};
    d.initial = original;
    d.isSplit = false;
    d.band = band;
    d.initialExactValue = startVal;
    d.startX = x;
    d.startY = y;
    d.anchorValue = startVal;
    d.anchorPointer = y;
    d.lastPointerX = x;
    d.lastPointerY = y;
    d.latestValue = startVal;
    d.startTime = timestamp;
    d.isFine = fine;
    d.transactionBegun = false;
    active_ = d;
    return true;
}

void ToneCurveParametricSession::move(double x, double y, std::optional<bool> fine) {
    if (!active_.has_value()) return;
    Drag& drag = *active_;
    if (fine.has_value() && drag.isFine != *fine) {
        drag.anchorValue = drag.latestValue;
        drag.anchorPointer = drag.isSplit ? drag.lastPointerX : drag.lastPointerY;
        drag.isFine = *fine;
    }
    drag.lastPointerX = x;
    drag.lastPointerY = y;
    if (std::hypot(x - drag.startX, y - drag.startY) > kSignificantMoveThreshold) {
        drag.movedSignificantly = true;
    }

    if (!drag.transactionBegun) {
        if ((drag.isSplit && x == drag.startX) || (!drag.isSplit && y == drag.startY)) {
            return;
        }
        if (cb_.beginTransaction && !cb_.beginTransaction()) {
            active_.reset();
            if (cb_.activeBandChanged) cb_.activeBandChanged(-1);
            if (cb_.cancelTransaction) cb_.cancelTransaction();
            return;
        }
        drag.transactionBegun = true;
    }

    if (drag.isSplit) {
        const double deltaSplit = (x - drag.anchorPointer) * drag.scale();
        const ToneCurveParametricState next = settingParametricSplit(drag.initial, drag.split, drag.anchorValue + deltaSplit);
        drag.latestValue = parametricSplitValue(next, drag.split);
        if (cb_.changeParametric) cb_.changeParametric(next, true);
    } else {
        const double amp = parametricNominalAmplitude(drag.band);
        const double deltaBand = ((y - drag.anchorPointer) / amp) * 100.0 * drag.scale();
        const double clampedExact = std::clamp(drag.anchorValue + deltaBand, -100.0, 100.0);
        const ToneCurveParametricState next = settingParametricBand(drag.initial, drag.band, clampedExact);
        drag.latestValue = clampedExact;
        if (cb_.changeParametric) cb_.changeParametric(next, true);
    }
}

void ToneCurveParametricSession::end() {
    if (!active_.has_value()) return;
    const Drag drag = *active_;
    active_.reset();
    if (drag.isSplit && !drag.movedSignificantly) {
        armedReset_ = ArmedSplitReset{cb_.scope, drag.split, drag.startTime};
    } else {
        armedReset_.reset();
    }
    if (cb_.activeBandChanged) cb_.activeBandChanged(-1);
    if (drag.transactionBegun && cb_.endTransaction) {
        cb_.endTransaction();
    }
}

void ToneCurveParametricSession::cancel() {
    armedReset_.reset();
    if (!active_.has_value()) return;
    const Drag drag = *active_;
    active_.reset();
    if (cb_.activeBandChanged) cb_.activeBandChanged(-1);
    if (drag.transactionBegun && cb_.cancelTransaction) {
        cb_.cancelTransaction();
    }
}

void ToneCurveParametricSession::abortWithoutRollback() noexcept {
    armedReset_.reset();
    active_.reset();
    if (cb_.activeBandChanged) cb_.activeBandChanged(-1);
}

bool ToneCurveParametricSession::key(double horizontal, bool coarse) {
    armedReset_.reset();
    if (active_.has_value() || horizontal == 0.0 || !cb_.readParametric || !cb_.readSelectedSplit ||
        (cb_.isEnabled && !cb_.isEnabled()) || (cb_.prepare && !cb_.prepare())) {
        return false;
    }
    const int rawSplit = cb_.readSelectedSplit();
    if (rawSplit < 0 || rawSplit > 2) return false;
    const auto split = static_cast<ToneCurveParametricSplit>(rawSplit);
    const ToneCurveParametricState original = cb_.readParametric();
    const double step = coarse ? kCoarseSplitKeyStep : kNormalSplitKeyStep;
    const ToneCurveParametricState next = settingParametricSplit(
        original, split, parametricSplitValue(original, split) + horizontal * step
    );
    if (next == original || (cb_.beginTransaction && !cb_.beginTransaction())) {
        return false;
    }
    if (cb_.changeParametric) cb_.changeParametric(next, false);
    if (cb_.endTransaction) cb_.endTransaction();
    return true;
}

}  // namespace rawlab
