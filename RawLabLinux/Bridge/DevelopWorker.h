#pragma once

#include "DetailEffectsTypes.h"
#include "AiDenoise/AiDenoiseCore.h"
#include "AutoAdjust/AutoAdjustTypes.h"
#include "Rfb1Encoder.h"
#include "../Viewport/LinuxColorMonitor.h"
#include "../Viewport/LinuxDmabufSurface.h"
#include "sony2fuji_c.h"

#include <QImage>
#include <QString>

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

namespace rawlab {

struct RenderedFrame {
    QImage image;
    std::shared_ptr<const LinuxDmabufFrameBuffer> dmabuf;
    uint64_t photoEpoch = 0u;
    uint64_t paramEpoch = 0u;
    uint64_t overlayEpoch = 0u;
    bool interactive = false;
    bool isProgressiveStage1 = false;
    bool isMaskPreview = false;
    bool isNeutralCompare = false;
    bool isSplitBeforeCompare = false;
    uint64_t compareToken = 0u;
    bool isUncroppedFramingPreview = false;
    bool isIsolatedMaskPreview = false;
    QImage gamutImage;
    QImage clippingMaskImage;
    bool hasClippingMask = false;
    int backend = static_cast<int>(SONY2FUJI_BACKEND_CPU);
    std::array<uint32_t, 768> rgbBins{};
    uint32_t shadowClipPixels = 0u;
    uint32_t highlightClipPixels = 0u;
    uint32_t totalPixels = 0u;
    bool hasHistogram = false;
    bool isRaster = false;
    bool isX3f = false;
    bool isHdrPhoto = false;
    bool hasAsShotWb = false;
    float asShotTempKelvin = 6500.0f;
    float asShotTint = 0.0f;
    uint32_t nativeWidth = 0u;
    uint32_t nativeHeight = 0u;
    uint32_t orientedSourceWidth = 0u;
    uint32_t orientedSourceHeight = 0u;
    uint32_t rawCapabilities = 0u;
    bool hasRawCapabilities = false;
    CaptureSharpeningReportInfo captureSharpeningReport{};
    LensReportInfo lensReport{};

    bool hasPixelPayload() const noexcept { return (dmabuf && dmabuf->isValid()) || !image.isNull(); }
    int frameWidth() const noexcept { return (dmabuf && dmabuf->isValid()) ? static_cast<int>(dmabuf->width) : image.width(); }
    int frameHeight() const noexcept { return (dmabuf && dmabuf->isValid()) ? static_cast<int>(dmabuf->height) : image.height(); }
    QImage resolveCpuImage() const;
};

struct DetailRoiFrame {
    QImage image;
    uint64_t photoEpoch = 0u;
    uint64_t paramEpoch = 0u;
    double normX0 = 0.0;
    double normY0 = 0.0;
    double normX1 = 1.0;
    double normY1 = 1.0;
    uint32_t fullNativeWidth = 0u;
    uint32_t fullNativeHeight = 0u;
};

struct LocalMaskOverlayFrame {
    QImage image;
    uint64_t photoEpoch = 0u;
    uint64_t paramEpoch = 0u;
    uint64_t overlayEpoch = 0u;
    std::string layerId;
};

struct RangeSampleResult {
    uint64_t photoEpoch = 0u;
    uint64_t requestId = 0u;
    bool valid = false;
    double hueDeg = 0.0;
    double saturationPct = 0.0;
    double brightnessPct = 0.0;
    double luminance = 0.0;
    uint8_t r = 0u;
    uint8_t g = 0u;
    uint8_t b = 0u;
};

struct DevelopJob {
    enum class Type {
        Render,
        Clear,
        CompareRender,
        ClippingAnalyze,
        DetailRoi,
        CaptureSharpeningMask,
        SharpenMask,
        LocalMaskOverlay,
        RangeEyedropperSample
    };

    Type type = Type::Render;
    uint64_t photoEpoch = 0u;
    uint64_t paramEpoch = 0u;
    uint64_t overlayEpoch = 0u;
    std::string photoPath;
    SdrDevelopParams params{};
    std::string editStateJson;  // When non-empty, committed atomically via sony2fuji_apply_params_json
    DisplayColorPipelineConfig colorPipeline{};
    uint32_t previewLongEdge = 2048u;  // 0 = native FINAL render
    bool interactive = false;
    bool allowProgressiveStage1 = false;
    bool isNeutralCompare = false;
    bool isSplitBeforeCompare = false;
    uint64_t compareToken = 0u;
    bool computeClippingMask = false;
    bool isUncroppedFramingPreview = false;
    bool isIsolatedMaskPreview = false;
    QImage analyzeSourceImage;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
    AiSessionConfig ai{};

