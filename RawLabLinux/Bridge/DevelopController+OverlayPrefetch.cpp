#include "DevelopController.h"

#include <QFileInfo>

#include <algorithm>
#include <cmath>

namespace rawlab {

void DevelopController::reloadCaptureSharpeningDefaults() {
    const CaptureSharpeningDefaults loaded = CaptureSharpeningDefaults::load(editStore_.dataDir());
    if (loaded != captureSharpeningDefaults_) {
        captureSharpeningDefaults_ = loaded;
        emit captureSharpeningDefaultsChanged();
    }
}

bool DevelopController::supportsRawNoiseReduction() const noexcept {
    return hasPhoto_ && !isRasterPhoto_ &&
           (rawCapabilities_ & SONY2FUJI_RAW_CAP_NOISE_REDUCTION) != 0u;
}

bool DevelopController::supportsCaptureSharpening() const noexcept {
    if (!hasPhoto_ || isRasterPhoto_ || isX3fPhoto_) {
        return false;
    }
    if (!hasRawCapabilities_) {
        return true;  // Optimistic before first frame settles; updated from sony2fuji_session_get_raw_source_info.
    }
    return (rawCapabilities_ & SONY2FUJI_RAW_CAP_CAPTURE_SHARPENING) != 0u;
}

bool DevelopController::captureSharpeningModified() const noexcept {
    if (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion)) {
        return false;
    }
    return state_.params.captureSharpening != openBaselineCaptureSharpening_;
}

double DevelopController::actualZoomRatio() const noexcept {
    if (!hasPhoto_) {
        return 1.0;
    }
    if (fitMode_) {
        return viewport_ ? viewport_->effectiveFitScale() : 1.0;
    }
    return zoomScale_;
}

QString DevelopController::captureSharpeningAutoCaption() const {
    if (!captureSharpeningReport_.valid || !captureSharpeningReport_.applied) {
        return {};
    }
    const QString sigmaStr = QString::number(static_cast<double>(captureSharpeningReport_.appliedSigma), 'f', 2);
    QString sourceText;
    switch (captureSharpeningReport_.autoSource) {
        case SONY2FUJI_CAPTURE_SHARPENING_AUTO_EXIF_AND_IMAGE:
            sourceText = trKey(QStringLiteral("EXIF + 图像分析"));
            break;
        case SONY2FUJI_CAPTURE_SHARPENING_AUTO_EXIF_ONLY:
            sourceText = trKey(QStringLiteral("EXIF 光学模型"));
            break;
        case SONY2FUJI_CAPTURE_SHARPENING_AUTO_IMAGE_ONLY:
            sourceText = trKey(QStringLiteral("图像分析"));
            break;
        case SONY2FUJI_CAPTURE_SHARPENING_AUTO_FALLBACK:
            sourceText = trKey(QStringLiteral("默认回退"));
            break;
        default:
            sourceText = trKey(QStringLiteral("手动"));
            break;
    }
    QString detail = QStringLiteral("σ = %1 px · %2").arg(sigmaStr, sourceText);
    if (captureSharpeningReport_.aperture > 0.1f) {
        detail.append(QStringLiteral(" · f/%1").arg(static_cast<double>(captureSharpeningReport_.aperture), 0, 'f', 1));
    }
    if (captureSharpeningReport_.noiseTiles > 0) {
        detail.append(QStringLiteral(" · %1 tiles").arg(captureSharpeningReport_.noiseTiles));
    }
    return detail;
}

void DevelopController::setCaptureSharpeningEnabled(bool enabled) {
    if (hasPhoto_ && (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion))) {
        return;
    }
    if (state_.params.captureSharpening.enabled == enabled && state_.params.rawDetail == enabled) {
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), {}, false);
    state_.params.captureSharpening.enabled = enabled;
    state_.params.rawDetail = enabled;
    if (!enabled && captureSharpeningMaskPreviewActive_) {
        clearMaskPreviews(true);
    }
    applyDetailEffectsMutation(false, true, false);
}

