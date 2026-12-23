#include "ToneCurveCanvasItem.h"

#include <QHoverEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QScopedValueRollback>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

ToneCurveChannel toChannel(int ch) noexcept {
    switch (ch) {
        case 1: return ToneCurveChannel::Red;
        case 2: return ToneCurveChannel::Green;
        case 3: return ToneCurveChannel::Blue;
        case 0:
        default: return ToneCurveChannel::Rgb;
    }
}

QColor channelColor(ToneCurveChannel ch, int alpha = 255) {
    switch (ch) {
        case ToneCurveChannel::Red: return QColor(239, 90, 90, alpha);
        case ToneCurveChannel::Green: return QColor(98, 212, 126, alpha);
        case ToneCurveChannel::Blue: return QColor(82, 168, 250, alpha);
        case ToneCurveChannel::Rgb:
        default: return QColor(242, 242, 247, alpha);
    }
}

}  // namespace

ToneCurveCanvasItem::ToneCurveCanvasItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton);
    setAcceptHoverEvents(true);
    setAntialiasing(true);
}

void ToneCurveCanvasItem::setController(DevelopController* controller) {
    if (controller_.data() == controller) return;
    if (controller_) {
        disconnect(controller_, nullptr, this, nullptr);
    }
    controller_ = controller;
    draggedIndex_ = -1;
    hoveredIndex_ = -1;
    if (controller_) {
        connect(controller_, &DevelopController::adjustmentsChanged, this, [this] { update(); });
        connect(controller_, &DevelopController::frameInfoChanged, this, [this] { update(); });
        connect(controller_, &DevelopController::historyChanged, this, [this] {
            if (!selfMutating_ && draggedIndex_ != -1) {
                draggedIndex_ = -1;
                update();
            }
        });
        connect(controller_, &DevelopController::photoStateChanged, this, [this] {
            draggedIndex_ = -1;
            hoveredIndex_ = -1;
            update();
        });
    }
    emit controllerChanged();
    update();
}

void ToneCurveCanvasItem::setActiveChannel(int channel) {
    const int clamped = std::clamp(channel, 0, 3);
    if (clamped == activeChannel_) return;
    activeChannel_ = clamped;
    draggedIndex_ = -1;
    hoveredIndex_ = -1;
    emit activeChannelChanged();
    update();
}

void ToneCurveCanvasItem::setParametricMode(bool parametric) {
    if (parametric == parametricMode_) return;
    parametricMode_ = parametric;
    draggedIndex_ = -1;
    hoveredIndex_ = -1;
    emit parametricModeChanged();
    update();
}

void ToneCurveCanvasItem::setInteractiveEnabled(bool enabled) {
    if (enabled == interactiveEnabled_) return;
    interactiveEnabled_ = enabled;
    if (!interactiveEnabled_) {
        draggedIndex_ = -1;
    }
    emit interactiveEnabledChanged();
    update();
}

QRectF ToneCurveCanvasItem::plotRect() const noexcept {
    const qreal pad = 10.0;
    const qreal w = std::max<qreal>(1.0, width() - 2.0 * pad);
    const qreal h = std::max<qreal>(1.0, height() - 2.0 * pad);
    return QRectF(pad, pad, w, h);
}

QPointF ToneCurveCanvasItem::normToPixel(double x, double y, const QRectF& plot) const noexcept {
    return QPointF(
        plot.left() + std::clamp(x, 0.0, 1.0) * plot.width(),
        plot.bottom() - std::clamp(y, 0.0, 1.0) * plot.height()
    );
}

QPointF ToneCurveCanvasItem::pixelToNorm(const QPointF& pos, const QRectF& plot) const noexcept {
    const double nx = (pos.x() - plot.left()) / std::max<double>(1.0, plot.width());
    const double ny = (plot.bottom() - pos.y()) / std::max<double>(1.0, plot.height());
    return QPointF(std::clamp(nx, 0.0, 1.0), std::clamp(ny, 0.0, 1.0));
}

int ToneCurveCanvasItem::hitTestPoint(const QPointF& pos, const QRectF& plot) const {
    if (!controller_) return -1;
    const ToneCurveShape& raw = controller_->darkroomState().params.toneCurve.shape(toChannel(activeChannel_));
    const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
    int bestIdx = -1;
    double bestDistSq = 11.0 * 11.0;
    for (size_t i = 0; i < display.points.size(); ++i) {
        const QPointF p = normToPixel(display.points[i].x, display.points[i].y, plot);
        const double dx = pos.x() - p.x();
        const double dy = pos.y() - p.y();
        const double d2 = dx * dx + dy * dy;
        if (d2 <= bestDistSq) {
            bestDistSq = d2;
            bestIdx = static_cast<int>(i);
        }
    }
    return bestIdx;
}

