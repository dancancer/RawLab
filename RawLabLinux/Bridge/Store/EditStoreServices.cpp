#include "EditStoreServices.h"

#include <QDate>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cstdio>

#if defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace rawlab {
namespace {

void lowerCurrentThreadPriority() {
#if defined(__linux__)
    const long tid = ::syscall(SYS_gettid);
    if (tid > 0) {
        (void)::setpriority(PRIO_PROCESS, static_cast<id_t>(tid), 10);
    }
#endif
}

BackfillStepInfo parseBackfillStepBlob(const sony2fuji_blob& blob) {
    BackfillStepInfo info{};
    if (blob.data == nullptr || blob.size_bytes == 0u) {
        return info;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
    );
    const QJsonObject obj = doc.object();
    info.processed = obj.value(QStringLiteral("processed")).toInt();
    info.updated = obj.value(QStringLiteral("updated")).toInt();
    info.skippedMissing = obj.value(QStringLiteral("skipped_missing")).toInt();
    info.skippedCloudOnly = obj.value(QStringLiteral("skipped_cloud_only")).toInt();
    info.remainingEstimate = obj.value(QStringLiteral("remaining_estimate")).toInt();
    info.doneForSession = obj.value(QStringLiteral("done_for_session")).toBool(false);
    return info;
}

StoreBackupEntryInfo parseBackupEntry(const QJsonObject& obj) {
    StoreBackupEntryInfo entry{};
    entry.status = obj.value(QStringLiteral("status")).toString();
    entry.date = obj.value(QStringLiteral("date")).toString();
    entry.path = obj.value(QStringLiteral("path")).toString();
    entry.error = obj.value(QStringLiteral("error")).toString();
    return entry;
}

StoreBackupOutcome parseBackupBlob(const sony2fuji_blob& blob) {
    StoreBackupOutcome out{};
    out.callSucceeded = true;
    if (blob.data == nullptr || blob.size_bytes == 0u) {
        return out;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
    );
    const QJsonObject obj = doc.object();
    out.edits = parseBackupEntry(obj.value(QStringLiteral("edits")).toObject());
    out.presets = parseBackupEntry(obj.value(QStringLiteral("presets")).toObject());
    return out;
}

std::optional<StoreRecoveryNoticeInfo> parseRecoveryNoticeBlob(const sony2fuji_blob& blob) {
    if (blob.data == nullptr || blob.size_bytes == 0u) {
        return std::nullopt;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(
        QByteArray(static_cast<const char*>(blob.data), static_cast<qsizetype>(blob.size_bytes))
    );
    if (!doc.isObject()) {
        return std::nullopt;
    }
    const QJsonObject obj = doc.object();
    StoreRecoveryNoticeInfo info{};
    info.recoveredFromBackup = obj.value(QStringLiteral("recovered_from_backup")).toBool(false);
    info.backupDate = obj.value(QStringLiteral("backup_date")).toString();
    info.quarantinedFile = obj.value(QStringLiteral("quarantined_file")).toString();
    return info;
}

struct CancelContext {
    EditStoreBackfillService* service = nullptr;
    uint64_t sessionId = 0u;
    std::function<bool()> checkCancelled;
};

}  // namespace

EditStoreBackfillService& EditStoreBackfillService::shared() {
    static EditStoreBackfillService instance;
    return instance;
}

EditStoreBackfillService::~EditStoreBackfillService() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shuttingDown_ = true;
        ++sessionId_;
        active_ = false;
        inDebounce_ = false;
        hasPendingWork_ = false;
        storeWeak_.reset();
        ownerKey_ = nullptr;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void EditStoreBackfillService::ensureThreadStartedLocked() {
    if (worker_.joinable() || shuttingDown_) {
        return;
    }
    worker_ = std::thread([this] { workerLoop(); });
}

void EditStoreBackfillService::start(
    const std::shared_ptr<SharedEditStore>& store,
    const BackfillOptions& options
) {
    if (!store || !store->isOpen()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_) {
            return;
        }
        ensureThreadStartedLocked();
        ++sessionId_;
        ownerKey_ = store.get();
        storeWeak_ = store;
        options_ = options;
        options_.initialDelayMs = std::max(0, options_.initialDelayMs);
        options_.stepIntervalMs = std::max(0, options_.stepIntervalMs);
        options_.writeDebounceMs = std::max(0, options_.writeDebounceMs);
        if (options_.maxItemsPerStep == 0u) {
            options_.maxItemsPerStep = 16u;
        }
        active_ = true;
        inDebounce_ = false;
        hasPendingWork_ = false;
        stoppedByError_ = false;
        wakeAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.initialDelayMs);
    }
    cv_.notify_all();
}

