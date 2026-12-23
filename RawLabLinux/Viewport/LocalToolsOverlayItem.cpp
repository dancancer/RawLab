#include "LocalToolsOverlayItem.h"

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
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kHitRadiusPx = 12.0;

inline double distSq(const QPointF& a, const QPointF& b) noexcept {
    const double dx = a.x() - b.x();
    const double dy = a.y() - b.y();
    return dx * dx + dy * dy;
}

void drawHandleDot(QPainter* painter, const QPointF& c, qreal r, const QColor& fill, const QColor& ring) {
    painter->setPen(QPen(QColor(0, 0, 0, 210), 2.6));
    painter->setBrush(fill);
    painter->drawEllipse(c, r, r);
    painter->setPen(QPen(ring, 1.4));
    painter->setBrush(Qt::NoBrush);
    painter->drawEllipse(c, r, r);
}

void drawHaloLine(QPainter* painter, const QPointF& a, const QPointF& b, const QColor& col, qreal w, Qt::PenStyle style = Qt::SolidLine) {
    painter->setPen(QPen(QColor(0, 0, 0, 175), w + 2.0, style, Qt::RoundCap));
    painter->drawLine(a, b);
    painter->setPen(QPen(col, w, style, Qt::RoundCap));
    painter->drawLine(a, b);
}

}  // namespace

LocalToolsOverlayItem::LocalToolsOverlayItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton);
    setAcceptHoverEvents(true);
    setAntialiasing(true);
}

void LocalToolsOverlayItem::setController(DevelopController* controller) {
    if (controller_.data() == controller) return;
    if (controller_) {
        disconnect(controller_, nullptr, this, nullptr);
        if (auto* lt = controller_->localTools()) {
            disconnect(lt, nullptr, this, nullptr);
        }
    }
    controller_ = controller;
    cancelActiveDrag();
    if (controller_) {
        connect(controller_, &DevelopController::adjustmentsChanged, this, [this] { update(); });
        connect(controller_, &DevelopController::comparingBeforeChanged, this, [this] {
            if (controller_ && controller_->comparingBefore()) finalizeActiveDrag();
            update();
        });
        connect(controller_, &DevelopController::geometryUiChanged, this, [this] {
            if (controller_ && controller_->cropToolActive()) finalizeActiveDrag();
            update();
        });
        connect(controller_, &DevelopController::historyChanged, this, [this] {
            if (!selfMutating_ && dragKind_ != DragKind::None) cancelActiveDrag();
            update();
        });
        connect(controller_, &DevelopController::photoStateChanged, this, [this] {
            cancelActiveDrag();
            update();
        });
        if (auto* lt = controller_->localTools()) {
            connect(lt, &LocalToolsController::uiStateChanged, this, [this] {
                if (!overlayInteractive()) finalizeActiveDrag();
                update();
            });
            connect(lt, &LocalToolsController::masksChanged, this, [this] { update(); });
            connect(lt, &LocalToolsController::spotHealChanged, this, [this] { update(); });
            connect(lt, &LocalToolsController::overlayImageChanged, this, [this] { update(); });
        }
    }
    emit controllerChanged();
    update();
}

void LocalToolsOverlayItem::setImageBounds(const QRectF& bounds) {
    if (bounds == imageBounds_) return;
    if (dragKind_ != DragKind::None) {
        finalizeActiveDrag();
    }
    imageBounds_ = bounds;
    emit imageBoundsChanged();
    update();
}

void LocalToolsOverlayItem::setSpacePanActive(bool active) {
    if (spacePanActive_ == active) return;
    spacePanActive_ = active;
    if (active && dragKind_ != DragKind::None) {
        finalizeActiveDrag();
    }
    if (active) setCursor(Qt::OpenHandCursor);
    else setCursor(Qt::ArrowCursor);
    emit spacePanActiveChanged();
    update();
}

bool LocalToolsOverlayItem::overlayInteractive() const noexcept {
    if (!controller_ || !controller_->hasPhoto() || controller_->comparingBefore() ||
        controller_->cropToolActive() || spacePanActive_) {
        return false;
    }
    const auto* lt = controller_->localTools();
    return lt != nullptr && (lt->localMasksToolActive() || lt->spotHealToolActive()) &&
           imageBounds_.width() > 1.0 && imageBounds_.height() > 1.0;
}

