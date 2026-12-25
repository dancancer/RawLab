#include "ObjectMaskOverlayWorker.h"

#include <algorithm>

namespace rawlab {

ObjectMaskOverlayWorker::ObjectMaskOverlayWorker(Callback onFrame)
    : onFrame_(std::move(onFrame)),
      worker_(&ObjectMaskOverlayWorker::workerLoop, this) {}

ObjectMaskOverlayWorker::~ObjectMaskOverlayWorker() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        shuttingDown_.store(true, std::memory_order_release);
        pending_.reset();
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void ObjectMaskOverlayWorker::enqueue(ObjectMaskOverlayJob job) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) return;
        if (job.photoEpoch > latestPhotoEpoch_.load(std::memory_order_relaxed)) {
            latestPhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
        }
        if (job.overlayEpoch > latestOverlayEpoch_.load(std::memory_order_relaxed)) {
            latestOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
        }
        pending_ = std::move(job);
    }
    cv_.notify_one();
}

void ObjectMaskOverlayWorker::cancel(uint64_t newOverlayEpoch) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (newOverlayEpoch > latestOverlayEpoch_.load(std::memory_order_relaxed)) {
        latestOverlayEpoch_.store(newOverlayEpoch, std::memory_order_release);
    }
    pending_.reset();
}

void ObjectMaskOverlayWorker::clearCache() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) return;
        clearCacheRequested_ = true;
    }
    cv_.notify_one();
}

int32_t ObjectMaskOverlayWorker::cancelCallback(void* context) noexcept {
    const auto* self = static_cast<const ObjectMaskOverlayWorker*>(context);
    if (!self) return 0;
    return self->isSuperseded(
        self->activePhotoEpoch_.load(std::memory_order_relaxed),
        self->activeOverlayEpoch_.load(std::memory_order_relaxed)
    ) ? 1 : 0;
}

bool ObjectMaskOverlayWorker::isSuperseded(uint64_t photoEpoch, uint64_t overlayEpoch) const noexcept {
    return shuttingDown_.load(std::memory_order_acquire) ||
           photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire) ||
           overlayEpoch < latestOverlayEpoch_.load(std::memory_order_acquire);
}

bool ObjectMaskOverlayWorker::ensureSession() {
    if (session_ != nullptr) return true;
    if (sony2fuji_session_create(&session_) != SONY2FUJI_STATUS_OK || session_ == nullptr) {
        session_ = nullptr;
        return false;
    }
    sony2fuji_gpu_config gpu{};
    gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
    gpu.struct_size = sizeof(gpu);
    gpu.mode = SONY2FUJI_GPU_OFF;
    (void)sony2fuji_session_set_gpu_config(session_, &gpu);
    (void)sony2fuji_session_set_cancellation_callback(session_, &ObjectMaskOverlayWorker::cancelCallback, this);
    return true;
}

void ObjectMaskOverlayWorker::releaseCachedRaster() noexcept {
    if (cachedRaster_.data != nullptr) {
        sony2fuji_release_buffer(&cachedRaster_);
        cachedRaster_ = {};
    }
    cachedRasterPath_.clear();
}

void ObjectMaskOverlayWorker::processJob(const ObjectMaskOverlayJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
    if (isSuperseded(job.photoEpoch, job.overlayEpoch)) return;
    if (!ensureSession()) return;

    if (sony2fuji_apply_params_json(session_, job.editStateJson.c_str()) != SONY2FUJI_STATUS_OK) {
        return;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
    const uint32_t longEdge = std::clamp(job.longEdge > 0u ? job.longEdge : 1024u, 256u, 2048u);
    opts.long_edge = longEdge;
    opts.preview_long_edge = longEdge;
    opts.interactive_preview = 1;
    opts.viewport_preview = 1;

    if (job.isRaster) {
        if (cachedRasterPath_ != job.photoPath || cachedRaster_.data == nullptr) {
            releaseCachedRaster();
            sony2fuji_buffer loaded{};
            const sony2fuji_status loadSt = sony2fuji_load_display_sdr_base(
                job.photoPath.c_str(), 0u, &loaded, nullptr, nullptr, nullptr
            );
            if (loadSt != SONY2FUJI_STATUS_OK || loaded.data == nullptr) {
                sony2fuji_release_buffer(&loaded);
                return;
            }
            cachedRaster_ = loaded;
            cachedRasterPath_ = job.photoPath;
        }
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixel_format = cachedRaster_.pixel_format;
        opts.input_pixels = cachedRaster_.data;
        opts.input_width = cachedRaster_.width;
        opts.input_height = cachedRaster_.height;
        opts.input_is_linear = 0;
    } else {
        releaseCachedRaster();
        opts.input_type = SONY2FUJI_INPUT_RAW;
        opts.input_path = job.photoPath.c_str();
    }

    sony2fuji_mask_overlay_options_v1 overlayOpts{};
    overlayOpts.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
    overlayOpts.struct_size = sizeof(overlayOpts);
    overlayOpts.layer_index = 0;
    overlayOpts.layer_id = "object_preview";
    overlayOpts.opacity = 0.55f;
    overlayOpts.tint_r = 1.0f;
    overlayOpts.tint_g = 0.15f;
    overlayOpts.tint_b = 0.75f;
    overlayOpts.apply_geometry = 1u;
    overlayOpts.reserved0 = 0u;

    sony2fuji_buffer outOverlay{};
    const sony2fuji_status st = sony2fuji_session_render_mask_overlay(
        session_, &opts, &overlayOpts, nullptr, &outOverlay
    );
    if (st != SONY2FUJI_STATUS_OK || outOverlay.data == nullptr ||
        isSuperseded(job.photoEpoch, job.overlayEpoch)) {
        sony2fuji_release_buffer(&outOverlay);
        return;
    }

    QImage img = QImage(
        static_cast<const uchar*>(outOverlay.data),
        static_cast<int>(outOverlay.width),
        static_cast<int>(outOverlay.height),
        static_cast<qsizetype>(outOverlay.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
    sony2fuji_release_buffer(&outOverlay);
    if (img.isNull() || isSuperseded(job.photoEpoch, job.overlayEpoch) || !onFrame_) {
        return;
    }
    onFrame_(std::move(img), job.photoEpoch, job.overlayEpoch);
}

void ObjectMaskOverlayWorker::workerLoop() {
    while (true) {
        std::optional<ObjectMaskOverlayJob> job;
        bool shouldClear = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] {
                return shuttingDown_.load(std::memory_order_acquire) ||
                       pending_.has_value() ||
                       clearCacheRequested_;
            });
            if (shuttingDown_.load(std::memory_order_acquire)) break;
            if (clearCacheRequested_) {
                shouldClear = true;
                clearCacheRequested_ = false;
            }
            if (pending_.has_value()) {
                job = std::move(*pending_);
                pending_.reset();
            }
        }
        if (shouldClear) {
            releaseCachedRaster();
        }
        if (job.has_value()) {
            processJob(*job);
        }
    }

    releaseCachedRaster();
    if (session_ != nullptr) {
        (void)sony2fuji_session_set_cancellation_callback(session_, nullptr, nullptr);
        (void)sony2fuji_session_destroy(session_);
        session_ = nullptr;
    }
}

}  // namespace rawlab
