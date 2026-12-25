#include "DevelopWorker.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <sys/stat.h>

namespace rawlab {
namespace {

QString formatOverlayStatus(const char* prefix, sony2fuji_status status) {
    const char* msg = sony2fuji_status_message(status);
    return QStringLiteral("%1: %2")
        .arg(QString::fromUtf8(prefix), QString::fromUtf8(msg != nullptr ? msg : "unknown error"));
}

}  // namespace

DevelopWorker::DiskFileStamp DevelopWorker::readDiskFileStamp(const std::string& path) {
    DiskFileStamp out{};
    char resolved[PATH_MAX];
    if (::realpath(path.c_str(), resolved) == nullptr) {
        return out;
    }
    struct stat st {};
    if (::stat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) {
        return out;
    }
    out.canonicalPath = resolved;
    out.size = static_cast<int64_t>(st.st_size);
    out.mtimeSec = static_cast<int64_t>(st.st_mtim.tv_sec);
    out.mtimeNsec = static_cast<int64_t>(st.st_mtim.tv_nsec);
    out.inode = static_cast<uint64_t>(st.st_ino);
    out.valid = true;
    return out;
}

void DevelopWorker::destroyWarmSlot(WarmSessionSlot& slot) noexcept {
    if (slot.cachedRaster.data != nullptr) {
        sony2fuji_release_buffer(&slot.cachedRaster);
        slot.cachedRaster = {};
    }
    if (slot.session != nullptr) {
        (void)sony2fuji_session_set_cancellation_callback(slot.session, nullptr, nullptr);
        (void)sony2fuji_session_destroy(slot.session);
        slot.session = nullptr;
    }
}

void DevelopWorker::updateCachedRasterMetric() {
    cachedRasterBytes_.store(cachedRaster_.size_bytes, std::memory_order_release);
    warmStandbyCount_.store(warmStandby_.size(), std::memory_order_release);
}

void DevelopWorker::clearWarmPool() {
    for (auto& slot : warmStandby_) {
        destroyWarmSlot(slot);
    }
    warmStandby_.clear();
    updateCachedRasterMetric();
}

void DevelopWorker::parkActiveIntoWarmPool() {
    // Only park decoded RAW sessions in the warm LRU pool; raster decoded buffers are released immediately on switch.
    if (session_ == nullptr || loadedKind_ != SONY2FUJI_FILE_KIND_RAW || !loadedStamp_.valid) {
        return;
    }
    for (auto it = warmStandby_.begin(); it != warmStandby_.end(); ) {
        if (it->stamp.canonicalPath == loadedStamp_.canonicalPath) {
            destroyWarmSlot(*it);
            it = warmStandby_.erase(it);
        } else {
            ++it;
        }
    }
    WarmSessionSlot slot{};
    slot.stamp = loadedStamp_;
    slot.session = session_;
    slot.gpuMode = configuredGpuMode_;
    slot.commitTracker = commitTracker_;
    slot.kind = loadedKind_;
    slot.isX3f = loadedIsX3f_;
    slot.x3fMode = loadedX3fMode_;
    slot.hasAsShotWb = loadedHasAsShotWb_;
    slot.asShotTemp = loadedAsShotTemp_;
    slot.asShotTint = loadedAsShotTint_;
    slot.nativeWidth = loadedNativeWidth_;
    slot.nativeHeight = loadedNativeHeight_;
    slot.rawCapabilities = loadedRawCapabilities_;
    slot.hasRawCapabilities = loadedHasRawCapabilities_;
    slot.initialLensReport = loadedInitialLensReport_;
    slot.lensInspected = loadedLensInspected_;

    session_ = nullptr;
    commitTracker_.invalidate();
    warmStandby_.push_front(std::move(slot));
    while (warmStandby_.size() > kMaxWarmStandbySessions) {
        destroyWarmSlot(warmStandby_.back());
        warmStandby_.pop_back();
    }
    updateCachedRasterMetric();
}

bool DevelopWorker::tryAdoptWarmSession(
    const DiskFileStamp& stamp,
    sony2fuji_gpu_mode desiredGpuMode,
    uint64_t photoEpoch
) {
    if (!stamp.valid) {
        return false;
    }
    for (auto it = warmStandby_.begin(); it != warmStandby_.end(); ++it) {
        if (it->stamp.canonicalPath != stamp.canonicalPath) {
            continue;
        }
        if (it->stamp != stamp || it->gpuMode != desiredGpuMode || it->session == nullptr) {
            destroyWarmSlot(*it);
            warmStandby_.erase(it);
            updateCachedRasterMetric();
            return false;
        }
        WarmSessionSlot adopted = std::move(*it);
        warmStandby_.erase(it);

        // Take target BEFORE parking outgoing active session so the oldest standby is never self-evicted (PR #1057).
        if (loadedKind_ == SONY2FUJI_FILE_KIND_RAW && session_ != nullptr && loadedStamp_.valid) {
            parkActiveIntoWarmPool();
        } else {
            if (cachedRaster_.data != nullptr) {
                sony2fuji_release_buffer(&cachedRaster_);
                cachedRaster_ = {};
            }
            destroySession();
        }

        session_ = adopted.session;
        configuredGpuMode_ = adopted.gpuMode;
        commitTracker_ = adopted.commitTracker;
        loadedStamp_ = adopted.stamp;
        loadedPath_ = adopted.stamp.canonicalPath;
        loadedPhotoEpoch_ = photoEpoch;
        loadedKind_ = adopted.kind;
        loadedIsX3f_ = adopted.isX3f;
        loadedIsHdr_ = false;
        loadedX3fMode_ = adopted.x3fMode;
        loadedHasAsShotWb_ = adopted.hasAsShotWb;
        loadedAsShotTemp_ = adopted.asShotTemp;
        loadedAsShotTint_ = adopted.asShotTint;
        loadedNativeWidth_ = adopted.nativeWidth;
        loadedNativeHeight_ = adopted.nativeHeight;
        loadedRawCapabilities_ = adopted.rawCapabilities;
        loadedHasRawCapabilities_ = adopted.hasRawCapabilities;
        loadedInitialLensReport_ = adopted.initialLensReport;
        loadedLensInspected_ = adopted.lensInspected;
        (void)sony2fuji_session_set_cancellation_callback(session_, &DevelopWorker::cancelCallback, this);
        warmSessionHitCount_.fetch_add(1u, std::memory_order_release);
        updateCachedRasterMetric();
        return true;
    }
    return false;
}

void DevelopWorker::resetPhotoState(bool clearWarmPoolFlag) {
    if (cachedRaster_.data != nullptr) {
        sony2fuji_release_buffer(&cachedRaster_);
    }
    cachedRaster_ = {};
    loadedStamp_ = {};
    loadedPath_.clear();
    loadedPhotoEpoch_ = 0u;
    loadedKind_ = SONY2FUJI_FILE_KIND_UNKNOWN;
    loadedIsX3f_ = false;
    loadedIsHdr_ = false;
    loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;
    loadedHasAsShotWb_ = false;
    loadedAsShotTemp_ = 6500.0f;
    loadedAsShotTint_ = 0.0f;
    loadedNativeWidth_ = 0u;
    loadedNativeHeight_ = 0u;
    loadedRawCapabilities_ = 0u;
    loadedHasRawCapabilities_ = false;
    loadedInitialLensReport_ = {};
    loadedLensInspected_ = false;
    surfaceSizeCache_.clear();
    commitTracker_.invalidate();

    destroySession();
    if (clearWarmPoolFlag) {
        dmabufPool_.clear();
        clearWarmPool();
    } else {
        updateCachedRasterMetric();
    }
    (void)createConfiguredSession(session_, configuredGpuMode_);
}

bool DevelopWorker::ensurePhotoLoaded(
    const std::string& photoPath,
    uint64_t photoEpoch,
    sony2fuji_gpu_mode desiredGpuMode,
    bool& outAdoptedWarm,
    QString& errorOut
) {
    outAdoptedWarm = false;
    const DiskFileStamp diskStamp = readDiskFileStamp(photoPath);
    const std::string effectivePath = diskStamp.valid ? diskStamp.canonicalPath : photoPath;

    if (loadedKind_ != SONY2FUJI_FILE_KIND_UNKNOWN &&
        loadedPath_ == effectivePath &&
        (!diskStamp.valid || loadedStamp_ == diskStamp) &&
        (photoEpoch == 0u || loadedPhotoEpoch_ == photoEpoch) &&
        session_ != nullptr) {
        return true;
    }

    // Same file reopened with a new epoch (e.g. re-selected or unchanged on disk) reuses active warm session.
    if (loadedKind_ == SONY2FUJI_FILE_KIND_RAW &&
        loadedPath_ == effectivePath &&
        diskStamp.valid && loadedStamp_ == diskStamp &&
        configuredGpuMode_ == desiredGpuMode &&
        session_ != nullptr) {
        loadedPhotoEpoch_ = photoEpoch;
        outAdoptedWarm = true;
        warmSessionHitCount_.fetch_add(1u, std::memory_order_release);
        return true;
    }

    if (tryAdoptWarmSession(diskStamp, desiredGpuMode, photoEpoch)) {
        outAdoptedWarm = true;
        return true;
    }

    if (loadedKind_ == SONY2FUJI_FILE_KIND_RAW && session_ != nullptr && loadedStamp_.valid &&
        loadedPath_ != effectivePath) {
        parkActiveIntoWarmPool();
    }
    resetPhotoState(false);
    if (session_ == nullptr) {
        errorOut = QStringLiteral("Failed to create develop session");
        return false;
    }

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    const sony2fuji_status detectStatus =
        sony2fuji_detect_file_kind(effectivePath.c_str(), nullptr, nullptr, &kind, &container);
    if (detectStatus != SONY2FUJI_STATUS_OK || kind == SONY2FUJI_FILE_KIND_UNKNOWN) {
        errorOut = formatOverlayStatus("Unsupported or unreadable photo", detectStatus);
        return false;
    }

    if (kind == SONY2FUJI_FILE_KIND_RASTER) {
        int32_t isHdr = 0;
        const sony2fuji_status loadStatus =
            sony2fuji_load_display_sdr_base(effectivePath.c_str(), 0u, &cachedRaster_, nullptr, nullptr, &isHdr);
        if (loadStatus != SONY2FUJI_STATUS_OK || cachedRaster_.data == nullptr) {
            sony2fuji_release_buffer(&cachedRaster_);
            cachedRaster_ = {};
            updateCachedRasterMetric();
            errorOut = formatOverlayStatus("Failed to decode raster image", loadStatus);
            return false;
        }
        loadedX3fMode_ = SONY2FUJI_X3F_LEGACY;
        loadedIsX3f_ = false;
        loadedIsHdr_ = isHdr != 0;
        loadedNativeWidth_ = cachedRaster_.width;
        loadedNativeHeight_ = cachedRaster_.height;
        updateCachedRasterMetric();
    } else {
        sony2fuji_x3f_mode x3fMode = SONY2FUJI_X3F_LEGACY;
        if (sony2fuji_x3f_default_mode(effectivePath.c_str(), &x3fMode) != SONY2FUJI_STATUS_OK) {
            x3fMode = SONY2FUJI_X3F_LEGACY;
        }
        loadedX3fMode_ = x3fMode;
        const QString qPath = QString::fromStdString(effectivePath);
        loadedIsX3f_ = (container == SONY2FUJI_FILE_CONTAINER_X3F) ||
                       qPath.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);

        sony2fuji_focus_point_info fp{};
        fp.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
        fp.struct_size = sizeof(fp);
        if (sony2fuji_inspect_raw_focus_point(effectivePath.c_str(), &fp) == SONY2FUJI_STATUS_OK &&
            fp.oriented_source_width > 0u && fp.oriented_source_height > 0u) {
            loadedNativeWidth_ = fp.oriented_source_width;
            loadedNativeHeight_ = fp.oriented_source_height;
        }
        updateCachedRasterMetric();
    }