    // Optional normalized ROI / mask preview parameters.
    double roiNormX0 = 0.0;
    double roiNormY0 = 0.0;
    double roiNormX1 = 1.0;
    double roiNormY1 = 1.0;
    uint32_t roiMaxLongEdge = 1536u;
    float sharpenMaskRadius = 1.0f;
    float sharpenMasking = 0.0f;
    int32_t maskOverlayLayerIndex = -1;
    std::string maskOverlayLayerId;
    double sampleNormX = 0.5;
    double sampleNormY = 0.5;
    uint64_t sampleRequestId = 0u;
};

struct PrefetchJob {
    std::string photoPath;
    SdrDevelopParams params{};
    std::string editStateJson;
    uint32_t previewLongEdge = 2048u;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
};

struct LookPreviewJob {
    uint64_t requestId = 0u;
    uint64_t photoEpoch = 0u;
    uint64_t cancelEpoch = 0u;
    int domain = 0;
    std::string itemId;
    std::string photoPath;
    SdrDevelopParams params{};
    std::string editStateJson;
    DisplayColorPipelineConfig colorPipeline{};
    uint32_t longEdge = 192u;
    sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
    AiSessionConfig ai{};
};

struct LookPreviewResult {
    uint64_t requestId = 0u;
    uint64_t photoEpoch = 0u;
    int domain = 0;
    std::string itemId;
    bool cancelled = false;
    QImage image;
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
    AiSessionConfig ai{};
    QString aiPendingText;
};

class DevelopWorker {
public:
    using FrameCallback = std::function<void(std::shared_ptr<const RenderedFrame>)>;
    using ErrorCallback = std::function<void(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message)>;
    using AiFailureCallback = std::function<void(uint64_t photoEpoch, uint64_t paramEpoch, bool notReady, const QString& message)>;
    using ClearCallback = std::function<void(uint64_t photoEpoch)>;
    using ExportCallback = std::function<void(
        uint64_t exportId,
        bool success,
        const QString& outputPath,
        const QString& message,
        quint64 bytesWritten
    )>;
    using DetailRoiCallback = std::function<void(std::shared_ptr<const DetailRoiFrame>)>;
    using LocalMaskOverlayCallback = std::function<void(std::shared_ptr<const LocalMaskOverlayFrame>)>;
    using RangeSampleCallback = std::function<void(const RangeSampleResult&)>;
    using ClippingCallback = std::function<void(uint64_t photoEpoch, uint64_t paramEpoch, bool isCompare, uint64_t compareToken, bool isNeutral, QImage mask)>;
    using LookPreviewCallback = std::function<void(LookPreviewResult)>;
    using AutoAdjustCallback = std::function<void(AutoAdjustResult)>;

    DevelopWorker(
        FrameCallback onFrame,
        ErrorCallback onError,
        ClearCallback onCleared = {},
        ExportCallback onExportFinished = {},
        DetailRoiCallback onDetailRoi = {}
    );
    ~DevelopWorker();

    DevelopWorker(const DevelopWorker&) = delete;
    DevelopWorker& operator=(const DevelopWorker&) = delete;

    void enqueueRender(DevelopJob job);
    void enqueueClear(uint64_t photoEpoch);
    void enqueueCompareRender(DevelopJob job);
    void enqueueClippingAnalyze(DevelopJob job);
    void setClippingCallback(ClippingCallback cb);
    void setAiFailureCallback(AiFailureCallback cb);
    void enqueueDetailRoi(DevelopJob job);
    void enqueueMaskPreview(DevelopJob job);
    void cancelOverlays(uint64_t newOverlayEpoch);
    void setLocalMaskOverlayCallback(LocalMaskOverlayCallback cb);
    void setRangeSampleCallback(RangeSampleCallback cb);
    void enqueueLocalMaskOverlay(DevelopJob job);
    void cancelLocalMaskOverlay(uint64_t newLocalOverlayEpoch);
    void enqueueRangeSample(DevelopJob job);
    void enqueuePrefetch(PrefetchJob job);
    void cancelPrefetch();
    void setLookPreviewCallback(LookPreviewCallback cb);
    void enqueueLookPreview(LookPreviewJob job);
    void cancelLookPreview(uint64_t newCancelEpoch);
    void setAutoAdjustCallback(AutoAdjustCallback cb);
    void enqueueAutoAdjust(AutoAdjustJob job);
    void cancelAutoAdjust(uint64_t newCancelEpoch);
    bool hasUrgentOrOverlayWork() const noexcept;
    void enqueueExport(ExportJob job);
    bool waitForIdle(int timeoutMs = 5000);

