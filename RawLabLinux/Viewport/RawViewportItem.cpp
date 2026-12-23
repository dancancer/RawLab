#include "RawViewportItem.h"

#include <QMetaObject>
#include <QPointer>
#include <QQuickWindow>
#include <QThread>

#include <algorithm>
#include <cmath>

namespace rawlab {

RawViewportItem::RawViewportItem(QQuickItem* parent)
    : QQuickItem(parent), probeBridge_(std::make_shared<ProbeBridge>()) {
    probeBridge_->item = this;
    setFlag(ItemHasContents, true);
    setClip(true);
}

RawViewportItem::~RawViewportItem() {
    {
        std::lock_guard<std::mutex> lock(probeBridge_->mutex);
        probeBridge_->item = nullptr;
    }
    QObject::disconnect(sgInitConn_);
    QObject::disconnect(sgInvalidConn_);
}

DmabufContextCaps RawViewportItem::dmabufContextCaps() const {
    std::lock_guard<std::mutex> lock(capsMutex_);
    return dmabufCaps_;
}

void RawViewportItem::applyProbedCapsThroughBridge(
    const std::shared_ptr<ProbeBridge>& bridge,
    const DmabufContextCaps& caps
) {
    if (!bridge) return;
    std::lock_guard<std::mutex> lock(bridge->mutex);
    RawViewportItem* self = bridge->item;
    if (self == nullptr) return;
    bool changed = false;
    {
        std::lock_guard<std::mutex> capsLock(self->capsMutex_);
        if (self->dmabufCaps_ != caps) {
            self->dmabufCaps_ = caps;
            changed = true;
        }
    }
    self->dmabufProbedOnRenderThread_.store(true, std::memory_order_release);
    const bool prev = self->dmabufImportCapable_.exchange(caps.canImport, std::memory_order_acq_rel);
    if (prev != caps.canImport || changed) {
        const bool canImport = caps.canImport;
        QMetaObject::invokeMethod(
            self,
            [bridge, canImport] {
                RawViewportItem* target = nullptr;
                {
                    std::lock_guard<std::mutex> lk(bridge->mutex);
                    target = bridge->item;
                }
                if (target) emit target->dmabufCapabilityChanged(canImport);
            },
            Qt::QueuedConnection
        );
    }
}

void RawViewportItem::handleDmabufImportFailureOnRenderThread() {
    DmabufContextCaps cleared{};
    {
        std::lock_guard<std::mutex> capsLock(capsMutex_);
        cleared = dmabufCaps_;
        cleared.canImport = false;
        dmabufCaps_ = cleared;
    }
    const bool prevCapable = dmabufImportCapable_.exchange(false, std::memory_order_acq_rel);
    auto bridge = probeBridge_;
    QMetaObject::invokeMethod(
        this,
        [bridge, prevCapable] {
            RawViewportItem* target = nullptr;
            {
                std::lock_guard<std::mutex> lk(bridge->mutex);
                target = bridge->item;
            }
            if (target && prevCapable) {
                emit target->dmabufCapabilityChanged(false);
                std::lock_guard<std::mutex> lk(bridge->mutex);
                target = bridge->item;
            }
            if (target) {
                emit target->dmabufImportFailed();
            }
        },
        Qt::QueuedConnection
    );
}

void RawViewportItem::itemChange(ItemChange change, const ItemChangeData& value) {
    QQuickItem::itemChange(change, value);
    if (change != ItemSceneChange) return;
    QObject::disconnect(sgInitConn_);
    QObject::disconnect(sgInvalidConn_);
    dmabufProbedOnRenderThread_.store(false, std::memory_order_release);
    const bool prevCapable = dmabufImportCapable_.exchange(false, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> capsLock(capsMutex_);
        dmabufCaps_ = {};
    }
    if (prevCapable) {
        emit dmabufCapabilityChanged(false);
    }
    if (QQuickWindow* win = value.window) {
        auto bridge = probeBridge_;
        sgInitConn_ = connect(
            win, &QQuickWindow::sceneGraphInitialized, this,
            [bridge, win] {
                const DmabufContextCaps caps = LinuxDmabufSurface::probeCurrentContext(win);
                applyProbedCapsThroughBridge(bridge, caps);
            },
            Qt::DirectConnection
        );
        sgInvalidConn_ = connect(
            win, &QQuickWindow::sceneGraphInvalidated, this,
            [bridge] {
                std::lock_guard<std::mutex> lock(bridge->mutex);
                RawViewportItem* self = bridge->item;
                if (!self) return;
                self->dmabufProbedOnRenderThread_.store(false, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> capsLock(self->capsMutex_);
                    self->dmabufCaps_ = {};
                }
                const bool prev = self->dmabufImportCapable_.exchange(false, std::memory_order_acq_rel);
                if (prev) {
                    QMetaObject::invokeMethod(
                        self,
                        [bridge] {
                            RawViewportItem* target = nullptr;
                            {
                                std::lock_guard<std::mutex> lk(bridge->mutex);
                                target = bridge->item;
                            }
                            if (target) emit target->dmabufCapabilityChanged(false);
                        },
                        Qt::QueuedConnection
                    );
                }
            },
            Qt::DirectConnection
        );
    }
}

void RawViewportItem::probeAndNotifyDmabufCapability(QQuickWindow* win) {
    const DmabufContextCaps caps = LinuxDmabufSurface::probeCurrentContext(win);
    applyProbedCapsThroughBridge(probeBridge_, caps);
}

bool RawViewportItem::submitFrame(std::shared_ptr<const RenderedFrame> frame, bool allowEpochOverride) {
    if (!frame || !frame->hasPixelPayload()) return false;

    int newImgW = 0;
    int newImgH = 0;
    int newLogW = 0;
    int newLogH = 0;
    bool roiInvalidated = false;
    bool nextHasClip = false;
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (frame->photoEpoch < minAcceptedPhotoEpoch_) return false;
        if (!allowEpochOverride) {
            if (frame->photoEpoch < highestPhotoEpoch_) return false;
            if (frame->photoEpoch == highestPhotoEpoch_ && frame->paramEpoch < highestParamEpoch_) return false;
            highestPhotoEpoch_ = frame->photoEpoch;
            highestParamEpoch_ = frame->paramEpoch;
        }
        newImgW = frame->frameWidth();
        newImgH = frame->frameHeight();
        newLogW = frame->nativeWidth > 0u ? static_cast<int>(frame->nativeWidth) : newImgW;
        newLogH = frame->nativeHeight > 0u ? static_cast<int>(frame->nativeHeight) : newImgH;
        pendingFrame_ = std::move(frame);
        frameDirty_ = true;
        clearPending_ = false;

        if (pendingFrame_->hasClippingMask && !pendingFrame_->clippingMaskImage.isNull()) {
            pendingClippingMask_ = pendingFrame_->clippingMaskImage;
            clippingMaskPhotoEpoch_ = pendingFrame_->photoEpoch;
            clippingMaskParamEpoch_ = pendingFrame_->paramEpoch;
            clippingMaskIsNeutral_ = pendingFrame_->isNeutralCompare;
            clippingMaskDirty_ = true;
        } else if (pendingFrame_->isMaskPreview ||
                   clippingMaskPhotoEpoch_ != pendingFrame_->photoEpoch ||
                   clippingMaskParamEpoch_ != pendingFrame_->paramEpoch ||
                   clippingMaskIsNeutral_ != pendingFrame_->isNeutralCompare) {
            pendingClippingMask_ = QImage();
            displayedClippingMask_ = QImage();
            clippingMaskPhotoEpoch_ = 0u;
            clippingMaskParamEpoch_ = 0u;
            clippingMaskIsNeutral_ = false;
            clippingMaskDirty_ = false;
        }
        nextHasClip = !pendingClippingMask_.isNull() || !displayedClippingMask_.isNull();

        auto roiMismatches = [&](const std::shared_ptr<const DetailRoiFrame>& r) {
            return r && (r->photoEpoch != pendingFrame_->photoEpoch ||
                         r->paramEpoch != pendingFrame_->paramEpoch ||
                         pendingFrame_->isMaskPreview);
        };
        if (roiMismatches(displayedRoi_) || roiMismatches(pendingRoi_)) {
            pendingRoi_.reset();
            displayedRoi_.reset();
            roiDirty_ = false;
            roiClearPending_ = true;
            roiInvalidated = true;
        }
    }