void DevelopController::setCaptureSharpeningRadiusMode(const QString& mode) {
    if (hasPhoto_ && (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion))) {
        return;
    }
    CaptureSharpeningRadiusMode next = CaptureSharpeningRadiusMode::V4Legacy;
    if (mode == QStringLiteral("auto")) {
        next = CaptureSharpeningRadiusMode::Auto;
    } else if (mode == QStringLiteral("manual")) {
        next = CaptureSharpeningRadiusMode::Manual;
    }
    if (state_.params.captureSharpening.radiusMode == next) {
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), {}, false);
    if (next == CaptureSharpeningRadiusMode::Manual &&
        state_.params.captureSharpening.radiusMode == CaptureSharpeningRadiusMode::Auto &&
        captureSharpeningReport_.valid && captureSharpeningReport_.appliedSigma > 0.0f) {
        state_.params.captureSharpening.radius = std::clamp(
            static_cast<double>(captureSharpeningReport_.appliedSigma),
            CaptureSharpeningSettings::kRadiusMin,
            CaptureSharpeningSettings::kRadiusMax
        );
    }
    state_.params.captureSharpening.radiusMode = next;
    applyDetailEffectsMutation(false, true, false);
}

void DevelopController::setCaptureSharpeningRadius(double radius, bool interactive) {
    if (hasPhoto_ && (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion))) {
        return;
    }
    const double clamped = std::clamp(
        std::isfinite(radius) ? radius : CaptureSharpeningSettings::kDefaultRadius,
        CaptureSharpeningSettings::kRadiusMin,
        CaptureSharpeningSettings::kRadiusMax
    );
    const bool modeChanged = state_.params.captureSharpening.radiusMode != CaptureSharpeningRadiusMode::Manual;
    const QString gKey = QStringLiteral("detail.csRadius");
    if (!modeChanged && std::abs(clamped - state_.params.captureSharpening.radius) < 1e-5) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), gKey, interactive);
    state_.params.captureSharpening.radiusMode = CaptureSharpeningRadiusMode::Manual;
    state_.params.captureSharpening.radius = clamped;
    applyDetailEffectsMutation(interactive, true, false);
}

void DevelopController::setCaptureSharpeningThresholdMode(const QString& mode) {
    if (hasPhoto_ && (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion))) {
        return;
    }
    const CaptureSharpeningThresholdMode next = (mode == QStringLiteral("manual"))
        ? CaptureSharpeningThresholdMode::Manual
        : CaptureSharpeningThresholdMode::Auto;
    if (state_.params.captureSharpening.thresholdMode == next) {
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), {}, false);
    state_.params.captureSharpening.thresholdMode = next;
    applyDetailEffectsMutation(false, true, false);
}

void DevelopController::setCaptureSharpeningThreshold(double threshold, bool interactive) {
    if (hasPhoto_ && (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion))) {
        return;
    }
    const double clamped = std::clamp(
        std::isfinite(threshold) ? threshold : CaptureSharpeningSettings::kDefaultThreshold,
        CaptureSharpeningSettings::kThresholdMin,
        CaptureSharpeningSettings::kThresholdMax
    );
    const bool modeChanged = state_.params.captureSharpening.thresholdMode != CaptureSharpeningThresholdMode::Manual;
    const QString gKey = QStringLiteral("detail.csThreshold");
    if (!modeChanged && std::abs(clamped - state_.params.captureSharpening.threshold) < 1e-5) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), gKey, interactive);
    state_.params.captureSharpening.thresholdMode = CaptureSharpeningThresholdMode::Manual;
    state_.params.captureSharpening.threshold = clamped;
    applyDetailEffectsMutation(interactive, true, false);
}

