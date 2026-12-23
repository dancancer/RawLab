#include "DesktopChromeStrings.h"
#include "DevelopController.h"
#include "Generated/Strings.g.h"
#include "../Workspace/ThumbnailCache.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLocale>
#include <QMetaObject>
#include <QPointer>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace rawlab {

QString DevelopController::trKey(const QString& key) const {
    const std::string utf8Key = key.toUtf8().toStdString();
    QString localeName = QLocale().name();
    if (localeName.isEmpty() || localeName == QStringLiteral("C")) {
        localeName = QLocale::system().name();
    }
    const auto locale = rawlab::generated::localeFromCode(localeName.toStdString());
    const std::string_view translated = rawlab::generated::translate(utf8Key, locale);
    if (locale != rawlab::generated::Locale::ZhHans && translated == utf8Key) {
        const size_t idx = static_cast<size_t>(locale);
        for (const auto& entry : kDesktopChromeFallback) {
            if (entry.zh == utf8Key && idx < entry.text.size()) {
                const std::string_view loc = entry.text[idx];
                return QString::fromUtf8(loc.data(), static_cast<qsizetype>(loc.size()));
            }
        }
    }
    return QString::fromUtf8(translated.data(), static_cast<qsizetype>(translated.size()));
}

void DevelopController::setDataDir(const QString& dirPath) {
    (void)editStore_.drainPendingSaves(5000);
    editStore_.setDataDir(dirPath);
    reloadCaptureSharpeningDefaults();
    workspaceModel_.setDataDir(editStore_.dataDir());
    workspaceModel_.loadWorkspace();
    syncFolderViewFieldsFromWorkspace();
    if (storeWatcher_) {
        storeWatcher_->setDataDir(editStore_.dataDir());
    }
    if (workflow_) {
        workflow_->setDataDir(editStore_.dataDir());
        workflow_->onFolderChanged();
    }
    emit persistenceChanged();
    emit folderChanged();
}

void DevelopController::scheduleSave(bool interactive) {
    if (!hasPhoto_ || currentPath_.isEmpty()) {
        return;
    }
    dirtySave_ = true;
    ++editGeneration_;
    if (!interactive && autoSaveTimerEnabled_ && !externalReloadBannerVisible_) {
        saveTimer_.start();
    }
}

void DevelopController::enqueueAsyncSaveCurrent() {
    saveTimer_.stop();
    if (!dirtySave_ || !hasPhoto_ || currentPath_.isEmpty() || externalReloadBannerVisible_) {
        return;
    }
    const QString pathSnapshot = currentPath_;
    const DarkroomState stateSnapshot = state_;
    const bool rasterSnapshot = isRasterPhoto_;
    const uint64_t savedPhotoEpoch = photoEpoch_;
    const uint64_t savedGen = editGeneration_;
    QPointer<DevelopController> self(this);
    editStore_.enqueueSaveAsync(
        pathSnapshot,
        stateSnapshot,
        rasterSnapshot,
        [self, savedPhotoEpoch, savedGen, stateSnapshot](
            uint64_t epoch,
            const QString& savedPath,
            bool ok,
            bool skipped,
            const EditWriteStamp& writeStamp,
            const QString& err
        ) {
            if (auto* app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [self, epoch, savedPath, ok, skipped, writeStamp, err, savedPhotoEpoch, savedGen, stateSnapshot] {
                        if (self) {
                            self->handleAsyncSaveCompleted(
                                epoch, savedPath, ok, skipped, writeStamp, err, savedPhotoEpoch, savedGen, stateSnapshot
                            );
                        }
                    },
                    Qt::QueuedConnection
                );
            }
        },
        openBaselineCaptureSharpening_
    );
}

