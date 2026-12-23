#include "ColorWheelItem.h"

#include <QConicalGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QRadialGradient>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

constexpr double kPi = 3.14159265358979323846;

double wrapHue(double deg) noexcept {
    if (!std::isfinite(deg)) return 0.0;
    double w = std::fmod(deg, 360.0);
    if (w < 0.0) w += 360.0;
    if (w >= 360.0 || std::round(w * 10000.0) / 10000.0 >= 360.0) w = 0.0;
    return w;
}

}  // namespace

ColorWheelItem::ColorWheelItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setImplicitWidth(72.0);
    setImplicitHeight(72.0);
    setAcceptedMouseButtons(Qt::LeftButton);
    setAntialiasing(true);
}

void ColorWheelItem::setHue(double hue) {
    const double clean = wrapHue(hue);
    if (std::abs(clean - hue_) < 1e-4) return;
    hue_ = clean;
    emit valueChanged();
    update();
}

void ColorWheelItem::setSaturation(double saturation) {
    const double clean = std::clamp(std::isfinite(saturation) ? saturation : 0.0, 0.0, 100.0);
    if (std::abs(clean - saturation_) < 1e-4) return;
    saturation_ = clean;
    emit valueChanged();
    update();
}

void ColorWheelItem::setInteractiveEnabled(bool enabled) {
    if (enabled == interactiveEnabled_) return;
    interactiveEnabled_ = enabled;
    if (!interactiveEnabled_) {
        dragging_ = false;
    }
    emit interactiveEnabledChanged();
    update();
}

void ColorWheelItem::setSelectedZone(bool selected) {
    if (selected == selectedZone_) return;
    selectedZone_ = selected;
    emit selectedZoneChanged();
    update();
}

void ColorWheelItem::setCompact(bool compact) {
    if (compact == compact_) return;
    compact_ = compact;
    emit compactChanged();
    update();
}

QPointF ColorWheelItem::wheelCenter() const noexcept {
    return QPointF(width() * 0.5, height() * 0.5);
}

qreal ColorWheelItem::wheelRadius() const noexcept {
    const qreal margin = compact_ ? 3.5 : 5.0;
    return std::max<qreal>(8.0, std::min(width(), height()) * 0.5 - margin);
}

void ColorWheelItem::paint(QPainter* painter) {
    painter->setRenderHint(QPainter::Antialiasing, true);
    const QPointF center = wheelCenter();
    const qreal radius = wheelRadius();
    const QRectF disc(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0);

    // Conical hue gradient: 0 deg = +X (right), increasing counter-clockwise.
    QConicalGradient hueGrad(center, 0.0);
    for (int i = 0; i <= 6; ++i) {
        const qreal stop = static_cast<qreal>(i) / 6.0;
        const qreal h = (i == 6) ? 0.0 : stop;
        hueGrad.setColorAt(stop, QColor::fromHsvF(static_cast<float>(h), 0.70f, 0.80f));
    }
    painter->setPen(Qt::NoPen);
    painter->setBrush(hueGrad);
    painter->drawEllipse(disc);

    // Radial desaturation from neutral dark center to full rim
    QRadialGradient satGrad(center, radius);
    satGrad.setColorAt(0.0, QColor(42, 44, 52, 240));
    satGrad.setColorAt(0.55, QColor(42, 44, 52, 118));
    satGrad.setColorAt(1.0, QColor(42, 44, 52, 18));
    painter->setBrush(satGrad);
    painter->drawEllipse(disc);

    // Subtle crosshair
    painter->setPen(QPen(QColor(238, 238, 242, 45), 1.0));
    painter->drawLine(QPointF(center.x() - 4.0, center.y()), QPointF(center.x() + 4.0, center.y()));
    painter->drawLine(QPointF(center.x(), center.y() - 4.0), QPointF(center.x(), center.y() + 4.0));

    // Outer ring
    painter->setPen(QPen(selectedZone_ ? QColor(242, 206, 72) : QColor(74, 77, 88), selectedZone_ ? 1.8 : 1.1));
    painter->setBrush(Qt::NoBrush);
    painter->drawEllipse(disc);

    // Handle aligned with QConicalGradient angle (counter-clockwise => screen Y subtracted)
    const double rad = hue_ * kPi / 180.0;
    const double frac = std::clamp(saturation_, 0.0, 100.0) / 100.0;
    const QPointF handle(
        center.x() + std::cos(rad) * static_cast<double>(radius) * frac,
        center.y() - std::sin(rad) * static_cast<double>(radius) * frac
    );

    if (frac > 0.01) {
        painter->setPen(QPen(QColor(245, 245, 248, 175), 1.1));
        painter->drawLine(center, handle);
    }

    const qreal hr = compact_ ? 4.2 : 5.5;
    const QColor swatch = QColor::fromHsvF(
        static_cast<float>(hue_ / 360.0),
        static_cast<float>(frac),
        0.92f
    );
    painter->setPen(QPen(QColor(248, 248, 250), 1.6));
    painter->setBrush(swatch);
    painter->drawEllipse(handle, hr, hr);
}

void ColorWheelItem::emitFromPointer(const QPointF& pos, bool shiftFine, bool interactive) {
    const QPointF center = wheelCenter();
    const double r = std::max<double>(1.0, static_cast<double>(wheelRadius()));
    double nx = 0.0;
    double ny = 0.0;
    if (shiftFine) {
        const double dx = (pos.x() - pressPos_.x()) / r;
        const double dy = (pressPos_.y() - pos.y()) / r;
        nx = pressInitialX_ + dx * 0.25;
        ny = pressInitialY_ + dy * 0.25;
    } else {
        nx = (pos.x() - center.x()) / r;
        ny = (center.y() - pos.y()) / r;
    }
    const double dist = std::hypot(nx, ny);
    const double sat = std::clamp(dist, 0.0, 1.0) * 100.0;
    const double nextHue = (dist > 1e-6) ? wrapHue(std::atan2(ny, nx) * 180.0 / kPi) : hue_;
    hue_ = nextHue;
    saturation_ = sat;
    emit valueChanged();
    emit wheelEdited(hue_, saturation_, interactive);
    update();
}

void ColorWheelItem::mousePressEvent(QMouseEvent* event) {
    if (!interactiveEnabled_ || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    emit wheelClicked();
    dragging_ = true;
    pressPos_ = event->position();
    const double rad = hue_ * kPi / 180.0;
    const double frac = std::clamp(saturation_, 0.0, 100.0) / 100.0;
    pressInitialX_ = std::cos(rad) * frac;
    pressInitialY_ = std::sin(rad) * frac;
    const bool shiftFine = (event->modifiers() & Qt::ShiftModifier) != 0;
    if (!shiftFine) {
        emitFromPointer(event->position(), false, true);
    }
    event->accept();
}

void ColorWheelItem::mouseMoveEvent(QMouseEvent* event) {
    if (!dragging_ || !interactiveEnabled_) {
        event->ignore();
        return;
    }
    emitFromPointer(event->position(), (event->modifiers() & Qt::ShiftModifier) != 0, true);
    event->accept();
}

void ColorWheelItem::mouseReleaseEvent(QMouseEvent* event) {
    if (!dragging_ || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    dragging_ = false;
    if (interactiveEnabled_) {
        emitFromPointer(event->position(), (event->modifiers() & Qt::ShiftModifier) != 0, false);
    }
    event->accept();
}

void ColorWheelItem::mouseDoubleClickEvent(QMouseEvent* event) {
    if (!interactiveEnabled_ || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    dragging_ = false;
    emit wheelResetRequested();
    event->accept();
}

}  // namespace rawlab
