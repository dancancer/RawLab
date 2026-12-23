#include "DevelopWorker.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace rawlab {
namespace {

bool dmabufDisabledByEnv() noexcept {
    const char* raw = std::getenv("RAWLAB_DISABLE_DMABUF");
    return raw != nullptr && (raw[0] == '1' || raw[0] == 't' || raw[0] == 'T' || raw[0] == 'y' || raw[0] == 'Y');
}

uint32_t scaleEdgeHalfUp(uint32_t src, uint32_t num, uint32_t den) noexcept {
    if (src == 0u || num == 0u || den == 0u) return 0u;
    const uint64_t scaled = (static_cast<uint64_t>(src) * static_cast<uint64_t>(num) + static_cast<uint64_t>(den / 2u)) /
                            static_cast<uint64_t>(den);
    return static_cast<uint32_t>(std::max<uint64_t>(1ull, scaled));
}

bool isExportUnsupportedError(const char* gpuErr) noexcept {
    if (gpuErr == nullptr || *gpuErr == '\0') return false;
    return std::strstr(gpuErr, "EGL_MESA_image_dma_buf_export") != nullptr ||
           std::strstr(gpuErr, "eglExportDMABUFImage") != nullptr ||
           std::strstr(gpuErr, "DMA-BUF export") != nullptr;
}

bool isDmabufImportFailureError(const char* gpuErr) noexcept {
    if (gpuErr == nullptr || *gpuErr == '\0') return false;
    return std::strstr(gpuErr, "EGL_LINUX_DMA_BUF_EXT") != nullptr ||
           std::strstr(gpuErr, "Invalid Linux DMA-BUF") != nullptr ||
           std::strstr(gpuErr, "FBO attachment incomplete") != nullptr ||
           std::strstr(gpuErr, "EGL_EXT_image_dma_buf_import") != nullptr ||
           std::strstr(gpuErr, "glEGLImageTargetTexture2DOES") != nullptr ||
           std::strstr(gpuErr, "eglCreateImageKHR") != nullptr;
}

bool isNonExportSurfaceSkipError(const char* gpuErr) noexcept {
    if (gpuErr == nullptr || *gpuErr == '\0') return false;
    return std::strstr(gpuErr, "dimensions do not match") != nullptr ||
           std::strstr(gpuErr, "exceeds resident SSBO") != nullptr ||
           std::strstr(gpuErr, "memory budget") != nullptr ||
           std::strstr(gpuErr, "exceed GLES max texture size") != nullptr ||
           std::strstr(gpuErr, "exceeds GLES viewport") != nullptr ||
           std::strstr(gpuErr, "LUT requires CPU") != nullptr;
}

void resetImageStatsRequest(sony2fuji_image_stats_result_v1& stats, bool wantClip) noexcept {
    sony2fuji_release_buffer(&stats.clipping_mask);
    stats = {};
    stats.version = SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION;
    stats.struct_size = sizeof(stats);
    stats.flags = static_cast<uint32_t>(SONY2FUJI_STATS_HISTOGRAM) |
                  (wantClip ? static_cast<uint32_t>(SONY2FUJI_STATS_CLIPPING) : 0u);
}

sony2fuji_status tryExportDmabufFrame(
    sony2fuji_session* session,
    const sony2fuji_render_options_v1& surfOpts,
    uint32_t targetW,
    uint32_t targetH,
    bool viewportHasModifiers,
    sony2fuji_image_stats_result_v1& stats,
    std::shared_ptr<LinuxDmabufFrameBuffer>& outBuf
) {
    LinuxDmabufExportSlot slot{};
    sony2fuji_gpu_surface_desc_v1 expDesc{};
    expDesc.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    expDesc.struct_size = sizeof(expDesc);
    expDesc.surface_kind = SONY2FUJI_GPU_SURFACE_LINUX_DMABUF;
    expDesc.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    expDesc.width = targetW;
    expDesc.height = targetH;
    expDesc.stride_bytes = targetW * 4u;
    expDesc.flags = kLinuxDmabufFlagExport;
    expDesc.native_handle = &slot;

    const sony2fuji_status st = sony2fuji_session_render_surface_committed(session, &surfOpts, &expDesc, &stats, nullptr);
    if (st == SONY2FUJI_STATUS_OK && slot.fd >= 0 && slot.strideBytes >= targetW * 4u) {
        const bool hasExplicitMod = (slot.drmModifier != kDrmFormatModInvalid);
        if (!viewportHasModifiers && hasExplicitMod && slot.drmModifier != kDrmFormatModLinear) {
            ::close(slot.fd);
            return SONY2FUJI_STATUS_UNSUPPORTED;
        }
        auto buf = std::make_shared<LinuxDmabufFrameBuffer>();
        buf->fd = slot.fd;
        buf->width = targetW;
        buf->height = targetH;
        buf->strideBytes = slot.strideBytes;
        buf->offsetBytes = slot.offsetBytes;
        buf->pixelFormat = SONY2FUJI_PIXEL_RGBA8;
        buf->drmFourcc = slot.drmFourcc != 0u ? slot.drmFourcc : kDrmFormatAbgr8888;
        buf->drmModifier = slot.drmModifier;
        buf->hasExplicitModifier = hasExplicitMod;
        buf->isLinearMappable = (hasExplicitMod && slot.drmModifier == kDrmFormatModLinear);
        buf->exportedFromGpu = true;
        outBuf = std::move(buf);
        return SONY2FUJI_STATUS_OK;
    }
    if (slot.fd >= 0) ::close(slot.fd);
    return (st == SONY2FUJI_STATUS_OK) ? SONY2FUJI_STATUS_UNSUPPORTED : st;
}

sony2fuji_status renderIntoPooledDmabuf(
    sony2fuji_session* session,
    const sony2fuji_render_options_v1& surfOpts,
    const std::shared_ptr<LinuxDmabufFrameBuffer>& pooled,
    sony2fuji_image_stats_result_v1& stats
) {
    sony2fuji_gpu_surface_desc_v1 impDesc{};
    impDesc.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    impDesc.struct_size = sizeof(impDesc);
    impDesc.surface_kind = SONY2FUJI_GPU_SURFACE_LINUX_DMABUF;
    impDesc.pixel_format = pooled->pixelFormat;
    impDesc.width = pooled->width;
    impDesc.height = pooled->height;
    impDesc.stride_bytes = pooled->strideBytes;
    impDesc.resource_offset = pooled->offsetBytes;
    impDesc.native_handle = &pooled->fd;
    if (pooled->hasExplicitModifier) {
        impDesc.flags = kLinuxDmabufFlagModifier;
        impDesc.adapter_luid_low = static_cast<uint32_t>(pooled->drmModifier & 0xffffffffull);
        impDesc.adapter_luid_high = static_cast<int32_t>(static_cast<uint32_t>(pooled->drmModifier >> 32u));
    }
    return sony2fuji_session_render_surface_committed(session, &surfOpts, &impDesc, &stats, nullptr);
}

void populateDmabufFrameStats(
    RenderedFrame& frame,
    const sony2fuji_image_stats_result_v1& stats,
    bool wantClip
) {
    frame.totalPixels = frame.dmabuf->width * frame.dmabuf->height;
    std::memcpy(frame.rgbBins.data(), stats.bins, sizeof(stats.bins));
    frame.shadowClipPixels = stats.shadows;
    frame.highlightClipPixels = stats.highlights;
    frame.hasHistogram = frame.totalPixels > 0u;
    if (wantClip && stats.clipping_computed != 0u && stats.clipping_mask.data != nullptr &&
        stats.clipping_mask.width > 0u && stats.clipping_mask.height > 0u) {
        frame.clippingMaskImage = QImage(
            static_cast<const uchar*>(stats.clipping_mask.data),
            static_cast<int>(stats.clipping_mask.width),
            static_cast<int>(stats.clipping_mask.height),
            static_cast<qsizetype>(stats.clipping_mask.stride_bytes),
            QImage::Format_RGBA8888
        ).copy();
        frame.hasClippingMask = !frame.clippingMaskImage.isNull();
    }
}

}  // namespace

