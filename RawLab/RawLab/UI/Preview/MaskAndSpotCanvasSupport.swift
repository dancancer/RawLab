import CoreGraphics
import Foundation
import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif


enum MaskCanvasHandleHit: Equatable {
    case linearStart(componentID: String)
    case linearEnd(componentID: String)
    case radialCenter(componentID: String)
    case radialRadiusX(componentID: String)
    case radialRadiusY(componentID: String)
    case radialRotation(componentID: String)
    case spotTarget(itemID: String)
    case spotSource(itemID: String)
}

struct MaskCanvasRenderOverlayState: Equatable {
    var localMasks: LocalMaskStackSettings = .init()
    var spotHeal: SpotHealSettings = .init()
    var geometry: GeometrySettings = .init()
    var sourceNativeSize: CGSize? = nil
    var outputNativeSize: CGSize? = nil
    var selectedMaskLayerID: String? = nil
    var selectedMaskComponentID: String? = nil
    var selectedSpotHealID: String? = nil
    var isLocalMasksActive: Bool = false
    var isSpotHealActive: Bool = false
    var activeBrushRadius: Double = 0.03
    var activeBrushPoint: CGPoint? = nil
    var activeSpotPoint: CGPoint? = nil
    var activeSpotRadius: Double = 0.015
    var eyedropperActive: Bool = false
    var isObjectSelectOpen: Bool = false
    var objectPrompt: ObjectPrompt = .init()
    var objectDrag: ObjectSelectCanvas.Drag? = nil
}