void DevelopController::setCaptureSharpeningIterations(int iterations, bool interactive) {
    if (hasPhoto_ && (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion))) {
        return;
    }
    const int clamped = std::clamp(
        iterations,
        CaptureSharpeningSettings::kIterationsMin,
        CaptureSharpeningSettings::kIterationsMax
    );
    const QString gKey = QStringLiteral("detail.csIterations");
    if (clamped == state_.params.captureSharpening.iterations) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), gKey, interactive);
    state_.params.captureSharpening.iterations = clamped;
    applyDetailEffectsMutation(interactive, true, false);
}

void DevelopController::setCaptureSharpeningAntiRinging(bool enabled) {
    if (hasPhoto_ && (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion))) {
        return;
    }
    if (enabled == state_.params.captureSharpening.antiRinging) {
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), {}, false);
    state_.params.captureSharpening.antiRinging = enabled;
    applyDetailEffectsMutation(false, true, false);
}

void DevelopController::setCaptureSharpeningCornerBoost(double boost, bool interactive) {
    if (hasPhoto_ && (!supportsCaptureSharpening() || !rawlab::supportsRawFrontEndV4(state_.params.processingVersion))) {
        return;
    }
    const double clamped = std::clamp(
        std::isfinite(boost) ? boost : CaptureSharpeningSettings::kDefaultCornerBoost,
        CaptureSharpeningSettings::kCornerBoostMin,
        CaptureSharpeningSettings::kCornerBoostMax
    );
    const QString gKey = QStringLiteral("detail.csCornerBoost");
    if (std::abs(clamped - state_.params.captureSharpening.cornerBoost) < 1e-5) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), gKey, interactive);
    state_.params.captureSharpening.cornerBoost = clamped;
    applyDetailEffectsMutation(interactive, true, false);
}

void DevelopController::resetCaptureSharpening() {
    const CaptureSharpeningSettings target = (!isRasterPhoto_ && !isX3fPhoto_ && rawlab::supportsRawFrontEndV4(state_.params.processingVersion))
        ? openBaselineCaptureSharpening_
        : CaptureSharpeningSettings::v4LegacyDefault();
    if (state_.params.captureSharpening == target && state_.params.rawDetail == target.enabled) {
        return;
    }
    recordHistoryBefore(QStringLiteral("捕获锐化"), {}, false);
    state_.params.captureSharpening = target;
    state_.params.rawDetail = target.enabled;
    if (!target.enabled && captureSharpeningMaskPreviewActive_) {
        clearMaskPreviews(true);
    }
    applyDetailEffectsMutation(false, true, false);
}

void DevelopController::upgradeToV4ForCaptureSharpening() {
    if (!supportsCaptureSharpening() || rawlab::supportsRawFrontEndV4(state_.params.processingVersion)) {
        return;
    }
    recordHistoryBefore(QStringLiteral("处理版本"), {}, false);
    state_.params.processingVersion = 4u;
    openBaselineCaptureSharpening_ = captureSharpeningDefaults_.toNewRawSettings();
    state_.params.captureSharpening = openBaselineCaptureSharpening_;
    state_.params.rawDetail = openBaselineCaptureSharpening_.enabled;
    applyDetailEffectsMutation(false, false, false);
    updateRenderIndicator(true);
    if (loupe_) loupe_->onProcessingSettingsChanged();
}

void DevelopController::setCaptureSharpeningDefaults(bool enabled, const QString& radiusMode, double radiusPx) {
    CaptureSharpeningDefaults next{};
    next.enabled = enabled;
    next.radiusMode = radiusMode;
    next.radiusPx = radiusPx;
    next = next.normalized();
    if (next == captureSharpeningDefaults_) {
        return;
    }
    captureSharpeningDefaults_ = next;
    (void)captureSharpeningDefaults_.save(editStore_.dataDir());
    emit captureSharpeningDefaultsChanged();
}