std::pair<uint32_t, uint32_t> LocalToolsOverlayItem::currentOutputSize() const noexcept {
    if (!controller_) return {1u, 1u};
    const int w = controller_->nativeWidth() > 0 ? controller_->nativeWidth() : std::max(1, controller_->imageWidth());
    const int h = controller_->nativeHeight() > 0 ? controller_->nativeHeight() : std::max(1, controller_->imageHeight());
    return {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
}

QPointF LocalToolsOverlayItem::sourceNormToCanvas(double srcX, double srcY) const noexcept {
    const auto [outW, outH] = currentOutputSize();
    const GeometryState g = controller_ ? controller_->darkroomState().params.geometry.normalized() : GeometryState{};
    const ProjectedPoint op = projectSourceNormToOutputNorm(srcX, srcY, outW, outH, g);
    return QPointF(imageBounds_.x() + op.x * imageBounds_.width(),
                   imageBounds_.y() + op.y * imageBounds_.height());
}

ProjectedPoint LocalToolsOverlayItem::canvasToOutputNorm(const QPointF& pos) const noexcept {
    const double ox = (imageBounds_.width() > 1.0) ? ((pos.x() - imageBounds_.x()) / imageBounds_.width()) : 0.5;
    const double oy = (imageBounds_.height() > 1.0) ? ((pos.y() - imageBounds_.y()) / imageBounds_.height()) : 0.5;
    return ProjectedPoint{ox, oy};
}

ProjectedPoint LocalToolsOverlayItem::canvasToSourceNorm(const QPointF& pos) const noexcept {
    const ProjectedPoint op = canvasToOutputNorm(pos);
    const auto [outW, outH] = currentOutputSize();
    const GeometryState g = controller_ ? controller_->darkroomState().params.geometry.normalized() : GeometryState{};
    return projectOutputNormToSourceNorm(op.x, op.y, outW, outH, g);
}

double LocalToolsOverlayItem::radiusToCanvasPx(double srcX, double srcY, double srcRadiusNorm) const noexcept {
    const auto [outW, outH] = currentOutputSize();
    const GeometryState g = controller_ ? controller_->darkroomState().params.geometry.normalized() : GeometryState{};
    return projectSourceNormRadiusToCanvas(srcX, srcY, srcRadiusNorm, outW, outH, g, imageBounds_.width(), imageBounds_.height());
}

void LocalToolsOverlayItem::paintLinearGizmo(QPainter* painter, const LinearGradientMaskParams& lin, bool selected) {
    const QPointF pStart = sourceNormToCanvas(lin.start.x, lin.start.y);
    const QPointF pEnd = sourceNormToCanvas(lin.end.x, lin.end.y);
    const QPointF pMid = 0.5 * (pStart + pEnd);
    const QPointF axis = pEnd - pStart;
    const double len = std::hypot(axis.x(), axis.y());
    const QColor accent = selected ? QColor(242, 206, 72) : QColor(244, 244, 248, 200);

    if (len > 4.0) {
        const QPointF perp(-axis.y() / len * 60.0, axis.x() / len * 60.0);
        const double featherFrac = std::clamp(static_cast<double>(lin.feather) / 100.0, 0.0, 1.0);
        const QPointF fStart = pMid - axis * (0.5 * featherFrac);
        const QPointF fEnd = pMid + axis * (0.5 * featherFrac);
        drawHaloLine(painter, fStart - perp, fStart + perp, QColor(255, 255, 255, 190), 1.1, Qt::DashLine);
        drawHaloLine(painter, fEnd - perp, fEnd + perp, QColor(255, 255, 255, 190), 1.1, Qt::DashLine);
        drawHaloLine(painter, pMid - perp * 1.15, pMid + perp * 1.15, accent, 1.4, Qt::SolidLine);
    }
    drawHaloLine(painter, pStart, pEnd, accent, 1.5, Qt::SolidLine);
    drawHandleDot(painter, pStart, 5.5, QColor(255, 255, 255), accent);
    drawHandleDot(painter, pEnd, 5.5, QColor(255, 255, 255), accent);
    drawHandleDot(painter, pMid, 6.5, accent, QColor(255, 255, 255));
}

void LocalToolsOverlayItem::paintRadialGizmo(QPainter* painter, const RadialGradientMaskParams& rad, bool selected) {
    const auto [outW, outH] = currentOutputSize();
    const GeometryState g = controller_->darkroomState().params.geometry.normalized();
    const auto outerPts = projectRadialEllipsePoints(rad, outW, outH, g, 48);
    if (outerPts.size() < 4u) return;

    auto buildPath = [&](const std::vector<ProjectedPoint>& pts) {
        QPainterPath p;
        for (size_t i = 0; i < pts.size(); ++i) {
            const QPointF cp(imageBounds_.x() + pts[i].x * imageBounds_.width(),
                             imageBounds_.y() + pts[i].y * imageBounds_.height());
            if (i == 0u) p.moveTo(cp);
            else p.lineTo(cp);
        }
        p.closeSubpath();
        return p;
    };

    const QColor accent = selected ? QColor(242, 206, 72) : QColor(244, 244, 248, 200);
    const QPainterPath outerPath = buildPath(outerPts);
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(QColor(0, 0, 0, 180), 3.2));
    painter->drawPath(outerPath);
    painter->setPen(QPen(accent, 1.5));
    painter->drawPath(outerPath);

    const float innerScale = std::clamp(1.0f - rad.feather / 100.0f, 0.05f, 0.98f);
    if (rad.feather > 1.0f) {
        RadialGradientMaskParams innerRad = rad;
        innerRad.radiusX = std::max(kLocalMaskMinRadialRadius, rad.radiusX * innerScale);
        innerRad.radiusY = std::max(kLocalMaskMinRadialRadius, rad.radiusY * innerScale);
        const QPainterPath innerPath = buildPath(projectRadialEllipsePoints(innerRad, outW, outH, g, 48));
        painter->setPen(QPen(QColor(0, 0, 0, 145), 2.4, Qt::DashLine));
        painter->drawPath(innerPath);
        painter->setPen(QPen(QColor(255, 255, 255, 195), 1.1, Qt::DashLine));
        painter->drawPath(innerPath);
    }

    const double a = static_cast<double>(rad.rotationDeg) * (kPi / 180.0);
    const double cs = std::cos(a);
    const double sn = std::sin(a);
    auto localPt = [&](double lx, double ly) {
        return sourceNormToCanvas(rad.center.x + lx * cs - ly * sn, rad.center.y + lx * sn + ly * cs);
    };
    const QPointF pCenter = sourceNormToCanvas(rad.center.x, rad.center.y);
    const QPointF pRxP = localPt(rad.radiusX, 0.0);
    const QPointF pRxN = localPt(-rad.radiusX, 0.0);
    const QPointF pRyP = localPt(0.0, rad.radiusY);
    const QPointF pRyN = localPt(0.0, -rad.radiusY);
    const QPointF pRot = localPt(0.0, -(rad.radiusY + 0.045));

    drawHaloLine(painter, pRyN, pRot, accent, 1.2);
    drawHandleDot(painter, pCenter, 6.0, accent, QColor(255, 255, 255));
    drawHandleDot(painter, pRxP, 4.8, QColor(255, 255, 255), accent);
    drawHandleDot(painter, pRxN, 4.8, QColor(255, 255, 255), accent);
    drawHandleDot(painter, pRyP, 4.8, QColor(255, 255, 255), accent);
    drawHandleDot(painter, pRyN, 4.8, QColor(255, 255, 255), accent);
    drawHandleDot(painter, pRot, 5.0, QColor(92, 200, 255), QColor(255, 255, 255));
}

