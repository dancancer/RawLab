#include "LocalMaskCurveController.h"
#include "ParameterInputGuard.h"
#include "../../Agent/AgentController.h"
#include "../DevelopController.h"
#include "../LocalTools/LocalToolsController.h"
#include "../LocalizedText.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

LocalMaskCurveController::LocalMaskCurveController(DevelopController* dev, LocalToolsController* tools)
    : QObject(tools), dev_(dev), tools_(tools) {
    if (!dev_ || !tools_) return;
    connect(tools_, &LocalToolsController::masksChanged, this, &LocalMaskCurveController::onMasksUpdated);
    connect(tools_, &LocalToolsController::uiStateChanged, this, &LocalMaskCurveController::onMasksUpdated);
    connect(dev_, &DevelopController::photoStateChanged, this, &LocalMaskCurveController::onLayerOrPhotoChanged);
    if (dev_->agent()) {
        connect(dev_->agent(), &AgentController::stateChanged, this, [this] {
            if (dev_->agent() && dev_->agent()->takeoverLocked()) {
                cancelActiveDrag();
            }
            emit curveStateChanged();
            emit coordinateStateChanged();
        });
    }
}

bool LocalMaskCurveController::canMutate() const noexcept {
    if (!dev_ || !tools_ || !dev_->hasPhoto()) return false;
    if (dev_->agent() && dev_->agent()->takeoverLocked()) return false;
    if (dev_->editingBlockedByIdentityDecision()) return false;
    return tools_->ensureValidLayer(tools_->selectedLayerIndex());
}

QString LocalMaskCurveController::currentScopeKey() const {
    if (!dev_ || !tools_ || !tools_->ensureValidLayer(tools_->selectedLayerIndex())) {
        return QStringLiteral("localMask.none");
    }
    const auto& layer = tools_->maskStack().layers[static_cast<size_t>(tools_->selectedLayerIndex())];
    return QStringLiteral("%1.localMask.%2").arg(dev_->currentPath(), QString::fromStdString(layer.id));
}

ToneCurveShape LocalMaskCurveController::activeShape() const {
    if (!tools_ || !tools_->ensureValidLayer(tools_->selectedLayerIndex())) {
        return ToneCurveShape::legacy();
    }
    return tools_->maskStack().layers[static_cast<size_t>(tools_->selectedLayerIndex())].adjustments.toneCurve;
}

const std::vector<ToneCurvePoint>& LocalMaskCurveController::cachedDisplayCurve() const {
    if (!sampleCacheValid_) {
        ToneCurveState tc{};
        tc.master = activeShape();
        sampleCache_ = sampleDisplayToneCurve(tc, ToneCurveChannel::Rgb, false, 0.0, false, 257);
        sampleCacheValid_ = true;
    }
    return sampleCache_;
}

int LocalMaskCurveController::effectiveSelectedPoint() const noexcept {
    if (selectedPoint_ < 0 || !tools_ || !tools_->ensureValidLayer(tools_->selectedLayerIndex())) {
        return -1;
    }
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    if (selectedPoint_ >= static_cast<int>(display.points.size())) return -1;
    return selectedPoint_;
}

bool LocalMaskCurveController::isModified() const noexcept {
    const ToneCurveShape raw = activeShape();
    return raw.mode == ToneCurveMode::Custom && !raw.isIdentity();
}

bool LocalMaskCurveController::canEditCoordinates() const noexcept {
    return canMutate() && effectiveSelectedPoint() >= 0;
}

int LocalMaskCurveController::selectedInputByte() const noexcept {
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return 0;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    return normToSdrByte(display.points[static_cast<size_t>(idx)].x);
}

int LocalMaskCurveController::selectedOutputByte() const noexcept {
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return 0;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    return normToSdrByte(display.points[static_cast<size_t>(idx)].y);
}

int LocalMaskCurveController::defaultInputByte() const noexcept {
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return 0;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    if (idx == 0) return 0;
    if (idx == static_cast<int>(display.points.size()) - 1) return 255;
    return normToSdrByte(display.points[static_cast<size_t>(idx)].x);
}

int LocalMaskCurveController::defaultOutputByte() const noexcept {
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return 0;
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    return normToSdrByte(display.points[static_cast<size_t>(idx)].x);
}

QString LocalMaskCurveController::hoverInputText() const {
    if (!hasHover_ || !std::isfinite(hoverX_)) return QStringLiteral("—");
    return QString::number(normToSdrByte(std::clamp(hoverX_, 0.0, 1.0)));
}

QString LocalMaskCurveController::hoverOutputText() const {
    if (!hasHover_ || !std::isfinite(hoverX_)) return QStringLiteral("—");
    const double clampedX = std::clamp(hoverX_, 0.0, 1.0);
    const double y = interpolateSampledCurveY(cachedDisplayCurve(), clampedX);
    return QString::number(normToSdrByte(y));
}

