#include "PhotoIdentityController.h"
#include "../DevelopController.h"
#include "../LocalizedText.h"
#include "../../Workspace/ThumbnailCache.h"

#include <QCoreApplication>
#include <QMetaObject>
#include <QPointer>
#include <QSet>

#include <algorithm>
#include <atomic>

namespace rawlab {
namespace {

std::atomic<uint64_t> gNextPauseToken{1u};

}  // namespace

PhotoIdentityController::PhotoIdentityController(DevelopController* owner)
    : QObject(owner)
    , owner_(owner)
    , singleExportPauseToken_(gNextPauseToken.fetch_add(1u, std::memory_order_relaxed))
    , batchExportPauseToken_(gNextPauseToken.fetch_add(1u, std::memory_order_relaxed)) {}

PhotoIdentityController::~PhotoIdentityController() {
    shutdown();
}

QString PhotoIdentityController::formatRecoveryNoticeMessage(const StoreRecoveryNoticeInfo& notice) {
    if (notice.recoveredFromBackup && !notice.backupDate.isEmpty()) {
        if (notice.quarantinedFile.isEmpty()) {
            return localizedText(QStringLiteral("没有找到编辑库，已用 {0} 的备份恢复。这之后的调整可能丢失。"))
                .replace(QStringLiteral("{0}"), notice.backupDate);
        }
        return localizedText(QStringLiteral("编辑库损坏，已用 {0} 的备份恢复。这之后的调整可能丢失；损坏的文件保留在同一文件夹。"))
            .replace(QStringLiteral("{0}"), notice.backupDate);
    }
    return localizedText(QStringLiteral("编辑库损坏，也没有可用的备份，已新建一个空库；损坏的文件保留在同一文件夹。"));
}

void PhotoIdentityController::activateCurrentStore() {
    hasEverActivated_ = true;
    deactivateCurrentStore();
    if (owner_ == nullptr) {
        return;
    }

    const std::shared_ptr<SharedEditStore> store = owner_->editStore_.sharedStore();
    if (!store || !store->isOpen()) {
        return;
    }
    observedStore_ = store;
    lastObservedSelfSeq_.store(store->editsNotifySequence().value_or(0u), std::memory_order_release);

    // 观察者回调在 SharedEditStore::observersMutex_ 保护下运行，removeSelfWriteObserver 返回后不再执行，
    // 所以可以直接捕获 this（跨线程不用 QPointer），且回调里只做轻量登记与投递，绝不增删观察者。
    selfWriteObserverId_ = store->addSelfWriteObserver(
        [this, storeWeak = std::weak_ptr<SharedEditStore>(store)](
            uint64_t seqBefore,
            uint64_t seqAfter,
            bool isUserWrite
        ) {
            if (owner_ == nullptr) {
                return;
            }
            if (!isUserWrite && owner_->storeWatcher_ && seqAfter > seqBefore) {
                owner_->storeWatcher_->noteSelfEditsWrite(seqBefore, seqAfter);
            }
            const uint64_t prev = lastObservedSelfSeq_.exchange(
                std::max(lastObservedSelfSeq_.load(std::memory_order_acquire), seqAfter),
                std::memory_order_acq_rel
            );
            if (isUserWrite) {
                if (auto liveStore = storeWeak.lock()) {
                    // 序号跨越多格可能意味着期间经历过坏库自动恢复，后台补查一次恢复提示。
                    if (prev > 0u && seqAfter > prev + 1u) {
                        requestRecoveryNoticeAsync(liveStore);
                    }
                    backupWorker_.notifySaveSucceeded(liveStore);
                }
            }
        }
    );

    // 仅主窗口控制器消费损坏恢复提示；先在后台取出，再触发当日后台备份。
    requestRecoveryNoticeAsync(store);
    backupWorker_.startForStore(store, customBackupDateProvider_, customBackupCallback_);
    EditStoreBackfillService::shared().start(store, backfillOptions_);
    scheduleFolderCandidateScan();
}

void PhotoIdentityController::deactivateCurrentStore() {
    cancelFolderCandidateScan();
    cancelBatchPrecheck();
    cancelOpenDecisionIfActive();

    if (observedStore_) {
        observedStore_->removeSelfWriteObserver(selfWriteObserverId_);
        selfWriteObserverId_ = 0u;
        EditStoreBackfillService::shared().stopForStore(observedStore_.get());
    }
    backupWorker_.stopAndWait();
    observedStore_.reset();
    lastObservedSelfSeq_.store(0u, std::memory_order_release);
}

void PhotoIdentityController::shutdown() {
    deactivateCurrentStore();
    EditStoreBackfillService::shared().setPaused(singleExportPauseToken_, false);
    EditStoreBackfillService::shared().setPaused(batchExportPauseToken_, false);

    {
        std::lock_guard<std::mutex> lock(scanMutex_);
        scanShuttingDown_ = true;
        hasScanRequest_ = false;
    }
    scanCv_.notify_all();
    if (scanThread_.joinable()) {
        scanThread_.join();
    }

    {
        std::lock_guard<std::mutex> lock(batchMutex_);
        batchShuttingDown_ = true;
        pendingBatchKind_ = BatchJobKind::None;
    }
    batchCv_.notify_all();
    if (batchThread_.joinable()) {
        batchThread_.join();
    }
}

void PhotoIdentityController::setSingleExportPaused(bool paused) {
    EditStoreBackfillService::shared().setPaused(singleExportPauseToken_, paused);
}

void PhotoIdentityController::setBatchExportPaused(bool paused) {
    EditStoreBackfillService::shared().setPaused(batchExportPauseToken_, paused);
}

void PhotoIdentityController::requestRecoveryNoticeAsync(const std::shared_ptr<SharedEditStore>& store) {
    if (!store || !store->isOpen()) {
        return;
    }
    QPointer<PhotoIdentityController> self(this);
    backupWorker_.requestRecoveryNotice(store, [self](const std::optional<StoreRecoveryNoticeInfo>& notice) {
        if (!notice.has_value() || !self) {
            return;
        }
        const QString formatted = PhotoIdentityController::formatRecoveryNoticeMessage(*notice);
        if (auto* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                app,
                [self, formatted] {
                    if (!self || formatted.isEmpty()) {
                        return;
                    }
                    if (self->recoveryNoticeMessage_ != formatted) {
                        self->recoveryNoticeMessage_ = formatted;
                        emit self->recoveryNoticeChanged();
                    }
                },
                Qt::QueuedConnection
            );
        }
    });
}

