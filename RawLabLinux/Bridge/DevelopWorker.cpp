#include "DevelopWorker.h"

#include <QCoreApplication>
#include <QFileInfo>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>

namespace rawlab {
namespace {

std::string discoverLensDatabasePathImpl() {
    namespace fs = std::filesystem;
    if (const char* envPath = std::getenv("RAWLAB_LENSFUN_DB_DIR"); envPath != nullptr && *envPath != '\0') {
        std::error_code ec;
        if (fs::exists(envPath, ec)) {
            return envPath;
        }
    }

    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        std::error_code ec;
        fs::path cursor = fs::path(appDir.toStdString());
        const fs::path bundled = cursor / "lensfun" / "version_1";
        if (fs::exists(bundled, ec)) {
            return bundled.string();
        }
        for (int depth = 0; depth < 6 && !cursor.empty(); ++depth) {
            const fs::path candidate = cursor / "lutools" / "third_party" / "lensfun" / "version_1";
            if (fs::exists(candidate, ec)) {
                return candidate.string();
            }
            const fs::path parent = cursor.parent_path();
            if (parent == cursor) {
                break;
            }
            cursor = parent;
        }
    }
    for (const char* sys : {"/usr/share/lensfun/version_2", "/usr/share/lensfun/version_1",
                            "/usr/local/share/lensfun/version_2", "/usr/local/share/lensfun/version_1"}) {
        std::error_code ec;
        if (fs::exists(sys, ec)) return sys;
    }
    return {};
}

QString formatCoreStatus(const char* prefix, sony2fuji_status status) {
    const char* msg = sony2fuji_status_message(status);
    return QStringLiteral("%1: %2")
        .arg(QString::fromUtf8(prefix), QString::fromUtf8(msg != nullptr ? msg : "unknown error"));
}

sony2fuji_render_options_v1 buildPreviewRenderOptions(
    const DevelopJob& job,
    bool forceInteractiveStage,
    sony2fuji_file_kind loadedKind,
    const sony2fuji_buffer& cachedRaster,
    const std::string& loadedPath
) {
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    if (loadedKind == SONY2FUJI_FILE_KIND_RASTER) {
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixel_format = cachedRaster.pixel_format;
        opts.input_pixels = cachedRaster.data;
        opts.input_width = cachedRaster.width;
        opts.input_height = cachedRaster.height;
        opts.input_is_linear = 0;
    } else {
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = loadedPath.c_str();
    }

    const bool useInteractive = forceInteractiveStage || job.interactive;
    if (job.previewLongEdge > 0u && useInteractive) {
        opts.intent = SONY2FUJI_INTENT_PREVIEW;
        opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
        opts.long_edge = job.previewLongEdge;
        opts.preview_long_edge = job.previewLongEdge;
        opts.interactive_preview = 1;
        opts.viewport_preview = 1;
    } else if (job.previewLongEdge > 0u) {
        opts.intent = SONY2FUJI_INTENT_FINAL;
        opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
        opts.long_edge = job.previewLongEdge;
        opts.preview_long_edge = 0u;
        opts.interactive_preview = 0;
        opts.viewport_preview = 0;
    } else {
        opts.intent = SONY2FUJI_INTENT_FINAL;
        opts.size_mode = SONY2FUJI_SIZE_NATIVE;
        opts.preview_long_edge = 0u;
        opts.interactive_preview = 0;
        opts.viewport_preview = 0;
    }
    return opts;
}

}  // namespace

std::string DevelopWorker::discoverLensDatabasePath() {
    return discoverLensDatabasePathImpl();
}

DevelopWorker::DevelopWorker(
    FrameCallback onFrame,
    ErrorCallback onError,
    ClearCallback onCleared,
    ExportCallback onExportFinished,
    DetailRoiCallback onDetailRoi
)
    : onFrame_(std::move(onFrame)),
      onError_(std::move(onError)),
      onCleared_(std::move(onCleared)),
      onExportFinished_(std::move(onExportFinished)),
      onDetailRoi_(std::move(onDetailRoi)),
      lensDbPath_(DevelopWorker::discoverLensDatabasePath()),
      workerThread_(&DevelopWorker::workerLoop, this) {}