void DevelopController::handleAsyncSaveCompleted(
    uint64_t /*epoch*/,
    const QString& photoPath,
    bool ok,
    bool skipped,
    const EditWriteStamp& writeStamp,
    const QString& error,
    uint64_t savedPhotoEpoch,
    uint64_t savedGeneration,
    const DarkroomState& stateSnapshot
) {
    if (ok && !skipped && writeStamp.valid && storeWatcher_) {
        storeWatcher_->recordSelfWriteStamp(writeStamp.editsNotifySeq, writeStamp.editsJsonSha256);
    }
    if (!skipped &&
        savedPhotoEpoch == photoEpoch_ &&
        photoPath == currentPath_ &&
        savedGeneration >= lastCommittedGeneration_) {
        if (ok) {
            lastCommittedState_ = stateSnapshot;
            lastCommittedGeneration_ = savedGeneration;
            if (savedGeneration == editGeneration_) {
                dirtySave_ = false;
                saveStatusText_ = trKey(QStringLiteral("已保存"));
            }
            if (!exporting_ && !exportStatusMessage_.isEmpty()) {
                exportStatusMessage_.clear();
                emit exportStateChanged();
            }
            ThumbnailCache::shared().invalidatePhoto(photoPath);
            if (workspaceModel_.bumpPhotoRevision(photoPath)) {
                syncFolderViewFieldsFromWorkspace();
                if (workflow_) workflow_->onFolderChanged();
                emit folderChanged();
            }
        } else if (!error.isEmpty()) {
            saveStatusText_ = error;
        }
        emit persistenceChanged();
    }
    if (deferredExternalEditsCheck_ && editStore_.inFlightSaveCount() == 0u) {
        evaluateExternalEditsChange();
    }
}

bool DevelopController::flushPendingSave() {
    return flushPendingSaveInternal(true);
}

bool DevelopController::flushPendingSaveInternal(bool emitSignals) {
    saveTimer_.stop();
    (void)editStore_.drainPendingSaves(5000);
    if (!dirtySave_ || !hasPhoto_ || currentPath_.isEmpty()) {
        return true;
    }
    (void)editStore_.bumpPhotoSaveEpoch(currentPath_);
    const DarkroomState stateSnapshot = state_;
    QString err;
    EditWriteStamp writeStamp{};
    const bool ok = editStore_.savePhotoEdit(
        currentPath_, stateSnapshot, isRasterPhoto_, &err, &writeStamp, openBaselineCaptureSharpening_
    );
    dirtySave_ = !ok;
    if (ok && writeStamp.valid && storeWatcher_) {
        storeWatcher_->recordSelfWriteStamp(writeStamp.editsNotifySeq, writeStamp.editsJsonSha256);
    }
    if (ok) {
        lastCommittedState_ = stateSnapshot;
        lastCommittedGeneration_ = editGeneration_;
        saveStatusText_ = trKey(QStringLiteral("已保存"));
        if (!exporting_ && !exportStatusMessage_.isEmpty()) {
            exportStatusMessage_.clear();
            if (emitSignals) emit exportStateChanged();
        }
        ThumbnailCache::shared().invalidatePhoto(currentPath_);
        if (workspaceModel_.bumpPhotoRevision(currentPath_)) {
            syncFolderViewFieldsFromWorkspace();
            if (emitSignals) {
                if (workflow_) workflow_->onFolderChanged();
                emit folderChanged();
            }
        }
    } else if (!err.isEmpty()) {
        saveStatusText_ = err;
    }
    if (emitSignals) {
        emit persistenceChanged();
    }
    if (emitSignals && deferredExternalEditsCheck_ && editStore_.inFlightSaveCount() == 0u) {
        evaluateExternalEditsChange();
    }
    return ok;
}

