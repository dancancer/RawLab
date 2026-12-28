#include "../DevelopWorker.h"

#include <QFileInfo>

#include <algorithm>
#include <cstring>

namespace rawlab {
namespace {

QString formatLoupeCoreStatus(const char* prefix, sony2fuji_status status) {
    const char* msg = sony2fuji_status_message(status);
    return QStringLiteral("%1: %2")
        .arg(QString::fromUtf8(prefix), QString::fromUtf8(msg != nullptr ? msg : "unknown error"));
}

}  // namespace

void DevelopWorker::setClippingCallback(ClippingCallback cb) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    onClipping_ = std::move(cb);
}

void DevelopWorker::setAiFailureCallback(AiFailureCallback cb) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    onAiFailure_ = std::move(cb);
}

void DevelopWorker::enqueueCompareRender(DevelopJob job) {
    job.type = DevelopJob::Type::CompareRender;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) {
            return;
        }
        if (job.photoEpoch > latestPhotoEpoch_.load(std::memory_order_relaxed)) {
            latestPhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
        }
        urgentPending_.store(1u, std::memory_order_release);
        if (job.isSplitBeforeCompare) {
            pendingSplitCompareJob_ = std::move(job);
        } else {
            pendingNeutralCompareJob_ = std::move(job);
        }
    }
    queueCv_.notify_one();
}

void DevelopWorker::enqueueClippingAnalyze(DevelopJob job) {
    job.type = DevelopJob::Type::ClippingAnalyze;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        if (shuttingDown_.load(std::memory_order_relaxed)) {
            return;
        }
        if (job.isSplitBeforeCompare) {
            pendingBeforeClippingJob_ = std::move(job);
        } else {
            pendingAfterClippingJob_ = std::move(job);
        }
    }
    queueCv_.notify_one();
}

void DevelopWorker::processCompareRenderJob(const DevelopJob& job) {
    if (shuttingDown_.load(std::memory_order_acquire) ||
        job.photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire)) {
        return;
    }

    compareActive_.store(true, std::memory_order_release);
    struct CompareGuard {
        std::atomic<bool>& flag;
        ~CompareGuard() { flag.store(false, std::memory_order_release); }
    } cmpGuard{compareActive_};

    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(latestParamEpoch_.load(std::memory_order_acquire), std::memory_order_release);

    auto notifyNeutralFailure = [&]() {
        if (job.isNeutralCompare && !shuttingDown_.load(std::memory_order_acquire) &&
            job.photoEpoch >= latestPhotoEpoch_.load(std::memory_order_acquire) && onError_) {
            onError_(job.photoEpoch, job.paramEpoch, QString());
        }
    };

    bool adoptedWarm = false;
    QString loadError;
    if (!ensurePhotoLoaded(job.photoPath, job.photoEpoch, job.gpuMode, adoptedWarm, loadError)) {
        notifyNeutralFailure();
        return;
    }
    QString gpuError;
    if (!applyGpuMode(job.gpuMode, gpuError)) {
        notifyNeutralFailure();
        return;
    }
    if (commitJobParams(
            session_, commitTracker_, loadedKind_, loadedIsX3f_, loadedX3fMode_, job.params, job.editStateJson, job.ai, false
        ) != SONY2FUJI_STATUS_OK) {
        notifyNeutralFailure();
        return;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.intent = SONY2FUJI_INTENT_FINAL;
    if (job.previewLongEdge > 0u) {
        opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
        opts.long_edge = job.previewLongEdge;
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

    std::shared_ptr<RenderedFrame> dmabufFrame;
    const DmabufPassOutcome zcOutcome = tryRenderDmabufSurfacePass(
        job, opts, false, job.computeClippingMask, dmabufFrame
    );
    if (zcOutcome == DmabufPassOutcome::Cancelled) {
        notifyNeutralFailure();
        return;
    }
    if (zcOutcome == DmabufPassOutcome::Rendered && dmabufFrame) {
        if (shuttingDown_.load(std::memory_order_acquire) ||
            job.photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire)) {
            notifyNeutralFailure();
            return;
        }
        dmabufFrame->photoEpoch = job.photoEpoch;
        dmabufFrame->paramEpoch = job.paramEpoch;
        dmabufFrame->interactive = false;
        dmabufFrame->isNeutralCompare = job.isNeutralCompare;
        dmabufFrame->isSplitBeforeCompare = job.isSplitBeforeCompare;
        dmabufFrame->compareToken = job.compareToken;
        populateSessionMetadataOnFrame(*dmabufFrame, job.params, false);
        if (onFrame_) onFrame_(std::move(dmabufFrame));
        return;
    }

    sony2fuji_buffer outBuf{};
    const sony2fuji_status renderSt = sony2fuji_session_render_committed(session_, &opts, &outBuf, nullptr);
    if (renderSt != SONY2FUJI_STATUS_OK || outBuf.data == nullptr ||
        shuttingDown_.load(std::memory_order_acquire) ||
        job.photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire)) {
        sony2fuji_release_buffer(&outBuf);
        notifyNeutralFailure();
        return;
    }

    auto frame = buildHostRenderedFrame(job, outBuf, false, false, job.computeClippingMask);
    if (!frame) return;

    frame->photoEpoch = job.photoEpoch;
    frame->paramEpoch = job.paramEpoch;
    frame->interactive = false;
    frame->isNeutralCompare = job.isNeutralCompare;
    frame->isSplitBeforeCompare = job.isSplitBeforeCompare;
    frame->compareToken = job.compareToken;
    populateSessionMetadataOnFrame(*frame, job.params, false);
    if (onFrame_) {
        onFrame_(std::move(frame));
    }
}

