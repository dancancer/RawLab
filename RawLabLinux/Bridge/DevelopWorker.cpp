#include "DevelopWorker.h"

#include <QCoreApplication>
#include <QFileInfo>

#include <chrono>
#include <cstdlib>
#include <filesystem>

namespace rawlab {
namespace {

std::string discoverLensDatabasePath() {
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
    return {};
}

QString formatCoreStatus(const char* prefix, sony2fuji_status status) {
    const char* msg = sony2fuji_status_message(status);
    return QStringLiteral("%1: %2")
        .arg(QString::fromUtf8(prefix), QString::fromUtf8(msg != nullptr ? msg : "unknown error"));
}

}  // namespace

DevelopWorker::DevelopWorker(
    FrameCallback onFrame,
    ErrorCallback onError,
    ClearCallback onCleared,
    ExportCallback onExportFinished
)
    : onFrame_(std::move(onFrame)),
      onError_(std::move(onError)),
      onCleared_(std::move(onCleared)),
      onExportFinished_(std::move(onExportFinished)),
      lensDbPath_(discoverLensDatabasePath()),
      workerThread_(&DevelopWorker::workerLoop, this) {}

DevelopWorker::~DevelopWorker() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        shuttingDown_.store(true, std::memory_order_release);
        pendingJob_.reset();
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
    if (self->activePhotoEpoch_.load(std::memory_order_relaxed) <
        self->latestPhotoEpoch_.load(std::memory_order_acquire)) {
        return 1;
    }
    if (self->activeJobEpoch_.load(std::memory_order_relaxed) <
        self->latestParamEpoch_.load(std::memory_order_acquire)) {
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
        pendingJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::enqueueExport(ExportJob job) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) {
            return;
        }
        exportQueue_.push(std::move(job));
    }
    queueCv_.notify_one();
}

bool DevelopWorker::waitForIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lock(queueMutex_);
    return idleCv_.wait_for(
        lock,
        std::chrono::milliseconds(timeoutMs),
        [this] { return !busy_ && !pendingJob_.has_value() && exportQueue_.empty(); }
    );
}

bool DevelopWorker::createConfiguredSession() {
    if (sony2fuji_session_create(&session_) != SONY2FUJI_STATUS_OK || session_ == nullptr) {
        session_ = nullptr;
        return false;
    }
    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = SONY2FUJI_GPU_AUTO;
    (void)sony2fuji_session_set_gpu_config(session_, &gpu);
    configuredGpuMode_ = SONY2FUJI_GPU_AUTO;

    if (!lensDbPath_.empty()) {
        (void)sony2fuji_session_set_lens_database(session_, lensDbPath_.c_str());
    }
    (void)sony2fuji_session_set_cancellation_callback(session_, &DevelopWorker::cancelCallback, this);
    return true;
}

void DevelopWorker::destroySession() {
    if (session_ != nullptr) {
        (void)sony2fuji_session_set_cancellation_callback(session_, nullptr, nullptr);
        (void)sony2fuji_session_destroy(session_);
        session_ = nullptr;
    }
}

void DevelopWorker::resetPhotoState() {
    if (cachedRaster_.data != nullptr) {
        sony2fuji_release_buffer(&cachedRaster_);
    }
    cachedRaster_ = {};
    cachedRasterBytes_.store(0u, std::memory_order_release);
    loadedPath_.clear();
    loadedPhotoEpoch_ = 0u;
    loadedKind_ = SONY2FUJI_FILE_KIND_UNKNOWN;
    loadedIsX3f_ = false;
    loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;
    loadedHasAsShotWb_ = false;
    loadedAsShotTemp_ = 6500.0f;
    loadedAsShotTint_ = 0.0f;
    loadedNativeWidth_ = 0u;
    loadedNativeHeight_ = 0u;
    commitTracker_.invalidate();

    destroySession();
    (void)createConfiguredSession();
}

bool DevelopWorker::isSuperseded(uint64_t photoEpoch, uint64_t paramEpoch) const noexcept {
    if (shuttingDown_.load(std::memory_order_acquire)) {
        return true;
    }
    if (photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire)) {
        return true;
    }
    if (paramEpoch < latestParamEpoch_.load(std::memory_order_acquire)) {
        return true;
    }
    return false;
}