QVariantMap DevelopController::estimateJpegSize(int quality, int colorSpace, int longEdge) const {
    QVariantMap out;
    uint32_t nw = 0u;
    uint32_t nh = 0u;
    if (!postGeometryNativeSize(nw, nh)) {
        out.insert(QStringLiteral("valid"), false);
        out.insert(QStringLiteral("formattedText"), QStringLiteral("—"));
        return out;
    }

    sony2fuji_jpeg_size_estimate_config_v1 cfg{};
    cfg.version = SONY2FUJI_JPEG_SIZE_ESTIMATE_CONFIG_V1_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.native_width = nw;
    cfg.native_height = nh;
    cfg.long_edge = static_cast<uint32_t>(std::clamp(longEdge, 0, 65500));
    cfg.jpeg_quality = static_cast<uint32_t>(std::clamp(quality, 1, 100));
    cfg.color_space = static_cast<uint32_t>(std::clamp(colorSpace, 0, 3));
    cfg.codec = SONY2FUJI_ESTIMATE_SDR_JPEG;

    sony2fuji_buffer previewBuf{};
    const sony2fuji_buffer* previewPtr = nullptr;
    QImage rgba;
    if (latestEditedFrame_ && !latestEditedFrame_->image.isNull()) {
        rgba = latestEditedFrame_->image;
        if (rgba.format() != QImage::Format_RGBA8888) {
            rgba = rgba.convertToFormat(QImage::Format_RGBA8888);
        }
        previewBuf.data = const_cast<uchar*>(rgba.constBits());
        previewBuf.size_bytes = static_cast<size_t>(rgba.sizeInBytes());
        previewBuf.width = static_cast<uint32_t>(rgba.width());
        previewBuf.height = static_cast<uint32_t>(rgba.height());
        previewBuf.stride_bytes = static_cast<uint32_t>(rgba.bytesPerLine());
        previewBuf.pixel_format = SONY2FUJI_PIXEL_RGBA8;
        previewPtr = &previewBuf;
    }

    sony2fuji_jpeg_size_estimate_result_v1 res{};
    res.version = SONY2FUJI_JPEG_SIZE_ESTIMATE_RESULT_V1_VERSION;
    res.struct_size = sizeof(res);
    if (sony2fuji_estimate_jpeg_file_size(previewPtr, &cfg, &res) != SONY2FUJI_STATUS_OK) {
        out.insert(QStringLiteral("valid"), false);
        out.insert(QStringLiteral("formattedText"), QStringLiteral("—"));
        return out;
    }

    auto formatBytes = [](uint64_t bytes) -> QString {
        if (bytes >= 1024u * 1024u) {
            return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 2);
        }
        return QStringLiteral("%1 KB").arg(std::max<uint64_t>(1u, bytes / 1024u));
    };

    out.insert(QStringLiteral("valid"), true);
    out.insert(QStringLiteral("estimatedBytes"), static_cast<qulonglong>(res.estimated_bytes));
    out.insert(QStringLiteral("minBytes"), static_cast<qulonglong>(res.min_bytes));
    out.insert(QStringLiteral("maxBytes"), static_cast<qulonglong>(res.max_bytes));
    out.insert(QStringLiteral("outputWidth"), static_cast<int>(res.output_width));
    out.insert(QStringLiteral("outputHeight"), static_cast<int>(res.output_height));
    out.insert(
        QStringLiteral("formattedText"),
        QStringLiteral("~ %1 (%2 × %3)").arg(formatBytes(res.estimated_bytes)).arg(res.output_width).arg(res.output_height)
    );
    return out;
}

QString DevelopController::defaultExportPath(int format) const {
    if (currentPath_.isEmpty()) {
        return {};
    }
    const QFileInfo fi(currentPath_);
    const QString ext = (format == static_cast<int>(ExportOptions::Format::Tiff16))
        ? QStringLiteral("tif")
        : QStringLiteral("jpg");
    return QDir(fi.absolutePath()).filePath(QStringLiteral("%1_export.%2").arg(fi.completeBaseName(), ext));
}

