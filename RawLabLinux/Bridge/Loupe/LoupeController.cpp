#include "LoupeController.h"
#include "../DevelopController.h"

#include <QFileInfo>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

QString localPathFromUrl(const QUrl& url) {
    if (url.isLocalFile()) return url.toLocalFile();
    return url.toString();
}

QString formatClipPct(quint32 count, quint32 total) {
    if (total == 0u || count == 0u) return QStringLiteral("0.0%");
    const double pct = (static_cast<double>(count) / static_cast<double>(total)) * 100.0;
    return QStringLiteral("%1%").arg(pct, 0, 'f', pct >= 10.0 ? 1 : 2);
}

QString focusSourceName(sony2fuji_focus_point_source src) {
    switch (src) {
        case SONY2FUJI_FOCUS_SOURCE_SONY_FOCUS_LOCATION: return QStringLiteral("Sony AF");
        case SONY2FUJI_FOCUS_SOURCE_SONY_FLEXIBLE_SPOT: return QStringLiteral("Sony Flexible Spot");
        case SONY2FUJI_FOCUS_SOURCE_CANON_AF_INFO: return QStringLiteral("Canon AF");
        case SONY2FUJI_FOCUS_SOURCE_NIKON_AF_INFO: return QStringLiteral("Nikon AF");
        case SONY2FUJI_FOCUS_SOURCE_FUJI_FOCUS_PIXEL: return QStringLiteral("Fujifilm AF");
        case SONY2FUJI_FOCUS_SOURCE_OLYMPUS_AF: return QStringLiteral("Olympus AF");
        case SONY2FUJI_FOCUS_SOURCE_PENTAX_RICOH_AF: return QStringLiteral("Pentax / Ricoh AF");
        case SONY2FUJI_FOCUS_SOURCE_PANASONIC_AF: return QStringLiteral("Panasonic AF");
        case SONY2FUJI_FOCUS_SOURCE_EXIF_SUBJECT_AREA: return QStringLiteral("EXIF Subject Area");
        case SONY2FUJI_FOCUS_SOURCE_NONE:
        default: return {};
    }
}

}  // namespace

LoupeController::LoupeController(DevelopController* owner)
    : QObject(owner), owner_(owner) {
    focusInfo_.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
    focusInfo_.struct_size = sizeof(focusInfo_);
    focusProj_.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    focusProj_.struct_size = sizeof(focusProj_);
}

void LoupeController::setDataDir(const QString& dirPath) {
    colorMonitor_.setDataDir(dirPath);
    emit colorProfileChanged();
}

void LoupeController::onPhotoOpened(const QString& photoPath, bool isRaster) {
    ++splitCompareToken_;
    splitBeforeFrame_.reset();
    shadowClipCount_ = 0u;
    highlightClipCount_ = 0u;
    totalAnalyzedPixels_ = 0u;
    lastAfterClipFallback_ = {};
    lastBeforeClipFallback_ = {};
    scheduledAfterClipFallback_ = {};
    scheduledBeforeClipFallback_ = {};

    exif_ = ExifMetadataFormatter::inspectPhoto(photoPath, isRaster);
    emit metadataChanged();
    emit clippingChanged();

    focusInfo_ = {};
    focusInfo_.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
    focusInfo_.struct_size = sizeof(focusInfo_);
    focusProj_ = {};
    focusProj_.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    focusProj_.struct_size = sizeof(focusProj_);

    if (isRaster) {
        focusInfo_.status = SONY2FUJI_FOCUS_POINT_NOT_RAW;
    } else if (!photoPath.isEmpty() && QFileInfo::exists(photoPath)) {
        const QByteArray utf8 = photoPath.toUtf8();
        if (sony2fuji_inspect_raw_focus_point(utf8.constData(), &focusInfo_) != SONY2FUJI_STATUS_OK) {
            focusInfo_.available = 0;
            focusInfo_.status = SONY2FUJI_FOCUS_POINT_UNAVAILABLE;
        }
    }
    updateFocusPointProjection();

    if (splitCompareActive_) {
        owner_->scheduleSplitBeforeRender();
    }
    syncViewportState();
}

