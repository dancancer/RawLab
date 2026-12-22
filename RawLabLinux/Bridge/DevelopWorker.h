#pragma once

#include "Rfb1Encoder.h"
#include "sony2fuji_c.h"

#include <QImage>
#include <QString>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>

namespace rawlab {

struct RenderedFrame {
    QImage image;
    uint64_t photoEpoch = 0u;
    uint64_t paramEpoch = 0u;
    bool interactive = false;
    int backend = static_cast<int>(SONY2FUJI_BACKEND_CPU);
    std::array<uint32_t, 768> rgbBins{};
    uint32_t shadowClipPixels = 0u;
    uint32_t highlightClipPixels = 0u;
    uint32_t totalPixels = 0u;
    bool hasHistogram = false;
    bool isRaster = false;
    bool isX3f = false;
    bool hasAsShotWb = false;
    float asShotTempKelvin = 6500.0f;
    float asShotTint = 0.0f;
    uint32_t nativeWidth = 0u;
    uint32_t nativeHeight = 0u;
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
    std::string editStateJson;  // When non-empty, committed atomically via sony2fuji_apply_params_json
    uint32_t previewLongEdge = 2048u;  // 0 = native FINAL render
    bool interactive = false;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
};

struct ExportJob {
    uint64_t exportId = 0u;
    std::string photoPath;
    std::string editStateJson;
    std::string outputPath;
    sony2fuji_output_format outputFormat = SONY2FUJI_OUTPUT_JPEG;
    uint32_t jpegQuality = 92u;
    uint32_t longEdge = 0u;
    uint32_t metadataPrivacyFlags = SONY2FUJI_METADATA_PRIVACY_NONE;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
};

class DevelopWorker {
public:
    using FrameCallback = std::function<void(std::shared_ptr<const RenderedFrame>)>;
    using ErrorCallback = std::function<void(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message)>;
    using ClearCallback = std::function<void(uint64_t photoEpoch)>;
    using ExportCallback = std::function<void(
        uint64_t exportId,
        bool success,
        const QString& outputPath,
        const QString& message,
        quint64 bytesWritten
    )>;

    DevelopWorker(
        FrameCallback onFrame,
        ErrorCallback onError,
        ClearCallback onCleared = {},
        ExportCallback onExportFinished = {}
    );
    ~DevelopWorker();

    DevelopWorker(const DevelopWorker&) = delete;
    DevelopWorker& operator=(const DevelopWorker&) = delete;

    void enqueueRender(DevelopJob job);
    void enqueueClear(uint64_t photoEpoch);
    void enqueueExport(ExportJob job);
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
    bool ensurePhotoLoaded(const std::string& photoPath, uint64_t photoEpoch, QString& errorOut);
    bool applyGpuMode(sony2fuji_gpu_mode gpuMode, QString& errorOut);
    void processRenderJob(const DevelopJob& job);
    void processExportJob(const ExportJob& job);
    bool isSuperseded(uint64_t photoEpoch, uint64_t paramEpoch) const noexcept;

    FrameCallback onFrame_;
    ErrorCallback onError_;
    ClearCallback onCleared_;
    ExportCallback onExportFinished_;

    std::string lensDbPath_;
    sony2fuji_session* session_ = nullptr;
    sony2fuji_gpu_mode configuredGpuMode_ = SONY2FUJI_GPU_AUTO;
    SessionCommitTracker commitTracker_;

    sony2fuji_buffer cachedRaster_{};
    std::string loadedPath_;
    uint64_t loadedPhotoEpoch_ = 0u;
    sony2fuji_file_kind loadedKind_ = SONY2FUJI_FILE_KIND_UNKNOWN;
    bool loadedIsX3f_ = false;
    sony2fuji_x3f_mode loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;
    bool loadedHasAsShotWb_ = false;
    float loadedAsShotTemp_ = 6500.0f;
    float loadedAsShotTint_ = 0.0f;
    uint32_t loadedNativeWidth_ = 0u;
    uint32_t loadedNativeHeight_ = 0u;

    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::condition_variable idleCv_;
    std::optional<DevelopJob> pendingJob_;
    std::queue<ExportJob> exportQueue_;
    bool busy_ = false;

    std::atomic<bool> shuttingDown_{false};
    std::atomic<bool> exportingActive_{false};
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