void DevelopController::startExport(
    const QString& outputPath,
    int format,
    int colorSpace,
    int jpegQuality,
    int tiffCompression,
    int longEdge,
    int outputSharpening,
    bool includeLocation,
    bool includeSerials
) {
    if (!hasPhoto_ || currentPath_.isEmpty() || !worker_) {
        emit exportFinished(false, outputPath, QStringLiteral("No photo loaded"));
        return;
    }
    const QString cleanOut = outputPath.trimmed();
    if (cleanOut.isEmpty()) {
        emit exportFinished(false, cleanOut, QStringLiteral("Output path is empty"));
        return;
    }

    exitCropToolInternal(true);
    (void)flushPendingSave();
    QDir().mkpath(QFileInfo(cleanOut).absolutePath());

    ExportOptions opts{};
    opts.format = (format == static_cast<int>(ExportOptions::Format::Tiff16))
        ? ExportOptions::Format::Tiff16
        : ExportOptions::Format::Jpeg;
    opts.colorSpace = static_cast<uint32_t>(std::clamp(colorSpace, 0, 3));
    opts.jpegQuality = static_cast<uint32_t>(std::clamp(jpegQuality, 1, 100));
    opts.tiffCompression = (tiffCompression == static_cast<int>(SONY2FUJI_TIFF_COMPRESSION_LZW))
        ? static_cast<uint32_t>(SONY2FUJI_TIFF_COMPRESSION_LZW)
        : static_cast<uint32_t>(SONY2FUJI_TIFF_COMPRESSION_DEFLATE);
    opts.longEdge = static_cast<uint32_t>(std::clamp(longEdge, 0, 65500));
    opts.outputSharpening = static_cast<uint32_t>(std::clamp(outputSharpening, 0, 3));
    opts.metadataPrivacyFlags = SONY2FUJI_METADATA_PRIVACY_NONE;
    if (includeLocation) opts.metadataPrivacyFlags |= SONY2FUJI_METADATA_PRIVACY_INCLUDE_LOCATION;
    if (includeSerials) opts.metadataPrivacyFlags |= SONY2FUJI_METADATA_PRIVACY_INCLUDE_SERIAL_NUMBERS;
    opts.outputPath = cleanOut;

    ExportJob job{};
    job.exportId = ++nextExportId_;
    job.photoPath = currentPath_.toStdString();
    job.editStateJson = buildCanonicalEditStateJson(state_, catalog_, isRasterPhoto_, currentPath_, &opts);
    job.outputPath = cleanOut.toStdString();
    job.outputFormat = (opts.format == ExportOptions::Format::Tiff16) ? SONY2FUJI_OUTPUT_TIFF : SONY2FUJI_OUTPUT_JPEG;
    job.jpegQuality = opts.jpegQuality;
    job.longEdge = opts.longEdge;
    job.metadataPrivacyFlags = opts.metadataPrivacyFlags;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);

    ++pendingExports_;
    exporting_ = true;
    exportStatusMessage_ = trKey(QStringLiteral("正在导出…"));
    emit exportStateChanged();
    worker_->enqueueExport(std::move(job));
}

void DevelopController::handleExportFinished(
    uint64_t /*exportId*/,
    bool success,
    const QString& outputPath,
    const QString& message,
    quint64 bytesWritten
) {
    if (pendingExports_ > 0u) {
        --pendingExports_;
    }
    exporting_ = (pendingExports_ > 0u);
    if (success) {
        const double mb = static_cast<double>(bytesWritten) / (1024.0 * 1024.0);
        exportStatusMessage_ = QStringLiteral("%1 · %2 (%3 MB)")
            .arg(trKey(QStringLiteral("导出完成")), QFileInfo(outputPath).fileName())
            .arg(mb, 0, 'f', 2);
    } else {
        exportStatusMessage_ = message;
    }
    emit exportStateChanged();
    emit exportFinished(success, outputPath, exportStatusMessage_);
}

void DevelopController::toggleFitActual() {
    if (cropToolActive_) return;
    fitMode_ = !fitMode_;
    zoomScale_ = 1.0;
    panX_ = 0.0;
    panY_ = 0.0;
    syncViewportTransform();
    if (fitMode_) {
        clearDetailRoiOverlay();
    } else {
        scheduleDetailRoiDebounced();
    }
    emit viewChanged();
}

