import AppKit
import RawLabKit
import RawLabNative
import SwiftUI

struct MaskCanvasOverlay: View {
    @Bindable var model: EditorModel
    let imageRect: CGRect
    let sourceSize: CGSize
    let geometry: GeometrySettings
    var spacePanActive: Bool = false
    let onPan: (CGSize) -> Void
    let onPanEnd: () -> Void
    var onSpacePanActivity: () -> Void = {}
    let onMagnify: (CGFloat, CGPoint) -> Void
    let onScrollPan: (CGSize) -> Void
    let onHover: (CGPoint?) -> Void
    var contextMenuProvider: ((CGPoint?) -> NSMenu?)? = nil

    @State private var hoverViewPoint: CGPoint?

    var body: some View {
        ZStack {
            Canvas { context, _ in
                drawOverlay(in: &context)
            }
            .allowsHitTesting(false)
            .accessibilityHidden(true)

            MaskCanvasInteractionView(
                model: model,
                imageRect: imageRect,
                sourceSize: sourceSize,
                geometry: geometry,
                spacePanActive: spacePanActive,
                onHoverViewPoint: { hoverViewPoint = $0 },
                onPan: onPan,
                onPanEnd: onPanEnd,
                onSpacePanActivity: onSpacePanActivity,
                onMagnify: onMagnify,
                onScrollPan: onScrollPan,
                onHover: onHover,
                contextMenuProvider: contextMenuProvider
            )
        }
    }

    private func drawOverlay(in context: inout GraphicsContext) {
        guard imageRect.width > 0, imageRect.height > 0,
              sourceSize.width >= 1, sourceSize.height >= 1 else { return }

        if model.localEditMode == .localMasks {
            if model.maskOverlayEnabled {
                drawLiveMaskOverlayLayer(in: &context)
            }
            if let comp = model.selectedMaskComponent {
                switch comp.payload {
                case .linear(let linear):
                    drawLinearHandles(linear, in: &context)
                case .radial(let radial):
                    drawRadialHandles(radial, in: &context)
                case .brush, .raster:
                    if !spacePanActive { drawBrushCursor(in: &context) }
                case .luminanceRange, .colorRange, .lowSatProtect:
                    break
                }
            } else if !spacePanActive {
                drawBrushCursor(in: &context)
            }
        } else if model.localEditMode == .spotHeal {
            drawSpotHealItems(in: &context)
            if !spacePanActive { drawSpotCursor(in: &context) }
        }
    }

    private func drawLinearHandles(_ linear: LocalMaskLinear, in context: inout GraphicsContext) {
        guard let start = MaskCanvasGeometry.sourcePointToView(
            CGPoint(x: linear.start.x, y: linear.start.y),
            sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
        ), let end = MaskCanvasGeometry.sourcePointToView(
            CGPoint(x: linear.end.x, y: linear.end.y),
            sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
        ) else { return }

        let mid = CGPoint(x: (start.x + end.x) * 0.5, y: (start.y + end.y) * 0.5)
        let dx = end.x - start.x
        let dy = end.y - start.y
        let len = max(1.0, hypot(dx, dy))
        let nx = -dy / len
        let ny = dx / len
        let span = max(imageRect.width, imageRect.height) * 0.8

        func drawPerpendicularLine(at pt: CGPoint, dashed: Bool) {
            var line = Path()
            line.move(to: CGPoint(x: pt.x - nx * span, y: pt.y - ny * span))
            line.addLine(to: CGPoint(x: pt.x + nx * span, y: pt.y + ny * span))
            if dashed {
                context.stroke(line, with: .color(.black.opacity(0.6)), style: StrokeStyle(lineWidth: 2.5, dash: [6, 5]))
                context.stroke(line, with: .color(.white.opacity(0.85)), style: StrokeStyle(lineWidth: 1.2, dash: [6, 5]))
            } else {
                context.stroke(line, with: .color(.black.opacity(0.45)), lineWidth: 2)
                context.stroke(line, with: .color(.white.opacity(0.65)), lineWidth: 1)
            }
        }

        drawPerpendicularLine(at: start, dashed: true)
        drawPerpendicularLine(at: end, dashed: true)
        drawPerpendicularLine(at: mid, dashed: false)

        var axis = Path()
        axis.move(to: start)
        axis.addLine(to: end)
        context.stroke(axis, with: .color(.black.opacity(0.7)), lineWidth: 3)
        context.stroke(axis, with: .color(.white), lineWidth: 1.5)

        drawPin(at: start, fill: .yellow, size: 12, in: &context)
        drawPin(at: mid, fill: .white.opacity(0.9), size: 9, in: &context)
        drawPin(at: end, fill: .white, size: 12, in: &context)
    }

