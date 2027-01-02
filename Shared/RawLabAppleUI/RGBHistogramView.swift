import CoreGraphics
import RawLabKit
import SwiftUI

/// Mac 与 iOS 共用的实心 RGB 直方图视图。
/// 将底格线、实心曲线层与亮度指示线拆成独立子视图，避免拖动指示线时重画曲线。
struct RGBHistogramView: View {
    let curves: HistogramCurves
    var showsGrid: Bool = false
    var luminanceCursor: Double? = nil

    var body: some View {
        ZStack {
            if showsGrid {
                RGBHistogramGridLayer()
            }
            if !curves.isEmpty {
                RGBHistogramSolidLayer(curves: curves)
            }
            if let cursor = luminanceCursor, cursor.isFinite {
                RGBHistogramCursorLayer(cursor: cursor)
            }
        }
    }
}

private struct RGBHistogramGridLayer: View {
    var body: some View {
        Canvas { context, size in
            var grid = Path()
            for index in 1...3 {
                let x = size.width * Double(index) / 4.0
                grid.move(to: CGPoint(x: x, y: 0))
                grid.addLine(to: CGPoint(x: x, y: size.height))
            }
            context.stroke(grid, with: .color(.white.opacity(0.1)), lineWidth: 1)
        }
    }
}

private struct RGBHistogramSolidLayer: View, Equatable {
    let curves: HistogramCurves

    var body: some View {
        Canvas(opaque: false, colorMode: .nonLinear, rendersAsynchronously: false) { context, size in
            guard !curves.isEmpty, size.width > 0, size.height > 0 else { return }
            context.withCGContext { cg in
                RGBHistogramRenderer.drawSolid(curves: curves, in: cg, size: size)
            }
        }
    }
}

private struct RGBHistogramCursorLayer: View {
    let cursor: Double

    var body: some View {
        Canvas { context, size in
            let x = min(1.0, max(0.0, cursor)) * size.width
            var line = Path()
            line.move(to: CGPoint(x: x, y: 0))
            line.addLine(to: CGPoint(x: x, y: size.height))
            context.stroke(line, with: .color(.black.opacity(0.9)), lineWidth: 3)
            context.stroke(line, with: .color(.white), lineWidth: 1.2)
            var marker = Path()
            marker.move(to: CGPoint(x: x, y: 5))
            marker.addLine(to: CGPoint(x: x - 4, y: 0))
            marker.addLine(to: CGPoint(x: x + 4, y: 0))
            marker.closeSubpath()
            context.fill(marker, with: .color(.yellow))
        }
    }
}

/// 实心直方图绘制核心：按单通道、两通道交集、三通道交集依次不透明填充，最后整体 94% 混合。
enum RGBHistogramRenderer {
    static let colorRed = CGColor(srgbRed: 204.0 / 255.0, green: 78.0 / 255.0, blue: 70.0 / 255.0, alpha: 1.0)
    static let colorGreen = CGColor(srgbRed: 84.0 / 255.0, green: 166.0 / 255.0, blue: 92.0 / 255.0, alpha: 1.0)
    static let colorBlue = CGColor(srgbRed: 70.0 / 255.0, green: 122.0 / 255.0, blue: 204.0 / 255.0, alpha: 1.0)
    static let colorYellow = CGColor(srgbRed: 206.0 / 255.0, green: 182.0 / 255.0, blue: 84.0 / 255.0, alpha: 1.0)
    static let colorMagenta = CGColor(srgbRed: 182.0 / 255.0, green: 92.0 / 255.0, blue: 170.0 / 255.0, alpha: 1.0)
    static let colorCyan = CGColor(srgbRed: 84.0 / 255.0, green: 174.0 / 255.0, blue: 186.0 / 255.0, alpha: 1.0)
    static let colorGray = CGColor(srgbRed: 158.0 / 255.0, green: 158.0 / 255.0, blue: 162.0 / 255.0, alpha: 1.0)

    static func drawSolid(curves: HistogramCurves, in cg: CGContext, size: CGSize) {
        guard !curves.isEmpty, size.width > 0, size.height > 0 else { return }
        cg.saveGState()
        cg.setAllowsAntialiasing(true)
        cg.setShouldAntialias(true)
        cg.setAlpha(CGFloat(HistogramCurves.fillOpacity))
        cg.beginTransparencyLayer(auxiliaryInfo: nil)

        fillChannel(curves.red, color: colorRed, in: cg, size: size)
        fillChannel(curves.green, color: colorGreen, in: cg, size: size)
        fillChannel(curves.blue, color: colorBlue, in: cg, size: size)

        fillEnvelope(HistogramCurves.lowerEnvelope(curves.red, curves.green), color: colorYellow, in: cg, size: size)
        fillEnvelope(HistogramCurves.lowerEnvelope(curves.red, curves.blue), color: colorMagenta, in: cg, size: size)
        fillEnvelope(HistogramCurves.lowerEnvelope(curves.green, curves.blue), color: colorCyan, in: cg, size: size)
        fillEnvelope(
            HistogramCurves.lowerEnvelope(curves.red, curves.green, curves.blue),
            color: colorGray,
            in: cg,
            size: size
        )

        cg.endTransparencyLayer()
        cg.restoreGState()
    }

