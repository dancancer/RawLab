#pragma once

#include <QQuickPaintedItem>
#include <QtQml/qqmlregistration.h>

namespace rawlab {

class ColorWheelItem : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(double hue READ hue WRITE setHue NOTIFY valueChanged)
    Q_PROPERTY(double saturation READ saturation WRITE setSaturation NOTIFY valueChanged)
    Q_PROPERTY(bool interactiveEnabled READ interactiveEnabled WRITE setInteractiveEnabled NOTIFY interactiveEnabledChanged)
    Q_PROPERTY(bool selectedZone READ selectedZone WRITE setSelectedZone NOTIFY selectedZoneChanged)
    Q_PROPERTY(bool compact READ compact WRITE setCompact NOTIFY compactChanged)

public:
    explicit ColorWheelItem(QQuickItem* parent = nullptr);

    double hue() const noexcept { return hue_; }
    void setHue(double hue);

    double saturation() const noexcept { return saturation_; }
    void setSaturation(double saturation);

    bool interactiveEnabled() const noexcept { return interactiveEnabled_; }
    void setInteractiveEnabled(bool enabled);

    bool selectedZone() const noexcept { return selectedZone_; }
    void setSelectedZone(bool selected);

    bool compact() const noexcept { return compact_; }
    void setCompact(bool compact);

    void paint(QPainter* painter) override;

signals:
    void valueChanged();
    void interactiveEnabledChanged();
    void selectedZoneChanged();
    void compactChanged();
    void wheelClicked();
    void wheelEdited(double hue, double saturation, bool interactive);
    void wheelResetRequested();

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    QPointF wheelCenter() const noexcept;
    qreal wheelRadius() const noexcept;
    void emitFromPointer(const QPointF& pos, bool shiftFine, bool interactive);

    double hue_ = 0.0;
    double saturation_ = 0.0;
    bool interactiveEnabled_ = true;
    bool selectedZone_ = false;
    bool compact_ = false;
    bool dragging_ = false;
    QPointF pressPos_;
    double pressInitialX_ = 0.0;
    double pressInitialY_ = 0.0;
};

}  // namespace rawlab