void PhotoIdentityController::dismissRecoveryNotice() {
    if (recoveryNoticeMessage_.isEmpty()) {
        return;
    }
    recoveryNoticeMessage_.clear();
    emit recoveryNoticeChanged();
}

// --- 文件夹后台候选扫描 ---

void PhotoIdentityController::ensureScanThreadLocked() {
    if (scanThread_.joinable() || scanShuttingDown_) {
        return;
    }
    scanThread_ = std::thread([this] { scanWorkerLoop(); });
}

void PhotoIdentityController::scheduleFolderCandidateScan() {
    if (owner_ == nullptr) {
        return;
    }
    const uint64_t nextGen = scanGeneration_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    const QStringList candidates = owner_->workspaceModel_.pendingIdentityCandidates();
    if (candidates.isEmpty()) {
        return;
    }
    const QString dir = owner_->editStore_.dataDir();
    const QString folder = owner_->workspaceModel_.selectedFolderPath();
    {
        std::lock_guard<std::mutex> lock(scanMutex_);
        if (scanShuttingDown_) {
            return;
        }
        ensureScanThreadLocked();
        pendingScanGen_ = nextGen;
        pendingScanDataDir_ = dir;
        pendingScanFolder_ = folder;
        pendingScanCandidates_ = candidates;
        hasScanRequest_ = true;
    }
    scanCv_.notify_one();
}