    loadedKind_ = kind;
    loadedStamp_ = diskStamp;
    loadedPath_ = effectivePath;
    loadedPhotoEpoch_ = photoEpoch;
    return true;
}

void DevelopWorker::ensureRawLensInspected() {
    if (loadedLensInspected_ || session_ == nullptr || loadedKind_ != SONY2FUJI_FILE_KIND_RAW || loadedPath_.empty()) {
        return;
    }
    loadedLensInspected_ = true;
    sony2fuji_lens_report_v2 rep{};
    uint32_t count = 0u;
    const sony2fuji_status probeSt =
        sony2fuji_session_inspect_lens_v2(session_, loadedPath_.c_str(), &rep, nullptr, 0u, &count);
    if (probeSt != SONY2FUJI_STATUS_OK) {
        return;
    }
    std::vector<LensCandidateInfo> candidates;
    if (count > 0u && count <= 65536u) {
        std::vector<sony2fuji_lens_profile_v2> rawProfiles(count);
        uint32_t fetched = 0u;
        if (sony2fuji_session_inspect_lens_v2(
                session_, loadedPath_.c_str(), &rep, rawProfiles.data(), count, &fetched
            ) == SONY2FUJI_STATUS_OK) {
            const uint32_t limit = std::min(count, fetched);
            candidates.reserve(limit);
            for (uint32_t i = 0u; i < limit; ++i) {
                candidates.push_back(LensCandidateInfo::fromNative(rawProfiles[i]));
            }
        }
    }
    loadedInitialLensReport_ = LensReportInfo::fromNative(rep, std::move(candidates));
}

