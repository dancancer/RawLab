import Foundation

public enum ToneCurveMode: String, Codable, Sendable { case legacy, custom }

/// 影调曲线色彩计算方式（与核心 `sony2fuji_tone_curve_algorithm` 一致）。
public enum ToneCurveAlgorithm: String, Codable, Equatable, Hashable, Sendable, CaseIterable {
    case perChannel = "per_channel"
    case huePreserving = "hue_preserving"
}

public struct ToneCurvePoint: Equatable, Hashable, Codable, Sendable {
    public var x: Double
    public var y: Double
    public init(x: Double, y: Double) { self.x = x; self.y = y }
    public init(from decoder: Decoder) throws {
        var values = try decoder.unkeyedContainer()
        x = try values.decode(Double.self); y = try values.decode(Double.self)
        guard values.isAtEnd else {
            throw DecodingError.dataCorruptedError(in: values, debugDescription: "Curve point requires x and y")
        }
    }
    public func encode(to encoder: Encoder) throws {
        var values = encoder.unkeyedContainer()
        try values.encode(x); try values.encode(y)
    }
}

public struct ToneCurveShape: Equatable, Hashable, Codable, Sendable {
    public static let hdrExposureRange = -8.0...8.0
    public var mode: ToneCurveMode = .legacy
    public var points: [ToneCurvePoint] = []
    public static let identity = Self(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 1, y: 1)])
    public var isDefault: Bool { mode == .legacy && points.isEmpty }
    public var isIdentity: Bool { mode == .legacy || (!hasUnpinnedEndpoints && points.allSatisfy { $0.x == $0.y }) }
    public var hasUnpinnedEndpoints: Bool {
        mode == .custom && points.count >= 2 &&
            (points[0].x != 0 || points[0].y != 0 || points[points.count - 1].x != 1 || points[points.count - 1].y != 1)
    }
    /// 端点 x 内移需要 SDR 配方 v18 / HDR 处理 v10；已发布的 v17 / v9 只放开端点 y。
    public var hasFreeEndpointX: Bool {
        mode == .custom && points.count >= 2 && (points[0].x != 0 || points[points.count - 1].x != 1)
    }
    public var isValid: Bool { isValid(algorithm: .perChannel) }
    public func isValid(algorithm: ToneCurveAlgorithm) -> Bool {
        let sub = AdjustmentFieldSpec.SubFields.LightCurve.self
        if mode == .legacy { return points.count == sub.legacyPointsCount }
        guard (sub.customMinPoints...sub.customMaxPoints).contains(points.count),
              let first = points.first, let last = points.last,
              (sub.endpointsXUnpinned || (first.x == sub.coordRange.lowerBound && last.x == sub.coordRange.upperBound)),
              (sub.endpointsYUnpinned || (first.y == sub.coordRange.lowerBound && last.y == sub.coordRange.upperBound)) else { return false }
        for (index, point) in points.enumerated() {
            guard point.x.isFinite, point.y.isFinite,
                  sub.coordRange.contains(point.x), sub.coordRange.contains(point.y) else { return false }
            if index > 0 {
                if point.x <= points[index - 1].x { return false }
                if algorithm == .perChannel && point.y < points[index - 1].y { return false }
            }
        }
        return true
    }
    public var progress: Double {
        guard mode == .custom, let first = points.first, let last = points.last else { return 0 }
        return max(points.map { abs($0.y - $0.x) }.max() ?? 0, first.y, 1 - last.y)
    }
    public func scaled(by strength: Double, algorithm: ToneCurveAlgorithm = .perChannel) -> Self {
        guard mode == .custom, strength != 1 else { return self }
        guard strength != 0 else { return .identity }
        let allowDecreasingY = (algorithm == .huePreserving)
        var result = self
        let last = result.points.count - 1
        if result.points.count == 2 {
            let rawX0 = min(1.0, max(0.0, points[0].x * strength))
            let rawX1 = min(1.0, max(0.0, 1.0 + (points[1].x - 1.0) * strength))
            if rawX0 < rawX1 {
                result.points[0].x = rawX0
                result.points[1].x = rawX1
            } else if rawX1 <= 0.0 {
                result.points[0].x = 0.0
                result.points[1].x = (0.0).nextUp
            } else if rawX0 >= 1.0 {
                result.points[0].x = (1.0).nextDown
                result.points[1].x = 1.0
            } else {
                let denom = points[0].x + (1.0 - points[1].x)
                let mid = denom > 0.0 ? points[0].x / denom : 0.5
                result.points[0].x = mid.nextDown
                result.points[1].x = mid.nextUp
            }
        } else {
            result.points[0].x = min(points[1].x.nextDown, max(0.0, points[0].x * strength))
            result.points[last].x = max(points[last - 1].x.nextUp, min(1.0, 1.0 + (points[last].x - 1.0) * strength))
        }
        var previous = 0.0
        for index in result.points.indices {
            let point = points[index]
            let rawY: Double
            if index == 0 {
                rawY = point.y * strength
            } else if index == last {
                rawY = 1.0 + (point.y - 1.0) * strength
            } else {
                rawY = point.x + (point.y - point.x) * strength
            }
            let y = allowDecreasingY ? min(1.0, max(0.0, rawY)) : min(1.0, max(previous, rawY))
            result.points[index].y = y
            previous = y
        }
        return result
    }
    public func isInterior(_ index: Int) -> Bool { mode == .custom && index > 0 && index + 1 < points.count }
    public func isEndpoint(_ index: Int) -> Bool { mode == .custom && points.count >= 2 && (index == 0 || index == points.count - 1) }
    public func canMoveX(_ index: Int) -> Bool {
        mode == .custom && points.indices.contains(index) &&
            (AdjustmentFieldSpec.SubFields.LightCurve.endpointsXUnpinned || isInterior(index))
    }
    public func canMoveY(_ index: Int) -> Bool { mode == .custom && points.indices.contains(index) }
    public func inserting(x: Double, y: Double, algorithm: ToneCurveAlgorithm = .perChannel) -> Self {
        guard mode == .custom, isValid(algorithm: algorithm), points.count < 33, x.isFinite, y.isFinite, x >= 0, x <= 1,
              !points.contains(where: { $0.x == x }) else { return self }
        let next = points.firstIndex(where: { $0.x > x }) ?? points.count
        let minY = (algorithm == .huePreserving || next <= 0) ? 0.0 : points[next - 1].y
        let maxY = (algorithm == .huePreserving || next >= points.count) ? 1.0 : points[next].y
        var result = self
        result.points.insert(.init(x: x, y: min(maxY, max(minY, y))), at: next)
        return result
    }
    public func moving(index: Int, x: Double, y: Double, algorithm: ToneCurveAlgorithm = .perChannel) -> Self {
        guard isValid(algorithm: algorithm), canMoveY(index), x.isFinite, y.isFinite else { return self }
        let allowX = AdjustmentFieldSpec.SubFields.LightCurve.endpointsXUnpinned
        if index == 0 {
            let highX = points.count > 1 ? points[1].x.nextDown : 1.0
            let maxY = (algorithm == .huePreserving || points.count <= 1) ? 1.0 : points[1].y
            var result = self
            result.points[0] = .init(x: allowX ? min(highX, max(0.0, x)) : 0.0, y: min(maxY, max(0.0, y)))
            return result
        }
        if index == points.count - 1 {
            let lowX = points.count > 1 ? points[index - 1].x.nextUp : 0.0
            let minY = (algorithm == .huePreserving || points.count <= 1) ? 0.0 : points[index - 1].y
            var result = self
            result.points[index] = .init(x: allowX ? min(1.0, max(lowX, x)) : 1.0, y: min(1.0, max(minY, y)))
            return result
        }
        let previous = points[index - 1], next = points[index + 1]
        let low = previous.x.nextUp, high = next.x.nextDown
        guard low <= high else { return self }
        let minY = algorithm == .huePreserving ? 0.0 : previous.y
        let maxY = algorithm == .huePreserving ? 1.0 : next.y
        var result = self
        result.points[index] = .init(x: min(high, max(low, x)), y: min(maxY, max(minY, y)))
        return result
    }
    public func removing(index: Int) -> Self {
        guard isInterior(index) else { return self }
        var result = self; result.points.remove(at: index); return result
    }
    public init(mode: ToneCurveMode = .legacy, points: [ToneCurvePoint] = []) { self.mode = mode; self.points = points }
    public enum CodingKeys: String, CodingKey { case mode, points }
    internal static func decodeUnchecked(from decoder: Decoder) throws -> Self {
        let keys = try decoder.container(keyedBy: CurveCodingKey.self)
        guard Set(keys.allKeys.map(\.stringValue)) == ["mode", "points"] else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid curve fields"))
        }
        let values = try decoder.container(keyedBy: CodingKeys.self)
        return Self(
            mode: try values.decode(ToneCurveMode.self, forKey: .mode),
            points: try values.decode([ToneCurvePoint].self, forKey: .points)
        )
    }
    public init(from decoder: Decoder) throws {
        self = try Self.decodeUnchecked(from: decoder)
        guard isValid(algorithm: .perChannel) else {
            let values = try decoder.container(keyedBy: CodingKeys.self)
            throw DecodingError.dataCorruptedError(forKey: .points, in: values, debugDescription: "Invalid curve points")
        }
    }
}

