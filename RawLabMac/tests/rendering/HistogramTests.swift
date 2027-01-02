import AppKit
import CoreGraphics
import Foundation
import RawLabKit
import SwiftUI

@main
struct HistogramTests {
    static func check(_ condition: Bool, _ message: String) {
        guard condition else { fatalError(message) }
        print("PASS: \(message)")
    }

    static func close(_ actual: Double, _ expected: Double, tolerance: Double = 1e-5, _ message: String) {
        check(abs(actual - expected) <= tolerance, "\(message) (actual=\(actual), expected=\(expected))")
    }

    @MainActor
    static func renderPlot(curves: HistogramCurves, showsGrid: Bool = false) -> (bytes: [UInt8], width: Int, height: Int) {
        // 以与参考图一致的暗底（rgb 22.5 ≈ 30 * 0.75）在 310x68@2x 下离屏渲染真实控件。
        let bg = Color(.sRGB, red: 22.5 / 255.0, green: 22.5 / 255.0, blue: 22.5 / 255.0, opacity: 1.0)
        let view = ZStack {
            bg
            RGBHistogramView(curves: curves, showsGrid: showsGrid)
        }.frame(width: 310, height: 68)

        let renderer = ImageRenderer(content: view)
        renderer.scale = 2.0
        guard let cgImage = renderer.cgImage else {
            fatalError("Failed to render RGBHistogramView offscreen")
        }
        let width = cgImage.width
        let height = cgImage.height
        var rgba = [UInt8](repeating: 0, count: width * height * 4)
        let space = CGColorSpace(name: CGColorSpace.sRGB)!
        guard let ctx = CGContext(
            data: &rgba,
            width: width,
            height: height,
            bitsPerComponent: 8,
            bytesPerRow: width * 4,
            space: space,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
        ) else {
            fatalError("Failed to allocate sRGB bitmap context")
        }
        ctx.draw(cgImage, in: CGRect(x: 0, y: 0, width: width, height: height))
        return (rgba, width, height)
    }

    static func pixel(_ img: (bytes: [UInt8], width: Int, height: Int), x: Int, y: Int) -> (Int, Int, Int) {
        let offset = (y * img.width + x) * 4
        return (Int(img.bytes[offset]), Int(img.bytes[offset + 1]), Int(img.bytes[offset + 2]))
    }

    static func expectBlended(
        _ actual: (Int, Int, Int),
        rgb: (Double, Double, Double),
        background: Double = 22.5,
        alpha: Double = 0.94,
        tolerance: Int = 3,
        _ label: String
    ) {
        let expR = Int((background * (1 - alpha) + rgb.0 * alpha).rounded())
        let expG = Int((background * (1 - alpha) + rgb.1 * alpha).rounded())
        let expB = Int((background * (1 - alpha) + rgb.2 * alpha).rounded())
        let diff = max(abs(actual.0 - expR), max(abs(actual.1 - expG), abs(actual.2 - expB)))
        check(diff <= tolerance, "\(label): got \(actual), expected ≈ (\(expR), \(expG), \(expB))")
    }

