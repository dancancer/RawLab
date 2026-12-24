import Foundation

/// 一笔要写进哪个画笔组件。
public struct MaskBrushTarget: Equatable, Sendable {
    public var layerID: String
    public var componentID: String
    public var erase: Bool
    /// 同一笔还要从这个“减去”组件里擦掉，让先前去掉的区域重新可见。
    public var restoreComponentID: String?

    public init(layerID: String, componentID: String, erase: Bool, restoreComponentID: String? = nil) {
        self.layerID = layerID
        self.componentID = componentID
        self.erase = erase
        self.restoreComponentID = restoreComponentID
    }

    /// 每个写入位置至少要能放下 2 个点，否则一笔没法精简到剩余额度以内。
    public func hasPointBudget(usedPoints: Int) -> Bool {
        pointBudget(usedPoints: usedPoints) >= 2
    }

    fileprivate func pointBudget(usedPoints: Int) -> Int {
        (LocalMaskLimits.maxTotalBrushPoints - usedPoints) / (restoreComponentID == nil ? 1 : 2)
    }
}

public extension LocalMaskStackSettings {
    /// 选中图像蒙版时可以直接在画布上涂抹，识别出的蒙版数据不变。笔画存进图层末尾的“添加”和“减去”画笔组件，
    /// 放在最后才能保证新的一笔总是生效；画笔满了就在后面再接一个。
    mutating func imageMaskBrushTarget(layerIndex: Int, erase: Bool) -> MaskBrushTarget? {
        let layer = layers[layerIndex]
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
            let brush = LocalMaskComponent(id: UUID().uuidString.lowercased(), op: op, enabled: true, inverted: false,
                                           opacity: 100, payload: .brush(LocalMaskBrush(strokes: [])))
            layers[layerIndex].components.append(brush)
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

    /// 图像蒙版已经不能再画时为 true，面板据此说明原因。
    func imageMaskBrushIsFull(layerIndex: Int, erase: Bool) -> Bool {
        var stack = self
        guard let target = stack.imageMaskBrushTarget(layerIndex: layerIndex, erase: erase) else { return true }
        return !target.hasPointBudget(usedPoints: stack.totalBrushPoints)
    }

    /// 把正在画的一笔写进蒙版栈；数量超限时返回 nil，调用方保持原样。`usedPoints` 是这一笔之前已有的点数。
    func committing(_ stroke: LocalMaskBrushStroke, to target: MaskBrushTarget, usedPoints: Int) -> LocalMaskStackSettings? {
        guard !stroke.points.isEmpty, target.hasPointBudget(usedPoints: usedPoints),
              let layer = layers.firstIndex(where: { $0.id == target.layerID }) else { return nil }
        var stack = self
        var stroke = stroke
        stroke.points = LocalMaskBrushStroke.decimated(
            stroke.points, maxCount: min(LocalMaskLimits.maxPointsPerStroke, target.pointBudget(usedPoints: usedPoints))
        )
        let writes = [(target.componentID, target.erase)] + (target.restoreComponentID.map { [($0, true)] } ?? [])
        for (componentID, erase) in writes {
            guard let component = stack.layers[layer].components.firstIndex(where: { $0.id == componentID }) else { return nil }
            var brush = stack.layers[layer].components[component].brush
            guard brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush else { return nil }
            stroke.erase = erase
            brush.strokes.append(stroke)
            stack.layers[layer].components[component].brush = brush
        }
        return stack.isValid ? stack : nil
    }
}

public extension LocalMaskBrushStroke {
    /// 正在画的一笔接上新点；离上一点太近时不记，返回 false。
    @discardableResult
    static func append(_ point: LocalMaskPoint, to points: inout [LocalMaskPoint], radius: Double) -> Bool {
        let point = point.clamped(to: LocalMaskLimits.brushCoordRange)
        if let last = points.last, hypot(last.x - point.x, last.y - point.y) < max(0.0012, radius * 0.10) { return false }
        points.append(point)
        // 点太多时先抽稀一次，一笔画得再长也不会越来越慢。
        if points.count > LocalMaskLimits.maxPointsPerStroke * 4 {
            points = decimated(points, maxCount: LocalMaskLimits.maxPointsPerStroke * 2)
        }
        return true
    }

    /// 均匀抽稀，保留首尾两点。
    static func decimated(_ points: [LocalMaskPoint], maxCount: Int = LocalMaskLimits.maxPointsPerStroke) -> [LocalMaskPoint] {
        guard maxCount >= 2, points.count > maxCount else { return points }
        let last = points.count - 1
        return (0..<maxCount).map { index in
            points[min(last, Int((Double(index) * Double(last) / Double(maxCount - 1)).rounded()))]
        }
    }
}
