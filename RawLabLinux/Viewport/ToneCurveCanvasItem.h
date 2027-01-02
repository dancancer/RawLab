#pragma once

#include "../Bridge/DevelopController.h"
#include "../Bridge/Ui/ToneCurveInteraction.h"

#include <QImage>
#include <QPointer>
#include <QQuickPaintedItem>
#include <QSize>
#include <QtQml/qqmlregistration.h>

#include <array>

namespace rawlab {

class ToneCurveCanvasItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(rawlab::DevelopController* controller READ controller WRITE setController NOTIFY controllerChanged)
    Q_PROPERTY(int activeChannel READ activeChannel WRITE setActiveChannel NOTIFY activeChannelChanged)
    Q_PROPERTY(bool parametricMode READ parametricMode WRITE setParametricMode NOTIFY parametricModeChanged)
    Q_PROPERTY(bool localMaskMode READ localMaskMode WRITE setLocalMaskMode NOTIFY localMaskModeChanged)
    Q_PROPERTY(bool interactiveEnabled READ interactiveEnabled WRITE setInteractiveEnabled NOTIFY interactiveEnabledChanged)
    Q_PROPERTY(bool dragging READ isDragging NOTIFY draggingChanged)

public:
    static constexpr qreal kPlotInset = 14.0;
    static constexpr qreal kHitRadiusPt = 12.0;

    explicit ToneCurveCanvasItem(QQuickItem* parent = nullptr);

    DevelopController* controller() const noexcept { return controller_.data(); }
    void setController(DevelopController* controller);

    int activeChannel() const noexcept { return activeChannel_; }
    void setActiveChannel(int channel);

    bool parametricMode() const noexcept { return parametricMode_; }
    void setParametricMode(bool parametric);

    bool localMaskMode() const noexcept { return localMaskMode_; }
    void setLocalMaskMode(bool localMask);

    bool interactiveEnabled() const noexcept { return interactiveEnabled_; }
    void setInteractiveEnabled(bool enabled);

    bool isDragging() const noexcept { return pointSession_.isActive() || parametricSession_.isActive(); }

    Q_INVOKABLE bool cancelActiveDrag();

    // 供测试核对：会话重新配置的次数，以及其中发生在自己的回调执行期间的次数（必须是 0，否则正在执行的回调会被换掉）。
    int configureCountForTest() const noexcept { return configureCount_; }
    int reentrantConfigureCountForTest() const noexcept { return reentrantConfigureCount_; }

    void paint(QPainter* painter) override;

signals:
    void controllerChanged();
    void activeChannelChanged();
    void parametricModeChanged();
    void localMaskModeChanged();
    void interactiveEnabledChanged();
    void draggingChanged();
    void pointContextMenuRequested(qreal x, qreal y, int interiorPointIndex);
    void parametricContextMenuRequested(qreal x, qreal y);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseUngrabEvent() override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;

private:
    ToneCurveController* curveUi() const noexcept;
    LocalMaskCurveController* maskCurveUi() const noexcept;
    void bindControllerSignals();
    void unbindControllerSignals();
    void configureSessions();
    void setDraggingState(bool next);
    void handleLeftPress(const QPointF& pos, bool fine);
    void finishActiveDrag();
    void abortActiveDragWithoutRollback();
    void updateParametricHover(const QPointF& pos);

    QRectF plotRect() const noexcept;
    QPointF normToPixel(double x, double y, const QRectF& plot) const noexcept;
    QPointF pixelToUnclampedNorm(const QPointF& pos, const QRectF& plot) const noexcept;
    static ToneCurveChannel channelFromIndex(int ch) noexcept;

    void drawChannelCornerTint(QPainter* painter, const QRectF& plot, ToneCurveChannel ch) const;
    void drawHistogramBackdrop(QPainter* painter, const QRectF& plot, ToneCurveChannel ch) const;
    void drawParametricBandHighlight(QPainter* painter, const QRectF& plot, const ToneCurveState& tc, double legacyPct) const;
    void drawGridAndBaseline(QPainter* painter, const QRectF& plot, const ToneCurveParametricState& param) const;
    void drawActiveCurve(QPainter* painter, const QRectF& plot, const std::vector<ToneCurvePoint>& samples, const QColor& stroke) const;
    void drawPointHandlesAndHover(QPainter* painter, const QRectF& plot, const ToneCurveShape& rawShape, double legacyPct, const std::vector<ToneCurvePoint>& samples, const QColor& stroke) const;
    void drawSplitTriangles(QPainter* painter, const QRectF& plot, const ToneCurveParametricState& param) const;

    QPointer<DevelopController> controller_;
    QMetaObject::Connection windowActiveConn_;
    ToneCurvePointSession pointSession_;
    ToneCurveParametricSession parametricSession_;
    int activeChannel_ = 0;
    bool parametricMode_ = false;
    bool localMaskMode_ = false;
    bool interactiveEnabled_ = true;
    bool draggingState_ = false;
    bool selfMutating_ = false;
    int configureCount_ = 0;
    int reentrantConfigureCount_ = 0;

    mutable std::array<uint32_t, 768> cachedHistBins_{};
    mutable int cachedHistChannel_ = -1;
    mutable QSize cachedHistPixelSize_{};
    mutable bool cachedHistHasData_ = false;
    mutable QImage cachedHistImage_;
};

}  // namespace rawlab
