#include "ToneCurveController.h"
#include "ParameterInputGuard.h"
#include "../../Agent/AgentController.h"
#include "../DevelopController.h"
#include "../LocalizedText.h"

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

ToneCurveTab clampTab(int tab) noexcept {
    switch (tab) {
        case 0: return ToneCurveTab::Parametric;
        case 2: return ToneCurveTab::Red;
        case 3: return ToneCurveTab::Green;
        case 4: return ToneCurveTab::Blue;
        case 1:
        default: return ToneCurveTab::PointRgb;
    }
}

}  // namespace

ToneCurveController::ToneCurveController(DevelopController* owner)
    : QObject(owner), owner_(owner) {
    if (!owner_) return;
    connect(owner_, &DevelopController::photoStateChanged, this, &ToneCurveController::onPhotoSwitched);
    connect(owner_, &DevelopController::adjustmentsChanged, this, &ToneCurveController::onAdjustmentsUpdated);
    if (owner_->agent()) {
        connect(owner_->agent(), &AgentController::stateChanged, this, [this] {
            if (owner_->agent() && owner_->agent()->takeoverLocked()) {
                cancelActiveDrag();
            }
            emit curveStateChanged();
            emit coordinateStateChanged();
        });
    }
}

bool ToneCurveController::canMutate() const noexcept {
    if (!owner_ || !owner_->hasPhoto()) return false;
    if (owner_->agent() && owner_->agent()->takeoverLocked()) return false;
    if (owner_->editingBlockedByIdentityDecision()) return false;
    return true;
}

bool ToneCurveController::hasActiveLegacySCurveOnRgb() const noexcept {
    if (!owner_) return false;
    const auto& params = owner_->darkroomState().params;
    return params.toneCurve.master.mode == ToneCurveMode::Legacy &&
           std::abs(static_cast<double>(params.sCurve) * 100.0) > 1e-6;
}

double ToneCurveController::effectiveLegacyPercentForActiveTab() const noexcept {
    if (!owner_) return 0.0;
    if (activeTab_ == ToneCurveTab::PointRgb || activeTab_ == ToneCurveTab::Parametric) {
        return static_cast<double>(owner_->darkroomState().params.sCurve) * 100.0;
    }
    return 0.0;
}

ToneCurveShape ToneCurveController::activeShape() const {
    if (!owner_) return ToneCurveShape::legacy();
    return owner_->darkroomState().params.toneCurve.shape(tabToChannel(activeTab_));
}

ToneCurveParametricState ToneCurveController::parametricState() const noexcept {
    return owner_ ? owner_->darkroomState().params.toneCurve.parametric : ToneCurveParametricState{};
}

const std::vector<ToneCurvePoint>& ToneCurveController::cachedActiveDisplayCurve() const {
    if (!sampleCacheValid_) {
        const ToneCurveState tc = owner_ ? owner_->darkroomState().params.toneCurve : ToneCurveState{};
        sampleCache_ = sampleDisplayToneCurve(
            tc,
            tabToChannel(activeTab_),
            isParametric(),
            effectiveLegacyPercentForActiveTab(),
            false,
            257
        );
        sampleCacheValid_ = true;
    }
    return sampleCache_;
}

int ToneCurveController::effectiveSelectedPoint() const noexcept {
    if (isParametric() || selectedPoint_ < 0) return -1;
    if (activeTab_ == ToneCurveTab::PointRgb && hasActiveLegacySCurveOnRgb()) return -1;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    if (selectedPoint_ >= static_cast<int>(display.points.size())) return -1;
    return selectedPoint_;
}

bool ToneCurveController::isTabModified(int tab) const noexcept {
    if (!owner_) return false;
    const auto& params = owner_->darkroomState().params;
    const auto& tc = params.toneCurve;
    switch (clampTab(tab)) {
        case ToneCurveTab::Parametric:
            return !tc.parametric.isDefault();
        case ToneCurveTab::PointRgb:
            return !tc.master.isIdentity() || hasActiveLegacySCurveOnRgb();
        case ToneCurveTab::Red:
            return !tc.red.isIdentity();
        case ToneCurveTab::Green:
            return !tc.green.isIdentity();
        case ToneCurveTab::Blue:
            return !tc.blue.isIdentity();
    }
    return false;
}

