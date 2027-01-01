#pragma once

#include "EditStoreServices.h"
#include "../EditStoreBridge.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace rawlab {

class DevelopController;

// 协调 Linux 端的“编辑跟着照片走”界面与后台任务：
// 1) 绑定常驻句柄的自写观察、后台补算与每日备份；
// 2) 后台消费编辑库损坏恢复提示并驱动横幅；
// 3) 文件夹后台逐张按内容接回候选照片并刷新标记与缩略图；
// 4) 打开或批量导出/同步前处理同位置照片内容变更（needs_decision）的一次性询问。
class PhotoIdentityController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by DevelopController")

    Q_PROPERTY(bool decisionDialogOpen READ decisionDialogOpen NOTIFY decisionDialogChanged)
    Q_PROPERTY(bool decisionDialogBatch READ decisionDialogBatch NOTIFY decisionDialogChanged)
    Q_PROPERTY(int decisionBatchCount READ decisionBatchCount NOTIFY decisionDialogChanged)
    Q_PROPERTY(bool decisionBlocksCurrentPhoto READ decisionBlocksCurrentPhoto NOTIFY decisionDialogChanged)

    Q_PROPERTY(bool recoveryBannerVisible READ recoveryBannerVisible NOTIFY recoveryNoticeChanged)
    Q_PROPERTY(QString recoveryNoticeMessage READ recoveryNoticeMessage NOTIFY recoveryNoticeChanged)

public:
    explicit PhotoIdentityController(DevelopController* owner);
    ~PhotoIdentityController() override;

    bool decisionDialogOpen() const noexcept { return decisionDialogOpen_; }
    bool decisionDialogBatch() const noexcept { return decisionDialogBatch_; }
    int decisionBatchCount() const noexcept { return decisionBatchCount_; }
    bool decisionBlocksCurrentPhoto() const noexcept {
        return decisionDialogOpen_ && !decisionDialogBatch_;
    }

    bool recoveryBannerVisible() const noexcept { return !recoveryNoticeMessage_.isEmpty(); }
    QString recoveryNoticeMessage() const { return recoveryNoticeMessage_; }

    // 生命周期与常驻句柄切换
    void activateCurrentStore();
    void deactivateCurrentStore();
    void shutdown();
    bool hasEverActivated() const noexcept { return hasEverActivated_; }

    // 导出暂停/恢复后台指纹补算
    void setSingleExportPaused(bool paused);
    void setBatchExportPaused(bool paused);

    // 文件夹后台逐张接回（换文件夹自动中止）
    void scheduleFolderCandidateScan();
    void cancelFolderCandidateScan();
    bool waitForFolderCandidateScan(int timeoutMs = 10000);

    // 打开单张照片遇到 needs_decision
    void beginOpenDecision(const QString& photoPath, uint64_t photoEpoch, const QString& fingerprint);
    void cancelOpenDecisionIfActive();

    // 批量导出 / 批量同步前在后台查出所有 needs_decision；有则只问一次，完成后回调 onProceed / onCancel。
    void runBatchPrecheck(
        const QStringList& targetPaths,
        std::function<void()> onProceed,
        std::function<void()> onCancel = {}
    );
    void cancelBatchPrecheck();
    bool hasPendingBatchWork() const noexcept;
    bool waitForBatchPrecheckIdle(int timeoutMs = 10000);

    Q_INVOKABLE void keepPreviousAdjustments(bool applyToRemaining = false);
    Q_INVOKABLE void discardPreviousAdjustments(bool applyToRemaining = false);
    Q_INVOKABLE void dismissDecisionDialog();
    Q_INVOKABLE void dismissRecoveryNotice();

    // 供测试注入节拍、日期与观测回调
    void configureBackfillForTesting(const BackfillOptions& options);
    void restartBackfillForTesting(const BackfillOptions& options);
    void startDailyBackupWithProvider(
        EditStoreBackupWorker::DateProvider dateProvider,
        EditStoreBackupWorker::BackupCallback onExecuted = {}
    );
    bool waitForPendingBackup(int timeoutMs = 10000);
    bool waitForBackfillIdle(int timeoutMs = 10000);
    bool isBackfillActive() const;
    void* activeStoreHandleForTesting() const;

    static QString formatRecoveryNoticeMessage(const StoreRecoveryNoticeInfo& notice);

signals:
    void decisionDialogChanged();
    void recoveryNoticeChanged();
    void folderCandidateResolved(const QString& photoPath, bool isEdited);

private:
    struct BatchPendingItem {
        QString photoPath;
        QString fingerprint;
    };

    void ensureScanThreadLocked();
    void scanWorkerLoop();
    void ensureBatchThreadLocked();
    void batchWorkerLoop();
    void requestRecoveryNoticeAsync(const std::shared_ptr<SharedEditStore>& store);
    void finishBatchDecisionApply(uint64_t gen, bool adoptPrevious);

    DevelopController* owner_ = nullptr;
    bool hasEverActivated_ = false;
    std::shared_ptr<SharedEditStore> observedStore_;
    uint64_t selfWriteObserverId_ = 0u;
    std::atomic<uint64_t> lastObservedSelfSeq_{0u};

    BackfillOptions backfillOptions_{};
    EditStoreBackupWorker backupWorker_;
    EditStoreBackupWorker::DateProvider customBackupDateProvider_;
    EditStoreBackupWorker::BackupCallback customBackupCallback_;
    uint64_t singleExportPauseToken_ = 0u;
    uint64_t batchExportPauseToken_ = 0u;

    // 恢复提示横幅
    QString recoveryNoticeMessage_;

    // 打开 / 批量内容变更弹窗状态（主线程访问）
    bool decisionDialogOpen_ = false;
    bool decisionDialogBatch_ = false;
    int decisionBatchCount_ = 0;
    QString singlePhotoPath_;
    uint64_t singlePhotoEpoch_ = 0u;
    QString singleFingerprint_;
    std::vector<BatchPendingItem> batchPendingItems_;
    std::function<void()> batchOnProceed_;
    std::function<void()> batchOnCancel_;
    bool batchPrecheckInFlight_ = false;
    bool batchApplyInFlight_ = false;

    // 文件夹后台候选扫描线程
    mutable std::mutex scanMutex_;
    std::condition_variable scanCv_;
    std::condition_variable scanIdleCv_;
    std::thread scanThread_;
    bool scanShuttingDown_ = false;
    bool scanBusy_ = false;
    std::atomic<uint64_t> scanGeneration_{0u};
    bool hasScanRequest_ = false;
    uint64_t pendingScanGen_ = 0u;
    QString pendingScanDataDir_;
    QString pendingScanFolder_;
    QStringList pendingScanCandidates_;

    // 批量预检与决断应用线程
    mutable std::mutex batchMutex_;
    std::condition_variable batchCv_;
    std::condition_variable batchIdleCv_;
    std::thread batchThread_;
    bool batchShuttingDown_ = false;
    bool batchBusy_ = false;
    std::atomic<uint64_t> batchGeneration_{0u};
    enum class BatchJobKind { None, Precheck, ApplyDecision };
    BatchJobKind pendingBatchKind_ = BatchJobKind::None;
    uint64_t pendingBatchGen_ = 0u;
    QString pendingBatchDataDir_;
    QStringList pendingBatchPaths_;
    std::vector<BatchPendingItem> pendingBatchApplyItems_;
    bool pendingBatchAdopt_ = false;
};

}  // namespace rawlab