    private func drawRadialHandles(_ radial: LocalMaskRadial, in context: inout GraphicsContext) {
        let proj = MaskCanvasGeometry.projectRadialToView(
            radial, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
        )

        func strokeLoop(_ points: [CGPoint], color: Color, lineWidth: CGFloat, dash: [CGFloat] = []) {
            guard points.count >= 3 else { return }
            var path = Path()
            path.move(to: points[0])
            for pt in points.dropFirst() { path.addLine(to: pt) }
            path.closeSubpath()
            let style = StrokeStyle(lineWidth: lineWidth, dash: dash)
            context.stroke(path, with: .color(.black.opacity(0.6)), style: StrokeStyle(lineWidth: lineWidth + 1.5, dash: dash))
            context.stroke(path, with: .color(color), style: style)
        }

        strokeLoop(proj.outerContour, color: .white, lineWidth: 1.4)
        strokeLoop(proj.innerContour, color: .white.opacity(0.8), lineWidth: 1.0, dash: [5, 4])
        strokeLoop(proj.midpointContour, color: .yellow.opacity(0.7), lineWidth: 0.9, dash: [2, 4])

        if let center = proj.center, let posX = proj.positiveX, let knob = proj.rotationKnob {
            var stem = Path()
            stem.move(to: posX)
            stem.addLine(to: knob)
            context.stroke(stem, with: .color(.black.opacity(0.6)), lineWidth: 2.5)
            context.stroke(stem, with: .color(.yellow), lineWidth: 1.2)
            drawPin(at: knob, fill: .yellow, size: 10, in: &context)
            drawPin(at: center, fill: .yellow, size: 12, in: &context)
        } else if let center = proj.center {
            drawPin(at: center, fill: .yellow, size: 12, in: &context)
        }

        for handlePt in [proj.positiveX, proj.negativeX, proj.positiveY, proj.negativeY].compactMap({ $0 }) {
            drawPin(at: handlePt, fill: .white, size: 9, in: &context)
        }
    }

    private func drawLiveMaskOverlayLayer(in context: inout GraphicsContext) {
        let baseImage = model.maskOverlayImage
        let liveStroke = model.activeBrushPreview.stroke
        guard baseImage != nil || liveStroke != nil else { return }

        context.drawLayer { layerCtx in
            layerCtx.clip(to: Path(imageRect))
            if let baseImage {
                let resolved = layerCtx.resolve(Image(decorative: baseImage, scale: 1))
                layerCtx.draw(resolved, in: imageRect)
            }
            guard let live = liveStroke, !live.points.isEmpty else { return }
            var viewPoints: [CGPoint] = []
            viewPoints.reserveCapacity(live.points.count)
            for pt in live.points {
                if let vp = MaskCanvasGeometry.sourcePointToView(
                    CGPoint(x: pt.x, y: pt.y),
                    sourceSize: sourceSize,
                    geometry: geometry,
                    imageRect: imageRect
                ) {
                    viewPoints.append(vp)
                }
            }
            guard let firstView = viewPoints.first,
                  let anchorSrc = live.points.first else { return }
            let rPts = max(2.0, MaskCanvasGeometry.displayRadiusPoints(
                sourceLongEdgeRadius: live.radius,
                atSourcePoint: CGPoint(x: anchorSrc.x, y: anchorSrc.y),
                sourceSize: sourceSize,
                geometry: geometry,
                imageRect: imageRect
            ) ?? 12.0)
            let innerR = max(1.0, rPts * CGFloat(max(0.0, 1.0 - live.feather / 100.0)))
            let midR = (innerR + rPts) * 0.5

            var path = Path()
            path.move(to: firstView)
            if viewPoints.count == 1 {
                path.addLine(to: firstView)
            } else {
                for vp in viewPoints.dropFirst() {
                    path.addLine(to: vp)
                }
            }

            let activeLayer = model.settings.localMaskSettings.layers.first { $0.id == live.layerID }
            let activeComp = activeLayer?.components.first { $0.id == live.componentID }
            if let activeLayer, (!activeLayer.enabled || activeLayer.amount <= 0) {
                return
            }
            if let activeComp, (!activeComp.enabled || activeComp.opacity <= 0) {
                return
            }
            let enabledComponents = activeLayer?.components.filter { $0.enabled && $0.opacity > 0 } ?? []
            let isFirstEnabled = activeComp.map { comp in enabledComponents.first?.id == comp.id } ?? true
            let previewBehavior = EditorModel.brushStrokePreviewBehavior(
                erase: live.erase,
                op: activeComp?.op ?? .add,
                componentInverted: activeComp?.inverted ?? false,
                layerInverted: activeLayer?.inverted ?? false,
                isFirstEnabledComponent: isFirstEnabled
            )
            guard !previewBehavior.isNoOp else { return }

            let layerScale = (activeLayer?.amount ?? 100.0) / 100.0
            let compScale = (activeComp?.opacity ?? 100.0) / 100.0
            let flowScale = max(0.05, min(1.0, live.flow / 100.0) * min(1.0, max(0.15, live.density / 100.0)) * layerScale * compScale)
            if previewBehavior.erases {
                var eraseCtx = layerCtx
                eraseCtx.blendMode = .destinationOut
                eraseCtx.opacity = flowScale
                eraseCtx.drawLayer { sub in
                    sub.stroke(path, with: .color(.white.opacity(0.25)),
                               style: StrokeStyle(lineWidth: rPts * 2.0, lineCap: .round, lineJoin: .round))
                    sub.stroke(path, with: .color(.white.opacity(0.35)),
                               style: StrokeStyle(lineWidth: midR * 2.0, lineCap: .round, lineJoin: .round))
                    sub.stroke(path, with: .color(.white.opacity(0.65)),
                               style: StrokeStyle(lineWidth: innerR * 2.0, lineCap: .round, lineJoin: .round))
                }
            } else {
                let magenta = Color(red: 1.0, green: 0.15, blue: 0.75)
                var paintCtx = layerCtx
                paintCtx.opacity = 0.55 * flowScale
                paintCtx.drawLayer { sub in
                    sub.stroke(path, with: .color(magenta.opacity(0.22)),
                               style: StrokeStyle(lineWidth: rPts * 2.0, lineCap: .round, lineJoin: .round))
                    sub.stroke(path, with: .color(magenta.opacity(0.35)),
                               style: StrokeStyle(lineWidth: midR * 2.0, lineCap: .round, lineJoin: .round))
                    sub.stroke(path, with: .color(magenta.opacity(0.65)),
                               style: StrokeStyle(lineWidth: innerR * 2.0, lineCap: .round, lineJoin: .round))
                }
            }
        }
    }