public enum ToneCurveChannel: String, CaseIterable, Identifiable, Sendable {
    case rgb, red, green, blue
    public var id: String { rawValue }
    public var shortLabel: String { self == .rgb ? "RGB" : String(rawValue.prefix(1)).uppercased() }
}

/// 白色点曲线预设（对齐 Lightroom 的线性 / 中对比度 / 强对比度 / 自定义）。
public enum ToneCurvePointPreset: String, CaseIterable, Identifiable, Sendable {
    case linear
    case mediumContrast
    case strongContrast
    case custom

    public static let selectableCases: [Self] = [.linear, .mediumContrast, .strongContrast]
    public var id: String { rawValue }

    public static let mediumContrastShape = ToneCurveShape(
        mode: .custom,
        points: [
            .init(x: 0.0 / 255.0, y: 0.0 / 255.0),
            .init(x: 32.0 / 255.0, y: 22.0 / 255.0),
            .init(x: 64.0 / 255.0, y: 56.0 / 255.0),
            .init(x: 128.0 / 255.0, y: 128.0 / 255.0),
            .init(x: 192.0 / 255.0, y: 196.0 / 255.0),
            .init(x: 255.0 / 255.0, y: 255.0 / 255.0),
        ]
    )

    public static let strongContrastShape = ToneCurveShape(
        mode: .custom,
        points: [
            .init(x: 0.0 / 255.0, y: 0.0 / 255.0),
            .init(x: 32.0 / 255.0, y: 16.0 / 255.0),
            .init(x: 64.0 / 255.0, y: 50.0 / 255.0),
            .init(x: 128.0 / 255.0, y: 128.0 / 255.0),
            .init(x: 192.0 / 255.0, y: 202.0 / 255.0),
            .init(x: 255.0 / 255.0, y: 255.0 / 255.0),
        ]
    )

