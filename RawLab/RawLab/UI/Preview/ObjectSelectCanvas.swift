import CoreGraphics
import Foundation
import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import UIKit

/// iPhone / iPad 上「选择物体」的触控换算与框点绘制。独立于 EditorCoordinator，便于预览与渲染套件单独编译验证。
struct ObjectSelectCanvas {
    static let touchSlop: CGFloat = 10
    static let minimumSide: CGFloat = 24
    static let hitRadius: CGFloat = 12
    static let hapticsDefaultsKey = "rawlab.adjustmentHaptics.enabled"

    struct Drag: Equatable {
        let start: CGPoint
        var end: CGPoint
        /// 一旦移动超过 10 pt 阈值，即便拖回起点也不再视作点击。
        var moved = false
    }

    let imageRect: CGRect
    let sourceSize: CGSize
    let geometry: GeometrySettings
    let prompt: ObjectPrompt
    let getDrag: () -> Drag?
    let setDrag: (Drag?) -> Void
    let onDrawBox: (CGRect) -> Void
    let onTapPoint: (_ sourcePoint: CGPoint, _ hit: Int?) -> Bool
    var onHapticTick: () -> Void = ObjectSelectCanvas.playLightTickIfEnabled

    func down(at point: CGPoint) {
        // 允许从照片边缘外起手拖入，方便圈选贴边物体。
        setDrag(Drag(start: point, end: point, moved: false))
    }

    func drag(to point: CGPoint) {
        guard var current = getDrag() else { return }
        current.end = point
        if hypot(point.x - current.start.x, point.y - current.start.y) >= Self.touchSlop {
            current.moved = true
        }
        setDrag(current)
    }

    func up(at point: CGPoint, movedPastSlop: Bool = false) {
        drag(to: point)
        guard var current = getDrag() else { return }
        if movedPastSlop { current.moved = true }
        setDrag(nil)
        if current.moved {
            guard let box = Self.box(of: current, in: imageRect),
                  min(box.width, box.height) >= Self.minimumSide else { return }
            let corners = Self.corners(of: box).compactMap(source)
            guard corners.count == 4 else { return }
            let xs = corners.map(\.x), ys = corners.map(\.y)
            guard let minX = xs.min(), let maxX = xs.max(),
                  let minY = ys.min(), let maxY = ys.max() else { return }
            onDrawBox(CGRect(x: minX, y: minY, width: maxX - minX, height: maxY - minY))
        } else {
            guard imageRect.contains(current.start), let clicked = source(current.start) else { return }
            let distances = prompt.points.map { existing in
                view(CGPoint(x: existing.x, y: existing.y)).map {
                    hypot($0.x - current.start.x, $0.y - current.start.y)
                } ?? .infinity
            }
            let nearest = distances.indices.min { distances[$0] < distances[$1] }
            let hit = nearest.flatMap { distances[$0] <= Self.hitRadius ? $0 : nil }
            if onTapPoint(clicked, hit) {
                onHapticTick()
            }
        }
    }

    func cancel() {
        setDrag(nil)
    }

    /// 正式画布与触控契约测试共用的 `MaskCanvasToolInput` 构造入口，避免规则漂移。
    static func makeToolInput(
        scope: String,
        isCurrent: @escaping () -> Bool,
        makeCanvas: @escaping (_ imageRect: CGRect) -> ObjectSelectCanvas,
        onTracking: @escaping (Bool) -> Void,
        onCancel: @escaping () -> Void
    ) -> MaskCanvasToolInput {
        MaskCanvasToolInput(
            scope: scope,
            touchSlop: Self.touchSlop,
            allowsHoldCommit: false,
            coversCanvas: true,
            canAcceptPoint: { _, _ in isCurrent() },
            begin: { viewPoint, _, imageRect in
                guard isCurrent() else { return }
                makeCanvas(imageRect).down(at: viewPoint)
            },
            change: { viewPoint, _, imageRect in
                guard isCurrent() else { return }
                makeCanvas(imageRect).drag(to: viewPoint)
            },
            end: { viewPoint, _, imageRect in
                guard isCurrent() else { return }
                makeCanvas(imageRect).up(at: viewPoint, movedPastSlop: false)
            },
            endWithMovement: { viewPoint, _, imageRect, movedPastSlop in
                guard isCurrent() else { return }
                makeCanvas(imageRect).up(at: viewPoint, movedPastSlop: movedPastSlop)
            },
            tracking: onTracking,
            cancel: onCancel
        )
    }

