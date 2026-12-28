import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import UIKit

final class PhotoMaskToolRecognizer: UIGestureRecognizer {
    var canBegin: ((CGPoint) -> Bool)?
    var touchSlop: CGFloat = 5.0 {
        didSet {
            if case .idle = arbitrator.phase {
                arbitrator.touchSlop = touchSlop
            }
        }
    }
    var allowsHoldCommit = true
    var onTracking: ((Bool) -> Void)?
    override var isEnabled: Bool {
        didSet {
            if !isEnabled { reset() }
        }
    }
    private(set) var point = CGPoint.zero
    private(set) var pendingBeginPoint: CGPoint?
    private(set) var didMovePastSlop = false
    private(set) var lastAppliedState: UIGestureRecognizer.State = .possible
    private var recognizerBegan = false
    private var arbitrator = MaskGestureArbitrator(touchSlop: 5.0)
    private var commitTimer: DispatchWorkItem?
    private var trackedTouch: UITouch?

    func consumePendingBeginPoint() -> CGPoint? {
        defer { pendingBeginPoint = nil }
        return pendingBeginPoint
    }

    private func activeTouchCount(in event: UIEvent?) -> Int {
        event?.allTouches?.filter { $0.phase != .ended && $0.phase != .cancelled }.count ?? 0
    }

    private func cancelCommitTimer() {
        commitTimer?.cancel()
        commitTimer = nil
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) {
        let count = activeTouchCount(in: event)
        guard count == 1, let touch = touches.first else {
            cancelCommitTimer()
            trackedTouch = nil
            let action = arbitrator.touchesBegan(activeTouchCount: count, point: point, canBegin: false)
            apply(action)
            return
        }
        let loc = touch.location(in: view)
        point = loc
        trackedTouch = touch
        didMovePastSlop = false
        arbitrator.touchSlop = touchSlop
        let action = arbitrator.touchesBegan(activeTouchCount: 1, point: loc, canBegin: canBegin?(loc) == true)
        apply(action)
        if case .tentative = arbitrator.phase { onTracking?(true) }
        if allowsHoldCommit, case .tentative = arbitrator.phase {
            cancelCommitTimer()
            let timer = DispatchWorkItem { [weak self] in
                guard let self else { return }
                let timeoutAction = self.arbitrator.commitTentativeTimeout()
                self.apply(timeoutAction)
            }
            commitTimer = timer
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.055, execute: timer)
        }
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent) {
        let count = activeTouchCount(in: event)
        guard count == 1, let touch = trackedTouch ?? touches.first else {
            cancelCommitTimer()
            let action = arbitrator.touchesMoved(activeTouchCount: count, point: point)
            apply(action)
            return
        }
        let loc = touch.location(in: view)
        point = loc
        let action = arbitrator.touchesMoved(activeTouchCount: 1, point: loc)
        if case .begin = action {
            didMovePastSlop = true
            cancelCommitTimer()
        }
        apply(action)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent) {
        cancelCommitTimer()
        let count = activeTouchCount(in: event)
        if let touch = trackedTouch ?? touches.first {
            point = touch.location(in: view)
        }
        trackedTouch = nil
        let actions = arbitrator.touchesEnded(activeTouchCount: max(1, count), point: point)
        if actions.isEmpty {
            state = .failed
            return
        }
        if actions.count == 2,
           case .begin(let start) = actions[0],
           case .end(let end) = actions[1] {
            pendingBeginPoint = start
            recognizerBegan = false
            point = end
            lastAppliedState = .ended
            state = .ended
            return
        }
        for action in actions {
            apply(action)
        }
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent) {
        cancelCommitTimer()
        trackedTouch = nil
        apply(arbitrator.touchesCancelled())
    }

    override func reset() {
        cancelCommitTimer()
        trackedTouch = nil
        pendingBeginPoint = nil
        didMovePastSlop = false
        lastAppliedState = .possible
        recognizerBegan = false
        arbitrator = MaskGestureArbitrator(touchSlop: touchSlop)
        onTracking?(false)
        super.reset()
    }

    override func canPrevent(_ preventedGestureRecognizer: UIGestureRecognizer) -> Bool { false }
    override func canBePrevented(by preventingGestureRecognizer: UIGestureRecognizer) -> Bool { false }

    private func apply(_ action: MaskGestureAction) {
        switch action {
        case .none:
            break
        case .begin(let pt):
            point = pt
            pendingBeginPoint = pt
            recognizerBegan = true
            lastAppliedState = .began
            state = .began
        case .move(let pt):
            point = pt
            if recognizerBegan {
                lastAppliedState = .changed
                state = .changed
            }
        case .end(let pt):
            point = pt
            if recognizerBegan {
                recognizerBegan = false
                lastAppliedState = .ended
                state = .ended
            } else {
                lastAppliedState = .failed
                state = .failed
            }
        case .cancel:
            if recognizerBegan {
                recognizerBegan = false
                lastAppliedState = .cancelled
                state = .cancelled
            } else {
                lastAppliedState = .failed
                state = .failed
            }
        case .fail:
            recognizerBegan = false
            pendingBeginPoint = nil
            lastAppliedState = .failed
            state = .failed
        }
    }
}