    public var shape: ToneCurveShape? {
        switch self {
        case .linear: return ToneCurveShape()
        case .mediumContrast: return Self.mediumContrastShape
        case .strongContrast: return Self.strongContrastShape
        case .custom: return nil
        }
    }

    public static func detect(shape: ToneCurveShape, legacyPercent: Double = 0) -> Self {
        if shape.mode == .legacy {
            return abs(legacyPercent) <= 1e-6 ? .linear : .custom
        }
        if shape.points.count == 2 && shape.isIdentity {
            return .linear
        }
        if pointsMatch(shape.points, mediumContrastShape.points) {
            return .mediumContrast
        }
        if pointsMatch(shape.points, strongContrastShape.points) {
            return .strongContrast
        }
        return .custom
    }

    private static func pointsMatch(_ a: [ToneCurvePoint], _ b: [ToneCurvePoint], tolerance: Double = 1e-6) -> Bool {
        guard a.count == b.count else { return false }
        return zip(a, b).allSatisfy { abs($0.x - $1.x) <= tolerance && abs($0.y - $1.y) <= tolerance }
    }
}

public extension ToneCurveShape {
    /// 将旧 S 曲线百分比（-100...100）换算成 5 个控制点。
    static func fromLegacySCurve(percent: Double, isHDR: Bool = false) -> ToneCurveShape {
        guard percent.isFinite, abs(percent) > 1e-6 else { return .identity }
        if isHDR {
            let clamped = min(100.0, max(-100.0, percent))
            let offset = clamped / 1600.0
            return ToneCurveShape(mode: .custom, points: [
                .init(x: 0.0, y: 0.0),
                .init(x: 0.25, y: min(1.0, max(0.0, 0.25 - offset))),
                .init(x: 0.5, y: 0.5),
                .init(x: 0.75, y: min(1.0, max(0.0, 0.75 + offset))),
                .init(x: 1.0, y: 1.0),
            ])
        }
        let t = min(1.0, max(-1.0, percent / 100.0))
        let cs = (t >= 0.0 ? 1.0 : -1.0) * pow(abs(t), 1.2)
        let lift = cs * 0.2
        let mid = cs * 0.05
        let p1 = min(1.0, max(0.0, 0.25 - lift))
        let p2 = min(p1 > 0.5 + mid ? p1 : 1.0, max(p1, min(1.0, max(0.0, 0.5 + mid))))
        let p3 = min(1.0, max(p2, min(1.0, max(0.0, 0.75 + lift))))
        return ToneCurveShape(mode: .custom, points: [
            .init(x: 0.0, y: 0.0),
            .init(x: 0.25, y: p1),
            .init(x: 0.5, y: p2),
            .init(x: 0.75, y: p3),
            .init(x: 1.0, y: 1.0),
        ])
    }

