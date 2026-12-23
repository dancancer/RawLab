#include "CropOverlayItem.h"

#include <QCursor>
#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QScopedValueRollback>

#include <algorithm>
#include <cmath>

namespace rawlab {

CropOverlayItem::CropOverlayItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton);
    setAcceptHoverEvents(true);
    setAntialiasing(true);
}

void CropOverlayItem::setController(DevelopController* controller) {
    if (controller_.data() == controller) return;
    if (controller_) {
        disconnect(controller_, nullptr, this, nullptr);
    }
    controller_ = controller;
    cancelActiveDrag();
    if (controller_) {
        connect(controller_, &DevelopController::adjustmentsChanged, this, [this] { update(); });
        connect(controller_, &DevelopController::geometryUiChanged, this, [this] {
            if (!controller_ || !controller_->cropToolActive()) {
                cancelActiveDrag();
            }
            update();
        });
        connect(controller_, &DevelopController::historyChanged, this, [this] {
            if (!selfMutating_ && activeHandle_ != CropHandle::None) {
                cancelActiveDrag();
            }
        });
        connect(controller_, &DevelopController::photoStateChanged, this, [this] {
            cancelActiveDrag();
        });
    }
    emit controllerChanged();
    update();
}

void CropOverlayItem::setImageBounds(const QRectF& bounds) {
    if (bounds == imageBounds_) return;
    imageBounds_ = bounds;
    if (activeHandle_ != CropHandle::None) {
        if (controller_) {
            const GeometryState cur = controller_->darkroomState().params.geometry.normalized();
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            controller_->setCropRect(cur.cropX, cur.cropY, cur.cropWidth, cur.cropHeight, false);
        }
        cancelActiveDrag();
    }
    emit imageBoundsChanged();
    update();
}

void CropOverlayItem::cancelActiveDrag() {
    activeHandle_ = CropHandle::None;
    hoveredHandle_ = CropHandle::None;
    setCursor(Qt::ArrowCursor);
    update();
}

QRectF CropOverlayItem::selectionRect() const noexcept {
    if (!controller_ || imageBounds_.width() <= 1.0 || imageBounds_.height() <= 1.0) {
        return {};
    }
    const GeometryState g = controller_->darkroomState().params.geometry.normalized();
    return QRectF(
        imageBounds_.x() + g.cropX * imageBounds_.width(),
        imageBounds_.y() + g.cropY * imageBounds_.height(),
        g.cropWidth * imageBounds_.width(),
        g.cropHeight * imageBounds_.height()
    );
}

CropHandle CropOverlayItem::hitTestHandle(const QPointF& pos) const noexcept {
    const QRectF sel = selectionRect();
    if (sel.width() <= 1.0 || sel.height() <= 1.0) return CropHandle::None;

    constexpr qreal kRadius = 12.0;
    const qreal l = sel.left();
    const qreal r = sel.right();
    const qreal t = sel.top();
    const qreal b = sel.bottom();
    const qreal mx = sel.center().x();
    const qreal my = sel.center().y();

    const std::pair<CropHandle, QPointF> handles[8] = {
        {CropHandle::TopLeft, {l, t}},
        {CropHandle::TopRight, {r, t}},
        {CropHandle::BottomRight, {r, b}},
        {CropHandle::BottomLeft, {l, b}},
        {CropHandle::Top, {mx, t}},
        {CropHandle::Right, {r, my}},
        {CropHandle::Bottom, {mx, b}},
        {CropHandle::Left, {l, my}},
    };
    for (const auto& [h, pt] : handles) {
        if (std::abs(pos.x() - pt.x()) <= kRadius && std::abs(pos.y() - pt.y()) <= kRadius) {
            return h;
        }
    }
    if (sel.contains(pos)) {
        return CropHandle::Move;
    }
    return CropHandle::None;
}

void CropOverlayItem::updateCursorForHandle(CropHandle handle, bool dragging) {
    switch (handle) {
        case CropHandle::TopLeft:
        case CropHandle::BottomRight:
            setCursor(Qt::SizeFDiagCursor);
            break;
        case CropHandle::TopRight:
        case CropHandle::BottomLeft:
            setCursor(Qt::SizeBDiagCursor);
            break;
        case CropHandle::Top:
        case CropHandle::Bottom:
            setCursor(Qt::SizeVerCursor);
            break;
        case CropHandle::Left:
        case CropHandle::Right:
            setCursor(Qt::SizeHorCursor);
            break;
        case CropHandle::Move:
            setCursor(dragging ? Qt::ClosedHandCursor : Qt::OpenHandCursor);
            break;
        case CropHandle::None:
        default:
            setCursor(Qt::ArrowCursor);
            break;
    }
}

