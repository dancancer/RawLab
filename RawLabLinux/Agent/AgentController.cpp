#include "AgentController.h"
#include "Bridge/DevelopController.h"
#include "../Workspace/ThumbnailCache.h"

#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QPointer>
#include <QUuid>

#include <algorithm>
#include <limits.h>
#include <unistd.h>

namespace rawlab {

namespace {

QString canonicalExistingPath(const QString& rawPath) {
    if (rawPath.trimmed().isEmpty()) return {};
    char resolved[PATH_MAX];
    if (::realpath(rawPath.toUtf8().constData(), resolved) != nullptr) {
        return QString::fromUtf8(resolved);
    }
    return QFileInfo(rawPath).absoluteFilePath();
}

QJsonObject buildApplyEditsReply(
    const QString& windowId,
    const QString& sessionId,
    const QString& baselineSnapshotId,
    const QStringList& appliedFields,
    const QStringList& clampedFields,
    const std::optional<QJsonObject>& maskEditReply,
    const QJsonObject& fullState,
    const QString& sourceKind,
    const QString& sourceNote,
    qint64 sourceTimestampMs
) {
    QJsonObject provJson;
    provJson.insert(QStringLiteral("source_kind"), sourceKind);
    provJson.insert(QStringLiteral("source_note"), sourceNote);
    provJson.insert(QStringLiteral("source_timestamp_ms"), sourceTimestampMs);
    QJsonObject out;
    out.insert(QStringLiteral("applied"), true);
    out.insert(QStringLiteral("window_id"), windowId);
    out.insert(QStringLiteral("session_id"), sessionId);
    out.insert(QStringLiteral("baseline_snapshot_id"),
               baselineSnapshotId.isEmpty() ? QJsonValue::Null : QJsonValue(baselineSnapshotId));
    out.insert(QStringLiteral("applied_fields"), QJsonArray::fromStringList(appliedFields));
    out.insert(QStringLiteral("clamped_fields"), QJsonArray::fromStringList(clampedFields));
    if (maskEditReply.has_value()) {
        out.insert(QStringLiteral("mask_edit"), *maskEditReply);
    }
    out.insert(QStringLiteral("state_ui"), fullState.value(QStringLiteral("state_ui")).toObject());
    out.insert(QStringLiteral("provenance"), provJson);
    out.insert(QStringLiteral("state"), fullState);
    return out;
}

}  // namespace

AgentController::AgentController(DevelopController* owner, QObject* parent)
    : QObject(parent), owner_(owner), session_(this), server_(this), lifetime_(std::make_shared<AsyncLifetime>()) {
    lifetime_->ptr = this;
    session_.setWindowId(AgentIpcServer::generateWindowId());
    connect(&session_, &AgentSessionController::stateChanged, this, &AgentController::stateChanged);
    connect(&session_, &AgentSessionController::stepsChanged, this, &AgentController::stepsChanged);
    server_.setRpcDispatcher([this](const QString& method, const QJsonObject& params, AgentIpcServer::RpcReplyFn reply) {
        dispatchRpc(method, params, std::move(reply));
    });
}

AgentController::~AgentController() {
    if (lifetime_) {
        std::lock_guard<std::mutex> lock(lifetime_->mutex);
        lifetime_->alive = false;
        lifetime_->ptr = nullptr;
    }
    session_.shutdownSilently();
    server_.stop();
}

void AgentController::setDataDir(const QString& dataDir) {
    session_.setDataDir(dataDir);
    if (!session_.externalTakeoverEnabled()) {
        server_.stop();
    } else if (!server_.isRunning()) {
        (void)startIpcServer(ipcDirOverride_, session_.windowId());
    }
    emit stateChanged();
}

bool AgentController::startIpcServer(const QString& ipcDirOverride, const QString& explicitWindowId) {
    ipcDirOverride_ = ipcDirOverride;
    if (!explicitWindowId.trimmed().isEmpty() && AgentIpcServer::isValidWindowId(explicitWindowId.trimmed())) {
        session_.setWindowId(explicitWindowId.trimmed());
    }
    if (!session_.externalTakeoverEnabled()) {
        server_.stop();
        emit stateChanged();
        return false;
    }
    QString err;
    const QString activePath = (owner_ && owner_->hasPhoto_) ? owner_->currentPath_ : QString();
    const bool ok = server_.start(session_.windowId(), ipcDirOverride_, activePath, true, &err);
    errorMessage_ = ok ? QString() : err;
    emit stateChanged();
    return ok;
}

void AgentController::stopIpcServer() {
    server_.stop();
    emit stateChanged();
}

void AgentController::onActivePhotoChanged(const QString& photoPath) {
    server_.updateActivePhotoPath(photoPath, false);
    if (session_.confirmationPending()) {
        session_.cancelPendingTakeover(
            AgentRpcErrorCode::Busy,
            QStringLiteral("Active window photo changed while waiting for takeover confirmation")
        );
    }
    if (session_.recentBannerVisible() &&
        !session_.recentBaselinePhotoPath().isEmpty() &&
        canonicalExistingPath(photoPath) != canonicalExistingPath(session_.recentBaselinePhotoPath())) {
        session_.dismissRecentBanner();
    }
}

void AgentController::markWindowActive() {
    server_.markWindowActive();
}

void AgentController::setExternalTakeoverEnabled(bool enabled) {
    session_.setExternalTakeoverEnabled(enabled);
    if (enabled) {
        (void)startIpcServer(ipcDirOverride_, session_.windowId());
    } else {
        server_.stop();
    }
    emit stateChanged();
}

void AgentController::allowPendingTakeover() {
    // 「选择物体」接管期间留着：画布和按键已经锁住，按过的「完成」等接管结束再写入。
    if (owner_ && owner_->localTools_ && !owner_->localTools_->objectOpen()) {
        owner_->localTools_->deactivateTools();
    }
    session_.allowPendingTakeover();
}

void AgentController::denyPendingTakeover() {
    session_.denyPendingTakeover();
}

void AgentController::stopActiveTakeover() {
    const QString prevSid = session_.activeSessionId();
    const QString photoKey = (owner_ && owner_->hasPhoto_) ? canonicalExistingPath(owner_->currentPath_) : QString();
    const bool hadBaseline = !prevSid.isEmpty() && !photoKey.isEmpty() &&
                             session_.hasBaselineSnapshot(prevSid, photoKey);
    const EditSnapshotSummary snap = hadBaseline ? session_.baselineSnapshot(prevSid, photoKey) : EditSnapshotSummary{};
    const QString summary = session_.lastStepSummary().isEmpty()
        ? QStringLiteral("Agent edit applied")
        : session_.lastStepSummary();
    session_.stopActiveTakeover();
    if (hadBaseline && !snap.snapshotId.isEmpty() && owner_ && owner_->hasPhoto_) {
        session_.showRecentEditBanner(snap.snapshotId, owner_->currentPath_, summary);
    }
}

void AgentController::dismissRecentBanner() {
    session_.dismissRecentBanner();
}

void AgentController::clearStepLog() {
    session_.clearSteps();
}

void AgentController::setConfirmTimeoutMsForTest(int timeoutMs) {
    session_.setConfirmTimeoutMsForTest(timeoutMs);
}

bool AgentController::restoreBeforeAgentEdit() {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) return false;
    if (session_.takeoverLocked()) return false;
    const QString snapId = session_.recentBaselineSnapshotId();
    if (snapId.isEmpty()) return false;
    if (!session_.recentBaselinePhotoPath().isEmpty() &&
        canonicalExistingPath(owner_->currentPath_) != canonicalExistingPath(session_.recentBaselinePhotoPath())) {
        return false;
    }

