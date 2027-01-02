#include "DevelopController.h"
#include "Ui/ParameterInputGuard.h"
#include "LocalizedText.h"
#include "../Workspace/ThumbnailCache.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace rawlab {
void adoptCarriedFields(DarkroomState& dst, const DarkroomState& src);
QString DevelopController::trKey(const QString& key) const { return localizedText(key); }

void DevelopController::setDataDir(const QString& dirPath) {
    if (photoIdentity_) photoIdentity_->deactivateCurrentStore();
    (void)editStore_.drainPendingSaves(5000);
    editStore_.setDataDir(dirPath);
    reloadCaptureSharpeningDefaults();
    workspaceModel_.setDataDir(editStore_.dataDir());
    workspaceModel_.loadWorkspace();
    syncFolderViewFieldsFromWorkspace();
    if (storeWatcher_) storeWatcher_->setDataDir(editStore_.dataDir());
    if (workflow_) { workflow_->setDataDir(editStore_.dataDir()); workflow_->onFolderChanged(); }
    if (loupe_) loupe_->setDataDir(editStore_.dataDir());
    if (agent_) agent_->setDataDir(editStore_.dataDir());
    if (ai_) ai_->setDataDir(editStore_.dataDir());
    if (lookPreviews_) lookPreviews_->setDataDir(editStore_.dataDir());
    if (lookBrowser_) lookBrowser_->setDataDir(editStore_.dataDir());
    if (photoIdentity_) photoIdentity_->activateCurrentStore();
    emit persistenceChanged();
    emit folderChanged();
}

void DevelopController::scheduleSave(bool interactive) {
    if (!hasPhoto_ || currentPath_.isEmpty() || editingBlockedByIdentityDecision()) return;
    dirtySave_ = true;
    ++editGeneration_;
    if (!interactive && autoSaveTimerEnabled_ && !externalReloadBannerVisible_) {
        saveTimer_.start();
    }
}

void DevelopController::enqueueAsyncSaveCurrent() {
    saveTimer_.stop();
    if (!dirtySave_ || !hasPhoto_ || currentPath_.isEmpty() || externalReloadBannerVisible_ || editingBlockedByIdentityDecision() || refuseUnreadEditsSave(true)) return;
    const QString pathSnapshot = currentPath_;
    const DarkroomState stateSnapshot = state_;
    const bool rasterSnapshot = isRasterPhoto_;
    const uint64_t savedPhotoEpoch = photoEpoch_;
    const uint64_t savedGen = editGeneration_;
    QPointer<DevelopController> self(this);
    queuedSaveEpoch_ = editStore_.enqueueSaveAsync(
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
    uint64_t epoch,
    const QString& photoPath,
    bool ok,
    bool skipped,
    const EditWriteStamp& writeStamp,
    const QString& error,
    uint64_t savedPhotoEpoch,
    uint64_t savedGeneration,
    const DarkroomState& stateSnapshot
) {
    handledSaveEpoch_ = epoch;
    if (ok && !skipped && writeStamp.valid && storeWatcher_) {
        storeWatcher_->recordSelfWriteStamp(writeStamp.editsNotifySeq);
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
                saveStatusText_ = trKey(QStringLiteral("已保存")); saveError_ = false;
                if (agent_) agent_->clearStatusNotice();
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
            saveStatusText_ = error; saveError_ = true;
            if (agent_) agent_->clearStatusNotice();
        }
        emit persistenceChanged();
    }
    if (deferredExternalEditsCheck_ && handledSaveEpoch_ == queuedSaveEpoch_) {
        evaluateExternalEditsChange();
    }
}