    /// 未转换前在画布上显示 SDR 旧 S 曲线形状（与核心 4 段折线一致，不改写编辑数据）。
    static func evaluateSDRLegacySCurve(at x: Double, percent: Double) -> Double {
        let v = min(1.0, max(0.0, x))
        guard percent.isFinite, abs(percent) > 1e-6 else { return v }
        let t = Float(min(1.0, max(-1.0, percent / 100.0)))
        let sign: Float = t >= 0 ? 1.0 : -1.0
        let cs = sign * powf(abs(t), 1.2)
        let p1 = Double(min(1.0, max(0.0, 0.25 - cs * 0.2)))
        let p2 = Double(min(1.0, max(0.0, 0.50 + cs * 0.05)))
        let p3 = Double(min(1.0, max(0.0, 0.75 + cs * 0.2)))
        if v <= 0.25 { return p1 * (v / 0.25) }
        if v <= 0.50 { return p1 + (p2 - p1) * ((v - 0.25) / 0.25) }
        if v <= 0.75 { return p2 + (p3 - p2) * ((v - 0.50) / 0.25) }
        return p3 + (1.0 - p3) * ((v - 0.75) / 0.25)
    }
}

public enum ToneCurveParametricBand: String, CaseIterable, Identifiable, Sendable {
    case shadows, darks, lights, highlights
    public var id: String { rawValue }
    /// 对应核心在 ±100 时的峰值位移比例，使画布上下拖动与当前算法真实弯曲幅度跟手一致。
    public var nominalAmplitude: Double { nominalAmplitude(for: .perChannel) }
    public func nominalAmplitude(for algorithm: ToneCurveAlgorithm) -> Double {
        switch algorithm {
        case .perChannel:
            switch self {
            case .shadows, .highlights: return 0.12
            case .darks, .lights: return 0.15
            }
        case .huePreserving:
            switch self {
            case .shadows: return 0.125
            case .darks: return 0.23
            case .lights: return 0.25
            case .highlights: return 0.14
            }
        }
    }
}

public enum ToneCurveParametricSplit: String, CaseIterable, Identifiable, Sendable {
    case shadow, midtone, highlight
    public var id: String { rawValue }
    public var defaultValue: Double {
        let sub = AdjustmentFieldSpec.SubFields.LightCurveParametric.self
        switch self {
        case .shadow: return sub.splitShadowDefault
        case .midtone: return sub.splitMidtoneDefault
        case .highlight: return sub.splitHighlightDefault
        }
    }
}

public struct ToneCurveChannels: Equatable, Hashable, Codable, Sendable {
    public var red = ToneCurveShape()
    public var green = ToneCurveShape()
    public var blue = ToneCurveShape()
    public var isDefault: Bool { red.isDefault && green.isDefault && blue.isDefault }
    public var isIdentity: Bool { red.isIdentity && green.isIdentity && blue.isIdentity }
    public var isValid: Bool { isValid(algorithm: .perChannel) }
    public func isValid(algorithm: ToneCurveAlgorithm) -> Bool {
        red.isValid(algorithm: algorithm) && green.isValid(algorithm: algorithm) && blue.isValid(algorithm: algorithm)
    }
    public var hasUnpinnedEndpoints: Bool {
        red.hasUnpinnedEndpoints || green.hasUnpinnedEndpoints || blue.hasUnpinnedEndpoints
    }
    public var hasFreeEndpointX: Bool { red.hasFreeEndpointX || green.hasFreeEndpointX || blue.hasFreeEndpointX }
    public var progress: Double { max(red.progress, green.progress, blue.progress) }
    public func scaled(by strength: Double, algorithm: ToneCurveAlgorithm = .perChannel) -> Self {
        Self(
            red: red.scaled(by: strength, algorithm: algorithm),
            green: green.scaled(by: strength, algorithm: algorithm),
            blue: blue.scaled(by: strength, algorithm: algorithm)
        )
    }
    public init(red: ToneCurveShape = .init(), green: ToneCurveShape = .init(), blue: ToneCurveShape = .init()) {
        self.red = red; self.green = green; self.blue = blue
    }
    public enum CodingKeys: String, CodingKey { case red, green, blue }
    private struct UncheckedShape: Decodable {
        let shape: ToneCurveShape
        init(from decoder: Decoder) throws { shape = try ToneCurveShape.decodeUnchecked(from: decoder) }
    }
    internal static func decodeUnchecked(from decoder: Decoder) throws -> Self {
        let keys = try decoder.container(keyedBy: CurveCodingKey.self)
        guard Set(keys.allKeys.map(\.stringValue)).isSubset(of: ["red", "green", "blue"]) else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid curve channels"))
        }
        let values = try decoder.container(keyedBy: CodingKeys.self)
        return Self(
            red: values.contains(.red) ? try values.decode(UncheckedShape.self, forKey: .red).shape : .init(),
            green: values.contains(.green) ? try values.decode(UncheckedShape.self, forKey: .green).shape : .init(),
            blue: values.contains(.blue) ? try values.decode(UncheckedShape.self, forKey: .blue).shape : .init()
        )
    }
    public init(from decoder: Decoder) throws {
        self = try Self.decodeUnchecked(from: decoder)
        guard isValid(algorithm: .perChannel) else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid curve channels"))
        }
    }
}