    DarkroomState restored{};
    QString err;
    if (!owner_->editStore_.loadSnapshotState(owner_->currentPath_, snapId, owner_->catalog_, restored, &err)) {
        errorMessage_ = err;
        emit stateChanged();
        return false;
    }

    restored.params.rasterInput = owner_->isRasterPhoto_;
    restored.params.x3fInput = owner_->isX3fPhoto_;
    restored.params.dropAiForNormalX3f();
    restored.preservedWrapper = owner_->state_.preservedWrapper;
    restored.preservedUnknownSlices = owner_->state_.preservedUnknownSlices;
    if (owner_->state_.preservedSettings.contains(QStringLiteral("hdr")) &&
        !restored.preservedSettings.contains(QStringLiteral("hdr"))) {
        restored.preservedSettings.insert(
            QStringLiteral("hdr"),
            owner_->state_.preservedSettings.value(QStringLiteral("hdr"))
        );
    }
    if (!owner_->state_.preservedSettings.contains(QStringLiteral("schemaVersion"))) {
        restored.preservedSettings.remove(QStringLiteral("schemaVersion"));
    }
    owner_->recordHistoryBefore(QStringLiteral("恢复接管前基准"), {}, false);
    owner_->state_ = std::move(restored);
    owner_->finalizeHistoryAfter();
    emit owner_->adjustmentsChanged();
    if (owner_->localTools_) owner_->localTools_->onExternalStateReplaced();
    if (owner_->loupe_) owner_->loupe_->onGeometryOrLensChanged();
    owner_->scheduleRender(false);
    owner_->dirtySave_ = true;
    ++owner_->editGeneration_;
    (void)owner_->flushPendingSave();
    session_.dismissRecentBanner();
    return true;
}