void PhotoIdentityController::cancelFolderCandidateScan() {
    scanGeneration_.fetch_add(1u, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> lock(scanMutex_);
    hasScanRequest_ = false;
    pendingScanCandidates_.clear();
}

bool PhotoIdentityController::waitForFolderCandidateScan(int timeoutMs) {
    std::unique_lock<std::mutex> lock(scanMutex_);
    return scanIdleCv_.wait_for(lock, std::chrono::milliseconds(std::max(1, timeoutMs)), [this] {
        return !hasScanRequest_ && !scanBusy_;
    });
}

void PhotoIdentityController::scanWorkerLoop() {
    while (true) {
        uint64_t gen = 0u;
        QString dir;
        QString folder;
        QStringList candidates;
        {
            std::unique_lock<std::mutex> lock(scanMutex_);
            scanCv_.wait(lock, [this] { return scanShuttingDown_ || hasScanRequest_; });
            if (scanShuttingDown_) {
                break;
            }
            gen = pendingScanGen_;
            dir = std::move(pendingScanDataDir_);
            folder = std::move(pendingScanFolder_);
            candidates = std::move(pendingScanCandidates_);
            hasScanRequest_ = false;
            scanBusy_ = true;
        }

        EditStoreBridge bridge;
        bridge.setDataDir(dir);
        for (const QString& photoPath : candidates) {
            if (scanGeneration_.load(std::memory_order_acquire) != gen) {
                break;
            }
            PhotoIdentityResolutionInfo info{};
            if (!bridge.resolvePhotoIdentityOnly(photoPath, false, info)) {
                continue;
            }
            // 后台扫描遇到 needs_decision 不弹窗，留到用户打开时再问。
            if (info.needsDecision()) {
                continue;
            }
            const bool resolvedEdited = info.found;
            const bool refreshMarks = info.marksCopied || !info.matchedFromKey.isEmpty() ||
                info.resolution == PhotoIdentityResolutionKind::Relinked;
            if (!resolvedEdited && !refreshMarks) {
                continue;
            }
            QPointer<PhotoIdentityController> self(this);
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [self, gen, folder, photoPath, resolvedEdited, refreshMarks] {
                        if (!self || self->owner_ == nullptr) {
                            return;
                        }
                        if (self->scanGeneration_.load(std::memory_order_acquire) != gen ||
                            self->owner_->workspaceModel_.selectedFolderPath() != folder) {
                            return;
                        }
                        if (self->owner_->workspaceModel_.applyResolvedPhotoState(photoPath, resolvedEdited, refreshMarks)) {
                            ThumbnailCache::shared().invalidatePhoto(photoPath);
                            self->owner_->syncFolderViewFieldsFromWorkspace();
                            if (self->owner_->workflow_) {
                                self->owner_->workflow_->onFolderChanged();
                                if (self->owner_->hasPhoto_ &&
                                    WorkspaceFolderModel::canonicalizePath(self->owner_->currentPath_) ==
                                        WorkspaceFolderModel::canonicalizePath(photoPath)) {
                                    self->owner_->workflow_->onPhotoChanged();
                                }
                            }
                            emit self->owner_->folderChanged();
                            emit self->folderCandidateResolved(photoPath, resolvedEdited);
                        }
                    },
                    Qt::QueuedConnection
                );
            }
        }
        bridge.releaseSharedStore();

        {
            std::lock_guard<std::mutex> lock(scanMutex_);
            scanBusy_ = false;
        }
        scanIdleCv_.notify_all();
    }
}

// --- 单张打开与批量内容变更询问 ---

void PhotoIdentityController::beginOpenDecision(
    const QString& photoPath,
    uint64_t photoEpoch,
    const QString& fingerprint
) {
    singlePhotoPath_ = photoPath;
    singlePhotoEpoch_ = photoEpoch;
    singleFingerprint_ = fingerprint;
    decisionDialogBatch_ = false;
    decisionBatchCount_ = 0;
    decisionDialogOpen_ = true;
    emit decisionDialogChanged();
}

void PhotoIdentityController::cancelOpenDecisionIfActive() {
    if (!decisionDialogOpen_ || decisionDialogBatch_) {
        return;
    }
    decisionDialogOpen_ = false;
    singlePhotoPath_.clear();
    singlePhotoEpoch_ = 0u;
    singleFingerprint_.clear();
    emit decisionDialogChanged();
}

void PhotoIdentityController::ensureBatchThreadLocked() {
    if (batchThread_.joinable() || batchShuttingDown_) {
        return;
    }
    batchThread_ = std::thread([this] { batchWorkerLoop(); });
}