    if (QThread::currentThread() == thread()) {
        const bool metaChanged = !hasFrame_ || imageWidth_ != newImgW || imageHeight_ != newImgH ||
                                 logicalWidth_ != newLogW || logicalHeight_ != newLogH;
        hasFrame_ = true;
        imageWidth_ = newImgW;
        imageHeight_ = newImgH;
        logicalWidth_ = newLogW;
        logicalHeight_ = newLogH;
        if (metaChanged) {
            emit frameMetadataChanged();
            emit effectiveFitScaleChanged();
            emit targetImageRectChanged();
        }
        if (hasClippingMask_ != nextHasClip) {
            hasClippingMask_ = nextHasClip;
            emit clippingOverlayChanged();
        }
        if (roiInvalidated && (hasDetailRoi_ || detailRoiParamEpoch_ != 0u)) {
            hasDetailRoi_ = false;
            detailRoiParamEpoch_ = 0u;
            emit detailRoiChanged();
        }
        update();
    } else {
        QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
    }
    return true;
}

bool RawViewportItem::submitCompareFrame(std::shared_ptr<const RenderedFrame> frame) {
    if (!frame || !frame->hasPixelPayload()) return false;
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (frame->photoEpoch < minAcceptedPhotoEpoch_) return false;
        pendingCompareFrame_ = std::move(frame);
        compareFrameDirty_ = true;
        compareClearPending_ = false;
        if (pendingCompareFrame_->hasClippingMask && !pendingCompareFrame_->clippingMaskImage.isNull()) {
            pendingBeforeClippingMask_ = pendingCompareFrame_->clippingMaskImage;
            beforeClippingPhotoEpoch_ = pendingCompareFrame_->photoEpoch;
            beforeClippingCompareToken_ = pendingCompareFrame_->compareToken;
            beforeClippingMaskDirty_ = true;
        } else if (beforeClippingPhotoEpoch_ != pendingCompareFrame_->photoEpoch ||
                   beforeClippingCompareToken_ != pendingCompareFrame_->compareToken) {
            pendingBeforeClippingMask_ = QImage();
            displayedBeforeClippingMask_ = QImage();
            beforeClippingPhotoEpoch_ = 0u;
            beforeClippingCompareToken_ = 0u;
            beforeClippingMaskDirty_ = false;
        }
    }
    if (QThread::currentThread() == thread()) {
        if (!hasCompareFrame_) {
            hasCompareFrame_ = true;
            emit compareStateChanged();
        }
        update();
    } else {
        QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
    }
    return true;
}