void LocalToolsOverlayItem::paintBrushCursor(QPainter* painter) {
    const auto* lt = controller_->localTools();
    if (!hoverInside_ || !imageBounds_.contains(hoverPos_)) return;
    if (lt->rangeEyedropperActive()) {
        drawHaloLine(painter, hoverPos_ + QPointF(-10, 0), hoverPos_ + QPointF(10, 0), QColor(92, 200, 255), 1.4);
        drawHaloLine(painter, hoverPos_ + QPointF(0, -10), hoverPos_ + QPointF(0, 10), QColor(92, 200, 255), 1.4);
        drawHandleDot(painter, hoverPos_, 3.5, Qt::transparent, QColor(255, 255, 255));
        return;
    }
    const int li = lt->selectedLayerIndex();
    const int ci = lt->selectedComponentIndex();
    const auto& stack = lt->maskStack();
    if (li < 0 || static_cast<size_t>(li) >= stack.layers.size()) return;
    const auto& layer = stack.layers[static_cast<size_t>(li)];
    if (ci < 0 || static_cast<size_t>(ci) >= layer.components.size()) return;
    if (layer.components[static_cast<size_t>(ci)].kind != MaskComponentKind::Brush) return;

    const ProjectedPoint sp = canvasToSourceNorm(hoverPos_);
    const double outerR = radiusToCanvasPx(sp.x, sp.y, lt->brushRadius());
    const double innerR = outerR * std::clamp(1.0 - lt->brushFeather() / 100.0, 0.08, 0.96);
    const QColor col = lt->brushErase() ? QColor(255, 118, 118) : QColor(255, 255, 255);
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(QColor(0, 0, 0, 180), 3.0));
    painter->drawEllipse(hoverPos_, outerR, outerR);
    painter->setPen(QPen(col, 1.4));
    painter->drawEllipse(hoverPos_, outerR, outerR);
    if (lt->brushFeather() > 2.0) {
        painter->setPen(QPen(QColor(255, 255, 255, 165), 1.0, Qt::DashLine));
        painter->drawEllipse(hoverPos_, innerR, innerR);
    }
}

