#pragma once

#include "../Bridge/DevelopController.h"

#include <QPointF>
#include <QRectF>

#include <algorithm>
#include <cstdint>
#include <utility>

namespace rawlab::viewport {

// 局部蒙版画布与「选择物体」画布共用的坐标换算，避免各写一份。
inline std::pair<uint32_t, uint32_t> currentOutputSize(const DevelopController* controller) noexcept {
    if (!controller) return {1u, 1u};
    const int w = controller->nativeWidth() > 0 ? controller->nativeWidth() : std::max(1, controller->imageWidth());
    const int h = controller->nativeHeight() > 0 ? controller->nativeHeight() : std::max(1, controller->imageHeight());
    return {static_cast<uint32_t>(w), static_cast<uint32_t>(h)};
}

inline QPointF sourceNormToCanvas(
    const DevelopController* controller,
    const QRectF& imageBounds,
    double srcX,
    double srcY
) noexcept {
    const auto [outW, outH] = currentOutputSize(controller);
    const GeometryState g = controller ? controller->darkroomState().params.geometry.normalized() : GeometryState{};
    const ProjectedPoint op = projectSourceNormToOutputNorm(srcX, srcY, outW, outH, g);
    return QPointF(imageBounds.x() + op.x * imageBounds.width(),
                   imageBounds.y() + op.y * imageBounds.height());
}

inline ProjectedPoint canvasToOutputNorm(const QRectF& imageBounds, const QPointF& pos) noexcept {
    const double ox = (imageBounds.width() > 1.0) ? ((pos.x() - imageBounds.x()) / imageBounds.width()) : 0.5;
    const double oy = (imageBounds.height() > 1.0) ? ((pos.y() - imageBounds.y()) / imageBounds.height()) : 0.5;
    return ProjectedPoint{ox, oy};
}

inline ProjectedPoint canvasToSourceNorm(
    const DevelopController* controller,
    const QRectF& imageBounds,
    const QPointF& pos
) noexcept {
    const ProjectedPoint op = canvasToOutputNorm(imageBounds, pos);
    const auto [outW, outH] = currentOutputSize(controller);
    const GeometryState g = controller ? controller->darkroomState().params.geometry.normalized() : GeometryState{};
    return projectOutputNormToSourceNorm(op.x, op.y, outW, outH, g);
}

inline double radiusToCanvasPx(
    const DevelopController* controller,
    const QRectF& imageBounds,
    double srcX,
    double srcY,
    double srcRadiusNorm
) noexcept {
    const auto [outW, outH] = currentOutputSize(controller);
    const GeometryState g = controller ? controller->darkroomState().params.geometry.normalized() : GeometryState{};
    return projectSourceNormRadiusToCanvas(
        srcX, srcY, srcRadiusNorm, outW, outH, g, imageBounds.width(), imageBounds.height());
}

}  // namespace rawlab::viewport