void DevelopController::setCaptureSharpeningMaskPreview(bool active) {
    if (active) {
        if (!hasPhoto_ || !supportsCaptureSharpening() ||
            !rawlab::supportsRawFrontEndV4(state_.params.processingVersion) || !state_.params.captureSharpening.enabled) {
            clearMaskPreviews(true);
            return;
        }
        const bool changed = !captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_;
        exitCropToolInternal(false);
        if (localTools_) localTools_->deactivateTools();
        if (loupe_ && loupe_->splitCompareActive()) loupe_->setSplitCompareActive(false);
        sharpenMaskPreviewActive_ = false;
        captureSharpeningMaskPreviewActive_ = true;
        clearDetailRoiOverlay();
        if (changed) emit maskPreviewChanged();
        scheduleActiveMaskPreview();
    } else if (captureSharpeningMaskPreviewActive_) {
        clearMaskPreviews(true);
    }
}

void DevelopController::setSharpenMaskPreview(bool active) {
    if (active) {
        if (!hasPhoto_) {
            clearMaskPreviews(true);
            return;
        }
        const bool changed = !sharpenMaskPreviewActive_ || captureSharpeningMaskPreviewActive_;
        exitCropToolInternal(false);
        if (localTools_) localTools_->deactivateTools();
        if (loupe_ && loupe_->splitCompareActive()) loupe_->setSplitCompareActive(false);
        captureSharpeningMaskPreviewActive_ = false;
        sharpenMaskPreviewActive_ = true;
        clearDetailRoiOverlay();
        if (changed) emit maskPreviewChanged();
        scheduleActiveMaskPreview();
    } else if (sharpenMaskPreviewActive_) {
        clearMaskPreviews(true);
    }
}

void DevelopController::clearDetailRoiOverlay() {
    detailRoiTimer_.stop();
    ++overlayEpoch_;
    if (worker_) {
        worker_->cancelOverlays(overlayEpoch_);
    }
    if (viewport_) {
        viewport_->clearDetailRoi();
    }
}

void DevelopController::scheduleDetailRoiDebounced() {
    if (!hasPhoto_ || fitMode_ || comparingBefore_ || cropToolActive_ ||
        captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_) {
        clearDetailRoiOverlay();
        return;
    }
    if (lookPreviews_) lookPreviews_->onBusyWorkStarted();
    detailRoiTimer_.start();
}

void DevelopController::requestDetailRoiNow() {
    detailRoiTimer_.stop();
    if (!hasPhoto_ || !worker_ || !viewport_ || fitMode_ || comparingBefore_ || cropToolActive_ ||
        captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_ ||
        settledEpoch_ != paramEpoch_ || !latestEditedFrame_) {
        return;
    }

    const uint32_t baseLongEdge = static_cast<uint32_t>(std::max(imageWidth_, imageHeight_));
    const uint32_t nativeLongEdge = std::max(nativeWidth_, nativeHeight_);
    if (baseLongEdge == 0u || nativeLongEdge <= baseLongEdge) {
        clearDetailRoiOverlay();
        return;
    }
    const double displayedLongEdge = static_cast<double>(nativeLongEdge) * zoomScale_;
    if (displayedLongEdge <= static_cast<double>(baseLongEdge) * 1.02) {
        clearDetailRoiOverlay();
        return;
    }

    const QRectF normRect = viewport_->visibleNormalizedRect(0.20);
    if (normRect.isEmpty() || normRect.width() < 1e-4 || normRect.height() < 1e-4) {
        clearDetailRoiOverlay();
        return;
    }

    const double outW = std::ceil(normRect.width() * static_cast<double>(nativeWidth_) * zoomScale_);
    const double outH = std::ceil(normRect.height() * static_cast<double>(nativeHeight_) * zoomScale_);
    const uint32_t reqEdge = static_cast<uint32_t>(std::clamp(std::max(outW, outH), 256.0, 2048.0));

    const DisplayColorPipelineConfig colorCfg = loupe_ ? loupe_->colorPipelineConfig() : DisplayColorPipelineConfig{};
    DevelopJob job{};
    job.type = DevelopJob::Type::DetailRoi;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.overlayEpoch = ++overlayEpoch_;
    job.photoPath = currentPath_.toStdString();
    DarkroomState roiState = localTools_ ? localTools_->canvasPreviewState(state_) : state_;
    roiState.params.x3fInput = isX3fPhoto_;
    roiState.params.rasterInput = isRasterPhoto_;
    roiState.params.exportColorSpace = colorCfg.lutoolsExportColorSpace;
    job.params = roiState.params;
    if (roiState.requiresJsonCommit()) {
        job.editStateJson = buildSessionEditStateJson(roiState, catalog_, isRasterPhoto_, currentPath_, nullptr);
    }
    job.colorPipeline = colorCfg;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    job.ai = ai_->sessionConfig();
    job.roiNormX0 = normRect.left();
    job.roiNormY0 = normRect.top();
    job.roiNormX1 = normRect.right();
    job.roiNormY1 = normRect.bottom();
    job.roiMaxLongEdge = reqEdge;
    if (lookPreviews_) lookPreviews_->onBusyWorkStarted();
    worker_->enqueueDetailRoi(std::move(job));
}