void LocalToolsOverlayItem::paintSpotHealGizmos(QPainter* painter) {
    const auto* lt = controller_->localTools();
    const auto& items = lt->spotStack().items;
    const int selIdx = lt->selectedSpotIndex();

    for (size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        const bool selected = (static_cast<int>(i) == selIdx);
        const QPointF tgt = sourceNormToCanvas(item.target.x, item.target.y);
        const double radPx = radiusToCanvasPx(item.target.x, item.target.y, item.radius);
        QColor strokeCol = selected ? QColor(242, 206, 72) : QColor(244, 244, 248, 215);
        if (!item.enabled) strokeCol.setAlpha(105);
        const Qt::PenStyle penStyle = (item.mode == SpotHealMode::Heal) ? Qt::DashLine : Qt::SolidLine;

        if (item.shape == SpotHealShape::Stroke && item.points.size() >= 2u) {
            QPainterPath path;
            for (size_t pi = 0; pi < item.points.size(); ++pi) {
                const QPointF cp = sourceNormToCanvas(item.points[pi].x, item.points[pi].y);
                if (pi == 0u) path.moveTo(cp);
                else path.lineTo(cp);
            }
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(QColor(0, 0, 0, 130), std::max(4.0, radPx * 2.0), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->drawPath(path);
            painter->setPen(QPen(QColor(strokeCol.red(), strokeCol.green(), strokeCol.blue(), 65),
                                 std::max(3.0, radPx * 2.0 - 2.0), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->drawPath(path);
            painter->setPen(QPen(strokeCol, 1.5, penStyle, Qt::RoundCap, Qt::RoundJoin));
            painter->drawPath(path);
        } else {
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(QColor(0, 0, 0, 185), 3.2));
            painter->drawEllipse(tgt, radPx, radPx);
            QPen ringPen(strokeCol, 1.6, penStyle);
            if (penStyle == Qt::DashLine) ringPen.setDashPattern({4.0, 3.0});
            painter->setPen(ringPen);
            painter->drawEllipse(tgt, radPx, radPx);
        }

        if (item.sourceMode == SpotHealSourceMode::Manual) {
            const QPointF src = sourceNormToCanvas(item.source.x, item.source.y);
            const QColor srcCol = selected ? QColor(92, 200, 255) : QColor(92, 200, 255, 170);
            drawHaloLine(painter, src, tgt, srcCol, 1.4, Qt::DashLine);
            const QPointF dir = tgt - src;
            const double dlen = std::hypot(dir.x(), dir.y());
            if (dlen > 18.0) {
                const QPointF u(dir.x() / dlen, dir.y() / dlen);
                const QPointF perp(-u.y(), u.x());
                const QPointF tip = src + u * (dlen * 0.56);
                const QPointF wingA = tip - u * 7.0 + perp * 4.5;
                const QPointF wingB = tip - u * 7.0 - perp * 4.5;
                drawHaloLine(painter, wingA, tip, srcCol, 1.5, Qt::SolidLine);
                drawHaloLine(painter, wingB, tip, srcCol, 1.5, Qt::SolidLine);
            }
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(QColor(0, 0, 0, 175), 2.8));
            painter->drawEllipse(src, radPx, radPx);
            painter->setPen(QPen(srcCol, 1.4));
            painter->drawEllipse(src, radPx, radPx);
            drawHandleDot(painter, src, 5.2, srcCol, QColor(255, 255, 255));
        }
        drawHandleDot(painter, tgt, selected ? 5.2 : 4.0, strokeCol, QColor(255, 255, 255));
    }

    if (hoverInside_ && imageBounds_.contains(hoverPos_) && dragKind_ == DragKind::None) {
        const ProjectedPoint sp = canvasToSourceNorm(hoverPos_);
        const double r = radiusToCanvasPx(sp.x, sp.y, lt->spotRadius());
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(QColor(0, 0, 0, 165), 2.6));
        painter->drawEllipse(hoverPos_, r, r);
        painter->setPen(QPen(QColor(255, 255, 255, 220), 1.2,
                             lt->spotMode() == 0 ? Qt::DashLine : Qt::SolidLine));
        painter->drawEllipse(hoverPos_, r, r);
    }
}

void LocalToolsOverlayItem::paint(QPainter* painter) {
    if (!controller_ || !controller_->hasPhoto() || controller_->comparingBefore() ||
        controller_->cropToolActive() || imageBounds_.width() <= 1.0 || imageBounds_.height() <= 1.0) {
        return;
    }
    const auto* lt = controller_->localTools();
    if (lt == nullptr) return;

    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setRenderHint(QPainter::SmoothPixmapTransform, true);

    if (lt->localMasksToolActive()) {
        if (lt->showMaskOverlay() &&
            !lt->maskOverlayImage().isNull() &&
            lt->maskOverlayPhotoEpoch() == controller_->currentPhotoEpoch()) {
            painter->drawImage(imageBounds_, lt->maskOverlayImage());
        }
        if (lt->showMaskPins()) {
            const int li = lt->selectedLayerIndex();
            const int ci = lt->selectedComponentIndex();
            const auto& stack = lt->maskStack();
            if (li >= 0 && static_cast<size_t>(li) < stack.layers.size()) {
                const auto& layer = stack.layers[static_cast<size_t>(li)];
                for (size_t i = 0; i < layer.components.size(); ++i) {
                    const auto& comp = layer.components[i];
                    if (!comp.enabled) continue;
                    const bool isSel = (static_cast<int>(i) == ci);
                    if (comp.kind == MaskComponentKind::LinearGradient) {
                        paintLinearGizmo(painter, comp.linear, isSel);
                    } else if (comp.kind == MaskComponentKind::RadialGradient) {
                        paintRadialGizmo(painter, comp.radial, isSel);
                    }
                }
            }
        }
        paintBrushCursor(painter);
    } else if (lt->spotHealToolActive()) {
        paintSpotHealGizmos(painter);
    }
}