    @MainActor
    static func main() {
        // 1. 边界外（0/1/254/255）全黑降级回全部 256 级定高度。
        let outerFallback = HistogramCurves(bins: [[1], [100], []])
        close(outerFallback.peak, 100, "Outer-only fallback uses max across all 256 bins")
        close(outerFallback.red[0], 1.0 / (100.0 * 1.04), "Red bin 0 keeps linear ratio against shared peak")
        close(outerFallback.green[0], 1.0 / 1.04, "Peak bin reaches 1 / 1.04 height")

        // 2. 内部区（2...253）平滑并定高度，两端堆高截顶不压扁中间。
        var clippedEdgeBins = Array(repeating: Array(repeating: 0.0, count: 256), count: 3)
        clippedEdgeBins[0][0] = 50_000
        for bin in 40...80 { clippedEdgeBins[0][bin] = 100 }
        for bin in 80...120 { clippedEdgeBins[1][bin] = 100 }
        for bin in 120...160 { clippedEdgeBins[2][bin] = 100 }
        let clipped = HistogramCurves(bins: clippedEdgeBins)
        close(clipped.peak, 100, "Clipped endpoint does not shrink interior curves")
        close(clipped.red[0], 1.0, "Clipped endpoint saturates cleanly at 1.0")
        close(clipped.red[60], 1.0 / 1.04, "Interior plateau reaches 1 / 1.04")

        // 3. 非法输入与空输入保护：第 2 级的 .infinity 清为 0，仅第 3 级的 1 经 [1,2,3,2,1]/9 平滑产生 peak = 3/9。
        let malformed = HistogramCurves(bins: [[.nan, -1, .infinity, 1], [2], [3], [4]])
        check(malformed.channels.count == 3 && malformed.channels.allSatisfy { $0.count == 256 },
              "Malformed input is bounded to three 256-bin channels")
        close(malformed.peak, 3.0 / 9.0, "Extra channel and non-finite counts do not affect interior peak")
        check(malformed.red[0] == 0 && malformed.red[1] == 0,
              "Non-finite and negative outer counts are ignored")
        close(malformed.red[2], (2.0 / 9.0) / ((3.0 / 9.0) * 1.04),
              "Infinite interior count is zeroed so bin 2 only receives smoothed neighbor weight")

        let empty = HistogramCurves(bins: [])
        check(empty.peak == 0 && empty.isEmpty, "Empty histogram input stays safe and empty")

        // 4. 真实控件像素检查：覆盖单色、两色重叠、三色重叠与空白区。
        var zones = Array(repeating: Array(repeating: 0.0, count: 256), count: 3)
        // 各平顶块宽度 >= 20 级，避开平滑过渡带与格线，方便采样准确内部像素。
        // [12..34]: 仅红；[44..66]: 仅绿；[76..98]: 仅蓝
        // [108..130]: 红+绿（黄）；[140..162]: 红+蓝（品红）；[172..194]: 绿+蓝（青）；[204..226]: 三色（灰）
        // [236..253]: 空白
        for i in 12...34 { zones[0][i] = 100 }
        for i in 44...66 { zones[1][i] = 100 }
        for i in 76...98 { zones[2][i] = 100 }
        for i in 108...130 { zones[0][i] = 100; zones[1][i] = 100 }
        for i in 140...162 { zones[0][i] = 100; zones[2][i] = 100 }
        for i in 172...194 { zones[1][i] = 100; zones[2][i] = 100 }
        for i in 204...226 { zones[0][i] = 100; zones[1][i] = 100; zones[2][i] = 100 }

        let zoneCurves = HistogramCurves(bins: zones)
        let img = renderPlot(curves: zoneCurves, showsGrid: false)
        check(img.width == 620 && img.height == 136, "Rendered bitmap is 620x136 (@2x of 310x68)")

        let sampleY = img.height - 40
        func xForBin(_ bin: Int) -> Int { Int((Double(bin) / 255.0 * Double(img.width)).rounded()) }

        expectBlended(pixel(img, x: xForBin(23), y: sampleY), rgb: (204, 78, 70), "Single-channel red pixel")
        expectBlended(pixel(img, x: xForBin(55), y: sampleY), rgb: (84, 166, 92), "Single-channel green pixel")
        expectBlended(pixel(img, x: xForBin(87), y: sampleY), rgb: (70, 122, 204), "Single-channel blue pixel")
        expectBlended(pixel(img, x: xForBin(119), y: sampleY), rgb: (206, 182, 84), "Red+Green yellow overlap pixel")
        expectBlended(pixel(img, x: xForBin(151), y: sampleY), rgb: (182, 92, 170), "Red+Blue magenta overlap pixel")
        expectBlended(pixel(img, x: xForBin(183), y: sampleY), rgb: (84, 174, 186), "Green+Blue cyan overlap pixel")
        expectBlended(pixel(img, x: xForBin(215), y: sampleY), rgb: (158, 158, 162), "Triple RGB neutral gray pixel")

        // 空白区与空曲线均保持底色 (23, 23, 23)
        let blankPx = pixel(img, x: xForBin(244), y: sampleY)
        check(max(abs(blankPx.0 - 23), max(abs(blankPx.1 - 23), abs(blankPx.2 - 23))) <= 1,
              "Blank area stays background color: \(blankPx)")

        let emptyImg = renderPlot(curves: .empty, showsGrid: false)
        let emptyPx = pixel(emptyImg, x: 310, y: 68)
        check(max(abs(emptyPx.0 - 23), max(abs(emptyPx.1 - 23), abs(emptyPx.2 - 23))) <= 1,
              "Empty histogram draws nothing over background: \(emptyPx)")
    }
}