void EditStoreBackfillService::notifyStoreDidWrite(const SharedEditStore* store) {
    if (store == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_ || ownerKey_ != store || stoppedByError_) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (!pauseTokens_.empty()) {
            hasPendingWork_ = true;
            active_ = true;
            return;
        }
        if (active_) {
            if (inDebounce_ && !inStep_) {
                // 连续保存按最后一次写入重新防抖 2 秒。
                wakeAt_ = now + std::chrono::milliseconds(options_.writeDebounceMs);
            } else {
                // 当前轮还在执行或间隔等待：只做标记，收尾时在同一把锁里续排。
                hasPendingWork_ = true;
            }
        } else {
            active_ = true;
            hasPendingWork_ = false;
            inDebounce_ = true;
            wakeAt_ = now + std::chrono::milliseconds(options_.writeDebounceMs);
        }
    }
    cv_.notify_all();
}

void EditStoreBackfillService::setPaused(uint64_t pauseToken, bool paused) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_) {
            return;
        }
        if (paused) {
            pauseTokens_.insert(pauseToken);
            inDebounce_ = false;
        } else {
            pauseTokens_.erase(pauseToken);
            if (pauseTokens_.empty() && active_ && !stoppedByError_) {
                const int delayMs = hasPendingWork_ ? options_.writeDebounceMs : options_.stepIntervalMs;
                inDebounce_ = hasPendingWork_;
                wakeAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
            }
        }
    }
    cv_.notify_all();
}

void EditStoreBackfillService::stopForStore(const SharedEditStore* store) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (ownerKey_ != store) {
        return;
    }
    ++sessionId_;
    active_ = false;
    inDebounce_ = false;
    hasPendingWork_ = false;
    storeWeak_.reset();
    ownerKey_ = nullptr;
    cv_.notify_all();
    // 防止在析构时于后台线程自身死锁；正常都在主线程或销毁调用方线程等待。
    if (std::this_thread::get_id() != worker_.get_id()) {
        idleCv_.wait(lock, [this] { return !inStep_; });
    }
}

void EditStoreBackfillService::stopAll() {
    std::unique_lock<std::mutex> lock(mutex_);
    ++sessionId_;
    active_ = false;
    inDebounce_ = false;
    hasPendingWork_ = false;
    pauseTokens_.clear();
    storeWeak_.reset();
    ownerKey_ = nullptr;
    cv_.notify_all();
    if (std::this_thread::get_id() != worker_.get_id()) {
        idleCv_.wait(lock, [this] { return !inStep_; });
    }
}

bool EditStoreBackfillService::isActiveForStore(const SharedEditStore* store) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ownerKey_ == store && active_;
}

bool EditStoreBackfillService::waitUntilIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idleCv_.wait_for(lock, std::chrono::milliseconds(std::max(1, timeoutMs)), [this] {
        return !active_ && !inStep_;
    });
}

int32_t EditStoreBackfillService::cancelCallback(void* ctx) {
    auto* c = static_cast<CancelContext*>(ctx);
    return (c != nullptr && c->checkCancelled && c->checkCancelled()) ? 1 : 0;
}