bool ToneCurveController::anyCurveModified() const noexcept {
    if (!owner_) return false;
    const auto& tc = owner_->darkroomState().params.toneCurve;
    return isTabModified(0) || isTabModified(1) || isTabModified(2) ||
           isTabModified(3) || isTabModified(4) || !tc.areChannelsDefault() ||
           tc.applyToLuminosity;
}

bool ToneCurveController::canResetParametricBands() const noexcept {
    return owner_ && !owner_->darkroomState().params.toneCurve.parametric.isIdentity();
}

bool ToneCurveController::canResetParametricSplits() const noexcept {
    return owner_ && !areParametricSplitsDefault(owner_->darkroomState().params.toneCurve.parametric);
}

int ToneCurveController::pointPreset() const noexcept {
    if (!owner_) return static_cast<int>(ToneCurvePointPreset::Linear);
    const auto& params = owner_->darkroomState().params;
    const auto preset = detectToneCurvePointPreset(
        params.toneCurve.master,
        static_cast<double>(params.sCurve) * 100.0
    );
    return static_cast<int>(preset);
}

bool ToneCurveController::canEditCoordinates() const noexcept {
    return canMutate() && !isParametric() && effectiveSelectedPoint() >= 0;
}

int ToneCurveController::selectedInputByte() const noexcept {
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return 0;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    return normToSdrByte(display.points[static_cast<size_t>(idx)].x);
}

int ToneCurveController::selectedOutputByte() const noexcept {
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return 0;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    return normToSdrByte(display.points[static_cast<size_t>(idx)].y);
}

int ToneCurveController::defaultInputByte() const noexcept {
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return 0;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    if (idx == 0) return 0;
    if (idx == static_cast<int>(display.points.size()) - 1) return 255;
    return normToSdrByte(display.points[static_cast<size_t>(idx)].x);
}

int ToneCurveController::defaultOutputByte() const noexcept {
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return 0;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    return normToSdrByte(display.points[static_cast<size_t>(idx)].x);
}

QString ToneCurveController::hoverInputText() const {
    if (!hasHover_ || !std::isfinite(hoverX_)) return QStringLiteral("—");
    return QString::number(normToSdrByte(std::clamp(hoverX_, 0.0, 1.0)));
}

QString ToneCurveController::hoverOutputText() const {
    if (!hasHover_ || !std::isfinite(hoverX_)) return QStringLiteral("—");
    const double clampedX = std::clamp(hoverX_, 0.0, 1.0);
    const double y = interpolateSampledCurveY(cachedActiveDisplayCurve(), clampedX);
    return QString::number(normToSdrByte(y));
}

QString ToneCurveController::parametricReadoutLabel() const {
    if (activeBand_ >= 0 && activeBand_ <= 3) {
        switch (static_cast<ToneCurveParametricBand>(activeBand_)) {
            case ToneCurveParametricBand::Shadows: return localizedText(QStringLiteral("阴影"));
            case ToneCurveParametricBand::Darks: return localizedText(QStringLiteral("暗部"));
            case ToneCurveParametricBand::Lights: return localizedText(QStringLiteral("亮部"));
            case ToneCurveParametricBand::Highlights: return localizedText(QStringLiteral("高光"));
        }
    }
    if (selectedSplit_ >= 0 && selectedSplit_ <= 2) {
        switch (static_cast<ToneCurveParametricSplit>(selectedSplit_)) {
            case ToneCurveParametricSplit::Shadow: return localizedText(QStringLiteral("阴影拆分"));
            case ToneCurveParametricSplit::Midtone: return localizedText(QStringLiteral("中间调拆分"));
            case ToneCurveParametricSplit::Highlight: return localizedText(QStringLiteral("高光拆分"));
        }
    }
    return localizedText(QStringLiteral("参数曲线"));
}

QString ToneCurveController::parametricReadoutValue() const {
    const ToneCurveParametricState param = parametricState();
    if (activeBand_ >= 0 && activeBand_ <= 3) {
        const double val = parametricBandValue(param, static_cast<ToneCurveParametricBand>(activeBand_));
        const long rounded = std::lround(val);
        if (rounded > 0) return QStringLiteral("+") + QString::number(rounded);
        return QString::number(rounded);
    }
    if (selectedSplit_ >= 0 && selectedSplit_ <= 2) {
        const double splitVal = parametricSplitValue(param, static_cast<ToneCurveParametricSplit>(selectedSplit_));
        return QString::number(std::lround(splitVal * 100.0)) + QStringLiteral("%");
    }
    return QStringLiteral("—");
}