void RawViewportItem::clearCompareFrame() {
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        pendingCompareFrame_.reset();
        displayedCompareFrame_.reset();
        compareFrameDirty_ = false;
        compareClearPending_ = true;
        pendingBeforeClippingMask_ = QImage();
        displayedBeforeClippingMask_ = QImage();
        beforeClippingPhotoEpoch_ = 0u;
        beforeClippingCompareToken_ = 0u;
        beforeClippingMaskDirty_ = false;
    }
    if (hasCompareFrame_) {
        hasCompareFrame_ = false;
        emit compareStateChanged();
    }
    if (QThread::currentThread() == thread()) {
        update();
    } else {
        QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
    }
}

bool RawViewportItem::submitClippingMask(
    uint64_t photoEpoch,
    uint64_t paramEpoch,
    bool isCompare,
    uint64_t compareToken,
    bool isNeutral,
    const QImage& mask
) {
    if (mask.isNull()) return false;
    bool nextHasClip = false;
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (photoEpoch < minAcceptedPhotoEpoch_) return false;
        if (isCompare) {
            const auto& cmp = pendingCompareFrame_ ? pendingCompareFrame_ : displayedCompareFrame_;
            if (!cmp || cmp->photoEpoch != photoEpoch || cmp->compareToken != compareToken) return false;
            pendingBeforeClippingMask_ = mask;
            beforeClippingPhotoEpoch_ = photoEpoch;
            beforeClippingCompareToken_ = compareToken;
            beforeClippingMaskDirty_ = true;
        } else {
            const auto& base = pendingFrame_ ? pendingFrame_ : displayedFrame_;
            if (!base || base->isMaskPreview ||
                base->photoEpoch != photoEpoch || base->paramEpoch != paramEpoch ||
                base->isNeutralCompare != isNeutral) {
                return false;
            }
            pendingClippingMask_ = mask;
            clippingMaskPhotoEpoch_ = photoEpoch;
            clippingMaskParamEpoch_ = paramEpoch;
            clippingMaskIsNeutral_ = isNeutral;
            clippingMaskDirty_ = true;
        }
        nextHasClip = !pendingClippingMask_.isNull() || !displayedClippingMask_.isNull();
    }
    if (QThread::currentThread() == thread()) {
        if (hasClippingMask_ != nextHasClip) {
            hasClippingMask_ = nextHasClip;
            emit clippingOverlayChanged();
        }
        update();
    } else {
        QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
    }
    return true;
}

