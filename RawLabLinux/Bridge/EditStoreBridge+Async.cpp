#include "EditStoreBridge.h"

#include "../Workspace/WorkspaceFolderModel.h"

#include <QFile>

#include <chrono>

namespace rawlab {

uint64_t EditStoreBridge::readNotifyFileSequence(const QString& notifyPath) {
    QFile f(notifyPath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        return 0u;
    }
    const QByteArray raw = f.read(64).trimmed();
    bool ok = false;
    const qulonglong val = raw.toULongLong(&ok, 10);
    return ok ? static_cast<uint64_t>(val) : 0u;
}

uint64_t EditStoreBridge::bumpPhotoSaveEpoch(const QString& photoPath) {
    const uint64_t epoch = bumpSaveEpoch();
    const std::string key = WorkspaceFolderModel::canonicalizePath(photoPath).toStdString();
    std::lock_guard<std::mutex> lock(saveQueueMutex_);
    if (!key.empty()) {
        latestEpochByPhoto_[key] = epoch;
    }
    return epoch;
}

uint64_t EditStoreBridge::enqueueSaveAsync(
    const QString& photoPath,
    const DarkroomState& state,
    bool isRaster,
    SaveCompleteCallback onDone,
    const CaptureSharpeningSettings& baselineCs
) {
    const uint64_t epoch = bumpSaveEpoch();
    const QString canon = WorkspaceFolderModel::canonicalizePath(photoPath);
    const std::string key = (canon.isEmpty() ? photoPath : canon).toStdString();
    {
        std::lock_guard<std::mutex> lock(saveQueueMutex_);
        if (saveThreadShuttingDown_) {
            return epoch;
        }
        ensureSaveThreadLocked();
        latestEpochByPhoto_[key] = epoch;
        // Coalesce any queued (not yet active) save for the exact same photo while preserving other photos' saves.
        for (auto it = saveQueue_.begin(); it != saveQueue_.end(); ) {
            if (it->canonicalKey == key) {
                it = saveQueue_.erase(it);
            } else {
                ++it;
            }
        }
        AsyncSaveTask task{};
        task.epoch = epoch;
        task.canonicalKey = key;
        task.photoPath = photoPath;
        task.state = state;
        task.isRaster = isRaster;
        task.baselineCs = baselineCs;
        task.onDone = std::move(onDone);
        saveQueue_.push_back(std::move(task));
    }
    saveQueueCv_.notify_one();
    return epoch;
}

size_t EditStoreBridge::inFlightSaveCount() const noexcept {
    std::lock_guard<std::mutex> lock(saveQueueMutex_);
    return saveQueue_.size() + activeSaves_;
}

bool EditStoreBridge::drainPendingSaves(int timeoutMs) {
    std::unique_lock<std::mutex> lock(saveQueueMutex_);
    return saveIdleCv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] {
        return saveQueue_.empty() && activeSaves_ == 0u;
    });
}

void EditStoreBridge::ensureSaveThreadLocked() {
    if (saveThread_.joinable() || saveThreadShuttingDown_) {
        return;
    }
    saveThread_ = std::thread([this] { saveWorkerLoop(); });
}

void EditStoreBridge::saveWorkerLoop() {
    while (true) {
        AsyncSaveTask task{};
        bool shouldWrite = true;
        {
            std::unique_lock<std::mutex> lock(saveQueueMutex_);
            saveQueueCv_.wait(lock, [this] { return saveThreadShuttingDown_ || !saveQueue_.empty(); });
            if (saveThreadShuttingDown_ && saveQueue_.empty()) {
                break;
            }
            task = std::move(saveQueue_.front());
            saveQueue_.pop_front();
            auto it = latestEpochByPhoto_.find(task.canonicalKey);
            if (it != latestEpochByPhoto_.end() && task.epoch < it->second) {
                shouldWrite = false;
            }
            ++activeSaves_;
        }

        bool ok = true;
        bool skipped = !shouldWrite;
        EditWriteStamp stamp{};
        QString err;
        if (shouldWrite) {
            ok = savePhotoEdit(task.photoPath, task.state, task.isRaster, &err, &stamp, task.baselineCs);
        }

        if (task.onDone) {
            task.onDone(task.epoch, task.photoPath, ok, skipped, stamp, err);
        }

        {
            std::lock_guard<std::mutex> lock(saveQueueMutex_);
            if (activeSaves_ > 0u) {
                --activeSaves_;
            }
        }
        saveIdleCv_.notify_all();
    }
}

}  // namespace rawlab