bool ToneCurveController::parametricReadoutActive() const noexcept {
    return (activeBand_ >= 0 && activeBand_ <= 3) || (selectedSplit_ >= 0 && selectedSplit_ <= 2);
}

bool ToneCurveController::parametricReadoutAccent() const noexcept {
    if (activeBand_ < 0 || activeBand_ > 3) return false;
    const double val = parametricBandValue(parametricState(), static_cast<ToneCurveParametricBand>(activeBand_));
    return std::lround(val) != 0;
}

QString ToneCurveController::tabTitle(int tab) const {
    switch (clampTab(tab)) {
        case ToneCurveTab::Parametric: return localizedText(QStringLiteral("参数曲线"));
        case ToneCurveTab::PointRgb: return localizedText(QStringLiteral("点曲线"));
        case ToneCurveTab::Red: return localizedText(QStringLiteral("红"));
        case ToneCurveTab::Green: return localizedText(QStringLiteral("绿"));
        case ToneCurveTab::Blue: return localizedText(QStringLiteral("蓝"));
    }
    return localizedText(QStringLiteral("点曲线"));
}

QString ToneCurveController::tabAccessibleStatus(int tab) const {
    return localizedText(isTabModified(tab) ? QStringLiteral("已调整") : QStringLiteral("未调整"));
}

QString ToneCurveController::canvasAccessibleName() const {
    if (isParametric()) return localizedText(QStringLiteral("参数曲线"));
    if (activeTab_ == ToneCurveTab::PointRgb) return localizedText(QStringLiteral("曲线"));
    return localizedText(QStringLiteral("曲线")) + QStringLiteral(" · ") + tabTitle(activeTab());
}

QString ToneCurveController::canvasAccessibleDescription() const {
    QString stateText;
    if (isParametric()) {
        stateText = localizedText(parametricState().isDefault() ? QStringLiteral("未调整") : QStringLiteral("已调整"));
    } else if (activeTab_ == ToneCurveTab::PointRgb && hasActiveLegacySCurveOnRgb()) {
        stateText = localizedText(QStringLiteral("已调整"));
    } else {
        const ToneCurveShape raw = activeShape();
        const int count = (raw.mode == ToneCurveMode::Custom) ? static_cast<int>(raw.points.size()) : 2;
        stateText = localizedCount(QStringLiteral("多点曲线（{0} 个控制点）"), count);
    }
    return stateText + QStringLiteral(" — ") + canvasTooltipText();
}

QString ToneCurveController::canvasTooltipText() const {
    if (isParametric()) {
        return localizedText(QStringLiteral("在画布内上下拖动调节对应明暗段；拖动底边三角调节分割位置，双击三角复位。"));
    }
    return localizedText(QStringLiteral("点击曲线添加或拖动控制点；按住 Shift 慢速微调；按 Ctrl+左右方向键切换控制点；双击、拖出画布或按 Delete 删除控制点。"));
}

void ToneCurveController::selectTab(int tab) {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    const ToneCurveTab next = clampTab(tab);
    if (next == activeTab_ && selectedPoint_ < 0 && selectedSplit_ < 0) {
        return;
    }
    activeTab_ = next;
    selectedPoint_ = -1;
    selectedSplit_ = -1;
    hasHover_ = false;
    hoverX_ = 0.0;
    activeBand_ = -1;
    invalidateSampleCache();
    if (owner_) {
        owner_->setActiveToneCurveChannel(static_cast<int>(tabToChannel(activeTab_)));
    }
    emit uiStateChanged();
    emit hoverChanged();
    emit curveStateChanged();
    emit coordinateStateChanged();
    emit readoutChanged();
}