QString LocalMaskCurveController::canvasAccessibleName() const {
    return localizedText(QStringLiteral("局部曲线"));
}

QString LocalMaskCurveController::canvasAccessibleDescription() const {
    const ToneCurveShape raw = activeShape();
    const int count = (raw.mode == ToneCurveMode::Custom) ? static_cast<int>(raw.points.size()) : 2;
    return localizedCount(QStringLiteral("多点曲线（{0} 个控制点）"), count) +
           QStringLiteral(" — ") + canvasTooltipText();
}

QString LocalMaskCurveController::canvasTooltipText() const {
    return localizedText(QStringLiteral("点击曲线添加或拖动控制点；按住 Shift 慢速微调；按 Ctrl+左右方向键切换控制点；双击、拖出画布或按 Delete 删除控制点。"));
}

void LocalMaskCurveController::resetActiveTab() {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    if (!canMutate() || !isModified()) return;
    const int layerIdx = tools_->selectedLayerIndex();
    dev_->recordHistoryBefore(QStringLiteral("重置这条曲线"), {}, false);
    tools_->mutableMaskStack().layers[static_cast<size_t>(layerIdx)].adjustments.toneCurve = ToneCurveShape::legacy();
    selectedPoint_ = -1;
    invalidateSampleCache();
    tools_->commitMaskMutation(false, false);
    emit uiStateChanged();
    emit coordinateStateChanged();
}

void LocalMaskCurveController::setSelectedInputByte(int value) {
    if (!canEditCoordinates()) return;
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return;
    const int layerIdx = tools_->selectedLayerIndex();
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape base = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    const ToneCurvePoint pt = base.points[static_cast<size_t>(idx)];
    const ToneCurveShape moved = base.moving(idx, sdrByteToNorm(std::clamp(value, 0, 255)), pt.y);
    const ToneCurveShape stored = collapseIdentityTwoPointShape(moved, false);
    if (stored == raw) {
        emit coordinateStateChanged();
        return;
    }
    dev_->recordHistoryBefore(QStringLiteral("局部曲线"), {}, false);
    tools_->mutableMaskStack().layers[static_cast<size_t>(layerIdx)].adjustments.toneCurve = stored;
    if (stored.isIdentity() && stored.points.size() <= 2u) {
        selectedPoint_ = -1;
    }
    invalidateSampleCache();
    tools_->commitMaskMutation(false, false);
    emit uiStateChanged();
    emit coordinateStateChanged();
}

void LocalMaskCurveController::setSelectedOutputByte(int value) {
    if (!canEditCoordinates()) return;
    const int idx = effectiveSelectedPoint();
    if (idx < 0) return;
    const int layerIdx = tools_->selectedLayerIndex();
    const ToneCurveShape raw = activeShape();
    const ToneCurveShape base = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    const ToneCurvePoint pt = base.points[static_cast<size_t>(idx)];
    const ToneCurveShape moved = base.moving(idx, pt.x, sdrByteToNorm(std::clamp(value, 0, 255)));
    const ToneCurveShape stored = collapseIdentityTwoPointShape(moved, false);
    if (stored == raw) {
        emit coordinateStateChanged();
        return;
    }
    dev_->recordHistoryBefore(QStringLiteral("局部曲线"), {}, false);
    tools_->mutableMaskStack().layers[static_cast<size_t>(layerIdx)].adjustments.toneCurve = stored;
    if (stored.isIdentity() && stored.points.size() <= 2u) {
        selectedPoint_ = -1;
    }
    invalidateSampleCache();
    tools_->commitMaskMutation(false, false);
    emit uiStateChanged();
    emit coordinateStateChanged();
}

bool LocalMaskCurveController::deletePointAt(int index) {
    cancelActiveDrag();
    ParameterInputGuard::commitPendingInputs();
    if (!canMutate()) return false;
    const ToneCurveShape raw = activeShape();
    if (raw.mode != ToneCurveMode::Custom || !raw.isInterior(index)) return false;
    const ToneCurveShape removed = raw.removing(index);
    if (removed == raw) return false;
    const ToneCurveShape stored = collapseIdentityTwoPointShape(removed, false);
    const int layerIdx = tools_->selectedLayerIndex();
    dev_->recordHistoryBefore(QStringLiteral("删除控制点"), {}, false);
    tools_->mutableMaskStack().layers[static_cast<size_t>(layerIdx)].adjustments.toneCurve = stored;
    selectedPoint_ = ToneCurvePointSession::selectionAfterRemoving(index, stored);
    invalidateSampleCache();
    tools_->commitMaskMutation(false, false);
    emit uiStateChanged();
    emit coordinateStateChanged();
    return true;
}

bool LocalMaskCurveController::cancelActiveDrag() {
    if (dragCanceller_) return dragCanceller_();
    return false;
}

