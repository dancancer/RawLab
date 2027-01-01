#include "LookPreviewImageItem.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace rawlab {

LookPreviewImageItem::LookPreviewImageItem(QQuickItem* parent)
    : QQuickPaintedItem(parent) {
    setAntialiasing(true);
    setOpaquePainting(false);
}

void LookPreviewImageItem::setController(LookPreviewController* controller) {
    if (controller_ == controller) return;
    if (controller_) {
        disconnect(controller_, nullptr, this, nullptr);
    }
    controller_ = controller;
    if (controller_) {
        connect(controller_, &LookPreviewController::previewUpdated, this,
                [this](int domain, const QString& itemId) {
                    if (domain == static_cast<int>(domainEnum_) && itemId == itemId_) {
                        refreshImage();
                    }
                });
        connect(controller_, &LookPreviewController::previewsReset, this, &LookPreviewImageItem::refreshImage);
    }
    emit bindingChanged();
    refreshImage();
}

void LookPreviewImageItem::setDomain(const QString& domain) {
    if (domainText_ == domain) return;
    domainText_ = domain;
    domainEnum_ = (domain == QStringLiteral("recipe"))
        ? LookPreviewDomain::MasterRecipe
        : LookPreviewDomain::BundledLook;
    emit bindingChanged();
    refreshImage();
}

void LookPreviewImageItem::setItemId(const QString& itemId) {
    if (itemId_ == itemId) return;
    itemId_ = itemId;
    emit bindingChanged();
    refreshImage();
}

void LookPreviewImageItem::setCornerRadius(qreal radius) {
    const qreal clamped = std::max<qreal>(0.0, std::isfinite(radius) ? radius : 0.0);
    if (std::abs(clamped - cornerRadius_) <= 1e-6) return;
    cornerRadius_ = clamped;
    emit bindingChanged();
    update();
}

void LookPreviewImageItem::refreshImage() {
    const bool hadBefore = !image_.isNull();
    if (controller_ && !itemId_.isEmpty()) {
        image_ = controller_->liveImage(domainEnum_, itemId_);
    } else {
        image_ = QImage();
    }
    const bool hasNow = !image_.isNull();
    if (hadBefore != hasNow) {
        emit hasPreviewChanged();
    }
    update();
}

void LookPreviewImageItem::paint(QPainter* painter) {
    if (painter == nullptr || image_.isNull()) return;
    const QRectF bounds = boundingRect();
    if (bounds.width() <= 1.0 || bounds.height() <= 1.0) return;
    const QSizeF imgSize(image_.size());
    if (imgSize.width() <= 0.0 || imgSize.height() <= 0.0) return;

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    if (cornerRadius_ > 0.0) {
        QPainterPath clipPath;
        clipPath.addRoundedRect(bounds, cornerRadius_, cornerRadius_);
        painter->setClipPath(clipPath);
    }

    // 居中裁切（AspectFill）铺满 4:3 框体，不拉伸变形。
    const qreal scale = std::max(bounds.width() / imgSize.width(), bounds.height() / imgSize.height());
    const qreal drawW = imgSize.width() * scale;
    const qreal drawH = imgSize.height() * scale;
    const QRectF target(
        bounds.x() + (bounds.width() - drawW) * 0.5,
        bounds.y() + (bounds.height() - drawH) * 0.5,
        drawW,
        drawH
    );
    painter->drawImage(target, image_);
    painter->restore();
}

}  // namespace rawlab
