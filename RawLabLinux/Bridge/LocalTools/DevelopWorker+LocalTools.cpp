#include "../DevelopWorker.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

void DevelopWorker::setLocalMaskOverlayCallback(LocalMaskOverlayCallback cb) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    onLocalMaskOverlay_ = std::move(cb);
}

void DevelopWorker::setRangeSampleCallback(RangeSampleCallback cb) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    onRangeSample_ = std::move(cb);
}

void DevelopWorker::enqueueLocalMaskOverlay(DevelopJob job) {
    job.type = DevelopJob::Type::LocalMaskOverlay;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) {
            return;
        }
        if (job.overlayEpoch > latestLocalOverlayEpoch_.load(std::memory_order_relaxed)) {
            latestLocalOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
        }
        urgentPending_.store(1u, std::memory_order_release);
        pendingLocalOverlayJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::cancelLocalMaskOverlay(uint64_t newLocalOverlayEpoch) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (newLocalOverlayEpoch > latestLocalOverlayEpoch_.load(std::memory_order_relaxed)) {
        latestLocalOverlayEpoch_.store(newLocalOverlayEpoch, std::memory_order_release);
    }
    pendingLocalOverlayJob_.reset();
}

void DevelopWorker::enqueueRangeSample(DevelopJob job) {
    job.type = DevelopJob::Type::RangeEyedropperSample;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) {
            return;
        }
        if (job.sampleRequestId > latestRangeSampleId_.load(std::memory_order_relaxed)) {
            latestRangeSampleId_.store(job.sampleRequestId, std::memory_order_release);
        }
        urgentPending_.store(1u, std::memory_order_release);
        pendingRangeSampleJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

bool DevelopWorker::isLocalOverlaySuperseded(uint64_t photoEpoch, uint64_t localOverlayEpoch) const noexcept {
    if (shuttingDown_.load(std::memory_order_acquire)) {
        return true;
    }
    if (photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire)) {
        return true;
    }
    return localOverlayEpoch < latestLocalOverlayEpoch_.load(std::memory_order_acquire);
}

void DevelopWorker::processLocalMaskOverlayJob(const DevelopJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(job.paramEpoch, std::memory_order_release);
    activeLocalOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
    localOverlayActive_.store(true, std::memory_order_release);
    struct Guard {
        std::atomic<bool>& flag;
        ~Guard() { flag.store(false, std::memory_order_release); }
    } guard{localOverlayActive_};

    if (isLocalOverlaySuperseded(job.photoEpoch, job.overlayEpoch)) {
        return;
    }

    bool adoptedWarm = false;
    QString err;
    if (!ensurePhotoLoaded(job.photoPath, job.photoEpoch, job.gpuMode, adoptedWarm, err) ||
        !applyGpuMode(job.gpuMode, err)) {
        return;
    }

    if (commitJobParams(
            session_, commitTracker_, loadedKind_, loadedIsX3f_, loadedX3fMode_, job.params, job.editStateJson, job.ai, false
        ) != SONY2FUJI_STATUS_OK) {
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
    const uint32_t longEdge = std::clamp(job.previewLongEdge > 0u ? job.previewLongEdge : 1024u, 256u, 1024u);
    opts.long_edge = longEdge;
    opts.preview_long_edge = longEdge;
    opts.interactive_preview = job.interactive ? 1 : 0;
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

    sony2fuji_mask_overlay_options_v1 overlayOpts{};
    overlayOpts.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
    overlayOpts.struct_size = sizeof(overlayOpts);
    overlayOpts.layer_index = job.maskOverlayLayerIndex;
    overlayOpts.layer_id = job.maskOverlayLayerId.empty() ? nullptr : job.maskOverlayLayerId.c_str();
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
        isLocalOverlaySuperseded(job.photoEpoch, job.overlayEpoch)) {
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
    if (img.isNull()) {
        return;
    }

    LocalMaskOverlayCallback cb;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        cb = onLocalMaskOverlay_;
    }
    if (!cb) return;

    auto frame = std::make_shared<LocalMaskOverlayFrame>();
    frame->image = std::move(img);
    frame->photoEpoch = job.photoEpoch;
    frame->paramEpoch = job.paramEpoch;
    frame->overlayEpoch = job.overlayEpoch;
    frame->layerId = job.maskOverlayLayerId;
    cb(std::move(frame));
}

void DevelopWorker::processRangeEyedropperSampleJob(const DevelopJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(job.paramEpoch, std::memory_order_release);
    if (shuttingDown_.load(std::memory_order_acquire) ||
        job.photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire) ||
        job.sampleRequestId < latestRangeSampleId_.load(std::memory_order_acquire)) {
        return;
    }

    bool adoptedWarm = false;
    QString err;
    if (!ensurePhotoLoaded(job.photoPath, job.photoEpoch, job.gpuMode, adoptedWarm, err) ||
        !applyGpuMode(job.gpuMode, err)) {
        return;
    }

    // Temporarily render with localMasks cleared so active masks do not pollute range sampling.
    SdrDevelopParams cleanParams = job.params;
    cleanParams.localMasks.layers.clear();
    SessionCommitTracker tempTracker{};
    commitTracker_.invalidate();
    if (commitJobParams(
            session_, tempTracker, loadedKind_, loadedIsX3f_, loadedX3fMode_, cleanParams, job.editStateJson, job.ai, false
        ) != SONY2FUJI_STATUS_OK) {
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
    opts.long_edge = 1024u;
    opts.preview_long_edge = 1024u;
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

    sony2fuji_buffer buf{};
    const sony2fuji_status rSt = sony2fuji_session_render_committed(session_, &opts, &buf, nullptr);
    if (rSt != SONY2FUJI_STATUS_OK || buf.data == nullptr) {
        sony2fuji_release_buffer(&buf);
        return;
    }

    sony2fuji_inspection_sample sample{};
    sample.version = SONY2FUJI_INSPECTION_SAMPLE_VERSION;
    sample.struct_size = sizeof(sample);
    const double nx = std::clamp(std::isfinite(job.sampleNormX) ? job.sampleNormX : 0.5, 0.0, 1.0);
    const double ny = std::clamp(std::isfinite(job.sampleNormY) ? job.sampleNormY : 0.5, 0.0, 1.0);
    const sony2fuji_status sSt = sony2fuji_inspection_sample_patch(&buf, nx, ny, 3u, &sample);
    sony2fuji_release_buffer(&buf);
    if (sSt != SONY2FUJI_STATUS_OK) {
        return;
    }

    RangeSampleCallback cb;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        cb = onRangeSample_;
    }
    if (!cb) return;

    RangeSampleResult res{};
    res.photoEpoch = job.photoEpoch;
    res.requestId = job.sampleRequestId;
    res.valid = true;
    res.hueDeg = sample.hue_deg;
    res.saturationPct = sample.saturation_pct;
    res.brightnessPct = sample.brightness_pct;
    res.luminance = sample.luminance;
    res.r = sample.r;
    res.g = sample.g;
    res.b = sample.b;
    cb(res);
}

}  // namespace rawlab