struct MaskCanvasToolInput {
    let scope: String
    let touchSlop: CGFloat
    let allowsHoldCommit: Bool
    let coversCanvas: Bool
    let canAcceptPoint: (_ viewPoint: CGPoint, _ imageRect: CGRect) -> Bool
    let begin: (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void
    let change: (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void
    let end: (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void
    let endWithMovement: ((_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect, _ movedPastSlop: Bool) -> Void)?
    let tracking: ((Bool) -> Void)?
    let cancel: () -> Void

    init(
        scope: String,
        touchSlop: CGFloat = 5.0,
        allowsHoldCommit: Bool = true,
        coversCanvas: Bool = false,
        canAcceptPoint: @escaping (_ viewPoint: CGPoint, _ imageRect: CGRect) -> Bool,
        begin: @escaping (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void,
        change: @escaping (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void,
        end: @escaping (_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect) -> Void,
        endWithMovement: ((_ viewPoint: CGPoint, _ outputNorm: CGPoint, _ imageRect: CGRect, _ movedPastSlop: Bool) -> Void)? = nil,
        tracking: ((Bool) -> Void)? = nil,
        cancel: @escaping () -> Void
    ) {
        self.scope = scope
        self.touchSlop = touchSlop
        self.allowsHoldCommit = allowsHoldCommit
        self.coversCanvas = coversCanvas
        self.canAcceptPoint = canAcceptPoint
        self.begin = begin
        self.change = change
        self.end = end
        self.endWithMovement = endWithMovement
        self.tracking = tracking
        self.cancel = cancel
    }
}


enum MaskCanvasGeometry {
    static let minimumHandleHitRadiusPoints: CGFloat = 24.0

    static func resolvedSourceSize(
        sourceNativeSize: CGSize?,
        outputNativeSize: CGSize?,
        geometry: GeometrySettings
    ) -> CGSize {
        if let sourceNativeSize, sourceNativeSize.width >= 1, sourceNativeSize.height >= 1 {
            return sourceNativeSize
        }
        if let outputNativeSize, outputNativeSize.width >= 1, outputNativeSize.height >= 1 {
            return GeometryCoordinateMapper.inferSourceSize(outputSize: outputNativeSize, geometry: geometry)
        }
        return CGSize(width: 1000, height: 1000)
    }

    static func outputNormToViewPoint(_ norm: CGPoint, imageRect: CGRect) -> CGPoint {
        CGPoint(
            x: imageRect.minX + norm.x * imageRect.width,
            y: imageRect.minY + norm.y * imageRect.height
        )
    }

    static func viewPointToOutputNorm(_ viewPoint: CGPoint, imageRect: CGRect) -> CGPoint? {
        guard imageRect.width > 0, imageRect.height > 0 else { return nil }
        return CGPoint(
            x: (viewPoint.x - imageRect.minX) / imageRect.width,
            y: (viewPoint.y - imageRect.minY) / imageRect.height
        )
    }

    static func sourcePointToView(
        _ sourcePoint: CGPoint,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        imageRect: CGRect
    ) -> CGPoint? {
        guard imageRect.width > 0, imageRect.height > 0,
              sourceSize.width >= 1, sourceSize.height >= 1 else { return nil }
        if (0.0...1.0).contains(sourcePoint.x), (0.0...1.0).contains(sourcePoint.y),
           let outNorm = GeometryCoordinateMapper.sourceNormToOutputNorm(sourcePoint, sourceSize: sourceSize, geometry: geometry) {
            return outputNormToViewPoint(outNorm, imageRect: imageRect)
        }
        let anchor = CGPoint(x: min(0.99, max(0.01, sourcePoint.x)), y: min(0.99, max(0.01, sourcePoint.y)))
        let eps: CGFloat = 0.01
        guard let o0 = GeometryCoordinateMapper.sourceNormToOutputNorm(anchor, sourceSize: sourceSize, geometry: geometry),
              let ox = GeometryCoordinateMapper.sourceNormToOutputNorm(CGPoint(x: anchor.x + eps, y: anchor.y), sourceSize: sourceSize, geometry: geometry),
              let oy = GeometryCoordinateMapper.sourceNormToOutputNorm(CGPoint(x: anchor.x, y: anchor.y + eps), sourceSize: sourceSize, geometry: geometry) else {
            return nil
        }
        let dx = sourcePoint.x - anchor.x, dy = sourcePoint.y - anchor.y
        let outNorm = CGPoint(
            x: o0.x + ((ox.x - o0.x) / eps) * dx + ((oy.x - o0.x) / eps) * dy,
            y: o0.y + ((ox.y - o0.y) / eps) * dx + ((oy.y - o0.y) / eps) * dy
        )
        return outputNormToViewPoint(outNorm, imageRect: imageRect)
    }

    static func viewPointToSource(
        _ viewPoint: CGPoint,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        imageRect: CGRect
    ) -> CGPoint? {
        guard let outNorm = viewPointToOutputNorm(viewPoint, imageRect: imageRect),
              sourceSize.width >= 1, sourceSize.height >= 1 else { return nil }
        if (0.0...1.0).contains(outNorm.x), (0.0...1.0).contains(outNorm.y),
           let src = GeometryCoordinateMapper.outputNormToSourceNorm(outNorm, sourceSize: sourceSize, geometry: geometry) {
            return src
        }
        let anchor = CGPoint(x: min(0.98, max(0.02, outNorm.x)), y: min(0.98, max(0.02, outNorm.y)))
        let eps: CGFloat = 0.01
        guard let s0 = GeometryCoordinateMapper.outputNormToSourceNorm(anchor, sourceSize: sourceSize, geometry: geometry),
              let sx = GeometryCoordinateMapper.outputNormToSourceNorm(CGPoint(x: anchor.x + eps, y: anchor.y), sourceSize: sourceSize, geometry: geometry),
              let sy = GeometryCoordinateMapper.outputNormToSourceNorm(CGPoint(x: anchor.x, y: anchor.y + eps), sourceSize: sourceSize, geometry: geometry) else {
            return nil
        }
        let dx = outNorm.x - anchor.x, dy = outNorm.y - anchor.y
        return CGPoint(
            x: s0.x + ((sx.x - s0.x) / eps) * dx + ((sy.x - s0.x) / eps) * dy,
            y: s0.y + ((sx.y - s0.y) / eps) * dx + ((sy.y - s0.y) / eps) * dy
        )
    }

    #if !RAWLAB_INSPECTION_NATIVE_ONLY
    static func radialRotationHandleViewPoint(
        radial: LocalMaskRadial,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        imageRect: CGRect
    ) -> CGPoint? {
        let projected = GeometryCoordinateMapper.projectRadialMaskHandles(
            radial,
            sourceSize: sourceSize,
            geometry: geometry,
            contourSteps: 16
        )
        guard let centerNorm = projected.center, let posXNorm = projected.positiveX else { return nil }
        let centerView = outputNormToViewPoint(centerNorm, imageRect: imageRect)
        let posXView = outputNormToViewPoint(posXNorm, imageRect: imageRect)
        let dx = posXView.x - centerView.x
        let dy = posXView.y - centerView.y
        let len = hypot(dx, dy)
        guard len > 1e-3 else {
            return CGPoint(x: posXView.x + 28, y: posXView.y)
        }
        return CGPoint(x: posXView.x + (dx / len) * 28, y: posXView.y + (dy / len) * 28)
    }
    #endif

    static func hitTestHandle(
        atViewPoint viewPoint: CGPoint,
        state: MaskCanvasRenderOverlayState,
        imageRect: CGRect
    ) -> MaskCanvasHandleHit? {
        guard !state.isObjectSelectOpen, imageRect.width > 0, imageRect.height > 0 else { return nil }
        #if RAWLAB_INSPECTION_NATIVE_ONLY
        return nil
        #else
        let srcSize = resolvedSourceSize(
            sourceNativeSize: state.sourceNativeSize,
            outputNativeSize: state.outputNativeSize,
            geometry: state.geometry
        )
        let threshold = max(minimumHandleHitRadiusPoints, 26.0)

        if state.isLocalMasksActive,
           !state.eyedropperActive,
           let layerID = state.selectedMaskLayerID,
           let layer = state.localMasks.layers.first(where: { $0.id == layerID }),
           let compID = state.selectedMaskComponentID,
           let comp = layer.components.first(where: { $0.id == compID }) {
            switch comp.payload {
            case .linear(let linear):
                let projected = GeometryCoordinateMapper.projectLinearMaskHandles(
                    linear,
                    sourceSize: srcSize,
                    geometry: state.geometry
                )
                if let startNorm = projected.start {
                    let pt = outputNormToViewPoint(startNorm, imageRect: imageRect)
                    if hypot(viewPoint.x - pt.x, viewPoint.y - pt.y) <= threshold {
                        return .linearStart(componentID: comp.id)
                    }
                }
                if let endNorm = projected.end {
                    let pt = outputNormToViewPoint(endNorm, imageRect: imageRect)
                    if hypot(viewPoint.x - pt.x, viewPoint.y - pt.y) <= threshold {
                        return .linearEnd(componentID: comp.id)
                    }
                }

            case .radial(let radial):
                let projected = GeometryCoordinateMapper.projectRadialMaskHandles(
                    radial,
                    sourceSize: srcSize,
                    geometry: state.geometry,
                    contourSteps: 16
                )
                if let rotPt = radialRotationHandleViewPoint(
                    radial: radial,
                    sourceSize: srcSize,
                    geometry: state.geometry,
                    imageRect: imageRect
                ), hypot(viewPoint.x - rotPt.x, viewPoint.y - rotPt.y) <= threshold {
                    return .radialRotation(componentID: comp.id)
                }
                if let centerNorm = projected.center {
                    let pt = outputNormToViewPoint(centerNorm, imageRect: imageRect)
                    if hypot(viewPoint.x - pt.x, viewPoint.y - pt.y) <= threshold {
                        return .radialCenter(componentID: comp.id)
                    }
                }
                for normOpt in [projected.positiveX, projected.negativeX] {
                    if let norm = normOpt {
                        let pt = outputNormToViewPoint(norm, imageRect: imageRect)
                        if hypot(viewPoint.x - pt.x, viewPoint.y - pt.y) <= threshold {
                            return .radialRadiusX(componentID: comp.id)
                        }
                    }
                }
                for normOpt in [projected.positiveY, projected.negativeY] {
                    if let norm = normOpt {
                        let pt = outputNormToViewPoint(norm, imageRect: imageRect)
                        if hypot(viewPoint.x - pt.x, viewPoint.y - pt.y) <= threshold {
                            return .radialRadiusY(componentID: comp.id)
                        }
                    }
                }

            case .brush, .luminanceRange, .colorRange, .lowSatProtect, .raster:
                break
            }
        }

        if state.isSpotHealActive {
            let orderedItems: [SpotHealItem] = {
                if let selectedID = state.selectedSpotHealID,
                   let selected = state.spotHeal.items.first(where: { $0.id == selectedID }) {
                    return [selected] + state.spotHeal.items.filter { $0.id != selectedID }
                }
                return state.spotHeal.items
            }()

            for item in orderedItems where item.sourceMode == .manual {
                let srcNormPt = CGPoint(x: item.source.x, y: item.source.y)
                if let outNorm = GeometryCoordinateMapper.sourceNormToOutputNorm(
                    srcNormPt,
                    sourceSize: srcSize,
                    geometry: state.geometry
                ) {
                    let pt = outputNormToViewPoint(outNorm, imageRect: imageRect)
                    if hypot(viewPoint.x - pt.x, viewPoint.y - pt.y) <= threshold {
                        return .spotSource(itemID: item.id)
                    }
                }
            }

            for item in orderedItems {
                let tgtNormPt = CGPoint(x: item.target.x, y: item.target.y)
                if let outNorm = GeometryCoordinateMapper.sourceNormToOutputNorm(
                    tgtNormPt,
                    sourceSize: srcSize,
                    geometry: state.geometry
                ) {
                    let pt = outputNormToViewPoint(outNorm, imageRect: imageRect)
                    let radiusPts = GeometryCoordinateMapper.sourceLongEdgeRadiusToOutputPoints(
                        radius: item.radius,
                        atSourceNorm: tgtNormPt,
                        sourceSize: srcSize,
                        outputDisplaySize: imageRect.size,
                        geometry: state.geometry
                    ) ?? threshold
                    if hypot(viewPoint.x - pt.x, viewPoint.y - pt.y) <= max(threshold, radiusPts) {
                        return .spotTarget(itemID: item.id)
                    }
                }
            }
        }

        return nil
        #endif
    }

    static func decimatePoints(
        _ points: [LocalMaskPoint],
        maxCount: Int,
        minStep: Double = 0.0025
    ) -> [LocalMaskPoint] {
        guard maxCount >= 1 else { return [] }
        guard !points.isEmpty else { return [] }
        if points.count == 1 { return points }

        var filtered: [LocalMaskPoint] = [points[0]]
        filtered.reserveCapacity(min(points.count, maxCount))
        for idx in 1..<(points.count - 1) {
            let p = points[idx]
            let prev = filtered[filtered.count - 1]
            if hypot(p.x - prev.x, p.y - prev.y) >= minStep {
                filtered.append(p)
            }
        }
        let last = points[points.count - 1]
        if let prev = filtered.last, hypot(last.x - prev.x, last.y - prev.y) >= 1e-6 {
            filtered.append(last)
        }

        guard filtered.count > maxCount else { return filtered }
        if maxCount == 1 { return [filtered[0]] }

        var resampled: [LocalMaskPoint] = []
        resampled.reserveCapacity(maxCount)
        let denom = Double(maxCount - 1)
        let srcMax = Double(filtered.count - 1)
        for i in 0..<maxCount {
            let idx = min(filtered.count - 1, max(0, Int((Double(i) / denom * srcMax).rounded())))
            resampled.append(filtered[idx])
        }
        return resampled
    }

    static func decimateSpotPoints(
        _ points: [SpotHealPoint],
        maxCount: Int = SpotHealLimits.maxPointsPerStroke,
        minStep: Double = 0.0025
    ) -> [SpotHealPoint] {
        let converted = points.map { LocalMaskPoint(x: $0.x, y: $0.y) }
        return decimatePoints(converted, maxCount: maxCount, minStep: minStep).map {
            SpotHealPoint(x: $0.x, y: $0.y).clamped()
        }
    }
}


enum MaskGestureAction: Equatable {
    case none
    case begin(CGPoint)
    case move(CGPoint)
    case end(CGPoint)
    case cancel
    case fail
}

struct MaskGestureArbitrator {
    enum Phase: Equatable {
        case idle
        case tentative(startPoint: CGPoint)
        case committed(lastPoint: CGPoint)
    }

    private(set) var phase: Phase = .idle
    var touchSlop: CGFloat

    init(touchSlop: CGFloat = 5.0) {
        self.touchSlop = touchSlop
    }

    mutating func touchesBegan(activeTouchCount: Int, point: CGPoint, canBegin: Bool) -> MaskGestureAction {
        guard activeTouchCount == 1 else {
            return cancelOrFailForMultiTouch()
        }
        guard case .idle = phase else {
            return cancelOrFailForMultiTouch()
        }
        guard canBegin else {
            phase = .idle
            return .fail
        }
        phase = .tentative(startPoint: point)
        return .none
    }

    mutating func commitTentativeTimeout() -> MaskGestureAction {
        guard case .tentative(let start) = phase else { return .none }
        phase = .committed(lastPoint: start)
        return .begin(start)
    }

    mutating func touchesMoved(activeTouchCount: Int, point: CGPoint) -> MaskGestureAction {
        guard activeTouchCount == 1 else {
            return cancelOrFailForMultiTouch()
        }
        switch phase {
        case .idle:
            return .none
        case .tentative(let start):
            if hypot(point.x - start.x, point.y - start.y) >= touchSlop {
                phase = .committed(lastPoint: point)
                return .begin(start)
            }
            return .none
        case .committed:
            phase = .committed(lastPoint: point)
            return .move(point)
        }
    }

    mutating func touchesEnded(activeTouchCount: Int, point: CGPoint) -> [MaskGestureAction] {
        switch phase {
        case .idle:
            return []
        case .tentative(let start):
            phase = .idle
            if activeTouchCount <= 1 {
                return [.begin(start), .end(point)]
            }
            return [.fail]
        case .committed:
            phase = .idle
            return [.end(point)]
        }
    }

    mutating func touchesCancelled() -> MaskGestureAction {
        switch phase {
        case .idle:
            return .none
        case .tentative:
            phase = .idle
            return .fail
        case .committed:
            phase = .idle
            return .cancel
        }
    }

    private mutating func cancelOrFailForMultiTouch() -> MaskGestureAction {
        switch phase {
        case .idle:
            return .fail
        case .tentative:
            phase = .idle
            return .fail
        case .committed:
            phase = .idle
            return .cancel
        }
    }
}