void DevelopWorker::processClippingAnalyzeJob(const DevelopJob& job) {
    if (shuttingDown_.load(std::memory_order_acquire) ||
        job.photoEpoch < latestPhotoEpoch_.load(std::memory_order_acquire) ||
        job.analyzeSourceImage.isNull()) {
        return;
    }
    QImage src = job.analyzeSourceImage.format() == QImage::Format_RGBA8888
        ? job.analyzeSourceImage
        : job.analyzeSourceImage.convertToFormat(QImage::Format_RGBA8888);
    if (src.isNull() || src.width() <= 0 || src.height() <= 0) {
        return;
    }

    sony2fuji_buffer inBuf{};
    inBuf.data = const_cast<uchar*>(src.constBits());
    inBuf.size_bytes = static_cast<size_t>(src.sizeInBytes());
    inBuf.width = static_cast<uint32_t>(src.width());
    inBuf.height = static_cast<uint32_t>(src.height());
    inBuf.stride_bytes = static_cast<uint32_t>(src.bytesPerLine());
    inBuf.pixel_format = SONY2FUJI_PIXEL_RGBA8;

    std::array<uint32_t, 768> bins{};
    uint32_t shadows = 0u;
    uint32_t highlights = 0u;
    sony2fuji_buffer clipBuf{};
    QImage maskImg;
    if (sony2fuji_analyze_image(&inBuf, SONY2FUJI_GPU_AUTO, bins.data(), &shadows, &highlights, &clipBuf) == SONY2FUJI_STATUS_OK &&
        clipBuf.data != nullptr && clipBuf.width > 0u && clipBuf.height > 0u) {
        maskImg = QImage(
            static_cast<const uchar*>(clipBuf.data),
            static_cast<int>(clipBuf.width),
            static_cast<int>(clipBuf.height),
            static_cast<qsizetype>(clipBuf.stride_bytes),
            QImage::Format_RGBA8888
        ).copy();
    }
    sony2fuji_release_buffer(&clipBuf);

    ClippingCallback cb;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        cb = onClipping_;
    }
    if (cb && !maskImg.isNull() &&
        !shuttingDown_.load(std::memory_order_acquire) &&
        job.photoEpoch >= latestPhotoEpoch_.load(std::memory_order_acquire)) {
        cb(job.photoEpoch, job.paramEpoch, job.isSplitBeforeCompare, job.compareToken, job.isNeutralCompare, std::move(maskImg));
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
    bool adoptedWarm = false;
    if (!ensurePhotoLoaded(job.photoPath, 0u, job.gpuMode, adoptedWarm, errMsg)) {
        if (onExportFinished_) onExportFinished_(job.exportId, false, outPathQ, errMsg, 0u);
        return;
    }
    if (!applyGpuMode(job.gpuMode, errMsg)) {
        if (onExportFinished_) onExportFinished_(job.exportId, false, outPathQ, errMsg, 0u);
        return;
    }

    const auto reportFailure = [&](const char* prefix, sony2fuji_status status) {
        QString msg = formatLoupeCoreStatus(prefix, status);
        if (status == SONY2FUJI_STATUS_AI_NOT_READY) {
            msg = job.aiPendingText;
        } else if (job.ai.enabled) {
            msg.append(QStringLiteral(" (%1)").arg(aiSessionError(session_, status)));
        }
        if (onExportFinished_) onExportFinished_(job.exportId, false, outPathQ, msg, 0u);
    };
    if (const sony2fuji_status aiSt = configureAiSession(session_, job.ai); aiSt != SONY2FUJI_STATUS_OK) {
        reportFailure("AI denoise setup failed", aiSt);
        return;
    }
    commitTracker_.invalidate();
    const sony2fuji_status commitSt = sony2fuji_apply_params_json(session_, job.editStateJson.c_str());
    if (commitSt != SONY2FUJI_STATUS_OK) {
        if (onExportFinished_) {
            onExportFinished_(
                job.exportId, false, outPathQ, formatLoupeCoreStatus("Export parameter commit failed", commitSt), 0u
            );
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

    const sony2fuji_status renderSt = sony2fuji_session_render_committed(session_, &opts, nullptr, nullptr);
    if (shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (renderSt != SONY2FUJI_STATUS_OK) {
        QString msg = formatLoupeCoreStatus("Export failed", renderSt);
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

}  // namespace rawlab