DevelopWorker::~DevelopWorker() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        shuttingDown_.store(true, std::memory_order_release);
        urgentPending_.store(1u, std::memory_order_release);
        pendingJob_.reset();
        pendingNeutralCompareJob_.reset();
        pendingSplitCompareJob_.reset();
        pendingAfterClippingJob_.reset();
        pendingBeforeClippingJob_.reset();
        pendingOverlayJob_.reset();
        pendingLocalOverlayJob_.reset();
        pendingRangeSampleJob_.reset();
        pendingLookPreviewJob_.reset();
        pendingAutoAdjustJob_.reset();
        pendingPrefetch_.reset();
        while (!exportQueue_.empty()) {
            exportQueue_.pop();
        }
    }
    queueCv_.notify_all();
    if (workerThread_.joinable()) {
        workerThread_.join();
    }
}

int32_t DevelopWorker::cancelCallback(void* context) noexcept {
    const auto* self = static_cast<const DevelopWorker*>(context);
    if (self == nullptr) {
        return 0;
    }
    if (self->shuttingDown_.load(std::memory_order_relaxed)) {
        return 1;
    }
    if (self->exportingActive_.load(std::memory_order_acquire)) {
        return 0;
    }
    if (self->autoAdjustActive_.load(std::memory_order_acquire)) {
        return (self->activePhotoEpoch_.load(std::memory_order_relaxed) <
                    self->latestPhotoEpoch_.load(std::memory_order_acquire) ||
                self->activeAutoAdjustCancelEpoch_.load(std::memory_order_relaxed) <
                    self->latestAutoAdjustCancelEpoch_.load(std::memory_order_acquire))
            ? 1 : 0;
    }
    if (self->compareActive_.load(std::memory_order_acquire)) {
        return self->activePhotoEpoch_.load(std::memory_order_relaxed) <
                   self->latestPhotoEpoch_.load(std::memory_order_acquire)
            ? 1 : 0;
    }
    if (self->prefetchActive_.load(std::memory_order_acquire)) {
        return self->urgentPending_.load(std::memory_order_acquire) != 0u ? 1 : 0;
    }
    if (self->lookPreviewActive_.load(std::memory_order_acquire)) {
        return (self->urgentPending_.load(std::memory_order_acquire) != 0u ||
                self->activePhotoEpoch_.load(std::memory_order_relaxed) <
                    self->latestPhotoEpoch_.load(std::memory_order_acquire) ||
                self->activeLookPreviewCancelEpoch_.load(std::memory_order_relaxed) <
                    self->latestLookPreviewCancelEpoch_.load(std::memory_order_acquire))
            ? 1 : 0;
    }
    if (self->localOverlayActive_.load(std::memory_order_acquire)) {
        return (self->activePhotoEpoch_.load(std::memory_order_relaxed) <
                    self->latestPhotoEpoch_.load(std::memory_order_acquire) ||
                self->activeLocalOverlayEpoch_.load(std::memory_order_relaxed) <
                    self->latestLocalOverlayEpoch_.load(std::memory_order_acquire))
            ? 1 : 0;
    }
    if (self->activePhotoEpoch_.load(std::memory_order_relaxed) <
        self->latestPhotoEpoch_.load(std::memory_order_acquire)) {
        return 1;
    }
    if (self->activeJobEpoch_.load(std::memory_order_relaxed) <
        self->latestParamEpoch_.load(std::memory_order_acquire)) {
        return 1;
    }
    if (self->overlayActive_.load(std::memory_order_acquire) &&
        self->activeOverlayEpoch_.load(std::memory_order_relaxed) <
            self->latestOverlayEpoch_.load(std::memory_order_acquire)) {
        return 1;
    }
    return 0;
}

