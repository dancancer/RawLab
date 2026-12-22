#include "EditStoreBridge.h"

#include <chrono>

namespace rawlab {

uint64_t EditStoreBridge::enqueueSaveAsync(
    const QString& photoPath,
    const DarkroomState& state,
    bool isRaster,
    SaveCompleteCallback onDone
) {
    const uint64_t epoch = bumpSaveEpoch();
    {
        std::lock_guard<std::mutex> lock(saveQueueMutex_);
        if (saveThreadShuttingDown_) {
            return epoch;
        }
        ensureSaveThreadLocked();
        AsyncSaveTask task{};
        task.epoch = epoch;
        task.photoPath = photoPath;
        task.state = state;
        task.isRaster = isRaster;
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
        {
            std::unique_lock<std::mutex> lock(saveQueueMutex_);
            saveQueueCv_.wait(lock, [this] { return saveThreadShuttingDown_ || !saveQueue_.empty(); });
            if (saveThreadShuttingDown_ && saveQueue_.empty()) {
                break;
            }
            task = std::move(saveQueue_.front());
            saveQueue_.pop_front();
            ++activeSaves_;
        }

        bool ok = true;
        QString err;
        if (task.epoch >= latestSaveEpoch_.load(std::memory_order_acquire)) {
            ok = savePhotoEdit(task.photoPath, task.state, task.isRaster, &err);
        }

        {
            std::lock_guard<std::mutex> lock(saveQueueMutex_);
            if (activeSaves_ > 0u) {
                --activeSaves_;
            }
        }
        saveIdleCv_.notify_all();

        if (task.onDone) {
            task.onDone(task.epoch, task.photoPath, ok, err);
        }
    }
}

}  // namespace rawlab