bool DevelopWorker::ensurePhotoLoaded(const std::string& photoPath, uint64_t photoEpoch, QString& errorOut) {
    if (loadedKind_ != SONY2FUJI_FILE_KIND_UNKNOWN &&
        loadedPath_ == photoPath &&
        (photoEpoch == 0u || loadedPhotoEpoch_ == photoEpoch) &&
        session_ != nullptr) {
        return true;
    }

    resetPhotoState();
    if (session_ == nullptr) {
        errorOut = QStringLiteral("Failed to create develop session");
        return false;
    }

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    const sony2fuji_status detectStatus =
        sony2fuji_detect_file_kind(photoPath.c_str(), nullptr, nullptr, &kind, &container);
    if (detectStatus != SONY2FUJI_STATUS_OK || kind == SONY2FUJI_FILE_KIND_UNKNOWN) {
        errorOut = formatCoreStatus("Unsupported or unreadable photo", detectStatus);
        return false;
    }

    if (kind == SONY2FUJI_FILE_KIND_RASTER) {
        const sony2fuji_status loadStatus = sony2fuji_load_display_image(photoPath.c_str(), &cachedRaster_);
        if (loadStatus != SONY2FUJI_STATUS_OK || cachedRaster_.data == nullptr) {
            sony2fuji_release_buffer(&cachedRaster_);
            cachedRaster_ = {};
            errorOut = formatCoreStatus("Failed to decode raster image", loadStatus);
            return false;
        }
        cachedRasterBytes_.store(cachedRaster_.size_bytes, std::memory_order_release);
        loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;
        loadedIsX3f_ = false;
        loadedNativeWidth_ = cachedRaster_.width;
        loadedNativeHeight_ = cachedRaster_.height;
    } else {
        sony2fuji_x3f_mode x3fMode = SONY2FUJI_X3F_LEGACY;
        if (sony2fuji_x3f_default_mode(photoPath.c_str(), &x3fMode) != SONY2FUJI_STATUS_OK) {
            x3fMode = SONY2FUJI_X3F_LEGACY;
        }
        loadedX3fMode_ = x3fMode;
        const QString qPath = QString::fromStdString(photoPath);
        loadedIsX3f_ = (container == SONY2FUJI_FILE_CONTAINER_X3F) ||
                       qPath.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);

        sony2fuji_recipe_wb_request wbReq{};
        wbReq.version = SONY2FUJI_RECIPE_WB_REQUEST_VERSION;
        wbReq.struct_size = sizeof(wbReq);
        wbReq.input_path = photoPath.c_str();
        wbReq.processing_version = SONY2FUJI_PROCESSING_FRONTEND_V4;
        wbReq.x3f_mode = loadedX3fMode_;
        wbReq.exposure_mode = SONY2FUJI_EXPOSURE_PREVIEW;
        wbReq.recipe_active = 0;
        wbReq.recipe_strength = 1.0f;
        wbReq.custom_wb = 0;
        wbReq.temperature = 6500.0f;
        wbReq.tint = 0.0f;
        sony2fuji_recipe_wb_result wbRes{};
        wbRes.version = SONY2FUJI_RECIPE_WB_RESULT_VERSION;
        wbRes.struct_size = sizeof(wbRes);
        if (sony2fuji_session_resolve_recipe_wb(session_, &wbReq, &wbRes) == SONY2FUJI_STATUS_OK &&
            wbRes.camera_calibrated != 0) {
            loadedHasAsShotWb_ = true;
            loadedAsShotTemp_ = wbRes.camera_temperature;
            loadedAsShotTint_ = wbRes.camera_tint;
        }

        sony2fuji_focus_point_info fp{};
        fp.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
        fp.struct_size = sizeof(fp);
        if (sony2fuji_inspect_raw_focus_point(photoPath.c_str(), &fp) == SONY2FUJI_STATUS_OK &&
            fp.oriented_source_width > 0u && fp.oriented_source_height > 0u) {
            loadedNativeWidth_ = fp.oriented_source_width;
            loadedNativeHeight_ = fp.oriented_source_height;
        }
    }

    loadedKind_ = kind;
    loadedPath_ = photoPath;
    loadedPhotoEpoch_ = photoEpoch;
    return true;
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