void ToneCurveCanvasItem::drawHistogramBackdrop(QPainter* painter, const QRectF& plot) const {
    if (!controller_) return;
    const auto frame = controller_->latestFrame();
    if (!frame || !frame->hasHistogram) return;
    double maxVal = 1.0;
    double luma[256]{};
    for (int i = 0; i < 256; ++i) {
        const double r = static_cast<double>(frame->rgbBins[static_cast<size_t>(i)]);
        const double g = static_cast<double>(frame->rgbBins[static_cast<size_t>(256 + i)]);
        const double b = static_cast<double>(frame->rgbBins[static_cast<size_t>(512 + i)]);
        luma[i] = (r + g + b) / 3.0;
        if (i >= 4 && i <= 251 && luma[i] > maxVal) {
            maxVal = luma[i];
        }
    }
    QPainterPath path;
    path.moveTo(plot.left(), plot.bottom());
    for (int i = 0; i < 256; ++i) {
        const qreal x = plot.left() + (static_cast<qreal>(i) / 255.0) * plot.width();
        const qreal norm = std::min<qreal>(1.0, static_cast<qreal>(luma[i] / maxVal));
        const qreal y = plot.bottom() - norm * plot.height() * 0.85;
        path.lineTo(x, y);
    }
    path.lineTo(plot.right(), plot.bottom());
    path.closeSubpath();
    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(150, 156, 174, 34));
    painter->drawPath(path);
}