void EditStoreBackfillService::workerLoop() {
    lowerCurrentThreadPriority();

    while (true) {
        std::shared_ptr<SharedEditStore> store;
        uint64_t curSession = 0u;
        uint32_t maxItems = 16u;
        std::function<void(const BackfillStepInfo&, void*)> onStep;
        std::function<void(bool)> onFinished;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            while (!shuttingDown_) {
                if (!active_ || stoppedByError_ || !pauseTokens_.empty()) {
                    cv_.wait(lock);
                    continue;
                }
                const auto now = std::chrono::steady_clock::now();
                if (now < wakeAt_) {
                    cv_.wait_until(lock, wakeAt_);
                    continue;
                }
                break;
            }
            if (shuttingDown_) {
                break;
            }
            store = storeWeak_.lock();
            if (!store || !store->isOpen()) {
                active_ = false;
                inDebounce_ = false;
                hasPendingWork_ = false;
                ownerKey_ = nullptr;
                idleCv_.notify_all();
                continue;
            }
            curSession = sessionId_;
            maxItems = options_.maxItemsPerStep;
            onStep = options_.onStep;
            onFinished = options_.onFinished;
            inStep_ = true;
            inDebounce_ = false;
            hasPendingWork_ = false;
        }

        CancelContext cancelCtx{};
        cancelCtx.service = this;
        cancelCtx.sessionId = curSession;
        cancelCtx.checkCancelled = [this, curSession]() {
            std::lock_guard<std::mutex> lock(mutex_);
            return shuttingDown_ || sessionId_ != curSession || stoppedByError_ || !pauseTokens_.empty();
        };

        sony2fuji_blob blob{};
        const sony2fuji_status st = sony2fuji_edits_backfill_step(
            store->rawHandle(),
            maxItems,
            &EditStoreBackfillService::cancelCallback,
            &cancelCtx,
            &blob
        );
        const BackfillStepInfo stepInfo = (st == SONY2FUJI_STATUS_OK) ? parseBackfillStepBlob(blob) : BackfillStepInfo{};
        const QString errMsg = (st != SONY2FUJI_STATUS_OK && st != SONY2FUJI_STATUS_CANCELLED)
            ? store->lastErrorOr(QStringLiteral("Photo identity backfill failed"))
            : QString();
        sony2fuji_release_blob(&blob);
        void* handlePtr = store->rawHandle();

        bool shouldNotifyFinished = false;
        bool finishedWithError = false;
        bool shouldInvokeStep = (st == SONY2FUJI_STATUS_OK && onStep != nullptr);
        if (shouldInvokeStep) {
            onStep(stepInfo, handlePtr);
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            inStep_ = false;
            if (shuttingDown_ || sessionId_ != curSession) {
                idleCv_.notify_all();
                continue;
            }
            if (st == SONY2FUJI_STATUS_CANCELLED) {
                // 同会话内被打断（例如导出短暂停顿又迅速恢复）：保持 active_，避免停到下次保存才继续。
                active_ = true;
                if (hasPendingWork_) {
                    hasPendingWork_ = false;
                    inDebounce_ = true;
                    wakeAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.writeDebounceMs);
                } else {
                    inDebounce_ = false;
                    wakeAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.stepIntervalMs);
                }
            } else if (st != SONY2FUJI_STATUS_OK) {
                std::fprintf(stderr, "Photo identity backfill stopped due to error: %s\n", qPrintable(errMsg));
                stoppedByError_ = true;
                active_ = false;
                inDebounce_ = false;
                hasPendingWork_ = false;
                shouldNotifyFinished = true;
                finishedWithError = true;
            } else if (stepInfo.doneForSession) {
                // 同一把锁里检查收尾期间是否又来了保存，避免漏掉新写入的记录。
                if (hasPendingWork_ && !stoppedByError_) {
                    hasPendingWork_ = false;
                    active_ = true;
                    if (pauseTokens_.empty()) {
                        inDebounce_ = true;
                        wakeAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.writeDebounceMs);
                    }
                } else {
                    active_ = false;
                    inDebounce_ = false;
                    shouldNotifyFinished = true;
                    finishedWithError = false;
                }
            } else {
                wakeAt_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(options_.stepIntervalMs);
            }
            idleCv_.notify_all();
        }

        if (shouldNotifyFinished && onFinished) {
            onFinished(finishedWithError);
        }
    }
}

// --- EditStoreBackupWorker ---

EditStoreBackupWorker::EditStoreBackupWorker() = default;

EditStoreBackupWorker::~EditStoreBackupWorker() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shuttingDown_ = true;
        ++generation_;
        enabled_ = false;
        queue_.clear();
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

QString EditStoreBackupWorker::currentLocalDateString() {
    return QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"));
}

void EditStoreBackupWorker::ensureThreadLocked() {
    if (worker_.joinable() || shuttingDown_) {
        return;
    }
    worker_ = std::thread([this] { workerLoop(); });
}

void EditStoreBackupWorker::startForStore(
    const std::shared_ptr<SharedEditStore>& store,
    DateProvider dateProvider,
    BackupCallback onBackupExecuted
) {
    if (!store || !store->isOpen()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_) {
            return;
        }
        ensureThreadLocked();
        enabled_ = true;
        dateProvider_ = dateProvider ? std::move(dateProvider) : DateProvider(&EditStoreBackupWorker::currentLocalDateString);
        onBackupExecuted_ = std::move(onBackupExecuted);
        settledDay_.clear();
        const QString day = dateProvider_();
        if (backupInFlight_) {
            return;
        }
        backupInFlight_ = true;
        Task task{};
        task.kind = Task::Kind::Backup;
        task.generation = generation_;
        task.store = store;
        task.dayString = day;
        task.onBackup = onBackupExecuted_;
        queue_.push_back(std::move(task));
    }
    cv_.notify_one();
}