LocalToolsOverlayItem::DragKind LocalToolsOverlayItem::hitTestMaskGizmo(const QPointF& pos) const noexcept {
    const auto* lt = controller_ ? controller_->localTools() : nullptr;
    if (lt == nullptr || !lt->localMasksToolActive()) return DragKind::None;
    const int li = lt->selectedLayerIndex();
    const int ci = lt->selectedComponentIndex();
    const auto& stack = lt->maskStack();
    if (li < 0 || static_cast<size_t>(li) >= stack.layers.size()) return DragKind::None;
    const auto& layer = stack.layers[static_cast<size_t>(li)];
    if (ci < 0 || static_cast<size_t>(ci) >= layer.components.size()) return DragKind::None;
    const auto& comp = layer.components[static_cast<size_t>(ci)];
    if (!comp.enabled) return DragKind::None;
    constexpr double r2 = kHitRadiusPx * kHitRadiusPx;

    if (comp.kind == MaskComponentKind::LinearGradient && lt->showMaskPins()) {
        const QPointF pS = sourceNormToCanvas(comp.linear.start.x, comp.linear.start.y);
        const QPointF pE = sourceNormToCanvas(comp.linear.end.x, comp.linear.end.y);
        const QPointF pM = 0.5 * (pS + pE);
        if (distSq(pos, pS) <= r2) return DragKind::LinearStart;
        if (distSq(pos, pE) <= r2) return DragKind::LinearEnd;
        if (distSq(pos, pM) <= r2 * 1.4) return DragKind::LinearCenter;
    } else if (comp.kind == MaskComponentKind::RadialGradient && lt->showMaskPins()) {
        const auto& rad = comp.radial;
        const double a = static_cast<double>(rad.rotationDeg) * (kPi / 180.0);
        const double cs = std::cos(a);
        const double sn = std::sin(a);
        auto localPt = [&](double lx, double ly) {
            return sourceNormToCanvas(rad.center.x + lx * cs - ly * sn, rad.center.y + lx * sn + ly * cs);
        };
        if (distSq(pos, sourceNormToCanvas(rad.center.x, rad.center.y)) <= r2 * 1.3) return DragKind::RadialCenter;
        if (distSq(pos, localPt(rad.radiusX, 0.0)) <= r2) return DragKind::RadialRxPos;
        if (distSq(pos, localPt(-rad.radiusX, 0.0)) <= r2) return DragKind::RadialRxNeg;
        if (distSq(pos, localPt(0.0, rad.radiusY)) <= r2) return DragKind::RadialRyPos;
        if (distSq(pos, localPt(0.0, -rad.radiusY)) <= r2) return DragKind::RadialRyNeg;
        if (distSq(pos, localPt(0.0, -(rad.radiusY + 0.045))) <= r2 * 1.3) return DragKind::RadialRotate;
    } else if (comp.kind == MaskComponentKind::Brush && imageBounds_.contains(pos)) {
        return DragKind::BrushStroke;
    }
    return DragKind::None;
}

bool LocalToolsOverlayItem::hitTestSpotGizmos(const QPointF& pos, DragKind& outKind, int& outIndex) const noexcept {
    const auto* lt = controller_ ? controller_->localTools() : nullptr;
    if (lt == nullptr || !lt->spotHealToolActive()) return false;
    const auto& items = lt->spotStack().items;
    constexpr double r2 = kHitRadiusPx * kHitRadiusPx * 1.3;

    auto checkIdx = [&](int idx) -> bool {
        if (idx < 0 || static_cast<size_t>(idx) >= items.size()) return false;
        const auto& item = items[static_cast<size_t>(idx)];
        if (item.sourceMode == SpotHealSourceMode::Manual) {
            if (distSq(pos, sourceNormToCanvas(item.source.x, item.source.y)) <= r2) {
                outKind = DragKind::SpotSource;
                outIndex = idx;
                return true;
            }
        }
        if (distSq(pos, sourceNormToCanvas(item.target.x, item.target.y)) <= r2) {
            outKind = DragKind::SpotTarget;
            outIndex = idx;
            return true;
        }
        return false;
    };

    if (checkIdx(lt->selectedSpotIndex())) return true;
    for (int i = static_cast<int>(items.size()) - 1; i >= 0; --i) {
        if (i == lt->selectedSpotIndex()) continue;
        if (checkIdx(i)) return true;
    }
    return false;
}

