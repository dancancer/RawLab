#pragma once

#include "../Bridge/DevelopController.h"

#include <QPointF>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

// 单独一层绘制 2048 选区叠加图，只在选区或画布范围变化时重绘，拖动框时不重绘大图。
class ObjectSelectMaskItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(rawlab::DevelopController* controller READ controller WRITE setController NOTIFY controllerChanged)
    Q_PROPERTY(QRectF imageBounds READ imageBounds WRITE setImageBounds NOTIFY imageBoundsChanged)

public:
    explicit ObjectSelectMaskItem(QQuickItem* parent = nullptr);

    DevelopController* controller() const noexcept { return controller_.data(); }
    void setController(DevelopController* controller);

    QRectF imageBounds() const noexcept { return imageBounds_; }
    void setImageBounds(const QRectF& bounds);

    void paint(QPainter* painter) override;

signals:
    void controllerChanged();
    void imageBoundsChanged();

private:
    QPointer<DevelopController> controller_;
    QRectF imageBounds_;
};

// 「选择物体」在照片上的拖、点与框线/点标记绘制，叠在 ObjectSelectMaskItem 之上。
class ObjectSelectOverlay : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(rawlab::DevelopController* controller READ controller WRITE setController NOTIFY controllerChanged)
    Q_PROPERTY(QRectF imageBounds READ imageBounds WRITE setImageBounds NOTIFY imageBoundsChanged)
    Q_PROPERTY(bool spacePanActive READ spacePanActive WRITE setSpacePanActive NOTIFY spacePanActiveChanged)
    Q_PROPERTY(bool dragging READ dragging NOTIFY draggingChanged)

public:
    explicit ObjectSelectOverlay(QQuickItem* parent = nullptr);

    DevelopController* controller() const noexcept { return controller_.data(); }
    void setController(DevelopController* controller);

    QRectF imageBounds() const noexcept { return imageBounds_; }
    void setImageBounds(const QRectF& bounds);

    bool spacePanActive() const noexcept { return spacePanActive_; }
    void setSpacePanActive(bool active);

    bool dragging() const noexcept { return dragging_; }

    // 丢弃正在拖动的框（不动状态机）。有正在进行的拖动时返回 true。
    Q_INVOKABLE bool cancelDrag();

    void paint(QPainter* painter) override;

signals:
    void controllerChanged();
    void imageBoundsChanged();
    void spacePanActiveChanged();
    void draggingChanged();
    void interactionStarted();

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseUngrabEvent() override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;

private:
    ObjectMaskController* objectController() const noexcept;
    bool interactive() const noexcept;
    void updateCursor();
    void setDragging(bool active);
    void connectWindow(QQuickWindow* window);

    QPointer<DevelopController> controller_;
    QPointer<QQuickWindow> attachedWindow_;
    QRectF imageBounds_;
    bool spacePanActive_ = false;
    bool dragging_ = false;
    bool dragMoved_ = false;
    QPointF dragStart_;
    QPointF dragEnd_;
};

}  // namespace rawlab