void CropOverlayItem::paint(QPainter* painter) {
    if (!controller_ || !controller_->cropToolActive() ||
        imageBounds_.width() <= 1.0 || imageBounds_.height() <= 1.0) {
        return;
    }
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QRectF sel = selectionRect();
    if (sel.width() <= 1.0 || sel.height() <= 1.0) return;

    // 1. Dim exterior outside crop selection using odd-even fill
    QPainterPath matte;
    matte.setFillRule(Qt::OddEvenFill);
    matte.addRect(imageBounds_);
    matte.addRect(sel);
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(12, 13, 16, 150));
    painter->drawPath(matte);

    // 2. Composition guide grid (5x5 align grid while straightening, else Rule of Thirds or Golden Ratio)
    const bool alignGrid = controller_->straightenInteracting();
    const CropGridMode gridMode = static_cast<CropGridMode>(controller_->cropGridMode());
    std::vector<qreal> ratios;
    if (alignGrid) {
        ratios = {0.2, 0.4, 0.6, 0.8};
    } else if (gridMode == CropGridMode::Thirds) {
        ratios = {1.0 / 3.0, 2.0 / 3.0};
    } else if (gridMode == CropGridMode::Golden) {
        ratios = {0.38196601125, 0.61803398875};
    }
    if (!ratios.empty()) {
        auto drawGridPass = [&](const QColor& col, qreal w) {
            painter->setPen(QPen(col, w));
            for (qreal frac : ratios) {
                const qreal gx = sel.left() + sel.width() * frac;
                const qreal gy = sel.top() + sel.height() * frac;
                painter->drawLine(QPointF(gx, sel.top()), QPointF(gx, sel.bottom()));
                painter->drawLine(QPointF(sel.left(), gy), QPointF(sel.right(), gy));
            }
        };
        drawGridPass(QColor(0, 0, 0, 120), 2.0);
        drawGridPass(QColor(255, 255, 255, alignGrid ? 135 : 165), 0.9);
    }

    // 3. Crop frame border
    const QColor borderColor = (activeHandle_ != CropHandle::None)
        ? QColor(242, 206, 72)
        : QColor(244, 244, 248);
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(QColor(0, 0, 0, 185), 3.0));
    painter->drawRect(sel);
    painter->setPen(QPen(borderColor, 1.2));
    painter->drawRect(sel);

    // 4. 8 high-contrast corner L-brackets & edge bars
    const qreal arm = std::min<qreal>(18.0, std::min(sel.width(), sel.height()) * 0.25);
    const qreal bar = std::min<qreal>(10.0, std::min(sel.width(), sel.height()) * 0.16);
    const qreal l = sel.left();
    const qreal r = sel.right();
    const qreal t = sel.top();
    const qreal b = sel.bottom();
    const qreal mx = sel.center().x();
    const qreal my = sel.center().y();

    auto strokeHandle = [&](const QPainterPath& p, CropHandle h) {
        const bool hi = (activeHandle_ == h || hoveredHandle_ == h);
        painter->setPen(QPen(QColor(0, 0, 0, 205), 5.0, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter->drawPath(p);
        painter->setPen(QPen(hi ? QColor(242, 206, 72) : QColor(255, 255, 255), 2.8, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
        painter->drawPath(p);
    };

    auto makeCorner = [&](qreal cx, qreal cy, qreal dx, qreal dy) {
        QPainterPath p;
        p.moveTo(cx + dx, cy);
        p.lineTo(cx, cy);
        p.lineTo(cx, cy + dy);
        return p;
    };
    strokeHandle(makeCorner(l, t, arm, arm), CropHandle::TopLeft);
    strokeHandle(makeCorner(r, t, -arm, arm), CropHandle::TopRight);
    strokeHandle(makeCorner(r, b, -arm, -arm), CropHandle::BottomRight);
    strokeHandle(makeCorner(l, b, arm, -arm), CropHandle::BottomLeft);

    auto makeEdge = [&](qreal x0, qreal y0, qreal x1, qreal y1) {
        QPainterPath p;
        p.moveTo(x0, y0);
        p.lineTo(x1, y1);
        return p;
    };
    strokeHandle(makeEdge(mx - bar, t, mx + bar, t), CropHandle::Top);
    strokeHandle(makeEdge(mx - bar, b, mx + bar, b), CropHandle::Bottom);
    strokeHandle(makeEdge(l, my - bar, l, my + bar), CropHandle::Left);
    strokeHandle(makeEdge(r, my - bar, r, my + bar), CropHandle::Right);
}

void CropOverlayItem::mousePressEvent(QMouseEvent* event) {
    if (!controller_ || !controller_->cropToolActive() || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    const CropHandle hit = hitTestHandle(event->position());
    if (hit == CropHandle::None) {
        event->ignore();
        return;
    }
    activeHandle_ = hit;
    hoveredHandle_ = hit;
    dragStartPos_ = event->position();
    dragBaseline_ = controller_->darkroomState().params.geometry.normalized();
    updateCursorForHandle(activeHandle_, true);
    update();
    event->accept();
}

void CropOverlayItem::mouseMoveEvent(QMouseEvent* event) {
    if (!controller_ || !controller_->cropToolActive() || activeHandle_ == CropHandle::None ||
        imageBounds_.width() <= 1.0 || imageBounds_.height() <= 1.0) {
        event->ignore();
        return;
    }
    const double normDx = (event->position().x() - dragStartPos_.x()) / imageBounds_.width();
    const double normDy = (event->position().y() - dragStartPos_.y()) / imageBounds_.height();
    uint32_t cw = 0u;
    uint32_t ch = 0u;
    (void)controller_->uncroppedCanvasSize(cw, ch);
    const GeometryState next = dragCropRect(
        dragBaseline_,
        activeHandle_,
        normDx,
        normDy,
        static_cast<double>(cw > 0u ? cw : static_cast<uint32_t>(imageBounds_.width())),
        static_cast<double>(ch > 0u ? ch : static_cast<uint32_t>(imageBounds_.height())),
        controller_->activeCropAspectRatio()
    );
    {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        controller_->setCropRect(next.cropX, next.cropY, next.cropWidth, next.cropHeight, true);
    }
    update();
    event->accept();
}

void CropOverlayItem::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || activeHandle_ == CropHandle::None) {
        event->ignore();
        return;
    }
    if (controller_ && controller_->cropToolActive() &&
        imageBounds_.width() > 1.0 && imageBounds_.height() > 1.0) {
        const double normDx = (event->position().x() - dragStartPos_.x()) / imageBounds_.width();
        const double normDy = (event->position().y() - dragStartPos_.y()) / imageBounds_.height();
        uint32_t cw = 0u;
        uint32_t ch = 0u;
        (void)controller_->uncroppedCanvasSize(cw, ch);
        const GeometryState next = dragCropRect(
            dragBaseline_,
            activeHandle_,
            normDx,
            normDy,
            static_cast<double>(cw > 0u ? cw : static_cast<uint32_t>(imageBounds_.width())),
            static_cast<double>(ch > 0u ? ch : static_cast<uint32_t>(imageBounds_.height())),
            controller_->activeCropAspectRatio()
        );
        {
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            controller_->setCropRect(next.cropX, next.cropY, next.cropWidth, next.cropHeight, false);
        }
    }
    activeHandle_ = CropHandle::None;
    hoveredHandle_ = hitTestHandle(event->position());
    updateCursorForHandle(hoveredHandle_, false);
    update();
    event->accept();
}

void CropOverlayItem::mouseUngrabEvent() {
    if (activeHandle_ != CropHandle::None) {
        if (controller_) {
            const GeometryState cur = controller_->darkroomState().params.geometry.normalized();
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            controller_->setCropRect(cur.cropX, cur.cropY, cur.cropWidth, cur.cropHeight, false);
        }
        cancelActiveDrag();
    }
    QQuickPaintedItem::mouseUngrabEvent();
}

void CropOverlayItem::hoverMoveEvent(QHoverEvent* event) {
    if (!controller_ || !controller_->cropToolActive()) return;
    const CropHandle hit = hitTestHandle(event->position());
    if (hit != hoveredHandle_) {
        hoveredHandle_ = hit;
        updateCursorForHandle(hoveredHandle_, false);
        update();
    }
}

void CropOverlayItem::hoverLeaveEvent(QHoverEvent* /*event*/) {
    if (activeHandle_ == CropHandle::None && hoveredHandle_ != CropHandle::None) {
        hoveredHandle_ = CropHandle::None;
        setCursor(Qt::ArrowCursor);
        update();
    }
}

}  // namespace rawlab