QImage RenderedFrame::resolveCpuImage() const {
    if (!image.isNull()) return image;
    if (dmabuf && dmabuf->isValid()) return dmabuf->readbackToQImage();
    return {};
}

void DevelopWorker::setViewportDmabufCaps(const DmabufContextCaps& caps) {
    viewportAcceptsDmabuf_.store(caps.canImport, std::memory_order_release);
    viewportHasModifiers_.store(caps.hasModifiers, std::memory_order_release);
    dmabufPool_.configureTargetDevice(caps.drmRenderNode, caps.isSoftwareGl);
    gpuExportUnsupported_.store(false, std::memory_order_release);
}

bool DevelopWorker::dmabufSurfaceSupported(sony2fuji_gpu_mode mode) const noexcept {
    if (mode == SONY2FUJI_GPU_OFF || dmabufDisabledByEnv()) return false;
    sony2fuji_gpu_surface_caps_v1 caps{};
    caps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    caps.struct_size = sizeof(caps);
    if (sony2fuji_gpu_query_surface_caps(static_cast<uint32_t>(mode), &caps) != SONY2FUJI_STATUS_OK) {
        return false;
    }
    return (caps.supported_surface_kinds & (1u << static_cast<uint32_t>(SONY2FUJI_GPU_SURFACE_LINUX_DMABUF))) != 0u;
}

