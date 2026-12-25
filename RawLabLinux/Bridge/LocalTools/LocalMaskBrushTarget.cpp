#include "LocalMaskBrushTarget.h"

#include <algorithm>

namespace rawlab {
namespace {

struct Target {
    LocalMaskLayerState layer;            // 需要时已接上新的画笔组件
    size_t component = 0u;
    std::optional<size_t> restore;        // 同一笔还要从这个“减去”组件里擦掉，让先前去掉的区域重新可见
    size_t points = 0u;                   // 每个写入位置最多放几个点
};

bool hasRoom(const MaskComponentState& component) {
    return component.brush.strokes.size() < kLocalMaskMaxStrokesPerBrush;
}

std::optional<Target> targetFor(const LocalMaskLayerState& layer, size_t usedPoints, bool erase, const std::string& newBrushId) {
    Target target;
    target.layer = layer;
    auto& components = target.layer.components;
    const auto plainBrush = [&components](size_t fromEnd, MaskBooleanOp op) -> std::optional<size_t> {
        if (fromEnd > components.size()) return std::nullopt;
        const size_t index = components.size() - fromEnd;
        const MaskComponentState& c = components[index];
        const bool plain = c.kind == MaskComponentKind::Brush && c.op == op && c.enabled && !c.inverted && c.opacity == 100.0f;
        return plain ? std::optional<size_t>(index) : std::nullopt;
    };
    const auto append = [&](MaskBooleanOp op) {
        if (components.size() >= kLocalMaskMaxComponentsPerLayer) return false;
        MaskComponentState brush{};
        brush.id = newBrushId;
        brush.kind = MaskComponentKind::Brush;
        brush.op = op;
        components.push_back(std::move(brush));
        target.component = components.size() - 1u;
        return true;
    };

    const auto removal = plainBrush(1u, MaskBooleanOp::Subtract);
    bool ok = true;
    if (erase != target.layer.inverted) {  // 图层反转后，扩大选区要靠“减去”组件
        if (removal && hasRoom(components[*removal])) target.component = *removal;
        else ok = append(MaskBooleanOp::Subtract);
    } else {
        const auto addition = plainBrush(removal ? 2u : 1u, MaskBooleanOp::Add);
        if (addition && hasRoom(components[*addition]) && (!removal || hasRoom(components[*removal]))) {
            target.component = *addition;
            if (removal && !components[*removal].brush.strokes.empty()) target.restore = removal;
        } else {
            ok = append(MaskBooleanOp::Add);
        }
    }
    const size_t used = std::min(usedPoints, kLocalMaskMaxTotalBrushPoints);
    target.points = (kLocalMaskMaxTotalBrushPoints - used) / (target.restore ? 2u : 1u);
    // 至少要能放下 2 个点，否则一笔没法精简到剩余额度以内。
    return ok && target.points >= 2u ? std::optional<Target>(std::move(target)) : std::nullopt;
}

}  // namespace

std::optional<LocalMaskLayerState> paintOnImageMask(
    const LocalMaskLayerState& layer, size_t usedPoints, const BrushStrokeParams& stroke, const std::string& newBrushId) {
    auto target = targetFor(layer, usedPoints, stroke.erase, newBrushId);
    if (!target || stroke.points.empty()) return std::nullopt;
    BrushStrokeParams written = stroke;
    written.points = decimateMaskStrokePoints(stroke.points, std::min(kLocalMaskMaxPointsPerStroke, target->points));
    written.erase = false;
    target->layer.components[target->component].brush.strokes.push_back(written);
    if (target->restore) {
        written.erase = true;
        target->layer.components[*target->restore].brush.strokes.push_back(std::move(written));
    }
    return std::move(target->layer);
}

bool imageMaskBrushIsFull(const LocalMaskStackState& stack, size_t layerIndex, bool erase) {
    return !targetFor(stack.layers[layerIndex], stack.totalBrushPoints(), erase, {});
}

}  // namespace rawlab
