#pragma once

#include "SharedEditStore.h"

#include <QString>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_set>

namespace rawlab {

struct BackfillStepInfo {
    int processed = 0;
    int updated = 0;
    int skippedMissing = 0;
    int skippedCloudOnly = 0;
    int remainingEstimate = 0;
    bool doneForSession = false;
};

struct BackfillOptions {
    int initialDelayMs = 5000;
    int stepIntervalMs = 200;
    int writeDebounceMs = 2000;
    uint32_t maxItemsPerStep = 16u;
    std::function<void(const BackfillStepInfo&, void* storeHandle)> onStep;
    std::function<void(bool stoppedByError)> onFinished;
};

// 全进程唯一的后台指纹补算线程：
// 启动后延迟开跑，每步 16 条、间隔 200 毫秒；导出时暂停；真正写库后防抖 2 秒续跑；
// 一轮收尾时若期间又有写库，在同一把锁下立即续排，绝不漏掉。
class EditStoreBackfillService {
public:
    static EditStoreBackfillService& shared();

    ~EditStoreBackfillService();

    EditStoreBackfillService(const EditStoreBackfillService&) = delete;
    EditStoreBackfillService& operator=(const EditStoreBackfillService&) = delete;

    void start(const std::shared_ptr<SharedEditStore>& store, const BackfillOptions& options = {});
    void notifyStoreDidWrite(const SharedEditStore* store);
    void setPaused(uint64_t pauseToken, bool paused);
    void stopForStore(const SharedEditStore* store);
    void stopAll();

    bool isActiveForStore(const SharedEditStore* store) const;
    bool waitUntilIdle(int timeoutMs = 10000);

private:
    EditStoreBackfillService() = default;

    void ensureThreadStartedLocked();
    void workerLoop();
    static int32_t cancelCallback(void* ctx);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idleCv_;
    std::thread worker_;
    bool shuttingDown_ = false;

    uint64_t sessionId_ = 0u;
    const SharedEditStore* ownerKey_ = nullptr;
    std::weak_ptr<SharedEditStore> storeWeak_;
    BackfillOptions options_{};

    bool active_ = false;
    bool inDebounce_ = false;
    bool hasPendingWork_ = false;
    bool stoppedByError_ = false;
    bool inStep_ = false;
    std::unordered_set<uint64_t> pauseTokens_;
    std::chrono::steady_clock::time_point wakeAt_{};
};

struct StoreBackupEntryInfo {
    QString status;
    QString date;
    QString path;
    QString error;
};

struct StoreBackupOutcome {
    StoreBackupEntryInfo edits;
    StoreBackupEntryInfo presets;
    bool callSucceeded = false;
    QString callError;
};

struct StoreRecoveryNoticeInfo {
    bool recoveredFromBackup = false;
    QString backupDate;
    QString quarantinedFile;
};

// 编辑库后台每日备份与损坏恢复提示执行器（由主窗口控制器持有）：
// 同一根低优先级后台线程串行执行，销毁或切换目录前必定等待当前调用结束，不与 store_close 竞态。
class EditStoreBackupWorker {
public:
    using DateProvider = std::function<QString()>;
    using BackupCallback = std::function<void(const StoreBackupOutcome&)>;
    using RecoveryCallback = std::function<void(const std::optional<StoreRecoveryNoticeInfo>&)>;

    EditStoreBackupWorker();
    ~EditStoreBackupWorker();

    EditStoreBackupWorker(const EditStoreBackupWorker&) = delete;
    EditStoreBackupWorker& operator=(const EditStoreBackupWorker&) = delete;

    static QString currentLocalDateString();

    void startForStore(
        const std::shared_ptr<SharedEditStore>& store,
        DateProvider dateProvider = {},
        BackupCallback onBackupExecuted = {}
    );
    void notifySaveSucceeded(const std::shared_ptr<SharedEditStore>& store);
    void requestRecoveryNotice(
        const std::shared_ptr<SharedEditStore>& store,
        RecoveryCallback onNotice
    );
    void stopAndWait();
    bool waitForPending(int timeoutMs = 10000);

private:
    struct Task {
        enum class Kind { Backup, RecoveryNotice };
        Kind kind = Kind::Backup;
        uint64_t generation = 0u;
        std::shared_ptr<SharedEditStore> store;
        QString dayString;
        BackupCallback onBackup;
        RecoveryCallback onRecovery;
    };

    void ensureThreadLocked();
    void workerLoop();
    void runBackupTask(const Task& task);
    void runRecoveryTask(const Task& task);

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable idleCv_;
    std::thread worker_;
    bool shuttingDown_ = false;
    bool busy_ = false;

    uint64_t generation_ = 0u;
    bool enabled_ = false;
    bool backupInFlight_ = false;
    QString settledDay_;
    DateProvider dateProvider_;
    BackupCallback onBackupExecuted_;
    std::deque<Task> queue_;
};

}  // namespace rawlab
