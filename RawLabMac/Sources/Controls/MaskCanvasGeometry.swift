import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative

enum MaskCanvasGeometry {
    static func viewPoint(fromOutputNorm outputNorm: CGPoint, imageRect: CGRect) -> CGPoint {
        CGPoint(
            x: imageRect.minX + outputNorm.x * imageRect.width,
            y: imageRect.minY + outputNorm.y * imageRect.height
        )
    }

    static func outputNorm(fromViewPoint viewPoint: CGPoint, imageRect: CGRect) -> CGPoint? {
        guard imageRect.width > 0, imageRect.height > 0 else { return nil }
        return CGPoint(
            x: (viewPoint.x - imageRect.minX) / imageRect.width,
            y: (viewPoint.y - imageRect.minY) / imageRect.height
        )
    }

    static func clampedOutputNorm(_ outputNorm: CGPoint) -> CGPoint {
        CGPoint(
            x: min(1.0, max(0.0, outputNorm.x)),
            y: min(1.0, max(0.0, outputNorm.y))
        )
    }

    static func sourcePointToView(
        _ sourcePoint: CGPoint,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        imageRect: CGRect
    ) -> CGPoint? {
        guard sourcePoint.x.isFinite, sourcePoint.y.isFinite,
              sourceSize.width >= 1, sourceSize.height >= 1,
              imageRect.width > 0, imageRect.height > 0 else { return nil }

        if let outNorm = GeometryCoordinateMapper.sourceNormToOutputNorm(
            sourcePoint,
            sourceSize: sourceSize,
            geometry: geometry
        ) {
            return viewPoint(fromOutputNorm: outNorm, imageRect: imageRect)
        }

        // Handle extended [-2, 3] mask coordinates by probing local Jacobian via GeometryCoordinateMapper.
        let anchor = CGPoint(
            x: min(0.99, max(0.01, sourcePoint.x)),
            y: min(0.99, max(0.01, sourcePoint.y))
        )
        let eps: CGFloat = 0.01
        guard let o0 = GeometryCoordinateMapper.sourceNormToOutputNorm(anchor, sourceSize: sourceSize, geometry: geometry),
              let ox = GeometryCoordinateMapper.sourceNormToOutputNorm(CGPoint(x: anchor.x + eps, y: anchor.y), sourceSize: sourceSize, geometry: geometry),
              let oy = GeometryCoordinateMapper.sourceNormToOutputNorm(CGPoint(x: anchor.x, y: anchor.y + eps), sourceSize: sourceSize, geometry: geometry) else {
            return nil
        }
        let dx = sourcePoint.x - anchor.x
        let dy = sourcePoint.y - anchor.y
        let outNorm = CGPoint(
            x: o0.x + ((ox.x - o0.x) / eps) * dx + ((oy.x - o0.x) / eps) * dy,
            y: o0.y + ((ox.y - o0.y) / eps) * dx + ((oy.y - o0.y) / eps) * dy
        )
        return viewPoint(fromOutputNorm: outNorm, imageRect: imageRect)
    }

    static func viewPointToSource(
        _ viewPoint: CGPoint,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        imageRect: CGRect
    ) -> CGPoint? {
        guard let outNorm = outputNorm(fromViewPoint: viewPoint, imageRect: imageRect),
              sourceSize.width >= 1, sourceSize.height >= 1 else { return nil }

        if (0.0...1.0).contains(outNorm.x), (0.0...1.0).contains(outNorm.y),
           let src = GeometryCoordinateMapper.outputNormToSourceNorm(outNorm, sourceSize: sourceSize, geometry: geometry) {
            return src
        }

        // Extrapolate outside [0, 1]^2 via local Jacobian from GeometryCoordinateMapper probes.
        let anchor = CGPoint(
            x: min(0.98, max(0.02, outNorm.x)),
            y: min(0.98, max(0.02, outNorm.y))
        )
        let eps: CGFloat = 0.01
        guard let s0 = GeometryCoordinateMapper.outputNormToSourceNorm(anchor, sourceSize: sourceSize, geometry: geometry),
              let sx = GeometryCoordinateMapper.outputNormToSourceNorm(CGPoint(x: anchor.x + eps, y: anchor.y), sourceSize: sourceSize, geometry: geometry),
              let sy = GeometryCoordinateMapper.outputNormToSourceNorm(CGPoint(x: anchor.x, y: anchor.y + eps), sourceSize: sourceSize, geometry: geometry) else {
            return nil
        }
        let dx = outNorm.x - anchor.x
        let dy = outNorm.y - anchor.y
        return CGPoint(
            x: s0.x + ((sx.x - s0.x) / eps) * dx + ((sy.x - s0.x) / eps) * dy,
            y: s0.y + ((sx.y - s0.y) / eps) * dx + ((sy.y - s0.y) / eps) * dy
        )
    }

    static func displayRadiusPoints(
        sourceLongEdgeRadius: Double,
        atSourcePoint sourcePoint: CGPoint,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        imageRect: CGRect
    ) -> CGFloat? {
        GeometryCoordinateMapper.sourceLongEdgeRadiusToOutputPoints(
            radius: sourceLongEdgeRadius,
            atSourceNorm: CGPoint(
                x: min(1.0, max(0.0, sourcePoint.x)),
                y: min(1.0, max(0.0, sourcePoint.y))
            ),
            sourceSize: sourceSize,
            outputDisplaySize: imageRect.size,
            geometry: geometry
        )
    }