void ToneCurveController::applyPointPreset(int preset) {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    if (!canMutate()) return;
    if (preset < 0 || preset > 2) return;
    const auto targetPreset = static_cast<ToneCurvePointPreset>(preset);
    const ToneCurveShape targetShape = toneCurvePresetShape(targetPreset);
    const auto& curParams = owner_->darkroomState().params;
    if (curParams.toneCurve.master == targetShape && std::abs(curParams.sCurve) <= 1e-6f) {
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("点曲线"), {}, false);
    owner_->state_.params.sCurve = 0.0f;
    owner_->state_.params.toneCurve.master = targetShape;
    selectedPoint_ = -1;
    invalidateSampleCache();
    owner_->commitCurveOrColorChange(false);
    emit uiStateChanged();
    emit coordinateStateChanged();
}

void ToneCurveController::resetActiveTab() {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    if (!canMutate() || !isTabModified(activeTab())) return;
    switch (activeTab_) {
        case ToneCurveTab::Parametric:
            selectedSplit_ = -1;
            activeBand_ = -1;
            owner_->resetParametricCurve();
            break;
        case ToneCurveTab::PointRgb:
            selectedPoint_ = -1;
            owner_->recordHistoryBefore(QStringLiteral("重置这条曲线"), {}, false);
            owner_->state_.params.sCurve = 0.0f;
            owner_->state_.params.toneCurve.master = ToneCurveShape::legacy();
            invalidateSampleCache();
            owner_->commitCurveOrColorChange(false);
            break;
        case ToneCurveTab::Red:
        case ToneCurveTab::Green:
        case ToneCurveTab::Blue:
            selectedPoint_ = -1;
            owner_->resetToneCurveChannel(static_cast<int>(tabToChannel(activeTab_)));
            break;
    }
    emit uiStateChanged();
    emit coordinateStateChanged();
    emit readoutChanged();
}

void ToneCurveController::resetAllCurves() {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    if (!canMutate() || !anyCurveModified()) return;
    selectedPoint_ = -1;
    selectedSplit_ = -1;
    activeBand_ = -1;
    invalidateSampleCache();
    owner_->resetToneCurveAll();
    emit uiStateChanged();
    emit coordinateStateChanged();
    emit readoutChanged();
}

void ToneCurveController::resetParametricBands() {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    if (!canMutate() || !canResetParametricBands()) return;
    owner_->recordHistoryBefore(QStringLiteral("重置四段"), {}, false);
    owner_->state_.params.toneCurve.parametric =
        resettingParametricBands(owner_->state_.params.toneCurve.parametric);
    invalidateSampleCache();
    owner_->commitCurveOrColorChange(false);
    emit readoutChanged();
}

void ToneCurveController::resetParametricSplits() {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    if (!canMutate() || !canResetParametricSplits()) return;
    selectedSplit_ = -1;
    owner_->recordHistoryBefore(QStringLiteral("重置分割点"), {}, false);
    owner_->state_.params.toneCurve.parametric =
        resettingParametricSplits(owner_->state_.params.toneCurve.parametric);
    invalidateSampleCache();
    owner_->commitCurveOrColorChange(false);
    emit uiStateChanged();
    emit readoutChanged();
}

void ToneCurveController::setSelectedInputByte(int value) {
    if (!canEditCoordinates()) return;
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return;
    const ToneCurveChannel ch = tabToChannel(activeTab_);
    const ToneCurveShape raw = owner_->state_.params.toneCurve.shape(ch);
    const ToneCurveShape base = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    const ToneCurvePoint pt = base.points[static_cast<size_t>(idx)];
    const ToneCurveShape moved = base.moving(idx, sdrByteToNorm(std::clamp(value, 0, 255)), pt.y);
    const ToneCurveShape stored = collapseIdentityTwoPointShape(moved, false);
    if (stored == raw) {
        emit coordinateStateChanged();
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("色调曲线"), {}, false);
    owner_->state_.params.toneCurve.shapeMut(ch) = stored;
    if (ch == ToneCurveChannel::Rgb) {
        owner_->state_.params.sCurve = 0.0f;
    }
    if (stored.isIdentity() && stored.points.size() <= 2u) {
        selectedPoint_ = -1;
    }
    invalidateSampleCache();
    owner_->commitCurveOrColorChange(false);
    emit uiStateChanged();
    emit coordinateStateChanged();
}