void LocalToolsOverlayItem::applyMaskDrag(const QPointF& pos, bool interactive) {
    auto* lt = controller_ ? controller_->localTools() : nullptr;
    if (lt == nullptr) return;
    const ProjectedPoint sp = canvasToSourceNorm(pos);
    const double dx = sp.x - dragStartSourceNorm_.x;
    const double dy = sp.y - dragStartSourceNorm_.y;
    const QScopedValueRollback<bool> guard(selfMutating_, true);

    if (dragKind_ == DragKind::LinearStart || dragKind_ == DragKind::LinearEnd || dragKind_ == DragKind::LinearCenter) {
        LinearGradientMaskParams n = linearBaseline_;
        if (dragKind_ == DragKind::LinearStart) {
            n.start = {static_cast<float>(sp.x), static_cast<float>(sp.y)};
        } else if (dragKind_ == DragKind::LinearEnd) {
            n.end = {static_cast<float>(sp.x), static_cast<float>(sp.y)};
        } else {
            n.start = {static_cast<float>(linearBaseline_.start.x + dx), static_cast<float>(linearBaseline_.start.y + dy)};
            n.end = {static_cast<float>(linearBaseline_.end.x + dx), static_cast<float>(linearBaseline_.end.y + dy)};
        }
        lt->setLinearParams(dragLayerIdx_, dragCompIdx_, n.start.x, n.start.y, n.end.x, n.end.y, n.feather, interactive);
    } else if (dragKind_ == DragKind::RadialCenter || dragKind_ == DragKind::RadialRxPos ||
               dragKind_ == DragKind::RadialRxNeg || dragKind_ == DragKind::RadialRyPos ||
               dragKind_ == DragKind::RadialRyNeg || dragKind_ == DragKind::RadialRotate) {
        RadialGradientMaskParams n = radialBaseline_;
        const double a = static_cast<double>(radialBaseline_.rotationDeg) * (kPi / 180.0);
        const double cs = std::cos(a);
        const double sn = std::sin(a);
        const double relX = sp.x - radialBaseline_.center.x;
        const double relY = sp.y - radialBaseline_.center.y;
        const double localX = relX * cs + relY * sn;
        const double localY = -relX * sn + relY * cs;
        if (dragKind_ == DragKind::RadialCenter) {
            n.center = {static_cast<float>(radialBaseline_.center.x + dx), static_cast<float>(radialBaseline_.center.y + dy)};
        } else if (dragKind_ == DragKind::RadialRxPos || dragKind_ == DragKind::RadialRxNeg) {
            n.radiusX = static_cast<float>(std::clamp(std::abs(localX), 0.01, static_cast<double>(kLocalMaskMaxRadialRadius)));
        } else if (dragKind_ == DragKind::RadialRyPos || dragKind_ == DragKind::RadialRyNeg) {
            n.radiusY = static_cast<float>(std::clamp(std::abs(localY), 0.01, static_cast<double>(kLocalMaskMaxRadialRadius)));
        } else if (dragKind_ == DragKind::RadialRotate) {
            double deg = std::atan2(relY, relX) * (180.0 / kPi) + 90.0;
            while (deg > 180.0) deg -= 360.0;
            while (deg < -180.0) deg += 360.0;
            n.rotationDeg = static_cast<float>(deg);
        }
        lt->setRadialParams(dragLayerIdx_, dragCompIdx_, n.center.x, n.center.y, n.radiusX, n.radiusY,
                            n.rotationDeg, n.feather, n.midpoint, interactive);
    }
}

void LocalToolsOverlayItem::cancelActiveDrag() {
    if (dragKind_ == DragKind::None) return;
    dragKind_ = DragKind::None;
    dragLayerIdx_ = -1;
    dragCompIdx_ = -1;
    dragSpotIdx_ = -1;
    setCursor(Qt::ArrowCursor);
    update();
}