void DevelopController::setActualSize() {
    if (cropToolActive_) return;
    fitMode_ = false;
    zoomScale_ = 1.0;
    panX_ = 0.0;
    panY_ = 0.0;
    syncViewportTransform();
    scheduleDetailRoiDebounced();
    emit viewChanged();
}

void DevelopController::setZoomScale(double scale) {
    if (cropToolActive_) return;
    const double clamped = std::clamp(std::isfinite(scale) ? scale : 1.0, 0.1, 16.0);
    fitMode_ = false;
    zoomScale_ = clamped;
    syncViewportTransform();
    scheduleDetailRoiDebounced();
    emit viewChanged();
}

void DevelopController::zoomAt(
    double scale,
    double anchorX,
    double anchorY,
    double viewportWidth,
    double viewportHeight
) {
    if (cropToolActive_) return;
    const double newScale = std::clamp(std::isfinite(scale) ? scale : 1.0, 0.1, 16.0);
    const double fitScale = (viewport_ && viewport_->effectiveFitScale() > 0.0)
        ? viewport_->effectiveFitScale()
        : 1.0;
    const double oldScale = fitMode_ ? fitScale : zoomScale_;
    const double oldPanX = fitMode_ ? 0.0 : panX_;
    const double oldPanY = fitMode_ ? 0.0 : panY_;
    if (oldScale > 1e-6 && viewportWidth > 0.0 && viewportHeight > 0.0 &&
        std::isfinite(anchorX) && std::isfinite(anchorY)) {
        const double ratio = newScale / oldScale;
        const double relX = anchorX - viewportWidth * 0.5;
        const double relY = anchorY - viewportHeight * 0.5;
        panX_ = relX - (relX - oldPanX) * ratio;
        panY_ = relY - (relY - oldPanY) * ratio;
    }
    fitMode_ = false;
    zoomScale_ = newScale;
    syncViewportTransform();
    scheduleDetailRoiDebounced();
    emit viewChanged();
}

void DevelopController::panBy(double dx, double dy) {
    if (fitMode_) {
        return;
    }
    panX_ += std::isfinite(dx) ? dx : 0.0;
    panY_ += std::isfinite(dy) ? dy : 0.0;
    syncViewportTransform();
    scheduleDetailRoiDebounced();
    emit viewChanged();
}

void DevelopController::setComparingBefore(bool comparing) {
    if (!hasPhoto_) {
        comparing = false;
    }
    if (comparing == comparingBefore_) {
        return;
    }
    if (comparing) {
        exitCropToolInternal(false);
        if (localTools_) localTools_->clearMaskOverlayImage();
    }
    comparingBefore_ = comparing;
    clearDetailRoiOverlay();
    emit comparingBeforeChanged();
    if (!comparing && localTools_ && localTools_->localMasksToolActive()) {
        localTools_->requestMaskOverlayRefresh(false);
    }

    if (comparingBefore_) {
        if (neutralFrame_ && neutralFrame_->photoEpoch == photoEpoch_) {
            if (viewport_) viewport_->submitFrame(neutralFrame_, true);
            syncHistogramFromFrame(neutralFrame_);
            emit frameInfoChanged();
        } else {
            scheduleNeutralCompareRender();
        }
    } else if ((captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_) &&
               maskPreviewFrame_ && maskPreviewFrame_->photoEpoch == photoEpoch_) {
        if (viewport_) viewport_->submitFrame(maskPreviewFrame_, true);
        if (latestEditedFrame_ && latestEditedFrame_->photoEpoch == photoEpoch_) {
            syncHistogramFromFrame(latestEditedFrame_);
        }
        emit frameInfoChanged();
    } else if (latestEditedFrame_ && latestEditedFrame_->photoEpoch == photoEpoch_) {
        if (viewportNeedsCroppedRender_ || (!cropToolActive_ && latestEditedFrame_->isUncroppedFramingPreview)) {
            viewportNeedsCroppedRender_ = false;
            scheduleRender(false);
            return;
        }
        if (viewport_) viewport_->submitFrame(latestEditedFrame_, true);
        syncHistogramFromFrame(latestEditedFrame_);
        emit frameInfoChanged();
        if (!fitMode_) {
            scheduleDetailRoiDebounced();
        }
    }
}