void LoupeController::onPhotoCleared() {
    ++splitCompareToken_;
    splitBeforeFrame_.reset();
    exif_ = {};
    focusInfo_ = {};
    focusInfo_.version = SONY2FUJI_FOCUS_POINT_INFO_VERSION;
    focusInfo_.struct_size = sizeof(focusInfo_);
    focusProj_ = {};
    focusProj_.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    focusProj_.struct_size = sizeof(focusProj_);
    shadowClipCount_ = 0u;
    highlightClipCount_ = 0u;
    totalAnalyzedPixels_ = 0u;
    lastAfterClipFallback_ = {};
    lastBeforeClipFallback_ = {};
    scheduledAfterClipFallback_ = {};
    scheduledBeforeClipFallback_ = {};

    if (splitCompareActive_) {
        splitCompareActive_ = false;
        emit splitCompareChanged();
    }
    if (owner_->viewport_) {
        owner_->viewport_->clearCompareFrame();
        owner_->viewport_->setSplitCompareActive(false);
    }
    emit metadataChanged();
    emit focusPointChanged();
    emit clippingChanged();
}

void LoupeController::onGeometryOrLensChanged() {
    ++splitCompareToken_;
    splitBeforeFrame_.reset();
    if (owner_->viewport_) {
        owner_->viewport_->clearCompareFrame();
    }
    updateFocusPointProjection();
    emit metadataChanged();
    if (splitCompareActive_ && owner_->hasPhoto_) {
        owner_->scheduleSplitBeforeRender();
    }
}

void LoupeController::onProcessingSettingsChanged() {
    ++splitCompareToken_;
    splitBeforeFrame_.reset();
    owner_->neutralFrame_.reset();
    if (owner_->viewport_) {
        owner_->viewport_->clearCompareFrame();
    }
    if (splitCompareActive_ && owner_->hasPhoto_) {
        owner_->scheduleSplitBeforeRender();
    } else if (owner_->comparingBefore_ && owner_->hasPhoto_) {
        owner_->scheduleNeutralCompareRender();
    }
}

void LoupeController::onFrameSettled(const std::shared_ptr<const RenderedFrame>& frame) {
    if (!frame || frame->photoEpoch != owner_->photoEpoch_) return;
    if (frame->hasHistogram) {
        shadowClipCount_ = frame->shadowClipPixels;
        highlightClipCount_ = frame->highlightClipPixels;
        totalAnalyzedPixels_ = frame->totalPixels;
        emit clippingChanged();
    }
    emit metadataChanged();
    if (clippingWarningsEnabled_ && !frame->hasClippingMask && !frame->interactive) {
        requestOnDemandClippingForFrame(frame, false);
    }
}

void LoupeController::onSplitBeforeFrameReady(const std::shared_ptr<const RenderedFrame>& frame) {
    if (!frame || frame->photoEpoch != owner_->photoEpoch_ || frame->compareToken != splitCompareToken_) return;
    splitBeforeFrame_ = frame;
    if (owner_->viewport_ && splitCompareActive_) {
        owner_->viewport_->submitCompareFrame(splitBeforeFrame_);
        owner_->viewport_->setSplitCompareActive(true);
    }
    if (clippingWarningsEnabled_ && !frame->hasClippingMask) {
        requestOnDemandClippingForFrame(frame, true);
    }
    emit splitCompareChanged();
}

void LoupeController::onClippingMaskReady(
    uint64_t photoEpoch,
    uint64_t paramEpoch,
    bool isCompare,
    uint64_t compareToken,
    bool isNeutral,
    const QImage& mask
) {
    if (photoEpoch != owner_->photoEpoch_ || mask.isNull()) return;
    if (isCompare && compareToken != splitCompareToken_) return;
    if (owner_->viewport_) {
        owner_->viewport_->submitClippingMask(photoEpoch, paramEpoch, isCompare, compareToken, isNeutral, mask);
    }
}

void LoupeController::syncViewportState() {
    if (!owner_->viewport_) return;
    owner_->viewport_->setClippingOverlayVisible(clippingWarningsEnabled_);
    owner_->viewport_->setSplitPosition(splitPosition_);
    const bool showSplit = splitCompareActive_ && !owner_->comparingBefore_ && !owner_->cropToolActive_;
    if (showSplit && splitBeforeFrame_ && splitBeforeFrame_->photoEpoch == owner_->photoEpoch_) {
        owner_->viewport_->submitCompareFrame(splitBeforeFrame_);
    }
    owner_->viewport_->setSplitCompareActive(showSplit);
}

bool LoupeController::handleEscape() {
    if (splitCompareActive_) {
        setSplitCompareActive(false);
        return true;
    }
    return false;
}

