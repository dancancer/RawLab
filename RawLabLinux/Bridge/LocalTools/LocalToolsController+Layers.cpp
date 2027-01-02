#include "LocalToolsController.h"
#include "../DevelopController.h"
#include "../SubjectMask/SubjectMaskController.h"

#include <QCoreApplication>
#include <QGuiApplication>

namespace rawlab {

void LocalToolsController::connectOwnerSignals() {
    if (!owner_) return;
    connect(owner_, &DevelopController::photoStateChanged, this, &LocalToolsController::layerActionsChanged);
    connect(owner_, &DevelopController::exportStateChanged, this, &LocalToolsController::layerActionsChanged);
    connect(owner_, &DevelopController::geometryUiChanged, this, &LocalToolsController::layerActionsChanged);
    connect(this, &LocalToolsController::masksChanged, this, &LocalToolsController::layerActionsChanged);

    if (owner_->agent()) {
        connect(owner_->agent(), &AgentController::stateChanged, this, [this] {
            if (owner_->agent() && owner_->agent()->takeoverLocked()) {
                exitMaskLayerIsolation(true);
            }
            emit layerActionsChanged();
        });
    }
    if (owner_->workflow()) {
        connect(owner_->workflow(), &WorkflowController::batchExportChanged, this, &LocalToolsController::layerActionsChanged);
    }
    if (owner_->photoIdentity()) {
        connect(owner_->photoIdentity(), &PhotoIdentityController::decisionDialogChanged, this, &LocalToolsController::layerActionsChanged);
    }
    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
            if (st == Qt::ApplicationSuspended || st == Qt::ApplicationHidden) {
                exitMaskLayerIsolation(true);
            }
        });
    }
}

bool LocalToolsController::canDuplicateLayer() const noexcept {
    if (!owner_ || !owner_->hasPhoto_) return false;
    if (owner_->exporting_ || owner_->cropToolActive_) return false;
    if (owner_->agent_ && owner_->agent_->takeoverLocked()) return false;
    if (owner_->workflow_ && owner_->workflow_->batchExportRunning()) return false;
    if (owner_->editingBlockedByIdentityDecision()) return false;
    return maskStack().layers.size() < kLocalMaskMaxLayers;
}

int LocalToolsController::duplicateLayer(int layerIndex, bool invert) {
    if (!canDuplicateLayer() || !ensureValidLayer(layerIndex)) return -1;
    // 正在拖动滑块、画笔或修复手势时不响应，避免破坏当前手势撤销。
    if (owner_->history_.gestureActive() || owner_->settleTimer_.isActive() ||
        brushStrokeActive_ || spotStrokeActive_) {
        return -1;
    }
    cancelObjectSelect();

    const QString fallbackName = owner_->trKey(QStringLiteral("蒙版 {0}"))
        .replace(QStringLiteral("{0}"), QString::number(layerIndex + 1));
    const QString copySuffix = owner_->trKey(QStringLiteral("副本"));

    LocalMaskStackState next{};
    size_t insertedIdx = 0u;
    const MaskDuplicateFailure failure = maskStack().duplicateLayer(
        static_cast<size_t>(layerIndex),
        invert,
        copySuffix.toStdString(),
        fallbackName.toStdString(),
        next,
        insertedIdx
    );
    if (failure == MaskDuplicateFailure::StackBudgetExceeded) {
        if (SubjectMaskController* s = subject()) s->showStackFullNotice();
        return -1;
    }
    if (failure != MaskDuplicateFailure::None) {
        return -1;
    }

    // 没保存的改动先存好，确保复制独立成一步撤销。
    if (owner_->dirtySave_) (void)owner_->flushPendingSave();
    if (subject_) subject_->clearStackFullNotice();

    const QString historyLabel = invert ? QStringLiteral("复制并反转") : QStringLiteral("复制图层");
    owner_->recordHistoryBefore(historyLabel, {}, false);
    mutableMaskStack() = std::move(next);
    selectedLayerIndex_ = static_cast<int>(insertedIdx);
    selectedComponentIndex_ = maskStack().layers[insertedIdx].components.empty() ? -1 : 0;
    rangeEyedropperActive_ = false;
    commitMaskMutation(false, true);
    return selectedLayerIndex_;
}