final class MaskOverlayCanvasView: UIView {
    var imageRect: CGRect = .zero
    var renderState: MaskCanvasRenderOverlayState = .init()

    override func draw(_ rect: CGRect) {
        guard !imageRect.isEmpty, let ctx = UIGraphicsGetCurrentContext() else { return }
        let srcSize = MaskCanvasGeometry.resolvedSourceSize(
            sourceNativeSize: renderState.sourceNativeSize,
            outputNativeSize: renderState.outputNativeSize,
            geometry: renderState.geometry
        )

        if renderState.isObjectSelectOpen {
            ObjectSelectCanvas.drawOverlay(
                in: ctx,
                imageRect: imageRect,
                sourceSize: srcSize,
                geometry: renderState.geometry,
                prompt: renderState.objectPrompt,
                drag: renderState.objectDrag
            )
            return
        }

        #if !RAWLAB_INSPECTION_NATIVE_ONLY
        if renderState.isLocalMasksActive {
            drawLocalMaskHandles(in: ctx, srcSize: srcSize)
        }
        if renderState.isSpotHealActive {
            drawSpotHealMarkers(in: ctx, srcSize: srcSize)
        }
        #endif
    }

    #if !RAWLAB_INSPECTION_NATIVE_ONLY
    private func drawLocalMaskHandles(in ctx: CGContext, srcSize: CGSize) {
        guard let layerID = renderState.selectedMaskLayerID,
              let layer = renderState.localMasks.layers.first(where: { $0.id == layerID }),
              let compID = renderState.selectedMaskComponentID,
              let comp = layer.components.first(where: { $0.id == compID }) else { return }

        switch comp.payload {
        case .linear(let linear):
            let projected = GeometryCoordinateMapper.projectLinearMaskHandles(
                linear,
                sourceSize: srcSize,
                geometry: renderState.geometry
            )
            if let sNorm = projected.start, let eNorm = projected.end {
                let s = MaskCanvasGeometry.outputNormToViewPoint(sNorm, imageRect: imageRect)
                let e = MaskCanvasGeometry.outputNormToViewPoint(eNorm, imageRect: imageRect)
                ctx.saveGState()
                ctx.setStrokeColor(UIColor.white.withAlphaComponent(0.9).cgColor)
                ctx.setLineWidth(1.5)
                ctx.move(to: s)
                ctx.addLine(to: e)
                ctx.strokePath()

                let dx = e.x - s.x
                let dy = e.y - s.y
                let len = hypot(dx, dy)
                if len > 4 {
                    let nx = -dy / len * 48
                    let ny = dx / len * 48
                    ctx.setStrokeColor(UIColor.white.withAlphaComponent(0.45).cgColor)
                    ctx.setLineDash(phase: 0, lengths: [4, 4])
                    ctx.move(to: CGPoint(x: s.x - nx, y: s.y - ny))
                    ctx.addLine(to: CGPoint(x: s.x + nx, y: s.y + ny))
                    ctx.move(to: CGPoint(x: e.x - nx, y: e.y - ny))
                    ctx.addLine(to: CGPoint(x: e.x + nx, y: e.y + ny))
                    ctx.strokePath()
                }
                ctx.restoreGState()
                drawHandleDot(in: ctx, at: s, fill: .systemYellow)
                drawHandleDot(in: ctx, at: e, fill: .white)
            }

        case .radial(let radial):
            let projected = GeometryCoordinateMapper.projectRadialMaskHandles(
                radial,
                sourceSize: srcSize,
                geometry: renderState.geometry,
                contourSteps: 64
            )
            drawContour(in: ctx, norms: projected.outerContour, dashed: false, alpha: 0.9)
            drawContour(in: ctx, norms: projected.innerContour, dashed: true, alpha: 0.65)
            if let centerNorm = projected.center {
                let centerPt = MaskCanvasGeometry.outputNormToViewPoint(centerNorm, imageRect: imageRect)
                if let posXNorm = projected.positiveX {
                    let posXPt = MaskCanvasGeometry.outputNormToViewPoint(posXNorm, imageRect: imageRect)
                    if let rotPt = MaskCanvasGeometry.radialRotationHandleViewPoint(
                        radial: radial,
                        sourceSize: srcSize,
                        geometry: renderState.geometry,
                        imageRect: imageRect
                    ) {
                        ctx.saveGState()
                        ctx.setStrokeColor(UIColor.systemYellow.withAlphaComponent(0.85).cgColor)
                        ctx.setLineWidth(1.5)
                        ctx.move(to: posXPt)
                        ctx.addLine(to: rotPt)
                        ctx.strokePath()
                        ctx.restoreGState()
                        drawHandleDot(in: ctx, at: rotPt, fill: .systemYellow, radius: 6)
                    }
                }
                drawHandleDot(in: ctx, at: centerPt, fill: .systemYellow, radius: 7)
            }
            for normOpt in [projected.positiveX, projected.negativeX, projected.positiveY, projected.negativeY] {
                if let norm = normOpt {
                    drawHandleDot(in: ctx, at: MaskCanvasGeometry.outputNormToViewPoint(norm, imageRect: imageRect), fill: .white, radius: 6)
                }
            }

        case .brush, .raster:
            if let brushPt = renderState.activeBrushPoint,
               let outNorm = GeometryCoordinateMapper.sourceNormToOutputNorm(
                   brushPt,
                   sourceSize: srcSize,
                   geometry: renderState.geometry
               ),
               let radiusPts = GeometryCoordinateMapper.sourceLongEdgeRadiusToOutputPoints(
                   radius: renderState.activeBrushRadius,
                   atSourceNorm: brushPt,
                   sourceSize: srcSize,
                   outputDisplaySize: imageRect.size,
                   geometry: renderState.geometry
               ) {
                let center = MaskCanvasGeometry.outputNormToViewPoint(outNorm, imageRect: imageRect)
                let circleRect = CGRect(x: center.x - radiusPts, y: center.y - radiusPts, width: radiusPts * 2, height: radiusPts * 2)
                ctx.saveGState()
                ctx.setStrokeColor(UIColor.black.withAlphaComponent(0.6).cgColor)
                ctx.setLineWidth(3.0)
                ctx.strokeEllipse(in: circleRect)
                ctx.setStrokeColor(UIColor.systemYellow.cgColor)
                ctx.setLineWidth(1.5)
                ctx.strokeEllipse(in: circleRect)
                ctx.restoreGState()
            }

        case .luminanceRange, .colorRange, .lowSatProtect:
            break
        }
    }

