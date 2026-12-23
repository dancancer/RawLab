#pragma once

#include "../Bridge/DevelopController.h"

#include <QPointer>
#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

class ToneCurveCanvasItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(rawlab::DevelopController* controller READ controller WRITE setController NOTIFY controllerChanged)
    Q_PROPERTY(int activeChannel READ activeChannel WRITE setActiveChannel NOTIFY activeChannelChanged)
    Q_PROPERTY(bool parametricMode READ parametricMode WRITE setParametricMode NOTIFY parametricModeChanged)
    Q_PROPERTY(bool interactiveEnabled READ interactiveEnabled WRITE setInteractiveEnabled NOTIFY interactiveEnabledChanged)

public:
    explicit ToneCurveCanvasItem(QQuickItem* parent = nullptr);

    DevelopController* controller() const noexcept { return controller_.data(); }
    void setController(DevelopController* controller);

    int activeChannel() const noexcept { return activeChannel_; }
    void setActiveChannel(int channel);

    bool parametricMode() const noexcept { return parametricMode_; }
    void setParametricMode(bool parametric);

    bool interactiveEnabled() const noexcept { return interactiveEnabled_; }
    void setInteractiveEnabled(bool enabled);

    void paint(QPainter* painter) override;

signals:
    void controllerChanged();
    void activeChannelChanged();
    void parametricModeChanged();
    void interactiveEnabledChanged();

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;

private:
    QRectF plotRect() const noexcept;
    QPointF normToPixel(double x, double y, const QRectF& plot) const noexcept;
    QPointF pixelToNorm(const QPointF& pos, const QRectF& plot) const noexcept;
    int hitTestPoint(const QPointF& pos, const QRectF& plot) const;
    void drawHistogramBackdrop(QPainter* painter, const QRectF& plot) const;
    void drawCurvePolyline(QPainter* painter, const QRectF& plot, const ToneCurveState& tc, ToneCurveChannel ch, const QColor& color, qreal width) const;

    QPointer<DevelopController> controller_;
    int activeChannel_ = 0;
    bool parametricMode_ = false;
    bool interactiveEnabled_ = true;
    int draggedIndex_ = -1;
    int hoveredIndex_ = -1;
    bool selfMutating_ = false;
};

}  // namespace rawlab
