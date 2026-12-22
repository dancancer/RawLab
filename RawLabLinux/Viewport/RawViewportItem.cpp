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
        pendingFrame_ = std::move(frame);
        frameDirty_ = true;
        clearPending_ = false;
    }

    if (QThread::currentThread() == thread()) {
        update();
    } else {
        QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection);
    }
    return true;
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
        frameDirty_ = false;
        clearPending_ = true;
    }

    const bool changed = hasFrame_ || imageWidth_ != 0 || imageHeight_ != 0 ||
                         displayedPhotoEpoch_ != 0u || displayedParamEpoch_ != 0u;
    hasFrame_ = false;
    imageWidth_ = 0;
    imageHeight_ = 0;
    displayedPhotoEpoch_ = 0u;
    displayedParamEpoch_ = 0u;
    if (changed) {
        emit frameMetadataChanged();
        emit effectiveFitScaleChanged();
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
    update();
}

void RawViewportItem::setFitMode(bool fit) {
    if (fit == fitMode_) {
        return;
    }
    fitMode_ = fit;
    emit viewportTransformChanged();
    update();
}

void RawViewportItem::setPanX(double x) {
    const double clean = std::isfinite(x) ? x : 0.0;
    if (std::abs(clean - panX_) < 1e-6) {
        return;
    }
    panX_ = clean;
    emit viewportTransformChanged();
    update();
}

void RawViewportItem::setPanY(double y) {
    const double clean = std::isfinite(y) ? y : 0.0;
    if (std::abs(clean - panY_) < 1e-6) {
        return;
    }
    panY_ = clean;
    emit viewportTransformChanged();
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
    update();
}

double RawViewportItem::effectiveFitScale() const noexcept {
    if (!hasFrame_ || imageWidth_ <= 0 || imageHeight_ <= 0) {
        return 1.0;
    }
    return computeFitScale(imageWidth_, imageHeight_);
}

void RawViewportItem::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) {
        emit effectiveFitScaleChanged();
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
    int imgH
) {
    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (photoEpoch < minAcceptedPhotoEpoch_) {
            return;
        }
    }
    const bool sizeChanged = !hasFrame_ || imageWidth_ != imgW || imageHeight_ != imgH;
    const bool metaChanged = sizeChanged ||
                             displayedPhotoEpoch_ != photoEpoch || displayedParamEpoch_ != paramEpoch;
    hasFrame_ = true;
    imageWidth_ = imgW;
    imageHeight_ = imgH;
    displayedPhotoEpoch_ = photoEpoch;
    displayedParamEpoch_ = paramEpoch;
    if (metaChanged) {
        emit frameMetadataChanged();
    }
    if (sizeChanged) {
        emit effectiveFitScaleChanged();
    }
    emit frameUploaded(photoEpoch, paramEpoch, interactive);
}

QSGNode* RawViewportItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) {
    QQuickWindow* win = window();
    if (win == nullptr) {
        return oldNode;
    }

    bool shouldClear = false;
    bool uploadNew = false;
    bool isFreshUpload = false;
    std::shared_ptr<const RenderedFrame> frameToUpload;
    std::shared_ptr<const RenderedFrame> activeFrame;

    {
        std::lock_guard<std::mutex> lock(frameMutex_);
        if (clearPending_) {
            shouldClear = true;
            clearPending_ = false;
        } else if (frameDirty_ && pendingFrame_) {
            frameToUpload = pendingFrame_;
            displayedFrame_ = std::move(pendingFrame_);
            activeFrame = displayedFrame_;
            frameDirty_ = false;
            uploadNew = true;
            isFreshUpload = true;
        } else {
            activeFrame = displayedFrame_;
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
            QMetaObject::invokeMethod(
                this,
                [this, photoEpoch, paramEpoch, interactive, imgW, imgH] {
                    notifyUploadedOnGuiThread(photoEpoch, paramEpoch, interactive, imgW, imgH);
                },
                Qt::QueuedConnection
            );
        }
    }

    if (node != nullptr && activeFrame) {
        node->setRect(computeTargetRect(activeFrame->image.width(), activeFrame->image.height()));
    }
    return node;
}

}  // namespace rawlab