public struct ToneCurveParametric: Equatable, Hashable, Codable, Sendable {
    public var highlights: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault
    public var lights: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault
    public var darks: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault
    public var shadows: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault
    public var splitShadow: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitShadowDefault
    public var splitMidtone: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitMidtoneDefault
    public var splitHighlight: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitHighlightDefault

    public var isDefault: Bool {
        let sub = AdjustmentFieldSpec.SubFields.LightCurveParametric.self
        return highlights == sub.bandDefault && lights == sub.bandDefault &&
            darks == sub.bandDefault && shadows == sub.bandDefault &&
            splitShadow == sub.splitShadowDefault && splitMidtone == sub.splitMidtoneDefault &&
            splitHighlight == sub.splitHighlightDefault
    }
    public var isIdentity: Bool {
        let sub = AdjustmentFieldSpec.SubFields.LightCurveParametric.self
        return highlights == sub.bandDefault && lights == sub.bandDefault &&
            darks == sub.bandDefault && shadows == sub.bandDefault
    }
    public var isValid: Bool {
        let sub = AdjustmentFieldSpec.SubFields.LightCurveParametric.self
        return [highlights, lights, darks, shadows, splitShadow, splitMidtone, splitHighlight].allSatisfy(\.isFinite) &&
            sub.bandRange.contains(highlights) && sub.bandRange.contains(lights) &&
            sub.bandRange.contains(darks) && sub.bandRange.contains(shadows) &&
            sub.splitShadowRange.contains(splitShadow) &&
            sub.splitMidtoneRange.contains(splitMidtone) &&
            sub.splitHighlightRange.contains(splitHighlight) &&
            splitShadow + sub.splitMinGap <= splitMidtone &&
            splitMidtone + sub.splitMinGap <= splitHighlight
    }
    public var progress: Double {
        max(abs(highlights), abs(lights), abs(darks), abs(shadows)) / 100
    }
    public var areSplitsDefault: Bool {
        let sub = AdjustmentFieldSpec.SubFields.LightCurveParametric.self
        return splitShadow == sub.splitShadowDefault &&
            splitMidtone == sub.splitMidtoneDefault &&
            splitHighlight == sub.splitHighlightDefault
    }
    public func band(at x: Double) -> ToneCurveParametricBand {
        if x < splitShadow { return .shadows }
        if x < splitMidtone { return .darks }
        if x < splitHighlight { return .lights }
        return .highlights
    }
    public func bandInterval(for band: ToneCurveParametricBand) -> ClosedRange<Double> {
        switch band {
        case .shadows: return 0.0...splitShadow
        case .darks: return splitShadow...splitMidtone
        case .lights: return splitMidtone...splitHighlight
        case .highlights: return splitHighlight...1.0
        }
    }
    public func value(for band: ToneCurveParametricBand) -> Double {
        switch band {
        case .shadows: return shadows
        case .darks: return darks
        case .lights: return lights
        case .highlights: return highlights
        }
    }
    public func settingBand(_ band: ToneCurveParametricBand, to value: Double) -> Self {
        guard value.isFinite else { return self }
        let clamped = min(100.0, max(-100.0, value))
        var copy = self
        switch band {
        case .shadows: copy.shadows = clamped
        case .darks: copy.darks = clamped
        case .lights: copy.lights = clamped
        case .highlights: copy.highlights = clamped
        }
        return copy
    }
    public func value(for split: ToneCurveParametricSplit) -> Double {
        switch split {
        case .shadow: return splitShadow
        case .midtone: return splitMidtone
        case .highlight: return splitHighlight
        }
    }
    public func allowedRange(for split: ToneCurveParametricSplit) -> ClosedRange<Double> {
        let sub = AdjustmentFieldSpec.SubFields.LightCurveParametric.self
        let gap = sub.splitMinGap
        switch split {
        case .shadow:
            let high = max(sub.splitShadowRange.lowerBound, min(sub.splitShadowRange.upperBound, splitMidtone - gap))
            return sub.splitShadowRange.lowerBound...high
        case .midtone:
            let low = min(sub.splitMidtoneRange.upperBound, max(sub.splitMidtoneRange.lowerBound, splitShadow + gap))
            let high = max(low, min(sub.splitMidtoneRange.upperBound, splitHighlight - gap))
            return low...high
        case .highlight:
            let low = min(sub.splitHighlightRange.upperBound, max(sub.splitHighlightRange.lowerBound, splitMidtone + gap))
            return low...sub.splitHighlightRange.upperBound
        }
    }
    public func settingSplit(_ split: ToneCurveParametricSplit, to value: Double) -> Self {
        guard value.isFinite else { return self }
        let range = allowedRange(for: split)
        let clamped = min(range.upperBound, max(range.lowerBound, value))
        var copy = self
        switch split {
        case .shadow: copy.splitShadow = clamped
        case .midtone: copy.splitMidtone = clamped
        case .highlight: copy.splitHighlight = clamped
        }
        return copy.isValid ? copy : self
    }
    public func resettingSplit(_ split: ToneCurveParametricSplit) -> Self {
        settingSplit(split, to: split.defaultValue)
    }
    public func resettingBands() -> Self {
        Self(
            highlights: 0,
            lights: 0,
            darks: 0,
            shadows: 0,
            splitShadow: splitShadow,
            splitMidtone: splitMidtone,
            splitHighlight: splitHighlight
        )
    }
    public func resettingSplits() -> Self {
        Self(
            highlights: highlights,
            lights: lights,
            darks: darks,
            shadows: shadows
        )
    }
    public func scaled(by strength: Double) -> Self {
        var result = self
        result.highlights = min(100, max(-100, highlights * strength))
        result.lights = min(100, max(-100, lights * strength))
        result.darks = min(100, max(-100, darks * strength))
        result.shadows = min(100, max(-100, shadows * strength))
        return result
    }
    public init(
        highlights: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault,
        lights: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault,
        darks: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault,
        shadows: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault,
        splitShadow: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitShadowDefault,
        splitMidtone: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitMidtoneDefault,
        splitHighlight: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitHighlightDefault
    ) {
        self.highlights = highlights
        self.lights = lights
        self.darks = darks
        self.shadows = shadows
        self.splitShadow = splitShadow
        self.splitMidtone = splitMidtone
        self.splitHighlight = splitHighlight
    }
    public enum CodingKeys: String, CodingKey {
        case highlights, lights, darks, shadows
        case splitShadow = "split_shadow"
        case splitMidtone = "split_midtone"
        case splitHighlight = "split_highlight"
    }
    public init(from decoder: Decoder) throws {
        let keys = try decoder.container(keyedBy: CurveCodingKey.self)
        let expected: Set<String> = ["highlights", "lights", "darks", "shadows", "split_shadow", "split_midtone", "split_highlight"]
        guard Set(keys.allKeys.map(\.stringValue)) == expected else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid parametric curve fields"))
        }
        let values = try decoder.container(keyedBy: CodingKeys.self)
        highlights = try values.decode(Double.self, forKey: .highlights)
        lights = try values.decode(Double.self, forKey: .lights)
        darks = try values.decode(Double.self, forKey: .darks)
        shadows = try values.decode(Double.self, forKey: .shadows)
        splitShadow = try values.decode(Double.self, forKey: .splitShadow)
        splitMidtone = try values.decode(Double.self, forKey: .splitMidtone)
        splitHighlight = try values.decode(Double.self, forKey: .splitHighlight)
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid parametric curve values"))
        }
    }
}