void PhotoIdentityController::runBatchPrecheck(
    const QStringList& targetPaths,
    std::function<void()> onProceed,
    std::function<void()> onCancel
) {
    cancelBatchPrecheck();
    if (owner_ == nullptr || targetPaths.isEmpty()) {
        if (onProceed) onProceed();
        return;
    }

    QSet<QString> seen;
    QStringList uniquePaths;
    uniquePaths.reserve(targetPaths.size());
    for (const QString& p : targetPaths) {
        const QString canon = WorkspaceFolderModel::canonicalizePath(p);
        const QString key = canon.isEmpty() ? p : canon;
        if (!seen.contains(key)) {
            seen.insert(key);
            uniquePaths.push_back(p);
        }
    }

    const uint64_t gen = batchGeneration_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    batchOnProceed_ = std::move(onProceed);
    batchOnCancel_ = std::move(onCancel);
    batchPrecheckInFlight_ = true;
    batchApplyInFlight_ = false;

    const QString dir = owner_->editStore_.dataDir();
    {
        std::lock_guard<std::mutex> lock(batchMutex_);
        if (batchShuttingDown_) {
            batchPrecheckInFlight_ = false;
            return;
        }
        ensureBatchThreadLocked();
        pendingBatchKind_ = BatchJobKind::Precheck;
        pendingBatchGen_ = gen;
        pendingBatchDataDir_ = dir;
        pendingBatchPaths_ = std::move(uniquePaths);
    }
    batchCv_.notify_one();
}

void PhotoIdentityController::cancelBatchPrecheck() {
    batchGeneration_.fetch_add(1u, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(batchMutex_);
        pendingBatchKind_ = BatchJobKind::None;
        pendingBatchPaths_.clear();
        pendingBatchApplyItems_.clear();
    }
    batchPrecheckInFlight_ = false;
    batchApplyInFlight_ = false;
    batchPendingItems_.clear();
    batchOnProceed_ = {};
    batchOnCancel_ = {};
    if (decisionDialogOpen_ && decisionDialogBatch_) {
        decisionDialogOpen_ = false;
        decisionDialogBatch_ = false;
        decisionBatchCount_ = 0;
        emit decisionDialogChanged();
    }
}

bool PhotoIdentityController::hasPendingBatchWork() const noexcept {
    return batchPrecheckInFlight_ || batchApplyInFlight_ || (decisionDialogOpen_ && decisionDialogBatch_);
}

bool PhotoIdentityController::waitForBatchPrecheckIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lock(batchMutex_);
    return batchIdleCv_.wait_for(lock, std::chrono::milliseconds(std::max(1, timeoutMs)), [this] {
        return pendingBatchKind_ == BatchJobKind::None && !batchBusy_;
    });
}

void PhotoIdentityController::batchWorkerLoop() {
    while (true) {
        BatchJobKind kind = BatchJobKind::None;
        uint64_t gen = 0u;
        QString dir;
        QStringList paths;
        std::vector<BatchPendingItem> applyItems;
        bool adopt = false;
        {
            std::unique_lock<std::mutex> lock(batchMutex_);
            batchCv_.wait(lock, [this] { return batchShuttingDown_ || pendingBatchKind_ != BatchJobKind::None; });
            if (batchShuttingDown_) {
                break;
            }
            kind = pendingBatchKind_;
            gen = pendingBatchGen_;
            dir = std::move(pendingBatchDataDir_);
            paths = std::move(pendingBatchPaths_);
            applyItems = std::move(pendingBatchApplyItems_);
            adopt = pendingBatchAdopt_;
            pendingBatchKind_ = BatchJobKind::None;
            batchBusy_ = true;
        }

        EditStoreBridge bridge;
        bridge.setDataDir(dir);
        if (kind == BatchJobKind::Precheck) {
            std::vector<BatchPendingItem> found;
            for (const QString& p : paths) {
                if (batchGeneration_.load(std::memory_order_acquire) != gen) {
                    break;
                }
                PhotoIdentityResolutionInfo info{};
                if (bridge.resolvePhotoIdentityOnly(p, true, info) && info.needsDecision()) {
                    found.push_back(BatchPendingItem{p, info.currentFingerprint});
                }
            }
            QPointer<PhotoIdentityController> self(this);
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [self, gen, found = std::move(found)]() mutable {
                        if (!self || self->batchGeneration_.load(std::memory_order_acquire) != gen) {
                            return;
                        }
                        self->batchPrecheckInFlight_ = false;
                        if (found.empty()) {
                            auto proceed = std::move(self->batchOnProceed_);
                            self->batchOnCancel_ = {};
                            if (proceed) proceed();
                            return;
                        }
                        self->batchPendingItems_ = std::move(found);
                        self->decisionDialogBatch_ = true;
                        self->decisionBatchCount_ = static_cast<int>(self->batchPendingItems_.size());
                        self->decisionDialogOpen_ = true;
                        emit self->decisionDialogChanged();
                    },
                    Qt::QueuedConnection
                );
            }
        } else if (kind == BatchJobKind::ApplyDecision) {
            const CatalogRepository emptyCatalog;
            for (const auto& item : applyItems) {
                if (batchGeneration_.load(std::memory_order_acquire) != gen) {
                    break;
                }
                (void)bridge.applyContentChangedDecision(
                    item.photoPath, item.fingerprint, adopt, emptyCatalog, nullptr, nullptr, nullptr
                );
            }
            QPointer<PhotoIdentityController> self(this);
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [self, gen, adopt] {
                        if (self) self->finishBatchDecisionApply(gen, adopt);
                    },
                    Qt::QueuedConnection
                );
            }
        }
        bridge.releaseSharedStore();

        {
            std::lock_guard<std::mutex> lock(batchMutex_);
            batchBusy_ = false;
        }
        batchIdleCv_.notify_all();
    }
}