void AgentController::verifyTargetPhotoMatches(const QJsonObject& params) const {
    const QString target = params.value(QStringLiteral("target_photo_path")).toString().trimmed();
    if (target.isEmpty() || !owner_ || !owner_->hasPhoto_) return;
    if (canonicalExistingPath(target) != canonicalExistingPath(owner_->currentPath_)) {
        throw AgentRpcException(
            AgentRpcErrorCode::InvalidParams,
            QStringLiteral("target_photo_path does not match active window photo")
        );
    }
}

void AgentController::validateProvenance(
    const QJsonObject& provObj,
    QString& outKind,
    QString& outNote,
    qint64& outTsMs
) {
    outKind = provObj.value(QStringLiteral("source_kind")).toString().trimmed();
    if (outKind != QStringLiteral("agent_mcp") &&
        outKind != QStringLiteral("agent_cli") &&
        outKind != QStringLiteral("agent_assistant")) {
        throw AgentRpcException(
            AgentRpcErrorCode::InvalidParams,
            QStringLiteral("apply_edits requires provenance.source_kind in {agent_mcp, agent_cli, agent_assistant}")
        );
    }
    if (!provObj.contains(QStringLiteral("source_note")) || !provObj.value(QStringLiteral("source_note")).isString()) {
        throw AgentRpcException(
            AgentRpcErrorCode::InvalidParams,
            QStringLiteral("apply_edits requires string provenance.source_note")
        );
    }
    outNote = provObj.value(QStringLiteral("source_note")).toString();
    int codepoints = 0;
    for (int i = 0; i < outNote.size(); ++i) {
        const QChar ch = outNote.at(i);
        if (ch == QChar('\0')) {
            throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("provenance.source_note must not contain NUL"));
        }
        if (ch.isHighSurrogate() && i + 1 < outNote.size() && outNote.at(i + 1).isLowSurrogate()) {
            ++i;
        }
        ++codepoints;
    }
    if (codepoints > 512) {
        throw AgentRpcException(
            AgentRpcErrorCode::InvalidParams,
            QStringLiteral("provenance.source_note exceeds 512 Unicode code points")
        );
    }
    outTsMs = provObj.contains(QStringLiteral("source_timestamp_ms"))
        ? provObj.value(QStringLiteral("source_timestamp_ms")).toVariant().toLongLong()
        : QDateTime::currentMSecsSinceEpoch();
    if (outTsMs <= 0) outTsMs = QDateTime::currentMSecsSinceEpoch();
}