void DevelopWorker::enqueueRender(DevelopJob job) {
    job.type = DevelopJob::Type::Render;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) {
            return;
        }
        if (pendingJob_.has_value() && pendingJob_->type == DevelopJob::Type::Render) {
            coalescedCount_.fetch_add(1u, std::memory_order_relaxed);
        }
        if (job.photoEpoch > latestPhotoEpoch_.load(std::memory_order_relaxed)) {
            latestPhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
        }
        if (job.paramEpoch > latestParamEpoch_.load(std::memory_order_relaxed)) {
            latestParamEpoch_.store(job.paramEpoch, std::memory_order_release);
        }
        pendingOverlayJob_.reset();
        urgentPending_.store(1u, std::memory_order_release);
        pendingJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::enqueueClear(uint64_t photoEpoch) {
    DevelopJob job{};
    job.type = DevelopJob::Type::Clear;
    job.photoEpoch = photoEpoch;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) {
            return;
        }
        if (photoEpoch > latestPhotoEpoch_.load(std::memory_order_relaxed)) {
            latestPhotoEpoch_.store(photoEpoch, std::memory_order_release);
        }
        pendingNeutralCompareJob_.reset();
        pendingSplitCompareJob_.reset();
        pendingAfterClippingJob_.reset();
        pendingBeforeClippingJob_.reset();
        pendingOverlayJob_.reset();
        pendingLocalOverlayJob_.reset();
        pendingRangeSampleJob_.reset();
        pendingLookPreviewJob_.reset();
        pendingAutoAdjustJob_.reset();
        pendingPrefetch_.reset();
        urgentPending_.store(1u, std::memory_order_release);
        pendingJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::enqueueDetailRoi(DevelopJob job) {
    job.type = DevelopJob::Type::DetailRoi;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) return;
        if (job.overlayEpoch > latestOverlayEpoch_.load(std::memory_order_relaxed)) {
            latestOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
        }
        urgentPending_.store(1u, std::memory_order_release);
        pendingOverlayJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::enqueueMaskPreview(DevelopJob job) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) return;
        if (job.overlayEpoch > latestOverlayEpoch_.load(std::memory_order_relaxed)) {
            latestOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
        }
        urgentPending_.store(1u, std::memory_order_release);
        pendingOverlayJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::cancelOverlays(uint64_t newOverlayEpoch) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (newOverlayEpoch > latestOverlayEpoch_.load(std::memory_order_relaxed)) {
        latestOverlayEpoch_.store(newOverlayEpoch, std::memory_order_release);
    }
    pendingOverlayJob_.reset();
}

void DevelopWorker::enqueuePrefetch(PrefetchJob job) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) return;
        pendingPrefetch_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::cancelPrefetch() {
    std::lock_guard<std::mutex> lock(queueMutex_);
    pendingPrefetch_.reset();
    urgentPending_.store(1u, std::memory_order_release);
}

void DevelopWorker::enqueueExport(ExportJob job) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) return;
        urgentPending_.store(1u, std::memory_order_release);
        exportQueue_.push(std::move(job));
    }
    queueCv_.notify_one();
}

bool DevelopWorker::waitForIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lock(queueMutex_);
    return idleCv_.wait_for(
        lock,
        std::chrono::milliseconds(timeoutMs),
        [this] {
            return !busy_ && !pendingJob_.has_value() &&
                   !pendingNeutralCompareJob_.has_value() && !pendingSplitCompareJob_.has_value() &&
                   !pendingAfterClippingJob_.has_value() && !pendingBeforeClippingJob_.has_value() &&
                   !pendingOverlayJob_.has_value() && !pendingLocalOverlayJob_.has_value() &&
                   !pendingRangeSampleJob_.has_value() && !pendingLookPreviewJob_.has_value() &&
                   !pendingAutoAdjustJob_.has_value() &&
                   !pendingPrefetch_.has_value() && exportQueue_.empty();
        }
    );
}

bool DevelopWorker::createConfiguredSession(sony2fuji_session*& outSession, sony2fuji_gpu_mode& outGpuMode) {
    outSession = nullptr;
    if (sony2fuji_session_create(&outSession) != SONY2FUJI_STATUS_OK || outSession == nullptr) {
        outSession = nullptr;
        return false;
    }
    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = SONY2FUJI_GPU_AUTO;
    (void)sony2fuji_session_set_gpu_config(outSession, &gpu);
    outGpuMode = SONY2FUJI_GPU_AUTO;

    if (!lensDbPath_.empty()) {
        (void)sony2fuji_session_set_lens_database(outSession, lensDbPath_.c_str());
    }
    (void)sony2fuji_session_set_cancellation_callback(outSession, &DevelopWorker::cancelCallback, this);
    return true;
}