void LocalToolsOverlayItem::finalizeActiveDrag() {
    if (dragKind_ == DragKind::None) return;
    auto* lt = controller_ ? controller_->localTools() : nullptr;
    const DragKind prev = dragKind_;
    const int li = dragLayerIdx_;
    const int ci = dragCompIdx_;
    const int si = dragSpotIdx_;
    dragKind_ = DragKind::None;
    dragLayerIdx_ = -1;
    dragCompIdx_ = -1;
    dragSpotIdx_ = -1;
    if (lt != nullptr) {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        if (prev == DragKind::BrushStroke) {
            lt->endBrushStroke();
        } else if (prev == DragKind::SpotNewStroke) {
            lt->endSpotStroke();
        } else if (prev == DragKind::LinearStart || prev == DragKind::LinearEnd || prev == DragKind::LinearCenter) {
            const auto& layers = lt->maskStack().layers;
            if (li >= 0 && static_cast<size_t>(li) < layers.size() &&
                ci >= 0 && static_cast<size_t>(ci) < layers[static_cast<size_t>(li)].components.size()) {
                const auto& c = layers[static_cast<size_t>(li)].components[static_cast<size_t>(ci)];
                if (c.kind == MaskComponentKind::LinearGradient) {
                    lt->setLinearParams(li, ci, c.linear.start.x, c.linear.start.y,
                                        c.linear.end.x, c.linear.end.y, c.linear.feather, false);
                }
            }
        } else if (prev == DragKind::RadialCenter || prev == DragKind::RadialRxPos ||
                   prev == DragKind::RadialRxNeg || prev == DragKind::RadialRyPos ||
                   prev == DragKind::RadialRyNeg || prev == DragKind::RadialRotate) {
            const auto& layers = lt->maskStack().layers;
            if (li >= 0 && static_cast<size_t>(li) < layers.size() &&
                ci >= 0 && static_cast<size_t>(ci) < layers[static_cast<size_t>(li)].components.size()) {
                const auto& c = layers[static_cast<size_t>(li)].components[static_cast<size_t>(ci)];
                if (c.kind == MaskComponentKind::RadialGradient) {
                    lt->setRadialParams(li, ci, c.radial.center.x, c.radial.center.y,
                                        c.radial.radiusX, c.radial.radiusY, c.radial.rotationDeg,
                                        c.radial.feather, c.radial.midpoint, false);
                }
            }
        } else if (prev == DragKind::SpotTarget || prev == DragKind::SpotSource) {
            const auto& items = lt->spotStack().items;
            if (si >= 0 && static_cast<size_t>(si) < items.size()) {
                const auto& it = items[static_cast<size_t>(si)];
                if (prev == DragKind::SpotTarget) lt->moveSpotTarget(si, it.target.x, it.target.y, false);
                else lt->moveSpotSource(si, it.source.x, it.source.y, false);
            }
        }
    }
    setCursor(Qt::ArrowCursor);
    update();
}

void LocalToolsOverlayItem::mousePressEvent(QMouseEvent* event) {
    if (!overlayInteractive()) {
        event->ignore();
        return;
    }
    auto* lt = controller_->localTools();
    const QPointF pos = event->position();

    if (lt->localMasksToolActive()) {
        if (event->button() != Qt::LeftButton) { event->ignore(); return; }
        if (lt->rangeEyedropperActive()) {
            if (!imageBounds_.contains(pos)) { event->ignore(); return; }
            const ProjectedPoint op = canvasToOutputNorm(pos);
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            lt->sampleRangeAtOutputNorm(op.x, op.y);
            event->accept();
            return;
        }
        const DragKind hit = hitTestMaskGizmo(pos);
        if (hit == DragKind::None) { event->ignore(); return; }
        dragKind_ = hit;
        dragLayerIdx_ = lt->selectedLayerIndex();
        dragCompIdx_ = lt->selectedComponentIndex();
        dragStartCanvasPos_ = pos;
        dragStartSourceNorm_ = canvasToSourceNorm(pos);
        const auto& comp = lt->maskStack().layers[static_cast<size_t>(dragLayerIdx_)]
                               .components[static_cast<size_t>(dragCompIdx_)];
        if (comp.kind == MaskComponentKind::LinearGradient) linearBaseline_ = comp.linear;
        else if (comp.kind == MaskComponentKind::RadialGradient) radialBaseline_ = comp.radial;
        else if (hit == DragKind::BrushStroke) {
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            lt->beginBrushStroke(dragStartSourceNorm_.x, dragStartSourceNorm_.y);
        }
        setCursor(Qt::ClosedHandCursor);
        update();
        event->accept();
        return;
    }

    if (lt->spotHealToolActive()) {
        if (event->button() == Qt::RightButton ||
            (event->button() == Qt::LeftButton && (event->modifiers() & Qt::AltModifier))) {
            if (lt->selectedSpotIndex() >= 0 && imageBounds_.contains(pos)) {
                const ProjectedPoint sp = canvasToSourceNorm(pos);
                const QScopedValueRollback<bool> guard(selfMutating_, true);
                lt->moveSpotSource(lt->selectedSpotIndex(), sp.x, sp.y, false);
                event->accept();
                return;
            }
            event->ignore();
            return;
        }
        if (event->button() != Qt::LeftButton) { event->ignore(); return; }

        DragKind spotHit = DragKind::None;
        int spotIdx = -1;
        if (hitTestSpotGizmos(pos, spotHit, spotIdx)) {
            dragKind_ = spotHit;
            dragSpotIdx_ = spotIdx;
            dragStartCanvasPos_ = pos;
            dragStartSourceNorm_ = canvasToSourceNorm(pos);
            spotBaseline_ = lt->spotStack().items[static_cast<size_t>(spotIdx)];
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            lt->setSelectedSpotIndex(spotIdx);
            setCursor(Qt::ClosedHandCursor);
            update();
            event->accept();
            return;
        }
        if (!imageBounds_.contains(pos)) { event->ignore(); return; }
        dragKind_ = DragKind::SpotNewPending;
        dragStartCanvasPos_ = pos;
        dragStartSourceNorm_ = canvasToSourceNorm(pos);
        event->accept();
        return;
    }
    event->ignore();
}