    private func drawSpotHealMarkers(in ctx: CGContext, srcSize: CGSize) {
        for item in renderState.spotHeal.items {
            let isSelected = item.id == renderState.selectedSpotHealID
            let strokeColor: UIColor = isSelected ? .systemYellow : (item.enabled ? .white : .lightGray)
            let tgtSrc = CGPoint(x: item.target.x, y: item.target.y)
            guard let tgtOut = GeometryCoordinateMapper.sourceNormToOutputNorm(
                tgtSrc,
                sourceSize: srcSize,
                geometry: renderState.geometry
            ) else { continue }
            let tgtPt = MaskCanvasGeometry.outputNormToViewPoint(tgtOut, imageRect: imageRect)
            let radiusPts = max(6.0, GeometryCoordinateMapper.sourceLongEdgeRadiusToOutputPoints(
                radius: item.radius,
                atSourceNorm: tgtSrc,
                sourceSize: srcSize,
                outputDisplaySize: imageRect.size,
                geometry: renderState.geometry
            ) ?? 12.0)

            if item.shape == .stroke && item.points.count >= 2 {
                let path = UIBezierPath()
                var started = false
                for p in item.points {
                    if let o = GeometryCoordinateMapper.sourceNormToOutputNorm(
                        CGPoint(x: p.x, y: p.y),
                        sourceSize: srcSize,
                        geometry: renderState.geometry
                    ) {
                        let vp = MaskCanvasGeometry.outputNormToViewPoint(o, imageRect: imageRect)
                        if !started {
                            path.move(to: vp)
                            started = true
                        } else {
                            path.addLine(to: vp)
                        }
                    }
                }
                if started {
                    ctx.saveGState()
                    ctx.setStrokeColor(strokeColor.withAlphaComponent(item.enabled ? 0.5 : 0.25).cgColor)
                    ctx.setLineWidth(max(2.0, radiusPts * 2.0))
                    ctx.setLineCap(.round)
                    ctx.setLineJoin(.round)
                    ctx.addPath(path.cgPath)
                    ctx.strokePath()
                    ctx.restoreGState()
                }
            }

            let circleRect = CGRect(x: tgtPt.x - radiusPts, y: tgtPt.y - radiusPts, width: radiusPts * 2, height: radiusPts * 2)
            ctx.saveGState()
            ctx.setStrokeColor(UIColor.black.withAlphaComponent(0.55).cgColor)
            ctx.setLineWidth(3.0)
            ctx.strokeEllipse(in: circleRect)
            ctx.setStrokeColor(strokeColor.withAlphaComponent(item.enabled ? 0.95 : 0.45).cgColor)
            ctx.setLineWidth(isSelected ? 2.0 : 1.5)
            ctx.strokeEllipse(in: circleRect)
            ctx.restoreGState()

            if item.sourceMode == .manual,
               let srcOut = GeometryCoordinateMapper.sourceNormToOutputNorm(
                   CGPoint(x: item.source.x, y: item.source.y),
                   sourceSize: srcSize,
                   geometry: renderState.geometry
               ) {
                let srcPt = MaskCanvasGeometry.outputNormToViewPoint(srcOut, imageRect: imageRect)
                ctx.saveGState()
                ctx.setStrokeColor(strokeColor.withAlphaComponent(0.8).cgColor)
                ctx.setLineWidth(1.5)
                ctx.setLineDash(phase: 0, lengths: [4, 4])
                ctx.move(to: tgtPt)
                ctx.addLine(to: srcPt)
                ctx.strokePath()
                ctx.restoreGState()

                let srcRect = CGRect(x: srcPt.x - radiusPts, y: srcPt.y - radiusPts, width: radiusPts * 2, height: radiusPts * 2)
                ctx.saveGState()
                ctx.setStrokeColor(UIColor.systemCyan.withAlphaComponent(0.9).cgColor)
                ctx.setLineWidth(1.5)
                ctx.setLineDash(phase: 0, lengths: [3, 3])
                ctx.strokeEllipse(in: srcRect)
                ctx.restoreGState()
                drawHandleDot(in: ctx, at: srcPt, fill: .systemCyan, radius: 5)
            }
        }

        if let activePt = renderState.activeSpotPoint,
           let outNorm = GeometryCoordinateMapper.sourceNormToOutputNorm(
               activePt,
               sourceSize: srcSize,
               geometry: renderState.geometry
           ),
           let radiusPts = GeometryCoordinateMapper.sourceLongEdgeRadiusToOutputPoints(
               radius: renderState.activeSpotRadius,
               atSourceNorm: activePt,
               sourceSize: srcSize,
               outputDisplaySize: imageRect.size,
               geometry: renderState.geometry
           ) {
            let vp = MaskCanvasGeometry.outputNormToViewPoint(outNorm, imageRect: imageRect)
            let rect = CGRect(x: vp.x - radiusPts, y: vp.y - radiusPts, width: radiusPts * 2, height: radiusPts * 2)
            ctx.saveGState()
            ctx.setStrokeColor(UIColor.systemYellow.cgColor)
            ctx.setLineWidth(1.75)
            ctx.strokeEllipse(in: rect)
            ctx.restoreGState()
        }
    }