uint64_t DevelopWorker::computeSurfaceSizeKey(
    const DevelopJob& job,
    bool forceInteractiveStage
) const noexcept {
    uint64_t h = 14695981039346656037ull;
    auto mix = [&h](const void* data, size_t len) noexcept {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0u; i < len; ++i) {
            h ^= static_cast<uint64_t>(bytes[i]);
            h *= 1099511628211ull;
        }
    };
    const uint8_t sep = 0xffu;
    mix(loadedStamp_.canonicalPath.data(), loadedStamp_.canonicalPath.size());
    mix(&sep, sizeof(sep));
    mix(&loadedStamp_.size, sizeof(loadedStamp_.size));
    mix(&loadedStamp_.mtimeSec, sizeof(loadedStamp_.mtimeSec));
    mix(&loadedStamp_.mtimeNsec, sizeof(loadedStamp_.mtimeNsec));
    mix(&loadedStamp_.inode, sizeof(loadedStamp_.inode));
    mix(job.photoPath.data(), job.photoPath.size());
    mix(&sep, sizeof(sep));
    if (!job.editStateJson.empty()) {
        mix(job.editStateJson.data(), job.editStateJson.size());
        mix(&sep, sizeof(sep));
    }

    const auto& g = job.params.geometry;
    mix(&g.cropX, sizeof(g.cropX));
    mix(&g.cropY, sizeof(g.cropY));
    mix(&g.cropWidth, sizeof(g.cropWidth));
    mix(&g.cropHeight, sizeof(g.cropHeight));
    mix(&g.straightenDegrees, sizeof(g.straightenDegrees));
    mix(&g.quarterTurns, sizeof(g.quarterTurns));
    mix(&g.flipHorizontal, sizeof(g.flipHorizontal));
    mix(&g.flipVertical, sizeof(g.flipVertical));
    mix(&g.perspectiveVertical, sizeof(g.perspectiveVertical));
    mix(&g.perspectiveHorizontal, sizeof(g.perspectiveHorizontal));

    const auto& lc = job.params.lensCorrection;
    mix(&lc.distortion, sizeof(lc.distortion));
    mix(&lc.tca, sizeof(lc.tca));
    mix(&lc.vignetting, sizeof(lc.vignetting));
    mix(&lc.autoCrop, sizeof(lc.autoCrop));
    mix(&lc.manual, sizeof(lc.manual));
    mix(lc.profileId.data(), lc.profileId.size());

    const uint32_t edge = job.previewLongEdge;
    const uint8_t interactive = (forceInteractiveStage || job.interactive) ? 1u : 0u;
    const uint32_t x3f = job.params.x3fMode;
    const uint32_t procVer = job.params.processingVersion;
    const uint8_t uncropped = job.isUncroppedFramingPreview ? 1u : 0u;
    mix(&edge, sizeof(edge));
    mix(&interactive, sizeof(interactive));
    mix(&x3f, sizeof(x3f));
    mix(&procVer, sizeof(procVer));
    mix(&uncropped, sizeof(uncropped));
    if (interactive != 0u) {
        const uint8_t csEn = job.params.captureSharpening.enabled ? 1u : 0u;
        const uint8_t fxDef = job.params.effects.isDefault() ? 1u : 0u;
        const uint8_t wavEn = job.params.waveletDenoise.enabled ? 1u : 0u;
        const uint8_t shpPos = (job.params.sharpening > 0.0f) ? 1u : 0u;
        mix(&job.params.rawNoiseReduction, sizeof(job.params.rawNoiseReduction));
        mix(&job.params.chromaDenoise, sizeof(job.params.chromaDenoise));
        mix(&job.params.exposureMode, sizeof(job.params.exposureMode));
        mix(&job.params.wbMode, sizeof(job.params.wbMode));
        mix(&csEn, sizeof(csEn));
        mix(&fxDef, sizeof(fxDef));
        mix(&wavEn, sizeof(wavEn));
        mix(&shpPos, sizeof(shpPos));
    }
    return h;
}