void DevelopWorker::destroySession() {
    if (session_ != nullptr) {
        (void)sony2fuji_session_set_cancellation_callback(session_, nullptr, nullptr);
        (void)sony2fuji_session_destroy(session_);
        session_ = nullptr;
    }
}

bool DevelopWorker::isSuperseded(uint64_t photoEpoch, uint64_t paramEpoch) const noexcept {
    return shuttingDown_.load(std::memory_order_acquire) ||
           photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire) ||
           paramEpoch < latestParamEpoch_.load(std::memory_order_acquire);
}

bool DevelopWorker::isOverlaySuperseded(uint64_t photoEpoch, uint64_t paramEpoch, uint64_t overlayEpoch) const noexcept {
    return isSuperseded(photoEpoch, paramEpoch) ||
           overlayEpoch < latestOverlayEpoch_.load(std::memory_order_acquire);
}

bool DevelopWorker::applyGpuMode(sony2fuji_gpu_mode gpuMode, QString& errorOut) {
    if (gpuMode == configuredGpuMode_) {
        return true;
    }
    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = gpuMode;
    const sony2fuji_status gpuStatus = sony2fuji_session_set_gpu_config(session_, &gpu);
    if (gpuStatus != SONY2FUJI_STATUS_OK) {
        errorOut = formatCoreStatus("GPU configuration failed", gpuStatus);
        return false;
    }
    configuredGpuMode_ = gpuMode;
    return true;
}

sony2fuji_status DevelopWorker::commitJobParams(
    sony2fuji_session* targetSession,
    SessionCommitTracker& tracker,
    sony2fuji_file_kind kind,
    bool isX3f,
    sony2fuji_x3f_mode defaultX3fMode,
    const SdrDevelopParams& params,
    const std::string& editStateJson,
    const AiSessionConfig& ai,
    bool recordTrackerMetrics
) {
    const bool wantsAi = params.aiDenoiseEnabled && kind != SONY2FUJI_FILE_KIND_RASTER;
    // 照片要求 AI 而调用方没有可用的模型时直接失败，不能悄悄渲染出没有 AI 的画面。
    if (wantsAi && !ai.enabled) return SONY2FUJI_STATUS_AI_NOT_READY;
    AiSessionConfig sessionAi = ai;
    sessionAi.enabled = wantsAi;
    if (const sony2fuji_status aiStatus = configureAiSession(targetSession, sessionAi); aiStatus != SONY2FUJI_STATUS_OK) {
        return aiStatus;
    }
    if (!editStateJson.empty()) {
        tracker.invalidate();
        return sony2fuji_apply_params_json(targetSession, editStateJson.c_str());
    }
    SdrDevelopParams commitParams = params;
    commitParams.rasterInput = (kind == SONY2FUJI_FILE_KIND_RASTER);
    commitParams.x3fInput = isX3f;
    if (commitParams.rasterInput) {
        commitParams.x3fMode = static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY);
    } else if (!isX3f) {
        commitParams.x3fMode = static_cast<uint32_t>(defaultX3fMode);
    }
    const sony2fuji_status st = tracker.commit(targetSession, commitParams);
    if (recordTrackerMetrics) {
        fullSnapshotCount_.store(tracker.fullSnapshotCount(), std::memory_order_release);
        incrementalPatchCount_.store(tracker.incrementalPatchCount(), std::memory_order_release);
    }
    return st;
}

