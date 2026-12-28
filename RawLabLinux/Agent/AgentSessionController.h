#pragma once

#include "AgentProtocolTypes.h"
#include "Bridge/EditStoreBridge.h"

#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>

#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace rawlab {

class AgentSessionController : public QObject {
    Q_OBJECT

public:
    static constexpr int kDefaultConfirmTimeoutSeconds = 60;
    // uiMessage 是要说给用户听的话；用户自己拒绝时为空。
    using ApprovalCallback = std::function<void(bool approved, AgentRpcErrorCode errorCode, const QString& message, const QString& uiMessage)>;

    explicit AgentSessionController(QObject* parent = nullptr);

    void setDataDir(const QString& dataDir);
    void setWindowId(const QString& windowId);
    QString windowId() const { return windowId_; }

    bool externalTakeoverEnabled() const noexcept { return externalTakeoverEnabled_; }
    void setExternalTakeoverEnabled(bool enabled);
    void ensureExternalTakeoverEnabled() const;

    bool confirmationPending() const noexcept { return confirmationPending_; }
    QString pendingSessionId() const { return pendingSessionId_; }
    QString pendingSourceKind() const { return pendingSourceKind_; }
    QString pendingSourceNote() const { return pendingSourceNote_; }
    QString pendingPhotoName() const { return pendingPhotoName_; }
    int pendingRemainingSeconds() const noexcept { return pendingRemainingSeconds_; }

    bool takeoverActive() const noexcept { return takeoverActive_; }
    bool takeoverLocked() const noexcept { return takeoverLocked_; }
    QString activeSessionId() const { return activeSessionId_; }
    QString activeSourceKind() const { return activeSourceKind_; }
    QString activeSourceLabel() const { return activeSourceLabel_; }
    QString lastStepSummary() const { return lastStepSummary_; }

    bool recentBannerVisible() const noexcept { return recentBannerVisible_; }
    QString recentBaselineSnapshotId() const { return recentBaselineSnapshotId_; }
    QString recentBaselinePhotoPath() const { return recentBaselinePhotoPath_; }
    QString recentSummary() const { return recentSummary_; }
    QVariantList stepsModel() const;

    bool isSessionApproved(const QString& sessionId) const;
    bool isSessionRevoked(const QString& sessionId) const;
    void setConfirmTimeoutMsForTest(int timeoutMs);

    void requestTakeoverApproval(
        const QString& sessionId,
        const QString& sourceKind,
        const QString& sourceNote,
        const QString& photoName,
        ApprovalCallback callback
    );

    void allowPendingTakeover();
    void denyPendingTakeover();
    void cancelPendingTakeover(AgentRpcErrorCode errCode, const QString& reasonMsg);
    void stopActiveTakeover();
    void releaseTakeover(const QString& sessionId, bool revoke);
    void shutdownSilently();

    bool hasBaselineSnapshot(const QString& sessionId, const QString& photoKey) const;
    EditSnapshotSummary baselineSnapshot(const QString& sessionId, const QString& photoKey) const;
    void recordBaselineSnapshot(const QString& sessionId, const QString& photoKey, const EditSnapshotSummary& snap);

    // Agent 最后读过或改过的照片，和它认得的蒙版，整个窗口只有一份。照片用规范路径，没有打开照片时为空。
    void rememberRead(const QString& photo, const LocalMaskStackState& masks);
    // 一次修改处理完，before 和 after 是这次修改前后的蒙版。
    void rememberEdit(const QString& photo, const LocalMaskStackState& before, const LocalMaskStackState& after);
    QString readPhoto() const { return readPhoto_; }
    // 没读过这张照片，或接管结束后还没重新读取时为空。
    const LocalMaskStackState* readMasks(const QString& photo) const;

    void showRecentEditBanner(const QString& snapshotId, const QString& photoPath, const QString& summary);
    void dismissRecentBanner();

    // summary 是接管横条上显示的话，留空就显示标题。
    void appendStep(const QString& title, const QString& detail, const QString& status, const QString& sourceKind, const QString& summary);
    void clearSteps();

signals:
    void settingsChanged();
    void stateChanged();
    void stepsChanged();

private:
    void loadSettings();
    void saveSettings() const;
    QString settingsFilePath() const;
    void finishPendingApproval(bool approved, AgentRpcErrorCode errCode, const QString& errMsg, const QString& uiMessage = {});
    void endActiveTakeover();
    void onConfirmCountdownTick();
    void onConfirmTimeout();

    QString dataDir_;
    QString windowId_;
    bool externalTakeoverEnabled_ = true;

    bool confirmationPending_ = false;
    QString pendingSessionId_;
    QString pendingSourceKind_;
    QString pendingSourceNote_;
    QString pendingPhotoName_;
    int pendingRemainingSeconds_ = kDefaultConfirmTimeoutSeconds;
    int confirmTimeoutMs_ = kDefaultConfirmTimeoutSeconds * 1000;
    ApprovalCallback pendingCallback_;
    QTimer confirmDeadlineTimer_;
    QTimer confirmTickTimer_;

    bool takeoverActive_ = false;
    bool takeoverLocked_ = false;
    QString activeSessionId_;
    QString activeSourceKind_;
    QString activeSourceLabel_;
    QString lastStepSummary_;

    bool recentBannerVisible_ = false;
    QString recentBaselineSnapshotId_;
    QString recentBaselinePhotoPath_;
    QString recentSummary_;

    QSet<QString> approvedSessions_;
    QSet<QString> revokedSessions_;
    std::unordered_map<std::string, EditSnapshotSummary> baselineBySessionPhoto_;
    QString readPhoto_;
    std::optional<LocalMaskStackState> readMasks_;
    std::vector<AgentStepEntry> steps_;
};

}  // namespace rawlab