    private func drawContour(in ctx: CGContext, norms: [CGPoint], dashed: Bool, alpha: CGFloat) {
        guard norms.count >= 2 else { return }
        ctx.saveGState()
        ctx.setStrokeColor(UIColor.white.withAlphaComponent(alpha).cgColor)
        ctx.setLineWidth(1.5)
        if dashed {
            ctx.setLineDash(phase: 0, lengths: [5, 4])
        }
        let pts = norms.map { MaskCanvasGeometry.outputNormToViewPoint($0, imageRect: imageRect) }
        ctx.move(to: pts[0])
        for pt in pts.dropFirst() {
            ctx.addLine(to: pt)
        }
        ctx.closePath()
        ctx.strokePath()
        ctx.restoreGState()
    }

    private func drawHandleDot(in ctx: CGContext, at point: CGPoint, fill: UIColor, radius: CGFloat = 6.5) {
        let dotRect = CGRect(x: point.x - radius, y: point.y - radius, width: radius * 2, height: radius * 2)
        ctx.saveGState()
        ctx.setFillColor(fill.cgColor)
        ctx.fillEllipse(in: dotRect)
        ctx.setStrokeColor(UIColor.black.withAlphaComponent(0.75).cgColor)
        ctx.setLineWidth(1.5)
        ctx.strokeEllipse(in: dotRect)
        ctx.restoreGState()
    }
    #endif
}