    private func drawBrushCursor(in context: inout GraphicsContext) {
        guard let hover = hoverViewPoint,
              imageRect.contains(hover),
              let srcPt = MaskCanvasGeometry.viewPointToSource(hover, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect),
              let rPts = MaskCanvasGeometry.displayRadiusPoints(
                sourceLongEdgeRadius: model.maskBrushRadius,
                atSourcePoint: srcPt,
                sourceSize: sourceSize,
                geometry: geometry,
                imageRect: imageRect
              ) else { return }

        let outerR = max(2.0, rPts)
        let innerR = max(1.0, outerR * CGFloat(max(0.0, 1.0 - model.maskBrushFeather / 100.0)))
        let activeLayer = model.selectedMaskLayer
        let activeComp: LocalMaskComponent? = {
            if let comp = model.selectedMaskComponent, comp.kind == .brush { return comp }
            return activeLayer?.components.first { $0.kind == .brush }
        }()
        let enabledComponents = activeLayer?.components.filter { $0.enabled && $0.opacity > 0 } ?? []
        let isFirstEnabled = activeComp.map { comp in enabledComponents.first?.id == comp.id } ?? true
        // 图像蒙版上的一笔直接决定区域去留，与它落在哪个画笔组件无关。
        let paintsOnImageMask = model.selectedMaskComponent?.kind == .raster
        let cursorErases = paintsOnImageMask ? model.maskBrushErase : EditorModel.brushStrokePreviewBehavior(
            erase: model.maskBrushErase,
            op: activeComp?.op ?? .add,
            componentInverted: activeComp?.inverted ?? false,
            layerInverted: activeLayer?.inverted ?? false,
            isFirstEnabledComponent: isFirstEnabled
        ).erases
        let ringColor: Color = cursorErases ? .orange : .white

        let outerRect = CGRect(x: hover.x - outerR, y: hover.y - outerR, width: outerR * 2, height: outerR * 2)
        context.stroke(Path(ellipseIn: outerRect), with: .color(.black.opacity(0.6)), lineWidth: 2.2)
        context.stroke(Path(ellipseIn: outerRect), with: .color(ringColor), style: StrokeStyle(lineWidth: 1.2, dash: [4, 3]))

        if innerR > 2.5 && abs(outerR - innerR) > 1.5 {
            let innerRect = CGRect(x: hover.x - innerR, y: hover.y - innerR, width: innerR * 2, height: innerR * 2)
            context.stroke(Path(ellipseIn: innerRect), with: .color(.black.opacity(0.5)), lineWidth: 1.8)
            context.stroke(Path(ellipseIn: innerRect), with: .color(ringColor.opacity(0.85)), lineWidth: 1.0)
        }
    }