void DevelopController::setCanvasMargin(double margin) {
    const double clamped = std::clamp(std::isfinite(margin) ? margin : 0.0, 0.0, 128.0);
    if (std::abs(clamped - canvasMargin_) < 1e-6) {
        return;
    }
    canvasMargin_ = clamped;
    syncViewportTransform();
    emit viewChanged();
}

void DevelopController::setPreviewLongEdge(int edge) {
    const int clamped = std::max(0, edge);
    if (clamped == previewLongEdge_) {
        return;
    }
    previewLongEdge_ = clamped;
    emit previewLongEdgeChanged();
    if (hasPhoto_) {
        scheduleRender(false);
    }
}

void DevelopController::attachViewport(RawViewportItem* viewport) {
    if (viewport_ && viewport_ != viewport) {
        disconnect(viewport_, &RawViewportItem::effectiveFitScaleChanged, this, &DevelopController::viewChanged);
    }
    viewport_ = viewport;
    if (viewport_) {
        connect(viewport_, &RawViewportItem::effectiveFitScaleChanged,
                this, &DevelopController::viewChanged, Qt::UniqueConnection);
    }
    syncViewportTransform();
    if (viewport_ && hasPhoto_) {
        const auto& active = (comparingBefore_ && neutralFrame_) ? neutralFrame_ : latestEditedFrame_;
        if (active && active->photoEpoch == photoEpoch_) {
            viewport_->submitFrame(active, true);
        }
    }
}

void DevelopController::scheduleRender(bool interactive, bool allowProgressiveStage1) {
    if (!hasPhoto_ || !worker_) {
        return;
    }
    viewportNeedsCroppedRender_ = false;
    prefetchTimer_.stop();
    clearDetailRoiOverlay();
    ++paramEpoch_;
    setBusy(true);
    setErrorMessage({});

    const bool effectiveInteractive = interactive && (previewLongEdge_ > 0);
    DevelopJob job{};
    job.type = DevelopJob::Type::Render;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.photoPath = currentPath_.toStdString();
    DarkroomState renderState = state_;
    renderState.params.x3fInput = isX3fPhoto_;
    renderState.params.rasterInput = isRasterPhoto_;
    if (cropToolActive_) {
        renderState.params.geometry = state_.params.geometry.uncroppedForFraming();
    }
    job.params = renderState.params;
    job.isUncroppedFramingPreview = cropToolActive_;
    if (renderState.requiresJsonCommit()) {
        job.editStateJson = buildCanonicalEditStateJson(renderState, catalog_, isRasterPhoto_, currentPath_, nullptr);
    }
    job.previewLongEdge = static_cast<uint32_t>(previewLongEdge_);
    job.interactive = effectiveInteractive;
    job.allowProgressiveStage1 = allowProgressiveStage1 && !effectiveInteractive;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    worker_->enqueueRender(std::move(job));

    if (effectiveInteractive) {
        settleTimer_.start();
    } else {
        settleTimer_.stop();
    }
}

