#include "AgentController.h"
#include "Bridge/DevelopController.h"
#include "Bridge/DevelopWorker.h"
#include "Bridge/Rfb1Encoder.h"
#include "../Workspace/ThumbnailCache.h"

#include <QBuffer>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QMetaObject>
#include <QPointer>
#include <QUuid>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits.h>
#include <thread>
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

bool renderZeroWritePreviewOnThread(
    const std::string& photoPath,
    const DarkroomState& candidateState,
    const std::string& editStateJson,
    bool isRaster,
    uint32_t maxEdge,
    sony2fuji_gpu_mode gpuMode,
    const std::string& lensDbPath,
    QImage& outImage,
    std::array<uint32_t, 768>& outBins,
    bool& outHasBins,
    QString& outError
) {
    outHasBins = false;
    sony2fuji_session* sess = nullptr;
    if (sony2fuji_session_create(&sess) != SONY2FUJI_STATUS_OK || sess == nullptr) {
        outError = QStringLiteral("Failed to create offscreen preview session");
        return false;
    }

    struct Guard {
        sony2fuji_session* s = nullptr;
        sony2fuji_buffer raster{};
        ~Guard() {
            sony2fuji_release_buffer(&raster);
            if (s) sony2fuji_session_destroy(s);
        }
    } guard{sess, {}};

    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = gpuMode;
    (void)sony2fuji_session_set_gpu_config(sess, &gpu);
    if (!lensDbPath.empty()) {
        (void)sony2fuji_session_set_lens_database(sess, lensDbPath.c_str());
    }

    if (isRaster) {
        if (sony2fuji_load_display_image(photoPath.c_str(), &guard.raster) != SONY2FUJI_STATUS_OK ||
            guard.raster.data == nullptr) {
            outError = QStringLiteral("Failed to load raster photo for zero-write preview");
            return false;
        }
    }

    sony2fuji_status commitSt = SONY2FUJI_STATUS_OK;
    if (!editStateJson.empty()) {
        commitSt = sony2fuji_apply_params_json(sess, editStateJson.c_str());
    } else {
        const std::vector<uint8_t> frame = encodeFullSnapshot(candidateState.params);
        commitSt = sony2fuji_apply_params_binary(sess, frame.data(), frame.size());
    }
    if (commitSt != SONY2FUJI_STATUS_OK) {
        outError = QStringLiteral("Failed to apply candidate parameters for zero-write preview");
        return false;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
    opts.long_edge = maxEdge;
    if (isRaster) {
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixel_format = guard.raster.pixel_format;
        opts.input_pixels = guard.raster.data;
        opts.input_width = guard.raster.width;
        opts.input_height = guard.raster.height;
        opts.input_is_linear = 0;
    } else {
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = photoPath.c_str();
    }

    sony2fuji_buffer outBuf{};
    const sony2fuji_status renderSt = sony2fuji_session_render_committed(sess, &opts, &outBuf, nullptr);
    if (renderSt != SONY2FUJI_STATUS_OK || outBuf.data == nullptr || outBuf.width == 0u || outBuf.height == 0u) {
        sony2fuji_release_buffer(&outBuf);
        outError = QStringLiteral("Zero-write preview render failed");
        return false;
    }

    uint32_t sh = 0u;
    uint32_t hi = 0u;
    if (sony2fuji_analyze_image(&outBuf, SONY2FUJI_GPU_AUTO, outBins.data(), &sh, &hi, nullptr) == SONY2FUJI_STATUS_OK) {
        outHasBins = true;
    }
    outImage = QImage(
        static_cast<const uchar*>(outBuf.data),
        static_cast<int>(outBuf.width),
        static_cast<int>(outBuf.height),
        static_cast<qsizetype>(outBuf.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
    sony2fuji_release_buffer(&outBuf);
    if (outImage.isNull()) {
        outError = QStringLiteral("Failed to copy zero-write preview image");
        return false;
    }
    return true;
}

}  // namespace

AgentController::AgentController(DevelopController* owner, QObject* parent)
    : QObject(parent), owner_(owner), session_(this), server_(this) {
    session_.setWindowId(AgentIpcServer::generateWindowId());
    connect(&session_, &AgentSessionController::stateChanged, this, &AgentController::stateChanged);
    connect(&session_, &AgentSessionController::stepsChanged, this, &AgentController::stepsChanged);
    server_.setRpcDispatcher([this](const QString& method, const QJsonObject& params, AgentIpcServer::RpcReplyFn reply) {
        dispatchRpc(method, params, std::move(reply));
    });
}

AgentController::~AgentController() {
    shuttingDown_.store(true, std::memory_order_release);
    session_.stopActiveTakeover();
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
    session_.allowPendingTakeover();
}

void AgentController::denyPendingTakeover() {
    session_.denyPendingTakeover();
}

void AgentController::stopActiveTakeover() {
    session_.stopActiveTakeover();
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
            handleApplyEdits(params, std::move(reply));
            return;
        }
        if (method == QStringLiteral("render_preview")) {
            handleRenderPreview(params, std::move(reply));
            return;
        }
        if (method == QStringLiteral("get_scopes")) {
            handleGetScopes(params, std::move(reply));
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
        reply({}, &errObj);
    } catch (const std::exception& ex) {
        const AgentRpcException wrapped(AgentRpcErrorCode::InternalError, QString::fromUtf8(ex.what()));
        const QJsonObject errObj = wrapped.toErrorObject(session_.windowId());
        reply({}, &errObj);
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

    if (!params.value(QStringLiteral("changes")).isObject()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("apply_edits requires a changes object"));
    }
    QJsonObject changes = params.value(QStringLiteral("changes")).toObject();
    if (params.contains(QStringLiteral("mask_stack")) && !params.value(QStringLiteral("mask_stack")).isNull()) {
        changes.insert(QStringLiteral("local.masks"), params.value(QStringLiteral("mask_stack")));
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
        [self, sessionId, changes, mode, units, confirmJump, sourceKind, sourceNote, sourceTsMs, undoLabel, reply = std::move(reply)](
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
                    sessionId, changes, mode, units, confirmJump, sourceKind, sourceNote, sourceTsMs, undoLabel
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
    const QJsonObject& changes,
    const QString& mode,
    const QString& units,
    bool confirmLargeJump,
    const QString& sourceKind,
    const QString& sourceNote,
    qint64 sourceTimestampMs,
    const QString& undoGroupLabel
) {
    const QString stepTitle = sourceNote.isEmpty()
        ? QStringLiteral("Apply %1 adjustment(s)").arg(changes.size())
        : sourceNote;
    const int stepIdx = session_.appendStep(
        stepTitle,
        QStringLiteral("%1 parameter(s)").arg(changes.size()),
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
            changes, nextState, owner_->catalog_, mode, units, confirmLargeJump,
            owner_->isRasterPhoto_, asShot, session_.windowId()
        );

        const QString photoKey = canonicalExistingPath(owner_->currentPath_);
        EditSnapshotSummary baselineSnap;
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

        EditProvenanceRecord prov;
        prov.sourceKind = sourceKind;
        prov.sourceNote = sourceNote;
        prov.sourceTimestampMs = sourceTimestampMs;
        EditWriteStamp stamp{};
        QString saveErr;
        if (!owner_->editStore_.savePhotoEditWithProvenance(
                owner_->currentPath_, owner_->state_, owner_->isRasterPhoto_,
                prov, &saveErr, &stamp, owner_->openBaselineCaptureSharpening_)) {
            throw AgentRpcException(AgentRpcErrorCode::InternalError, saveErr.isEmpty() ? QStringLiteral("Provenance save failed") : saveErr);
        }

        if (stamp.valid && owner_->storeWatcher_) {
            owner_->storeWatcher_->recordSelfWriteStamp(stamp.editsNotifySeq, stamp.editsJsonSha256);
        }
        owner_->lastCommittedState_ = owner_->state_;
        ++owner_->editGeneration_;
        owner_->lastCommittedGeneration_ = owner_->editGeneration_;
        owner_->dirtySave_ = false;
        owner_->saveStatusText_ = owner_->trKey(QStringLiteral("已保存"));
        emit owner_->persistenceChanged();
        ThumbnailCache::shared().invalidatePhoto(owner_->currentPath_);
        owner_->scheduleRender(false);

        session_.updateStep(stepIdx, stepTitle, applied.appliedFields.join(QStringLiteral(", ")), QStringLiteral("completed"));

        const QJsonObject fullState = AgentParameterMapper::snapshotStatePayload(
            owner_->state_, owner_->currentPath_, session_.windowId(),
            !owner_->isRasterPhoto_, session_.takeoverLocked(), sessionId
        );
        QJsonObject provJson;
        provJson.insert(QStringLiteral("source_kind"), sourceKind);
        provJson.insert(QStringLiteral("source_note"), sourceNote);
        provJson.insert(QStringLiteral("source_timestamp_ms"), sourceTimestampMs);

        QJsonObject out;
        out.insert(QStringLiteral("applied"), true);
        out.insert(QStringLiteral("window_id"), session_.windowId());
        out.insert(QStringLiteral("session_id"), sessionId);
        out.insert(QStringLiteral("baseline_snapshot_id"), baselineSnap.snapshotId);
        out.insert(QStringLiteral("applied_fields"), QJsonArray::fromStringList(applied.appliedFields));
        out.insert(QStringLiteral("clamped_fields"), QJsonArray::fromStringList(applied.clampedFields));
        out.insert(QStringLiteral("state_ui"), fullState.value(QStringLiteral("state_ui")).toObject());
        out.insert(QStringLiteral("provenance"), provJson);
        out.insert(QStringLiteral("state"), fullState);
        return out;
    } catch (const AgentRpcException& ex) {
        session_.updateStep(stepIdx, stepTitle, ex.qMessage(), QStringLiteral("failed"));
        throw;
    }
}

void AgentController::handleRenderPreview(const QJsonObject& params, AgentIpcServer::RpcReplyFn reply) {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("No photo is currently open"));
    }
    verifyTargetPhotoMatches(params);

    QJsonObject rawChanges;
    QString units = params.value(QStringLiteral("units")).toString(QStringLiteral("ui"));
    QString mode = params.value(QStringLiteral("mode")).toString(QStringLiteral("diff"));
    if (params.value(QStringLiteral("adjustments_override")).isObject()) {
        const QJsonObject ov = params.value(QStringLiteral("adjustments_override")).toObject();
        if (ov.value(QStringLiteral("changes")).isObject()) {
            rawChanges = ov.value(QStringLiteral("changes")).toObject();
            units = ov.value(QStringLiteral("units")).toString(units);
            mode = ov.value(QStringLiteral("mode")).toString(mode);
        } else {
            rawChanges = ov;
        }
        if (ov.contains(QStringLiteral("mask_stack")) && !ov.value(QStringLiteral("mask_stack")).isNull()) {
            rawChanges.insert(QStringLiteral("local.masks"), ov.value(QStringLiteral("mask_stack")));
        }
    }

    std::optional<std::pair<double, double>> asShot;
    if (!owner_->isRasterPhoto_ && owner_->hasAsShotWb_) {
        asShot = std::make_pair(static_cast<double>(owner_->asShotTempKelvin_), static_cast<double>(owner_->asShotTint_));
    }
    DarkroomState candidate = owner_->state_;
    if (!rawChanges.isEmpty()) {
        (void)AgentParameterMapper::applyChanges(
            rawChanges, candidate, owner_->catalog_, mode, units, true,
            owner_->isRasterPhoto_, asShot, session_.windowId()
        );
    }

    const int rawEdge = params.contains(QStringLiteral("max_edge_px"))
        ? params.value(QStringLiteral("max_edge_px")).toInt(1024)
        : params.value(QStringLiteral("max_edge")).toInt(1024);
    const uint32_t maxEdge = static_cast<uint32_t>(std::clamp(rawEdge, 128, 2048));
    const QString format = (params.value(QStringLiteral("format")).toString(QStringLiteral("jpeg")).toLower() == QStringLiteral("png"))
        ? QStringLiteral("png")
        : QStringLiteral("jpeg");

    const std::string photoPath = owner_->currentPath_.toStdString();
    const bool isRaster = owner_->isRasterPhoto_;
    const sony2fuji_gpu_mode gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    const std::string lensDb = DevelopWorker::discoverLensDatabasePath();
    std::string editJson;
    if (candidate.requiresJsonCommit()) {
        editJson = buildCanonicalEditStateJson(candidate, owner_->catalog_, isRaster, owner_->currentPath_, nullptr);
    }
    const QString winId = session_.windowId();
    QPointer<AgentController> self(this);

    std::thread([self, photoPath, candidate, editJson, isRaster, maxEdge, gpuMode, lensDb, format, params, winId, reply = std::move(reply)]() mutable {
        QImage img;
        std::array<uint32_t, 768> bins{};
        bool hasBins = false;
        QString err;
        const bool ok = renderZeroWritePreviewOnThread(
            photoPath, candidate, editJson, isRaster, maxEdge, gpuMode, lensDb, img, bins, hasBins, err
        );

        QJsonObject resultObj;
        QJsonObject errorObj;
        bool hasError = false;
        if (!ok) {
            errorObj = AgentRpcException(AgentRpcErrorCode::InternalError, err).toErrorObject(winId);
            hasError = true;
        } else {
            try {
                const QJsonObject scopes = AgentScopesHelper::analyzeImageScopes(
                    img, hasBins ? &bins : nullptr, params, winId
                );
                QByteArray encoded;
                QBuffer buffer(&encoded);
                buffer.open(QIODevice::WriteOnly);
                const bool saved = (format == QStringLiteral("png"))
                    ? img.save(&buffer, "PNG")
                    : img.save(&buffer, "JPEG", 85);
                if (!saved || encoded.isEmpty()) {
                    throw AgentRpcException(AgentRpcErrorCode::InternalError, QStringLiteral("Failed to encode zero-write preview"));
                }
                resultObj.insert(QStringLiteral("zero_write"), true);
                resultObj.insert(QStringLiteral("window_id"), winId);
                resultObj.insert(QStringLiteral("rendition"), QStringLiteral("sdr"));
                resultObj.insert(QStringLiteral("color_space"), QStringLiteral("sRGB"));
                resultObj.insert(QStringLiteral("format"), format);
                resultObj.insert(QStringLiteral("width"), img.width());
                resultObj.insert(QStringLiteral("height"), img.height());
                resultObj.insert(QStringLiteral("mime_type"), format == QStringLiteral("png") ? QStringLiteral("image/png") : QStringLiteral("image/jpeg"));
                resultObj.insert(QStringLiteral("image_base64"), QString::fromLatin1(encoded.toBase64()));
                resultObj.insert(QStringLiteral("scopes"), scopes);
            } catch (const AgentRpcException& ex) {
                errorObj = ex.toErrorObject(winId);
                hasError = true;
            }
        }

        if (!self || self->shuttingDown_.load(std::memory_order_acquire)) return;
        QMetaObject::invokeMethod(
            self,
            [self, hasError, resultObj, errorObj, reply = std::move(reply)]() mutable {
                if (!self || self->shuttingDown_.load(std::memory_order_acquire)) return;
                reply(resultObj, hasError ? &errorObj : nullptr);
            },
            Qt::QueuedConnection
        );
    }).detach();
}