void DevelopWorker::recordSurfaceSize(uint64_t key, uint32_t width, uint32_t height) {
    if (width == 0u || height == 0u) return;
    if (surfaceSizeCache_.size() >= 32u) {
        surfaceSizeCache_.clear();
    }
    surfaceSizeCache_[key] = std::make_pair(width, height);
}

bool DevelopWorker::predictTargetSurfaceSize(
    const DevelopJob& job,
    bool forceInteractiveStage,
    uint64_t key,
    uint32_t& outW,
    uint32_t& outH
) const {
    if (const auto it = surfaceSizeCache_.find(key); it != surfaceSizeCache_.end()) {
        outW = it->second.first;
        outH = it->second.second;
        return outW > 0u && outH > 0u;
    }

    if (!job.editStateJson.empty()) {
        return false;
    }
    if ((forceInteractiveStage || job.interactive) && loadedKind_ == SONY2FUJI_FILE_KIND_RAW) {
        return false;
    }

    uint32_t srcW = 0u;
    uint32_t srcH = 0u;
    if (loadedKind_ == SONY2FUJI_FILE_KIND_RASTER && cachedRaster_.width > 0u && cachedRaster_.height > 0u) {
        srcW = cachedRaster_.width;
        srcH = cachedRaster_.height;
    } else if (loadedNativeWidth_ > 0u && loadedNativeHeight_ > 0u) {
        srcW = loadedNativeWidth_;
        srcH = loadedNativeHeight_;
    } else {
        return false;
    }

    if (job.params.lensCorrection.hasProfileSettings() && job.params.lensCorrection.autoCrop) {
        return false;
    }

    uint32_t geomW = srcW;
    uint32_t geomH = srcH;
    if (!job.params.geometry.computeOutputSize(srcW, srcH, geomW, geomH) || geomW == 0u || geomH == 0u) {
        return false;
    }

    const uint32_t longEdge = job.previewLongEdge;
    if (longEdge > 0u) {
        const uint32_t maxDim = std::max(geomW, geomH);
        if (maxDim > longEdge) {
            outW = scaleEdgeHalfUp(geomW, longEdge, maxDim);
            outH = scaleEdgeHalfUp(geomH, longEdge, maxDim);
            return outW > 0u && outH > 0u;
        }
    }
    (void)forceInteractiveStage;
    outW = geomW;
    outH = geomH;
    return outW > 0u && outH > 0u;
}