void DevelopWorker::processDetailRoiJob(const DevelopJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(job.paramEpoch, std::memory_order_release);
    activeOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
    overlayActive_.store(true, std::memory_order_release);
    struct Guard {
        std::atomic<bool>& flag;
        ~Guard() { flag.store(false, std::memory_order_release); }
    } guard{overlayActive_};

    if (isOverlaySuperseded(job.photoEpoch, job.paramEpoch, job.overlayEpoch)) {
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

    sony2fuji_viewport_roi roi{};
    roi.struct_size = sizeof(roi);
    roi.enabled = 1u;
    roi.norm_x0 = std::clamp(job.roiNormX0, 0.0, 0.9999);
    roi.norm_y0 = std::clamp(job.roiNormY0, 0.0, 0.9999);
    roi.norm_x1 = std::clamp(job.roiNormX1, roi.norm_x0 + 1e-4, 1.0);
    roi.norm_y1 = std::clamp(job.roiNormY1, roi.norm_y0 + 1e-4, 1.0);
    roi.max_output_long_edge = std::clamp(job.roiMaxLongEdge, 128u, 4096u);

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    opts.viewport_roi = &roi;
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
    sony2fuji_viewport_roi_result roiRes{};
    roiRes.struct_size = sizeof(roiRes);
    const sony2fuji_status st = sony2fuji_session_render_committed(session_, &opts, &outBuf, &roiRes);
    if (st != SONY2FUJI_STATUS_OK || outBuf.data == nullptr ||
        isOverlaySuperseded(job.photoEpoch, job.paramEpoch, job.overlayEpoch)) {
        sony2fuji_release_buffer(&outBuf);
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
        return;
    }
    // 核心按提交的色域渲染局部画面，和定稿画面相同；没有走局部路径时才是 Preview 固定的 sRGB。
    if (roiRes.active == 0u) {
        img = job.colorPipeline.transformPreviewSrgbToDisplay(std::move(img));
    } else if (job.colorPipeline.requiresGamutBackup()) {
        img = job.colorPipeline.transformToDisplay(std::move(img));
    }

    auto out = std::make_shared<DetailRoiFrame>();
    out->image = std::move(img);
    out->photoEpoch = job.photoEpoch;
    out->paramEpoch = job.paramEpoch;
    if (roiRes.active != 0u && roiRes.full_native_width > 0u && roiRes.full_native_height > 0u) {
        out->normX0 = static_cast<double>(roiRes.native_x0) / static_cast<double>(roiRes.full_native_width);
        out->normY0 = static_cast<double>(roiRes.native_y0) / static_cast<double>(roiRes.full_native_height);
        out->normX1 = static_cast<double>(roiRes.native_x1) / static_cast<double>(roiRes.full_native_width);
        out->normY1 = static_cast<double>(roiRes.native_y1) / static_cast<double>(roiRes.full_native_height);
        out->fullNativeWidth = roiRes.full_native_width;
        out->fullNativeHeight = roiRes.full_native_height;
    } else {
        out->normX0 = roi.norm_x0;
        out->normY0 = roi.norm_y0;
        out->normX1 = roi.norm_x1;
        out->normY1 = roi.norm_y1;
        out->fullNativeWidth = loadedNativeWidth_;
        out->fullNativeHeight = loadedNativeHeight_;
    }
    detailRoiCompletedCount_.fetch_add(1u, std::memory_order_release);
    if (onDetailRoi_) {
        onDetailRoi_(std::move(out));
    }
}

void DevelopWorker::processCaptureSharpeningMaskJob(const DevelopJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(job.paramEpoch, std::memory_order_release);
    activeOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
    overlayActive_.store(true, std::memory_order_release);
    struct Guard {
        std::atomic<bool>& flag;
        ~Guard() { flag.store(false, std::memory_order_release); }
    } guard{overlayActive_};

    if (isOverlaySuperseded(job.photoEpoch, job.paramEpoch, job.overlayEpoch)) {
        return;
    }

    bool adoptedWarm = false;
    QString err;
    if (!ensurePhotoLoaded(job.photoPath, job.photoEpoch, job.gpuMode, adoptedWarm, err) ||
        loadedKind_ != SONY2FUJI_FILE_KIND_RAW || loadedIsX3f_ ||
        !applyGpuMode(job.gpuMode, err)) {
        return;
    }
    if (commitJobParams(
            session_, commitTracker_, loadedKind_, loadedIsX3f_, loadedX3fMode_, job.params, job.editStateJson, job.ai, false
        ) != SONY2FUJI_STATUS_OK) {
        return;
    }

    sony2fuji_buffer outMask{};
    const uint32_t maxEdge = std::clamp(job.roiMaxLongEdge, 256u, 2048u);
    const sony2fuji_status st = sony2fuji_session_render_capture_sharpening_mask_preview(
        session_, loadedPath_.c_str(), 0.0f, 0.0f, 1.0f, 1.0f, maxEdge, &outMask
    );
    if (st != SONY2FUJI_STATUS_OK || outMask.data == nullptr ||
        isOverlaySuperseded(job.photoEpoch, job.paramEpoch, job.overlayEpoch)) {
        sony2fuji_release_buffer(&outMask);
        return;
    }

    QImage img = QImage(
        static_cast<const uchar*>(outMask.data),
        static_cast<int>(outMask.width),
        static_cast<int>(outMask.height),
        static_cast<qsizetype>(outMask.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
    sony2fuji_release_buffer(&outMask);
    if (img.isNull()) return;

    auto frame = std::make_shared<RenderedFrame>();
    frame->image = std::move(img);
    frame->photoEpoch = job.photoEpoch;
    frame->paramEpoch = job.paramEpoch;
    frame->overlayEpoch = job.overlayEpoch;
    frame->isMaskPreview = true;
    frame->isRaster = false;
    frame->isX3f = false;
    uint32_t maskW = 0u;
    uint32_t maskH = 0u;
    if (!job.params.geometry.computeOutputSize(loadedNativeWidth_, loadedNativeHeight_, maskW, maskH)) {
        maskW = loadedNativeWidth_ > 0u ? loadedNativeWidth_ : static_cast<uint32_t>(frame->image.width());
        maskH = loadedNativeHeight_ > 0u ? loadedNativeHeight_ : static_cast<uint32_t>(frame->image.height());
    }
    frame->nativeWidth = maskW;
    frame->nativeHeight = maskH;
    if (onFrame_) {
        onFrame_(std::move(frame));
    }
}

void DevelopWorker::processSharpenMaskJob(const DevelopJob& job) {
    activePhotoEpoch_.store(job.photoEpoch, std::memory_order_release);
    activeJobEpoch_.store(job.paramEpoch, std::memory_order_release);
    activeOverlayEpoch_.store(job.overlayEpoch, std::memory_order_release);
    overlayActive_.store(true, std::memory_order_release);
    struct Guard {
        std::atomic<bool>& flag;
        ~Guard() { flag.store(false, std::memory_order_release); }
    } guard{overlayActive_};

    if (isOverlaySuperseded(job.photoEpoch, job.paramEpoch, job.overlayEpoch)) {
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
    opts.long_edge = std::clamp(job.roiMaxLongEdge, 256u, 1280u);
    opts.preview_long_edge = opts.long_edge;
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

    sony2fuji_buffer srcBuf{};
    if (sony2fuji_session_render_committed(session_, &opts, &srcBuf, nullptr) != SONY2FUJI_STATUS_OK ||
        srcBuf.data == nullptr || isOverlaySuperseded(job.photoEpoch, job.paramEpoch, job.overlayEpoch)) {
        sony2fuji_release_buffer(&srcBuf);
        return;
    }

    sony2fuji_buffer maskBuf{};
    const sony2fuji_status maskSt = sony2fuji_render_sharpen_mask_preview(
        &srcBuf, job.sharpenMaskRadius, job.sharpenMasking, &maskBuf
    );
    sony2fuji_release_buffer(&srcBuf);
    if (maskSt != SONY2FUJI_STATUS_OK || maskBuf.data == nullptr ||
        isOverlaySuperseded(job.photoEpoch, job.paramEpoch, job.overlayEpoch)) {
        sony2fuji_release_buffer(&maskBuf);
        return;
    }

    QImage img = QImage(
        static_cast<const uchar*>(maskBuf.data),
        static_cast<int>(maskBuf.width),
        static_cast<int>(maskBuf.height),
        static_cast<qsizetype>(maskBuf.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
    sony2fuji_release_buffer(&maskBuf);
    if (img.isNull()) return;

    auto frame = std::make_shared<RenderedFrame>();
    frame->image = std::move(img);
    frame->photoEpoch = job.photoEpoch;
    frame->paramEpoch = job.paramEpoch;
    frame->overlayEpoch = job.overlayEpoch;
    frame->isMaskPreview = true;
    frame->isRaster = (loadedKind_ == SONY2FUJI_FILE_KIND_RASTER);
    frame->isX3f = loadedIsX3f_;
    uint32_t maskW = 0u;
    uint32_t maskH = 0u;
    if (!job.params.geometry.computeOutputSize(loadedNativeWidth_, loadedNativeHeight_, maskW, maskH)) {
        maskW = loadedNativeWidth_ > 0u ? loadedNativeWidth_ : static_cast<uint32_t>(frame->image.width());
        maskH = loadedNativeHeight_ > 0u ? loadedNativeHeight_ : static_cast<uint32_t>(frame->image.height());
    }
    frame->nativeWidth = maskW;
    frame->nativeHeight = maskH;
    if (onFrame_) {
        onFrame_(std::move(frame));
    }
}

void DevelopWorker::processPrefetchJob(const PrefetchJob& job) {
    if (urgentPending_.load(std::memory_order_acquire) != 0u || shuttingDown_.load(std::memory_order_acquire)) {
        prefetchCancelledCount_.fetch_add(1u, std::memory_order_release);
        return;
    }

    const DiskFileStamp stamp = readDiskFileStamp(job.photoPath);
    if (!stamp.valid) return;
    if (stamp.canonicalPath == loadedPath_) return;
    for (const auto& existing : warmStandby_) {
        if (existing.stamp == stamp && existing.gpuMode == job.gpuMode) {
            return;
        }
    }

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    if (sony2fuji_detect_file_kind(stamp.canonicalPath.c_str(), nullptr, nullptr, &kind, &container) != SONY2FUJI_STATUS_OK ||
        kind != SONY2FUJI_FILE_KIND_RAW) {
        return;
    }

    WarmSessionSlot slot{};
    slot.stamp = stamp;
    slot.kind = kind;
    slot.isX3f = (container == SONY2FUJI_FILE_CONTAINER_X3F) ||
                 QString::fromStdString(stamp.canonicalPath).endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);
    if (sony2fuji_x3f_default_mode(stamp.canonicalPath.c_str(), &slot.x3fMode) != SONY2FUJI_STATUS_OK) {
        slot.x3fMode = SONY2FUJI_X3F_LEGACY;
    }

    if (!createConfiguredSession(slot.session, slot.gpuMode)) {
        return;
    }
    if (slot.gpuMode != job.gpuMode) {
        sony2fuji_gpu_config gpu{};
        gpu.version = SONY2FUJI_GPU_CONFIG_VERSION;
        gpu.struct_size = sizeof(gpu);
        gpu.mode = job.gpuMode;
        if (sony2fuji_session_set_gpu_config(slot.session, &gpu) != SONY2FUJI_STATUS_OK) {
            destroyWarmSlot(slot);
            return;
        }
        slot.gpuMode = job.gpuMode;
    }

    if (commitJobParams(
            slot.session, slot.commitTracker, slot.kind, slot.isX3f, slot.x3fMode, job.params, job.editStateJson, {}, false
        ) != SONY2FUJI_STATUS_OK) {
        destroyWarmSlot(slot);
        return;
    }

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.input_type = SONY2FUJI_INPUT_RAW;
    opts.input_path = stamp.canonicalPath.c_str();
    opts.intent = SONY2FUJI_INTENT_FINAL;
    opts.output_target = SONY2FUJI_TARGET_BUFFER;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;
    if (job.previewLongEdge > 0u) {
        opts.size_mode = SONY2FUJI_SIZE_LIMIT_LONG_EDGE;
        opts.long_edge = job.previewLongEdge;
    } else {
        opts.size_mode = SONY2FUJI_SIZE_NATIVE;
    }

    sony2fuji_buffer outBuf{};
    const sony2fuji_status st = sony2fuji_session_render_committed(slot.session, &opts, &outBuf, nullptr);
    sony2fuji_release_buffer(&outBuf);
    if (st == SONY2FUJI_STATUS_CANCELLED || urgentPending_.load(std::memory_order_acquire) != 0u ||
        shuttingDown_.load(std::memory_order_acquire)) {
        destroyWarmSlot(slot);
        prefetchCancelledCount_.fetch_add(1u, std::memory_order_release);
        return;
    }
    if (st != SONY2FUJI_STATUS_OK) {
        destroyWarmSlot(slot);
        return;
    }

    float effTemp = 6500.0f;
    float effTint = 0.0f;
    if (sony2fuji_session_get_effective_raw_white_balance(slot.session, &effTemp, &effTint) == SONY2FUJI_STATUS_OK &&
        std::isfinite(effTemp) && std::isfinite(effTint)) {
        slot.hasAsShotWb = true;
        slot.asShotTemp = effTemp;
        slot.asShotTint = effTint;
    }
    sony2fuji_raw_source_info_v1 rawInfo{};
    rawInfo.version = SONY2FUJI_RAW_SOURCE_INFO_VERSION;
    rawInfo.struct_size = sizeof(rawInfo);
    if (sony2fuji_session_get_raw_source_info(slot.session, &rawInfo) == SONY2FUJI_STATUS_OK) {
        slot.rawCapabilities = rawInfo.capabilities;
        slot.hasRawCapabilities = true;
    }
    sony2fuji_focus_point_info fp{};
    fp.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
    fp.struct_size = sizeof(fp);
    if (sony2fuji_inspect_raw_focus_point(stamp.canonicalPath.c_str(), &fp) == SONY2FUJI_STATUS_OK &&
        fp.oriented_source_width > 0u && fp.oriented_source_height > 0u) {
        slot.nativeWidth = fp.oriented_source_width;
        slot.nativeHeight = fp.oriented_source_height;
    }

    for (auto it = warmStandby_.begin(); it != warmStandby_.end(); ) {
        if (it->stamp.canonicalPath == stamp.canonicalPath) {
            destroyWarmSlot(*it);
            it = warmStandby_.erase(it);
        } else {
            ++it;
        }
    }
    warmStandby_.push_front(std::move(slot));
    while (warmStandby_.size() > kMaxWarmStandbySessions) {
        destroyWarmSlot(warmStandby_.back());
        warmStandby_.pop_back();
    }
    updateCachedRasterMetric();
    prefetchCompletedCount_.fetch_add(1u, std::memory_order_release);
}

}  // namespace rawlab
