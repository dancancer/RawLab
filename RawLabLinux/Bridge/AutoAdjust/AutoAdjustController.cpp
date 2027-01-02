#include "AutoAdjustController.h"

#include "../DevelopController.h"
#include "../LocalizedText.h"

#include <QGuiApplication>
#include <QMetaObject>
#include <QPointer>

#include <thread>
#include <utility>

namespace rawlab {

AutoAdjustController::AutoAdjustController(DevelopController* owner)
    : QObject(owner), owner_(owner) {
    connectOwnerSignals();
}

AutoAdjustController::~AutoAdjustController() {
    cancel();
}

void AutoAdjustController::connectOwnerSignals() {
    if (!owner_) return;
    connect(owner_, &DevelopController::photoStateChanged, this, &AutoAdjustController::onBlockingStateChanged);
    connect(owner_, &DevelopController::frameInfoChanged, this, &AutoAdjustController::stateChanged);
    connect(owner_, &DevelopController::adjustmentsChanged, this, &AutoAdjustController::onAdjustmentsOrEpochChanged);
    connect(owner_, &DevelopController::historyChanged, this, &AutoAdjustController::onBlockingStateChanged);
    connect(owner_, &DevelopController::geometryUiChanged, this, &AutoAdjustController::onBlockingStateChanged);
    connect(owner_, &DevelopController::exportStateChanged, this, &AutoAdjustController::onBlockingStateChanged);
    connect(owner_, &DevelopController::errorMessageChanged, this, &AutoAdjustController::onOwnerErrorMessageChanged);

    if (owner_->agent()) {
        connect(owner_->agent(), &AgentController::stateChanged, this, &AutoAdjustController::onBlockingStateChanged);
    }
    if (owner_->workflow()) {
        connect(owner_->workflow(), &WorkflowController::batchExportChanged, this, &AutoAdjustController::onBlockingStateChanged);
    }
    if (owner_->photoIdentity()) {
        connect(owner_->photoIdentity(), &PhotoIdentityController::decisionDialogChanged, this, &AutoAdjustController::onBlockingStateChanged);
    }
    if (owner_->ai()) {
        connect(owner_->ai(), &AiDenoiseController::changed, this, &AutoAdjustController::onBlockingStateChanged);
    }
    if (auto* app = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        connect(app, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
            if (st == Qt::ApplicationSuspended || st == Qt::ApplicationHidden) {
                cancel();
            }
        });
    }
}

QString AutoAdjustController::disabledReason() const {
    if (!owner_ || !owner_->hasPhoto_) return {};
    const QString key = autoAdjustDisabledReasonKey(
        false,
        owner_->state_.params.processingVersion,
        owner_->isX3fPhoto_,
        owner_->state_.params.x3fMode
    );
    return key.isEmpty() ? QString() : localizedText(key);
}

bool AutoAdjustController::canRun() const {
    if (!owner_ || !owner_->hasPhoto_ || !owner_->latestEditedFrame_) return false;
    if (running_ || !disabledReason().isEmpty()) return false;
    if (owner_->exporting_) return false;
    if (owner_->workflow_ && owner_->workflow_->batchExportRunning()) return false;
    if (owner_->agent_ && owner_->agent_->takeoverLocked()) return false;
    if (owner_->photoIdentity_ && owner_->photoIdentity_->decisionDialogOpen()) return false;
    if (owner_->history_.gestureActive() || owner_->settleTimer_.isActive()) return false;
    if (owner_->cropToolActive_ || owner_->straightenInteracting_) return false;
    if (owner_->ai_ && owner_->ai_->phase() == AiDenoiseController::Phase::Preparing) return false;
    return true;
}

QString AutoAdjustController::tooltipText() const {
    if (running_) return localizedText(QStringLiteral("正在自动调整…"));
    const QString reason = disabledReason();
    if (!reason.isEmpty()) return reason;
    return localizedText(QStringLiteral("自动调整")) + QStringLiteral(" (Ctrl+U)");
}

QString AutoAdjustController::accessibleName() const {
    return localizedText(QStringLiteral("自动调整"));
}

QString AutoAdjustController::accessibleDescription() const {
    if (running_) return localizedText(QStringLiteral("正在自动调整…"));
    return disabledReason();
}

void AutoAdjustController::setTestOperation(TestOperation op) {
    testOperation_ = std::move(op);
}

void AutoAdjustController::cancel() {
    const bool wasRunning = running_;
    ++cancelEpoch_;
    if (activeTestCancelFlag_) {
        activeTestCancelFlag_->store(true, std::memory_order_release);
        activeTestCancelFlag_.reset();
    }
    if (owner_ && owner_->worker_) {
        owner_->worker_->cancelAutoAdjust(cancelEpoch_);
    }
    running_ = false;
    activeRequestId_ = 0u;
    if (wasRunning) {
        emit stateChanged();
        if (owner_ && owner_->lookPreviews_) {
            owner_->lookPreviews_->onEditorIdle();
        }
    }
}

