#include "ObjectSelectOverlay.h"
#include "LocalToolsProjection.h"
#include "../Bridge/ObjectMask/ObjectMaskController.h"

#include <QCursor>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QQuickWindow>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace rawlab {
namespace {

constexpr double kClickDistancePx = 4.0;
constexpr double kMinimumBoxSidePx = 24.0;
constexpr double kPointHitRadiusPx = 12.0;

std::array<QPointF, 4> rectCorners(const QRectF& rect) noexcept {
    return {rect.topLeft(), rect.topRight(), rect.bottomRight(), rect.bottomLeft()};
}

void drawOutline(QPainter* painter, const std::array<QPointF, 4>& corners) {
    QPainterPath path;
    path.moveTo(corners[0]);
    path.lineTo(corners[1]);
    path.lineTo(corners[2]);
    path.lineTo(corners[3]);
    path.closeSubpath();
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(QColor(0, 0, 0, 153), 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->drawPath(path);
    painter->setPen(QPen(Qt::white, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->drawPath(path);
}

void drawPointMark(QPainter* painter, const QPointF& center, bool add) {
    const QRectF disc(center.x() - 8.0, center.y() - 8.0, 16.0, 16.0);
    painter->setBrush(add ? Qt::white : Qt::black);
    painter->setPen(QPen(add ? Qt::black : Qt::white, 1.5));
    painter->drawEllipse(disc);

    painter->setPen(Qt::NoPen);
    painter->setBrush(add ? Qt::black : Qt::white);
    painter->drawRect(QRectF(center.x() - 4.5, center.y() - 1.0, 9.0, 2.0));
    if (add) {
        painter->drawRect(QRectF(center.x() - 1.0, center.y() - 4.5, 2.0, 9.0));
    }
}

}  // namespace

ObjectSelectMaskItem::ObjectSelectMaskItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::NoButton);
    setAcceptHoverEvents(false);
    setAntialiasing(false);
}

void ObjectSelectMaskItem::setController(DevelopController* controller) {
    if (controller_.data() == controller) return;
    if (controller_) {
        disconnect(controller_, nullptr, this, nullptr);
        if (auto* lt = controller_->localTools()) disconnect(lt->object(), nullptr, this, nullptr);
    }
    controller_ = controller;
    if (controller_) {
        connect(controller_, &DevelopController::comparingBeforeChanged, this, [this] { update(); });
        connect(controller_, &DevelopController::geometryUiChanged, this, [this] { update(); });
        connect(controller_, &DevelopController::photoStateChanged, this, [this] { update(); });
        if (auto* lt = controller_->localTools()) {
            connect(lt->object(), &ObjectMaskController::overlayChanged, this, [this] { update(); });
            connect(lt->object(), &ObjectMaskController::changed, this, [this] { update(); });
        }
    }
    emit controllerChanged();
    update();
}

void ObjectSelectMaskItem::setImageBounds(const QRectF& bounds) {
    if (bounds == imageBounds_) return;
    imageBounds_ = bounds;
    emit imageBoundsChanged();
    update();
}

void ObjectSelectMaskItem::paint(QPainter* painter) {
    if (!controller_ || !controller_->hasPhoto() || controller_->comparingBefore() ||
        controller_->cropToolActive() || imageBounds_.width() <= 1.0 || imageBounds_.height() <= 1.0) {
        return;
    }
    const auto* lt = controller_->localTools();
    const auto* obj = lt ? const_cast<LocalToolsController*>(lt)->object() : nullptr;
    if (!obj || !obj->isOpen() || obj->overlayImage().isNull() ||
        obj->overlayPhotoEpoch() != controller_->currentPhotoEpoch()) {
        return;
    }
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter->setClipRect(imageBounds_);
    painter->drawImage(imageBounds_, obj->overlayImage());
}

ObjectSelectOverlay::ObjectSelectOverlay(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);
    setAntialiasing(true);
}

ObjectMaskController* ObjectSelectOverlay::objectController() const noexcept {
    if (!controller_) return nullptr;
    auto* lt = controller_->localTools();
    return lt ? lt->object() : nullptr;
}