void PhotoIdentityController::finishBatchDecisionApply(uint64_t gen, bool /*adoptPrevious*/) {
    if (batchGeneration_.load(std::memory_order_acquire) != gen) {
        return;
    }
    batchApplyInFlight_ = false;
    auto proceed = std::move(batchOnProceed_);
    batchOnCancel_ = {};
    if (owner_ != nullptr) {
        if (owner_->workspaceModel_.refreshEditedState()) {
            owner_->syncFolderViewFieldsFromWorkspace();
            if (owner_->workflow_) owner_->workflow_->onFolderChanged();
            emit owner_->folderChanged();
        }
    }
    if (proceed) {
        proceed();
    }
}

void PhotoIdentityController::keepPreviousAdjustments(bool applyToRemaining) {
    if (!decisionDialogOpen_ || owner_ == nullptr) {
        return;
    }
    if (decisionDialogBatch_) {
        const uint64_t gen = batchGeneration_.load(std::memory_order_acquire);
        auto items = std::move(batchPendingItems_);
        decisionDialogOpen_ = false;
        decisionDialogBatch_ = false;
        decisionBatchCount_ = 0;
        batchApplyInFlight_ = true;
        emit decisionDialogChanged();

        {
            std::lock_guard<std::mutex> lock(batchMutex_);
            if (batchShuttingDown_) return;
            ensureBatchThreadLocked();
            pendingBatchKind_ = BatchJobKind::ApplyDecision;
            pendingBatchGen_ = gen;
            pendingBatchDataDir_ = owner_->editStore_.dataDir();
            pendingBatchApplyItems_ = std::move(items);
            pendingBatchAdopt_ = true;
        }
        batchCv_.notify_one();
        return;
    }

    const QString photoPath = singlePhotoPath_;
    const uint64_t photoEpoch = singlePhotoEpoch_;
    const QString fp = singleFingerprint_;
    if (applyToRemaining) {
        owner_->editStore_.setSessionContentChangedDecision(true);
    }
    DarkroomState adoptedState{};
    PhotoIdentityResolutionInfo info{};
    const bool ok = owner_->editStore_.applyContentChangedDecision(
        photoPath, fp, true, owner_->catalog_, &adoptedState, &info, nullptr
    );
    decisionDialogOpen_ = false;
    singlePhotoPath_.clear();
    singlePhotoEpoch_ = 0u;
    singleFingerprint_.clear();
    emit decisionDialogChanged();

    if (ok && info.found && owner_->hasPhoto_ && owner_->photoEpoch_ == photoEpoch && owner_->currentPath_ == photoPath) {
        owner_->applyAdoptedIdentityState(adoptedState);
    }
}