void LocalToolsOverlayItem::mouseMoveEvent(QMouseEvent* event) {
    if (!overlayInteractive() || dragKind_ == DragKind::None) {
        event->ignore();
        return;
    }
    auto* lt = controller_->localTools();
    const QPointF pos = event->position();
    hoverPos_ = pos;
    hoverInside_ = true;

    if (dragKind_ == DragKind::BrushStroke) {
        const ProjectedPoint sp = canvasToSourceNorm(pos);
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        lt->appendBrushPoint(sp.x, sp.y);
    } else if (dragKind_ == DragKind::SpotTarget) {
        const ProjectedPoint sp = canvasToSourceNorm(pos);
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        lt->moveSpotTarget(dragSpotIdx_, sp.x, sp.y, true);
    } else if (dragKind_ == DragKind::SpotSource) {
        const ProjectedPoint sp = canvasToSourceNorm(pos);
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        lt->moveSpotSource(dragSpotIdx_, sp.x, sp.y, true);
    } else if (dragKind_ == DragKind::SpotNewPending) {
        if (distSq(pos, dragStartCanvasPos_) >= 25.0) {
            dragKind_ = DragKind::SpotNewStroke;
            const ProjectedPoint sp = canvasToSourceNorm(pos);
            const QScopedValueRollback<bool> guard(selfMutating_, true);
            lt->beginSpotStroke(dragStartSourceNorm_.x, dragStartSourceNorm_.y);
            lt->appendSpotStrokePoint(sp.x, sp.y);
        }
    } else if (dragKind_ == DragKind::SpotNewStroke) {
        const ProjectedPoint sp = canvasToSourceNorm(pos);
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        lt->appendSpotStrokePoint(sp.x, sp.y);
    } else {
        applyMaskDrag(pos, true);
    }
    update();
    event->accept();
}

void LocalToolsOverlayItem::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton || dragKind_ == DragKind::None) {
        event->ignore();
        return;
    }
    auto* lt = controller_ ? controller_->localTools() : nullptr;
    const QPointF pos = event->position();
    if (lt != nullptr && overlayInteractive()) {
        const QScopedValueRollback<bool> guard(selfMutating_, true);
        if (dragKind_ == DragKind::BrushStroke) {
            lt->endBrushStroke();
        } else if (dragKind_ == DragKind::SpotNewPending) {
            (void)lt->addSpotCircle(dragStartSourceNorm_.x, dragStartSourceNorm_.y);
        } else if (dragKind_ == DragKind::SpotNewStroke) {
            lt->endSpotStroke();
        } else if (dragKind_ == DragKind::SpotTarget) {
            const ProjectedPoint sp = canvasToSourceNorm(pos);
            lt->moveSpotTarget(dragSpotIdx_, sp.x, sp.y, false);
        } else if (dragKind_ == DragKind::SpotSource) {
            const ProjectedPoint sp = canvasToSourceNorm(pos);
            lt->moveSpotSource(dragSpotIdx_, sp.x, sp.y, false);
        } else {
            applyMaskDrag(pos, false);
        }
    }
    dragKind_ = DragKind::None;
    dragLayerIdx_ = -1;
    dragCompIdx_ = -1;
    dragSpotIdx_ = -1;
    updateHoverCursor(pos);
    update();
    event->accept();
}

void LocalToolsOverlayItem::mouseUngrabEvent() {
    finalizeActiveDrag();
    QQuickPaintedItem::mouseUngrabEvent();
}

void LocalToolsOverlayItem::updateHoverCursor(const QPointF& pos) {
    if (!overlayInteractive()) {
        setCursor(Qt::ArrowCursor);
        return;
    }
    const auto* lt = controller_->localTools();
    if (lt->localMasksToolActive()) {
        if (lt->rangeEyedropperActive()) {
            setCursor(Qt::CrossCursor);
            return;
        }
        const DragKind hit = hitTestMaskGizmo(pos);
        if (hit == DragKind::BrushStroke) setCursor(Qt::CrossCursor);
        else if (hit != DragKind::None) setCursor(Qt::OpenHandCursor);
        else setCursor(Qt::ArrowCursor);
    } else if (lt->spotHealToolActive()) {
        DragKind k = DragKind::None;
        int idx = -1;
        if (hitTestSpotGizmos(pos, k, idx)) setCursor(Qt::OpenHandCursor);
        else if (imageBounds_.contains(pos)) setCursor(Qt::CrossCursor);
        else setCursor(Qt::ArrowCursor);
    }
}

void LocalToolsOverlayItem::hoverMoveEvent(QHoverEvent* event) {
    hoverPos_ = event->position();
    hoverInside_ = true;
    updateHoverCursor(hoverPos_);
    update();
}

void LocalToolsOverlayItem::hoverLeaveEvent(QHoverEvent* /*event*/) {
    hoverInside_ = false;
    if (dragKind_ == DragKind::None) {
        setCursor(Qt::ArrowCursor);
    }
    update();
}

}  // namespace rawlab