    /// 曲线画布背景的淡淡直方图：白色/参数曲线用灰色层叠，红绿蓝通道各用本色，直接复用 `HistogramCurves` 数据。
    static func drawCurveBackdrop(
        curves: HistogramCurves,
        channel: ToneCurveChannel,
        in cg: CGContext,
        rect: CGRect
    ) {
        guard !curves.isEmpty, rect.width > 0, rect.height > 0 else { return }
        cg.saveGState()
        cg.translateBy(x: rect.minX, y: rect.minY)
        cg.setAllowsAntialiasing(true)
        cg.setShouldAntialias(true)
        let localSize = rect.size
        switch channel {
        case .red:
            cg.setAlpha(0.20)
            fillChannel(curves.red, color: colorRed, in: cg, size: localSize)
        case .green:
            cg.setAlpha(0.20)
            fillChannel(curves.green, color: colorGreen, in: cg, size: localSize)
        case .blue:
            cg.setAlpha(0.22)
            fillChannel(curves.blue, color: colorBlue, in: cg, size: localSize)
        case .rgb:
            cg.setAlpha(0.20)
            cg.beginTransparencyLayer(auxiliaryInfo: nil)
            let softGray = CGColor(srgbRed: 170.0 / 255.0, green: 170.0 / 255.0, blue: 176.0 / 255.0, alpha: 0.45)
            let coreGray = CGColor(srgbRed: 196.0 / 255.0, green: 196.0 / 255.0, blue: 202.0 / 255.0, alpha: 0.45)
            fillChannel(curves.red, color: softGray, in: cg, size: localSize)
            fillChannel(curves.green, color: softGray, in: cg, size: localSize)
            fillChannel(curves.blue, color: softGray, in: cg, size: localSize)
            fillEnvelope(
                HistogramCurves.lowerEnvelope(curves.red, curves.green, curves.blue),
                color: coreGray,
                in: cg,
                size: localSize
            )
            cg.endTransparencyLayer()
        }
        cg.restoreGState()
    }

    private static func fillChannel(_ heights: [Double], color: CGColor, in cg: CGContext, size: CGSize) {
        guard heights.count == HistogramCurves.binCount, heights.contains(where: { $0 > 0 }) else { return }
        let width = size.width
        let height = size.height
        let scaleX = width / CGFloat(HistogramCurves.binCount - 1)
        let path = CGMutablePath()
        path.move(to: CGPoint(x: 0, y: height))
        for index in 0..<HistogramCurves.binCount {
            let x = CGFloat(index) * scaleX
            let y = (1.0 - CGFloat(heights[index])) * height
            path.addLine(to: CGPoint(x: x, y: y))
        }
        path.addLine(to: CGPoint(x: width, y: height))
        path.closeSubpath()
        cg.setFillColor(color)
        cg.addPath(path)
        cg.fillPath()
    }

    private static func fillEnvelope(_ points: [HistogramPoint], color: CGColor, in cg: CGContext, size: CGSize) {
        guard !points.isEmpty, points.contains(where: { $0.height > 0 }) else { return }
        let width = size.width
        let height = size.height
        let scaleX = width / CGFloat(HistogramCurves.binCount - 1)
        let path = CGMutablePath()
        path.move(to: CGPoint(x: 0, y: height))
        for point in points {
            let x = CGFloat(point.bin) * scaleX
            let y = (1.0 - CGFloat(point.height)) * height
            path.addLine(to: CGPoint(x: x, y: y))
        }
        path.addLine(to: CGPoint(x: width, y: height))
        path.closeSubpath()
        cg.setFillColor(color)
        cg.addPath(path)
        cg.fillPath()
    }
}

/// 曲线图的直方图背景独立层：仅在 `curves`、`channel` 或 `inset` 变化时重绘，拖动控制点期间零开销。
struct ToneCurveHistogramBackdrop: View, Equatable {
    let curves: HistogramCurves
    let channel: ToneCurveChannel
    var inset: CGFloat = 14

    var body: some View {
        Canvas(opaque: false, colorMode: .nonLinear, rendersAsynchronously: false) { context, size in
            let rect = CGRect(origin: .zero, size: size).insetBy(dx: inset, dy: inset)
            guard !curves.isEmpty, rect.width > 0, rect.height > 0 else { return }
            context.withCGContext { cg in
                RGBHistogramRenderer.drawCurveBackdrop(curves: curves, channel: channel, in: cg, rect: rect)
            }
        }
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}