void LocalMaskCurveController::setSelectedPointFromCanvas(int index) {
    const int normalized = (index >= 0) ? index : -1;
    if (selectedPoint_ == normalized) return;
    selectedPoint_ = normalized;
    emit uiStateChanged();
    emit coordinateStateChanged();
}

void LocalMaskCurveController::setHoverXFromCanvas(std::optional<double> normX) {
    const bool nextHas = normX.has_value() && std::isfinite(*normX);
    const double nextX = nextHas ? std::clamp(*normX, 0.0, 1.0) : 0.0;
    if (hasHover_ == nextHas && (!nextHas || std::abs(hoverX_ - nextX) < 1e-9)) return;
    hasHover_ = nextHas;
    hoverX_ = nextX;
    emit hoverChanged();
}

bool LocalMaskCurveController::stepKeyboardSelection(int delta) {
    if (!canMutate() || delta == 0) return false;
    ParameterInputGuard::commitPendingInputs();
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

bool LocalMaskCurveController::beginCanvasTransaction() {
    if (!canMutate()) return false;
    if (dev_->saveTimer_.isActive()) dev_->enqueueAsyncSaveCurrent();
    generationBeforeDrag_ = dev_->editGeneration_;
    dev_->recordHistoryBefore(QStringLiteral("局部曲线"), QStringLiteral("mask.curve.canvas"), true);
    return true;
}

void LocalMaskCurveController::applyPointShapeInTransaction(const ToneCurveShape& nextShape, bool interactive) {
    if (!tools_ || !tools_->ensureValidLayer(tools_->selectedLayerIndex())) return;
    const int layerIdx = tools_->selectedLayerIndex();
    tools_->mutableMaskStack().layers[static_cast<size_t>(layerIdx)].adjustments.toneCurve =
        collapseIdentityTwoPointShape(nextShape, false);
    invalidateSampleCache();
    tools_->commitMaskMutation(interactive, false);
}

void LocalMaskCurveController::endCanvasTransaction() {
    if (!tools_) return;
    tools_->finishInteractiveGesture(QStringLiteral("mask.curve.canvas"), false);
    if (dev_ && dev_->hasPhoto_) {
        dev_->scheduleSave(false);
    }
}

void LocalMaskCurveController::cancelCanvasTransaction() {
    if (!dev_ || !tools_) return;
    if (!dev_->history_.cancelGesture(dev_->state_)) return;
    invalidateSampleCache();
    dev_->dirtySave_ = dev_->lastCommittedGeneration_ != generationBeforeDrag_ ||
                       dev_->handledSaveEpoch_ != dev_->queuedSaveEpoch_;
    ++dev_->editGeneration_;
    if (!dev_->dirtySave_) dev_->lastCommittedGeneration_ = dev_->editGeneration_;
    dev_->finishHistoryGesture({});
    emit dev_->adjustmentsChanged();
    emit dev_->historyChanged();
    tools_->onExternalStateReplaced();
    tools_->scheduleRenderForMaskChange(false);
    if (!dev_->dirtySave_ && dev_->externalReloadBannerVisible_) dev_->evaluateExternalEditsChange();
}

void LocalMaskCurveController::onLayerOrPhotoChanged() {
    invalidateSampleCache();
    selectedPoint_ = -1;
    hasHover_ = false;
    hoverX_ = 0.0;
    activeLayerId_.clear();
    if (tools_ && tools_->ensureValidLayer(tools_->selectedLayerIndex())) {
        activeLayerId_ = tools_->maskStack().layers[static_cast<size_t>(tools_->selectedLayerIndex())].id;
    }
    emit uiStateChanged();
    emit hoverChanged();
    emit curveStateChanged();
    emit coordinateStateChanged();
}

void LocalMaskCurveController::onMasksUpdated() {
    invalidateSampleCache();
    std::string curId;
    if (tools_ && tools_->ensureValidLayer(tools_->selectedLayerIndex())) {
        curId = tools_->maskStack().layers[static_cast<size_t>(tools_->selectedLayerIndex())].id;
    }
    if (curId != activeLayerId_) {
        activeLayerId_ = curId;
        selectedPoint_ = -1;
        hasHover_ = false;
        hoverX_ = 0.0;
    } else {
        const ToneCurveShape raw = activeShape();
        if (raw.isIdentity() && (raw.mode == ToneCurveMode::Legacy || raw.points.size() <= 2u)) {
            if (selectedPoint_ >= 2) selectedPoint_ = -1;
        } else if (raw.mode == ToneCurveMode::Custom && selectedPoint_ >= static_cast<int>(raw.points.size())) {
            selectedPoint_ = -1;
        }
    }
    emit uiStateChanged();
    emit hoverChanged();
    emit curveStateChanged();
    emit coordinateStateChanged();
}

}  // namespace rawlab