    void setViewportAcceptsDmabuf(bool accepts) noexcept { viewportAcceptsDmabuf_.store(accepts, std::memory_order_release); }
    void setViewportDmabufCaps(const DmabufContextCaps& caps);
    void setForceDmabufForTest(bool force) noexcept { forceDmabufForTest_.store(force, std::memory_order_release); }
    bool dmabufSurfaceSupported(sony2fuji_gpu_mode mode = SONY2FUJI_GPU_AUTO) const noexcept;
    uint64_t zeroCopyFrameCount() const noexcept { return zeroCopyFrameCount_.load(std::memory_order_acquire); }
    uint64_t hostBufferFrameCount() const noexcept { return hostBufferFrameCount_.load(std::memory_order_acquire); }

    size_t cachedRasterBytes() const noexcept { return cachedRasterBytes_.load(std::memory_order_acquire); }
    uint64_t cancelledCount() const noexcept { return cancelledCount_.load(std::memory_order_acquire); }
    uint64_t coalescedCount() const noexcept { return coalescedCount_.load(std::memory_order_acquire); }
    uint64_t completedCount() const noexcept { return completedCount_.load(std::memory_order_acquire); }
    uint64_t fullSnapshotCount() const noexcept { return fullSnapshotCount_.load(std::memory_order_acquire); }
    uint64_t incrementalPatchCount() const noexcept { return incrementalPatchCount_.load(std::memory_order_acquire); }
    uint64_t warmSessionHitCount() const noexcept { return warmSessionHitCount_.load(std::memory_order_acquire); }
    uint64_t progressiveStage1Count() const noexcept { return progressiveStage1Count_.load(std::memory_order_acquire); }
    uint64_t prefetchCompletedCount() const noexcept { return prefetchCompletedCount_.load(std::memory_order_acquire); }
    uint64_t prefetchCancelledCount() const noexcept { return prefetchCancelledCount_.load(std::memory_order_acquire); }
    uint64_t detailRoiCompletedCount() const noexcept { return detailRoiCompletedCount_.load(std::memory_order_acquire); }
    size_t warmStandbyCount() const noexcept { return warmStandbyCount_.load(std::memory_order_acquire); }
    static std::string discoverLensDatabasePath();

private:
    struct DiskFileStamp {
        std::string canonicalPath;
        int64_t size = 0;
        int64_t mtimeSec = 0;
        int64_t mtimeNsec = 0;
        uint64_t inode = 0u;
        bool valid = false;

        bool operator==(const DiskFileStamp& o) const noexcept {
            return valid && o.valid &&
                   canonicalPath == o.canonicalPath &&
                   size == o.size &&
                   mtimeSec == o.mtimeSec &&
                   mtimeNsec == o.mtimeNsec &&
                   inode == o.inode;
        }
        bool operator!=(const DiskFileStamp& o) const noexcept { return !(*this == o); }
    };

    struct WarmSessionSlot {
        DiskFileStamp stamp{};
        sony2fuji_session* session = nullptr;
        sony2fuji_gpu_mode gpuMode = SONY2FUJI_GPU_AUTO;
        SessionCommitTracker commitTracker{};
        sony2fuji_buffer cachedRaster{};
        sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
        bool isX3f = false;
        sony2fuji_x3f_mode x3fMode = SONY2FUJI_X3F_LEGACY;
        bool hasAsShotWb = false;
        float asShotTemp = 6500.0f;
        float asShotTint = 0.0f;
        uint32_t nativeWidth = 0u;
        uint32_t nativeHeight = 0u;
        uint32_t rawCapabilities = 0u;
        bool hasRawCapabilities = false;
        LensReportInfo initialLensReport{};
        bool lensInspected = false;
    };

    static constexpr size_t kMaxWarmStandbySessions = 2u;

    static int32_t cancelCallback(void* context) noexcept;
    static DiskFileStamp readDiskFileStamp(const std::string& path);
    static void destroyWarmSlot(WarmSessionSlot& slot) noexcept;