QString LoupeController::statusBarColorLabel() const {
    if (colorMonitor_.softProofEnabled()) {
        return QStringLiteral("%1: %2").arg(
            owner_->trKey(QStringLiteral("软打样")),
            colorMonitor_.activeProofLabel()
        );
    }
    return colorMonitor_.activeDisplayLabel();
}

QString LoupeController::softProofBannerText() const {
    return QStringLiteral("%1 · %2").arg(
        owner_->trKey(QStringLiteral("软打样预览")),
        colorMonitor_.activeProofLabel()
    );
}

QString LoupeController::shadowClipPctText() const {
    return formatClipPct(shadowClipCount_, totalAnalyzedPixels_);
}

QString LoupeController::highlightClipPctText() const {
    return formatClipPct(highlightClipCount_, totalAnalyzedPixels_);
}

QString LoupeController::cameraText() const {
    if (!exif_.cameraText.isEmpty()) return exif_.cameraText;
    const QString make = owner_->lensReport_.cameraMake.trimmed();
    const QString model = owner_->lensReport_.cameraModel.trimmed();
    if (make.isEmpty()) return model;
    if (model.isEmpty()) return make;
    return model.startsWith(make, Qt::CaseInsensitive) ? model : QStringLiteral("%1 %2").arg(make, model);
}

QString LoupeController::lensText() const {
    if (!exif_.lensText.isEmpty()) return exif_.lensText;
    return owner_->lensReport_.lensModel.trimmed();
}

QString LoupeController::dimensionsMpText() const {
    const int w = owner_->nativeWidth_ > 0u ? static_cast<int>(owner_->nativeWidth_) : owner_->imageWidth_;
    const int h = owner_->nativeHeight_ > 0u ? static_cast<int>(owner_->nativeHeight_) : owner_->imageHeight_;
    return ExifMetadataFormatter::formatDimensionsMp(w, h);
}

QString LoupeController::focusSourceLabel() const {
    return focusSourceName(focusInfo_.source);
}

QString LoupeController::focusStatusMessage() const {
    if (focusInfo_.available != 0) {
        if (focusProj_.visible != 0) {
            return focusSourceLabel();
        }
        return owner_->trKey(QStringLiteral("对焦点已位于裁切区域外"));
    }
    switch (focusInfo_.status) {
        case SONY2FUJI_FOCUS_POINT_MANUAL_FOCUS:
            return owner_->trKey(QStringLiteral("对焦点不可用：手动对焦"));
        case SONY2FUJI_FOCUS_POINT_NO_AF_METADATA:
            return owner_->trKey(QStringLiteral("对焦点不可用：无对焦元数据"));
        case SONY2FUJI_FOCUS_POINT_UNSUPPORTED_FORMAT:
            return owner_->trKey(QStringLiteral("对焦点不可用：暂不支持该机型的对焦点格式"));
        case SONY2FUJI_FOCUS_POINT_OUTSIDE_CROP:
            return owner_->trKey(QStringLiteral("对焦点已位于裁切区域外"));
        case SONY2FUJI_FOCUS_POINT_NOT_RAW:
            return owner_->trKey(QStringLiteral("仅 RAW 照片支持对焦点显示"));
        case SONY2FUJI_FOCUS_POINT_AVAILABLE:
            return focusSourceLabel();
        case SONY2FUJI_FOCUS_POINT_UNAVAILABLE:
        default:
            return owner_->trKey(QStringLiteral("对焦点不可用"));
    }
}

void LoupeController::refreshSystemColorProfile() {
    const auto prev = colorMonitor_.buildPipelineConfig();
    colorMonitor_.refreshSystemProfile();
    colorErrorMessage_.clear();
    emit colorProfileChanged();
    if (colorMonitor_.buildPipelineConfig() != prev) {
        applyColorPipelineChange();
    }
}

void LoupeController::setDisplayProfileMode(int mode) {
    const auto prev = colorMonitor_.buildPipelineConfig();
    if (!colorMonitor_.setDisplayMode(static_cast<DisplayProfileMode>(mode))) {
        return;
    }
    colorErrorMessage_.clear();
    emit colorProfileChanged();
    if (colorMonitor_.buildPipelineConfig() != prev) {
        applyColorPipelineChange();
    }
}