void ToneCurveController::setSelectedOutputByte(int value) {
    if (!canEditCoordinates()) return;
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return;
    const ToneCurveChannel ch = tabToChannel(activeTab_);
    const ToneCurveShape raw = owner_->state_.params.toneCurve.shape(ch);
    const ToneCurveShape base = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    const ToneCurvePoint pt = base.points[static_cast<size_t>(idx)];
    const ToneCurveShape moved = base.moving(idx, pt.x, sdrByteToNorm(std::clamp(value, 0, 255)));
    const ToneCurveShape stored = collapseIdentityTwoPointShape(moved, false);
    if (stored == raw) {
        emit coordinateStateChanged();
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("色调曲线"), {}, false);
    owner_->state_.params.toneCurve.shapeMut(ch) = stored;
    if (ch == ToneCurveChannel::Rgb) {
        owner_->state_.params.sCurve = 0.0f;
    }
    if (stored.isIdentity() && stored.points.size() <= 2u) {
        selectedPoint_ = -1;
    }
    invalidateSampleCache();
    owner_->commitCurveOrColorChange(false);
    emit uiStateChanged();
    emit coordinateStateChanged();
}

bool ToneCurveController::deletePointAt(int index) {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    if (!canMutate() || isParametric()) return false;
    const ToneCurveChannel ch = tabToChannel(activeTab_);
    const ToneCurveShape raw = owner_->state_.params.toneCurve.shape(ch);
    if (raw.mode != ToneCurveMode::Custom || !raw.isInterior(index)) return false;
    const ToneCurveShape removed = raw.removing(index);
    if (removed == raw) return false;
    const ToneCurveShape stored = collapseIdentityTwoPointShape(removed, false);
    owner_->recordHistoryBefore(QStringLiteral("删除控制点"), {}, false);
    owner_->state_.params.toneCurve.shapeMut(ch) = stored;
    selectedPoint_ = ToneCurvePointSession::selectionAfterRemoving(index, stored);
    invalidateSampleCache();
    owner_->commitCurveOrColorChange(false);
    emit uiStateChanged();
    emit coordinateStateChanged();
    return true;
}

bool ToneCurveController::cancelActiveDrag() {
    if (dragCanceller_) {
        return dragCanceller_();
    }
    return false;
}

void ToneCurveController::setSelectedPointFromCanvas(int index) {
    const int normalized = (index >= 0) ? index : -1;
    if (selectedPoint_ == normalized) return;
    selectedPoint_ = normalized;
    emit uiStateChanged();
    emit coordinateStateChanged();
}

void ToneCurveController::setSelectedSplitFromCanvas(int split) {
    const int normalized = (split >= 0 && split <= 2) ? split : -1;
    if (selectedSplit_ == normalized) return;
    selectedSplit_ = normalized;
    emit uiStateChanged();
    emit readoutChanged();
}

void ToneCurveController::setHoverXFromCanvas(std::optional<double> normX) {
    const bool nextHas = normX.has_value() && std::isfinite(*normX);
    const double nextX = nextHas ? std::clamp(*normX, 0.0, 1.0) : 0.0;
    if (hasHover_ == nextHas && (!nextHas || std::abs(hoverX_ - nextX) < 1e-9)) {
        return;
    }
    hasHover_ = nextHas;
    hoverX_ = nextX;
    emit hoverChanged();
}

void ToneCurveController::setActiveBandFromCanvas(int band) {
    const int normalized = (band >= 0 && band <= 3) ? band : -1;
    if (activeBand_ == normalized) return;
    activeBand_ = normalized;
    emit hoverChanged();
    emit readoutChanged();
}

bool ToneCurveController::stepKeyboardSelection(int delta) {
    if (!canMutate() || delta == 0) return false;
    ParameterInputGuard::commitPendingInputs();
    if (isParametric()) {
        int next = selectedSplit_;
        if (next < 0) {
            next = (delta > 0) ? 0 : 2;
        } else {
            next = (next + (delta > 0 ? 1 : 2)) % 3;
        }
        setSelectedSplitFromCanvas(next);
        return true;
    }
    if (activeTab_ == ToneCurveTab::PointRgb && hasActiveLegacySCurveOnRgb()) {
        return false;
    }
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    const int count = static_cast<int>(display.points.size());
    if (count <= 0) return false;
    int next = effectiveSelectedPoint();
    if (next < 0) {
        next = (delta > 0) ? 0 : (count - 1);
    } else {
        next = (next + (delta > 0 ? 1 : (count - 1))) % count;
    }
    setSelectedPointFromCanvas(next);
    return true;
}

