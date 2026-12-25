import RawLabKit
import SwiftUI

/// 「选择物体」在照片上的拖和点。画布上别的工具在它打开时都让开。
struct ObjectSelectCanvas {
    private static let clickDistance: CGFloat = 4
    private static let minimumSide: CGFloat = 24
    private static let hitRadius: CGFloat = 12

    let model: EditorModel
    let imageRect: CGRect
    let sourceSize: CGSize
    let geometry: GeometrySettings
    let isOpen: Bool

    init(model: EditorModel, imageRect: CGRect, sourceSize: CGSize, geometry: GeometrySettings) {
        self.model = model
        self.imageRect = imageRect
        self.sourceSize = sourceSize
        self.geometry = geometry
        isOpen = model.objectSelect.state.isOpen
    }

    /// 工具没打开时返回 false，照常处理。
    func down(at point: CGPoint) -> Bool {
        guard model.objectSelect.state.isOpen else { return false }
        // 从照片外面开始拖也算：贴着边的物体要这样才圈得全。
        model.objectSelect.drag = .init(start: point, end: point)
        return true
    }

    func drag(to point: CGPoint) {
        guard var drag = model.objectSelect.drag else { return }
        drag.end = point
        if hypot(point.x - drag.start.x, point.y - drag.start.y) >= Self.clickDistance { drag.moved = true }
        model.objectSelect.drag = drag
    }

    func up(at point: CGPoint) {
        drag(to: point)
        guard let drag = model.objectSelect.drag else { return }
        model.objectSelect.drag = nil
        if drag.moved {
            guard let box = box(of: drag), min(box.width, box.height) >= Self.minimumSide else { return }
            let corners = Self.corners(of: box).compactMap(source)
            guard corners.count == 4 else { return }
            let xs = corners.map(\.x), ys = corners.map(\.y)
            let area = CGRect(x: xs.min()!, y: ys.min()!, width: xs.max()! - xs.min()!, height: ys.max()! - ys.min()!)
            model.changeObjectSelect { $0.draw(area) }
        } else {
            guard imageRect.contains(drag.start), let clicked = source(drag.start) else { return }
            let distances = model.objectSelect.state.prompt.points.map { existing in
                view(CGPoint(x: existing.x, y: existing.y)).map { hypot($0.x - drag.start.x, $0.y - drag.start.y) } ?? .infinity
            }
            let nearest = distances.indices.min { distances[$0] < distances[$1] }
            let hit = nearest.flatMap { distances[$0] <= Self.hitRadius ? $0 : nil }
            model.changeObjectSelect { $0.click(x: clicked.x, y: clicked.y, hit: hit) }
        }
    }

    /// 拖出的框在照片里的部分。
    func box(of drag: ObjectSelectTool.Drag) -> CGRect? {
        let box = CGRect(x: min(drag.start.x, drag.end.x), y: min(drag.start.y, drag.end.y),
                         width: abs(drag.end.x - drag.start.x), height: abs(drag.end.y - drag.start.y)).intersection(imageRect)
        return box.isNull ? nil : box
    }

    static func corners(of box: CGRect) -> [CGPoint] {
        [CGPoint(x: box.minX, y: box.minY), CGPoint(x: box.maxX, y: box.minY),
         CGPoint(x: box.maxX, y: box.maxY), CGPoint(x: box.minX, y: box.maxY)]
    }

    func view(_ point: CGPoint) -> CGPoint? {
        MaskCanvasGeometry.sourcePointToView(point, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect)
    }

    private func source(_ point: CGPoint) -> CGPoint? {
        MaskCanvasGeometry.viewPointToSource(point, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect)
    }
}

/// 工具打开时照片上只有这些：选中的区域、框和点。
struct ObjectSelectOverlay: View {
    let canvas: ObjectSelectCanvas

    var body: some View {
        let tool = canvas.model.objectSelect
        let overlay = tool.overlay, prompt = tool.state.prompt, drag = tool.drag
        Canvas { context, _ in
            context.clip(to: Path(canvas.imageRect))
            if let overlay {
                context.draw(Image(decorative: overlay, scale: 1), in: canvas.imageRect)
            }
            if let drag, drag.moved {
                if let box = canvas.box(of: drag) { outline(ObjectSelectCanvas.corners(of: box), in: &context) }
            } else if let box = prompt.box {
                outline(ObjectSelectCanvas.corners(of: box).compactMap(canvas.view), in: &context)
            }
            for point in prompt.points {
                if let center = canvas.view(CGPoint(x: point.x, y: point.y)) { mark(center, add: point.add, in: &context) }
            }
        }
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }

    private func outline(_ corners: [CGPoint], in context: inout GraphicsContext) {
        guard corners.count == 4 else { return }
        var path = Path()
        path.addLines(corners)
        path.closeSubpath()
        context.stroke(path, with: .color(.black.opacity(0.6)), lineWidth: 3)
        context.stroke(path, with: .color(.white), lineWidth: 1.5)
    }

    private func mark(_ center: CGPoint, add: Bool, in context: inout GraphicsContext) {
        let disc = Path(ellipseIn: CGRect(x: center.x - 8, y: center.y - 8, width: 16, height: 16))
        var sign = Path(CGRect(x: center.x - 4.5, y: center.y - 1, width: 9, height: 2))
        if add { sign.addRect(CGRect(x: center.x - 1, y: center.y - 4.5, width: 2, height: 9)) }
        context.fill(disc, with: .color(add ? .white : .black))
        context.stroke(disc, with: .color(add ? .black : .white), lineWidth: 1.5)
        context.fill(sign, with: .color(add ? .black : .white))
    }
}
