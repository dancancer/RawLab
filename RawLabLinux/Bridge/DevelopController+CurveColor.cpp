#include "DevelopController.h"

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

ToneCurveChannel clampCurveChannel(int ch) noexcept {
    switch (ch) {
        case 1: return ToneCurveChannel::Red;
        case 2: return ToneCurveChannel::Green;
        case 3: return ToneCurveChannel::Blue;
        case 0:
        default: return ToneCurveChannel::Rgb;
    }
}

HslAxis clampHslAxis(int axis) noexcept {
    switch (axis) {
        case 1: return HslAxis::Saturation;
        case 2: return HslAxis::Lightness;
        case 0:
        default: return HslAxis::Hue;
    }
}

ColorGradingZone clampGradingZone(int zone) noexcept {
    switch (zone) {
        case 1: return ColorGradingZone::Midtones;
        case 2: return ColorGradingZone::Highlights;
        case 3: return ColorGradingZone::Global;
        case 0:
        default: return ColorGradingZone::Shadows;
    }
}

QVariantList arrayToVariantList(const std::array<float, 8>& arr) {
    QVariantList out;
    out.reserve(8);
    for (float v : arr) out.append(static_cast<double>(v));
    return out;
}

}  // namespace

void DevelopController::commitCurveOrColorChange(bool interactive) {
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (hasPhoto_) {
        scheduleRender(interactive);
        scheduleSave(interactive);
    }
}

QVariantList DevelopController::activeToneCurvePoints() const {
    const ToneCurveShape& sh = state_.params.toneCurve.shape(clampCurveChannel(activeToneCurveChannel_));
    if (sh.mode == ToneCurveMode::Custom) {
        return sh.toVariantPoints();
    }
    return ToneCurveShape::identityCustom().toVariantPoints();
}

void DevelopController::setActiveToneCurveChannel(int channel) {
    const int clamped = std::clamp(channel, 0, 3);
    if (clamped == activeToneCurveChannel_) return;
    activeToneCurveChannel_ = clamped;
    emit toneCurveUiChanged();
    emit adjustmentsChanged();
}

bool DevelopController::toneCurveChannelModified(int channel) const {
    return !state_.params.toneCurve.shape(clampCurveChannel(channel)).isDefault();
}

void DevelopController::setToneCurveChannelMode(int channel, bool custom) {
    const ToneCurveChannel ch = clampCurveChannel(channel);
    ToneCurveShape& target = state_.params.toneCurve.shapeMut(ch);
    const ToneCurveMode desired = custom ? ToneCurveMode::Custom : ToneCurveMode::Legacy;
    if (target.mode == desired) return;
    recordHistoryBefore(QStringLiteral("色调曲线"), {}, false);
    if (custom) {
        target = ToneCurveShape::identityCustom();
        if (ch == ToneCurveChannel::Rgb) {
            state_.params.sCurve = 0.0f;
        }
    } else {
        target = ToneCurveShape::legacy();
    }
    commitCurveOrColorChange(false);
}

int DevelopController::insertToneCurvePoint(int channel, double x, double y, bool interactive) {
    const ToneCurveChannel ch = clampCurveChannel(channel);
    const QString gKey = QStringLiteral("curve.point.%1").arg(static_cast<int>(ch));
    const ToneCurveShape& current = state_.params.toneCurve.shape(ch);
    int insertedIndex = -1;
    const ToneCurveShape next = current.inserting(x, y, &insertedIndex);
    if (next == current) {
        if (!interactive) finishHistoryGesture(gKey);
        return insertedIndex;
    }
    recordHistoryBefore(QStringLiteral("色调曲线"), gKey, interactive);
    state_.params.toneCurve.shapeMut(ch) = next;
    if (ch == ToneCurveChannel::Rgb) {
        state_.params.sCurve = 0.0f;
    }
    commitCurveOrColorChange(interactive);
    return insertedIndex;
}