bool RawViewportItem::submitDetailRoi(std::shared_ptr<const DetailRoiFrame> roi) {
    if (!roi || roi->image.isNull() || roi->normX1 <= roi->normX0 || roi->normY1 <= roi->normY0) {
        return false;
    }
    uint64_t roiEpoch = 0u;
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (roi->photoEpoch < minAcceptedPhotoEpoch_) return false;
        const auto& base = pendingFrame_ ? pendingFrame_ : displayedFrame_;
        if (!base || base->isMaskPreview ||
            base->photoEpoch != roi->photoEpoch || base->paramEpoch != roi->paramEpoch) {
            return false;
        }
        roiEpoch = roi->paramEpoch;
        pendingRoi_ = std::move(roi);
        roiDirty_ = true;
        roiClearPending_ = false;
    }
    if (QThread::currentThread() == thread()) {
        if (!hasDetailRoi_ || detailRoiParamEpoch_ != roiEpoch) {
            hasDetailRoi_ = true;
            detailRoiParamEpoch_ = roiEpoch;
            emit detailRoiChanged();
        }
        update();
    } else {
        QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
    }
    return true;
}

void RawViewportItem::clearDetailRoi() {
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        pendingRoi_.reset();
        displayedRoi_.reset();
        roiDirty_ = false;
        roiClearPending_ = true;
    }
    const bool changed = hasDetailRoi_ || detailRoiParamEpoch_ != 0u;
    hasDetailRoi_ = false;
    detailRoiParamEpoch_ = 0u;
    if (changed) emit detailRoiChanged();
    if (QThread::currentThread() == thread()) {
        update();
    } else {
        QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
    }
}

void RawViewportItem::clearFrame(uint64_t newPhotoEpoch) {
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (newPhotoEpoch > minAcceptedPhotoEpoch_) minAcceptedPhotoEpoch_ = newPhotoEpoch;
        if (newPhotoEpoch > highestPhotoEpoch_) {
            highestPhotoEpoch_ = newPhotoEpoch;
            highestParamEpoch_ = 0u;
        }
        pendingFrame_.reset();
        displayedFrame_.reset();
        pendingCompareFrame_.reset();
        displayedCompareFrame_.reset();
        pendingRoi_.reset();
        displayedRoi_.reset();
        pendingClippingMask_ = QImage();
        displayedClippingMask_ = QImage();
        clippingMaskPhotoEpoch_ = 0u;
        clippingMaskParamEpoch_ = 0u;
        clippingMaskIsNeutral_ = false;
        pendingBeforeClippingMask_ = QImage();
        displayedBeforeClippingMask_ = QImage();
        beforeClippingPhotoEpoch_ = 0u;
        beforeClippingCompareToken_ = 0u;
        frameDirty_ = false;
        compareFrameDirty_ = false;
        compareClearPending_ = true;
        clippingMaskDirty_ = false;
        beforeClippingMaskDirty_ = false;
        roiDirty_ = false;
        roiClearPending_ = true;
        clearPending_ = true;
    }

    const bool changed = hasFrame_ || imageWidth_ != 0 || imageHeight_ != 0 ||
                         logicalWidth_ != 0 || logicalHeight_ != 0 ||
                         displayedPhotoEpoch_ != 0u || displayedParamEpoch_ != 0u;
    const bool roiChanged = hasDetailRoi_ || detailRoiParamEpoch_ != 0u;
    const bool cmpChanged = hasCompareFrame_;
    const bool clipChanged = hasClippingMask_;
    hasFrame_ = false;
    hasCompareFrame_ = false;
    hasClippingMask_ = false;
    hasDetailRoi_ = false;
    detailRoiParamEpoch_ = 0u;
    imageWidth_ = 0;
    imageHeight_ = 0;
    logicalWidth_ = 0;
    logicalHeight_ = 0;
    displayedPhotoEpoch_ = 0u;
    displayedParamEpoch_ = 0u;
    if (changed) {
        emit frameMetadataChanged();
        emit effectiveFitScaleChanged();
        emit targetImageRectChanged();
    }
    if (cmpChanged) emit compareStateChanged();
    if (clipChanged) emit clippingOverlayChanged();
    if (roiChanged) emit detailRoiChanged();
    update();
}