int LocalToolsController::duplicateSelectedLayer() {
    return duplicateLayer(selectedLayerIndex_, false);
}

std::string LocalToolsController::activeIsolatedLayerId() const {
    if (isolatedLayerId_.empty() || !owner_ || !owner_->hasPhoto_) return {};
    if (activeTool_ != ToolLocalMasks || owner_->cropToolActive_) return {};
    if (owner_->agent_ && owner_->agent_->takeoverLocked()) return {};
    for (const auto& layer : maskStack().layers) {
        if (layer.id == isolatedLayerId_) return isolatedLayerId_;
    }
    return {};
}

bool LocalToolsController::isIsolatingLayer() const {
    return !activeIsolatedLayerId().empty();
}

QString LocalToolsController::isolatedLayerIdQml() const {
    return QString::fromStdString(activeIsolatedLayerId());
}

int LocalToolsController::isolatedLayerIndex() const {
    const std::string activeId = activeIsolatedLayerId();
    if (activeId.empty()) return -1;
    const auto& layers = maskStack().layers;
    for (size_t i = 0u; i < layers.size(); ++i) {
        if (layers[i].id == activeId) return static_cast<int>(i);
    }
    return -1;
}

QString LocalToolsController::isolatedLayerName() const {
    const int idx = isolatedLayerIndex();
    if (idx < 0) return {};
    const auto& layer = maskStack().layers[static_cast<size_t>(idx)];
    if (!layer.name.empty()) return QString::fromStdString(layer.name);
    return owner_->trKey(QStringLiteral("蒙版 {0}")).replace(QStringLiteral("{0}"), QString::number(idx + 1));
}

QString LocalToolsController::isolationBannerText() const {
    const QString name = isolatedLayerName();
    if (name.isEmpty()) return {};
    return owner_->trKey(QStringLiteral("只显示“{0}”这一层的效果")).replace(QStringLiteral("{0}"), name);
}

void LocalToolsController::toggleIsolateLayer(int layerIndex) {
    if (!owner_ || !owner_->hasPhoto_ || activeTool_ != ToolLocalMasks) return;
    if (owner_->cropToolActive_ || owner_->exporting_ || owner_->editingBlockedByIdentityDecision()) return;
    if (owner_->agent_ && owner_->agent_->takeoverLocked()) return;
    if (owner_->workflow_ && owner_->workflow_->batchExportRunning()) return;
    if (!ensureValidLayer(layerIndex)) return;

    const std::string targetId = maskStack().layers[static_cast<size_t>(layerIndex)].id;
    if (isolatedLayerId_ == targetId) {
        exitMaskLayerIsolation(true);
        return;
    }
    cancelObjectSelect();
    isolatedLayerId_ = targetId;
    emit uiStateChanged();
    emit masksChanged();
    owner_->scheduleRender(false);
}

void LocalToolsController::exitMaskLayerIsolation(bool reschedule) {
    if (isolatedLayerId_.empty()) return;
    isolatedLayerId_.clear();
    emit uiStateChanged();
    emit masksChanged();
    if (reschedule && owner_ && owner_->hasPhoto_) {
        owner_->scheduleRender(false);
    }
}

LocalMaskStackState LocalToolsController::effectiveCanvasMasks() const {
    const std::string activeId = activeIsolatedLayerId();
    if (!activeId.empty()) {
        if (auto isolated = maskStack().isolatingLayer(activeId); isolated.has_value()) {
            return *isolated;
        }
    }
    return maskStack();
}

DarkroomState LocalToolsController::canvasPreviewState(const DarkroomState& source) const {
    const std::string activeId = activeIsolatedLayerId();
    if (activeId.empty()) return source;
    auto isolated = source.params.localMasks.isolatingLayer(activeId);
    if (!isolated.has_value()) return source;
    DarkroomState copy = source;
    copy.params.localMasks = std::move(*isolated);
    return copy;
}

}  // namespace rawlab