    static func projectRadialToView(
        _ radial: LocalMaskRadial,
        sourceSize: CGSize,
        geometry: GeometrySettings,
        imageRect: CGRect,
        contourSteps: Int = 64
    ) -> (
        center: CGPoint?,
        positiveX: CGPoint?,
        negativeX: CGPoint?,
        positiveY: CGPoint?,
        negativeY: CGPoint?,
        rotationKnob: CGPoint?,
        outerContour: [CGPoint],
        innerContour: [CGPoint],
        midpointContour: [CGPoint]
    ) {
        let projected = GeometryCoordinateMapper.projectRadialMaskHandles(
            radial,
            sourceSize: sourceSize,
            geometry: geometry,
            contourSteps: contourSteps
        )
        let rad = radial.rotationDeg * (.pi / 180.0)
        let cosA = cos(rad)
        let sinA = sin(rad)
        let cx = radial.center.x
        let cy = radial.center.y
        let rx = max(1.0e-4, radial.radiusX)
        let ry = max(1.0e-4, radial.radiusY)

        func fallback(_ outNorm: CGPoint?, srcX: Double, srcY: Double) -> CGPoint? {
            if let outNorm {
                return viewPoint(fromOutputNorm: outNorm, imageRect: imageRect)
            }
            return sourcePointToView(CGPoint(x: srcX, y: srcY), sourceSize: sourceSize, geometry: geometry, imageRect: imageRect)
        }

        let centerPt = fallback(projected.center, srcX: cx, srcY: cy)
        let posXPt = fallback(projected.positiveX, srcX: cx + rx * cosA, srcY: cy + rx * sinA)
        let negXPt = fallback(projected.negativeX, srcX: cx - rx * cosA, srcY: cy - rx * sinA)
        let posYPt = fallback(projected.positiveY, srcX: cx - ry * sinA, srcY: cy + ry * cosA)
        let negYPt = fallback(projected.negativeY, srcX: cx + ry * sinA, srcY: cy - ry * cosA)

        var rotationKnob: CGPoint? = nil
        if let centerPt, let posXPt {
            let vx = posXPt.x - centerPt.x
            let vy = posXPt.y - centerPt.y
            let len = hypot(vx, vy)
            if len > 1.0e-3 {
                rotationKnob = CGPoint(x: posXPt.x + (vx / len) * 24.0, y: posXPt.y + (vy / len) * 24.0)
            }
        }

        let innerScale = max(0.0, min(1.0, 1.0 - radial.feather * 0.01))
        let midScale = innerScale + (1.0 - innerScale) * (radial.midpoint * 0.01)

        var outerPts: [CGPoint] = []
        var innerPts: [CGPoint] = []
        var midPts: [CGPoint] = []

        if projected.outerContour.count == max(8, contourSteps) {
            outerPts = projected.outerContour.map { viewPoint(fromOutputNorm: $0, imageRect: imageRect) }
        } else {
            let steps = max(8, contourSteps)
            outerPts.reserveCapacity(steps)
            for i in 0..<steps {
                let theta = (Double(i) / Double(steps)) * (2.0 * .pi)
                let ox = rx * cos(theta), oy = ry * sin(theta)
                if let pt = sourcePointToView(
                    CGPoint(x: cx + ox * cosA - oy * sinA, y: cy + ox * sinA + oy * cosA),
                    sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
                ) {
                    outerPts.append(pt)
                }
            }
        }

        if innerScale > 0.0 {
            if projected.innerContour.count == max(8, contourSteps) {
                innerPts = projected.innerContour.map { viewPoint(fromOutputNorm: $0, imageRect: imageRect) }
            } else {
                let steps = max(8, contourSteps)
                innerPts.reserveCapacity(steps)
                for i in 0..<steps {
                    let theta = (Double(i) / Double(steps)) * (2.0 * .pi)
                    let ix = rx * innerScale * cos(theta), iy = ry * innerScale * sin(theta)
                    if let pt = sourcePointToView(
                        CGPoint(x: cx + ix * cosA - iy * sinA, y: cy + ix * sinA + iy * cosA),
                        sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
                    ) {
                        innerPts.append(pt)
                    }
                }
            }
        }

        if radial.feather > 0.5 {
            let steps = max(8, contourSteps)
            midPts.reserveCapacity(steps)
            for i in 0..<steps {
                let theta = (Double(i) / Double(steps)) * (2.0 * .pi)
                let mx = rx * midScale * cos(theta), my = ry * midScale * sin(theta)
                if let pt = sourcePointToView(
                    CGPoint(x: cx + mx * cosA - my * sinA, y: cy + mx * sinA + my * cosA),
                    sourceSize: sourceSize, geometry: geometry, imageRect: imageRect
                ) {
                    midPts.append(pt)
                }
            }
        }

        return (centerPt, posXPt, negXPt, posYPt, negYPt, rotationKnob, outerPts, innerPts, midPts)
    }
}
