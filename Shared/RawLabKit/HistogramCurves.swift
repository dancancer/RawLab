import Foundation

/// 直方图折线上的一个归一化顶点：横坐标为色阶位置（0...255），纵坐标为归一化高度（0...1）。
public struct HistogramPoint: Equatable, Sendable {
    public let bin: Double
    public let height: Double

    public init(bin: Double, height: Double) {
        self.bin = bin
        self.height = height
    }
}

/// 三通道实心直方图绘制所需的平滑归一化曲线与包络计算（Mac 与 iOS 共用）。
public struct HistogramCurves: Equatable, Sendable {
    public static let channelCount = 3
    public static let binCount = 256
    public static let innerLowerBound = 2
    public static let innerUpperBound = 253
    public static let headroomFactor = 1.04
    public static let fillOpacity = 0.94

    public static let empty = HistogramCurves()

    public let red: [Double]
    public let green: [Double]
    public let blue: [Double]
    /// 定高度的峰值；全部为 0 时为 0，表示不绘制。
    public let peak: Double

    public var isEmpty: Bool { peak <= 0 }
    public var channels: [[Double]] { [red, green, blue] }

    private init() {
        let zeros = Array(repeating: 0.0, count: Self.binCount)
        red = zeros
        green = zeros
        blue = zeros
        peak = 0
    }

    public init(bins: [[Double]]) {
        var cleaned = Array(
            repeating: Array(repeating: 0.0, count: Self.binCount),
            count: Self.channelCount
        )
        for channel in 0..<min(bins.count, Self.channelCount) {
            let source = bins[channel]
            let count = min(source.count, Self.binCount)
            for index in 0..<count {
                let value = source[index]
                if value.isFinite && value > 0 {
                    cleaned[channel][index] = value
                }
            }
        }
        self.init(cleanedChannels: cleaned)
    }

    /// 从 768 项平面数组（R 0..<256、G 256..<512、B 512..<768）生成曲线。
    public init(interleavedCounts counts: [UInt32]) {
        var cleaned = Array(
            repeating: Array(repeating: 0.0, count: Self.binCount),
            count: Self.channelCount
        )
        for channel in 0..<Self.channelCount {
            let base = channel * Self.binCount
            guard base < counts.count else { break }
            let count = min(Self.binCount, counts.count - base)
            for index in 0..<count {
                let value = counts[base + index]
                if value > 0 {
                    cleaned[channel][index] = Double(value)
                }
            }
        }
        self.init(cleanedChannels: cleaned)
    }

    private init(cleanedChannels cleaned: [[Double]]) {
        var smoothed = cleaned
        var innerPeak = 0.0
        var overallPeak = 0.0

        for channel in 0..<Self.channelCount {
            let raw = cleaned[channel]
            // 第 0、1、254、255 级保持原值；第 2...253 级按 [1, 2, 3, 2, 1]/9 平滑并用边界原值补齐。
            for index in Self.innerLowerBound...Self.innerUpperBound {
                let v0 = raw[max(Self.innerLowerBound, index - 2)]
                let v1 = raw[max(Self.innerLowerBound, index - 1)]
                let v2 = raw[index]
                let v3 = raw[min(Self.innerUpperBound, index + 1)]
                let v4 = raw[min(Self.innerUpperBound, index + 2)]
                let value = (v0 + 2.0 * v1 + 3.0 * v2 + 2.0 * v3 + v4) / 9.0
                smoothed[channel][index] = value
                if value > innerPeak { innerPeak = value }
                if value > overallPeak { overallPeak = value }
            }
            for edgeIndex in [0, 1, 254, 255] {
                let value = smoothed[channel][edgeIndex]
                if value > overallPeak { overallPeak = value }
            }
        }

        let chosenPeak = innerPeak > 0 ? innerPeak : overallPeak
        guard chosenPeak > 0 else {
            let zeros = Array(repeating: 0.0, count: Self.binCount)
            red = zeros
            green = zeros
            blue = zeros
            peak = 0
            return
        }

        peak = chosenPeak
        let inverseScale = 1.0 / (chosenPeak * Self.headroomFactor)
        for channel in 0..<Self.channelCount {
            for index in 0..<Self.binCount {
                let scaled = smoothed[channel][index] * inverseScale
                smoothed[channel][index] = min(1.0, max(0.0, scaled))
            }
        }
        red = smoothed[0]
        green = smoothed[1]
        blue = smoothed[2]
    }