void ToneCurveCanvasItem::drawCurvePolyline(
    QPainter* painter,
    const QRectF& plot,
    const ToneCurveState& tc,
    ToneCurveChannel ch,
    const QColor& color,
    qreal lineWidth
) const {
    const std::vector<ToneCurvePoint> samples = sampleToneCurvePolyline(tc, ch, 257);
    if (samples.size() < 2u) return;
    QPainterPath path;
    path.moveTo(normToPixel(samples[0].x, samples[0].y, plot));
    for (size_t i = 1; i < samples.size(); ++i) {
        path.lineTo(normToPixel(samples[i].x, samples[i].y, plot));
    }
    QPen pen(color, lineWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(path);
}

void ToneCurveCanvasItem::paint(QPainter* painter) {
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QRectF bounds(0.5, 0.5, width() - 1.0, height() - 1.0);
    painter->setPen(QPen(QColor(60, 62, 70), 1.0));
    painter->setBrush(QColor(24, 26, 32));
    painter->drawRoundedRect(bounds, 5.0, 5.0);

    const QRectF plot = plotRect();
    drawHistogramBackdrop(painter, plot);

    // 4x4 darkroom grid
    painter->setPen(QPen(QColor(50, 53, 62), 1.0));
    for (int i = 0; i <= 4; ++i) {
        const qreal gx = plot.left() + plot.width() * (static_cast<qreal>(i) / 4.0);
        const qreal gy = plot.top() + plot.height() * (static_cast<qreal>(i) / 4.0);
        painter->drawLine(QPointF(gx, plot.top()), QPointF(gx, plot.bottom()));
        painter->drawLine(QPointF(plot.left(), gy), QPointF(plot.right(), gy));
    }

    // Diagonal identity baseline
    QPen diagPen(QColor(82, 86, 98), 1.0, Qt::DashLine);
    painter->setPen(diagPen);
    painter->drawLine(plot.bottomLeft(), plot.topRight());

    const ToneCurveState tc = controller_ ? controller_->darkroomState().params.toneCurve : ToneCurveState{};
    const ToneCurveChannel activeCh = parametricMode_ ? ToneCurveChannel::Rgb : toChannel(activeChannel_);

    if (parametricMode_) {
        const ToneCurveParametricState& p = tc.parametric;
        QPen splitPen(QColor(242, 206, 72, 130), 1.0, Qt::DotLine);
        painter->setPen(splitPen);
        const double splits[3] = {p.splitShadow, p.splitMidtone, p.splitHighlight};
        for (double s : splits) {
            const qreal sx = plot.left() + std::clamp(s, 0.0, 1.0) * plot.width();
            painter->drawLine(QPointF(sx, plot.top()), QPointF(sx, plot.bottom()));
        }
    }

    // Draw inactive modified channels at reduced alpha
    const ToneCurveChannel allCh[4] = {
        ToneCurveChannel::Rgb, ToneCurveChannel::Red, ToneCurveChannel::Green, ToneCurveChannel::Blue
    };
    for (ToneCurveChannel ch : allCh) {
        if (ch == activeCh) continue;
        if (ch == ToneCurveChannel::Rgb && tc.master.isDefault() && tc.parametric.isDefault()) continue;
        if (ch != ToneCurveChannel::Rgb && tc.shape(ch).isDefault()) continue;
        drawCurvePolyline(painter, plot, tc, ch, channelColor(ch, 115), 1.3);
    }

    // Draw active channel curve sampled via sony2fuji_sample_tone_curve_v2
    drawCurvePolyline(painter, plot, tc, activeCh, channelColor(activeCh, 255), 2.1);

    // Draw control points in Point Curve mode
    if (!parametricMode_) {
        const ToneCurveShape& raw = tc.shape(activeCh);
        const ToneCurveShape display = (raw.mode == ToneCurveMode::Custom) ? raw : ToneCurveShape::identityCustom();
        for (size_t i = 0; i < display.points.size(); ++i) {
            const int idx = static_cast<int>(i);
            const QPointF pt = normToPixel(display.points[i].x, display.points[i].y, plot);
            const bool activePt = (idx == draggedIndex_ || idx == hoveredIndex_);
            const qreal r = activePt ? 5.2 : 4.0;
            painter->setPen(QPen(activePt ? QColor(242, 206, 72) : channelColor(activeCh, 255), 1.6));
            painter->setBrush(activePt ? QColor(242, 206, 72) : QColor(26, 28, 34));
            painter->drawEllipse(pt, r, r);
        }
    }
}

void ToneCurveCanvasItem::mousePressEvent(QMouseEvent* event) {
    if (!controller_ || !interactiveEnabled_ || parametricMode_) {
        event->ignore();
        return;
    }
    const QRectF plot = plotRect();
    const QPointF pos = event->position();
    const int hit = hitTestPoint(pos, plot);
    if (event->button() == Qt::RightButton) {
        if (hit > 0) {
            controller_->removeToneCurvePoint(activeChannel_, hit);
        }
        event->accept();
        return;
    }
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    const QPointF norm = pixelToNorm(pos, plot);
    {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        if (hit >= 0) {
            draggedIndex_ = hit;
            controller_->moveToneCurvePoint(activeChannel_, draggedIndex_, norm.x(), norm.y(), true);
        } else {
            draggedIndex_ = controller_->insertToneCurvePoint(activeChannel_, norm.x(), norm.y(), true);
        }
    }
    update();
    event->accept();
}

void ToneCurveCanvasItem::mouseMoveEvent(QMouseEvent* event) {
    if (!controller_ || !interactiveEnabled_ || parametricMode_ || draggedIndex_ < 0) {
        event->ignore();
        return;
    }
    const QPointF norm = pixelToNorm(event->position(), plotRect());
    {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        controller_->moveToneCurvePoint(activeChannel_, draggedIndex_, norm.x(), norm.y(), true);
    }
    update();
    event->accept();
}

void ToneCurveCanvasItem::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || draggedIndex_ < 0) {
        event->ignore();
        return;
    }
    if (controller_ && interactiveEnabled_ && !parametricMode_) {
        const QPointF norm = pixelToNorm(event->position(), plotRect());
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        controller_->moveToneCurvePoint(activeChannel_, draggedIndex_, norm.x(), norm.y(), false);
    }
    draggedIndex_ = -1;
    update();
    event->accept();
}

void ToneCurveCanvasItem::mouseDoubleClickEvent(QMouseEvent* event) {
    if (!controller_ || !interactiveEnabled_ || parametricMode_ || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    const int hit = hitTestPoint(event->position(), plotRect());
    if (hit > 0) {
        controller_->removeToneCurvePoint(activeChannel_, hit);
        draggedIndex_ = -1;
        update();
    }
    event->accept();
}

void ToneCurveCanvasItem::hoverMoveEvent(QHoverEvent* event) {
    if (parametricMode_) return;
    const int hit = hitTestPoint(event->position(), plotRect());
    if (hit != hoveredIndex_) {
        hoveredIndex_ = hit;
        update();
    }
}

void ToneCurveCanvasItem::hoverLeaveEvent(QHoverEvent* /*event*/) {
    if (hoveredIndex_ != -1) {
        hoveredIndex_ = -1;
        update();
    }
}

}  // namespace rawlab
