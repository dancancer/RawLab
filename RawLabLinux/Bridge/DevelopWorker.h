#pragma once

#include "Rfb1Encoder.h"
#include "sony2fuji_c.h"

#include <QImage>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace rawlab {

struct RenderedFrame {
    QImage image;
    uint64_t photoEpoch = 0u;
    uint64_t paramEpoch = 0u;
    bool interactive = false;
    int backend = static_cast<int>(SONY2FUJI_BACKEND_CPU);
};

struct DevelopJob {
    enum class Type {
        Render,
        Clear
    };

    Type type = Type::Render;
    uint64_t photoEpoch = 0u;
    uint64_t paramEpoch = 0u;
    std::string photoPath;
    SdrDevelopParams params{};
    uint32_t previewLongEdge = 2048u;  // 0 = native FINAL render
    bool interactive = false;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
};

class DevelopWorker {
public:
    using FrameCallback = std::function<void(std::shared_ptr<const RenderedFrame>)>;
    using ErrorCallback = std::function<void(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message)>;
    using ClearCallback = std::function<void(uint64_t photoEpoch)>;

    DevelopWorker(FrameCallback onFrame, ErrorCallback onError, ClearCallback onCleared = {});
    ~DevelopWorker();

    DevelopWorker(const DevelopWorker&) = delete;
    DevelopWorker& operator=(const DevelopWorker&) = delete;

    void enqueueRender(DevelopJob job);
    void enqueueClear(uint64_t photoEpoch);
    bool waitForIdle(int timeoutMs = 5000);

    size_t cachedRasterBytes() const noexcept { return cachedRasterBytes_.load(std::memory_order_acquire); }
    uint64_t cancelledCount() const noexcept { return cancelledCount_.load(std::memory_order_acquire); }
    uint64_t coalescedCount() const noexcept { return coalescedCount_.load(std::memory_order_acquire); }
    uint64_t completedCount() const noexcept { return completedCount_.load(std::memory_order_acquire); }
    uint64_t fullSnapshotCount() const noexcept { return fullSnapshotCount_.load(std::memory_order_acquire); }
    uint64_t incrementalPatchCount() const noexcept { return incrementalPatchCount_.load(std::memory_order_acquire); }

private:
    static int32_t cancelCallback(void* context) noexcept;

    void workerLoop();
    bool createConfiguredSession();
    void destroySession();
    void resetPhotoState();
    bool ensurePhotoLoaded(const DevelopJob& job, QString& errorOut);
    void processRenderJob(const DevelopJob& job);
    bool isSuperseded(uint64_t photoEpoch, uint64_t paramEpoch) const noexcept;

    FrameCallback onFrame_;
    ErrorCallback onError_;
    ClearCallback onCleared_;

    std::string lensDbPath_;
    sony2fuji_session* session_ = nullptr;
    sony2fuji_gpu_mode configuredGpuMode_ = SONY2FUJI_GPU_AUTO;
    SessionCommitTracker commitTracker_;

    sony2fuji_buffer cachedRaster_{};
    std::string loadedPath_;
    uint64_t loadedPhotoEpoch_ = 0u;
    sony2fuji_file_kind loadedKind_ = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_x3f_mode loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;

    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::condition_variable idleCv_;
    std::optional<DevelopJob> pendingJob_;
    bool busy_ = false;

    std::atomic<bool> shuttingDown_{false};
    std::atomic<uint64_t> latestPhotoEpoch_{0u};
    std::atomic<uint64_t> latestParamEpoch_{0u};
    std::atomic<uint64_t> activePhotoEpoch_{0u};
    std::atomic<uint64_t> activeJobEpoch_{0u};

    std::atomic<size_t> cachedRasterBytes_{0u};
    std::atomic<uint64_t> cancelledCount_{0u};
    std::atomic<uint64_t> coalescedCount_{0u};
    std::atomic<uint64_t> completedCount_{0u};
    std::atomic<uint64_t> fullSnapshotCount_{0u};
    std::atomic<uint64_t> incrementalPatchCount_{0u};

    std::thread workerThread_;
};

}  // namespace rawlab