public struct ToneCurveSettings: Equatable, Hashable, Codable, Sendable {
    public static let hdrExposureRange = ToneCurveShape.hdrExposureRange
    public static let defaultRefineSaturation: Double = 100.0
    public static let refineSaturationRange: ClosedRange<Double> = 0.0...100.0

    public var master: ToneCurveShape
    public var channels: ToneCurveChannels
    public var applyToLuminosity: Bool
    public var parametric: ToneCurveParametric
    public var algorithm: ToneCurveAlgorithm
    public var refineSaturation: Double

    public var mode: ToneCurveMode { get { master.mode } set { master.mode = newValue } }
    public var points: [ToneCurvePoint] { get { master.points } set { master.points = newValue } }
    public static let identity = Self(mode: .custom, points: ToneCurveShape.identity.points)

    /// 除 `algorithm` / `refineSaturation` / 旧 S 曲线以外，四条点曲线、参数曲线与“仅作用于明度”是否全部处于默认状态。
    public var hasDefaultCurves: Bool {
        master.isDefault && channels.isDefault && !applyToLuminosity && parametric.isDefault
    }

    /// 整块曲线（含旧 S 曲线滑杆）是否全部处于默认状态。
    public func isBlockDefault(legacySCurve: Double = 0) -> Bool {
        hasDefaultCurves && abs(legacySCurve) <= 1e-12
    }

