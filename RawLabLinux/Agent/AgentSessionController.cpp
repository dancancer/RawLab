#include "AgentSessionController.h"

#include "AgentMaskMapper.h"
#include "Bridge/LocalizedText.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <set>
#include <string>

namespace rawlab {

namespace {

std::string baselineMapKey(const QString& sessionId, const QString& photoKey) {
    return (sessionId + QStringLiteral("|") + photoKey).toStdString();
}

QString friendlySourceLabel(const QString& sourceKind) {
    if (sourceKind == QStringLiteral("agent_mcp")) return QStringLiteral("MCP Agent");
    if (sourceKind == QStringLiteral("agent_cli")) return QStringLiteral("CLI Agent");
    if (sourceKind == QStringLiteral("agent_assistant")) return QStringLiteral("Darkroom Assistant");
    return sourceKind.isEmpty() ? QStringLiteral("Agent") : sourceKind;
}

}  // namespace

AgentSessionController::AgentSessionController(QObject* parent) : QObject(parent) {
    confirmDeadlineTimer_.setSingleShot(true);
    connect(&confirmDeadlineTimer_, &QTimer::timeout, this, &AgentSessionController::onConfirmTimeout);
    confirmTickTimer_.setInterval(1000);
    connect(&confirmTickTimer_, &QTimer::timeout, this, &AgentSessionController::onConfirmCountdownTick);
}

void AgentSessionController::setDataDir(const QString& dataDir) {
    dataDir_ = dataDir;
    loadSettings();
}

void AgentSessionController::setWindowId(const QString& windowId) {
    if (windowId_ != windowId) {
        windowId_ = windowId;
        emit stateChanged();
    }
}

QString AgentSessionController::settingsFilePath() const {
    if (dataDir_.isEmpty()) return {};
    return QDir(dataDir_).filePath(QStringLiteral("Agent/agent_settings.json"));
}

void AgentSessionController::loadSettings() {
    const QString path = settingsFilePath();
    if (path.isEmpty()) return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return;
    const bool enabled = doc.object().value(QStringLiteral("external_takeover_enabled")).toBool(true);
    if (externalTakeoverEnabled_ != enabled) {
        externalTakeoverEnabled_ = enabled;
        emit settingsChanged();
        emit stateChanged();
    }
}

void AgentSessionController::saveSettings() const {
    const QString path = settingsFilePath();
    if (path.isEmpty()) return;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QJsonObject obj;
    obj.insert(QStringLiteral("schema_version"), 1);
    obj.insert(QStringLiteral("external_takeover_enabled"), externalTakeoverEnabled_);
    QSaveFile save(path);
    if (save.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        save.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
        (void)save.commit();
    }
}

void AgentSessionController::setExternalTakeoverEnabled(bool enabled) {
    if (externalTakeoverEnabled_ == enabled) return;
    externalTakeoverEnabled_ = enabled;
    saveSettings();
    if (!enabled) {
        stopActiveTakeover();
    }
    emit settingsChanged();
    emit stateChanged();
}

void AgentSessionController::ensureExternalTakeoverEnabled() const {
    if (!externalTakeoverEnabled_) {
        throw AgentRpcException(
            AgentRpcErrorCode::PermissionDenied,
            QStringLiteral("External agent window takeover is disabled in RawLab settings")
        );
    }
}

bool AgentSessionController::isSessionApproved(const QString& sessionId) const {
    return !sessionId.isEmpty() && approvedSessions_.contains(sessionId);
}

bool AgentSessionController::isSessionRevoked(const QString& sessionId) const {
    return !sessionId.isEmpty() && revokedSessions_.contains(sessionId);
}

void AgentSessionController::setConfirmTimeoutMsForTest(int timeoutMs) {
    confirmTimeoutMs_ = std::max(50, timeoutMs);
}

QVariantList AgentSessionController::stepsModel() const {
    QVariantList list;
    list.reserve(static_cast<qsizetype>(steps_.size()));
    for (const auto& step : steps_) {
        list.append(step.toVariantMap());
    }
    return list;
}

void AgentSessionController::requestTakeoverApproval(
    const QString& sessionId,
    const QString& sourceKind,
    const QString& sourceNote,
    const QString& photoName,
    ApprovalCallback callback
) {
    if (!externalTakeoverEnabled_) {
        callback(false, AgentRpcErrorCode::PermissionDenied, QStringLiteral("External agent takeover is disabled"), {});
        return;
    }
    if (revokedSessions_.contains(sessionId)) {
        callback(false, AgentRpcErrorCode::UserRevoked, QStringLiteral("Agent takeover session was revoked by user"), {});
        return;
    }
    if (takeoverActive_ && !activeSessionId_.isEmpty() && activeSessionId_ != sessionId) {
        callback(false, AgentRpcErrorCode::Busy, QStringLiteral("Another agent takeover session currently holds the window lock"), {});
        return;
    }
    if (confirmationPending_) {
        callback(false, AgentRpcErrorCode::Busy, QStringLiteral("A takeover confirmation modal is already pending"), {});
        return;
    }
    if (approvedSessions_.contains(sessionId)) {
        takeoverActive_ = true;
        takeoverLocked_ = true;
        activeSessionId_ = sessionId;
        activeSourceKind_ = sourceKind;
        activeSourceLabel_ = friendlySourceLabel(sourceKind);
        if (!sourceNote.isEmpty()) {
            lastStepSummary_ = sourceNote;
        }
        emit stateChanged();
        callback(true, AgentRpcErrorCode::InternalError, {}, {});
        return;
    }

    confirmationPending_ = true;
    pendingSessionId_ = sessionId;
    pendingSourceKind_ = sourceKind;
    pendingSourceNote_ = sourceNote;
    pendingPhotoName_ = photoName;
    pendingRemainingSeconds_ = std::max(1, (confirmTimeoutMs_ + 999) / 1000);
    pendingCallback_ = std::move(callback);

    confirmDeadlineTimer_.start(confirmTimeoutMs_);
    confirmTickTimer_.start();
    emit stateChanged();
}

void AgentSessionController::allowPendingTakeover() {
    if (!confirmationPending_) return;
    const QString sid = pendingSessionId_;
    const QString kind = pendingSourceKind_;
    const QString note = pendingSourceNote_;
    approvedSessions_.insert(sid);
    revokedSessions_.remove(sid);
    takeoverActive_ = true;
    takeoverLocked_ = true;
    activeSessionId_ = sid;
    activeSourceKind_ = kind;
    activeSourceLabel_ = friendlySourceLabel(kind);
    lastStepSummary_ = note;
    recentBannerVisible_ = false;
    finishPendingApproval(true, AgentRpcErrorCode::InternalError, {});
}

void AgentSessionController::denyPendingTakeover() {
    if (!confirmationPending_) return;
    revokedSessions_.insert(pendingSessionId_);
    approvedSessions_.remove(pendingSessionId_);
    finishPendingApproval(false, AgentRpcErrorCode::UserRevoked, QStringLiteral("Agent takeover was denied by the user"));
}

void AgentSessionController::cancelPendingTakeover(AgentRpcErrorCode errCode, const QString& reasonMsg) {
    if (!confirmationPending_) return;
    finishPendingApproval(false, errCode, reasonMsg, localizedText(QStringLiteral("AI 助手的修改没有应用。")));
}

void AgentSessionController::shutdownSilently() {
    confirmDeadlineTimer_.stop();
    confirmTickTimer_.stop();
    pendingCallback_ = {};
    confirmationPending_ = false;
    takeoverActive_ = false;
    takeoverLocked_ = false;
    pendingSessionId_.clear();
    activeSessionId_.clear();
}

void AgentSessionController::onConfirmCountdownTick() {
    if (!confirmationPending_) {
        confirmTickTimer_.stop();
        return;
    }
    if (pendingRemainingSeconds_ > 0) {
        --pendingRemainingSeconds_;
        emit stateChanged();
    }
}

void AgentSessionController::onConfirmTimeout() {
    if (!confirmationPending_) return;
    revokedSessions_.insert(pendingSessionId_);
    approvedSessions_.remove(pendingSessionId_);
    finishPendingApproval(
        false,
        AgentRpcErrorCode::UserRevoked,
        QStringLiteral("Agent takeover authorization timed out and was declined"),
        localizedText(QStringLiteral("AI 助手的修改没有应用。"))  // 没人回答时，用户可能不知道有过这次请求
    );
}

void AgentSessionController::finishPendingApproval(bool approved, AgentRpcErrorCode errCode, const QString& errMsg, const QString& uiMessage) {
    confirmDeadlineTimer_.stop();
    confirmTickTimer_.stop();
    ApprovalCallback cb = std::move(pendingCallback_);
    pendingCallback_ = {};
    confirmationPending_ = false;
    pendingSessionId_.clear();
    pendingSourceKind_.clear();
    pendingSourceNote_.clear();
    pendingPhotoName_.clear();
    pendingRemainingSeconds_ = kDefaultConfirmTimeoutSeconds;
    emit stateChanged();
    if (cb) {
        cb(approved, errCode, errMsg, uiMessage);
    }
}

void AgentSessionController::stopActiveTakeover() {
    if (confirmationPending_) {
        revokedSessions_.insert(pendingSessionId_);
        approvedSessions_.remove(pendingSessionId_);
        finishPendingApproval(false, AgentRpcErrorCode::UserRevoked, QStringLiteral("Agent takeover stopped by user"));
    }
    if (!activeSessionId_.isEmpty()) {
        revokedSessions_.insert(activeSessionId_);
        approvedSessions_.remove(activeSessionId_);
    }
    endActiveTakeover();
}

// 接管结束就忘掉这次的基准和 Agent 看过的蒙版：同一个会话编号再来时，基准从那时的照片重新开始，已有的蒙版要先读再改。
// 照片还记着，迟到的修改才不会落到另一张照片上。
void AgentSessionController::endActiveTakeover() {
    takeoverActive_ = false;
    takeoverLocked_ = false;
    activeSessionId_.clear();
    activeSourceKind_.clear();
    activeSourceLabel_.clear();
    baselineBySessionPhoto_.clear();
    readMasks_.reset();
    emit stateChanged();
}

void AgentSessionController::releaseTakeover(const QString& sessionId, bool revoke) {
    const QString target = sessionId.isEmpty() ? activeSessionId_ : sessionId;
    if (revoke && !target.isEmpty()) {
        revokedSessions_.insert(target);
        approvedSessions_.remove(target);
    }
    if (confirmationPending_ && (sessionId.isEmpty() || pendingSessionId_ == sessionId)) {
        if (revoke && !pendingSessionId_.isEmpty()) {
            revokedSessions_.insert(pendingSessionId_);
            approvedSessions_.remove(pendingSessionId_);
        }
        finishPendingApproval(false, AgentRpcErrorCode::UserRevoked, QStringLiteral("Agent takeover stopped"));
    }
    if (takeoverActive_ && (sessionId.isEmpty() || activeSessionId_ == sessionId)) endActiveTakeover();
}

bool AgentSessionController::hasBaselineSnapshot(const QString& sessionId, const QString& photoKey) const {
    return baselineBySessionPhoto_.find(baselineMapKey(sessionId, photoKey)) != baselineBySessionPhoto_.end();
}

EditSnapshotSummary AgentSessionController::baselineSnapshot(const QString& sessionId, const QString& photoKey) const {
    auto it = baselineBySessionPhoto_.find(baselineMapKey(sessionId, photoKey));
    return it == baselineBySessionPhoto_.end() ? EditSnapshotSummary{} : it->second;
}

void AgentSessionController::recordBaselineSnapshot(
    const QString& sessionId,
    const QString& photoKey,
    const EditSnapshotSummary& snap
) {
    baselineBySessionPhoto_[baselineMapKey(sessionId, photoKey)] = snap;
}

void AgentSessionController::rememberRead(const QString& photo, const LocalMaskStackState& masks) {
    readPhoto_ = photo;
    readMasks_ = masks;
}

// 修改前就和 Agent 认得的不同的图层是用户后来改的，它还没读到，留着旧的去比较；其余的它都认得。
void AgentSessionController::rememberEdit(
    const QString& photo, const LocalMaskStackState& before, const LocalMaskStackState& after) {
    const LocalMaskStackState* read = readMasks(photo);
    const std::vector<LocalMaskLayerState> known = read ? withMaskIds(*read).layers : std::vector<LocalMaskLayerState>{};
    const std::vector<LocalMaskLayerState> held = withMaskIds(before).layers;
    std::set<std::string> unread;
    const auto collectMissing = [&unread](const auto& layers, const auto& others) {
        for (const auto& layer : layers) {
            if (std::find(others.begin(), others.end(), layer) == others.end()) unread.insert(layer.id);
        }
    };
    collectMissing(known, held);
    collectMissing(held, known);

    LocalMaskStackState next = withMaskIds(after);
    next.layers.erase(std::remove_if(next.layers.begin(), next.layers.end(),
                                     [&](const auto& layer) { return unread.count(layer.id) != 0u; }),
                      next.layers.end());
    for (const auto& layer : known) {
        if (unread.count(layer.id) != 0u) next.layers.push_back(layer);
    }
    rememberRead(photo, next);
}

const LocalMaskStackState* AgentSessionController::readMasks(const QString& photo) const {
    return readMasks_ && readPhoto_ == photo ? &*readMasks_ : nullptr;
}

void AgentSessionController::showRecentEditBanner(
    const QString& snapshotId,
    const QString& photoPath,
    const QString& summary
) {
    recentBaselineSnapshotId_ = snapshotId;
    recentBaselinePhotoPath_ = photoPath;
    recentSummary_ = summary;
    recentBannerVisible_ = !snapshotId.isEmpty();
    emit stateChanged();
}

void AgentSessionController::dismissRecentBanner() {
    if (!recentBannerVisible_) return;
    recentBannerVisible_ = false;
    emit stateChanged();
}

void AgentSessionController::appendStep(
    const QString& title,
    const QString& detail,
    const QString& status,
    const QString& sourceKind,
    const QString& summary
) {
    AgentStepEntry entry;
    entry.stepIndex = static_cast<int>(steps_.size()) + 1;
    entry.title = title;
    entry.detail = detail;
    entry.status = status;
    entry.sourceKind = sourceKind;
    entry.timestampText = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    steps_.push_back(entry);
    lastStepSummary_ = summary.isEmpty() ? title : summary;
    emit stepsChanged();
    emit stateChanged();
}

void AgentSessionController::clearSteps() {
    if (steps_.empty()) return;
    steps_.clear();
    lastStepSummary_.clear();
    emit stepsChanged();
    emit stateChanged();
}

}  // namespace rawlab