    /// 两条折线在 [bin, bin + 1] 区间内严格交叉时的交点。
    public static func crossing(between a: [Double], and b: [Double], in bin: Int) -> HistogramPoint? {
        guard bin >= 0, bin + 1 < Self.binCount, a.count == Self.binCount, b.count == Self.binCount else {
            return nil
        }
        guard let t = crossingFraction(a[bin], a[bin + 1], b[bin], b[bin + 1]) else { return nil }
        let height = a[bin] + (a[bin + 1] - a[bin]) * t
        return HistogramPoint(bin: Double(bin) + t, height: height)
    }

    /// 计算两条折线 min(a, b) 的精确分段线性下包络（包含区间内交点）。
    public static func lowerEnvelope(_ a: [Double], _ b: [Double]) -> [HistogramPoint] {
        guard a.count == Self.binCount, b.count == Self.binCount else { return [] }
        var points: [HistogramPoint] = []
        points.reserveCapacity(Self.binCount + 16)
        for index in 0..<(Self.binCount - 1) {
            let a0 = a[index], a1 = a[index + 1]
            let b0 = b[index], b1 = b[index + 1]
            points.append(HistogramPoint(bin: Double(index), height: min(a0, b0)))
            if let t = crossingFraction(a0, a1, b0, b1) {
                let height = a0 + (a1 - a0) * t
                points.append(HistogramPoint(bin: Double(index) + t, height: height))
            }
        }
        points.append(HistogramPoint(bin: Double(Self.binCount - 1), height: min(a[Self.binCount - 1], b[Self.binCount - 1])))
        return points
    }

    /// 计算三条折线 min(a, b, c) 的精确分段线性下包络（包含区间内全部两两交点）。
    public static func lowerEnvelope(_ a: [Double], _ b: [Double], _ c: [Double]) -> [HistogramPoint] {
        guard a.count == Self.binCount, b.count == Self.binCount, c.count == Self.binCount else { return [] }
        var points: [HistogramPoint] = []
        points.reserveCapacity(Self.binCount + 32)
        for index in 0..<(Self.binCount - 1) {
            let a0 = a[index], a1 = a[index + 1]
            let b0 = b[index], b1 = b[index + 1]
            let c0 = c[index], c1 = c[index + 1]
            points.append(HistogramPoint(bin: Double(index), height: min(a0, min(b0, c0))))

            var t0 = crossingFraction(a0, a1, b0, b1) ?? 2.0
            var t1 = crossingFraction(a0, a1, c0, c1) ?? 2.0
            var t2 = crossingFraction(b0, b1, c0, c1) ?? 2.0
            if t0 < 1.0 || t1 < 1.0 || t2 < 1.0 {
                if t0 > t1 { swap(&t0, &t1) }
                if t1 > t2 { swap(&t1, &t2) }
                if t0 > t1 { swap(&t0, &t1) }
                var lastT = -1.0
                let appendCrossing: (Double) -> Void = { t in
                    guard t < 1.0, t - lastT > 1e-12 else { return }
                    lastT = t
                    let va = a0 + (a1 - a0) * t
                    let vb = b0 + (b1 - b0) * t
                    let vc = c0 + (c1 - c0) * t
                    points.append(HistogramPoint(bin: Double(index) + t, height: min(va, min(vb, vc))))
                }
                appendCrossing(t0)
                appendCrossing(t1)
                appendCrossing(t2)
            }
        }
        let last = Self.binCount - 1
        points.append(HistogramPoint(bin: Double(last), height: min(a[last], min(b[last], c[last]))))
        return points
    }

    @inline(__always)
    private static func crossingFraction(_ a0: Double, _ a1: Double, _ b0: Double, _ b1: Double) -> Double? {
        let d0 = a0 - b0
        let d1 = a1 - b1
        guard d0 * d1 < 0 else { return nil }
        let t = d0 / (d0 - d1)
        return (t > 0 && t < 1) ? t : nil
    }
}