namespace {

sony2fuji_render_options_v1 buildPreviewRenderOptions(
    const DevelopJob& job,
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

    if (job.previewLongEdge > 0u && job.interactive) {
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

void DevelopWorker::processRenderJob(const DevelopJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(job.paramEpoch, std::memory_order_release);

    if (isSuperseded(job.photoEpoch, job.paramEpoch)) {
        cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
        return;
    }

    QString loadError;
    if (!ensurePhotoLoaded(job.photoPath, job.photoEpoch, loadError)) {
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

    sony2fuji_status commitStatus = SONY2FUJI_STATUS_OK;
    if (!job.editStateJson.empty()) {
        commitTracker_.invalidate();
        commitStatus = sony2fuji_apply_params_json(session_, job.editStateJson.c_str());
    } else {
        SdrDevelopParams commitParams = job.params;
        commitParams.rasterInput = (loadedKind_ == SONY2FUJI_FILE_KIND_RASTER);
        if (commitParams.rasterInput) {
            commitParams.x3fMode = static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY);
        } else if (!loadedIsX3f_) {
            commitParams.x3fMode = static_cast<uint32_t>(loadedX3fMode_);
        }
        commitStatus = commitTracker_.commit(session_, commitParams);
        fullSnapshotCount_.store(commitTracker_.fullSnapshotCount(), std::memory_order_release);
        incrementalPatchCount_.store(commitTracker_.incrementalPatchCount(), std::memory_order_release);
    }

    if (commitStatus != SONY2FUJI_STATUS_OK) {
        if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
            onError_(job.photoEpoch, job.paramEpoch, formatCoreStatus("Parameter commit failed", commitStatus));
        }
        return;
    }

    const sony2fuji_render_options_v1 opts = buildPreviewRenderOptions(job, loadedKind_, cachedRaster_, loadedPath_);

    sony2fuji_buffer outBuf{};
    const sony2fuji_status renderStatus = sony2fuji_session_render_committed(session_, &opts, &outBuf, nullptr);
    if (renderStatus == SONY2FUJI_STATUS_CANCELLED) {
        sony2fuji_release_buffer(&outBuf);
        cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
        return;
    }
    if (renderStatus != SONY2FUJI_STATUS_OK || outBuf.data == nullptr) {
        sony2fuji_release_buffer(&outBuf);
        if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
            QString errMsg = formatCoreStatus("Render failed", renderStatus);
            const char* gpuErr = sony2fuji_session_get_gpu_error(session_);
            if (gpuErr != nullptr && *gpuErr != '\0') {
                errMsg.append(QStringLiteral(" (%1)").arg(QString::fromUtf8(gpuErr)));
            }
            onError_(job.photoEpoch, job.paramEpoch, errMsg);
        }
        return;
    }

    if (isSuperseded(job.photoEpoch, job.paramEpoch)) {
        sony2fuji_release_buffer(&outBuf);
        cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
        return;
    }

    auto frame = std::make_shared<RenderedFrame>();
    if (sony2fuji_analyze_image(
            &outBuf,
            SONY2FUJI_GPU_AUTO,
            frame->rgbBins.data(),
            &frame->shadowClipPixels,
            &frame->highlightClipPixels,
            nullptr
        ) == SONY2FUJI_STATUS_OK) {
        frame->totalPixels = outBuf.width * outBuf.height;
        frame->hasHistogram = frame->totalPixels > 0u;
    }

    QImage copied = QImage(
        static_cast<const uchar*>(outBuf.data),
        static_cast<int>(outBuf.width),
        static_cast<int>(outBuf.height),
        static_cast<qsizetype>(outBuf.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
    sony2fuji_release_buffer(&outBuf);

    if (copied.isNull()) {
        if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
            onError_(job.photoEpoch, job.paramEpoch, QStringLiteral("Failed to copy rendered frame buffer"));
        }
        return;
    }

    frame->image = std::move(copied);
    frame->photoEpoch = job.photoEpoch;
    frame->paramEpoch = job.paramEpoch;
    frame->interactive = job.interactive;
    frame->backend = static_cast<int>(sony2fuji_session_get_last_backend(session_));
    frame->isRaster = (loadedKind_ == SONY2FUJI_FILE_KIND_RASTER);
    frame->isX3f = loadedIsX3f_;
    frame->hasAsShotWb = loadedHasAsShotWb_;
    frame->asShotTempKelvin = loadedAsShotTemp_;
    frame->asShotTint = loadedAsShotTint_;
    frame->nativeWidth = loadedNativeWidth_ > 0u ? loadedNativeWidth_ : static_cast<uint32_t>(frame->image.width());
    frame->nativeHeight = loadedNativeHeight_ > 0u ? loadedNativeHeight_ : static_cast<uint32_t>(frame->image.height());

    completedCount_.fetch_add(1u, std::memory_order_release);
    if (onFrame_) {
        onFrame_(std::move(frame));
    }
}

void DevelopWorker::processExportJob(const ExportJob& job) {
    exportingActive_.store(true, std::memory_order_release);
    struct Guard {
        std::atomic<bool>& flag;
        ~Guard() { flag.store(false, std::memory_order_release); }
    } guard{exportingActive_};

    const QString outPathQ = QString::fromStdString(job.outputPath);
    QString errMsg;
    if (!ensurePhotoLoaded(job.photoPath, 0u, errMsg)) {
        if (onExportFinished_) onExportFinished_(job.exportId, false, outPathQ, errMsg, 0u);
        return;
    }
    if (!applyGpuMode(job.gpuMode, errMsg)) {
        if (onExportFinished_) onExportFinished_(job.exportId, false, outPathQ, errMsg, 0u);
        return;
    }

    commitTracker_.invalidate();
    const sony2fuji_status commitSt = sony2fuji_apply_params_json(session_, job.editStateJson.c_str());
    if (commitSt != SONY2FUJI_STATUS_OK) {
        if (onExportFinished_) {
            onExportFinished_(job.exportId, false, outPathQ, formatCoreStatus("Export parameter commit failed", commitSt), 0u);
        }
        return;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.output_target = SONY2FUJI_TARGET_FILE;
    opts.output_format = job.outputFormat;
    opts.output_path = job.outputPath.c_str();
    opts.jpeg_quality = std::clamp(job.jpegQuality, 1u, 100u);
    opts.metadata_privacy_flags = job.metadataPrivacyFlags;
    if (job.longEdge > 0u) {
        opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
        opts.long_edge = job.longEdge;
    } else {
        opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    }

    if (loadedKind_ == SONY2FUJI_FILE_KIND_RASTER) {
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixel_format = cachedRaster_.pixel_format;
        opts.input_pixels = cachedRaster_.data;
        opts.input_width = cachedRaster_.width;
        opts.input_height = cachedRaster_.height;
        opts.input_is_linear = 0;
    } else {
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = loadedPath_.c_str();
    }

    const sony2fuji_status renderSt = sony2fuji_session_render_committed(session_, &opts, nullptr, nullptr);
    if (renderSt != SONY2FUJI_STATUS_OK) {
        QString msg = formatCoreStatus("Export failed", renderSt);
        const char* gpuErr = sony2fuji_session_get_gpu_error(session_);
        if (gpuErr != nullptr && *gpuErr != '\0') {
            msg.append(QStringLiteral(" (%1)").arg(QString::fromUtf8(gpuErr)));
        }
        if (onExportFinished_) onExportFinished_(job.exportId, false, outPathQ, msg, 0u);
        return;
    }

    const QFileInfo fi(outPathQ);
    const quint64 written = fi.exists() ? static_cast<quint64>(fi.size()) : 0u;
    if (onExportFinished_) {
        onExportFinished_(job.exportId, true, outPathQ, QString(), written);
    }
}

void DevelopWorker::workerLoop() {
    (void)createConfiguredSession();

    while (true) {
        std::optional<ExportJob> exportJob;
        std::optional<DevelopJob> renderJob;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this] {
                return shuttingDown_.load(std::memory_order_acquire) ||
                       !exportQueue_.empty() ||
                       pendingJob_.has_value();
            });
            if (shuttingDown_.load(std::memory_order_acquire)) {
                break;
            }
            if (!exportQueue_.empty()) {
                exportJob = std::move(exportQueue_.front());
                exportQueue_.pop();
            } else {
                renderJob = std::move(*pendingJob_);
                pendingJob_.reset();
            }
            busy_ = true;
        }

        if (exportJob.has_value()) {
            processExportJob(*exportJob);
        } else if (renderJob.has_value()) {
            if (renderJob->type == DevelopJob::Type::Clear) {
                resetPhotoState();
                if (onCleared_) {
                    onCleared_(renderJob->photoEpoch);
                }
            } else {
                processRenderJob(*renderJob);
            }
        }

        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            busy_ = false;
        }
        idleCv_.notify_all();
    }

    if (cachedRaster_.data != nullptr) {
        sony2fuji_release_buffer(&cachedRaster_);
    }
    cachedRaster_ = {};
    cachedRasterBytes_.store(0u, std::memory_order_release);
    destroySession();
}

}  // namespace rawlab
