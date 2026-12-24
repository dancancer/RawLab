import Foundation
import RawLabKit

/// 一笔要写进哪个画笔组件。
struct MaskBrushTarget: Equatable {
    var layerID: String
    var componentID: String
    var erase: Bool
    /// 同一笔还要从这个“减去”组件里擦掉，让先前去掉的区域重新可见。
    var restoreComponentID: String?
}

extension EditorModel {
    /// 选中图像蒙版时可以直接在画布上涂抹，识别出的蒙版数据不变。笔画存进图层末尾的“添加”和“减去”画笔组件，
    /// 放在最后才能保证新的一笔总是生效；画笔满了就在后面再接一个。
    static func imageMaskBrushTarget(in stack: inout LocalMaskStackSettings, layerIndex: Int, erase: Bool) -> MaskBrushTarget? {
        let layer = stack.layers[layerIndex]
        func plainBrush(_ index: Int, op: LocalMaskBooleanOp) -> LocalMaskComponent? {
            guard layer.components.indices.contains(index) else { return nil }
            let component = layer.components[index]
            return component.kind == .brush && component.op == op && component.enabled
                && !component.inverted && component.opacity == 100 ? component : nil
        }
        func hasRoom(_ component: LocalMaskComponent) -> Bool {
            component.brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush
        }
        func appended(op: LocalMaskBooleanOp) -> MaskBrushTarget? {
            guard layer.components.count < LocalMaskLimits.maxComponentsPerLayer else { return nil }
            let brush = LocalMaskComponent(id: makeLocalID(), op: op, enabled: true, inverted: false,
                                           opacity: 100, payload: .brush(LocalMaskBrush(strokes: [])))
            stack.layers[layerIndex].components.append(brush)
            return MaskBrushTarget(layerID: layer.id, componentID: brush.id, erase: false)
        }

        let last = layer.components.count - 1
        let removal = plainBrush(last, op: .subtract)
        // 图层反转后，扩大选区要靠“减去”组件。
        guard erase == layer.inverted else {
            guard let removal, hasRoom(removal) else { return appended(op: .subtract) }
            return MaskBrushTarget(layerID: layer.id, componentID: removal.id, erase: false)
        }
        guard let addition = plainBrush(removal == nil ? last : last - 1, op: .add), hasRoom(addition),
              removal.map(hasRoom) ?? true else { return appended(op: .add) }
        let restores = removal.map { !$0.brush.strokes.isEmpty } ?? false
        return MaskBrushTarget(layerID: layer.id, componentID: addition.id, erase: false,
                               restoreComponentID: restores ? removal?.id : nil)
    }

    /// 每个写入位置至少要能放下 2 个点，否则一笔没法精简到剩余额度以内。
    static func hasMaskPointBudget(for target: MaskBrushTarget, usedPoints: Int) -> Bool {
        let writes = target.restoreComponentID == nil ? 1 : 2
        return (LocalMaskLimits.maxTotalBrushPoints - usedPoints) / writes >= 2
    }

    /// 选中图像蒙版但已经不能再画时为 true，面板据此说明原因。
    var imageMaskBrushIsFull: Bool {
        guard let layerIndex = selectedMaskLayerIndex, selectedMaskComponent?.kind == .raster else { return false }
        var stack = settings.localMaskSettings
        guard let target = Self.imageMaskBrushTarget(in: &stack, layerIndex: layerIndex, erase: maskBrushErase) else { return true }
        return !Self.hasMaskPointBudget(for: target, usedPoints: stack.totalBrushPoints)
    }

    /// 光标颜色：这一笔会缩小选区时为 true。
    var maskBrushCursorErases: Bool {
        // 图像蒙版上的一笔直接决定区域去留，与它落在哪个画笔组件无关。
        if selectedMaskComponent?.kind == .raster { return maskBrushErase }
        let layer = selectedMaskLayer
        let component = selectedMaskComponent?.kind == .brush ? selectedMaskComponent : layer?.components.first { $0.kind == .brush }
        let firstEnabled = layer?.components.first { $0.enabled && $0.opacity > 0 }
        return Self.brushStrokePreviewBehavior(
            erase: maskBrushErase,
            op: component?.op ?? .add,
            componentInverted: component?.inverted ?? false,
            layerInverted: layer?.inverted ?? false,
            isFirstEnabledComponent: component.map { firstEnabled?.id == $0.id } ?? true
        ).erases
    }

    func setImageMaskFeather(layerID: String, componentID: String, feather: Double) {
        updateMaskComponent(layerID: layerID, componentID: componentID) {
            guard case .raster(let raster) = $0.payload else { return }
            $0.payload = .raster(raster.feathered(feather))
        }
    }

    /// 把正在画的一笔写进蒙版栈；数量超限时返回 nil，调用方保持原样。
    static func committing(_ live: ActiveBrushPreviewState.LiveStroke, to stack: LocalMaskStackSettings,
                           usedPoints: Int) -> LocalMaskStackSettings? {
        var stack = stack
        let writes = [(live.componentID, live.erase)] + (live.restoreComponentID.map { [($0, true)] } ?? [])
        let remaining = LocalMaskLimits.maxTotalBrushPoints - usedPoints
        guard !live.points.isEmpty, remaining / writes.count >= 2,
              let layer = stack.layers.firstIndex(where: { $0.id == live.layerID }) else { return nil }
        let points = decimateMaskPoints(live.points, maxCount: min(LocalMaskLimits.maxPointsPerStroke, remaining / writes.count))
        for (componentID, erase) in writes {
            guard let component = stack.layers[layer].components.firstIndex(where: { $0.id == componentID }) else { return nil }
            var brush = stack.layers[layer].components[component].brush
            guard brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush else { return nil }
            brush.strokes.append(LocalMaskBrushStroke(radius: live.radius, feather: live.feather, flow: live.flow,
                                                      density: live.density, autoMask: live.autoMask, erase: erase, points: points))
            stack.layers[layer].components[component].brush = brush
        }
        return stack.isValid ? stack : nil
    }
}