void DevelopController::handleWorkerDetailRoi(const std::shared_ptr<const DetailRoiFrame>& roi) {
    if (!roi || !viewport_ || !hasPhoto_ || fitMode_ || comparingBefore_ || cropToolActive_ ||
        captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_) {
        return;
    }
    if (roi->photoEpoch != photoEpoch_ || roi->paramEpoch != paramEpoch_ || settledEpoch_ != paramEpoch_) {
        return;
    }
    viewport_->submitDetailRoi(roi);
    if (lookPreviews_) lookPreviews_->onEditorIdle();
}

void DevelopController::clearMaskPreviews(bool restoreViewport) {
    const bool hadMask = captureSharpeningMaskPreviewActive_ || sharpenMaskPreviewActive_ || maskPreviewFrame_ != nullptr;
    captureSharpeningMaskPreviewActive_ = false;
    sharpenMaskPreviewActive_ = false;
    maskPreviewFrame_.reset();
    ++overlayEpoch_;
    if (worker_) {
        worker_->cancelOverlays(overlayEpoch_);
    }
    if (hadMask) {
        emit maskPreviewChanged();
    }
    if (restoreViewport && viewport_ && hasPhoto_ && !comparingBefore_ &&
        latestEditedFrame_ && latestEditedFrame_->photoEpoch == photoEpoch_) {
        if (viewportNeedsCroppedRender_ || (!cropToolActive_ && latestEditedFrame_->isUncroppedFramingPreview)) {
            viewportNeedsCroppedRender_ = false;
            scheduleRender(false);
            return;
        }
        viewport_->submitFrame(latestEditedFrame_, true);
        if (!fitMode_) {
            scheduleDetailRoiDebounced();
        } else if (lookPreviews_) {
            lookPreviews_->onEditorIdle();
        }
    }
}

void DevelopController::scheduleActiveMaskPreview() {
    if (!hasPhoto_ || !worker_ || (!captureSharpeningMaskPreviewActive_ && !sharpenMaskPreviewActive_)) {
        return;
    }
    if (lookPreviews_) lookPreviews_->onBusyWorkStarted();
    DevelopJob job{};
    job.type = captureSharpeningMaskPreviewActive_
        ? DevelopJob::Type::CaptureSharpeningMask
        : DevelopJob::Type::SharpenMask;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.overlayEpoch = ++overlayEpoch_;
    job.photoPath = currentPath_.toStdString();
    job.params = state_.params;
    job.params.x3fInput = isX3fPhoto_;
    if (state_.requiresJsonCommit()) {
        job.editStateJson = buildSessionEditStateJson(state_, catalog_, isRasterPhoto_, currentPath_, nullptr);
    }
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    job.ai = ai_->sessionConfig();
    job.roiMaxLongEdge = static_cast<uint32_t>(std::clamp(previewLongEdge_ > 0 ? previewLongEdge_ : 2048, 256, 2048));
    job.sharpenMaskRadius = state_.params.sharpenV2.radius;
    job.sharpenMasking = state_.params.sharpenV2.masking;
    worker_->enqueueMaskPreview(std::move(job));
}

