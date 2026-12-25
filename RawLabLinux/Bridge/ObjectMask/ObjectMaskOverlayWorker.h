#pragma once

#include "sony2fuji_c.h"

#include <QImage>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace rawlab {

struct ObjectMaskOverlayJob {
    uint64_t photoEpoch = 0u;
    uint64_t overlayEpoch = 0u;
    std::string photoPath;
    bool isRaster = false;
    std::string editStateJson;
    uint32_t longEdge = 1024u;
};

// 独立于主显影线程的「选择物体」选区叠加工作线程：只渲染纯栅格物体选区（不读原图像素、不排在整图重渲染后面）。
class ObjectMaskOverlayWorker {
public:
    using Callback = std::function<void(QImage image, uint64_t photoEpoch, uint64_t overlayEpoch)>;

    explicit ObjectMaskOverlayWorker(Callback onFrame);
    ~ObjectMaskOverlayWorker();

    ObjectMaskOverlayWorker(const ObjectMaskOverlayWorker&) = delete;
    ObjectMaskOverlayWorker& operator=(const ObjectMaskOverlayWorker&) = delete;

    void enqueue(ObjectMaskOverlayJob job);
    void cancel(uint64_t newOverlayEpoch);
    void clearCache();

private:
    static int32_t cancelCallback(void* context) noexcept;
    bool isSuperseded(uint64_t photoEpoch, uint64_t overlayEpoch) const noexcept;
    bool ensureSession();
    void releaseCachedRaster() noexcept;
    void processJob(const ObjectMaskOverlayJob& job);
    void workerLoop();

    Callback onFrame_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::optional<ObjectMaskOverlayJob> pending_;
    bool clearCacheRequested_ = false;

    std::atomic<bool> shuttingDown_{false};
    std::atomic<uint64_t> latestPhotoEpoch_{0u};
    std::atomic<uint64_t> latestOverlayEpoch_{0u};
    std::atomic<uint64_t> activePhotoEpoch_{0u};
    std::atomic<uint64_t> activeOverlayEpoch_{0u};

    sony2fuji_session* session_ = nullptr;
    std::string cachedRasterPath_;
    sony2fuji_buffer cachedRaster_{};

    std::thread worker_;
};

}  // namespace rawlab