bool ToneCurveController::beginCanvasTransaction(const QString& labelKey) {
    if (!canMutate()) return false;
    if (owner_->saveTimer_.isActive()) owner_->enqueueAsyncSaveCurrent();
    generationBeforeDrag_ = owner_->editGeneration_;
    owner_->recordHistoryBefore(labelKey, QStringLiteral("curve.canvas"), true);
    return true;
}

void ToneCurveController::clearLegacyInTransaction() {
    if (!owner_) return;
    owner_->state_.params.sCurve = 0.0f;
}

void ToneCurveController::applyPointShapeInTransaction(const ToneCurveShape& nextShape, bool interactive) {
    if (!owner_) return;
    const ToneCurveChannel ch = tabToChannel(activeTab_);
    const bool hasLegacy = (ch == ToneCurveChannel::Rgb) &&
                           (std::abs(owner_->state_.params.sCurve) > 1e-8f);
    owner_->state_.params.toneCurve.shapeMut(ch) = collapseIdentityTwoPointShape(nextShape, hasLegacy);
    invalidateSampleCache();
    owner_->commitCurveOrColorChange(interactive);
}

void ToneCurveController::applyParametricInTransaction(const ToneCurveParametricState& nextParam, bool interactive) {
    if (!owner_) return;
    owner_->state_.params.toneCurve.parametric = nextParam.normalized();
    invalidateSampleCache();
    owner_->commitCurveOrColorChange(interactive);
}

void ToneCurveController::endCanvasTransaction() {
    if (!owner_) return;
    owner_->finishHistoryGesture(QStringLiteral("curve.canvas"));
    if (owner_->hasPhoto_) {
        owner_->scheduleRender(false);
        owner_->scheduleSave(false);
    }
}

void ToneCurveController::cancelCanvasTransaction() {
    if (!owner_) return;
    if (owner_->history_.cancelGesture(owner_->state_)) {
        invalidateSampleCache();
        owner_->dirtySave_ = owner_->lastCommittedGeneration_ != generationBeforeDrag_ ||
                             owner_->handledSaveEpoch_ != owner_->queuedSaveEpoch_;
        ++owner_->editGeneration_;
        if (!owner_->dirtySave_) owner_->lastCommittedGeneration_ = owner_->editGeneration_;
        owner_->finishHistoryGesture({});
        emit owner_->adjustmentsChanged();
        emit owner_->historyChanged();
        if (owner_->hasPhoto_) {
            owner_->scheduleRender(false);
        }
        if (!owner_->dirtySave_ && owner_->externalReloadBannerVisible_) {
            owner_->evaluateExternalEditsChange();
        }
    }
}

void ToneCurveController::onPhotoSwitched() {
    invalidateSampleCache();
    const auto& params = owner_->darkroomState().params;
    activeTab_ = preferredInitialToneCurveTab(
        params.toneCurve,
        static_cast<double>(params.sCurve) * 100.0
    );
    selectedPoint_ = -1;
    selectedSplit_ = -1;
    hasHover_ = false;
    hoverX_ = 0.0;
    activeBand_ = -1;
    owner_->setActiveToneCurveChannel(static_cast<int>(tabToChannel(activeTab_)));
    emit uiStateChanged();
    emit hoverChanged();
    emit curveStateChanged();
    emit coordinateStateChanged();
    emit readoutChanged();
}

void ToneCurveController::onAdjustmentsUpdated() {
    invalidateSampleCache();
    if (!isParametric()) {
        const ToneCurveShape raw = activeShape();
        if (raw.mode == ToneCurveMode::Legacy) {
            // 退回默认直线或未换算旧 S 曲线时，不保留旧选中点（除非正在用键盘调端点时，custom 才有端点移动）。
            if (hasActiveLegacySCurveOnRgb() || selectedPoint_ >= 2) {
                selectedPoint_ = -1;
            }
        } else if (selectedPoint_ >= static_cast<int>(raw.points.size())) {
            selectedPoint_ = -1;
        }
    }
    emit uiStateChanged();
    emit hoverChanged();
    emit curveStateChanged();
    emit coordinateStateChanged();
    emit readoutChanged();
}

}  // namespace rawlab