    private func drawSpotHealItems(in context: inout GraphicsContext) {
        for item in model.settings.spotHealSettings.items {
            let isSelected = item.id == model.selectedSpotHealID
            let alpha = item.enabled ? (isSelected ? 1.0 : 0.72) : 0.35
            let targetColor: Color = isSelected ? .yellow : .white
            let srcPt = CGPoint(x: item.target.x, y: item.target.y)
            guard let targetView = MaskCanvasGeometry.sourcePointToView(
                srcPt, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
            ) else { continue }
            let rPts = max(3.0, MaskCanvasGeometry.displayRadiusPoints(
                sourceLongEdgeRadius: item.radius,
                atSourcePoint: srcPt,
                sourceSize: sourceSize,
                geometry: geometry,
                imageRect: imageRect
            ) ?? 8.0)

            if item.shape == .stroke && item.points.count >= 2 {
                var path = Path()
                var moved = false
                for pt in item.points {
                    guard let vp = MaskCanvasGeometry.sourcePointToView(
                        CGPoint(x: pt.x, y: pt.y), sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
                    ) else { continue }
                    if !moved { path.move(to: vp); moved = true } else { path.addLine(to: vp) }
                }
                if moved {
                    context.stroke(path, with: .color(.black.opacity(0.55 * alpha)),
                                   style: StrokeStyle(lineWidth: rPts * 2 + 2, lineCap: .round, lineJoin: .round))
                    context.stroke(path, with: .color(targetColor.opacity(0.25 * alpha)),
                                   style: StrokeStyle(lineWidth: rPts * 2, lineCap: .round, lineJoin: .round))
                    context.stroke(path, with: .color(targetColor.opacity(alpha)),
                                   style: StrokeStyle(lineWidth: isSelected ? 1.8 : 1.1, lineCap: .round, lineJoin: .round))
                }
            } else {
                let circle = Path(ellipseIn: CGRect(x: targetView.x - rPts, y: targetView.y - rPts, width: rPts * 2, height: rPts * 2))
                context.stroke(circle, with: .color(.black.opacity(0.65 * alpha)), lineWidth: 2.5)
                context.stroke(circle, with: .color(targetColor.opacity(alpha)), lineWidth: isSelected ? 1.8 : 1.2)
            }

            if item.sourceMode == .manual,
               let sourceView = MaskCanvasGeometry.sourcePointToView(
                CGPoint(x: item.source.x, y: item.source.y), sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
               ) {
                var link = Path()
                link.move(to: targetView)
                link.addLine(to: sourceView)
                context.stroke(link, with: .color(.black.opacity(0.6 * alpha)), style: StrokeStyle(lineWidth: 2.0, dash: [4, 4]))
                context.stroke(link, with: .color(.cyan.opacity(0.9 * alpha)), style: StrokeStyle(lineWidth: 1.2, dash: [4, 4]))

                let srcRect = CGRect(x: sourceView.x - rPts, y: sourceView.y - rPts, width: rPts * 2, height: rPts * 2)
                context.stroke(Path(ellipseIn: srcRect), with: .color(.black.opacity(0.65 * alpha)), lineWidth: 2.2)
                context.stroke(Path(ellipseIn: srcRect), with: .color(.cyan.opacity(alpha)), style: StrokeStyle(lineWidth: 1.3, dash: [3, 3]))
                drawPin(at: sourceView, fill: .cyan.opacity(alpha), size: 7, in: &context)
            }
        }
    }

    private func drawSpotCursor(in context: inout GraphicsContext) {
        guard let hover = hoverViewPoint,
              imageRect.contains(hover),
              let srcPt = MaskCanvasGeometry.viewPointToSource(hover, sourceSize: sourceSize, geometry: geometry, imageRect: imageRect),
              let rPts = MaskCanvasGeometry.displayRadiusPoints(
                sourceLongEdgeRadius: model.spotHealToolRadius,
                atSourcePoint: srcPt,
                sourceSize: sourceSize,
                geometry: geometry,
                imageRect: imageRect
              ) else { return }

        let outerR = max(3.0, rPts)
        let rect = CGRect(x: hover.x - outerR, y: hover.y - outerR, width: outerR * 2, height: outerR * 2)
        context.stroke(Path(ellipseIn: rect), with: .color(.black.opacity(0.6)), lineWidth: 2.2)
        context.stroke(Path(ellipseIn: rect), with: .color(.white.opacity(0.95)), lineWidth: 1.2)
    }

    private func drawPin(at point: CGPoint, fill: Color, size: CGFloat, in context: inout GraphicsContext) {
        let rect = CGRect(x: point.x - size * 0.5, y: point.y - size * 0.5, width: size, height: size)
        let path = Path(ellipseIn: rect)
        context.fill(path, with: .color(fill))
        context.stroke(path, with: .color(.black.opacity(0.85)), lineWidth: 1.5)
    }
}

private struct MaskCanvasInteractionView: NSViewRepresentable {
    var model: EditorModel
    var imageRect: CGRect
    var sourceSize: CGSize
    var geometry: GeometrySettings
    var spacePanActive: Bool
    var onHoverViewPoint: (CGPoint?) -> Void
    var onPan: (CGSize) -> Void
    var onPanEnd: () -> Void
    var onSpacePanActivity: () -> Void
    var onMagnify: (CGFloat, CGPoint) -> Void
    var onScrollPan: (CGSize) -> Void
    var onHover: (CGPoint?) -> Void
    var contextMenuProvider: ((CGPoint?) -> NSMenu?)?

    func makeNSView(context: Context) -> InteractionNSView { InteractionNSView() }

    func updateNSView(_ view: InteractionNSView, context: Context) {
        view.configure(self)
    }

    static func dismantleNSView(_ view: InteractionNSView, coordinator: ()) {
        view.cancelAllInteractions()
    }