    /// 整块曲线回到默认时自动清掉 `algorithm` 与 `refineSaturation`（全局唯一清理点）。
    public func normalized(legacySCurve: Double = 0) -> Self {
        guard isBlockDefault(legacySCurve: legacySCurve) else { return self }
        guard algorithm != .perChannel || refineSaturation != Self.defaultRefineSaturation else { return self }
        var clean = self
        clean.algorithm = .perChannel
        clean.refineSaturation = Self.defaultRefineSaturation
        return clean
    }

    /// 查询核心总开关 `sony2fuji_default_new_tone_curve_algorithm()`。
    public static func defaultNewCurveAlgorithm() -> ToneCurveAlgorithm {
        RawLabCoreBackends.defaultNewToneCurveAlgorithm
    }

    /// 判断一次曲线编辑开始时应使用的算法（共用层唯一判断函数）：
    /// - HDR 编辑或局部蒙版曲线：固定返回 `.perChannel`。
    /// - 操作前整块曲线（含旧 S 曲线）全为默认：视为新曲线，询问核心总开关。
    /// - 操作前整块曲线已有任意非默认项：沿用原有 `before.algorithm`。
    public static func resolveAlgorithmForInteraction(
        before: ToneCurveSettings,
        legacySCurve: Double = 0,
        isHDR: Bool = false,
        isLocalMask: Bool = false
    ) -> ToneCurveAlgorithm {
        if isHDR || isLocalMask { return .perChannel }
        if before.isBlockDefault(legacySCurve: legacySCurve) {
            return defaultNewCurveAlgorithm()
        }
        return before.algorithm
    }

    public var usesHuePreserving: Bool { algorithm == .huePreserving && !hasDefaultCurves }

