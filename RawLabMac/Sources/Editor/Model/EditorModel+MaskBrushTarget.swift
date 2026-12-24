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
    /// 选中图像蒙版时可以直接在画布上涂抹。笔画存进紧跟在它后面的“添加”和“减去”画笔组件，识别出的蒙版数据不变。
    func rasterBrushTarget(in stack: inout LocalMaskStackSettings, layerIndex: Int, rasterIndex: Int, erase: Bool) -> MaskBrushTarget? {
        func isPlainBrush(_ index: Int, op: LocalMaskBooleanOp) -> Bool {
            let components = stack.layers[layerIndex].components
            guard components.indices.contains(index) else { return false }
            let component = components[index]
            return component.kind == .brush && component.op == op && component.enabled
                && !component.inverted && component.opacity == 100
        }
        func insertBrush(op: LocalMaskBooleanOp, at index: Int) -> Bool {
            guard stack.layers[layerIndex].components.count < LocalMaskLimits.maxComponentsPerLayer else { return false }
            let brush = LocalMaskComponent(id: Self.makeLocalID(), op: op, enabled: true, inverted: false,
                                           opacity: 100, payload: .brush(LocalMaskBrush(strokes: [])))
            stack.layers[layerIndex].components.insert(brush, at: index)
            return true
        }

        var next = rasterIndex + 1
        let hasAddition = isPlainBrush(next, op: .add)
        // 图层反转后，扩大选区要靠“减去”组件。
        let reveals = erase == stack.layers[layerIndex].inverted
        if reveals {
            if !hasAddition, !insertBrush(op: .add, at: next) { return nil }
        } else {
            if hasAddition { next += 1 }
            if !isPlainBrush(next, op: .subtract), !insertBrush(op: .subtract, at: next) { return nil }
        }
        let layer = stack.layers[layerIndex]
        let removal = reveals && isPlainBrush(next + 1, op: .subtract) ? layer.components[next + 1] : nil
        let restores = removal.map { !$0.brush.strokes.isEmpty } ?? false
        return MaskBrushTarget(layerID: layer.id, componentID: layer.components[next].id, erase: false,
                               restoreComponentID: restores ? removal?.id : nil)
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
        guard !live.points.isEmpty, remaining >= writes.count,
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
        return stack
    }
}