    final class InteractionNSView: NSView, MacPhotoCanvasResponder {
        enum DragMode {
            case none
            case spacePan(origin: CGPoint)
            case linearStart(layerID: String, compID: String)
            case linearEnd(layerID: String, compID: String)
            case linearMove(layerID: String, compID: String, startOrigin: LocalMaskPoint, endOrigin: LocalMaskPoint, pointerOrigin: CGPoint)
            case radialCenter(layerID: String, compID: String)
            case radialRadiusX(layerID: String, compID: String, radial: LocalMaskRadial)
            case radialRadiusY(layerID: String, compID: String, radial: LocalMaskRadial)
            case radialRotate(layerID: String, compID: String)
            case maskBrush
            case spotHealNew
            case spotManualSource(itemID: String)
            case spotTargetMove(itemID: String)
        }

        var owner: MaskCanvasInteractionView?
        private var trackingArea: NSTrackingArea?
        private var observers: [NSObjectProtocol] = []
        private var dragMode: DragMode = .none

        override var isFlipped: Bool { true }
        override var acceptsFirstResponder: Bool { true }

        private var isSpacePanning: Bool {
            if case .spacePan = dragMode { return true }
            return false
        }

        func configure(_ next: MaskCanvasInteractionView) {
            let needsCursorReset = owner?.imageRect != next.imageRect ||
                owner?.spacePanActive != next.spacePanActive ||
                owner?.model.maskRangeEyedropperActive != next.model.maskRangeEyedropperActive ||
                owner?.model.localEditMode != next.model.localEditMode
            if owner?.spacePanActive == true && !next.spacePanActive && isSpacePanning {
                dragMode = .none
                next.onPanEnd()
            }
            owner = next
            if needsCursorReset {
                window?.invalidateCursorRects(for: self)
            }
        }

        override func resetCursorRects() {
            super.resetCursorRects()
            guard let owner, owner.imageRect.width > 0, owner.imageRect.height > 0 else { return }
            let clipped = owner.imageRect.intersection(bounds)
            guard !clipped.isEmpty else { return }
            if owner.spacePanActive {
                addCursorRect(clipped, cursor: isSpacePanning ? .closedHand : .openHand)
            } else if owner.model.maskRangeEyedropperActive {
                addCursorRect(clipped, cursor: .crosshair)
            }
        }

        override func menu(for event: NSEvent) -> NSMenu? {
            guard let owner, let provider = owner.contextMenuProvider else { return super.menu(for: event) }
            let pt = convert(event.locationInWindow, from: nil)
            let normPoint: CGPoint?
            if owner.imageRect.contains(pt), let outNorm = MaskCanvasGeometry.outputNorm(fromViewPoint: pt, imageRect: owner.imageRect) {
                normPoint = MaskCanvasGeometry.clampedOutputNorm(outNorm)
            } else {
                normPoint = nil
            }
            cancelAllInteractions()
            return provider(normPoint)
        }