void AgentController::handleGetScopes(const QJsonObject& params, AgentIpcServer::RpcReplyFn reply) {
    if (!owner_ || !owner_->hasPhoto_ || owner_->currentPath_.isEmpty()) {
        throw AgentRpcException(AgentRpcErrorCode::InvalidParams, QStringLiteral("No photo is currently open"));
    }
    verifyTargetPhotoMatches(params);

    if (owner_->latestEditedFrame_ && !owner_->latestEditedFrame_->image.isNull()) {
        const auto frame = owner_->latestEditedFrame_;
        const QImage src = !frame->gamutImage.isNull() ? frame->gamutImage : frame->image;
        const auto* binsPtr = frame->hasHistogram ? &frame->rgbBins : nullptr;
        reply(AgentScopesHelper::analyzeImageScopes(src, binsPtr, params, session_.windowId()), nullptr);
        return;
    }

    const std::string photoPath = owner_->currentPath_.toStdString();
    const DarkroomState st = owner_->state_;
    const bool isRaster = owner_->isRasterPhoto_;
    const sony2fuji_gpu_mode gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    const std::string lensDb = DevelopWorker::discoverLensDatabasePath();
    std::string editJson;
    if (st.requiresJsonCommit()) {
        editJson = buildCanonicalEditStateJson(st, owner_->catalog_, isRaster, owner_->currentPath_, nullptr);
    }
    const QString winId = session_.windowId();
    QPointer<AgentController> self(this);

    std::thread([self, photoPath, st, editJson, isRaster, gpuMode, lensDb, params, winId, reply = std::move(reply)]() mutable {
        QImage img;
        std::array<uint32_t, 768> bins{};
        bool hasBins = false;
        QString err;
        QJsonObject resultObj;
        QJsonObject errorObj;
        bool hasError = false;
        if (!renderZeroWritePreviewOnThread(photoPath, st, editJson, isRaster, 1024u, gpuMode, lensDb, img, bins, hasBins, err)) {
            errorObj = AgentRpcException(AgentRpcErrorCode::InternalError, err).toErrorObject(winId);
            hasError = true;
        } else {
            try {
                resultObj = AgentScopesHelper::analyzeImageScopes(img, hasBins ? &bins : nullptr, params, winId);
            } catch (const AgentRpcException& ex) {
                errorObj = ex.toErrorObject(winId);
                hasError = true;
            }
        }
        if (!self || self->shuttingDown_.load(std::memory_order_acquire)) return;
        QMetaObject::invokeMethod(
            self,
            [self, hasError, resultObj, errorObj, reply = std::move(reply)]() mutable {
                if (!self || self->shuttingDown_.load(std::memory_order_acquire)) return;
                reply(resultObj, hasError ? &errorObj : nullptr);
            },
            Qt::QueuedConnection
        );
    }).detach();
}

}  // namespace rawlab
