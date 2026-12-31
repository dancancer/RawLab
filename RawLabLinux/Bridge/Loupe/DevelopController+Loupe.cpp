#include "../DevelopController.h"

namespace rawlab {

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
        if (loupe_ && loupe_->splitCompareActive()) {
            loupe_->setSplitCompareActive(false);
        }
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
            if (loupe_) loupe_->onFrameSettled(neutralFrame_);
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
        if (loupe_) loupe_->onFrameSettled(latestEditedFrame_);
        emit frameInfoChanged();
        if (!fitMode_) {
            scheduleDetailRoiDebounced();
        }
    }
}

void DevelopController::scheduleNeutralCompareRender() {
    if (!hasPhoto_ || !worker_) {
        return;
    }
    settleTimer_.stop();
    clearDetailRoiOverlay();
    neutralComparePending_ = true;
    setBusy(true);

    const DisplayColorPipelineConfig colorCfg = loupe_ ? loupe_->colorPipelineConfig() : DisplayColorPipelineConfig{};
    DevelopJob job{};
    job.type = DevelopJob::Type::CompareRender;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.isNeutralCompare = true;
    job.isSplitBeforeCompare = false;
    job.compareToken = ++neutralCompareToken_;
    job.photoPath = currentPath_.toStdString();
    DarkroomState neutralState{};
    neutralState.params.processingVersion = state_.params.processingVersion;
    neutralState.params.x3fMode = state_.params.x3fMode;
    neutralState.params.exposureMode = state_.params.exposureMode;
    neutralState.params.x3fInput = isX3fPhoto_;
    neutralState.params.rasterInput = isRasterPhoto_;
    neutralState.params.exportColorSpace = colorCfg.lutoolsExportColorSpace;
    if (!isRasterPhoto_ && !isX3fPhoto_ && rawlab::supportsRawFrontEndV4(neutralState.params.processingVersion)) {
        neutralState.params.captureSharpening = openBaselineCaptureSharpening_;
        neutralState.params.rawDetail = openBaselineCaptureSharpening_.enabled;
    }
    neutralState.params.waveletDenoise = WaveletDenoiseState::baseline(neutralState.params.processingVersion, isRasterPhoto_, isX3fPhoto_, false);
    job.params = neutralState.params;
    if (neutralState.requiresJsonCommit()) {
        job.editStateJson = buildSessionEditStateJson(neutralState, catalog_, isRasterPhoto_, currentPath_, nullptr);
    }
    job.colorPipeline = colorCfg;
    job.computeClippingMask = loupe_ && loupe_->clippingWarningsEnabled();
    job.previewLongEdge = static_cast<uint32_t>(previewLongEdge_);
    job.interactive = false;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    worker_->enqueueCompareRender(std::move(job));
}

void DevelopController::scheduleSplitBeforeRender() {
    if (!hasPhoto_ || !worker_) {
        return;
    }
    const DisplayColorPipelineConfig colorCfg = loupe_ ? loupe_->colorPipelineConfig() : DisplayColorPipelineConfig{};
    DevelopJob job{};
    job.type = DevelopJob::Type::CompareRender;
    job.photoEpoch = photoEpoch_;
    job.paramEpoch = paramEpoch_;
    job.isNeutralCompare = false;
    job.isSplitBeforeCompare = true;
    job.compareToken = loupe_ ? loupe_->nextSplitCompareToken() : 0u;
    job.photoPath = currentPath_.toStdString();

    // Preserve active geometry + lens correction so Before (left) and After (right) align pixel-for-pixel.
    DarkroomState baseState{};
    baseState.params.processingVersion = state_.params.processingVersion;
    baseState.params.x3fMode = state_.params.x3fMode;
    baseState.params.exposureMode = state_.params.exposureMode;
    baseState.params.x3fInput = isX3fPhoto_;
    baseState.params.rasterInput = isRasterPhoto_;
    baseState.params.exportColorSpace = colorCfg.lutoolsExportColorSpace;
    baseState.params.geometry = state_.params.geometry;
    baseState.params.lensCorrection = state_.params.lensCorrection;
    if (!isRasterPhoto_ && !isX3fPhoto_ && rawlab::supportsRawFrontEndV4(baseState.params.processingVersion)) {
        baseState.params.captureSharpening = openBaselineCaptureSharpening_;
        baseState.params.rawDetail = openBaselineCaptureSharpening_.enabled;
    }
    baseState.params.waveletDenoise = WaveletDenoiseState::baseline(baseState.params.processingVersion, isRasterPhoto_, isX3fPhoto_, false);
    job.params = baseState.params;
    if (baseState.requiresJsonCommit()) {
        job.editStateJson = buildSessionEditStateJson(baseState, catalog_, isRasterPhoto_, currentPath_, nullptr);
    }
    job.colorPipeline = colorCfg;
    job.computeClippingMask = loupe_ && loupe_->clippingWarningsEnabled();
    job.previewLongEdge = static_cast<uint32_t>(previewLongEdge_);
    job.interactive = false;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(gpuMode_);
    worker_->enqueueCompareRender(std::move(job));
}

}  // namespace rawlab
