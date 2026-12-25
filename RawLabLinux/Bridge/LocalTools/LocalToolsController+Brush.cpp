#include "LocalMaskBrushTarget.h"
#include "LocalToolsController.h"
#include "../DevelopController.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

bool LocalToolsController::imageMaskBrushFull() const {
    if (!ensureValidComponent(selectedLayerIndex_, selectedComponentIndex_)) return false;
    const size_t layer = static_cast<size_t>(selectedLayerIndex_);
    return maskStack().layers[layer].components[static_cast<size_t>(selectedComponentIndex_)].kind == MaskComponentKind::Raster &&
           imageMaskBrushIsFull(maskStack(), layer, brushErase_);
}

BrushStrokeParams LocalToolsController::newStroke(double srcX, double srcY) const {
    BrushStrokeParams stroke{};
    stroke.radius = static_cast<float>(brushRadius_);
    stroke.feather = static_cast<float>(brushFeather_);
    stroke.flow = static_cast<float>(brushFlow_);
    stroke.density = static_cast<float>(brushDensity_);
    stroke.autoMask = brushAutoMask_;
    stroke.erase = brushErase_;
    stroke.points.push_back(MaskPoint{static_cast<float>(srcX), static_cast<float>(srcY)});
    return stroke.normalized();
}

void LocalToolsController::beginImageMaskStroke(const std::string& imageComponentId, double srcX, double srcY) {
    const size_t layer = static_cast<size_t>(selectedLayerIndex_);
    ImageMaskStroke painting{maskStack().layers[layer], maskStack().totalBrushPoints(), newStroke(srcX, srcY), generateLocalEditId("comp")};
    auto painted = paintOnImageMask(painting.layer, painting.usedPoints, painting.stroke, painting.newBrushId);
    if (!painted) return;
    owner_->recordHistoryBefore(
        QStringLiteral("笔刷蒙版"), QStringLiteral("mask.brush.%1").arg(QString::fromStdString(imageComponentId)), true);
    mutableMaskStack().layers[layer] = std::move(*painted);
    imageMaskStroke_ = std::move(painting);
    brushStrokeActive_ = true;
    brushStrokeLayer_ = selectedLayerIndex_;
    brushStrokeComp_ = selectedComponentIndex_;
    brushStrokeIdx_ = -1;
    commitMaskMutation(true, true);
}

void LocalToolsController::beginBrushStroke(double srcX, double srcY) {
    if (!ensureValidComponent(selectedLayerIndex_, selectedComponentIndex_)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(selectedLayerIndex_)]
                     .components[static_cast<size_t>(selectedComponentIndex_)];
    if (comp.kind == MaskComponentKind::Raster) {
        beginImageMaskStroke(comp.id, srcX, srcY);
        return;
    }
    if (comp.kind != MaskComponentKind::Brush) return;
    if (comp.brush.strokes.size() >= kLocalMaskMaxStrokesPerBrush ||
        maskStack().totalBrushPoints() >= kLocalMaskMaxTotalBrushPoints) {
        return;
    }
    const QString gKey = QStringLiteral("mask.brush.%1").arg(QString::fromStdString(comp.id));
    owner_->recordHistoryBefore(QStringLiteral("笔刷蒙版"), gKey, true);
    comp.brush.strokes.push_back(newStroke(srcX, srcY));
    brushStrokeActive_ = true;
    brushStrokeLayer_ = selectedLayerIndex_;
    brushStrokeComp_ = selectedComponentIndex_;
    brushStrokeIdx_ = static_cast<int>(comp.brush.strokes.size()) - 1;
    commitMaskMutation(true, true);
}

void LocalToolsController::appendBrushPoint(double srcX, double srcY) {
    if (!brushStrokeActive_ || !ensureValidComponent(brushStrokeLayer_, brushStrokeComp_)) return;
    auto& comp = mutableMaskStack().layers[static_cast<size_t>(brushStrokeLayer_)]
                     .components[static_cast<size_t>(brushStrokeComp_)];
    const bool onImageMask = comp.kind == MaskComponentKind::Raster && imageMaskStroke_;
    if (!onImageMask && (comp.kind != MaskComponentKind::Brush ||
        brushStrokeIdx_ < 0 || static_cast<size_t>(brushStrokeIdx_) >= comp.brush.strokes.size())) {
        return;
    }
    auto& pts = onImageMask ? imageMaskStroke_->stroke.points : comp.brush.strokes[static_cast<size_t>(brushStrokeIdx_)].points;
    const float fx = static_cast<float>(std::clamp(srcX, static_cast<double>(kLocalMaskBrushMinCoord), static_cast<double>(kLocalMaskBrushMaxCoord)));
    const float fy = static_cast<float>(std::clamp(srcY, static_cast<double>(kLocalMaskBrushMinCoord), static_cast<double>(kLocalMaskBrushMaxCoord)));
    if (!pts.empty()) {
        const float dx = fx - pts.back().x;
        const float dy = fy - pts.back().y;
        const float minStep = std::max(0.0015f, static_cast<float>(brushRadius_) * 0.18f);
        if (dx * dx + dy * dy < minStep * minStep) return;
    }
    if (onImageMask) {
        pts.push_back(MaskPoint{fx, fy});
        // 点太多时先抽稀一次，一笔画得再长也不会越来越慢。
        if (pts.size() > kLocalMaskMaxPointsPerStroke * 4u) pts = decimateMaskStrokePoints(pts, kLocalMaskMaxPointsPerStroke * 2u);
        // 每次都从落笔前的图层重新写，抽稀后的点才不会越抽越偏。
        auto painted = paintOnImageMask(
            imageMaskStroke_->layer, imageMaskStroke_->usedPoints, imageMaskStroke_->stroke, imageMaskStroke_->newBrushId);
        if (!painted) return;
        mutableMaskStack().layers[static_cast<size_t>(brushStrokeLayer_)] = std::move(*painted);
        commitMaskMutation(true, true);
        return;
    }
    if (maskStack().totalBrushPoints() >= kLocalMaskMaxTotalBrushPoints) return;
    pts.push_back(MaskPoint{fx, fy});
    if (pts.size() > kLocalMaskMaxPointsPerStroke) {
        pts = decimateMaskStrokePoints(pts, kLocalMaskMaxPointsPerStroke);
    }
    commitMaskMutation(true, true);
}

void LocalToolsController::endBrushStroke() {
    if (!brushStrokeActive_) return;
    const int li = brushStrokeLayer_;
    const int ci = brushStrokeComp_;
    brushStrokeActive_ = false;
    brushStrokeLayer_ = -1;
    brushStrokeComp_ = -1;
    brushStrokeIdx_ = -1;
    imageMaskStroke_.reset();
    if (ensureValidComponent(li, ci)) {
        const auto& comp = maskStack().layers[static_cast<size_t>(li)].components[static_cast<size_t>(ci)];
        owner_->finishHistoryGesture(QStringLiteral("mask.brush.%1").arg(QString::fromStdString(comp.id)));
    }
    if (owner_->hasPhoto()) {
        scheduleRenderForMaskChange(false);
        owner_->scheduleSave(false);
        requestMaskOverlayRefresh(false);
    }
}

}  // namespace rawlab