void PhotoIdentityController::discardPreviousAdjustments(bool applyToRemaining) {
    if (!decisionDialogOpen_ || owner_ == nullptr) {
        return;
    }
    if (decisionDialogBatch_) {
        const uint64_t gen = batchGeneration_.load(std::memory_order_acquire);
        auto items = std::move(batchPendingItems_);
        decisionDialogOpen_ = false;
        decisionDialogBatch_ = false;
        decisionBatchCount_ = 0;
        batchApplyInFlight_ = true;
        emit decisionDialogChanged();

        {
            std::lock_guard<std::mutex> lock(batchMutex_);
            if (batchShuttingDown_) return;
            ensureBatchThreadLocked();
            pendingBatchKind_ = BatchJobKind::ApplyDecision;
            pendingBatchGen_ = gen;
            pendingBatchDataDir_ = owner_->editStore_.dataDir();
            pendingBatchApplyItems_ = std::move(items);
            pendingBatchAdopt_ = false;
        }
        batchCv_.notify_one();
        return;
    }

    const QString photoPath = singlePhotoPath_;
    const QString fp = singleFingerprint_;
    if (applyToRemaining) {
        owner_->editStore_.setSessionContentChangedDecision(false);
    }
    (void)owner_->editStore_.applyContentChangedDecision(
        photoPath, fp, false, owner_->catalog_, nullptr, nullptr, nullptr
    );
    decisionDialogOpen_ = false;
    singlePhotoPath_.clear();
    singlePhotoEpoch_ = 0u;
    singleFingerprint_.clear();
    emit decisionDialogChanged();

    ThumbnailCache::shared().invalidatePhoto(photoPath);
    if (owner_->workspaceModel_.applyResolvedPhotoState(photoPath, false, false)) {
        owner_->syncFolderViewFieldsFromWorkspace();
        if (owner_->workflow_) owner_->workflow_->onFolderChanged();
        emit owner_->folderChanged();
    }
}

void PhotoIdentityController::dismissDecisionDialog() {
    if (!decisionDialogOpen_) {
        return;
    }
    if (decisionDialogBatch_) {
        auto onCancel = std::move(batchOnCancel_);
        cancelBatchPrecheck();
        if (onCancel) {
            onCancel();
        }
        return;
    }
    // 按 Esc 或关窗口当没选：旧记录不动，下次打开再问。
    decisionDialogOpen_ = false;
    singlePhotoPath_.clear();
    singlePhotoEpoch_ = 0u;
    singleFingerprint_.clear();
    emit decisionDialogChanged();
}

// --- 测试辅助接口 ---

void PhotoIdentityController::configureBackfillForTesting(const BackfillOptions& options) {
    backfillOptions_ = options;
}

void PhotoIdentityController::restartBackfillForTesting(const BackfillOptions& options) {
    backfillOptions_ = options;
    if (observedStore_ && observedStore_->isOpen()) {
        EditStoreBackfillService::shared().start(observedStore_, backfillOptions_);
    }
}

void PhotoIdentityController::startDailyBackupWithProvider(
    EditStoreBackupWorker::DateProvider dateProvider,
    EditStoreBackupWorker::BackupCallback onExecuted
) {
    customBackupDateProvider_ = std::move(dateProvider);
    customBackupCallback_ = std::move(onExecuted);
    if (observedStore_ && observedStore_->isOpen()) {
        backupWorker_.stopAndWait();
        backupWorker_.startForStore(observedStore_, customBackupDateProvider_, customBackupCallback_);
    }
}

bool PhotoIdentityController::waitForPendingBackup(int timeoutMs) {
    return backupWorker_.waitForPending(timeoutMs);
}

bool PhotoIdentityController::waitForBackfillIdle(int timeoutMs) {
    return EditStoreBackfillService::shared().waitUntilIdle(timeoutMs);
}

bool PhotoIdentityController::isBackfillActive() const {
    return observedStore_ && EditStoreBackfillService::shared().isActiveForStore(observedStore_.get());
}

void* PhotoIdentityController::activeStoreHandleForTesting() const {
    return observedStore_ ? static_cast<void*>(observedStore_->rawHandle()) : nullptr;
}

}  // namespace rawlab