void DevelopWorker::populateSessionMetadataOnFrame(
    RenderedFrame& frame,
    const SdrDevelopParams& jobParams,
    bool isStage1Pass
) {
    frame.backend = static_cast<int>(sony2fuji_session_get_last_backend(session_));
    frame.isRaster = (loadedKind_ == SONY2FUJI_FILE_KIND_RASTER);
    frame.isX3f = loadedIsX3f_;
    frame.isHdrPhoto = loadedIsHdr_;

    if (!frame.isRaster) {
        if (!loadedHasAsShotWb_) {
            float effTemp = 6500.0f;
            float effTint = 0.0f;
            if (sony2fuji_session_get_effective_raw_white_balance(session_, &effTemp, &effTint) == SONY2FUJI_STATUS_OK &&
                std::isfinite(effTemp) && std::isfinite(effTint)) {
                loadedHasAsShotWb_ = true;
                loadedAsShotTemp_ = effTemp;
                loadedAsShotTint_ = effTint;
            }
        }
        if (!loadedHasRawCapabilities_) {
            sony2fuji_raw_source_info_v1 rawInfo{};
            rawInfo.version = SONY2FUJI_RAW_SOURCE_INFO_VERSION;
            rawInfo.struct_size = sizeof(rawInfo);
            if (sony2fuji_session_get_raw_source_info(session_, &rawInfo) == SONY2FUJI_STATUS_OK) {
                loadedRawCapabilities_ = rawInfo.capabilities;
                loadedHasRawCapabilities_ = true;
            }
        }
        if (!isStage1Pass) {
            ensureRawLensInspected();
            sony2fuji_lens_report_v2 liveLens{};
            if (sony2fuji_session_get_lens_report_v2(session_, &liveLens) == SONY2FUJI_STATUS_OK) {
                frame.lensReport = LensReportInfo::fromNative(liveLens, loadedInitialLensReport_.candidates);
                if (loadedInitialLensReport_.valid) {
                    if (frame.lensReport.cameraMake.isEmpty()) frame.lensReport.cameraMake = loadedInitialLensReport_.cameraMake;
                    if (frame.lensReport.cameraModel.isEmpty()) frame.lensReport.cameraModel = loadedInitialLensReport_.cameraModel;
                    if (frame.lensReport.lensModel.isEmpty()) frame.lensReport.lensModel = loadedInitialLensReport_.lensModel;
                    if (frame.lensReport.focalLength <= 0.0f) frame.lensReport.focalLength = loadedInitialLensReport_.focalLength;
                }
            } else if (loadedInitialLensReport_.valid) {
                frame.lensReport = loadedInitialLensReport_;
            }
        }
        // PR #1057: suppress half-res Capture Sharpening report on Stage-1 and interactive drags.
        if (!isStage1Pass && !frame.interactive && !loadedIsX3f_) {
            sony2fuji_capture_sharpening_report_v1 csRep{};
            csRep.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
            csRep.struct_size = sizeof(csRep);
            if (sony2fuji_session_get_capture_sharpening_report(session_, &csRep) == SONY2FUJI_STATUS_OK) {
                frame.captureSharpeningReport = CaptureSharpeningReportInfo::fromNative(csRep);
            }
        }
    }

    uint32_t geomW = 0u;
    uint32_t geomH = 0u;
    if (sony2fuji_session_get_geometry_size(session_, &geomW, &geomH) == SONY2FUJI_STATUS_OK &&
        geomW > 0u && geomH > 0u) {
        frame.nativeWidth = geomW;
        frame.nativeHeight = geomH;
        if (loadedNativeWidth_ == 0u || loadedNativeHeight_ == 0u) {
            const sony2fuji_geometry_config gc = jobParams.geometry.toFfiGeometryConfig();
            const sony2fuji_perspective_config pc = jobParams.geometry.toFfiPerspectiveConfig();
            uint32_t srcW = 0u;
            uint32_t srcH = 0u;
            if (sony2fuji_geometry_infer_source_size(geomW, geomH, &gc, &pc, &srcW, &srcH) == SONY2FUJI_STATUS_OK &&
                srcW > 0u && srcH > 0u) {
                loadedNativeWidth_ = srcW;
                loadedNativeHeight_ = srcH;
            } else if (jobParams.geometry.isDefault()) {
                loadedNativeWidth_ = geomW;
                loadedNativeHeight_ = geomH;
            }
        }
    } else if (loadedNativeWidth_ > 0u && loadedNativeHeight_ > 0u &&
               jobParams.geometry.computeOutputSize(loadedNativeWidth_, loadedNativeHeight_, geomW, geomH)) {
        frame.nativeWidth = geomW;
        frame.nativeHeight = geomH;
    } else {
        frame.nativeWidth = loadedNativeWidth_ > 0u ? loadedNativeWidth_ : static_cast<uint32_t>(frame.frameWidth());
        frame.nativeHeight = loadedNativeHeight_ > 0u ? loadedNativeHeight_ : static_cast<uint32_t>(frame.frameHeight());
    }

    frame.hasAsShotWb = loadedHasAsShotWb_;
    frame.asShotTempKelvin = loadedAsShotTemp_;
    frame.asShotTint = loadedAsShotTint_;
    frame.rawCapabilities = loadedRawCapabilities_;
    frame.hasRawCapabilities = loadedHasRawCapabilities_;
    frame.orientedSourceWidth = loadedNativeWidth_ > 0u ? loadedNativeWidth_ : frame.nativeWidth;
    frame.orientedSourceHeight = loadedNativeHeight_ > 0u ? loadedNativeHeight_ : frame.nativeHeight;
}

