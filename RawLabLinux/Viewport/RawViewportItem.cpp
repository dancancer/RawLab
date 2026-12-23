#include "RawViewportItem.h"

#include <QMetaObject>
#include <QQuickWindow>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QThread>

#include <algorithm>
#include <cmath>

namespace rawlab {

RawViewportItem::RawViewportItem(QQuickItem* parent) : QQuickItem(parent) {
    setFlag(ItemHasContents, true);
    setClip(true);
}

RawViewportItem::~RawViewportItem() = default;

bool RawViewportItem::submitFrame(std::shared_ptr<const RenderedFrame> frame, bool allowEpochOverride) {
    if (!frame || frame->image.isNull()) {
        return false;
    }

    int newImgW = 0;
    int newImgH = 0;
    int newLogW = 0;
    int newLogH = 0;
    bool roiInvalidated = false;
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (frame->photoEpoch < minAcceptedPhotoEpoch_) {
            return false;
        }
        if (!allowEpochOverride) {
            if (frame->photoEpoch < highestPhotoEpoch_) {
                return false;
            }
            if (frame->photoEpoch == highestPhotoEpoch_ && frame->paramEpoch < highestParamEpoch_) {
                return false;
            }
            highestPhotoEpoch_ = frame->photoEpoch;
            highestParamEpoch_ = frame->paramEpoch;
        }
        newImgW = frame->image.width();
        newImgH = frame->image.height();
        newLogW = frame->nativeWidth > 0u ? static_cast<int>(frame->nativeWidth) : newImgW;
        newLogH = frame->nativeHeight > 0u ? static_cast<int>(frame->nativeHeight) : newImgH;
        pendingFrame_ = std::move(frame);
        frameDirty_ = true;
        clearPending_ = false;
        // Any new base frame with a different photo or param epoch invalidates stale 1:1 ROI tiles (PR #1045).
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

bool RawViewportItem::submitDetailRoi(std::shared_ptr<const DetailRoiFrame> roi) {
    if (!roi || roi->image.isNull() || roi->normX1 <= roi->normX0 || roi->normY1 <= roi->normY0) {
        return false;
    }
    uint64_t roiEpoch = 0u;
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (roi->photoEpoch < minAcceptedPhotoEpoch_) {
            return false;
        }
        const auto& base = pendingFrame_ ? pendingFrame_ : displayedFrame_;
        if (!base || base->isMaskPreview ||
            base->photoEpoch != roi->photoEpoch ||
            base->paramEpoch != roi->paramEpoch) {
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
    if (changed) {
        emit detailRoiChanged();
    }
    if (QThread::currentThread() == thread()) {
        update();
    } else {
        QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
    }
}

void RawViewportItem::clearFrame(uint64_t newPhotoEpoch) {
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (newPhotoEpoch > minAcceptedPhotoEpoch_) {
            minAcceptedPhotoEpoch_ = newPhotoEpoch;
        }
        if (newPhotoEpoch > highestPhotoEpoch_) {
            highestPhotoEpoch_ = newPhotoEpoch;
            highestParamEpoch_ = 0u;
        }
        pendingFrame_.reset();
        displayedFrame_.reset();
        pendingRoi_.reset();
        displayedRoi_.reset();
        frameDirty_ = false;
        roiDirty_ = false;
        roiClearPending_ = true;
        clearPending_ = true;
    }

    const bool changed = hasFrame_ || imageWidth_ != 0 || imageHeight_ != 0 ||
                         logicalWidth_ != 0 || logicalHeight_ != 0 ||
                         displayedPhotoEpoch_ != 0u || displayedParamEpoch_ != 0u;
    const bool roiChanged = hasDetailRoi_ || detailRoiParamEpoch_ != 0u;
    hasFrame_ = false;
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
    if (roiChanged) {
        emit detailRoiChanged();
    }
    update();
}

void RawViewportItem::setZoomScale(double scale) {
    const double clamped = std::clamp(std::isfinite(scale) ? scale : 1.0, 0.1, 16.0);
    if (std::abs(clamped - zoomScale_) < 1e-6) {
        return;
    }
    zoomScale_ = clamped;
    emit viewportTransformChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setFitMode(bool fit) {
    if (fit == fitMode_) {
        return;
    }
    fitMode_ = fit;
    emit viewportTransformChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setPanX(double x) {
    const double clean = std::isfinite(x) ? x : 0.0;
    if (std::abs(clean - panX_) < 1e-6) {
        return;
    }
    panX_ = clean;
    emit viewportTransformChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setPanY(double y) {
    const double clean = std::isfinite(y) ? y : 0.0;
    if (std::abs(clean - panY_) < 1e-6) {
        return;
    }
    panY_ = clean;
    emit viewportTransformChanged();
    emit targetImageRectChanged();
    update();
}

void RawViewportItem::setCanvasMargin(double margin) {
    const double clamped = std::clamp(std::isfinite(margin) ? margin : 0.0, 0.0, 128.0);
    if (std::abs(clamped - canvasMargin_) < 1e-6) {
        return;
    }
    canvasMargin_ = clamped;
    emit viewportTransformChanged();
    emit effectiveFitScaleChanged();
    emit targetImageRectChanged();
    update();
}

double RawViewportItem::effectiveFitScale() const noexcept {
    const int lw = logicalWidth_ > 0 ? logicalWidth_ : imageWidth_;
    const int lh = logicalHeight_ > 0 ? logicalHeight_ : imageHeight_;
    if (!hasFrame_ || lw <= 0 || lh <= 0) {
        return 1.0;
    }
    return computeFitScale(lw, lh);
}

QRectF RawViewportItem::targetImageRect() const noexcept {
    const int lw = logicalWidth_ > 0 ? logicalWidth_ : imageWidth_;
    const int lh = logicalHeight_ > 0 ? logicalHeight_ : imageHeight_;
    if (!hasFrame_ || lw <= 0 || lh <= 0) {
        return {};
    }
    return computeTargetRect(lw, lh);
}

QRectF RawViewportItem::visibleNormalizedRect(double overscanRatio) const noexcept {
    const int lw = logicalWidth_ > 0 ? logicalWidth_ : imageWidth_;
    const int lh = logicalHeight_ > 0 ? logicalHeight_ : imageHeight_;
    if (!hasFrame_ || lw <= 0 || lh <= 0 || width() <= 0.0 || height() <= 0.0) {
        return QRectF(0.0, 0.0, 1.0, 1.0);
    }
    const QRectF target = computeTargetRect(lw, lh);
    if (target.width() <= 1e-3 || target.height() <= 1e-3) {
        return QRectF(0.0, 0.0, 1.0, 1.0);
    }
    const double vx0 = std::clamp((0.0 - target.x()) / target.width(), 0.0, 1.0);
    const double vy0 = std::clamp((0.0 - target.y()) / target.height(), 0.0, 1.0);
    const double vx1 = std::clamp((width() - target.x()) / target.width(), 0.0, 1.0);
    const double vy1 = std::clamp((height() - target.y()) / target.height(), 0.0, 1.0);
    if (vx1 <= vx0 || vy1 <= vy0) {
        return {};
    }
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

std::shared_ptr<const DetailRoiFrame> RawViewportItem::submittedDetailRoi() const noexcept {
    std::lock_guard<std::mutex> lock(frameMutex_);
    return pendingRoi_ ? pendingRoi_ : displayedRoi_;
}

double RawViewportItem::computeFitScale(int imgW, int imgH) const noexcept {
    if (imgW <= 0 || imgH <= 0 || width() <= 0.0 || height() <= 0.0) {
        return 1.0;
    }
    const double margin = std::min({canvasMargin_, width() * 0.4, height() * 0.4});
    const double availW = std::max(1.0, width() - 2.0 * margin);
    const double availH = std::max(1.0, height() - 2.0 * margin);
    return std::min(availW / static_cast<double>(imgW), availH / static_cast<double>(imgH));
}

QRectF RawViewportItem::computeTargetRect(int imgW, int imgH) const noexcept {
    if (imgW <= 0 || imgH <= 0 || width() <= 0.0 || height() <= 0.0) {
        return {};
    }
    const double fitScale = computeFitScale(imgW, imgH);
    const double scale = fitMode_ ? fitScale : zoomScale_;

    const double drawW = static_cast<double>(imgW) * scale;
    const double drawH = static_cast<double>(imgH) * scale;
    const double offsetX = fitMode_ ? 0.0 : panX_;
    const double offsetY = fitMode_ ? 0.0 : panY_;
    const double x = (width() - drawW) * 0.5 + offsetX;
    const double y = (height() - drawH) * 0.5 + offsetY;
    return QRectF(x, y, drawW, drawH);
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
        if (photoEpoch < minAcceptedPhotoEpoch_) {
            return;
        }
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
    if (metaChanged) {
        emit frameMetadataChanged();
    }
    if (sizeChanged) {
        emit effectiveFitScaleChanged();
        emit targetImageRectChanged();
    }
    emit frameUploaded(photoEpoch, paramEpoch, interactive);
}

void RawViewportItem::notifyRoiUploadedOnGuiThread(quint64 photoEpoch, quint64 paramEpoch) {
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (photoEpoch < minAcceptedPhotoEpoch_ || roiClearPending_) {
            return;
        }
        const auto& activeRoi = pendingRoi_ ? pendingRoi_ : displayedRoi_;
        if (!activeRoi || activeRoi->photoEpoch != photoEpoch || activeRoi->paramEpoch != paramEpoch) {
            return;
        }
    }
    const bool changed = !hasDetailRoi_ || detailRoiParamEpoch_ != paramEpoch;
    hasDetailRoi_ = true;
    detailRoiParamEpoch_ = paramEpoch;
    if (changed) {
        emit detailRoiChanged();
    }
    emit detailRoiUploaded(photoEpoch, paramEpoch);
}

QSGNode* RawViewportItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) {
    QQuickWindow* win = window();
    if (win == nullptr) {
        return oldNode;
    }

    bool shouldClear = false;
    bool uploadNew = false;
    bool isFreshUpload = false;
    bool clearRoi = false;
    bool uploadNewRoi = false;
    bool isFreshRoi = false;
    std::shared_ptr<const RenderedFrame> frameToUpload;
    std::shared_ptr<const RenderedFrame> activeFrame;
    std::shared_ptr<const DetailRoiFrame> roiToUpload;
    std::shared_ptr<const DetailRoiFrame> activeRoi;

    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (clearPending_) {
            shouldClear = true;
            clearPending_ = false;
            roiClearPending_ = false;
        } else {
            if (frameDirty_ && pendingFrame_) {
                frameToUpload = pendingFrame_;
                displayedFrame_ = std::move(pendingFrame_);
                activeFrame = displayedFrame_;
                frameDirty_ = false;
                uploadNew = true;
                isFreshUpload = true;
            } else {
                activeFrame = displayedFrame_;
            }

            if (roiClearPending_) {
                clearRoi = true;
                roiClearPending_ = false;
            } else if (roiDirty_ && pendingRoi_) {
                roiToUpload = pendingRoi_;
                displayedRoi_ = std::move(pendingRoi_);
                activeRoi = displayedRoi_;
                roiDirty_ = false;
                uploadNewRoi = true;
                isFreshRoi = true;
            } else {
                activeRoi = displayedRoi_;
            }
        }
    }

    if (shouldClear) {
        delete oldNode;
        return nullptr;
    }

    // Recover cleanly after Qt Quick scene-graph invalidation/reset when oldNode was discarded.
    if (!uploadNew && oldNode == nullptr && activeFrame) {
        frameToUpload = activeFrame;
        uploadNew = true;
    }

    auto* node = static_cast<QSGSimpleTextureNode*>(oldNode);
    if (uploadNew && frameToUpload) {
        QSGTexture* texture = win->createTextureFromImage(frameToUpload->image, QQuickWindow::TextureIsOpaque);
        if (texture == nullptr) {
            return oldNode;
        }
        if (node == nullptr) {
            node = new QSGSimpleTextureNode();
            node->setOwnsTexture(true);
        }
        node->setTexture(texture);
        node->setFiltering(QSGTexture::Linear);

        if (isFreshUpload) {
            const quint64 photoEpoch = frameToUpload->photoEpoch;
            const quint64 paramEpoch = frameToUpload->paramEpoch;
            const bool interactive = frameToUpload->interactive;
            const int imgW = frameToUpload->image.width();
            const int imgH = frameToUpload->image.height();
            const int logW = frameToUpload->nativeWidth > 0u ? static_cast<int>(frameToUpload->nativeWidth) : imgW;
            const int logH = frameToUpload->nativeHeight > 0u ? static_cast<int>(frameToUpload->nativeHeight) : imgH;
            QMetaObject::invokeMethod(
                this,
                [this, photoEpoch, paramEpoch, interactive, imgW, imgH, logW, logH] {
                    notifyUploadedOnGuiThread(photoEpoch, paramEpoch, interactive, imgW, imgH, logW, logH);
                },
                Qt::QueuedConnection
            );
        }
    }

    if (node != nullptr && activeFrame) {
        const int logW = activeFrame->nativeWidth > 0u ? static_cast<int>(activeFrame->nativeWidth) : activeFrame->image.width();
        const int logH = activeFrame->nativeHeight > 0u ? static_cast<int>(activeFrame->nativeHeight) : activeFrame->image.height();
        const QRectF targetRect = computeTargetRect(logW, logH);
        node->setRect(targetRect);

        auto* roiNode = static_cast<QSGSimpleTextureNode*>(node->firstChild());
        const bool roiValid = !clearRoi && activeRoi && !activeFrame->isMaskPreview &&
                              activeRoi->photoEpoch == activeFrame->photoEpoch &&
                              activeRoi->paramEpoch == activeFrame->paramEpoch;
        if (!roiValid) {
            if (roiNode != nullptr) {
                node->removeChildNode(roiNode);
                delete roiNode;
            }
        } else {
            if (!uploadNewRoi && roiNode == nullptr) {
                roiToUpload = activeRoi;
                uploadNewRoi = true;
            }
            if (uploadNewRoi && roiToUpload) {
                QSGTexture* roiTex = win->createTextureFromImage(roiToUpload->image, QQuickWindow::TextureIsOpaque);
                if (roiTex != nullptr) {
                    if (roiNode == nullptr) {
                        roiNode = new QSGSimpleTextureNode();
                        roiNode->setOwnsTexture(true);
                        node->appendChildNode(roiNode);
                    }
                    roiNode->setTexture(roiTex);
                    roiNode->setFiltering(QSGTexture::Linear);
                    if (isFreshRoi) {
                        const quint64 rPhoto = roiToUpload->photoEpoch;
                        const quint64 rParam = roiToUpload->paramEpoch;
                        QMetaObject::invokeMethod(
                            this,
                            [this, rPhoto, rParam] { notifyRoiUploadedOnGuiThread(rPhoto, rParam); },
                            Qt::QueuedConnection
                        );
                    }
                }
            }
            if (roiNode != nullptr) {
                const QRectF roiRect(
                    targetRect.x() + activeRoi->normX0 * targetRect.width(),
                    targetRect.y() + activeRoi->normY0 * targetRect.height(),
                    (activeRoi->normX1 - activeRoi->normX0) * targetRect.width(),
                    (activeRoi->normY1 - activeRoi->normY0) * targetRect.height()
                );
                roiNode->setRect(roiRect);
            }
        }
    }
    return node;
}

}  // namespace rawlab