void EditStoreBackupWorker::notifySaveSucceeded(const std::shared_ptr<SharedEditStore>& store) {
    if (!store || !store->isOpen()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_ || !enabled_ || backupInFlight_) {
            return;
        }
        const QString day = dateProvider_ ? dateProvider_() : currentLocalDateString();
        if (settledDay_ == day) {
            return;
        }
        ensureThreadLocked();
        backupInFlight_ = true;
        Task task{};
        task.kind = Task::Kind::Backup;
        task.generation = generation_;
        task.store = store;
        task.dayString = day;
        task.onBackup = onBackupExecuted_;
        queue_.push_back(std::move(task));
    }
    cv_.notify_one();
}

void EditStoreBackupWorker::requestRecoveryNotice(
    const std::shared_ptr<SharedEditStore>& store,
    RecoveryCallback onNotice
) {
    if (!store || !store->isOpen() || !onNotice) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_) {
            return;
        }
        ensureThreadLocked();
        Task task{};
        task.kind = Task::Kind::RecoveryNotice;
        task.generation = generation_;
        task.store = store;
        task.onRecovery = std::move(onNotice);
        queue_.push_back(std::move(task));
    }
    cv_.notify_one();
}

void EditStoreBackupWorker::stopAndWait() {
    std::unique_lock<std::mutex> lock(mutex_);
    ++generation_;
    enabled_ = false;
    backupInFlight_ = false;
    settledDay_.clear();
    queue_.clear();
    cv_.notify_all();
    if (std::this_thread::get_id() != worker_.get_id()) {
        idleCv_.wait(lock, [this] { return !busy_; });
    }
}

bool EditStoreBackupWorker::waitForPending(int timeoutMs) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idleCv_.wait_for(lock, std::chrono::milliseconds(std::max(1, timeoutMs)), [this] {
        return queue_.empty() && !busy_;
    });
}

void EditStoreBackupWorker::workerLoop() {
    lowerCurrentThreadPriority();
    while (true) {
        Task task{};
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return shuttingDown_ || !queue_.empty(); });
            if (shuttingDown_) {
                break;
            }
            task = std::move(queue_.front());
            queue_.pop_front();
            busy_ = true;
        }

        if (task.kind == Task::Kind::Backup) {
            runBackupTask(task);
        } else {
            runRecoveryTask(task);
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
        }
        idleCv_.notify_all();
    }
}

void EditStoreBackupWorker::runBackupTask(const Task& task) {
    StoreBackupOutcome outcome{};
    if (task.store && task.store->isOpen()) {
        sony2fuji_blob blob{};
        const sony2fuji_status st = sony2fuji_store_backup_if_due(task.store->rawHandle(), &blob);
        if (st == SONY2FUJI_STATUS_OK) {
            outcome = parseBackupBlob(blob);
            if (outcome.edits.status == QStringLiteral("failed")) {
                std::fprintf(stderr, "Edits daily backup failed: %s\n", qPrintable(outcome.edits.error));
            }
            if (outcome.presets.status == QStringLiteral("failed")) {
                std::fprintf(stderr, "Presets daily backup failed: %s\n", qPrintable(outcome.presets.error));
            }
        } else {
            outcome.callSucceeded = false;
            outcome.callError = task.store->lastErrorOr(QStringLiteral("Edit store daily backup failed"));
            std::fprintf(stderr, "Edit store daily backup failed: %s\n", qPrintable(outcome.callError));
        }
        sony2fuji_release_blob(&blob);
    }

    bool stillCurrent = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stillCurrent = !shuttingDown_ && task.generation == generation_;
        if (stillCurrent) {
            const QString& st = outcome.edits.status;
            // 当天已生成、已存在或明确失败后不再重复；空库或无改动则允许当日后续首次保存再试。
            if (!outcome.callSucceeded ||
                st == QStringLiteral("created") ||
                st == QStringLiteral("already_exists") ||
                st == QStringLiteral("failed")) {
                settledDay_ = task.dayString;
            }
            backupInFlight_ = false;
        }
    }
    if (stillCurrent && task.onBackup) {
        task.onBackup(outcome);
    }
}

void EditStoreBackupWorker::runRecoveryTask(const Task& task) {
    std::optional<StoreRecoveryNoticeInfo> notice;
    if (task.store && task.store->isOpen()) {
        sony2fuji_blob blob{};
        const sony2fuji_status st = sony2fuji_store_take_recovery_notice(task.store->rawHandle(), &blob);
        if (st == SONY2FUJI_STATUS_OK) {
            notice = parseRecoveryNoticeBlob(blob);
        }
        sony2fuji_release_blob(&blob);
    }

    bool stillCurrent = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stillCurrent = !shuttingDown_ && task.generation == generation_;
    }
    if (stillCurrent && task.onRecovery) {
        task.onRecovery(notice);
    }
}

}  // namespace rawlab