void RawViewportItem::setZoomScale(double scale) {
    const double clamped = std::clamp(std::isfinite(scale) ? scale : 1.0, 0.1, 16.0);
    if (std::abs(clamped - zoomScale_) < 1e-6) return;
    zoomScale_ = clamped;
    emit viewportTransformChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setFitMode(bool fit) {
    if (fit == fitMode_) return;
    fitMode_ = fit;
    emit viewportTransformChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setPanX(double x) {
    const double clean = std::isfinite(x) ? x : 0.0;
    if (std::abs(clean - panX_) < 1e-6) return;
    panX_ = clean;
    emit viewportTransformChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setPanY(double y) {
    const double clean = std::isfinite(y) ? y : 0.0;
    if (std::abs(clean - panY_) < 1e-6) return;
    panY_ = clean;
    emit viewportTransformChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setCanvasMargin(double margin) {
    const double clamped = std::clamp(std::isfinite(margin) ? margin : 0.0, 0.0, 128.0);
    if (std::abs(clamped - canvasMargin_) < 1e-6) return;
    canvasMargin_ = clamped;
    emit viewportTransformChanged();
    emit effectiveFitScaleChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setSplitCompareActive(bool active) {
    if (active == splitCompareActive_) return;
    splitCompareActive_ = active;
    emit compareStateChanged();
    update();
}

void RawViewportItem::setSplitPosition(double pos) {
    const double clamped = std::clamp(std::isfinite(pos) ? pos : 0.5, 0.05, 0.95);
    if (std::abs(clamped - splitPosition_) < 1e-5) return;
    splitPosition_ = clamped;
    emit compareStateChanged();
    update();
}

void RawViewportItem::setClippingOverlayVisible(bool visible) {
    if (visible == clippingOverlayVisible_) return;
    clippingOverlayVisible_ = visible;
    emit clippingOverlayChanged();
    update();
}

double RawViewportItem::effectiveFitScale() const noexcept {
    const int lw = logicalWidth_ > 0 ? logicalWidth_ : imageWidth_;
    const int lh = logicalHeight_ > 0 ? logicalHeight_ : imageHeight_;
    if (!hasFrame_ || lw <= 0 || lh <= 0) return 1.0;
    return computeFitScale(lw, lh);
}

QRectF RawViewportItem::targetImageRect() const noexcept {
    const int lw = logicalWidth_ > 0 ? logicalWidth_ : imageWidth_;
    const int lh = logicalHeight_ > 0 ? logicalHeight_ : imageHeight_;
    if (!hasFrame_ || lw <= 0 || lh <= 0) return {};
    return computeTargetRect(lw, lh);
}

QRectF RawViewportItem::visibleNormalizedRect(double overscanRatio) const noexcept {
    const int lw = logicalWidth_ > 0 ? logicalWidth_ : imageWidth_;
    const int lh = logicalHeight_ > 0 ? logicalHeight_ : imageHeight_;
    if (!hasFrame_ || lw <= 0 || lh <= 0 || width() <= 0.0 || height() <= 0.0) {
        return QRectF(0.0, 0.0, 1.0, 1.0);
    }
    const QRectF target = computeTargetRect(lw, lh);
    if (target.width() <= 1e-3 || target.height() <= 1e-3) return QRectF(0.0, 0.0, 1.0, 1.0);
    const double vx0 = std::clamp((0.0 - target.x()) / target.width(), 0.0, 1.0);
    const double vy0 = std::clamp((0.0 - target.y()) / target.height(), 0.0, 1.0);
    const double vx1 = std::clamp((width() - target.x()) / target.width(), 0.0, 1.0);
    const double vy1 = std::clamp((height() - target.y()) / target.height(), 0.0, 1.0);
    if (vx1 <= vx0 || vy1 <= vy0) return {};
    const double padX = (vx1 - vx0) * std::max(0.0, overscanRatio);
    const double padY = (vy1 - vy0) * std::max(0.0, overscanRatio);
    const double x0 = std::clamp(vx0 - padX, 0.0, 1.0);
    const double y0 = std::clamp(vy0 - padY, 0.0, 1.0);
    const double x1 = std::clamp(vx1 + padX, 0.0, 1.0);
    const double y1 = std::clamp(vy1 + padY, 0.0, 1.0);
    return QRectF(x0, y0, std::max(0.0, x1 - x0), std::max(0.0, y1 - y0));
}

void RawViewportItem::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) {
        emit effectiveFitScaleChanged();
        emit targetImageRectChanged();
        update();
    }
}

uint64_t RawViewportItem::highestSubmittedPhotoEpoch() const noexcept {
    std::lock_guard<std::mutex> lock(frameMutex_);
    return highestPhotoEpoch_;
}

uint64_t RawViewportItem::highestSubmittedParamEpoch() const noexcept {
    std::lock_guard<std::mutex> lock(frameMutex_);
    return highestParamEpoch_;
}

std::shared_ptr<const RenderedFrame> RawViewportItem::submittedFrame() const noexcept {
    std::lock_guard<std::mutex> lock(frameMutex_);
    return pendingFrame_ ? pendingFrame_ : displayedFrame_;
}

std::shared_ptr<const RenderedFrame> RawViewportItem::submittedCompareFrame() const noexcept {
    std::lock_guard<std::mutex> lock(frameMutex_);
    return pendingCompareFrame_ ? pendingCompareFrame_ : displayedCompareFrame_;
}

std::shared_ptr<const DetailRoiFrame> RawViewportItem::submittedDetailRoi() const noexcept {
    std::lock_guard<std::mutex> lock(frameMutex_);
    return pendingRoi_ ? pendingRoi_ : displayedRoi_;
}

double RawViewportItem::computeFitScale(int imgW, int imgH) const noexcept {
    if (imgW <= 0 || imgH <= 0 || width() <= 0.0 || height() <= 0.0) return 1.0;
    const double margin = std::min({canvasMargin_, width() * 0.4, height() * 0.4});
    const double availW = std::max(1.0, width() - 2.0 * margin);
    const double availH = std::max(1.0, height() - 2.0 * margin);
    return std::min(availW / static_cast<double>(imgW), availH / static_cast<double>(imgH));
}

QRectF RawViewportItem::computeTargetRect(int imgW, int imgH) const noexcept {
    if (imgW <= 0 || imgH <= 0 || width() <= 0.0 || height() <= 0.0) return {};
    const double fitScale = computeFitScale(imgW, imgH);
    const double scale = fitMode_ ? fitScale : zoomScale_;
    const double drawW = static_cast<double>(imgW) * scale;
    const double drawH = static_cast<double>(imgH) * scale;
    const double offsetX = fitMode_ ? 0.0 : panX_;
    const double offsetY = fitMode_ ? 0.0 : panY_;
    return QRectF((width() - drawW) * 0.5 + offsetX, (height() - drawH) * 0.5 + offsetY, drawW, drawH);
}

void RawViewportItem::notifyUploadedOnGuiThread(
    quint64 photoEpoch,
    quint64 paramEpoch,
    bool interactive,
    int imgW,
    int imgH,
    int logW,
    int logH
) {
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (photoEpoch < minAcceptedPhotoEpoch_) return;
    }
    const bool sizeChanged = !hasFrame_ || imageWidth_ != imgW || imageHeight_ != imgH ||
                             logicalWidth_ != logW || logicalHeight_ != logH;
    const bool metaChanged = sizeChanged ||
                             displayedPhotoEpoch_ != photoEpoch || displayedParamEpoch_ != paramEpoch;
    hasFrame_ = true;
    imageWidth_ = imgW;
    imageHeight_ = imgH;
    logicalWidth_ = logW;
    logicalHeight_ = logH;
    displayedPhotoEpoch_ = photoEpoch;
    displayedParamEpoch_ = paramEpoch;
    if (metaChanged) emit frameMetadataChanged();
    if (sizeChanged) {
        emit effectiveFitScaleChanged();
        emit targetImageRectChanged();
    }
    emit frameUploaded(photoEpoch, paramEpoch, interactive);
}

void RawViewportItem::notifyRoiUploadedOnGuiThread(quint64 photoEpoch, quint64 paramEpoch) {
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (photoEpoch < minAcceptedPhotoEpoch_ || roiClearPending_) return;
        const auto& activeRoi = pendingRoi_ ? pendingRoi_ : displayedRoi_;
        if (!activeRoi || activeRoi->photoEpoch != photoEpoch || activeRoi->paramEpoch != paramEpoch) return;
    }
    const bool changed = !hasDetailRoi_ || detailRoiParamEpoch_ != paramEpoch;
    hasDetailRoi_ = true;
    detailRoiParamEpoch_ = paramEpoch;
    if (changed) emit detailRoiChanged();
    emit detailRoiUploaded(photoEpoch, paramEpoch);
}

}  // namespace rawlab
