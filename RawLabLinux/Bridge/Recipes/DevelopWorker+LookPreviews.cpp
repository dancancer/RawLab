#include "../DevelopWorker.h"

#include <algorithm>
#include <utility>

namespace rawlab {

void DevelopWorker::setLookPreviewCallback(LookPreviewCallback cb) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    onLookPreview_ = std::move(cb);
}

void DevelopWorker::enqueueLookPreview(LookPreviewJob job) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) return;
        pendingLookPreviewJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::cancelLookPreview(uint64_t newCancelEpoch) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (newCancelEpoch > latestLookPreviewCancelEpoch_.load(std::memory_order_relaxed)) {
        latestLookPreviewCancelEpoch_.store(newCancelEpoch, std::memory_order_release);
    }
    pendingLookPreviewJob_.reset();
}

bool DevelopWorker::hasUrgentOrOverlayWork() const noexcept {
    if (exportingActive_.load(std::memory_order_acquire) ||
        autoAdjustActive_.load(std::memory_order_acquire) ||
        compareActive_.load(std::memory_order_acquire) ||
        overlayActive_.load(std::memory_order_acquire) ||
        localOverlayActive_.load(std::memory_order_acquire)) {
        return true;
    }
    std::lock_guard<std::mutex> lock(queueMutex_);
    return pendingJob_.has_value() ||
           pendingAutoAdjustJob_.has_value() ||
           pendingNeutralCompareJob_.has_value() ||
           pendingSplitCompareJob_.has_value() ||
           pendingAfterClippingJob_.has_value() ||
           pendingBeforeClippingJob_.has_value() ||
           pendingOverlayJob_.has_value() ||
           pendingLocalOverlayJob_.has_value() ||
           pendingRangeSampleJob_.has_value() ||
           !exportQueue_.empty();
}

bool DevelopWorker::isLookPreviewCancelled(const LookPreviewJob& job) const noexcept {
    return shuttingDown_.load(std::memory_order_acquire) ||
           urgentPending_.load(std::memory_order_acquire) != 0u ||
           job.photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire) ||
           job.cancelEpoch < latestLookPreviewCancelEpoch_.load(std::memory_order_acquire);
}

void DevelopWorker::processLookPreviewJob(const LookPreviewJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeLookPreviewCancelEpoch_.store(job.cancelEpoch, std::memory_order_release);

    LookPreviewResult result{};
    result.requestId = job.requestId;
    result.photoEpoch = job.photoEpoch;
    result.domain = job.domain;
    result.itemId = job.itemId;

    auto finish = [&](bool cancelled, QImage image) {
        result.cancelled = cancelled;
        result.image = std::move(image);
        LookPreviewCallback cb;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            cb = onLookPreview_;
        }
        if (cb) cb(std::move(result));
    };

    if (isLookPreviewCancelled(job)) {
        finish(true, {});
        return;
    }

    bool adoptedWarm = false;
    QString err;
    if (!ensurePhotoLoaded(job.photoPath, job.photoEpoch, job.gpuMode, adoptedWarm, err) ||
        !applyGpuMode(job.gpuMode, err)) {
        finish(isLookPreviewCancelled(job), {});
        return;
    }

    const sony2fuji_status commitSt = commitJobParams(
        session_,
        commitTracker_,
        loadedKind_,
        loadedIsX3f_,
        loadedX3fMode_,
        job.params,
        job.editStateJson,
        job.ai,
        false
    );
    if (commitSt != SONY2FUJI_STATUS_OK) {
        finish(commitSt == SONY2FUJI_STATUS_CANCELLED || isLookPreviewCancelled(job), {});
        return;
    }
    if (isLookPreviewCancelled(job)) {
        finish(true, {});
        return;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
    const uint32_t edge = std::clamp(job.longEdge, 64u, 512u);
    opts.long_edge = edge;
    opts.preview_long_edge = edge;
    opts.interactive_preview = 1;
    opts.viewport_preview = 1;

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

    sony2fuji_buffer outBuf{};
    const sony2fuji_status renderSt = sony2fuji_session_render_committed(session_, &opts, &outBuf, nullptr);
    if (renderSt == SONY2FUJI_STATUS_CANCELLED || isLookPreviewCancelled(job)) {
        sony2fuji_release_buffer(&outBuf);
        finish(true, {});
        return;
    }
    if (renderSt != SONY2FUJI_STATUS_OK || outBuf.data == nullptr || outBuf.width == 0u || outBuf.height == 0u) {
        sony2fuji_release_buffer(&outBuf);
        finish(false, {});
        return;
    }

    QImage img = QImage(
        static_cast<const uchar*>(outBuf.data),
        static_cast<int>(outBuf.width),
        static_cast<int>(outBuf.height),
        static_cast<qsizetype>(outBuf.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
    sony2fuji_release_buffer(&outBuf);
    if (img.isNull()) {
        finish(false, {});
        return;
    }

    if (job.colorPipeline.requiresPreviewSrgbTransform()) {
        img = job.colorPipeline.transformPreviewSrgbToDisplay(std::move(img));
    }
    finish(false, std::move(img));
}

}  // namespace rawlab