void ObjectSelectOverlay::setController(DevelopController* controller) {
    if (controller_.data() == controller) return;
    cancelDrag();
    if (controller_) {
        disconnect(controller_, nullptr, this, nullptr);
        if (auto* obj = objectController()) disconnect(obj, nullptr, this, nullptr);
    }
    controller_ = controller;
    if (controller_) {
        connect(controller_, &DevelopController::adjustmentsChanged, this, [this] { update(); });
        connect(controller_, &DevelopController::comparingBeforeChanged, this, [this] {
            if (controller_ && controller_->comparingBefore()) cancelDrag();
            updateCursor();
            update();
        });
        connect(controller_, &DevelopController::geometryUiChanged, this, [this] {
            if (controller_ && controller_->cropToolActive()) cancelDrag();
            updateCursor();
            update();
        });
        connect(controller_, &DevelopController::photoStateChanged, this, [this] {
            cancelDrag();
            updateCursor();
            update();
        });
        if (auto* obj = objectController()) {
            connect(obj, &ObjectMaskController::promptChanged, this, [this] {
                if (auto* cur = objectController(); !cur || !cur->isOpen()) cancelDrag();
                updateCursor();
                update();
            });
            connect(obj, &ObjectMaskController::changed, this, [this] {
                if (auto* cur = objectController(); !cur || !cur->isOpen()) cancelDrag();
                updateCursor();
                update();
            });
        }
    }
    updateCursor();
    emit controllerChanged();
    update();
}

void ObjectSelectOverlay::setImageBounds(const QRectF& bounds) {
    if (bounds == imageBounds_) return;
    cancelDrag();
    imageBounds_ = bounds;
    emit imageBoundsChanged();
    update();
}

void ObjectSelectOverlay::setSpacePanActive(bool active) {
    if (spacePanActive_ == active) return;
    spacePanActive_ = active;
    if (active) cancelDrag();
    updateCursor();
    emit spacePanActiveChanged();
    update();
}

bool ObjectSelectOverlay::interactive() const noexcept {
    const auto* obj = objectController();
    return controller_ && controller_->hasPhoto() && !controller_->comparingBefore() &&
           !controller_->cropToolActive() && !spacePanActive_ &&
           obj != nullptr && obj->isOpen() &&
           imageBounds_.width() > 1.0 && imageBounds_.height() > 1.0;
}

void ObjectSelectOverlay::updateCursor() {
    if (spacePanActive_) setCursor(Qt::OpenHandCursor);
    else if (interactive()) setCursor(Qt::CrossCursor);
    else setCursor(Qt::ArrowCursor);
}

void ObjectSelectOverlay::setDragging(bool active) {
    if (dragging_ == active) return;
    dragging_ = active;
    emit draggingChanged();
}

bool ObjectSelectOverlay::cancelDrag() {
    if (!dragging_) return false;
    setDragging(false);
    dragMoved_ = false;
    update();
    return true;
}

void ObjectSelectOverlay::connectWindow(QQuickWindow* window) {
    if (attachedWindow_.data() == window) return;
    if (attachedWindow_) disconnect(attachedWindow_, &QQuickWindow::activeChanged, this, nullptr);
    attachedWindow_ = window;
    if (attachedWindow_) {
        connect(attachedWindow_, &QQuickWindow::activeChanged, this, [this] {
            if (attachedWindow_ && !attachedWindow_->isActive()) cancelDrag();
        });
    }
}

void ObjectSelectOverlay::itemChange(ItemChange change, const ItemChangeData& value) {
    if (change == ItemSceneChange) connectWindow(value.window);
    QQuickPaintedItem::itemChange(change, value);
}