bool DevelopController::flushPendingSave() { return flushPendingSaveInternal(true); }
bool DevelopController::flushPendingSaveInternal(bool emitSignals) {
    saveTimer_.stop();
    (void)editStore_.drainPendingSaves(5000);
    if (!dirtySave_ || !hasPhoto_ || currentPath_.isEmpty() || editingBlockedByIdentityDecision()) return true;
    if (refuseUnreadEditsSave(emitSignals)) return false;
    if (hasPendingExternalState_) adoptCarriedFields(state_, pendingExternalState_);
    (void)editStore_.bumpPhotoSaveEpoch(currentPath_);
    const DarkroomState stateSnapshot = state_;
    QString err;
    EditWriteStamp writeStamp{};
    const bool ok = editStore_.savePhotoEdit(
        currentPath_, stateSnapshot, isRasterPhoto_, &err, &writeStamp, openBaselineCaptureSharpening_
    );
    dirtySave_ = !ok;
    if (ok && writeStamp.valid && storeWatcher_) {
        storeWatcher_->recordSelfWriteStamp(writeStamp.editsNotifySeq);
    }
    if (ok) {
        lastCommittedState_ = stateSnapshot;
        lastCommittedGeneration_ = editGeneration_;
        saveStatusText_ = trKey(QStringLiteral("已保存")); saveError_ = false;
        if (agent_) {
            if (emitSignals) agent_->clearStatusNotice();
        }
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
        saveStatusText_ = err; saveError_ = true;
        if (emitSignals && agent_) agent_->clearStatusNotice();
    }
    if (emitSignals) {
        emit persistenceChanged();
    }
    if (emitSignals && deferredExternalEditsCheck_ && handledSaveEpoch_ == queuedSaveEpoch_) {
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
    if (latestEditedFrame_ && !latestEditedFrame_->isIsolatedMaskPreview) {
        rgba = latestEditedFrame_->resolveCpuImage();
    }
    if (!rgba.isNull()) {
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
    if (!hasPhoto_ || currentPath_.isEmpty() || !worker_ || (agent_ && agent_->takeoverLocked())) {
        emit exportFinished(false, outputPath, QStringLiteral("No photo loaded"));
        return;
    }
    const QString cleanOut = outputPath.trimmed();
    if (cleanOut.isEmpty()) {
        emit exportFinished(false, cleanOut, QStringLiteral("Output path is empty"));
        return;
    }
    const QString aiPendingText = trKey(QStringLiteral("请先完成此照片的 AI 降噪，再预览或导出。"));
    if (ai_->blocksOutput()) {
        if (agent_) agent_->clearStatusNotice();
        exportStatusMessage_ = aiPendingText;
        emit exportStateChanged();
        emit exportFinished(false, cleanOut, aiPendingText);
        return;
    }

    ParameterInputGuard::commitPendingInputs();
    if (autoAdjust_) autoAdjust_->cancel();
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
    job.editStateJson = buildSessionEditStateJson(state_, catalog_, isRasterPhoto_, currentPath_, &opts);
    job.outputPath = cleanOut.toStdString();
    job.outputFormat = (opts.format == ExportOptions::Format::Tiff16) ? SONY2FUJI_OUTPUT_TIFF : SONY2FUJI_OUTPUT_JPEG;
    job.jpegQuality = opts.jpegQuality;
    job.longEdge = opts.longEdge;
    job.metadataPrivacyFlags = opts.metadataPrivacyFlags;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    job.ai = ai_->sessionConfig();
    job.ai.enabled = ai_->active();
    job.aiPendingText = aiPendingText;

    ++pendingExports_;
    exporting_ = true;
    if (photoIdentity_) photoIdentity_->setSingleExportPaused(true);
    if (lookPreviews_) lookPreviews_->onBusyWorkStarted();
    if (agent_) agent_->clearStatusNotice();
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
        if (agent_) agent_->clearStatusNotice();
        exportStatusMessage_ = message;
    }
    emit exportStateChanged();
    emit exportFinished(success, outputPath, exportStatusMessage_);
    if (!exporting_) {
        if (photoIdentity_) photoIdentity_->setSingleExportPaused(false);
        if (lookPreviews_) lookPreviews_->onEditorIdle();
    }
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

void DevelopController::recoverFromDmabufFallback() {
    if (!hasPhoto_) return;
    if (latestEditedFrame_ && latestEditedFrame_->photoEpoch == photoEpoch_ &&
        latestEditedFrame_->paramEpoch == paramEpoch_ &&
        latestEditedFrame_->image.isNull() && latestEditedFrame_->dmabuf) {
        scheduleRender(false);
    }
    if (comparingBefore_ && !neutralComparePending_ && neutralFrame_ &&
        neutralFrame_->photoEpoch == photoEpoch_ &&
        neutralFrame_->image.isNull() && neutralFrame_->dmabuf) {
        scheduleNeutralCompareRender();
    }
    if (loupe_ && loupe_->splitCompareActive()) {
        const auto& before = loupe_->splitBeforeFrame();
        if (before && before->photoEpoch == photoEpoch_ &&
            before->compareToken == loupe_->currentSplitCompareToken() &&
            before->image.isNull() && before->dmabuf) {
            scheduleSplitBeforeRender();
        }
    }
}

void DevelopController::attachViewport(RawViewportItem* viewport) {
    disconnect(vpDmabufCapConn_);
    disconnect(vpDmabufFailConn_);
    if (viewport_ && viewport_ != viewport) {
        disconnect(viewport_, &RawViewportItem::effectiveFitScaleChanged, this, &DevelopController::viewChanged);
    }
    viewport_ = viewport;
    if (viewport_) {
        connect(viewport_, &RawViewportItem::effectiveFitScaleChanged,
                this, &DevelopController::viewChanged, Qt::UniqueConnection);
        vpDmabufCapConn_ = connect(viewport_, &RawViewportItem::dmabufCapabilityChanged, this, [this](bool supported) {
            if (worker_ && viewport_) worker_->setViewportDmabufCaps(viewport_->dmabufContextCaps());
            if (!supported) recoverFromDmabufFallback();
        });
        vpDmabufFailConn_ = connect(viewport_, &RawViewportItem::dmabufImportFailed, this, [this]() {
            if (worker_ && viewport_) worker_->setViewportDmabufCaps(viewport_->dmabufContextCaps());
            recoverFromDmabufFallback();
        });
    }
    if (worker_) {
        worker_->setViewportDmabufCaps(viewport_ ? viewport_->dmabufContextCaps() : DmabufContextCaps{});
    }
    syncViewportTransform();
    if (viewport_ && hasPhoto_) {
        const auto& active = (comparingBefore_ && neutralFrame_) ? neutralFrame_ : latestEditedFrame_;
        if (active && active->photoEpoch == photoEpoch_) {
            viewport_->submitFrame(active, true);
        }
    }
    if (loupe_) {
        loupe_->syncViewportState();
    }
}

void DevelopController::scheduleRender(bool interactive, bool allowProgressiveStage1) {
    if (!hasPhoto_ || !worker_) return;
    viewportNeedsCroppedRender_ = false;
    prefetchTimer_.stop();
    clearDetailRoiOverlay();
    if (lookPreviews_) lookPreviews_->onMainRenderScheduled(interactive);
    ++paramEpoch_;
    setErrorMessage({});
    if (!ai_->syncForRender()) {
        settleTimer_.stop();
        neutralComparePending_ = false;
        setBusy(false);
        return;
    }
    setBusy(true);

    const DisplayColorPipelineConfig colorCfg = loupe_ ? loupe_->colorPipelineConfig() : DisplayColorPipelineConfig{};
    const bool effectiveInteractive = interactive && (previewLongEdge_ > 0);
    DevelopJob job{};
    job.type = DevelopJob::Type::Render;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.photoPath = currentPath_.toStdString();
    DarkroomState renderState = localTools_ ? localTools_->canvasPreviewState(state_) : state_;
    renderState.params.x3fInput = isX3fPhoto_;
    renderState.params.rasterInput = isRasterPhoto_;
    renderState.params.exportColorSpace = colorCfg.lutoolsExportColorSpace;
    if (cropToolActive_) {
        renderState.params.geometry = state_.params.geometry.uncroppedForFraming();
    }
    job.params = renderState.params;
    job.isUncroppedFramingPreview = cropToolActive_;
    job.isIsolatedMaskPreview = (localTools_ && localTools_->isIsolatingLayer());
    if (renderState.requiresJsonCommit()) {
        job.editStateJson = buildSessionEditStateJson(renderState, catalog_, isRasterPhoto_, currentPath_, nullptr);
    }
    job.colorPipeline = colorCfg;
    job.computeClippingMask = loupe_ && loupe_->clippingWarningsEnabled();
    job.previewLongEdge = static_cast<uint32_t>(previewLongEdge_);
    job.interactive = effectiveInteractive;
    job.allowProgressiveStage1 = allowProgressiveStage1 && !effectiveInteractive && !ai_->active();
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    job.ai = ai_->sessionConfig();
    worker_->enqueueRender(std::move(job));
    if (localTools_) localTools_->noteRenderScheduled();

    if (effectiveInteractive) {
        settleTimer_.start();
    } else {
        settleTimer_.stop();
        settlingEpoch_ = paramEpoch_;
    }
    renderIndicatorTimer_.stop();
    updateRenderIndicator();
}

void DevelopController::handleWorkerFrame(const std::shared_ptr<const RenderedFrame>& frame) {
    if (!frame || frame->photoEpoch != photoEpoch_) return;
    if (frame->isMaskPreview) {
        if ((captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_) &&
            frame->paramEpoch == paramEpoch_ && frame->overlayEpoch == overlayEpoch_) {
            maskPreviewFrame_ = frame;
            if (!comparingBefore_ && viewport_) {
                viewport_->clearDetailRoi();
                viewport_->submitFrame(frame, true);
            }
            emit frameReady(frame->photoEpoch, frame->paramEpoch, false);
        }
        return;
    }
    if (frame->isSplitBeforeCompare) {
        if (loupe_) loupe_->onSplitBeforeFrameReady(frame);
        return;
    }
    if (frame->isNeutralCompare) {
        if (frame->compareToken != 0u && frame->compareToken != neutralCompareToken_) return;
        neutralFrame_ = frame;
        neutralComparePending_ = false;
        // 编辑后的画面还会来时，由它来结束忙碌状态。
        if (settlingEpoch_ != paramEpoch_ && !settleTimer_.isActive()) setBusy(false);
        if (comparingBefore_) {
            if (viewport_) viewport_->submitFrame(neutralFrame_, true);
            syncHistogramFromFrame(neutralFrame_);
            if (loupe_) loupe_->onFrameSettled(neutralFrame_);
        }
        emit frameInfoChanged();
        emit frameReady(frame->photoEpoch, frame->paramEpoch, false);
        return;
    }
    if (frame->isProgressiveStage1) {
        if (frame->paramEpoch < frameEpoch_) return;
        if (!comparingBefore_ && viewport_) viewport_->submitFrame(frame, false);
        emit progressiveStage1Ready(frame->photoEpoch, frame->paramEpoch);
        return;
    }
    if (frame->paramEpoch < frameEpoch_) return;

    const bool photoKindChanged = (isRasterPhoto_ != frame->isRaster || isX3fPhoto_ != frame->isX3f);
    isRasterPhoto_ = frame->isRaster;
    isX3fPhoto_ = frame->isX3f;
    isHdrPhoto_ = frame->isHdrPhoto;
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
        if (!isRasterPhoto_ && state_.params.wbMode == 0u &&
            !(state_.lookKind == QStringLiteral("recipe") && !state_.hasActiveRecipeOverlay())) {
            state_.params.wbTempKelvin = asShotTempKelvin_;
            state_.params.wbTint = asShotTint_;
            emit adjustmentsChanged();
        }
    }

    latestEditedFrame_ = frame;
    if (!frame->interactive && !frame->isUncroppedFramingPreview && !frame->isIsolatedMaskPreview &&
        state_.isNeutral(openBaselineCaptureSharpening_) && frame->paramEpoch == paramEpoch_) {
        neutralFrame_ = frame;
    }

    const uint32_t prevNativeW = nativeWidth_;
    const uint32_t prevNativeH = nativeHeight_;
    imageWidth_ = frame->frameWidth();
    imageHeight_ = frame->frameHeight();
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
        settlingEpoch_ = 0u;
        if (!neutralComparePending_) setBusy(false);
    }

    const bool showingMask = (captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_) &&
                             !comparingBefore_ && maskPreviewFrame_ &&
                             maskPreviewFrame_->photoEpoch == photoEpoch_ &&
                             maskPreviewFrame_->paramEpoch == paramEpoch_;
    const auto& activeFrame = (comparingBefore_ && neutralFrame_ && neutralFrame_->photoEpoch == photoEpoch_)
        ? neutralFrame_
        : (showingMask ? maskPreviewFrame_ : frame);
    if (viewport_ && activeFrame) {
        viewport_->submitFrame(activeFrame, comparingBefore_ || showingMask);
    }
    const auto& histFrame = (comparingBefore_ && neutralFrame_ && neutralFrame_->photoEpoch == photoEpoch_)
        ? neutralFrame_
        : latestEditedFrame_;
    syncHistogramFromFrame(histFrame);
    if (loupe_ && histFrame) {
        loupe_->onFrameSettled(histFrame);
    }

    if (photoKindChanged) {
        emit photoStateChanged();
        emit adjustmentsChanged();
    }
    if (prevNativeW != nativeWidth_ || prevNativeH != nativeHeight_) {
        emit viewChanged();
        emit adjustmentsChanged();
    }
    emit frameInfoChanged();
    emit frameReady(frame->photoEpoch, frame->paramEpoch, frame->interactive);

    if (justSettled) {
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
        if (lookPreviews_) lookPreviews_->onMainFrameSettled();
        scheduleAdjacentPrefetch();
    }
}