    void workerLoop();
    bool createConfiguredSession(sony2fuji_session*& outSession, sony2fuji_gpu_mode& outGpuMode);
    void destroySession();
    void resetPhotoState(bool clearWarmPool);
    void parkActiveIntoWarmPool();
    bool tryAdoptWarmSession(const DiskFileStamp& stamp, sony2fuji_gpu_mode desiredGpuMode, uint64_t photoEpoch);
    void clearWarmPool();
    void updateCachedRasterMetric();
    bool ensurePhotoLoaded(
        const std::string& photoPath,
        uint64_t photoEpoch,
        sony2fuji_gpu_mode desiredGpuMode,
        bool& outAdoptedWarm,
        QString& errorOut
    );
    bool applyGpuMode(sony2fuji_gpu_mode gpuMode, QString& errorOut);
    sony2fuji_status commitJobParams(
        sony2fuji_session* targetSession,
        SessionCommitTracker& tracker,
        sony2fuji_file_kind kind,
        bool isX3f,
        sony2fuji_x3f_mode defaultX3fMode,
        const SdrDevelopParams& params,
        const std::string& editStateJson,
        const AiSessionConfig& ai,
        bool recordTrackerMetrics
    );
    void reportRenderFailure(const DevelopJob& job, const char* prefix, sony2fuji_status status);
    enum class DmabufPassOutcome {
        Rendered,
        Cancelled,
        FallbackToBuffer
    };

    uint64_t computeSurfaceSizeKey(const DevelopJob& job, bool forceInteractiveStage) const noexcept;
    void recordSurfaceSize(uint64_t key, uint32_t width, uint32_t height);
    bool predictTargetSurfaceSize(
        const DevelopJob& job,
        bool forceInteractiveStage,
        uint64_t key,
        uint32_t& outW,
        uint32_t& outH
    ) const;
    DmabufPassOutcome tryRenderDmabufSurfacePass(
        const DevelopJob& job,
        const sony2fuji_render_options_v1& baseOpts,
        bool forceInteractiveStage,
        bool wantClip,
        std::shared_ptr<RenderedFrame>& outFrame
    );
    std::shared_ptr<RenderedFrame> buildHostRenderedFrame(
        const DevelopJob& job,
        sony2fuji_buffer& outBuf,
        bool isStage1Pass,
        bool previewIntent,
        bool wantClip
    );

    void processRenderJob(const DevelopJob& job);
    void processCompareRenderJob(const DevelopJob& job);
    void processClippingAnalyzeJob(const DevelopJob& job);
    void ensureRawLensInspected();
    void populateSessionMetadataOnFrame(RenderedFrame& frame, const SdrDevelopParams& jobParams, bool isStage1Pass);
    void processDetailRoiJob(const DevelopJob& job);
    void processCaptureSharpeningMaskJob(const DevelopJob& job);
    void processSharpenMaskJob(const DevelopJob& job);
    void processLocalMaskOverlayJob(const DevelopJob& job);
    void processRangeEyedropperSampleJob(const DevelopJob& job);
    void processLookPreviewJob(const LookPreviewJob& job);
    void processAutoAdjustJob(const AutoAdjustJob& job);
    void processPrefetchJob(const PrefetchJob& job);
    void processExportJob(const ExportJob& job);
    bool isSuperseded(uint64_t photoEpoch, uint64_t paramEpoch) const noexcept;
    bool isOverlaySuperseded(uint64_t photoEpoch, uint64_t paramEpoch, uint64_t overlayEpoch) const noexcept;
    bool isLocalOverlaySuperseded(uint64_t photoEpoch, uint64_t localOverlayEpoch) const noexcept;
    bool isLookPreviewCancelled(const LookPreviewJob& job) const noexcept;
    bool isAutoAdjustCancelled(const AutoAdjustJob& job) const noexcept;

    FrameCallback onFrame_;
    ErrorCallback onError_;
    ClearCallback onCleared_;
    ExportCallback onExportFinished_;
    DetailRoiCallback onDetailRoi_;
    LocalMaskOverlayCallback onLocalMaskOverlay_;
    RangeSampleCallback onRangeSample_;
    ClippingCallback onClipping_;
    AiFailureCallback onAiFailure_;
    LookPreviewCallback onLookPreview_;
    AutoAdjustCallback onAutoAdjust_;

    std::string lensDbPath_;
    sony2fuji_session* session_ = nullptr;
    sony2fuji_gpu_mode configuredGpuMode_ = SONY2FUJI_GPU_AUTO;
    SessionCommitTracker commitTracker_;