    static func box(of drag: Drag, in imageRect: CGRect) -> CGRect? {
        let raw = CGRect(
            x: min(drag.start.x, drag.end.x),
            y: min(drag.start.y, drag.end.y),
            width: abs(drag.end.x - drag.start.x),
            height: abs(drag.end.y - drag.start.y)
        ).intersection(imageRect)
        return raw.isNull ? nil : raw
    }

    static func corners(of box: CGRect) -> [CGPoint] {
        [
            CGPoint(x: box.minX, y: box.minY),
            CGPoint(x: box.maxX, y: box.minY),
            CGPoint(x: box.maxX, y: box.maxY),
            CGPoint(x: box.minX, y: box.maxY),
        ]
    }

    static func isHapticEnabled(defaults: UserDefaults = .standard) -> Bool {
        defaults.object(forKey: hapticsDefaultsKey) as? Bool ?? true
    }

    static func playLightTickIfEnabled() {
        guard isHapticEnabled() else { return }
        UIImpactFeedbackGenerator(style: .light).impactOccurred()
    }

    func view(_ point: CGPoint) -> CGPoint? {
        MaskCanvasGeometry.sourcePointToView(point, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect)
    }

    func source(_ point: CGPoint) -> CGPoint? {
        MaskCanvasGeometry.viewPointToSource(point, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect)
    }

    /// 以固定屏幕点尺寸绘制选框与正负修正点，不随画布缩放变粗或变大。
    static func drawOverlay(
        in ctx: CGContext,
        imageRect: CGRect,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        prompt: ObjectPrompt,
        drag: Drag?
    ) {
        guard !imageRect.isEmpty else { return }
        ctx.saveGState()
        ctx.clip(to: imageRect)
        if let drag, drag.moved {
            if let liveBox = box(of: drag, in: imageRect) {
                drawOutline(corners(of: liveBox), in: ctx)
            }
        } else if let box = prompt.box {
            let projected = corners(of: box).compactMap {
                MaskCanvasGeometry.sourcePointToView($0, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect)
            }
            drawOutline(projected, in: ctx)
        }
        for point in prompt.points {
            if let center = MaskCanvasGeometry.sourcePointToView(
                CGPoint(x: point.x, y: point.y),
                sourceSize: sourceSize,
                geometry: geometry,
                imageRect: imageRect
            ) {
                drawPointMark(center, add: point.add, in: ctx)
            }
        }
        ctx.restoreGState()
    }

    private static func drawOutline(_ corners: [CGPoint], in ctx: CGContext) {
        guard corners.count == 4 else { return }
        let path = CGMutablePath()
        path.addLines(between: corners)
        path.closeSubpath()
        ctx.saveGState()
        ctx.setLineJoin(.round)
        ctx.addPath(path)
        ctx.setStrokeColor(UIColor.black.withAlphaComponent(0.6).cgColor)
        ctx.setLineWidth(3.0)
        ctx.strokePath()
        ctx.addPath(path)
        ctx.setStrokeColor(UIColor.white.cgColor)
        ctx.setLineWidth(1.5)
        ctx.strokePath()
        ctx.restoreGState()
    }

    private static func drawPointMark(_ center: CGPoint, add: Bool, in ctx: CGContext) {
        let discRect = CGRect(x: center.x - 8, y: center.y - 8, width: 16, height: 16)
        ctx.saveGState()
        ctx.setFillColor((add ? UIColor.white : UIColor.black).cgColor)
        ctx.fillEllipse(in: discRect)
        ctx.setStrokeColor((add ? UIColor.black : UIColor.white).cgColor)
        ctx.setLineWidth(1.5)
        ctx.strokeEllipse(in: discRect)
        ctx.setFillColor((add ? UIColor.black : UIColor.white).cgColor)
        ctx.fill(CGRect(x: center.x - 4.5, y: center.y - 1, width: 9, height: 2))
        if add {
            ctx.fill(CGRect(x: center.x - 1, y: center.y - 4.5, width: 2, height: 9))
        }
        ctx.restoreGState()
    }
}