QString DevelopController::pickAdjacentPrefetchCandidate() const {
    if (folderPhotoPaths_.size() < 2 || currentFolderIndex_ < 0 ||
        currentFolderIndex_ >= folderPhotoPaths_.size()) {
        return {};
    }
    const int dir = (navigationDirection_ < 0) ? -1 : 1;
    const int primary = currentFolderIndex_ + dir;
    if (primary >= 0 && primary < folderPhotoPaths_.size()) {
        return folderPhotoPaths_.at(primary);
    }
    const int fallback = currentFolderIndex_ - dir;
    if (fallback >= 0 && fallback < folderPhotoPaths_.size()) {
        return folderPhotoPaths_.at(fallback);
    }
    return {};
}

void DevelopController::scheduleAdjacentPrefetch() {
    prefetchTimer_.stop();
    if (!hasPhoto_ || busy_ || comparingBefore_ || exporting_ || folderPhotoPaths_.size() < 2) {
        return;
    }
    prefetchTimer_.start();
}

void DevelopController::triggerAdjacentPrefetchNow() {
    prefetchTimer_.stop();
    if (!hasPhoto_ || !worker_ || busy_ || comparingBefore_ || exporting_) {
        return;
    }
    const QString candidate = pickAdjacentPrefetchCandidate();
    if (candidate.isEmpty() || candidate == currentPath_ || !QFileInfo::exists(candidate)) {
        return;
    }

    sony2fuji_file_kind kind = SONY2FUJI_FILE_KIND_UNKNOWN;
    sony2fuji_file_container container = SONY2FUJI_FILE_CONTAINER_UNKNOWN;
    const QByteArray candUtf8 = candidate.toUtf8();
    if (sony2fuji_detect_file_kind(candUtf8.constData(), nullptr, nullptr, &kind, &container) != SONY2FUJI_STATUS_OK ||
        kind != SONY2FUJI_FILE_KIND_RAW) {
        return;
    }
    const bool isX3f = (container == SONY2FUJI_FILE_CONTAINER_X3F) ||
                       candidate.endsWith(QStringLiteral(".x3f"), Qt::CaseInsensitive);

    DarkroomState candState{};
    if (!editStore_.loadPhotoEdit(candidate, catalog_, candState)) {
        candState = DarkroomState{};
        candState.params.x3fInput = isX3f;
        if (!isX3f) {
            candState.params.captureSharpening = captureSharpeningDefaults_.toNewRawSettings();
            candState.params.rawDetail = candState.params.captureSharpening.enabled;
            candState.params.waveletDenoise = WaveletDenoiseState::baseline(candState.params.processingVersion, false, false, false);
        }
    } else {
        candState.params.x3fInput = isX3f;
        candState.params.dropAiForNormalX3f();
    }

    // 预取不为没打开的照片启动 AI 处理。
    if (candState.params.aiDenoiseActive()) return;

    const DisplayColorPipelineConfig colorCfg = loupe_ ? loupe_->colorPipelineConfig() : DisplayColorPipelineConfig{};
    candState.params.exportColorSpace = colorCfg.lutoolsExportColorSpace;
    PrefetchJob job{};
    job.photoPath = candidate.toStdString();
    job.params = candState.params;
    if (candState.requiresJsonCommit()) {
        job.editStateJson = buildSessionEditStateJson(candState, catalog_, false, candidate, nullptr);
    }
    job.previewLongEdge = static_cast<uint32_t>(previewLongEdge_);
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    worker_->enqueuePrefetch(std::move(job));
}

}  // namespace rawlab