void DevelopController::scheduleNeutralCompareRender() {
    if (!hasPhoto_ || !worker_) {
        return;
    }
    settleTimer_.stop();
    clearDetailRoiOverlay();
    neutralRequestEpoch_ = paramEpoch_;
    setBusy(true);

    DevelopJob job{};
    job.type = DevelopJob::Type::Render;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.isNeutralCompare = true;
    job.photoPath = currentPath_.toStdString();
    job.params = SdrDevelopParams{};
    job.params.processingVersion = state_.params.processingVersion;
    job.params.x3fMode = state_.params.x3fMode;
    job.params.exposureMode = state_.params.exposureMode;
    job.params.x3fInput = isX3fPhoto_;
    if (!isRasterPhoto_ && !isX3fPhoto_ && job.params.processingVersion == 4u) {
        job.params.captureSharpening = openBaselineCaptureSharpening_;
        job.params.rawDetail = openBaselineCaptureSharpening_.enabled;
    }
    job.previewLongEdge = static_cast<uint32_t>(previewLongEdge_);
    job.interactive = false;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    worker_->enqueueRender(std::move(job));
}

void DevelopController::handleWorkerFrame(const std::shared_ptr<const RenderedFrame>& frame) {
    if (!frame || frame->photoEpoch != photoEpoch_) {
        return;
    }
    if (frame->isMaskPreview) {
        if ((captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_) &&
            frame->paramEpoch == paramEpoch_ &&
            frame->overlayEpoch == overlayEpoch_) {
            maskPreviewFrame_ = frame;
            if (!comparingBefore_ && viewport_) {
                viewport_->clearDetailRoi();
                viewport_->submitFrame(frame, true);
            }
            emit frameReady(frame->photoEpoch, frame->paramEpoch, false);
        }
        return;
    }
    if (frame->isNeutralCompare) {
        neutralFrame_ = frame;
        neutralRequestEpoch_ = 0u;
        setBusy(false);
        if (comparingBefore_) {
            if (viewport_) {
                viewport_->submitFrame(neutralFrame_, true);
            }
            syncHistogramFromFrame(neutralFrame_);
        }
        emit frameInfoChanged();
        emit frameReady(frame->photoEpoch, frame->paramEpoch, false);
        return;
    }
    if (frame->isProgressiveStage1) {
        if (frame->paramEpoch < frameEpoch_) {
            return;
        }
        if (!comparingBefore_ && viewport_) {
            viewport_->submitFrame(frame, false);
        }
        emit progressiveStage1Ready(frame->photoEpoch, frame->paramEpoch);
        return;
    }
    if (frame->paramEpoch < frameEpoch_) {
        return;
    }

    const bool photoKindChanged = (isRasterPhoto_ != frame->isRaster || isX3fPhoto_ != frame->isX3f);
    isRasterPhoto_ = frame->isRaster;
    isX3fPhoto_ = frame->isX3f;
    state_.params.rasterInput = isRasterPhoto_;
    state_.params.x3fInput = isX3fPhoto_;
    rawCapabilities_ = frame->rawCapabilities;
    hasRawCapabilities_ = frame->hasRawCapabilities;
    if (!frame->isProgressiveStage1 && frame->captureSharpeningReport.valid) {
        captureSharpeningReport_ = frame->captureSharpeningReport;
    }
    if (!frame->isProgressiveStage1 && frame->lensReport.valid) {
        lensReport_ = frame->lensReport;
    }
    if (frame->orientedSourceWidth > 0u && frame->orientedSourceHeight > 0u) {
        orientedSourceWidth_ = frame->orientedSourceWidth;
        orientedSourceHeight_ = frame->orientedSourceHeight;
    }
    if (frame->hasAsShotWb && !hasAsShotWb_) {
        hasAsShotWb_ = true;
        asShotTempKelvin_ = frame->asShotTempKelvin;
        asShotTint_ = frame->asShotTint;
        if (!isRasterPhoto_ && state_.params.wbMode == 0u && state_.lookKind != QStringLiteral("recipe")) {
            state_.params.wbTempKelvin = asShotTempKelvin_;
            state_.params.wbTint = asShotTint_;
            emit adjustmentsChanged();
        }
    }

    const bool isNeutralFetch = (neutralRequestEpoch_ != 0u && frame->paramEpoch == neutralRequestEpoch_);
    if (isNeutralFetch) {
        neutralFrame_ = frame;
        neutralRequestEpoch_ = 0u;
    } else {
        latestEditedFrame_ = frame;
        if (!frame->interactive && !frame->isUncroppedFramingPreview &&
            state_.isNeutral(openBaselineCaptureSharpening_) && frame->paramEpoch == paramEpoch_) {
            neutralFrame_ = frame;
        }
    }

    const uint32_t prevNativeW = nativeWidth_;
    const uint32_t prevNativeH = nativeHeight_;
    imageWidth_ = frame->image.width();
    imageHeight_ = frame->image.height();
    if (frame->nativeWidth > 0u && frame->nativeHeight > 0u) {
        nativeWidth_ = frame->nativeWidth;
        nativeHeight_ = frame->nativeHeight;
    }
    backendName_ = backendToString(frame->backend);
    frameEpoch_ = frame->paramEpoch;
    setErrorMessage({});
    const bool justSettled = !frame->interactive && frame->paramEpoch == paramEpoch_;
    if (justSettled) {
        settledEpoch_ = frame->paramEpoch;
        setBusy(false);
    }

    const bool showingMask = (captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_) &&
                             !comparingBefore_ && maskPreviewFrame_ &&
                             maskPreviewFrame_->photoEpoch == photoEpoch_ &&
                             maskPreviewFrame_->paramEpoch == paramEpoch_;
    const auto& activeFrame = (comparingBefore_ && neutralFrame_ && neutralFrame_->photoEpoch == photoEpoch_)
        ? neutralFrame_
        : (showingMask ? maskPreviewFrame_ : (!isNeutralFetch ? frame : latestEditedFrame_));
    if (viewport_ && activeFrame) {
        viewport_->submitFrame(activeFrame, comparingBefore_ || showingMask);
    }
    const auto& histFrame = (comparingBefore_ && neutralFrame_ && neutralFrame_->photoEpoch == photoEpoch_)
        ? neutralFrame_
        : latestEditedFrame_;
    syncHistogramFromFrame(histFrame);

    if (photoKindChanged) {
        emit photoStateChanged();
    }
    if (prevNativeW != nativeWidth_ || prevNativeH != nativeHeight_) {
        emit viewChanged();
        emit adjustmentsChanged();
    }
    emit frameInfoChanged();
    emit frameReady(frame->photoEpoch, frame->paramEpoch, frame->interactive);

    if (justSettled && !isNeutralFetch) {
        if (captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_) {
            scheduleActiveMaskPreview();
        } else if (!fitMode_ && !comparingBefore_) {
            scheduleDetailRoiDebounced();
        }
        if (localTools_ && localTools_->localMasksToolActive() && localTools_->showMaskOverlay() &&
            localTools_->maskOverlayPhotoEpoch() != photoEpoch_ &&
            localTools_->maskOverlayRequestedPhotoEpoch() != photoEpoch_) {
            localTools_->requestMaskOverlayRefresh(false);
        }
        scheduleAdjacentPrefetch();
    }
}

void DevelopController::handleWorkerError(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message) {
    if (photoEpoch != photoEpoch_ || paramEpoch < paramEpoch_) {
        return;
    }
    setBusy(false);
    setErrorMessage(message);
    emit loadFailed(message);
}

void DevelopController::setBusy(bool value) {
    if (value == busy_) return;
    busy_ = value;
    emit busyChanged();
}

void DevelopController::setErrorMessage(const QString& message) {
    if (message == errorMessage_) return;
    errorMessage_ = message;
    emit errorMessageChanged();
}

void DevelopController::syncViewportTransform() {
    if (!viewport_) return;
    viewport_->setFitMode(fitMode_);
    viewport_->setZoomScale(zoomScale_);
    viewport_->setPanX(panX_);
    viewport_->setPanY(panY_);
    viewport_->setCanvasMargin(canvasMargin_);
}

}  // namespace rawlab