void DevelopController::moveToneCurvePoint(int channel, int index, double x, double y, bool interactive) {
    const ToneCurveChannel ch = clampCurveChannel(channel);
    const QString gKey = QStringLiteral("curve.point.%1").arg(static_cast<int>(ch));
    const ToneCurveShape& current = state_.params.toneCurve.shape(ch);
    const ToneCurveShape base = (current.mode == ToneCurveMode::Custom) ? current : ToneCurveShape::identityCustom();
    const ToneCurveShape next = base.moving(index, x, y);
    if (next == current) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("色调曲线"), gKey, interactive);
    state_.params.toneCurve.shapeMut(ch) = next;
    if (ch == ToneCurveChannel::Rgb) {
        state_.params.sCurve = 0.0f;
    }
    commitCurveOrColorChange(interactive);
}

void DevelopController::removeToneCurvePoint(int channel, int index) {
    const ToneCurveChannel ch = clampCurveChannel(channel);
    const ToneCurveShape& current = state_.params.toneCurve.shape(ch);
    const ToneCurveShape next = current.removing(index);
    if (next == current) return;
    recordHistoryBefore(QStringLiteral("色调曲线"), {}, false);
    state_.params.toneCurve.shapeMut(ch) = next;
    commitCurveOrColorChange(false);
}

void DevelopController::setToneCurveApplyToLuminosity(bool enabled) {
    if (state_.params.toneCurve.applyToLuminosity == enabled) return;
    recordHistoryBefore(QStringLiteral("仅作用于明度"), {}, false);
    state_.params.toneCurve.applyToLuminosity = enabled;
    commitCurveOrColorChange(false);
}

void DevelopController::setParametricHighlights(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -100.0, 100.0));
    const QString gKey = QStringLiteral("curve.param.highlights");
    if (std::abs(clamped - state_.params.toneCurve.parametric.highlights) < 1e-4f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("参数曲线"), gKey, interactive);
    state_.params.toneCurve.parametric.highlights = clamped;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setParametricLights(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -100.0, 100.0));
    const QString gKey = QStringLiteral("curve.param.lights");
    if (std::abs(clamped - state_.params.toneCurve.parametric.lights) < 1e-4f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("参数曲线"), gKey, interactive);
    state_.params.toneCurve.parametric.lights = clamped;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setParametricDarks(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -100.0, 100.0));
    const QString gKey = QStringLiteral("curve.param.darks");
    if (std::abs(clamped - state_.params.toneCurve.parametric.darks) < 1e-4f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("参数曲线"), gKey, interactive);
    state_.params.toneCurve.parametric.darks = clamped;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setParametricShadows(double value, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -100.0, 100.0));
    const QString gKey = QStringLiteral("curve.param.shadows");
    if (std::abs(clamped - state_.params.toneCurve.parametric.shadows) < 1e-4f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("参数曲线"), gKey, interactive);
    state_.params.toneCurve.parametric.shadows = clamped;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setParametricSplitShadow(double value, bool interactive) {
    auto r4f = [](double v) noexcept { return std::round(static_cast<double>(static_cast<float>(v)) * 10000.0) / 10000.0; };
    const double mid = r4f(state_.params.toneCurve.parametric.splitMidtone);
    double clean = std::round(std::clamp(std::isfinite(value) ? value : 0.25, 0.05, std::min(0.45, std::max(0.05, mid - 0.02))) * 10000.0) / 10000.0;
    while (r4f(clean) + 0.02 > mid && clean > 0.05) clean = std::max(0.05, std::round((clean - 0.0001) * 10000.0) / 10000.0);
    const float clamped = static_cast<float>(clean);
    const QString gKey = QStringLiteral("curve.param.splitShadow");
    if (std::abs(clamped - state_.params.toneCurve.parametric.splitShadow) < 1e-5f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("参数曲线"), gKey, interactive);
    state_.params.toneCurve.parametric.splitShadow = clamped;
    state_.params.toneCurve.parametric = state_.params.toneCurve.parametric.normalized();
    commitCurveOrColorChange(interactive);
}