void AutoAdjustController::trigger() {
    if (!canRun() || !owner_ || !owner_->worker_) return;

    // 先将尚未落盘的修改保存好，保证自动调整在撤销历史里独立成一步。
    if (!owner_->flushPendingSave()) return;
    if (!canRun()) return;

    if (!lastErrorMessage_.isEmpty()) {
        lastErrorMessage_.clear();
        owner_->setErrorMessage({});
    }

    const uint64_t reqId = ++nextRequestId_;
    const uint64_t cEpoch = ++cancelEpoch_;
    activeRequestId_ = reqId;
    activePhotoEpoch_ = owner_->photoEpoch_;
    activeEditGeneration_ = owner_->editGeneration_;
    activePath_ = owner_->currentPath_;
    activeIsRaster_ = owner_->isRasterPhoto_;
    activeSnapshot_ = EditableSnapshot::fromState(owner_->state_);
    running_ = true;
    emit stateChanged();
    if (owner_->lookPreviews_) {
        owner_->lookPreviews_->onBusyWorkStarted();
    }

    // 仅传递决定原片外观的字段，不带外观/滑杆/AI，保证估算始终以原片为起点。
    DarkroomState sourceState{};
    sourceState.params.processingVersion = owner_->state_.params.processingVersion;
    sourceState.params.exposureMode = owner_->state_.params.exposureMode;
    sourceState.params.x3fMode = owner_->state_.params.x3fMode;
    sourceState.params.rasterInput = owner_->isRasterPhoto_;
    sourceState.params.x3fInput = owner_->isX3fPhoto_;

    AutoAdjustJob job{};
    job.requestId = reqId;
    job.photoEpoch = activePhotoEpoch_;
    job.cancelEpoch = cEpoch;
    job.photoPath = owner_->currentPath_.toStdString();
    job.editStateJson = buildSessionEditStateJson(
        sourceState, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr
    );
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    job.scene = SONY2FUJI_AUTO_ADJUST_SCENE_AUTO;

    if (testOperation_) {
        auto flag = std::make_shared<std::atomic<bool>>(false);
        activeTestCancelFlag_ = flag;
        TestOperation op = testOperation_;
        QPointer<AutoAdjustController> self(this);
        std::thread([self, op = std::move(op), job = std::move(job), flag = std::move(flag)]() mutable {
            AutoAdjustResult res = op(job, flag);
            res.requestId = job.requestId;
            res.photoEpoch = job.photoEpoch;
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [self, res = std::move(res)]() {
                        if (self) self->handleWorkerResult(res);
                    },
                    Qt::QueuedConnection
                );
            }
        }).detach();
        return;
    }

    owner_->worker_->enqueueAutoAdjust(std::move(job));
}

bool AutoAdjustController::isContextEligibleForApply() const {
    if (!owner_ || !owner_->hasPhoto_) return false;
    if (owner_->photoEpoch_ != activePhotoEpoch_ || owner_->currentPath_ != activePath_) return false;
    if (owner_->editGeneration_ != activeEditGeneration_) return false;
    if (EditableSnapshot::fromState(owner_->state_) != activeSnapshot_) return false;
    if (owner_->exporting_) return false;
    if (owner_->workflow_ && owner_->workflow_->batchExportRunning()) return false;
    if (owner_->agent_ && owner_->agent_->takeoverLocked()) return false;
    if (owner_->photoIdentity_ && owner_->photoIdentity_->decisionDialogOpen()) return false;
    if (owner_->history_.gestureActive() || owner_->settleTimer_.isActive()) return false;
    if (owner_->cropToolActive_ || owner_->straightenInteracting_) return false;
    if (owner_->ai_ && owner_->ai_->phase() == AiDenoiseController::Phase::Preparing) return false;
    if (!disabledReason().isEmpty()) return false;
    return true;
}

void AutoAdjustController::handleWorkerResult(const AutoAdjustResult& result) {
    if (!running_ || result.requestId != activeRequestId_) return;
    activeTestCancelFlag_.reset();
    running_ = false;
    activeRequestId_ = 0u;
    emit stateChanged();
    if (owner_ && owner_->lookPreviews_) {
        owner_->lookPreviews_->onEditorIdle();
    }

    if (result.cancelled || !isContextEligibleForApply()) {
        return;
    }

    if (!result.ok) {
        lastErrorMessage_ = formatAutoAdjustFailureMessage(result.status, result.x3fDetail, result.errorDetail);
        owner_->setErrorMessage(lastErrorMessage_);
        emit stateChanged();
        return;
    }

    std::optional<std::pair<double, double>> asShotWb;
    if (!activeIsRaster_ && owner_->hasAsShotWb_) {
        asShotWb = std::make_pair(
            static_cast<double>(owner_->asShotTempKelvin_),
            static_cast<double>(owner_->asShotTint_)
        );
    }
    const DarkroomState next = applyAutoAdjustEstimate(result.estimate, owner_->state_, activeIsRaster_, asShotWb);
    if (EditableSnapshot::fromState(next) == EditableSnapshot::fromState(owner_->state_)) {
        return;
    }

    owner_->recordHistoryBefore(QStringLiteral("自动调整"), {}, false);
    owner_->state_ = next;
    owner_->finalizeHistoryAfter();
    emit owner_->adjustmentsChanged();
    owner_->scheduleRender(false);
    owner_->scheduleSave(false);
}

void AutoAdjustController::onAdjustmentsOrEpochChanged() {
    if (running_ && owner_) {
        const bool stateChangedDuringRun =
            owner_->photoEpoch_ != activePhotoEpoch_ ||
            owner_->editGeneration_ != activeEditGeneration_ ||
            EditableSnapshot::fromState(owner_->state_) != activeSnapshot_;
        if (stateChangedDuringRun) {
            cancel();
            return;
        }
    }
    emit stateChanged();
}

void AutoAdjustController::onBlockingStateChanged() {
    if (running_ && !isContextEligibleForApply()) {
        cancel();
        return;
    }
    emit stateChanged();
}

void AutoAdjustController::onOwnerErrorMessageChanged() {
    if (!lastErrorMessage_.isEmpty() && (!owner_ || owner_->errorMessage() != lastErrorMessage_)) {
        lastErrorMessage_.clear();
        emit stateChanged();
    }
}

}  // namespace rawlab