    /// 摘要文案：新曲线且四舍五入显示值不为 100 时返回“优化饱和度 N”，否则返回 `nil`。
    public func curveRefineSaturationSummary(text: (String) -> String = { L10n.text($0) }) -> String? {
        guard algorithm == .huePreserving else { return nil }
        let rounded = Int(refineSaturation.rounded())
        guard rounded != 100 else { return nil }
        return "\(text("优化饱和度")) \(rounded)"
    }
    public var isDefault: Bool {
        hasDefaultCurves && algorithm == .perChannel && refineSaturation == Self.defaultRefineSaturation
    }
    public var isIdentity: Bool { master.isIdentity && channels.isIdentity && parametric.isIdentity }
    public var isValid: Bool {
        guard master.isValid(algorithm: algorithm),
              channels.isValid(algorithm: algorithm),
              parametric.isValid,
              refineSaturation.isFinite,
              Self.refineSaturationRange.contains(refineSaturation) else { return false }
        switch algorithm {
        case .perChannel:
            return refineSaturation == Self.defaultRefineSaturation
        case .huePreserving:
            return !applyToLuminosity
        }
    }
    public var progress: Double { max(master.progress, channels.progress, parametric.progress) }
    public var hasChannelCurves: Bool { !channels.isDefault }
    public var hasV2Extensions: Bool {
        applyToLuminosity || !parametric.isDefault || master.hasUnpinnedEndpoints || channels.hasUnpinnedEndpoints
    }
    public var hasFreeEndpointX: Bool { master.hasFreeEndpointX || channels.hasFreeEndpointX }
    public var labeledPoints: [(channel: ToneCurveChannel, point: ToneCurvePoint)] {
        ToneCurveChannel.allCases.flatMap { channel in shape(channel).points.map { (channel, $0) } }
    }
    public init(mode: ToneCurveMode = .legacy,
                points: [ToneCurvePoint] = [],
                channels: ToneCurveChannels = .init(),
                applyToLuminosity: Bool = false,
                parametric: ToneCurveParametric = .init(),
                algorithm: ToneCurveAlgorithm = .perChannel,
                refineSaturation: Double = ToneCurveSettings.defaultRefineSaturation) {
        master = .init(mode: mode, points: points)
        self.channels = channels
        self.applyToLuminosity = applyToLuminosity
        self.parametric = parametric
        self.algorithm = algorithm
        self.refineSaturation = refineSaturation == 0 ? 0 : refineSaturation
    }
    public func shape(_ channel: ToneCurveChannel) -> ToneCurveShape {
        switch channel { case .rgb: return master; case .red: return channels.red; case .green: return channels.green; case .blue: return channels.blue }
    }
    public func replacing(_ channel: ToneCurveChannel, with shape: ToneCurveShape) -> Self {
        var result = self
        switch channel { case .rgb: result.master = shape; case .red: result.channels.red = shape; case .green: result.channels.green = shape; case .blue: result.channels.blue = shape }
        return result
    }
    public func scaled(by strength: Double) -> Self {
        var result = self
        result.master = master.scaled(by: strength, algorithm: algorithm)
        result.channels = channels.scaled(by: strength, algorithm: algorithm)
        result.parametric = parametric.scaled(by: strength)
        return result.normalized()
    }
    public func isInterior(_ index: Int) -> Bool { master.isInterior(index) }
    public func isEndpoint(_ index: Int) -> Bool { master.isEndpoint(index) }
    public func canMoveX(_ index: Int) -> Bool { master.canMoveX(index) }
    public func canMoveY(_ index: Int) -> Bool { master.canMoveY(index) }
    public func inserting(x: Double, y: Double) -> Self {
        replacing(.rgb, with: master.inserting(x: x, y: y, algorithm: algorithm))
    }
    public func moving(index: Int, x: Double, y: Double) -> Self {
        replacing(.rgb, with: master.moving(index: index, x: x, y: y, algorithm: algorithm))
    }
    public func removing(index: Int) -> Self { replacing(.rgb, with: master.removing(index: index)) }
    public enum CodingKeys: String, CodingKey {
        case mode, points, channels
        case applyToLuminosity = "apply_to_luminosity"
        case parametric
        case algorithm
        case refineSaturation = "refine_saturation"
    }
    private struct UncheckedChannels: Decodable {
        let channels: ToneCurveChannels
        init(from decoder: Decoder) throws { channels = try ToneCurveChannels.decodeUnchecked(from: decoder) }
    }
    public init(from decoder: Decoder) throws {
        let keys = try decoder.container(keyedBy: CurveCodingKey.self)
        let names = Set(keys.allKeys.map(\.stringValue))
        guard names.isSuperset(of: ["mode", "points"]),
              names.isSubset(of: ["mode", "points", "channels", "apply_to_luminosity", "parametric", "algorithm", "refine_saturation"]) else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid curve fields"))
        }
        let values = try decoder.container(keyedBy: CodingKeys.self)
        algorithm = values.contains(.algorithm) ? try values.decode(ToneCurveAlgorithm.self, forKey: .algorithm) : .perChannel
        if values.contains(.refineSaturation) {
            guard algorithm == .huePreserving else {
                throw DecodingError.dataCorruptedError(forKey: .refineSaturation, in: values, debugDescription: "refine_saturation requires hue_preserving")
            }
            let rawSat = try values.decode(Double.self, forKey: .refineSaturation)
            refineSaturation = rawSat == 0 ? 0 : rawSat
        } else {
            refineSaturation = Self.defaultRefineSaturation
        }
        master = .init(mode: try values.decode(ToneCurveMode.self, forKey: .mode), points: try values.decode([ToneCurvePoint].self, forKey: .points))
        channels = values.contains(.channels) ? try values.decode(UncheckedChannels.self, forKey: .channels).channels : .init()
        applyToLuminosity = values.contains(.applyToLuminosity) ? try values.decode(Bool.self, forKey: .applyToLuminosity) : false
        parametric = values.contains(.parametric) ? try values.decode(ToneCurveParametric.self, forKey: .parametric) : .init()
        guard isValid else { throw DecodingError.dataCorruptedError(forKey: .points, in: values, debugDescription: "Invalid curve points") }
        self = self.normalized()
    }
    public func encode(to encoder: Encoder) throws {
        let clean = normalized()
        var values = encoder.container(keyedBy: CodingKeys.self)
        try values.encode(clean.mode, forKey: .mode); try values.encode(clean.points, forKey: .points)
        if !clean.channels.isDefault { try values.encode(clean.channels, forKey: .channels) }
        if clean.applyToLuminosity { try values.encode(clean.applyToLuminosity, forKey: .applyToLuminosity) }
        if !clean.parametric.isDefault { try values.encode(clean.parametric, forKey: .parametric) }
        if clean.usesHuePreserving {
            try values.encode(ToneCurveAlgorithm.huePreserving, forKey: .algorithm)
            if clean.refineSaturation != Self.defaultRefineSaturation {
                try values.encode(clean.refineSaturation, forKey: .refineSaturation)
            }
        }
    }
}

private struct CurveCodingKey: CodingKey {
    let stringValue: String
    var intValue: Int? { nil }
    init?(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { return nil }
}