DevelopWorker::DmabufPassOutcome DevelopWorker::tryRenderDmabufSurfacePass(
    const DevelopJob& job,
    const sony2fuji_render_options_v1& baseOpts,
    bool forceInteractiveStage,
    bool wantClip,
    std::shared_ptr<RenderedFrame>& outFrame
) {
    if (job.gpuMode == SONY2FUJI_GPU_OFF) return DmabufPassOutcome::FallbackToBuffer;
    const bool enabled = viewportAcceptsDmabuf_.load(std::memory_order_acquire) ||
                         forceDmabufForTest_.load(std::memory_order_acquire);
    if (!enabled || !dmabufSurfaceSupported(job.gpuMode)) {
        return DmabufPassOutcome::FallbackToBuffer;
    }

    const bool previewIntent = (baseOpts.intent == SONY2FUJI_INTENT_PREVIEW);
    const bool needsCpuColorTransform = previewIntent
        ? job.colorPipeline.requiresPreviewSrgbTransform()
        : job.colorPipeline.requiresGamutBackup();
    if (needsCpuColorTransform) {
        return DmabufPassOutcome::FallbackToBuffer;
    }

    const uint64_t sizeKey = computeSurfaceSizeKey(job, forceInteractiveStage);
    uint32_t targetW = 0u;
    uint32_t targetH = 0u;
    if (!predictTargetSurfaceSize(job, forceInteractiveStage, sizeKey, targetW, targetH)) {
        return DmabufPassOutcome::FallbackToBuffer;
    }

    sony2fuji_render_options_v1 surfOpts = baseOpts;
    surfOpts.output_target = SONY2FUJI_TARGET_GPU_SURFACE;
    surfOpts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    sony2fuji_image_stats_result_v1 stats{};
    resetImageStatsRequest(stats, wantClip);
    struct StatsGuard {
        sony2fuji_image_stats_result_v1* s = nullptr;
        ~StatsGuard() { if (s) sony2fuji_release_buffer(&s->clipping_mask); }
    } statsGuard{&stats};

    std::shared_ptr<LinuxDmabufFrameBuffer> dmabuf;
    sony2fuji_status st = SONY2FUJI_STATUS_UNSUPPORTED;
    bool exportAttemptedAndFailed = false;
    bool skipPooledImport = false;
    const bool vpHasMods = viewportHasModifiers_.load(std::memory_order_acquire) ||
                           forceDmabufForTest_.load(std::memory_order_acquire);

    if (!gpuExportUnsupported_.load(std::memory_order_acquire)) {
        st = tryExportDmabufFrame(session_, surfOpts, targetW, targetH, vpHasMods, stats, dmabuf);
        if (st == SONY2FUJI_STATUS_CANCELLED) return DmabufPassOutcome::Cancelled;
        if (st != SONY2FUJI_STATUS_OK) {
            exportAttemptedAndFailed = true;
            const char* expErr = sony2fuji_session_get_gpu_error(session_);
            if (isExportUnsupportedError(expErr)) {
                gpuExportUnsupported_.store(true, std::memory_order_release);
            } else if (isNonExportSurfaceSkipError(expErr)) {
                skipPooledImport = true;
            }
            resetImageStatsRequest(stats, wantClip);
        }
    }

    if (!dmabuf && !skipPooledImport) {
        auto pooled = dmabufPool_.acquire(targetW, targetH, SONY2FUJI_PIXEL_RGBA8);
        if (!pooled || !pooled->isValid()) return DmabufPassOutcome::FallbackToBuffer;
        const bool isGbmBacked = !pooled->exportedFromGpu && pooled->backingOwner != nullptr;
        st = renderIntoPooledDmabuf(session_, surfOpts, pooled, stats);
        if (st != SONY2FUJI_STATUS_OK && st != SONY2FUJI_STATUS_CANCELLED && isGbmBacked &&
            isDmabufImportFailureError(sony2fuji_session_get_gpu_error(session_))) {
            dmabufPool_.disableGbm();
            resetImageStatsRequest(stats, wantClip);
            auto memfdBuf = dmabufPool_.acquire(targetW, targetH, SONY2FUJI_PIXEL_RGBA8);
            if (memfdBuf && memfdBuf->isValid()) {
                st = renderIntoPooledDmabuf(session_, surfOpts, memfdBuf, stats);
                if (st == SONY2FUJI_STATUS_OK) pooled = std::move(memfdBuf);
            }
        }
        if (st == SONY2FUJI_STATUS_OK) {
            dmabuf = std::move(pooled);
            if (exportAttemptedAndFailed) {
                gpuExportUnsupported_.store(true, std::memory_order_release);
            }
        }
    }

    if (st == SONY2FUJI_STATUS_CANCELLED) return DmabufPassOutcome::Cancelled;
    if (st != SONY2FUJI_STATUS_OK || !dmabuf || !dmabuf->isValid()) {
        surfaceSizeCache_.erase(sizeKey);
        return DmabufPassOutcome::FallbackToBuffer;
    }

    recordSurfaceSize(sizeKey, dmabuf->width, dmabuf->height);
    auto frame = std::make_shared<RenderedFrame>();
    frame->dmabuf = std::move(dmabuf);
    populateDmabufFrameStats(*frame, stats, wantClip);
    zeroCopyFrameCount_.fetch_add(1u, std::memory_order_release);
    outFrame = std::move(frame);
    return DmabufPassOutcome::Rendered;
}