void DevelopController::setParametricSplitMidtone(double value, bool interactive) {
    auto r4f = [](double v) noexcept { return std::round(static_cast<double>(static_cast<float>(v)) * 10000.0) / 10000.0; };
    const double sh = r4f(state_.params.toneCurve.parametric.splitShadow);
    const double hiSplit = r4f(state_.params.toneCurve.parametric.splitHighlight);
    const double lo = std::max(0.25, sh + 0.02);
    const double hi = std::min(0.75, hiSplit - 0.02);
    double clean = std::round(std::clamp(std::isfinite(value) ? value : 0.50, lo, std::max(lo, hi)) * 10000.0) / 10000.0;
    while (sh + 0.02 > r4f(clean) && clean < 0.75) clean = std::min(0.75, std::round((clean + 0.0001) * 10000.0) / 10000.0);
    while (r4f(clean) + 0.02 > hiSplit && clean > 0.25) clean = std::max(0.25, std::round((clean - 0.0001) * 10000.0) / 10000.0);
    const float clamped = static_cast<float>(clean);
    const QString gKey = QStringLiteral("curve.param.splitMidtone");
    if (std::abs(clamped - state_.params.toneCurve.parametric.splitMidtone) < 1e-5f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("参数曲线"), gKey, interactive);
    state_.params.toneCurve.parametric.splitMidtone = clamped;
    state_.params.toneCurve.parametric = state_.params.toneCurve.parametric.normalized();
    commitCurveOrColorChange(interactive);
}

void DevelopController::setParametricSplitHighlight(double value, bool interactive) {
    auto r4f = [](double v) noexcept { return std::round(static_cast<double>(static_cast<float>(v)) * 10000.0) / 10000.0; };
    const double mid = r4f(state_.params.toneCurve.parametric.splitMidtone);
    const double lo = std::max(0.55, mid + 0.02);
    double clean = std::round(std::clamp(std::isfinite(value) ? value : 0.75, lo, 0.95) * 10000.0) / 10000.0;
    while (mid + 0.02 > r4f(clean) && clean < 0.95) clean = std::min(0.95, std::round((clean + 0.0001) * 10000.0) / 10000.0);
    const float clamped = static_cast<float>(clean);
    const QString gKey = QStringLiteral("curve.param.splitHighlight");
    if (std::abs(clamped - state_.params.toneCurve.parametric.splitHighlight) < 1e-5f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("参数曲线"), gKey, interactive);
    state_.params.toneCurve.parametric.splitHighlight = clamped;
    state_.params.toneCurve.parametric = state_.params.toneCurve.parametric.normalized();
    commitCurveOrColorChange(interactive);
}

void DevelopController::resetToneCurveChannel(int channel) {
    const ToneCurveChannel ch = clampCurveChannel(channel);
    if (state_.params.toneCurve.shape(ch).isDefault()) return;
    recordHistoryBefore(QStringLiteral("重置曲线"), {}, false);
    state_.params.toneCurve.shapeMut(ch) = ToneCurveShape::legacy();
    commitCurveOrColorChange(false);
}

void DevelopController::resetParametricCurve() {
    if (state_.params.toneCurve.parametric.isDefault()) return;
    recordHistoryBefore(QStringLiteral("重置参数曲线"), {}, false);
    state_.params.toneCurve.parametric = ToneCurveParametricState{};
    commitCurveOrColorChange(false);
}

void DevelopController::resetToneCurveAll() {
    if (state_.params.toneCurve.isDefault() && std::abs(state_.params.sCurve) <= 1e-6f) return;
    recordHistoryBefore(QStringLiteral("重置曲线"), {}, false);
    state_.params.toneCurve = ToneCurveState{};
    state_.params.sCurve = 0.0f;
    commitCurveOrColorChange(false);
}

QVariantList DevelopController::hslHueValues() const { return arrayToVariantList(state_.params.hsl.hue); }
QVariantList DevelopController::hslSaturationValues() const { return arrayToVariantList(state_.params.hsl.saturation); }
QVariantList DevelopController::hslLightnessValues() const { return arrayToVariantList(state_.params.hsl.lightness); }

double DevelopController::hslValue(int axis, int channel) const {
    return static_cast<double>(state_.params.hsl.value(clampHslAxis(axis), channel));
}

bool DevelopController::hslAxisModified(int axis) const {
    return !state_.params.hsl.isAxisDefault(clampHslAxis(axis));
}

bool DevelopController::hslChannelModified(int channel) const {
    return !state_.params.hsl.isChannelDefault(channel);
}