        override func updateTrackingAreas() {
            super.updateTrackingAreas()
            if let trackingArea { removeTrackingArea(trackingArea) }
            let area = NSTrackingArea(
                rect: bounds,
                options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect],
                owner: self,
                userInfo: nil
            )
            addTrackingArea(area)
            trackingArea = area
        }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            observers.forEach(NotificationCenter.default.removeObserver)
            observers.removeAll()
            cancelAllInteractions()
            guard let window else { return }
            for name in [NSWindow.didResignKeyNotification, NSWindow.willCloseNotification] {
                observers.append(NotificationCenter.default.addObserver(forName: name, object: window, queue: .main) { [weak self] _ in
                    self?.cancelAllInteractions()
                })
            }
            observers.append(NotificationCenter.default.addObserver(forName: NSApplication.willResignActiveNotification, object: nil, queue: .main) { [weak self] _ in
                self?.cancelAllInteractions()
            })
        }

        override func viewDidHide() {
            super.viewDidHide()
            cancelAllInteractions()
        }

        deinit {
            observers.forEach(NotificationCenter.default.removeObserver)
        }

        func cancelAllInteractions() {
            switch dragMode {
            case .maskBrush:
                owner?.model.endMaskBrushStroke()
            case .spotHealNew:
                owner?.model.endSpotHealGesture()
            case .linearStart, .linearEnd, .linearMove, .radialCenter, .radialRadiusX, .radialRadiusY, .radialRotate, .spotManualSource, .spotTargetMove:
                if owner?.model.scheduler.interacting == true {
                    owner?.model.setInteracting(false)
                }
            case .none, .spacePan:
                break
            }
            dragMode = .none
            owner?.onHoverViewPoint(nil)
            owner?.onHover(nil)
            owner?.onPanEnd()
            window?.invalidateCursorRects(for: self)
        }

        override func cancelOperation(_ sender: Any?) {
            if owner?.model.maskRangeEyedropperActive == true {
                owner?.model.cancelMaskRangeEyedropper()
            }
            if case .maskBrush = dragMode {
                dragMode = .none
                owner?.model.cancelMaskBrushStroke()
            } else if owner?.model.isMaskBrushStrokeActive == true {
                owner?.model.cancelMaskBrushStroke()
            }
            cancelAllInteractions()
        }

        override func mouseMoved(with event: NSEvent) {
            guard let owner else { return }
            let pt = convert(event.locationInWindow, from: nil)
            owner.onHoverViewPoint(bounds.contains(pt) ? pt : nil)
            if owner.imageRect.contains(pt), let outNorm = MaskCanvasGeometry.outputNorm(fromViewPoint: pt, imageRect: owner.imageRect) {
                owner.onHover(MaskCanvasGeometry.clampedOutputNorm(outNorm))
            } else {
                owner.onHover(nil)
            }
        }

        override func mouseExited(with event: NSEvent) {
            owner?.onHoverViewPoint(nil)
            owner?.onHover(nil)
        }

        override func mouseDown(with event: NSEvent) {
            guard let owner else { return }
            let pt = convert(event.locationInWindow, from: nil)
            owner.onHoverViewPoint(pt)
            window?.makeFirstResponder(self)

            if owner.spacePanActive {
                dragMode = .spacePan(origin: pt)
                window?.invalidateCursorRects(for: self)
                return
            }

            if owner.model.localEditMode == .localMasks {
                if owner.model.maskRangeEyedropperActive {
                    guard owner.imageRect.contains(pt),
                          let outNorm = MaskCanvasGeometry.outputNorm(fromViewPoint: pt, imageRect: owner.imageRect) else {
                        owner.model.cancelMaskRangeEyedropper()
                        return
                    }
                    owner.model.sampleLocalMaskRange(atOutputPoint: MaskCanvasGeometry.clampedOutputNorm(outNorm))
                    return
                }

                if let layer = owner.model.selectedMaskLayer, let comp = owner.model.selectedMaskComponent {
                    switch comp.payload {
                    case .linear(let linear):
                        if let mode = hitTestLinear(pt, linear: linear, layerID: layer.id, compID: comp.id, owner: owner) {
                            guard ParameterValueField.commitPendingInputs() else { return }
                            owner.model.setInteracting(true)
                            dragMode = mode
                            return
                        }
                    case .radial(let radial):
                        if let mode = hitTestRadial(pt, radial: radial, layerID: layer.id, compID: comp.id, owner: owner) {
                            guard ParameterValueField.commitPendingInputs() else { return }
                            owner.model.setInteracting(true)
                            dragMode = mode
                            return
                        }
                    case .brush, .raster:
                        if owner.imageRect.contains(pt),
                           let srcPt = MaskCanvasGeometry.viewPointToSource(pt, sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect) {
                            if owner.model.beginMaskBrushStroke(at: LocalMaskPoint(x: Double(srcPt.x), y: Double(srcPt.y))) {
                                dragMode = .maskBrush
                                return
                            }
                        }
                    case .luminanceRange, .colorRange, .lowSatProtect:
                        break
                    }
                } else {
                    if owner.imageRect.contains(pt),
                       let srcPt = MaskCanvasGeometry.viewPointToSource(pt, sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect) {
                        if owner.model.beginMaskBrushStroke(at: LocalMaskPoint(x: Double(srcPt.x), y: Double(srcPt.y))) {
                            dragMode = .maskBrush
                            return
                        }
                    }
                }
            } else if owner.model.localEditMode == .spotHeal {
                if let hit = hitTestSpotHeal(pt, owner: owner) {
                    guard ParameterValueField.commitPendingInputs() else { return }
                    owner.model.selectedSpotHealID = hit.itemID
                    owner.model.setInteracting(true)
                    dragMode = hit.mode
                    return
                }
                guard owner.imageRect.contains(pt),
                      let srcPt = MaskCanvasGeometry.viewPointToSource(pt, sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect) else {
                    return
                }
                let spotPt = SpotHealPoint(x: Double(srcPt.x), y: Double(srcPt.y))
                if owner.model.beginSpotHealGesture(at: spotPt, optionPressed: event.modifierFlags.contains(.option)) {
                    dragMode = .spotHealNew
                }
            }
        }

        override func mouseDragged(with event: NSEvent) {
            guard let owner else { return }
            let pt = convert(event.locationInWindow, from: nil)
            owner.onHoverViewPoint(pt)
            if case .spacePan(let origin) = dragMode {
                let delta = CGSize(width: pt.x - origin.x, height: pt.y - origin.y)
                if hypot(delta.width, delta.height) >= 1.5 {
                    owner.onSpacePanActivity()
                }
                owner.onPan(delta)
                return
            }
            guard let srcPt = MaskCanvasGeometry.viewPointToSource(pt, sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect) else { return }

            switch dragMode {
            case .none, .spacePan:
                break
            case .linearStart(let lid, let cid):
                let nextPt = LocalMaskPoint(x: Double(srcPt.x), y: Double(srcPt.y)).clamped(to: LocalMaskLimits.coordRange)
                owner.model.updateMaskComponent(layerID: lid, componentID: cid) { comp in
                    var lin = comp.linear
                    lin.start = nextPt
                    comp.linear = lin
                }
            case .linearEnd(let lid, let cid):
                let nextPt = LocalMaskPoint(x: Double(srcPt.x), y: Double(srcPt.y)).clamped(to: LocalMaskLimits.coordRange)
                owner.model.updateMaskComponent(layerID: lid, componentID: cid) { comp in
                    var lin = comp.linear
                    lin.end = nextPt
                    comp.linear = lin
                }
            case .linearMove(let lid, let cid, let startOrigin, let endOrigin, let pointerOrigin):
                let dx = Double(srcPt.x - pointerOrigin.x)
                let dy = Double(srcPt.y - pointerOrigin.y)
                owner.model.updateMaskComponent(layerID: lid, componentID: cid) { comp in
                    var lin = comp.linear
                    lin.start = LocalMaskPoint(x: startOrigin.x + dx, y: startOrigin.y + dy).clamped(to: LocalMaskLimits.coordRange)
                    lin.end = LocalMaskPoint(x: endOrigin.x + dx, y: endOrigin.y + dy).clamped(to: LocalMaskLimits.coordRange)
                    comp.linear = lin
                }
            case .radialCenter(let lid, let cid):
                let nextPt = LocalMaskPoint(x: Double(srcPt.x), y: Double(srcPt.y)).clamped(to: LocalMaskLimits.coordRange)
                owner.model.updateMaskComponent(layerID: lid, componentID: cid) { comp in
                    var rad = comp.radial
                    rad.center = nextPt
                    comp.radial = rad
                }
            case .radialRadiusX(let lid, let cid, let base):
                let radAngle = base.rotationDeg * (.pi / 180.0)
                let vx = Double(srcPt.x) - base.center.x
                let vy = Double(srcPt.y) - base.center.y
                let proj = abs(vx * cos(radAngle) + vy * sin(radAngle))
                let nextRx = min(LocalMaskLimits.radialRadiusRange.upperBound, max(LocalMaskLimits.radialRadiusRange.lowerBound, proj))
                owner.model.updateMaskComponent(layerID: lid, componentID: cid) { comp in
                    var rad = comp.radial
                    rad.radiusX = nextRx
                    comp.radial = rad
                }
            case .radialRadiusY(let lid, let cid, let base):
                let radAngle = base.rotationDeg * (.pi / 180.0)
                let vx = Double(srcPt.x) - base.center.x
                let vy = Double(srcPt.y) - base.center.y
                let proj = abs(-vx * sin(radAngle) + vy * cos(radAngle))
                let nextRy = min(LocalMaskLimits.radialRadiusRange.upperBound, max(LocalMaskLimits.radialRadiusRange.lowerBound, proj))
                owner.model.updateMaskComponent(layerID: lid, componentID: cid) { comp in
                    var rad = comp.radial
                    rad.radiusY = nextRy
                    comp.radial = rad
                }
            case .radialRotate(let lid, let cid):
                owner.model.updateMaskComponent(layerID: lid, componentID: cid) { comp in
                    var rad = comp.radial
                    let vx = Double(srcPt.x) - rad.center.x
                    let vy = Double(srcPt.y) - rad.center.y
                    if hypot(vx, vy) > 1.0e-4 {
                        var deg = atan2(vy, vx) * (180.0 / .pi)
                        if deg > 180.0 { deg -= 360.0 }
                        if deg < -180.0 { deg += 360.0 }
                        rad.rotationDeg = deg
                    }
                    comp.radial = rad
                }
            case .maskBrush:
                owner.model.appendMaskBrushPoint(LocalMaskPoint(x: Double(srcPt.x), y: Double(srcPt.y)))
            case .spotHealNew:
                owner.model.appendSpotHealPoint(SpotHealPoint(x: Double(srcPt.x), y: Double(srcPt.y)))
            case .spotManualSource(let itemID):
                let next = SpotHealPoint(x: Double(srcPt.x), y: Double(srcPt.y)).clamped()
                owner.model.updateSpotHealItem(id: itemID) { $0.source = next }
            case .spotTargetMove(let itemID):
                let next = SpotHealPoint(x: Double(srcPt.x), y: Double(srcPt.y)).clamped()
                owner.model.updateSpotHealItem(id: itemID) { item in
                    let dx = next.x - item.target.x
                    let dy = next.y - item.target.y
                    item.target = next
                    if item.shape == .stroke && !item.points.isEmpty {
                        item.points = item.points.map { SpotHealPoint(x: $0.x + dx, y: $0.y + dy).clamped() }
                    }
                }
            }
        }

        override func mouseUp(with event: NSEvent) {
            switch dragMode {
            case .maskBrush:
                owner?.model.endMaskBrushStroke()
            case .spotHealNew:
                owner?.model.endSpotHealGesture()
            case .linearStart, .linearEnd, .linearMove, .radialCenter, .radialRadiusX, .radialRadiusY, .radialRotate, .spotManualSource, .spotTargetMove:
                if owner?.model.scheduler.interacting == true {
                    owner?.model.setInteracting(false)
                }
            case .spacePan:
                owner?.onPanEnd()
                dragMode = .none
                window?.invalidateCursorRects(for: self)
                return
            case .none:
                break
            }
            dragMode = .none
        }

        override func magnify(with event: NSEvent) {
            if event.magnification.isFinite, let onMagnify = owner?.onMagnify {
                let multiplier = max(0.5, min(2.0, 1 + event.magnification))
                onMagnify(multiplier, convert(event.locationInWindow, from: nil))
            }
        }

        override func scrollWheel(with event: NSEvent) {
            let point = convert(event.locationInWindow, from: nil)
            let zoomModifier = event.modifierFlags.contains(.option) || event.modifierFlags.contains(.command)
            if !event.hasPreciseScrollingDeltas || zoomModifier {
                if event.scrollingDeltaY.isFinite, abs(event.scrollingDeltaY) > 0.001 {
                    let steps = event.hasPreciseScrollingDeltas
                        ? max(-4.0, min(4.0, event.scrollingDeltaY / 30.0))
                        : (event.scrollingDeltaY > 0 ? 1.0 : -1.0)
                    owner?.onMagnify(pow(1.18, steps), point)
                    return
                }
            } else if event.hasPreciseScrollingDeltas {
                if event.scrollingDeltaX.isFinite, event.scrollingDeltaY.isFinite,
                   abs(event.scrollingDeltaX) > 0.001 || abs(event.scrollingDeltaY) > 0.001 {
                    owner?.onScrollPan(CGSize(width: event.scrollingDeltaX, height: event.scrollingDeltaY))
                    return
                }
            }
            super.scrollWheel(with: event)
        }

        private func hitTestLinear(
            _ pt: CGPoint,
            linear: LocalMaskLinear,
            layerID: String,
            compID: String,
            owner: MaskCanvasInteractionView
        ) -> DragMode? {
            guard let start = MaskCanvasGeometry.sourcePointToView(
                CGPoint(x: linear.start.x, y: linear.start.y), sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect
            ), let end = MaskCanvasGeometry.sourcePointToView(
                CGPoint(x: linear.end.x, y: linear.end.y), sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect
            ) else { return nil }
            let hitR: CGFloat = 14.0
            if hypot(pt.x - start.x, pt.y - start.y) <= hitR {
                return .linearStart(layerID: layerID, compID: compID)
            }
            if hypot(pt.x - end.x, pt.y - end.y) <= hitR {
                return .linearEnd(layerID: layerID, compID: compID)
            }
            let mid = CGPoint(x: (start.x + end.x) * 0.5, y: (start.y + end.y) * 0.5)
            if hypot(pt.x - mid.x, pt.y - mid.y) <= hitR,
               let srcOrigin = MaskCanvasGeometry.viewPointToSource(pt, sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect) {
                return .linearMove(layerID: layerID, compID: compID, startOrigin: linear.start, endOrigin: linear.end, pointerOrigin: srcOrigin)
            }
            return nil
        }

        private func hitTestRadial(
            _ pt: CGPoint,
            radial: LocalMaskRadial,
            layerID: String,
            compID: String,
            owner: MaskCanvasInteractionView
        ) -> DragMode? {
            let proj = MaskCanvasGeometry.projectRadialToView(
                radial, sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect, contourSteps: 16
            )
            let hitR: CGFloat = 14.0
            if let knob = proj.rotationKnob, hypot(pt.x - knob.x, pt.y - knob.y) <= hitR {
                return .radialRotate(layerID: layerID, compID: compID)
            }
            if let center = proj.center, hypot(pt.x - center.x, pt.y - center.y) <= hitR {
                return .radialCenter(layerID: layerID, compID: compID)
            }
            for xPt in [proj.positiveX, proj.negativeX].compactMap({ $0 }) {
                if hypot(pt.x - xPt.x, pt.y - xPt.y) <= hitR {
                    return .radialRadiusX(layerID: layerID, compID: compID, radial: radial)
                }
            }
            for yPt in [proj.positiveY, proj.negativeY].compactMap({ $0 }) {
                if hypot(pt.x - yPt.x, pt.y - yPt.y) <= hitR {
                    return .radialRadiusY(layerID: layerID, compID: compID, radial: radial)
                }
            }
            return nil
        }

        private func hitTestSpotHeal(
            _ pt: CGPoint,
            owner: MaskCanvasInteractionView
        ) -> (itemID: String, mode: DragMode)? {
            let hitR: CGFloat = 14.0
            for item in owner.model.settings.spotHealSettings.items.reversed() {
                if item.sourceMode == .manual,
                   let sourceView = MaskCanvasGeometry.sourcePointToView(
                    CGPoint(x: item.source.x, y: item.source.y),
                    sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect
                   ),
                   hypot(pt.x - sourceView.x, pt.y - sourceView.y) <= hitR {
                    return (item.id, .spotManualSource(itemID: item.id))
                }
            }
            for item in owner.model.settings.spotHealSettings.items.reversed() {
                if let targetView = MaskCanvasGeometry.sourcePointToView(
                    CGPoint(x: item.target.x, y: item.target.y),
                    sourceSize: owner.sourceSize, geometry: owner.geometry, imageRect: owner.imageRect
                ), hypot(pt.x - targetView.x, pt.y - targetView.y) <= hitR {
                    return (item.id, .spotTargetMove(itemID: item.id))
                }
            }
            return nil
        }
    }
}
