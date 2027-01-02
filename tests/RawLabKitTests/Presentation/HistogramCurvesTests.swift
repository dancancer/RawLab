import XCTest
@testable import RawLabKit

final class HistogramCurvesTests: XCTestCase {
    private static func makeReferenceBins() -> (doubleBins: [[Double]], interleaved: [UInt32]) {
        var r = Array(repeating: 0, count: 256)
        var g = Array(repeating: 0, count: 256)
        var b = Array(repeating: 0, count: 256)
        for i in 0..<256 {
            r[i] = max(0, 900 - 12 * abs(i - 70)) + (i % 3 == 0 ? 60 : 0)
            g[i] = max(0, 800 - 9 * abs(i - 110)) + (i % 4 == 1 ? 45 : 0)
            b[i] = max(0, 700 - 7 * abs(i - 160)) + (i % 5 == 2 ? 80 : 0)
        }
        r[0] = 40_000; g[0] = 25_000; b[0] = 12_000
        r[1] = 300
        b[254] = 2_500
        r[255] = 5_000; g[255] = 9_000; b[255] = 20_000

        let doubleBins = [r.map(Double.init), g.map(Double.init), b.map(Double.init)]
        let interleaved = (r + g + b).map(UInt32.init)
        return (doubleBins, interleaved)
    }

    func testSharedReferenceNumbersAndInterleavedParity() {
        let (doubleBins, interleaved) = Self.makeReferenceBins()
        XCTAssertEqual(doubleBins[0].reduce(0, +), 117_588)
        XCTAssertEqual(doubleBins[1].reduce(0, +), 107_992)
        XCTAssertEqual(doubleBins[2].reduce(0, +), 108_433)

        let fromDouble = HistogramCurves(bins: doubleBins)
        let fromInterleaved = HistogramCurves(interleavedCounts: interleaved)
        XCTAssertEqual(fromDouble, fromInterleaved, "Double 与 UInt32 平面输入必须产生完全一致的曲线")
        XCTAssertFalse(fromDouble.isEmpty)
        XCTAssertEqual(fromDouble.peak, 909.333333, accuracy: 1e-5)

        let expected: [(Int, Double, Double, Double)] = [
            (0,   1.000000, 1.000000, 1.000000),
            (1,   0.317223, 0.047583, 0.000000),
            (2,   0.108561, 0.000000, 0.056395),
            (3,   0.124069, 0.005287, 0.028198),
            (40,  0.592150, 0.190334, 0.009399),
            (70,  0.961538, 0.475835, 0.083418),
            (90,  0.719039, 0.666169, 0.231455),
            (110, 0.465261, 0.848043, 0.379493),
            (128, 0.236860, 0.685202, 0.522126),
            (160, 0.021148, 0.380668, 0.743007),
            (200, 0.021148, 0.011514, 0.453512),
            (252, 0.021148, 0.015861, 0.088235),
            (253, 0.014099, 0.031722, 0.073901),
            (254, 0.000000, 0.000000, 1.000000),
            (255, 1.000000, 1.000000, 1.000000),
        ]

        for (bin, expR, expG, expB) in expected {
            XCTAssertEqual(fromDouble.red[bin], expR, accuracy: 1e-5, "red[\(bin)]")
            XCTAssertEqual(fromDouble.green[bin], expG, accuracy: 1e-5, "green[\(bin)]")
            XCTAssertEqual(fromDouble.blue[bin], expB, accuracy: 1e-5, "blue[\(bin)]")
        }

        // 红绿在第 92、93 级之间交叉：位置 92.307692，高度 0.689757。
        let crossing = HistogramCurves.crossing(between: fromDouble.red, and: fromDouble.green, in: 92)
        XCTAssertNotNil(crossing)
        XCTAssertEqual(crossing?.bin ?? -1, 92.307692, accuracy: 1e-5)
        XCTAssertEqual(crossing?.height ?? -1, 0.689757, accuracy: 1e-5)

        let rgEnvelope = HistogramCurves.lowerEnvelope(fromDouble.red, fromDouble.green)
        let matchingPoint = rgEnvelope.first { abs($0.bin - 92.307692) < 1e-5 }
        XCTAssertNotNil(matchingPoint, "两通道下包络必须插入红绿交点")
        XCTAssertEqual(matchingPoint?.height ?? -1, 0.689757, accuracy: 1e-5)
    }

