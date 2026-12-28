#include "CameraImageItem.h"

#include <QQuickWindow>
#include <QSGImageNode>

namespace rawlab {

CameraImageItem::CameraImageItem(QQuickItem* parent) : QQuickItem(parent) { setFlag(ItemHasContents); }

void CameraImageItem::setImage(const QImage& image) {
    if (image.cacheKey() == image_.cacheKey()) return;
    image_ = image;
    textureStale_ = true;
    update();
    emit imageChanged();
}

void CameraImageItem::geometryChange(const QRectF& next, const QRectF& previous) {
    QQuickItem::geometryChange(next, previous);
    if (next.size() != previous.size()) update();
}

QSGNode* CameraImageItem::updatePaintNode(QSGNode* old, UpdatePaintNodeData*) {
    auto* node = static_cast<QSGImageNode*>(old);
    if (image_.isNull() || width() <= 0 || height() <= 0) {
        delete node;
        textureStale_ = !image_.isNull();
        return nullptr;
    }
    if (node == nullptr) {
        node = window()->createImageNode();
        node->setOwnsTexture(true);
        node->setFiltering(QSGTexture::Linear);
        textureStale_ = true;
    }
    if (textureStale_) {
        node->setTexture(window()->createTextureFromImage(image_));
        textureStale_ = false;
    }
    const QSizeF size = QSizeF(image_.size()).scaled(this->size(), Qt::KeepAspectRatio);
    node->setRect(QRectF(QPointF((width() - size.width()) / 2, (height() - size.height()) / 2), size));
    return node;
}

}  // namespace rawlab