void DevelopWorker::reportRenderFailure(const DevelopJob& job, const char* prefix, sony2fuji_status status) {
    if (isSuperseded(job.photoEpoch, job.paramEpoch)) return;
    if (job.params.aiDenoiseActive() && onAiFailure_) {
        const bool notReady = status == SONY2FUJI_STATUS_AI_NOT_READY;
        const char* aiError = sony2fuji_session_get_ai_error(session_);
        if (notReady || status == SONY2FUJI_STATUS_UNSUPPORTED || (aiError != nullptr && *aiError != '\0')) {
            onAiFailure_(job.photoEpoch, job.paramEpoch, notReady, aiSessionError(session_, status));
            return;
        }
    }
    if (!onError_) return;
    QString message = formatCoreStatus(prefix, status);
    const char* gpuError = sony2fuji_session_get_gpu_error(session_);
    if (gpuError != nullptr && *gpuError != '\0') {
        message.append(QStringLiteral(" (%1)").arg(QString::fromUtf8(gpuError)));
    }
    onError_(job.photoEpoch, job.paramEpoch, message);
}

void DevelopWorker::processRenderJob(const DevelopJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(job.paramEpoch, std::memory_order_release);

    if (isSuperseded(job.photoEpoch, job.paramEpoch)) {
        cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
        return;
    }

    bool adoptedWarm = false;
    QString loadError;
    if (!ensurePhotoLoaded(job.photoPath, job.photoEpoch, job.gpuMode, adoptedWarm, loadError)) {
        if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
            onError_(job.photoEpoch, job.paramEpoch, loadError);
        }
        return;
    }

    QString gpuError;
    if (!applyGpuMode(job.gpuMode, gpuError)) {
        if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
            onError_(job.photoEpoch, job.paramEpoch, gpuError);
        }
        return;
    }

    const sony2fuji_status commitStatus = commitJobParams(
        session_, commitTracker_, loadedKind_, loadedIsX3f_, loadedX3fMode_, job.params, job.editStateJson, job.ai, true
    );
    if (commitStatus != SONY2FUJI_STATUS_OK) {
        reportRenderFailure(job, "Parameter commit failed", commitStatus);
        return;
    }

    const bool runStage1 = job.allowProgressiveStage1 && !adoptedWarm &&
                           loadedKind_ == SONY2FUJI_FILE_KIND_RAW && !loadedIsX3f_ &&
                           job.previewLongEdge > 0u && !job.interactive;

    const int passCount = runStage1 ? 2 : 1;
    for (int pass = 0; pass < passCount; ++pass) {
        const bool isStage1Pass = runStage1 && (pass == 0);
        if (isSuperseded(job.photoEpoch, job.paramEpoch)) {
            cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
            return;
        }

        const sony2fuji_render_options_v1 opts = buildPreviewRenderOptions(
            job, isStage1Pass, loadedKind_, cachedRaster_, loadedPath_
        );
        const bool wantClip = job.computeClippingMask && !isStage1Pass;
        std::shared_ptr<RenderedFrame> dmabufFrame;
        const DmabufPassOutcome zcOutcome = tryRenderDmabufSurfacePass(
            job, opts, isStage1Pass, wantClip, dmabufFrame
        );
        if (zcOutcome == DmabufPassOutcome::Cancelled) {
            cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
            return;
        }
        if (zcOutcome == DmabufPassOutcome::Rendered && dmabufFrame) {
            if (isSuperseded(job.photoEpoch, job.paramEpoch)) { cancelledCount_.fetch_add(1u, std::memory_order_relaxed); return; }
            dmabufFrame->photoEpoch = job.photoEpoch;
            dmabufFrame->paramEpoch = job.paramEpoch;
            dmabufFrame->interactive = isStage1Pass || job.interactive;
            dmabufFrame->isProgressiveStage1 = isStage1Pass;
            dmabufFrame->isNeutralCompare = job.isNeutralCompare;
            dmabufFrame->isUncroppedFramingPreview = job.isUncroppedFramingPreview;
            dmabufFrame->isIsolatedMaskPreview = job.isIsolatedMaskPreview;
            populateSessionMetadataOnFrame(*dmabufFrame, job.params, isStage1Pass);
            if (isStage1Pass) progressiveStage1Count_.fetch_add(1u, std::memory_order_release);
            else completedCount_.fetch_add(1u, std::memory_order_release);
            if (onFrame_) onFrame_(std::move(dmabufFrame));
            continue;
        }

        sony2fuji_buffer outBuf{};
        const sony2fuji_status renderStatus = sony2fuji_session_render_committed(session_, &opts, &outBuf, nullptr);
        if (renderStatus == SONY2FUJI_STATUS_CANCELLED) {
            sony2fuji_release_buffer(&outBuf);
            cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
            return;
        }
        if (renderStatus != SONY2FUJI_STATUS_OK || outBuf.data == nullptr) {
            sony2fuji_release_buffer(&outBuf);
            reportRenderFailure(job, "Render failed", renderStatus);
            return;
        }

        if (isSuperseded(job.photoEpoch, job.paramEpoch)) {
            sony2fuji_release_buffer(&outBuf);
            cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
            return;
        }

        auto frame = buildHostRenderedFrame(
            job, outBuf, isStage1Pass, opts.intent == SONY2FUJI_INTENT_PREVIEW, wantClip
        );
        if (!frame) {
            if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
                onError_(job.photoEpoch, job.paramEpoch, QStringLiteral("Failed to copy rendered frame buffer"));
            }
            return;
        }

        frame->photoEpoch = job.photoEpoch;
        frame->paramEpoch = job.paramEpoch;
        frame->interactive = isStage1Pass || job.interactive;
        frame->isProgressiveStage1 = isStage1Pass;
        frame->isNeutralCompare = job.isNeutralCompare;
        frame->isUncroppedFramingPreview = job.isUncroppedFramingPreview;
        frame->isIsolatedMaskPreview = job.isIsolatedMaskPreview;
        populateSessionMetadataOnFrame(*frame, job.params, isStage1Pass);

        if (isStage1Pass) {
            progressiveStage1Count_.fetch_add(1u, std::memory_order_release);
        } else {
            completedCount_.fetch_add(1u, std::memory_order_release);
        }
        if (onFrame_) {
            onFrame_(std::move(frame));
        }
    }
}