    func testAllBlackFallbackToOuterBins() {
        var bins = Array(repeating: Array(repeating: 0.0, count: 256), count: 3)
        bins[0][0] = 1000
        bins[1][0] = 1000
        bins[2][0] = 1000
        let curves = HistogramCurves(bins: bins)
        XCTAssertFalse(curves.isEmpty)
        XCTAssertEqual(curves.peak, 1000, accuracy: 1e-6)
        for channel in curves.channels {
            XCTAssertEqual(channel[0], 0.961538, accuracy: 1e-5)
            for index in 1..<256 {
                XCTAssertEqual(channel[index], 0, accuracy: 1e-9)
            }
        }
    }

    func testEdgePaddingAtInnerBoundaries() {
        var bins = Array(repeating: Array(repeating: 0.0, count: 256), count: 3)
        bins[0][2] = 90
        bins[0][253] = 90
        let curves = HistogramCurves(bins: bins)
        XCTAssertEqual(curves.peak, 60, accuracy: 1e-6)
        XCTAssertEqual(curves.red[2], 0.961538, accuracy: 1e-5)
        XCTAssertEqual(curves.red[3], 0.480769, accuracy: 1e-5)
        XCTAssertEqual(curves.red[4], 0.160256, accuracy: 1e-5)
        XCTAssertEqual(curves.red[5], 0.0, accuracy: 1e-9)

        XCTAssertEqual(curves.red[250], 0.0, accuracy: 1e-9)
        XCTAssertEqual(curves.red[251], 0.160256, accuracy: 1e-5)
        XCTAssertEqual(curves.red[252], 0.480769, accuracy: 1e-5)
        XCTAssertEqual(curves.red[253], 0.961538, accuracy: 1e-5)
        XCTAssertEqual(curves.red[0], 0.0, accuracy: 1e-9)
        XCTAssertEqual(curves.red[1], 0.0, accuracy: 1e-9)
        XCTAssertEqual(curves.red[254], 0.0, accuracy: 1e-9)
        XCTAssertEqual(curves.red[255], 0.0, accuracy: 1e-9)
    }

    func testAllZeroAndMalformedInputsStayEmptyOrSanitized() {
        let empty = HistogramCurves(bins: [])
        XCTAssertTrue(empty.isEmpty)
        XCTAssertEqual(empty.peak, 0)
        XCTAssertTrue(empty.channels.allSatisfy { $0.count == 256 && $0.allSatisfy { $0 == 0 } })

        let allZeros = HistogramCurves(bins: Array(repeating: Array(repeating: 0.0, count: 256), count: 3))
        XCTAssertTrue(allZeros.isEmpty)
        XCTAssertEqual(allZeros.peak, 0)

        let malformed = HistogramCurves(bins: [[.nan, -5, .infinity, -.infinity], [Double.nan], [-1], [999]])
        XCTAssertTrue(malformed.isEmpty)
        XCTAssertEqual(malformed.peak, 0)
    }

    func testTripleLowerEnvelopeSortsMultipleCrossingsWithinOneInterval() {
        var r = Array(repeating: 0.0, count: 256)
        var g = Array(repeating: 0.0, count: 256)
        var b = Array(repeating: 0.0, count: 256)
        // 在 [10, 11] 区间内构造两条有效下包络折点：
        // b: 0.1 -> 0.9, r: 0.3 -> 0.3, g: 0.9 -> 0.1
        // b 与 r 在 t = 0.25 交于 0.3；r 与 g 在 t = 0.75 交于 0.3；b 与 g 在 t = 0.5 交于 0.5（高于 r）。
        b[10] = 0.1; b[11] = 0.9
        r[10] = 0.3; r[11] = 0.3
        g[10] = 0.9; g[11] = 0.1

        let envelope = HistogramCurves.lowerEnvelope(r, g, b)
        let inInterval = envelope.filter { $0.bin > 10.0 && $0.bin < 11.0 }
        XCTAssertGreaterThanOrEqual(inInterval.count, 2)
        for idx in 1..<inInterval.count {
            XCTAssertGreaterThan(inInterval[idx].bin, inInterval[idx - 1].bin, "交点必须按横坐标递增排列")
        }
        let first = inInterval.first { abs($0.bin - 10.25) < 1e-6 }
        let second = inInterval.first { abs($0.bin - 10.75) < 1e-6 }
        XCTAssertEqual(first?.height ?? -1, 0.3, accuracy: 1e-6)
        XCTAssertEqual(second?.height ?? -1, 0.3, accuracy: 1e-6)
    }
}