bool LoupeController::loadCustomDisplayIcc(const QString& path) {
    const auto prev = colorMonitor_.buildPipelineConfig();
    QString err;
    if (!colorMonitor_.loadCustomDisplayIcc(path, &err)) {
        colorErrorMessage_ = owner_->trKey(err);
        emit colorProfileChanged();
        return false;
    }
    colorErrorMessage_.clear();
    emit colorProfileChanged();
    if (colorMonitor_.buildPipelineConfig() != prev) {
        applyColorPipelineChange();
    }
    return true;
}

bool LoupeController::loadCustomDisplayIccUrl(const QUrl& url) {
    return loadCustomDisplayIcc(localPathFromUrl(url));
}

void LoupeController::setSoftProofEnabled(bool enabled) {
    if (colorMonitor_.softProofEnabled() == enabled) return;
    const auto prev = colorMonitor_.buildPipelineConfig();
    colorMonitor_.setSoftProofEnabled(enabled);
    emit colorProfileChanged();
    if (colorMonitor_.buildPipelineConfig() != prev) {
        applyColorPipelineChange();
    }
}

void LoupeController::toggleSoftProof() {
    setSoftProofEnabled(!colorMonitor_.softProofEnabled());
}

void LoupeController::setSoftProofGamut(int gamut) {
    const auto prev = colorMonitor_.buildPipelineConfig();
    if (!colorMonitor_.setSoftProofGamut(static_cast<SoftProofGamut>(gamut))) {
        return;
    }
    colorErrorMessage_.clear();
    emit colorProfileChanged();
    if (colorMonitor_.buildPipelineConfig() != prev) {
        applyColorPipelineChange();
    }
}

bool LoupeController::loadCustomProofIcc(const QString& path) {
    const auto prev = colorMonitor_.buildPipelineConfig();
    QString err;
    if (!colorMonitor_.loadCustomProofIcc(path, &err)) {
        colorErrorMessage_ = owner_->trKey(err);
        emit colorProfileChanged();
        return false;
    }
    colorErrorMessage_.clear();
    emit colorProfileChanged();
    if (colorMonitor_.buildPipelineConfig() != prev) {
        applyColorPipelineChange();
    }
    return true;
}

bool LoupeController::loadCustomProofIccUrl(const QUrl& url) {
    return loadCustomProofIcc(localPathFromUrl(url));
}

void LoupeController::applyColorPipelineChange() {
    ++splitCompareToken_;
    owner_->neutralFrame_.reset();
    splitBeforeFrame_.reset();
    if (owner_->viewport_) {
        owner_->viewport_->clearCompareFrame();
    }
    if (!owner_->hasPhoto_) return;
    owner_->scheduleRender(false);
    if (splitCompareActive_) {
        owner_->scheduleSplitBeforeRender();
    } else if (owner_->comparingBefore_) {
        owner_->scheduleNeutralCompareRender();
    }
}

void LoupeController::setClippingWarningsEnabled(bool enabled) {
    if (clippingWarningsEnabled_ == enabled) return;
    clippingWarningsEnabled_ = enabled;
    if (!clippingWarningsEnabled_) {
        lastAfterClipFallback_ = {};
        lastBeforeClipFallback_ = {};
        scheduledAfterClipFallback_ = {};
        scheduledBeforeClipFallback_ = {};
    }
    if (owner_->viewport_) {
        owner_->viewport_->setClippingOverlayVisible(clippingWarningsEnabled_);
    }
    emit clippingChanged();

    if (clippingWarningsEnabled_ && owner_->hasPhoto_) {
        const auto& active = (owner_->comparingBefore_ && owner_->neutralFrame_)
            ? owner_->neutralFrame_
            : owner_->latestEditedFrame_;
        if (active && active->photoEpoch == owner_->photoEpoch_ && !active->hasClippingMask) {
            requestOnDemandClippingForFrame(active, false);
        }
        if (splitCompareActive_ && splitBeforeFrame_ &&
            splitBeforeFrame_->photoEpoch == owner_->photoEpoch_ &&
            !splitBeforeFrame_->hasClippingMask) {
            requestOnDemandClippingForFrame(splitBeforeFrame_, true);
        }
    }
}

void LoupeController::toggleClippingWarnings() {
    setClippingWarningsEnabled(!clippingWarningsEnabled_);
}