void ObjectSelectOverlay::mousePressEvent(QMouseEvent* event) {
    if (!interactive() || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    // 允许从照片外开始拖，贴着边的物体才能完整圈进去。
    emit interactionStarted();
    dragStart_ = event->position();
    dragEnd_ = dragStart_;
    dragMoved_ = false;
    setDragging(true);
    update();
    event->accept();
}

void ObjectSelectOverlay::mouseMoveEvent(QMouseEvent* event) {
    if (!dragging_) {
        event->ignore();
        return;
    }
    dragEnd_ = event->position();
    if (!dragMoved_ && std::hypot(dragEnd_.x() - dragStart_.x(), dragEnd_.y() - dragStart_.y()) >= kClickDistancePx) {
        dragMoved_ = true;
    }
    update();
    event->accept();
}

void ObjectSelectOverlay::mouseReleaseEvent(QMouseEvent* event) {
    if (!dragging_ || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    dragEnd_ = event->position();
    if (!dragMoved_ && std::hypot(dragEnd_.x() - dragStart_.x(), dragEnd_.y() - dragStart_.y()) >= kClickDistancePx) {
        dragMoved_ = true;
    }
    const bool moved = dragMoved_;
    const QPointF start = dragStart_;
    const QPointF end = dragEnd_;
    setDragging(false);
    dragMoved_ = false;
    update();

    auto* obj = objectController();
    if (!interactive() || !obj) {
        event->accept();
        return;
    }

    if (moved) {
        const QRectF clipped = QRectF(start, end).normalized().intersected(imageBounds_);
        if (clipped.width() >= kMinimumBoxSidePx && clipped.height() >= kMinimumBoxSidePx) {
            const auto corners = rectCorners(clipped);
            double minX = std::numeric_limits<double>::infinity();
            double minY = std::numeric_limits<double>::infinity();
            double maxX = -std::numeric_limits<double>::infinity();
            double maxY = -std::numeric_limits<double>::infinity();
            for (const QPointF& corner : corners) {
                const ProjectedPoint sp = viewport::canvasToSourceNorm(controller_.data(), imageBounds_, corner);
                minX = std::min(minX, sp.x);
                minY = std::min(minY, sp.y);
                maxX = std::max(maxX, sp.x);
                maxY = std::max(maxY, sp.y);
            }
            if (maxX > minX && maxY > minY) {
                obj->drawBox(QRectF(minX, minY, maxX - minX, maxY - minY));
            }
        }
    } else if (imageBounds_.contains(start)) {
        const ProjectedPoint clicked = viewport::canvasToSourceNorm(controller_.data(), imageBounds_, start);
        const auto& pts = obj->state().prompt().points;
        std::optional<size_t> hit;
        double bestDist = std::numeric_limits<double>::infinity();
        for (size_t i = 0u; i < pts.size(); ++i) {
            const QPointF viewPt = viewport::sourceNormToCanvas(controller_.data(), imageBounds_, pts[i].x, pts[i].y);
            const double dist = std::hypot(viewPt.x() - start.x(), viewPt.y() - start.y());
            if (dist <= kPointHitRadiusPx && (!hit || dist < bestDist)) {
                bestDist = dist;
                hit = i;
            }
        }
        obj->clickAt(clicked.x, clicked.y, hit);
    }
    event->accept();
}

void ObjectSelectOverlay::mouseUngrabEvent() {
    cancelDrag();
    QQuickPaintedItem::mouseUngrabEvent();
}

void ObjectSelectOverlay::paint(QPainter* painter) {
    const auto* obj = objectController();
    if (!controller_ || !controller_->hasPhoto() || controller_->comparingBefore() ||
        controller_->cropToolActive() || !obj || !obj->isOpen() ||
        imageBounds_.width() <= 1.0 || imageBounds_.height() <= 1.0) {
        return;
    }

    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setClipRect(imageBounds_);

    const ObjectPrompt prompt = obj->state().prompt();
    if (dragging_ && dragMoved_) {
        const QRectF clipped = QRectF(dragStart_, dragEnd_).normalized().intersected(imageBounds_);
        if (clipped.width() > 0.0 && clipped.height() > 0.0) {
            drawOutline(painter, rectCorners(clipped));
        }
    } else if (prompt.box) {
        const auto srcCorners = rectCorners(*prompt.box);
        std::array<QPointF, 4> viewCorners;
        for (size_t i = 0u; i < 4u; ++i) {
            viewCorners[i] = viewport::sourceNormToCanvas(
                controller_.data(), imageBounds_, srcCorners[i].x(), srcCorners[i].y());
        }
        drawOutline(painter, viewCorners);
    }

    for (const auto& pt : prompt.points) {
        const QPointF center = viewport::sourceNormToCanvas(controller_.data(), imageBounds_, pt.x, pt.y);
        drawPointMark(painter, center, pt.add);
    }
}

}  // namespace rawlab