std::shared_ptr<RenderedFrame> DevelopWorker::buildHostRenderedFrame(
    const DevelopJob& job,
    sony2fuji_buffer& outBuf,
    bool isStage1Pass,
    bool previewIntent,
    bool wantClip
) {
    auto frame = std::make_shared<RenderedFrame>();
    recordSurfaceSize(computeSurfaceSizeKey(job, isStage1Pass), outBuf.width, outBuf.height);
    hostBufferFrameCount_.fetch_add(1u, std::memory_order_release);

    sony2fuji_buffer clipBuf{};
    if (sony2fuji_analyze_image(
            &outBuf,
            SONY2FUJI_GPU_AUTO,
            frame->rgbBins.data(),
            &frame->shadowClipPixels,
            &frame->highlightClipPixels,
            wantClip ? &clipBuf : nullptr
        ) == SONY2FUJI_STATUS_OK) {
        frame->totalPixels = outBuf.width * outBuf.height;
        frame->hasHistogram = frame->totalPixels > 0u;
        if (wantClip && clipBuf.data != nullptr && clipBuf.width > 0u && clipBuf.height > 0u) {
            frame->clippingMaskImage = QImage(
                static_cast<const uchar*>(clipBuf.data),
                static_cast<int>(clipBuf.width),
                static_cast<int>(clipBuf.height),
                static_cast<qsizetype>(clipBuf.stride_bytes),
                QImage::Format_RGBA8888
            ).copy();
            frame->hasClippingMask = !frame->clippingMaskImage.isNull();
        }
    }
    sony2fuji_release_buffer(&clipBuf);

    QImage copied = QImage(
        static_cast<const uchar*>(outBuf.data),
        static_cast<int>(outBuf.width),
        static_cast<int>(outBuf.height),
        static_cast<qsizetype>(outBuf.stride_bytes),
        QImage::Format_RGBA8888
    ).copy();
    sony2fuji_release_buffer(&outBuf);
    if (copied.isNull()) return nullptr;

    if (previewIntent) {
        if (job.colorPipeline.requiresPreviewSrgbTransform()) {
            frame->gamutImage = copied;
            copied = job.colorPipeline.transformPreviewSrgbToDisplay(std::move(copied));
        }
    } else if (job.colorPipeline.requiresGamutBackup()) {
        frame->gamutImage = copied;
        copied = job.colorPipeline.transformToDisplay(std::move(copied));
    }

    frame->image = std::move(copied);
    return frame;
}

}  // namespace rawlab
