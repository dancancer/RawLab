#include "../DevelopWorker.h"

#include <utility>

namespace rawlab {

void DevelopWorker::setAutoAdjustCallback(AutoAdjustCallback cb) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    onAutoAdjust_ = std::move(cb);
}

void DevelopWorker::enqueueAutoAdjust(AutoAdjustJob job) {
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) return;
        if (job.cancelEpoch > latestAutoAdjustCancelEpoch_.load(std::memory_order_relaxed)) {
            latestAutoAdjustCancelEpoch_.store(job.cancelEpoch, std::memory_order_release);
        }
        urgentPending_.store(1u, std::memory_order_release);
        pendingAutoAdjustJob_ = std::move(job);
    }
    queueCv_.notify_one();
}

void DevelopWorker::cancelAutoAdjust(uint64_t newCancelEpoch) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (newCancelEpoch > latestAutoAdjustCancelEpoch_.load(std::memory_order_relaxed)) {
        latestAutoAdjustCancelEpoch_.store(newCancelEpoch, std::memory_order_release);
    }
    pendingAutoAdjustJob_.reset();
}

bool DevelopWorker::isAutoAdjustCancelled(const AutoAdjustJob& job) const noexcept {
    return shuttingDown_.load(std::memory_order_acquire) ||
           job.photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire) ||
           job.cancelEpoch < latestAutoAdjustCancelEpoch_.load(std::memory_order_acquire);
}

void DevelopWorker::processAutoAdjustJob(const AutoAdjustJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeAutoAdjustCancelEpoch_.store(job.cancelEpoch, std::memory_order_release);
    autoAdjustActive_.store(true, std::memory_order_release);
    struct ActiveGuard {
        std::atomic<bool>& flag;
        ~ActiveGuard() { flag.store(false, std::memory_order_release); }
    } activeGuard{autoAdjustActive_};

    AutoAdjustResult out{};
    out.requestId = job.requestId;
    out.photoEpoch = job.photoEpoch;

    auto dispatch = [&](AutoAdjustResult result) {
        AutoAdjustCallback cb;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            cb = onAutoAdjust_;
        }
        if (cb) cb(std::move(result));
    };

    if (isAutoAdjustCancelled(job)) {
        out.cancelled = true;
        out.status = SONY2FUJI_STATUS_CANCELLED;
        dispatch(std::move(out));
        return;
    }

    // 普通照片复用 ensurePhotoLoaded 按全尺寸（long_edge = 0）解码的 cachedRaster_（与导出同一路径），
    // RAW 照片复用当前热会话，不随预览长边改变估算结果，也不多建会话。
    bool adoptedWarm = false;
    QString err;
    if (!ensurePhotoLoaded(job.photoPath, job.photoEpoch, job.gpuMode, adoptedWarm, err) ||
        !applyGpuMode(job.gpuMode, err)) {
        if (isAutoAdjustCancelled(job)) {
            out.cancelled = true;
            out.status = SONY2FUJI_STATUS_CANCELLED;
        } else {
            out.status = SONY2FUJI_STATUS_PROCESSING_ERROR;
            out.errorDetail = err;
        }
        dispatch(std::move(out));
        return;
    }

    if (isAutoAdjustCancelled(job)) {
        out.cancelled = true;
        out.status = SONY2FUJI_STATUS_CANCELLED;
        dispatch(std::move(out));
        return;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.input_path = loadedPath_.c_str();
    if (loadedKind_ == SONY2FUJI_FILE_KIND_RASTER) {
        opts.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER;
        opts.input_pixel_format = cachedRaster_.pixel_format;
        opts.input_pixels = cachedRaster_.data;
        opts.input_width = cachedRaster_.width;
        opts.input_height = cachedRaster_.height;
        opts.input_is_linear = 0;
    } else {
        opts.input_type = SONY2FUJI_INPUT_RAW;
    }

    sony2fuji_auto_adjust_result_v1 ffiRes{};
    ffiRes.version = SONY2FUJI_AUTO_ADJUST_RESULT_VERSION;
    ffiRes.struct_size = sizeof(ffiRes);
    const sony2fuji_status st = sony2fuji_session_estimate_auto_adjust_json(
        session_,
        &opts,
        job.editStateJson.empty() ? nullptr : job.editStateJson.c_str(),
        job.scene,
        &ffiRes
    );

    if (st == SONY2FUJI_STATUS_CANCELLED || isAutoAdjustCancelled(job)) {
        out.cancelled = true;
        out.status = SONY2FUJI_STATUS_CANCELLED;
        dispatch(std::move(out));
        return;
    }

    out.status = st;
    if (st != SONY2FUJI_STATUS_OK) {
        if (const char* x3fErr = sony2fuji_session_x3f_error(session_); x3fErr != nullptr && *x3fErr != '\0') {
            out.x3fDetail = QString::fromUtf8(x3fErr);
        }
        if (st != SONY2FUJI_STATUS_UNSUPPORTED) {
            if (const char* gpuErr = sony2fuji_session_get_gpu_error(session_); gpuErr != nullptr && *gpuErr != '\0') {
                out.errorDetail = QString::fromUtf8(gpuErr);
            }
        }
        dispatch(std::move(out));
        return;
    }

    const auto parsed = AutoAdjustEstimate::fromFfi(ffiRes);
    if (!parsed.has_value()) {
        out.status = SONY2FUJI_STATUS_PROCESSING_ERROR;
        dispatch(std::move(out));
        return;
    }

    out.ok = true;
    out.estimate = *parsed;
    dispatch(std::move(out));
}

}  // namespace rawlab