void DevelopController::setHslValue(int axis, int channel, double value, bool interactive) {
    if (channel < 0 || channel >= HslState::kChannelCount) return;
    const HslAxis ax = clampHslAxis(axis);
    const float clamped = static_cast<float>(std::clamp(std::isfinite(value) ? value : 0.0, -100.0, 100.0));
    const QString gKey = QStringLiteral("hsl.%1.%2").arg(static_cast<int>(ax)).arg(channel);
    if (std::abs(clamped - state_.params.hsl.value(ax, channel)) < 1e-4f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("混色器"), gKey, interactive);
    state_.params.hsl.setValue(ax, channel, clamped);
    commitCurveOrColorChange(interactive);
}

void DevelopController::resetHslAxis(int axis) {
    const HslAxis ax = clampHslAxis(axis);
    if (state_.params.hsl.isAxisDefault(ax)) return;
    recordHistoryBefore(QStringLiteral("重置 HSL"), {}, false);
    state_.params.hsl.resetAxis(ax);
    commitCurveOrColorChange(false);
}

void DevelopController::resetHslChannel(int channel) {
    if (state_.params.hsl.isChannelDefault(channel)) return;
    recordHistoryBefore(QStringLiteral("重置 HSL"), {}, false);
    state_.params.hsl.resetChannel(channel);
    commitCurveOrColorChange(false);
}

void DevelopController::resetHslAll() {
    if (state_.params.hsl.isDefault()) return;
    recordHistoryBefore(QStringLiteral("重置 HSL"), {}, false);
    state_.params.hsl = HslState{};
    commitCurveOrColorChange(false);
}

void DevelopController::setGradingWheel(int zone, double hue, double saturation, bool interactive) {
    const ColorGradingZone z = clampGradingZone(zone);
    const QString gKey = QStringLiteral("grading.wheel.%1").arg(static_cast<int>(z));
    ColorGradingWheelState next = state_.params.colorGrading.wheel(z);
    next.hue = static_cast<float>(hue);
    next.saturation = static_cast<float>(saturation);
    next = next.normalized();
    if (next == state_.params.colorGrading.wheel(z)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("色彩分级"), gKey, interactive);
    state_.params.colorGrading.wheelMut(z) = next;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setGradingWheelLuminance(int zone, double luminance, bool interactive) {
    const ColorGradingZone z = clampGradingZone(zone);
    const QString gKey = QStringLiteral("grading.lum.%1").arg(static_cast<int>(z));
    ColorGradingWheelState next = state_.params.colorGrading.wheel(z);
    next.luminance = static_cast<float>(luminance);
    next = next.normalized();
    if (next == state_.params.colorGrading.wheel(z)) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("色彩分级"), gKey, interactive);
    state_.params.colorGrading.wheelMut(z) = next;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setGradingBlending(double blending, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(blending) ? blending : 50.0, 0.0, 100.0));
    const QString gKey = QStringLiteral("grading.blending");
    if (std::abs(clamped - state_.params.colorGrading.blending) < 1e-4f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("混合"), gKey, interactive);
    state_.params.colorGrading.blending = clamped;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setGradingBalance(double balance, bool interactive) {
    const float clamped = static_cast<float>(std::clamp(std::isfinite(balance) ? balance : 0.0, -100.0, 100.0));
    const QString gKey = QStringLiteral("grading.balance");
    if (std::abs(clamped - state_.params.colorGrading.balance) < 1e-4f) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("平衡"), gKey, interactive);
    state_.params.colorGrading.balance = clamped;
    commitCurveOrColorChange(interactive);
}

void DevelopController::resetGradingWheel(int zone) {
    const ColorGradingZone z = clampGradingZone(zone);
    if (state_.params.colorGrading.wheel(z).isDefault()) return;
    recordHistoryBefore(QStringLiteral("重置色彩分级"), {}, false);
    state_.params.colorGrading.wheelMut(z) = ColorGradingWheelState{};
    commitCurveOrColorChange(false);
}

void DevelopController::resetColorGrading() {
    if (state_.params.colorGrading.isDefault()) return;
    recordHistoryBefore(QStringLiteral("重置色彩分级"), {}, false);
    state_.params.colorGrading = ColorGradingState{};
    commitCurveOrColorChange(false);
}

}  // namespace rawlab