void AgentController::dispatchRpc(const QString& method, const QJsonObject& params, AgentIpcServer::RpcReplyFn reply) {
    try {
        session_.ensureExternalTakeoverEnabled();
        if (method == QStringLiteral("capabilities")) {
            reply(AgentParameterMapper::buildCapabilitiesPayload(session_.windowId()), nullptr);
            return;
        }
        if (method == QStringLiteral("get_state")) {
            const QString reqSid = params.value(QStringLiteral("session_id")).toString().trimmed();
            if ((!reqSid.isEmpty() && session_.isSessionRevoked(reqSid)) ||
                (!session_.activeSessionId().isEmpty() && session_.isSessionRevoked(session_.activeSessionId()))) {
                throw AgentRpcException(AgentRpcErrorCode::UserRevoked, QStringLiteral("Agent session revoked by user"));
            }
            verifyTargetPhotoMatches(params);
            const QString path = (owner_ && owner_->hasPhoto_) ? owner_->currentPath_ : QString();
            const bool isRaw = owner_ && owner_->hasPhoto_ && !owner_->isRasterPhoto_;
            const DarkroomState st = owner_ ? owner_->state_ : DarkroomState{};
            reply(
                AgentParameterMapper::snapshotStatePayload(
                    st, path, session_.windowId(), isRaw, session_.takeoverLocked(), session_.activeSessionId()
                ),
                nullptr
            );
            return;
        }
        if (method == QStringLiteral("apply_edits")) {
            handleApplyEdits(params, reply);
            return;
        }
        if (method == QStringLiteral("render_preview")) {
            handleRenderPreview(params, reply);
            return;
        }
        if (method == QStringLiteral("get_scopes")) {
            handleGetScopes(params, reply);
            return;
        }
        if (method == QStringLiteral("release") || method == QStringLiteral("stop")) {
            const QString sid = params.value(QStringLiteral("session_id")).toString().trimmed();
            const bool isStop = (method == QStringLiteral("stop"));
            const QString effectiveSid = sid.isEmpty() ? session_.activeSessionId() : sid;
            const QString photoKey = (owner_ && owner_->hasPhoto_) ? canonicalExistingPath(owner_->currentPath_) : QString();
            const bool hadBaseline = !effectiveSid.isEmpty() && !photoKey.isEmpty() &&
                                     session_.hasBaselineSnapshot(effectiveSid, photoKey);
            const EditSnapshotSummary snap = hadBaseline ? session_.baselineSnapshot(effectiveSid, photoKey) : EditSnapshotSummary{};
            session_.releaseTakeover(sid, isStop);
            if (!isStop && hadBaseline && !snap.snapshotId.isEmpty()) {
                session_.showRecentEditBanner(
                    snap.snapshotId,
                    owner_->currentPath_,
                    session_.lastStepSummary().isEmpty() ? QStringLiteral("Agent edit applied") : session_.lastStepSummary()
                );
            }
            QJsonObject res;
            res.insert(QStringLiteral("released"), true);
            res.insert(QStringLiteral("revoked"), isStop);
            res.insert(QStringLiteral("window_id"), session_.windowId());
            res.insert(QStringLiteral("session_id"), effectiveSid);
            reply(res, nullptr);
            return;
        }
        throw AgentRpcException(AgentRpcErrorCode::MethodNotFound, QStringLiteral("Method not found: %1").arg(method));
    } catch (const AgentRpcException& ex) {
        const QJsonObject errObj = ex.toErrorObject(session_.windowId());
        if (reply) reply({}, &errObj);
    } catch (const std::exception& ex) {
        const AgentRpcException wrapped(AgentRpcErrorCode::InternalError, QString::fromUtf8(ex.what()));
        const QJsonObject errObj = wrapped.toErrorObject(session_.windowId());
        if (reply) reply({}, &errObj);
    }
}