void DevelopWorker::workerLoop() {
    (void)createConfiguredSession(session_, configuredGpuMode_);

    while (true) {
        std::optional<ExportJob> exportJob;
        std::optional<DevelopJob> renderJob;
        std::optional<AutoAdjustJob> autoAdjustJob;
        std::optional<DevelopJob> compareJob;
        std::optional<DevelopJob> clippingJob;
        std::optional<DevelopJob> overlayJob;
        std::optional<DevelopJob> localOverlayJob;
        std::optional<DevelopJob> rangeSampleJob;
        std::optional<LookPreviewJob> lookPreviewJob;
        std::optional<PrefetchJob> prefetchJob;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this] {
                return shuttingDown_.load(std::memory_order_acquire) ||
                       !exportQueue_.empty() ||
                       pendingJob_.has_value() ||
                       pendingNeutralCompareJob_.has_value() ||
                       pendingSplitCompareJob_.has_value() ||
                       pendingAfterClippingJob_.has_value() ||
                       pendingBeforeClippingJob_.has_value() ||
                       pendingOverlayJob_.has_value() ||
                       pendingLocalOverlayJob_.has_value() ||
                       pendingRangeSampleJob_.has_value() ||
                       pendingAutoAdjustJob_.has_value() ||
                       pendingLookPreviewJob_.has_value() ||
                       pendingPrefetch_.has_value();
            });
            if (shuttingDown_.load(std::memory_order_acquire)) {
                break;
            }
            if (!exportQueue_.empty()) {
                exportJob = std::move(exportQueue_.front());
                exportQueue_.pop();
            } else if (pendingJob_.has_value()) {
                renderJob = std::move(*pendingJob_);
                pendingJob_.reset();
            } else if (pendingAutoAdjustJob_.has_value()) {
                autoAdjustJob = std::move(*pendingAutoAdjustJob_);
                pendingAutoAdjustJob_.reset();
            } else if (pendingNeutralCompareJob_.has_value()) {
                compareJob = std::move(*pendingNeutralCompareJob_);
                pendingNeutralCompareJob_.reset();
            } else if (pendingSplitCompareJob_.has_value()) {
                compareJob = std::move(*pendingSplitCompareJob_);
                pendingSplitCompareJob_.reset();
            } else if (pendingAfterClippingJob_.has_value()) {
                clippingJob = std::move(*pendingAfterClippingJob_);
                pendingAfterClippingJob_.reset();
            } else if (pendingBeforeClippingJob_.has_value()) {
                clippingJob = std::move(*pendingBeforeClippingJob_);
                pendingBeforeClippingJob_.reset();
            } else if (pendingOverlayJob_.has_value()) {
                overlayJob = std::move(*pendingOverlayJob_);
                pendingOverlayJob_.reset();
            } else if (pendingLocalOverlayJob_.has_value()) {
                localOverlayJob = std::move(*pendingLocalOverlayJob_);
                pendingLocalOverlayJob_.reset();
            } else if (pendingRangeSampleJob_.has_value()) {
                rangeSampleJob = std::move(*pendingRangeSampleJob_);
                pendingRangeSampleJob_.reset();
            } else if (pendingLookPreviewJob_.has_value()) {
                lookPreviewJob = std::move(*pendingLookPreviewJob_);
                pendingLookPreviewJob_.reset();
                urgentPending_.store(0u, std::memory_order_release);
                lookPreviewActive_.store(true, std::memory_order_release);
            } else if (pendingPrefetch_.has_value()) {
                prefetchJob = std::move(*pendingPrefetch_);
                pendingPrefetch_.reset();
                urgentPending_.store(0u, std::memory_order_release);
                prefetchActive_.store(true, std::memory_order_release);
            }
            busy_ = true;
        }

        if (exportJob.has_value()) {
            processExportJob(*exportJob);
        } else if (renderJob.has_value()) {
            if (renderJob->type == DevelopJob::Type::Clear) {
                resetPhotoState(true);
                if (onCleared_) {
                    onCleared_(renderJob->photoEpoch);
                }
            } else {
                processRenderJob(*renderJob);
            }
        } else if (autoAdjustJob.has_value()) {
            processAutoAdjustJob(*autoAdjustJob);
        } else if (compareJob.has_value()) {
            processCompareRenderJob(*compareJob);
        } else if (clippingJob.has_value()) {
            processClippingAnalyzeJob(*clippingJob);
        } else if (overlayJob.has_value()) {
            if (overlayJob->type == DevelopJob::Type::DetailRoi) {
                processDetailRoiJob(*overlayJob);
            } else if (overlayJob->type == DevelopJob::Type::CaptureSharpeningMask) {
                processCaptureSharpeningMaskJob(*overlayJob);
            } else if (overlayJob->type == DevelopJob::Type::SharpenMask) {
                processSharpenMaskJob(*overlayJob);
            }
        } else if (localOverlayJob.has_value()) {
            processLocalMaskOverlayJob(*localOverlayJob);
        } else if (rangeSampleJob.has_value()) {
            processRangeEyedropperSampleJob(*rangeSampleJob);
        } else if (lookPreviewJob.has_value()) {
            processLookPreviewJob(*lookPreviewJob);
            lookPreviewActive_.store(false, std::memory_order_release);
        } else if (prefetchJob.has_value()) {
            processPrefetchJob(*prefetchJob);
            prefetchActive_.store(false, std::memory_order_release);
        }

        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            busy_ = false;
        }
        idleCv_.notify_all();
    }

    resetPhotoState(true);
    destroySession();
}

}  // namespace rawlab