void DevelopController::handleWorkerError(uint64_t photoEpoch, uint64_t paramEpoch, const QString& message) {
    if (photoEpoch != photoEpoch_ || paramEpoch < paramEpoch_) return;
    settlingEpoch_ = 0u;
    neutralComparePending_ = false;
    setBusy(false);
    if (!message.isEmpty()) {
        setErrorMessage(message);
        emit loadFailed(message);
    }
}

void DevelopController::handleWorkerAiFailure(
    uint64_t photoEpoch,
    uint64_t paramEpoch,
    bool notReady,
    const QString& message
) {
    if (photoEpoch != photoEpoch_ || paramEpoch < paramEpoch_) return;
    settlingEpoch_ = 0u;
    neutralComparePending_ = false;
    setBusy(false);
    ai_->onRenderFailure(notReady, message);
}

void DevelopController::setBusy(bool value) {
    if (value == busy_) return;
    busy_ = value;
    emit busyChanged();
    updateRenderIndicator();
}

// 状态栏的“正在显影…”。只管提示，真实忙碌状态始终是 busy_：连续操作期间不提示，
// 普通重渲染满 350 毫秒才提示；打开照片和更换处理版本（atOnce）立即提示。
void DevelopController::updateRenderIndicator(bool atOnce) {
    const bool opening = settledEpoch_ == 0u;
    const bool interacting = history_.gestureActive() || settleTimer_.isActive();
    const bool allowed = busy_ && (opening || !interacting);
    const bool visible = allowed && (renderIndicatorVisible_ || opening || atOnce);
    if (!allowed || visible) {
        renderIndicatorTimer_.stop();
    } else if (!renderIndicatorTimer_.isActive()) {
        renderIndicatorTimer_.start();
    }
    if (visible == renderIndicatorVisible_) return;
    renderIndicatorVisible_ = visible;
    emit renderIndicatorChanged();
}

void DevelopController::setErrorMessage(const QString& text) {
    // 画面恢复了，但保存过的调整还没读到：提示和“重试”要留着，否则之后的修改一直存不上。
    const QString message = text.isEmpty() && !editsRead_
        ? trKey(QStringLiteral("无法读取已保存的调整，原有记录未被覆盖。")) : text;
    if (message == errorMessage_) return;
    errorMessage_ = message;
    emit errorMessageChanged();
}

void DevelopController::retryPreview() {
    if (!hasPhoto_ || busy_ || (ai_ && ai_->requested() && ai_->working()) || errorMessage_.isEmpty()) return;
    if (ai_ && ai_->active() && ai_->previewBlocked()) {
        if (ai_->canRetry()) ai_->retry();
        return;
    }
    if (settledEpoch_ == 0u || !editsRead_) {
        if (!editsRead_) dirtySave_ = false;  // 打开时文件不在：盲目改的不能盖掉还没读到的保存内容
        return openFile(currentPath_);
    }
    scheduleRender(false);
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
