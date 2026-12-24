#pragma once

#include "../Bridge/DevelopController.h"

#include <QPointF>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QRectF>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

class LocalToolsOverlayItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(rawlab::DevelopController* controller READ controller WRITE setController NOTIFY controllerChanged)
    Q_PROPERTY(QRectF imageBounds READ imageBounds WRITE setImageBounds NOTIFY imageBoundsChanged)
    Q_PROPERTY(bool spacePanActive READ spacePanActive WRITE setSpacePanActive NOTIFY spacePanActiveChanged)

public:
    explicit LocalToolsOverlayItem(QQuickItem* parent = nullptr);

    DevelopController* controller() const noexcept { return controller_.data(); }
    void setController(DevelopController* controller);

    QRectF imageBounds() const noexcept { return imageBounds_; }
    void setImageBounds(const QRectF& bounds);

    bool spacePanActive() const noexcept { return spacePanActive_; }
    void setSpacePanActive(bool active);

    Q_INVOKABLE bool cancelActiveDrag();

    void paint(QPainter* painter) override;

signals:
    void controllerChanged();
    void imageBoundsChanged();
    void spacePanActiveChanged();

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseUngrabEvent() override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;

private:
    enum class DragKind : int {
        None = 0,
        LinearStart,
        LinearEnd,
        LinearCenter,
        RadialCenter,
        RadialRxPos,
        RadialRxNeg,
        RadialRyPos,
        RadialRyNeg,
        RadialRotate,
        BrushStroke,
        SpotTarget,
        SpotSource,
        SpotNewPending,
        SpotNewStroke
    };

    bool overlayInteractive() const noexcept;
    std::pair<uint32_t, uint32_t> currentOutputSize() const noexcept;
    QPointF sourceNormToCanvas(double srcX, double srcY) const noexcept;
    ProjectedPoint canvasToSourceNorm(const QPointF& pos) const noexcept;
    ProjectedPoint canvasToOutputNorm(const QPointF& pos) const noexcept;
    double radiusToCanvasPx(double srcX, double srcY, double srcRadiusNorm) const noexcept;

    void paintLinearGizmo(QPainter* painter, const LinearGradientMaskParams& lin, bool selected);
    void paintRadialGizmo(QPainter* painter, const RadialGradientMaskParams& rad, bool selected);
    void paintBrushCursor(QPainter* painter);
    void paintSpotHealGizmos(QPainter* painter);

    DragKind hitTestMaskGizmo(const QPointF& pos) const noexcept;
    bool hitTestSpotGizmos(const QPointF& pos, DragKind& outKind, int& outIndex) const noexcept;
    void beginDrag(DragKind kind, const QPointF& pos);
    void applyHandleDrag(const QPointF& pos, bool interactive);
    void finalizeActiveDrag();
    void updateHoverCursor(const QPointF& pos);

    QPointer<DevelopController> controller_;
    QRectF imageBounds_;
    bool spacePanActive_ = false;
    bool hoverInside_ = false;
    QPointF hoverPos_;

    DragKind dragKind_ = DragKind::None;
    bool dragMoved_ = false;
    int dragLayerIdx_ = -1;
    int dragCompIdx_ = -1;
    int dragSpotIdx_ = -1;
    QPointF dragStartCanvasPos_;
    ProjectedPoint dragStartSourceNorm_{};
    LinearGradientMaskParams linearBaseline_{};
    RadialGradientMaskParams radialBaseline_{};
    bool selfMutating_ = false;
};

}  // namespace rawlab