void AgentController::handleApplyEdits(const QJsonObject& params, AgentIpcServer::RpcReplyFn reply) {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("No photo is currently open"));
    }
    if (owner_->exporting_ || owner_->cropToolActive_) {
        throw AgentRpcException(AgentRpcErrorCode::Busy, QStringLiteral("Editor is currently busy exporting or in crop mode"));
    }
    verifyTargetPhotoMatches(params);
    const QString expectedPhotoCanonical = canonicalExistingPath(owner_->currentPath_);

    if (!params.value(QStringLiteral("changes")).isObject()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("apply_edits requires a changes object"));
    }
    const QJsonObject changes = params.value(QStringLiteral("changes")).toObject();
    std::optional<QJsonValue> maskStack;
    if (params.contains(QStringLiteral("mask_stack"))) {
        maskStack = params.value(QStringLiteral("mask_stack"));
    }
    if (!params.value(QStringLiteral("provenance")).isObject()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("apply_edits requires provenance object"));
    }

    QString sourceKind;
    QString sourceNote;
    qint64 sourceTsMs = 0;
    validateProvenance(params.value(QStringLiteral("provenance")).toObject(), sourceKind, sourceNote, sourceTsMs);

    QString sessionId = params.value(QStringLiteral("session_id")).toString().trimmed();
    if (sessionId.isEmpty()) {
        sessionId = session_.takeoverActive() && !session_.activeSessionId().isEmpty()
            ? session_.activeSessionId()
            : QStringLiteral("ipc-%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(12));
    }
    const QString mode = params.value(QStringLiteral("mode")).toString(QStringLiteral("diff"));
    const QString units = params.value(QStringLiteral("units")).toString(QStringLiteral("ui"));
    const bool confirmJump = params.value(QStringLiteral("confirm_large_jump")).toBool(false);
    const QString undoLabel = params.value(QStringLiteral("undo_group_label")).toString();

    QPointer<AgentController> self(this);
    session_.requestTakeoverApproval(
        sessionId,
        sourceKind,
        sourceNote,
        owner_->fileName_,
        [self, sessionId, expectedPhotoCanonical, changes, maskStack, mode, units, confirmJump, sourceKind, sourceNote, sourceTsMs, undoLabel, reply = std::move(reply)](
            bool approved,
            AgentRpcErrorCode errCode,
            const QString& errMsg
        ) mutable {
            if (!self) return;
            if (!approved) {
                const AgentRpcException ex(errCode, errMsg);
                const QJsonObject errObj = ex.toErrorObject(self->session_.windowId());
                reply({}, &errObj);
                return;
            }
            try {
                const QJsonObject res = self->executeApprovedApplyEdits(
                    sessionId, expectedPhotoCanonical, changes, maskStack, mode, units, confirmJump, sourceKind, sourceNote, sourceTsMs, undoLabel
                );
                reply(res, nullptr);
            } catch (const AgentRpcException& ex) {
                const QJsonObject errObj = ex.toErrorObject(self->session_.windowId());
                reply({}, &errObj);
            } catch (const std::exception& ex) {
                const AgentRpcException wrapped(AgentRpcErrorCode::InternalError, QString::fromUtf8(ex.what()));
                const QJsonObject errObj = wrapped.toErrorObject(self->session_.windowId());
                reply({}, &errObj);
            }
        }
    );
}

