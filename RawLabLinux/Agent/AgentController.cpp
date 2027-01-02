#include "AgentController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/Ui/ParameterInputGuard.h"
#include "Bridge/LocalizedText.h"
#include "../Workspace/ThumbnailCache.h"

#include <QCoreApplication>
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

// reason 是 photo_mismatch 或 photo_changed，见 docs/design/agent-ipc-v1.md 3.3。
AgentRpcException otherPhotoError(const QString& reason, const QString& message) {
    return AgentRpcException(AgentRpcErrorCode::InvalidParams, message, QJsonObject{{QStringLiteral("reason"), reason}},
                             localizedText(QStringLiteral("AI 助手的修改是给另一张照片的，没有应用。")));
}

AgentRpcException photoMismatchError() {
    return otherPhotoError(QStringLiteral("photo_mismatch"), QStringLiteral(
        "Another photo is open than the one this edit was made for; call get_state and check photo_path before you edit"));
}

}  // namespace

AgentController::AgentController(DevelopController* owner, QObject* parent)
    : QObject(parent), owner_(owner), session_(this), server_(this), lifetime_(std::make_shared<AsyncLifetime>()) {
    lifetime_->ptr = this;
    noticeTimer_.setSingleShot(true);
    noticeTimer_.setInterval(8000);
    connect(&noticeTimer_, &QTimer::timeout, this, &AgentController::clearStatusNotice);
    session_.setWindowId(AgentIpcServer::generateWindowId());
    connect(&session_, &AgentSessionController::stateChanged, this, [this]() {
        if (session_.takeoverLocked()) ParameterInputGuard::cancelPendingInputs();
        emit stateChanged();
    });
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

void AgentController::clearStatusNotice() {
    noticeTimer_.stop();
    if (statusNotice_.isEmpty()) return;
    statusNotice_.clear();
    emit stateChanged();
}

void AgentController::onActivePhotoChanged(const QString& photoPath) {
    clearStatusNotice();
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
    ParameterInputGuard::cancelPendingInputs();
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
    session_.stopActiveTakeover();
    if (hadBaseline && !snap.snapshotId.isEmpty() && owner_ && owner_->hasPhoto_) {
        session_.showRecentEditBanner(snap.snapshotId, owner_->currentPath_, lastOutcomeText());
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
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty() || !owner_->editsRead_ ||
        owner_->editingBlockedByIdentityDecision()) return false;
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

bool AgentController::isOpenPhoto(const QString& path) const {
    return owner_ && owner_->hasPhoto_ && canonicalExistingPath(path) == canonicalExistingPath(owner_->currentPath_);
}

void AgentController::verifyTargetPhotoMatches(const QJsonObject& params) const {
    const QString target = params.value(QStringLiteral("target_photo_path")).toString().trimmed();
    if (target.isEmpty() || !owner_ || !owner_->hasPhoto_) return;
    if (!isOpenPhoto(target)) throw photoMismatchError();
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
            session_.rememberRead(canonicalExistingPath(path), st.params.localMasks);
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
                session_.showRecentEditBanner(snap.snapshotId, owner_->currentPath_, lastOutcomeText());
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
    ApplyEditsRequest request;
    request.sessionId = params.value(QStringLiteral("session_id")).toString().trimmed();
    if (session_.isSessionRevoked(request.sessionId)) {
        throw AgentRpcException(AgentRpcErrorCode::UserRevoked, QStringLiteral("Agent takeover session was revoked by user"));
    }
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("No photo is currently open"));
    }
    // 没写目标时，修改是给 Agent 最后读取的那张照片做的。
    QString target = params.value(QStringLiteral("target_photo_path")).toString().trimmed();
    if (target.isEmpty()) target = session_.readPhoto();
    if (!target.isEmpty() && !isOpenPhoto(target)) {
        const AgentRpcException mismatch = photoMismatchError();
        showOutcome(mismatch.uiMessage());
        throw mismatch;
    }
    request.photo = canonicalExistingPath(owner_->currentPath_);

    if (!params.value(QStringLiteral("changes")).isObject()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("apply_edits requires a changes object"));
    }
    request.changes = params.value(QStringLiteral("changes")).toObject();
    if (params.contains(QStringLiteral("mask_stack"))) {
        request.maskStack = params.value(QStringLiteral("mask_stack"));
    }
    if (!params.value(QStringLiteral("provenance")).isObject()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("apply_edits requires provenance object"));
    }
    validateProvenance(params.value(QStringLiteral("provenance")).toObject(),
                       request.sourceKind, request.sourceNote, request.sourceTimestampMs);
    if (owner_->exporting_ || owner_->cropToolActive_) {
        showOutcome(localizedText(QStringLiteral("AI 助手的修改没有应用。")));
        throw AgentRpcException(AgentRpcErrorCode::Busy, QStringLiteral("Editor is currently busy exporting or in crop mode"));
    }
    if (!owner_->editsRead_) {
        const QString uiMsg = localizedText(QStringLiteral("无法读取已保存的调整，原有记录未被覆盖。"));
        showOutcome(uiMsg);
        throw AgentRpcException(
            AgentRpcErrorCode::Busy,
            QStringLiteral("Saved edits for the open photo were not read because the file was missing on open; retry loading the photo first"),
            {},
            uiMsg
        );
    }
    if (owner_->editingBlockedByIdentityDecision()) {
        const QString uiMsg = localizedText(QStringLiteral("这个位置的照片内容变了：可能被别的软件改写过，也可能换成了另一张照片。"));
        showOutcome(uiMsg);
        throw AgentRpcException(
            AgentRpcErrorCode::Busy,
            QStringLiteral("Waiting for the user to decide whether to keep previous adjustments for the open photo"),
            {},
            uiMsg
        );
    }

    if (request.sessionId.isEmpty()) {
        request.sessionId = session_.takeoverActive() && !session_.activeSessionId().isEmpty()
            ? session_.activeSessionId()
            : QStringLiteral("ipc-%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(12));
    }
    request.mode = params.value(QStringLiteral("mode")).toString(QStringLiteral("diff"));
    request.units = params.value(QStringLiteral("units")).toString(QStringLiteral("ui"));
    request.confirmLargeJump = params.value(QStringLiteral("confirm_large_jump")).toBool(false);
    request.undoGroupLabel = params.value(QStringLiteral("undo_group_label")).toString();
    request.startsTakeover = !session_.takeoverActive();

    QPointer<AgentController> self(this);
    session_.requestTakeoverApproval(
        request.sessionId,
        request.sourceKind,
        request.sourceNote,
        owner_->fileName_,
        [self, request, reply = std::move(reply)](
            bool approved,
            AgentRpcErrorCode errCode,
            const QString& errMsg,
            const QString& uiMessage
        ) mutable {
            if (!self) return;
            try {
                // 换照片时弹窗跟着关掉，那不是用户拒绝，由后面的检查报 photo_changed。
                if (!approved && self->isOpenPhoto(request.photo)) {
                    if (!uiMessage.isEmpty()) self->recordFailure(request, uiMessage);
                    throw AgentRpcException(errCode, errMsg);
                }
                reply(self->executeApprovedApplyEdits(request), nullptr);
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

// 没有写入照片的每一次失败，都在步骤、横条和状态栏里用界面语言说一遍。
void AgentController::recordFailure(const ApplyEditsRequest& request, const QString& reason) {
    const QString notApplied = localizedText(QStringLiteral("AI 助手的修改没有应用。"));
    const QString text = reason.isEmpty() ? notApplied : reason;
    session_.appendStep(request.sourceNote.isEmpty() ? notApplied : request.sourceNote, text,
                        QStringLiteral("failed"), request.sourceKind, text);
    showOutcome(text);
}

QJsonObject AgentController::executeApprovedApplyEdits(const ApplyEditsRequest& request) {
    try {
        requireStillApplicable(request);
        return applyToOpenPhoto(request);
    } catch (const AgentRpcException& ex) {
        recordFailure(request, ex.uiMessage());
        throw;
    } catch (const std::exception&) {
        recordFailure(request, {});
        throw;
    }
}

// 等待批准期间照片、蒙版和窗口都可能变了。从这里到写入都在界面线程上一口气做完。
void AgentController::requireStillApplicable(const ApplyEditsRequest& request) {
    try {
        if (!isOpenPhoto(request.photo)) {
            throw otherPhotoError(QStringLiteral("photo_changed"), QStringLiteral(
                "The photo was switched before the edit could be applied; call get_state before you edit"));
        }
        if (session_.isSessionRevoked(request.sessionId)) {
            throw AgentRpcException(AgentRpcErrorCode::UserRevoked, QStringLiteral("Agent takeover session was revoked by user"));
        }
        if (owner_->exporting_ || owner_->cropToolActive_) {
            throw AgentRpcException(
                AgentRpcErrorCode::Busy,
                QStringLiteral("Editor became busy exporting or in crop mode before apply executed")
            );
        }
        if (!owner_->editsRead_) {
            const QString uiMsg = localizedText(QStringLiteral("无法读取已保存的调整，原有记录未被覆盖。"));
            throw AgentRpcException(
                AgentRpcErrorCode::Busy,
                QStringLiteral("Saved edits for the open photo were not read because the file was missing on open; retry loading the photo first"),
                {},
                uiMsg
            );
        }
        if (owner_->editingBlockedByIdentityDecision()) {
            const QString uiMsg = localizedText(QStringLiteral("这个位置的照片内容变了：可能被别的软件改写过，也可能换成了另一张照片。"));
            throw AgentRpcException(
                AgentRpcErrorCode::Busy,
                QStringLiteral("Waiting for the user to decide whether to keep previous adjustments for the open photo"),
                {},
                uiMsg
            );
        }
        takeInExternalSave();
    } catch (const AgentRpcException&) {
        if (request.startsTakeover) session_.releaseTakeover(request.sessionId, false);
        throw;
    }
    if (owner_->localTools_ && owner_->localTools_->activeTool() != 0 && !owner_->localTools_->objectOpen()) {
        owner_->localTools_->deactivateTools();
    }
}

// 别的程序刚保存的内容先读进来，再在上面合并；读不进来就不写，绝不盖掉它。
void AgentController::takeInExternalSave() {
    const bool drained = owner_->editStore_.drainPendingSaves(5000);
    // 自己刚写完的保存先在界面线程登记：没登记时磁盘检查会往后推，别的程序紧跟着写的内容就漏掉了。
    QCoreApplication::sendPostedEvents(QCoreApplication::instance(), QEvent::MetaCall);
    owner_->checkExternalStoreNow();
    if (!drained || owner_->hasPendingExternalState_) {
        throw AgentRpcException(
            AgentRpcErrorCode::Busy,
            QStringLiteral("Another program has saved this photo while it has unsaved changes here; try again after the user has decided")
        );
    }
}

// 排着队的自动保存先做完，否则它马上会用“已保存”盖掉这句话。
void AgentController::showOutcome(const QString& text) {
    if (owner_->saveTimer_.isActive()) (void)owner_->flushPendingSave();
    owner_->saveStatusText_ = text;
    owner_->saveError_ = false;
    if (owner_->exporting_) {
        if (statusNotice_ != text) {
            statusNotice_ = text;
            emit stateChanged();
        }
        noticeTimer_.start();
    } else {
        clearStatusNotice();
        if (!owner_->exportStatusMessage_.isEmpty()) {
            owner_->exportStatusMessage_.clear();
            emit owner_->exportStateChanged();
        }
    }
    emit owner_->persistenceChanged();
}

QString AgentController::lastOutcomeText() const {
    return session_.lastStepSummary().isEmpty() ? localizedText(QStringLiteral("已应用")) : session_.lastStepSummary();
}

QJsonObject AgentController::applyToOpenPhoto(const ApplyEditsRequest& request) {
    const QString& sessionId = request.sessionId;
    const QString& photoKey = request.photo;
    // 审批通过后再用当前最新蒙版合并 mask_stack，避免审批期间用户改动的蒙版被过期状态覆盖。
    QJsonObject effectiveChanges = request.changes;
    if (request.maskStack.has_value()) {
        AgentParameterMapper::addMaskStack(effectiveChanges, *request.maskStack, owner_->state_.params.localMasks);
    }

    std::optional<std::pair<double, double>> asShot;
    if (!owner_->isRasterPhoto_ && owner_->hasAsShotWb_) {
        asShot = std::make_pair(static_cast<double>(owner_->asShotTempKelvin_), static_cast<double>(owner_->asShotTint_));
    }

    const LocalMaskStackState* knownMasks = session_.readMasks(photoKey);
    const bool aiPreparing = owner_->ai_ != nullptr &&
        (owner_->ai_->phase() == AiDenoiseController::Phase::Preparing || owner_->ai_->requested());
    DarkroomState nextState = owner_->state_;
    const AgentApplyResult applied = AgentParameterMapper::applyChanges(
        effectiveChanges, nextState, owner_->catalog_, request.mode, request.units, request.confirmLargeJump,
        owner_->isRasterPhoto_, asShot, session_.windowId(), knownMasks, std::nullopt, aiPreparing
    );

    const bool stateChanged = !(nextState.params == owner_->state_.params) ||
                              nextState.lookKind != owner_->state_.lookKind ||
                              nextState.lookId != owner_->state_.lookId ||
                              nextState.masterRecipeSettingsVersion != owner_->state_.masterRecipeSettingsVersion ||
                              nextState.recipeOverlay != owner_->state_.recipeOverlay ||
                              nextState.opticalDiffusion.toJson(false) != owner_->state_.opticalDiffusion.toJson(false) ||
                              nextState.filmEmulsion.toJson(false) != owner_->state_.filmEmulsion.toJson(false);
    const auto recordStep = [&](const QString& untitled, const QString& detail, const QString& status) {
        session_.appendStep(request.sourceNote.isEmpty() ? untitled : request.sourceNote, detail, status,
                            request.sourceKind, applied.maskRefusalUi);
    };
    const auto buildReply = [&](const QString& baselineId, const QStringList& appliedFields) {
        const QJsonObject fullState = AgentParameterMapper::snapshotStatePayload(
            owner_->state_, owner_->currentPath_, session_.windowId(),
            !owner_->isRasterPhoto_, session_.takeoverLocked(), sessionId);
        return buildApplyEditsReply(session_.windowId(), sessionId, baselineId, appliedFields, applied.clampedFields,
            applied.maskEditReply, fullState, request.sourceKind, request.sourceNote, request.sourceTimestampMs);
    };

    // 零变化不建撤销步、不写库、也不建“Before agent edit”基线快照。
    if (!stateChanged) {
        session_.rememberEdit(photoKey, owner_->state_.params.localMasks, owner_->state_.params.localMasks);
        const QString unchanged = localizedText(QStringLiteral("未变化"));
        const QString detail = applied.maskRefused ? applied.maskRefusalUi : unchanged;
        recordStep(unchanged, detail, applied.maskRefused ? QStringLiteral("failed") : QStringLiteral("completed"));
        showOutcome(detail);
        return buildReply(session_.baselineSnapshot(sessionId, photoKey).snapshotId, {});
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
    EditProvenanceRecord prov{request.sourceKind, request.sourceNote, request.sourceTimestampMs};
    EditWriteStamp stamp{};
    QString saveErr;
    if (!owner_->editStore_.savePhotoEditWithProvenance(
            owner_->currentPath_, nextState, owner_->isRasterPhoto_,
            prov, &saveErr, &stamp, owner_->openBaselineCaptureSharpening_)) {
        throw AgentRpcException(AgentRpcErrorCode::InternalError, saveErr.isEmpty() ? QStringLiteral("Provenance save failed") : saveErr);
    }

    session_.rememberEdit(photoKey, owner_->state_.params.localMasks, nextState.params.localMasks);
    const QString historyLabel = !request.undoGroupLabel.trimmed().isEmpty()
        ? request.undoGroupLabel.trimmed()
        : (request.sourceNote.isEmpty() ? QStringLiteral("Agent 编辑") : request.sourceNote);
    owner_->history_.breakGesture();
    owner_->recordHistoryBefore(historyLabel, {}, false);
    owner_->state_ = std::move(nextState);
    owner_->finalizeHistoryAfter();
    emit owner_->adjustmentsChanged();
    if (owner_->localTools_) owner_->localTools_->onExternalStateReplaced();
    if (owner_->loupe_) owner_->loupe_->onGeometryOrLensChanged();

    if (stamp.valid && owner_->storeWatcher_) {
        owner_->storeWatcher_->recordSelfWriteStamp(
            stamp.editsNotifySeq, createdNewSnapshot ? 2u : 1u);
    }
    owner_->lastCommittedState_ = owner_->state_;
    ++owner_->editGeneration_;
    owner_->lastCommittedGeneration_ = owner_->editGeneration_;
    owner_->dirtySave_ = false;
    showOutcome(applied.maskRefused ? applied.maskRefusalUi : localizedText(QStringLiteral("已保存")));
    ThumbnailCache::shared().invalidatePhoto(owner_->currentPath_);
    if (owner_->workspaceModel_.bumpPhotoRevision(owner_->currentPath_)) {
        owner_->syncFolderViewFieldsFromWorkspace();
        if (owner_->workflow_) owner_->workflow_->onFolderChanged();
        emit owner_->folderChanged();
    }
    owner_->scheduleRender(false);

    QString detail = applied.appliedFields.join(QStringLiteral(", "));
    if (applied.maskRefused) detail += QStringLiteral(" · ") + applied.maskRefusalUi;
    recordStep(localizedText(QStringLiteral("已应用")), detail, QStringLiteral("completed"));
    return buildReply(baselineSnap.snapshotId, applied.appliedFields);
}

}  // namespace rawlab