void LoupeController::setSplitCompareActive(bool active) {
    if (!owner_->hasPhoto_) active = false;
    if (splitCompareActive_ == active) return;
    if (active) {
        owner_->exitCropToolInternal(true);
        owner_->clearMaskPreviews(true);
        if (owner_->localTools_ && owner_->localTools_->activeTool() != 0) {
            owner_->localTools_->deactivateTools();
        }
        if (owner_->comparingBefore_) {
            owner_->setComparingBefore(false);
        }
    }
    splitCompareActive_ = active;
    emit splitCompareChanged();

    if (splitCompareActive_) {
        if (splitBeforeFrame_ && splitBeforeFrame_->photoEpoch == owner_->photoEpoch_) {
            syncViewportState();
        } else {
            owner_->scheduleSplitBeforeRender();
        }
    } else {
        if (owner_->viewport_) {
            owner_->viewport_->setSplitCompareActive(false);
        }
    }
}

void LoupeController::toggleSplitCompare() {
    setSplitCompareActive(!splitCompareActive_);
}

void LoupeController::setSplitPosition(double pos) {
    const double clamped = std::clamp(std::isfinite(pos) ? pos : 0.5, 0.05, 0.95);
    if (std::abs(clamped - splitPosition_) < 1e-5) return;
    splitPosition_ = clamped;
    if (owner_->viewport_) {
        owner_->viewport_->setSplitPosition(splitPosition_);
    }
    emit splitCompareChanged();
}

void LoupeController::resetSplitPosition() {
    setSplitPosition(0.5);
}

void LoupeController::setFocusOverlayEnabled(bool enabled) {
    if (focusOverlayEnabled_ == enabled) return;
    focusOverlayEnabled_ = enabled;
    if (focusOverlayEnabled_) {
        updateFocusPointProjection();
    }
    emit focusPointChanged();
}

void LoupeController::toggleFocusOverlay() {
    setFocusOverlayEnabled(!focusOverlayEnabled_);
}

void LoupeController::updateFocusPointProjection() {
    focusProj_ = {};
    focusProj_.version = SONY2FUJI_FOCUS_POINT_PROJECTION_VERSION;
    focusProj_.struct_size = sizeof(focusProj_);

    if (focusInfo_.available != 0) {
        const sony2fuji_geometry_config gc = owner_->state_.params.geometry.toFfiGeometryConfig();
        const sony2fuji_perspective_config pc = owner_->state_.params.geometry.toFfiPerspectiveConfig();
        if (sony2fuji_project_focus_point(&focusInfo_, &gc, &pc, &focusProj_) != SONY2FUJI_STATUS_OK) {
            focusProj_.visible = 0;
        }
    }
    emit focusPointChanged();
}

void LoupeController::requestOnDemandClippingForFrame(
    const std::shared_ptr<const RenderedFrame>& frame,
    bool isCompare
) {
    if (!frame || !owner_->worker_) return;
    const QImage src = !frame->gamutImage.isNull() ? frame->gamutImage : frame->resolveCpuImage();
    if (src.isNull()) {
        if (!owner_->hasPhoto_) return;
        const bool isNeutral = !isCompare &&
                               (frame->isNeutralCompare || frame == owner_->neutralFrame_ || owner_->comparingBefore_);
        const ClippingFallbackKey key{
            frame->photoEpoch, frame->paramEpoch, frame->compareToken, isNeutral, isCompare, true
        };
        ClippingFallbackKey& prev = isCompare ? lastBeforeClipFallback_ : lastAfterClipFallback_;
        ClippingFallbackKey& schedPrev = isCompare ? scheduledBeforeClipFallback_ : scheduledAfterClipFallback_;
        if (prev == key || schedPrev == key) return;
        prev = key;
        if (isCompare) {
            owner_->scheduleSplitBeforeRender();
            schedPrev = {owner_->photoEpoch_, owner_->paramEpoch_, splitCompareToken_, false, true, true};
        } else if (isNeutral) {
            owner_->scheduleNeutralCompareRender();
            schedPrev = {owner_->photoEpoch_, owner_->paramEpoch_, owner_->neutralCompareToken_, true, false, true};
        } else {
            owner_->scheduleRender(false);
            schedPrev = {owner_->photoEpoch_, owner_->paramEpoch_, 0u, false, false, true};
        }
        return;
    }
    DevelopJob job{};
    job.type = DevelopJob::Type::ClippingAnalyze;
    job.photoEpoch = frame->photoEpoch;
    job.paramEpoch = frame->paramEpoch;
    job.isNeutralCompare = frame->isNeutralCompare;
    job.isSplitBeforeCompare = isCompare;
    job.compareToken = frame->compareToken;
    job.analyzeSourceImage = src;
    owner_->worker_->enqueueClippingAnalyze(std::move(job));
}

}  // namespace rawlab