QJsonObject AgentController::executeApprovedApplyEdits(
    const QString& sessionId,
    const QString& expectedPhotoCanonical,
    const QJsonObject& changes,
    const std::optional<QJsonValue>& maskStack,
    const QString& mode,
    const QString& units,
    bool confirmLargeJump,
    const QString& sourceKind,
    const QString& sourceNote,
    qint64 sourceTimestampMs,
    const QString& undoGroupLabel
) {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty() ||
        canonicalExistingPath(owner_->currentPath_) != expectedPhotoCanonical) {
        session_.releaseTakeover(sessionId, false);
        throw AgentRpcException(
            AgentRpcErrorCode::InvalidParams,
            QStringLiteral("Active photo changed or closed before takeover apply executed")
        );
    }
    if (owner_->exporting_ || owner_->cropToolActive_) {
        session_.releaseTakeover(sessionId, false);
        throw AgentRpcException(
            AgentRpcErrorCode::Busy,
            QStringLiteral("Editor became busy exporting or in crop mode before apply executed")
        );
    }
    if (owner_->localTools_ && owner_->localTools_->activeTool() != 0 && !owner_->localTools_->objectOpen()) {
        owner_->localTools_->deactivateTools();
    }

    // 审批通过后再用当前最新蒙版合并 mask_stack，避免审批期间用户改动的蒙版被过期状态覆盖。
    QJsonObject effectiveChanges = changes;
    if (maskStack.has_value()) {
        AgentParameterMapper::addMaskStack(effectiveChanges, *maskStack, owner_->state_.params.localMasks);
    }

    const QString stepTitle = sourceNote.isEmpty()
        ? QStringLiteral("Apply %1 adjustment(s)").arg(effectiveChanges.size())
        : sourceNote;
    const int stepIdx = session_.appendStep(
        stepTitle,
        QStringLiteral("%1 parameter(s)").arg(effectiveChanges.size()),
        QStringLiteral("running"),
        sourceKind
    );

    try {
        std::optional<std::pair<double, double>> asShot;
        if (!owner_->isRasterPhoto_ && owner_->hasAsShotWb_) {
            asShot = std::make_pair(static_cast<double>(owner_->asShotTempKelvin_), static_cast<double>(owner_->asShotTint_));
        }

        DarkroomState nextState = owner_->state_;
        const AgentApplyResult applied = AgentParameterMapper::applyChanges(
            effectiveChanges, nextState, owner_->catalog_, mode, units, confirmLargeJump,
            owner_->isRasterPhoto_, asShot, session_.windowId()
        );

        const bool stateChanged = !(nextState.params == owner_->state_.params) ||
                                  nextState.lookKind != owner_->state_.lookKind ||
                                  nextState.lookId != owner_->state_.lookId ||
                                  nextState.masterRecipeSettingsVersion != owner_->state_.masterRecipeSettingsVersion;
        const QString photoKey = canonicalExistingPath(owner_->currentPath_);

        // 零变化不建撤销步、不写库、也不建“Before agent edit”基线快照。
        if (!stateChanged) {
            const QString existingSnapId = session_.hasBaselineSnapshot(sessionId, photoKey)
                ? session_.baselineSnapshot(sessionId, photoKey).snapshotId
                : QString();
            const QString stepDetail = applied.maskRefused && !applied.maskRefusalUi.isEmpty()
                ? applied.maskRefusalUi : owner_->trKey(QStringLiteral("未变化"));
            session_.updateStep(stepIdx, stepTitle, stepDetail, QStringLiteral("completed"));
            const QJsonObject fullState = AgentParameterMapper::snapshotStatePayload(
                owner_->state_, owner_->currentPath_, session_.windowId(),
                !owner_->isRasterPhoto_, session_.takeoverLocked(), sessionId);
            return buildApplyEditsReply(session_.windowId(), sessionId, existingSnapId, {},
                applied.clampedFields, applied.maskEditReply, fullState, sourceKind, sourceNote, sourceTimestampMs);
        }

        EditSnapshotSummary baselineSnap;
        bool createdNewSnapshot = false;
        if (session_.hasBaselineSnapshot(sessionId, photoKey)) {
            baselineSnap = session_.baselineSnapshot(sessionId, photoKey);
        } else {
            QString snapErr;
            if (!owner_->editStore_.ensurePreAgentBaselineSnapshot(
                    owner_->currentPath_, owner_->state_, owner_->isRasterPhoto_,
                    QStringLiteral("Before agent edit"), baselineSnap, &snapErr)) {
                throw AgentRpcException(AgentRpcErrorCode::InternalError, snapErr.isEmpty() ? QStringLiteral("Baseline snapshot failed") : snapErr);
            }
            session_.recordBaselineSnapshot(sessionId, photoKey, baselineSnap);
            createdNewSnapshot = true;
        }

        owner_->saveTimer_.stop();
        EditProvenanceRecord prov{sourceKind, sourceNote, sourceTimestampMs};
        EditWriteStamp stamp{};
        QString saveErr;
        if (!owner_->editStore_.savePhotoEditWithProvenance(
                owner_->currentPath_, nextState, owner_->isRasterPhoto_,
                prov, &saveErr, &stamp, owner_->openBaselineCaptureSharpening_)) {
            throw AgentRpcException(AgentRpcErrorCode::InternalError, saveErr.isEmpty() ? QStringLiteral("Provenance save failed") : saveErr);
        }

        const QString historyLabel = !undoGroupLabel.trimmed().isEmpty()
            ? undoGroupLabel.trimmed()
            : (sourceNote.isEmpty() ? QStringLiteral("Agent 编辑") : sourceNote);
        owner_->history_.breakGesture();
        owner_->recordHistoryBefore(historyLabel, {}, false);
        owner_->state_ = std::move(nextState);
        owner_->finalizeHistoryAfter();
        emit owner_->adjustmentsChanged();
        if (owner_->localTools_) owner_->localTools_->onExternalStateReplaced();
        if (owner_->loupe_) owner_->loupe_->onGeometryOrLensChanged();

        if (stamp.valid && owner_->storeWatcher_) {
            owner_->storeWatcher_->recordSelfWriteStamp(
                stamp.editsNotifySeq, stamp.editsJsonSha256, createdNewSnapshot ? 2u : 1u);
        }
        owner_->lastCommittedState_ = owner_->state_;
        ++owner_->editGeneration_;
        owner_->lastCommittedGeneration_ = owner_->editGeneration_;
        owner_->dirtySave_ = false;
        owner_->saveStatusText_ = owner_->trKey(QStringLiteral("已保存"));
        emit owner_->persistenceChanged();
        ThumbnailCache::shared().invalidatePhoto(owner_->currentPath_);
        if (owner_->workspaceModel_.bumpPhotoRevision(owner_->currentPath_)) {
            owner_->syncFolderViewFieldsFromWorkspace();
            if (owner_->workflow_) owner_->workflow_->onFolderChanged();
            emit owner_->folderChanged();
        }
        owner_->scheduleRender(false);

        const QString stepDetail = applied.maskRefused && !applied.maskRefusalUi.isEmpty()
            ? applied.maskRefusalUi : applied.appliedFields.join(QStringLiteral(", "));
        session_.updateStep(stepIdx, stepTitle, stepDetail, QStringLiteral("completed"));
        const QJsonObject fullState = AgentParameterMapper::snapshotStatePayload(
            owner_->state_, owner_->currentPath_, session_.windowId(),
            !owner_->isRasterPhoto_, session_.takeoverLocked(), sessionId);
        return buildApplyEditsReply(session_.windowId(), sessionId, baselineSnap.snapshotId,
            applied.appliedFields, applied.clampedFields, applied.maskEditReply, fullState,
            sourceKind, sourceNote, sourceTimestampMs);
    } catch (const AgentRpcException& ex) {
        session_.updateStep(stepIdx, stepTitle, ex.uiMessage(), QStringLiteral("failed"));
        throw;
    }
}

}  // namespace rawlab
