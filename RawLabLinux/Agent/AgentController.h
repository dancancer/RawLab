#pragma once

#include "AgentIpcServer.h"
#include "AgentParameterMapper.h"
#include "AgentScopesHelper.h"
#include "AgentSessionController.h"

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVariantList>

#include <memory>
#include <mutex>
#include <optional>

namespace rawlab {

class DevelopController;

class AgentController : public QObject {
    Q_OBJECT

    Q_PROPERTY(bool externalTakeoverEnabled READ externalTakeoverEnabled WRITE setExternalTakeoverEnabled NOTIFY stateChanged)
    Q_PROPERTY(bool ipcRunning READ ipcRunning NOTIFY stateChanged)
    Q_PROPERTY(QString windowId READ windowId NOTIFY stateChanged)
    Q_PROPERTY(QString endpointPath READ endpointPath NOTIFY stateChanged)
    Q_PROPERTY(QString ipcDirectory READ ipcDirectory NOTIFY stateChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY stateChanged)
    Q_PROPERTY(QString statusNotice READ statusNotice NOTIFY stateChanged)

    Q_PROPERTY(bool confirmationPending READ confirmationPending NOTIFY stateChanged)
    Q_PROPERTY(QString pendingSessionId READ pendingSessionId NOTIFY stateChanged)
    Q_PROPERTY(QString pendingSourceKind READ pendingSourceKind NOTIFY stateChanged)
    Q_PROPERTY(QString pendingSourceNote READ pendingSourceNote NOTIFY stateChanged)
    Q_PROPERTY(QString pendingPhotoName READ pendingPhotoName NOTIFY stateChanged)
    Q_PROPERTY(int pendingRemainingSeconds READ pendingRemainingSeconds NOTIFY stateChanged)

    Q_PROPERTY(bool takeoverActive READ takeoverActive NOTIFY stateChanged)
    Q_PROPERTY(bool takeoverLocked READ takeoverLocked NOTIFY stateChanged)
    Q_PROPERTY(QString activeSessionId READ activeSessionId NOTIFY stateChanged)
    Q_PROPERTY(QString activeSourceKind READ activeSourceKind NOTIFY stateChanged)
    Q_PROPERTY(QString activeSourceLabel READ activeSourceLabel NOTIFY stateChanged)
    Q_PROPERTY(QString lastStepSummary READ lastStepSummary NOTIFY stateChanged)

    Q_PROPERTY(bool recentBannerVisible READ recentBannerVisible NOTIFY stateChanged)
    Q_PROPERTY(QString recentBaselineSnapshotId READ recentBaselineSnapshotId NOTIFY stateChanged)
    Q_PROPERTY(QString recentSummary READ recentSummary NOTIFY stateChanged)
    Q_PROPERTY(QVariantList stepsModel READ stepsModel NOTIFY stepsChanged)

public:
    explicit AgentController(DevelopController* owner, QObject* parent = nullptr);
    ~AgentController() override;

    void setDataDir(const QString& dataDir);
    bool startIpcServer(const QString& ipcDirOverride = {}, const QString& explicitWindowId = {});
    void stopIpcServer();
    void onActivePhotoChanged(const QString& photoPath);
    Q_INVOKABLE void markWindowActive();

    bool externalTakeoverEnabled() const noexcept { return session_.externalTakeoverEnabled(); }
    Q_INVOKABLE void setExternalTakeoverEnabled(bool enabled);
    bool ipcRunning() const noexcept { return server_.isRunning(); }
    QString windowId() const { return session_.windowId(); }
    QString endpointPath() const { return server_.socketPath(); }
    QString ipcDirectory() const { return server_.directoryPath(); }
    QString bearerToken() const { return server_.bearerToken(); }
    QString errorMessage() const { return errorMessage_; }
    QString statusNotice() const { return statusNotice_; }
    void clearStatusNotice();

    bool confirmationPending() const noexcept { return session_.confirmationPending(); }
    QString pendingSessionId() const { return session_.pendingSessionId(); }
    QString pendingSourceKind() const { return session_.pendingSourceKind(); }
    QString pendingSourceNote() const { return session_.pendingSourceNote(); }
    QString pendingPhotoName() const { return session_.pendingPhotoName(); }
    int pendingRemainingSeconds() const noexcept { return session_.pendingRemainingSeconds(); }

    bool takeoverActive() const noexcept { return session_.takeoverActive(); }
    bool takeoverLocked() const noexcept { return session_.takeoverLocked(); }
    QString activeSessionId() const { return session_.activeSessionId(); }
    QString activeSourceKind() const { return session_.activeSourceKind(); }
    QString activeSourceLabel() const { return session_.activeSourceLabel(); }
    QString lastStepSummary() const { return session_.lastStepSummary(); }

    bool recentBannerVisible() const noexcept { return session_.recentBannerVisible(); }
    QString recentBaselineSnapshotId() const { return session_.recentBaselineSnapshotId(); }
    QString recentSummary() const { return session_.recentSummary(); }
    QVariantList stepsModel() const { return session_.stepsModel(); }

    Q_INVOKABLE void allowPendingTakeover();
    Q_INVOKABLE void denyPendingTakeover();
    Q_INVOKABLE void stopActiveTakeover();
    Q_INVOKABLE bool restoreBeforeAgentEdit();
    Q_INVOKABLE void dismissRecentBanner();
    Q_INVOKABLE void clearStepLog();

    void setConfirmTimeoutMsForTest(int timeoutMs);

signals:
    void stateChanged();
    void stepsChanged();

private:
    void dispatchRpc(const QString& method, const QJsonObject& params, AgentIpcServer::RpcReplyFn reply);
    void handleApplyEdits(const QJsonObject& params, AgentIpcServer::RpcReplyFn reply);
    void handleRenderPreview(const QJsonObject& params, AgentIpcServer::RpcReplyFn reply);
    void handleGetScopes(const QJsonObject& params, AgentIpcServer::RpcReplyFn reply);

    struct ApplyEditsRequest {
        QString sessionId;
        QString photo;  // 请求到达时打开的照片，规范路径
        QJsonObject changes;
        std::optional<QJsonValue> maskStack;
        QString mode;
        QString units;
        bool confirmLargeJump = false;
        QString sourceKind;
        QString sourceNote;
        qint64 sourceTimestampMs = 0;
        QString undoGroupLabel;
        bool startsTakeover = false;
    };
    QJsonObject executeApprovedApplyEdits(const ApplyEditsRequest& request);
    void recordFailure(const ApplyEditsRequest& request, const QString& reason);
    void requireStillApplicable(const ApplyEditsRequest& request);
    void takeInExternalSave();
    QJsonObject applyToOpenPhoto(const ApplyEditsRequest& request);
    void showOutcome(const QString& text);
    QString lastOutcomeText() const;
    bool isOpenPhoto(const QString& path) const;
    void verifyTargetPhotoMatches(const QJsonObject& params) const;
    static void validateProvenance(const QJsonObject& provObj, QString& outKind, QString& outNote, qint64& outTsMs);

    struct AsyncLifetime {
        std::mutex mutex;
        bool alive = true;
        AgentController* ptr = nullptr;
    };

    DevelopController* owner_ = nullptr;
    AgentSessionController session_;
    AgentIpcServer server_;
    QString ipcDirOverride_;
    QString errorMessage_;
    QString statusNotice_;
    QTimer noticeTimer_;  // 与 Mac 一样 8 秒后收起，让出位置给导出结果
    std::shared_ptr<AsyncLifetime> lifetime_;
};

}  // namespace rawlab
