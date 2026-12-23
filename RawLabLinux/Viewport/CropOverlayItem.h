#pragma once

#include "../Bridge/DevelopController.h"

#include <QPointer>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

class CropOverlayItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(rawlab::DevelopController* controller READ controller WRITE setController NOTIFY controllerChanged)
    Q_PROPERTY(QRectF imageBounds READ imageBounds WRITE setImageBounds NOTIFY imageBoundsChanged)

public:
    explicit CropOverlayItem(QQuickItem* parent = nullptr);

    DevelopController* controller() const noexcept { return controller_.data(); }
    void setController(DevelopController* controller);

    QRectF imageBounds() const noexcept { return imageBounds_; }
    void setImageBounds(const QRectF& bounds);

    void paint(QPainter* painter) override;

signals:
    void controllerChanged();
    void imageBoundsChanged();

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseUngrabEvent() override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;

private:
    QRectF selectionRect() const noexcept;
    CropHandle hitTestHandle(const QPointF& pos) const noexcept;
    void updateCursorForHandle(CropHandle handle, bool dragging);
    void cancelActiveDrag();

    QPointer<DevelopController> controller_;
    QRectF imageBounds_;
    CropHandle activeHandle_ = CropHandle::None;
    CropHandle hoveredHandle_ = CropHandle::None;
    QPointF dragStartPos_;
    GeometryState dragBaseline_{};
    bool selfMutating_ = false;
};

}  // namespace rawlab
