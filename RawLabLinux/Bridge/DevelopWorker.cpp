#include "DevelopWorker.h"

#include <QCoreApplication>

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

DevelopWorker::DevelopWorker(FrameCallback onFrame, ErrorCallback onError, ClearCallback onCleared)
    : onFrame_(std::move(onFrame)),
      onError_(std::move(onError)),
      onCleared_(std::move(onCleared)),
      lensDbPath_(discoverLensDatabasePath()),
      workerThread_(&DevelopWorker::workerLoop, this) {}

DevelopWorker::~DevelopWorker() {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        shuttingDown_.store(true, std::memory_order_release);
        pendingJob_.reset();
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

bool DevelopWorker::waitForIdle(int timeoutMs) {
    std::unique_lock<std::mutex> lock(queueMutex_);
    return idleCv_.wait_for(
        lock,
        std::chrono::milliseconds(timeoutMs),
        [this] { return !busy_ && !pendingJob_.has_value(); }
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
    loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;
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

bool DevelopWorker::ensurePhotoLoaded(const DevelopJob& job, QString& errorOut) {
    if (loadedKind_ != SONY2FUJI_FILE_KIND_UNKNOWN &&
        loadedPhotoEpoch_ == job.photoEpoch &&
        loadedPath_ == job.photoPath &&
        session_ != nullptr) {
        return true;
    }

    resetPhotoState();
    if (session_ == nullptr) {
        errorOut = QStringLiteral("Failed to create develop session");
        return false;
    }

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    const sony2fuji_status detectStatus =
        sony2fuji_detect_file_kind(job.photoPath.c_str(), nullptr, nullptr, &kind, nullptr);
    if (detectStatus != SONY2FUJI_STATUS_OK || kind == SONY2FUJI_FILE_KIND_UNKNOWN) {
        errorOut = formatCoreStatus("Unsupported or unreadable photo", detectStatus);
        return false;
    }

    if (kind == SONY2FUJI_FILE_KIND_RASTER) {
        const sony2fuji_status loadStatus = sony2fuji_load_display_image(job.photoPath.c_str(), &cachedRaster_);
        if (loadStatus != SONY2FUJI_STATUS_OK || cachedRaster_.data == nullptr) {
            sony2fuji_release_buffer(&cachedRaster_);
            cachedRaster_ = {};
            errorOut = formatCoreStatus("Failed to decode raster image", loadStatus);
            return false;
        }
        cachedRasterBytes_.store(cachedRaster_.size_bytes, std::memory_order_release);
        loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;
    } else {
        sony2fuji_x3f_mode x3fMode = SONY2FUJI_X3F_LEGACY;
        if (sony2fuji_x3f_default_mode(job.photoPath.c_str(), &x3fMode) != SONY2FUJI_STATUS_OK) {
            x3fMode = SONY2FUJI_X3F_LEGACY;
        }
        loadedX3fMode_ = x3fMode;
    }

    loadedKind_ = kind;
    loadedPath_ = job.photoPath;
    loadedPhotoEpoch_ = job.photoEpoch;
    return true;
}

void DevelopWorker::processRenderJob(const DevelopJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(job.paramEpoch, std::memory_order_release);

    if (isSuperseded(job.photoEpoch, job.paramEpoch)) {
        cancelledCount_.fetch_add(1u, std::memory_order_relaxed);
        return;
    }

    QString loadError;
    if (!ensurePhotoLoaded(job, loadError)) {
        if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
            onError_(job.photoEpoch, job.paramEpoch, loadError);
        }
        return;
    }

    if (job.gpuMode != configuredGpuMode_) {
        sony2fuji_gpu_config gpu{};
        gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
        gpu.struct_size = sizeof(gpu);
        gpu.mode = job.gpuMode;
        const sony2fuji_status gpuStatus = sony2fuji_session_set_gpu_config(session_, &gpu);
        if (gpuStatus != SONY2FUJI_STATUS_OK) {
            if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
                onError_(job.photoEpoch, job.paramEpoch, formatCoreStatus("GPU configuration failed", gpuStatus));
            }
            return;
        }
        configuredGpuMode_ = job.gpuMode;
    }

    SdrDevelopParams commitParams = job.params;
    commitParams.rasterInput = (loadedKind_ == SONY2FUJI_FILE_KIND_RASTER);
    commitParams.x3fMode = commitParams.rasterInput
        ? static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY)
        : static_cast<uint32_t>(loadedX3fMode_);

    const sony2fuji_status commitStatus = commitTracker_.commit(session_, commitParams);
    fullSnapshotCount_.store(commitTracker_.fullSnapshotCount(), std::memory_order_release);
    incrementalPatchCount_.store(commitTracker_.incrementalPatchCount(), std::memory_order_release);
    if (commitStatus != SONY2FUJI_STATUS_OK) {
        if (!isSuperseded(job.photoEpoch, job.paramEpoch) && onError_) {
            onError_(job.photoEpoch, job.paramEpoch, formatCoreStatus("Parameter commit failed", commitStatus));
        }
        return;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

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

    auto frame = std::make_shared<RenderedFrame>();
    frame->image = std::move(copied);
    frame->photoEpoch = job.photoEpoch;
    frame->paramEpoch = job.paramEpoch;
    frame->interactive = job.interactive;
    frame->backend = static_cast<int>(sony2fuji_session_get_last_backend(session_));

    completedCount_.fetch_add(1u, std::memory_order_release);
    if (onFrame_) {
        onFrame_(std::move(frame));
    }
}

void DevelopWorker::workerLoop() {
    (void)createConfiguredSession();

    while (true) {
        DevelopJob job{};
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [this] {
                return shuttingDown_.load(std::memory_order_acquire) || pendingJob_.has_value();
            });
            if (shuttingDown_.load(std::memory_order_acquire)) {
                break;
            }
            job = std::move(*pendingJob_);
            pendingJob_.reset();
            busy_ = true;
        }

        if (job.type == DevelopJob::Type::Clear) {
            resetPhotoState();
            if (onCleared_) {
                onCleared_(job.photoEpoch);
            }
        } else {
            processRenderJob(job);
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