    sony2fuji_buffer cachedRaster_{};
    DiskFileStamp loadedStamp_{};
    std::string loadedPath_;
    uint64_t loadedPhotoEpoch_ = 0u;
    sony2fuji_file_kind loadedKind_ = SONY2FUJI_FILE_KIND_UNKNOWN;
    bool loadedIsX3f_ = false;
    bool loadedIsHdr_ = false;
    sony2fuji_x3f_mode loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;
    bool loadedHasAsShotWb_ = false;
    float loadedAsShotTemp_ = 6500.0f;
    float loadedAsShotTint_ = 0.0f;
    uint32_t loadedNativeWidth_ = 0u;
    uint32_t loadedNativeHeight_ = 0u;
    uint32_t loadedRawCapabilities_ = 0u;
    bool loadedHasRawCapabilities_ = false;
    LensReportInfo loadedInitialLensReport_{};
    bool loadedLensInspected_ = false;

    std::deque<WarmSessionSlot> warmStandby_;
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> surfaceSizeCache_;
    LinuxDmabufPool dmabufPool_;
    std::atomic<bool> viewportAcceptsDmabuf_{false};
    std::atomic<bool> viewportHasModifiers_{false};
    std::atomic<bool> forceDmabufForTest_{false};
    std::atomic<bool> gpuExportUnsupported_{false};
    std::atomic<uint64_t> zeroCopyFrameCount_{0u};
    std::atomic<uint64_t> hostBufferFrameCount_{0u};

    mutable std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::condition_variable idleCv_;
    std::optional<DevelopJob> pendingJob_;
    std::optional<DevelopJob> pendingNeutralCompareJob_;
    std::optional<DevelopJob> pendingSplitCompareJob_;
    std::optional<DevelopJob> pendingAfterClippingJob_;
    std::optional<DevelopJob> pendingBeforeClippingJob_;
    std::optional<DevelopJob> pendingOverlayJob_;
    std::optional<DevelopJob> pendingLocalOverlayJob_;
    std::optional<DevelopJob> pendingRangeSampleJob_;
    std::optional<LookPreviewJob> pendingLookPreviewJob_;
    std::optional<AutoAdjustJob> pendingAutoAdjustJob_;
    std::optional<PrefetchJob> pendingPrefetch_;
    std::queue<ExportJob> exportQueue_;
    bool busy_ = false;

    std::atomic<bool> shuttingDown_{false};
    std::atomic<bool> exportingActive_{false};
    std::atomic<bool> compareActive_{false};
    std::atomic<bool> autoAdjustActive_{false};
    std::atomic<bool> lookPreviewActive_{false};
    std::atomic<bool> prefetchActive_{false};
    std::atomic<bool> overlayActive_{false};
    std::atomic<bool> localOverlayActive_{false};
    std::atomic<uint32_t> urgentPending_{0u};
    std::atomic<uint64_t> latestPhotoEpoch_{0u};
    std::atomic<uint64_t> latestParamEpoch_{0u};
    std::atomic<uint64_t> latestOverlayEpoch_{0u};
    std::atomic<uint64_t> latestLocalOverlayEpoch_{0u};
    std::atomic<uint64_t> latestLookPreviewCancelEpoch_{0u};
    std::atomic<uint64_t> latestAutoAdjustCancelEpoch_{0u};
    std::atomic<uint64_t> latestRangeSampleId_{0u};
    std::atomic<uint64_t> activePhotoEpoch_{0u};
    std::atomic<uint64_t> activeJobEpoch_{0u};
    std::atomic<uint64_t> activeOverlayEpoch_{0u};
    std::atomic<uint64_t> activeLocalOverlayEpoch_{0u};
    std::atomic<uint64_t> activeLookPreviewCancelEpoch_{0u};
    std::atomic<uint64_t> activeAutoAdjustCancelEpoch_{0u};

    std::atomic<size_t> cachedRasterBytes_{0u};
    std::atomic<size_t> warmStandbyCount_{0u};
    std::atomic<uint64_t> cancelledCount_{0u};
    std::atomic<uint64_t> coalescedCount_{0u};
    std::atomic<uint64_t> completedCount_{0u};
    std::atomic<uint64_t> fullSnapshotCount_{0u};
    std::atomic<uint64_t> incrementalPatchCount_{0u};
    std::atomic<uint64_t> warmSessionHitCount_{0u};
    std::atomic<uint64_t> progressiveStage1Count_{0u};
    std::atomic<uint64_t> prefetchCompletedCount_{0u};
    std::atomic<uint64_t> prefetchCancelledCount_{0u};
    std::atomic<uint64_t> detailRoiCompletedCount_{0u};

    std::thread workerThread_;
};

}  // namespace rawlab
