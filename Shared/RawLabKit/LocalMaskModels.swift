import Foundation

public enum LocalMaskLimits {
    public static let maxLayers = 16
    public static let maxComponentsPerLayer = 16
    public static let maxStrokesPerBrush = 128
    public static let maxPointsPerStroke = 512
    public static let maxTotalBrushPoints = 32_768
    public static let maxIDBytes = 64
    public static let maxNameBytes = 128

    public static let coordRange: ClosedRange<Double> = -2.0...3.0
    public static let brushCoordRange: ClosedRange<Double> = -1.0...2.0
    public static let radialRadiusRange: ClosedRange<Double> = 1.0e-4...4.0
    public static let brushRadiusRange: ClosedRange<Double> = 0.0005...0.5
    public static let rotationRange: ClosedRange<Double> = -180.0...180.0
    public static let percentRange: ClosedRange<Double> = 0.0...100.0
    public static let unitRange: ClosedRange<Double> = 0.0...1.0

    public static let exposureEvRange: ClosedRange<Double> = -4.0...4.0
    public static let signedUnitRange: ClosedRange<Double> = -1.0...1.0
    public static let whiteBalanceDeltaRange: ClosedRange<Double> = -100.0...100.0
    public static let hueShiftRange: ClosedRange<Double> = -180.0...180.0
}

enum LocalEditLabelValidation {
    static func isValidUTF8(_ value: String, maxBytes: Int) -> Bool {
        guard value.utf8.count <= maxBytes else { return false }
        return !value.unicodeScalars.contains { $0.value < 0x20 || $0.value == 0x7F }
    }

    static func clampedUTF8(_ value: String, maxBytes: Int) -> String {
        let stripped = String(value.unicodeScalars.filter { $0.value >= 0x20 && $0.value != 0x7F })
        guard stripped.utf8.count > maxBytes else { return stripped }
        var out = ""
        out.reserveCapacity(min(stripped.count, maxBytes))
        var bytes = 0
        for ch in stripped {
            let len = ch.utf8.count
            if bytes + len > maxBytes { break }
            out.append(ch)
            bytes += len
        }
        return out
    }

    static func clampedFinite(_ value: Double, to range: ClosedRange<Double>, fallback: Double = 0) -> Double {
        guard value.isFinite else { return fallback }
        return min(range.upperBound, max(range.lowerBound, value))
    }

    static func inRange(_ value: Double, _ range: ClosedRange<Double>) -> Bool {
        value.isFinite && range.contains(value)
    }

    static func validateKnownKeys<K: CodingKey>(
        in decoder: Decoder,
        allowed: Set<String>,
        keyType: K.Type
    ) throws {
        let container = try decoder.container(keyedBy: LocalEditDynamicKey.self)
        for key in container.allKeys where !allowed.contains(key.stringValue) {
            throw DecodingError.dataCorrupted(
                .init(
                    codingPath: decoder.codingPath + [key],
                    debugDescription: "Unknown field '\(key.stringValue)'"
                )
            )
        }
    }
}

private struct LocalEditDynamicKey: CodingKey {
    let stringValue: String
    var intValue: Int? { nil }
    init?(stringValue: String) { self.stringValue = stringValue }
    init?(intValue: Int) { nil }
}

public enum LocalMaskBooleanOp: String, Codable, CaseIterable, Hashable, Sendable {
    case add
    case subtract
    case intersect
}

public enum LocalMaskComponentKind: String, Codable, CaseIterable, Hashable, Sendable {
    case linearGradient = "linear_gradient"
    case radialGradient = "radial_gradient"
    case brush
    case luminanceRange = "luminance_range"
    case colorRange = "color_range"
    case lowSatProtect = "low_sat_protect"
}

public struct LocalMaskPoint: Equatable, Hashable, Codable, Sendable {
    public var x: Double
    public var y: Double

    public init(x: Double = 0.5, y: Double = 0.5) {
        self.x = x
        self.y = y
    }

    public func isValid(in range: ClosedRange<Double> = LocalMaskLimits.coordRange) -> Bool {
        LocalEditLabelValidation.inRange(x, range) && LocalEditLabelValidation.inRange(y, range)
    }

    public func clamped(to range: ClosedRange<Double> = LocalMaskLimits.coordRange) -> Self {
        .init(
            x: LocalEditLabelValidation.clampedFinite(x, to: range, fallback: 0.5),
            y: LocalEditLabelValidation.clampedFinite(y, to: range, fallback: 0.5)
        )
    }

    public enum CodingKeys: String, CodingKey {
        case x
        case y
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(in: decoder, allowed: ["x", "y"], keyType: CodingKeys.self)
        let container = try decoder.container(keyedBy: CodingKeys.self)
        x = try container.decode(Double.self, forKey: .x)
        y = try container.decode(Double.self, forKey: .y)
    }
}

public struct LocalMaskLinear: Equatable, Hashable, Codable, Sendable {
    public var start: LocalMaskPoint
    public var end: LocalMaskPoint
    public var feather: Double

    public init(
        start: LocalMaskPoint = .init(x: 0.5, y: 0.0),
        end: LocalMaskPoint = .init(x: 0.5, y: 1.0),
        feather: Double = 100.0
    ) {
        self.start = start
        self.end = end
        self.feather = feather
    }

    public var isValid: Bool {
        start.isValid(in: LocalMaskLimits.coordRange)
            && end.isValid(in: LocalMaskLimits.coordRange)
            && LocalEditLabelValidation.inRange(feather, LocalMaskLimits.percentRange)
    }

    public func canonicalClamped() -> Self {
        .init(
            start: start.clamped(to: LocalMaskLimits.coordRange),
            end: end.clamped(to: LocalMaskLimits.coordRange),
            feather: LocalEditLabelValidation.clampedFinite(feather, to: LocalMaskLimits.percentRange, fallback: 100.0)
        )
    }

    public enum CodingKeys: String, CodingKey {
        case start
        case end
        case feather
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["start", "end", "feather"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        start = try container.decode(LocalMaskPoint.self, forKey: .start)
        end = try container.decode(LocalMaskPoint.self, forKey: .end)
        feather = try container.decodeIfPresent(Double.self, forKey: .feather) ?? 100.0
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid linear gradient mask"))
        }
    }
}

public struct LocalMaskRadial: Equatable, Hashable, Codable, Sendable {
    public var center: LocalMaskPoint
    public var radiusX: Double
    public var radiusY: Double
    public var rotationDeg: Double
    public var feather: Double
    public var midpoint: Double

    public init(
        center: LocalMaskPoint = .init(x: 0.5, y: 0.5),
        radiusX: Double = 0.25,
        radiusY: Double = 0.25,
        rotationDeg: Double = 0.0,
        feather: Double = 50.0,
        midpoint: Double = 50.0
    ) {
        self.center = center
        self.radiusX = radiusX
        self.radiusY = radiusY
        self.rotationDeg = rotationDeg
        self.feather = feather
        self.midpoint = midpoint
    }

    public var isValid: Bool {
        center.isValid(in: LocalMaskLimits.coordRange)
            && LocalEditLabelValidation.inRange(radiusX, LocalMaskLimits.radialRadiusRange)
            && LocalEditLabelValidation.inRange(radiusY, LocalMaskLimits.radialRadiusRange)
            && LocalEditLabelValidation.inRange(rotationDeg, LocalMaskLimits.rotationRange)
            && LocalEditLabelValidation.inRange(feather, LocalMaskLimits.percentRange)
            && LocalEditLabelValidation.inRange(midpoint, LocalMaskLimits.percentRange)
    }

    public func canonicalClamped() -> Self {
        .init(
            center: center.clamped(to: LocalMaskLimits.coordRange),
            radiusX: LocalEditLabelValidation.clampedFinite(radiusX, to: LocalMaskLimits.radialRadiusRange, fallback: 0.25),
            radiusY: LocalEditLabelValidation.clampedFinite(radiusY, to: LocalMaskLimits.radialRadiusRange, fallback: 0.25),
            rotationDeg: LocalEditLabelValidation.clampedFinite(rotationDeg, to: LocalMaskLimits.rotationRange, fallback: 0.0),
            feather: LocalEditLabelValidation.clampedFinite(feather, to: LocalMaskLimits.percentRange, fallback: 50.0),
            midpoint: LocalEditLabelValidation.clampedFinite(midpoint, to: LocalMaskLimits.percentRange, fallback: 50.0)
        )
    }

    public enum CodingKeys: String, CodingKey {
        case center
        case radiusX = "radius_x"
        case radiusY = "radius_y"
        case rotationDeg = "rotation_deg"
        case feather
        case midpoint
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["center", "radius_x", "radius_y", "rotation_deg", "feather", "midpoint"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        center = try container.decode(LocalMaskPoint.self, forKey: .center)
        radiusX = try container.decode(Double.self, forKey: .radiusX)
        radiusY = try container.decode(Double.self, forKey: .radiusY)
        rotationDeg = try container.decodeIfPresent(Double.self, forKey: .rotationDeg) ?? 0.0
        feather = try container.decodeIfPresent(Double.self, forKey: .feather) ?? 50.0
        midpoint = try container.decodeIfPresent(Double.self, forKey: .midpoint) ?? 50.0
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid radial gradient mask"))
        }
    }
}

public struct LocalMaskBrushStroke: Equatable, Hashable, Codable, Sendable {
    public var radius: Double
    public var feather: Double
    public var flow: Double
    public var density: Double
    public var autoMask: Bool
    public var erase: Bool
    public var points: [LocalMaskPoint]

    public init(
        radius: Double = 0.03,
        feather: Double = 50.0,
        flow: Double = 100.0,
        density: Double = 100.0,
        autoMask: Bool = false,
        erase: Bool = false,
        points: [LocalMaskPoint] = []
    ) {
        self.radius = radius
        self.feather = feather
        self.flow = flow
        self.density = density
        self.autoMask = autoMask
        self.erase = erase
        self.points = points
    }

    public var isValid: Bool {
        LocalEditLabelValidation.inRange(radius, LocalMaskLimits.brushRadiusRange)
            && LocalEditLabelValidation.inRange(feather, LocalMaskLimits.percentRange)
            && LocalEditLabelValidation.inRange(flow, LocalMaskLimits.percentRange)
            && LocalEditLabelValidation.inRange(density, LocalMaskLimits.percentRange)
            && (1...LocalMaskLimits.maxPointsPerStroke).contains(points.count)
            && points.allSatisfy { $0.isValid(in: LocalMaskLimits.brushCoordRange) }
    }

    public func canonicalClamped() -> Self {
        .init(
            radius: LocalEditLabelValidation.clampedFinite(radius, to: LocalMaskLimits.brushRadiusRange, fallback: 0.03),
            feather: LocalEditLabelValidation.clampedFinite(feather, to: LocalMaskLimits.percentRange, fallback: 50.0),
            flow: LocalEditLabelValidation.clampedFinite(flow, to: LocalMaskLimits.percentRange, fallback: 100.0),
            density: LocalEditLabelValidation.clampedFinite(density, to: LocalMaskLimits.percentRange, fallback: 100.0),
            autoMask: autoMask,
            erase: erase,
            points: Array(points.prefix(LocalMaskLimits.maxPointsPerStroke)).map {
                $0.clamped(to: LocalMaskLimits.brushCoordRange)
            }
        )
    }

    public enum CodingKeys: String, CodingKey {
        case radius
        case feather
        case flow
        case density
        case autoMask = "auto_mask"
        case erase
        case points
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["radius", "feather", "flow", "density", "auto_mask", "erase", "points"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        radius = try container.decode(Double.self, forKey: .radius)
        feather = try container.decodeIfPresent(Double.self, forKey: .feather) ?? 50.0
        flow = try container.decodeIfPresent(Double.self, forKey: .flow) ?? 100.0
        density = try container.decodeIfPresent(Double.self, forKey: .density) ?? 100.0
        autoMask = try container.decodeIfPresent(Bool.self, forKey: .autoMask) ?? false
        erase = try container.decodeIfPresent(Bool.self, forKey: .erase) ?? false
        points = try container.decode([LocalMaskPoint].self, forKey: .points)
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid brush stroke"))
        }
    }
}

public struct LocalMaskBrush: Equatable, Hashable, Codable, Sendable {
    public var strokes: [LocalMaskBrushStroke]

    public init(strokes: [LocalMaskBrushStroke] = []) {
        self.strokes = strokes
    }

    public var totalPoints: Int {
        strokes.reduce(0) { $0 + $1.points.count }
    }

    public var isValid: Bool {
        guard strokes.count <= LocalMaskLimits.maxStrokesPerBrush else { return false }
        var pointsBudget = 0
        for stroke in strokes {
            guard stroke.isValid else { return false }
            if stroke.points.count > LocalMaskLimits.maxTotalBrushPoints - pointsBudget {
                return false
            }
            pointsBudget += stroke.points.count
        }
        return true
    }

    public func canonicalClamped() -> Self {
        var remaining = LocalMaskLimits.maxTotalBrushPoints
        var clampedStrokes: [LocalMaskBrushStroke] = []
        clampedStrokes.reserveCapacity(min(strokes.count, LocalMaskLimits.maxStrokesPerBrush))
        for raw in strokes.prefix(LocalMaskLimits.maxStrokesPerBrush) {
            var stroke = raw.canonicalClamped()
            guard !stroke.points.isEmpty, remaining > 0 else { continue }
            if stroke.points.count > remaining {
                stroke.points = Array(stroke.points.prefix(remaining))
            }
            remaining -= stroke.points.count
            clampedStrokes.append(stroke)
        }
        return .init(strokes: clampedStrokes)
    }

    public enum CodingKeys: String, CodingKey {
        case strokes
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(in: decoder, allowed: ["strokes"], keyType: CodingKeys.self)
        let container = try decoder.container(keyedBy: CodingKeys.self)
        strokes = try container.decode([LocalMaskBrushStroke].self, forKey: .strokes)
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid brush mask"))
        }
    }
}

public struct LocalMaskLuminanceRange: Equatable, Hashable, Codable, Sendable {
    public var low: Double
    public var high: Double
    public var lowFeather: Double
    public var highFeather: Double

    public init(
        low: Double = 0.0,
        high: Double = 1.0,
        lowFeather: Double = 0.1,
        highFeather: Double = 0.1
    ) {
        self.low = low
        self.high = high
        self.lowFeather = lowFeather
        self.highFeather = highFeather
    }

    public var isValid: Bool {
        LocalEditLabelValidation.inRange(low, LocalMaskLimits.unitRange)
            && LocalEditLabelValidation.inRange(high, LocalMaskLimits.unitRange)
            && low <= high
            && LocalEditLabelValidation.inRange(lowFeather, LocalMaskLimits.unitRange)
            && LocalEditLabelValidation.inRange(highFeather, LocalMaskLimits.unitRange)
    }

    public func canonicalClamped() -> Self {
        let clampedLow = LocalEditLabelValidation.clampedFinite(low, to: LocalMaskLimits.unitRange, fallback: 0.0)
        let clampedHigh = max(clampedLow, LocalEditLabelValidation.clampedFinite(high, to: LocalMaskLimits.unitRange, fallback: 1.0))
        return .init(
            low: clampedLow,
            high: clampedHigh,
            lowFeather: LocalEditLabelValidation.clampedFinite(lowFeather, to: LocalMaskLimits.unitRange, fallback: 0.1),
            highFeather: LocalEditLabelValidation.clampedFinite(highFeather, to: LocalMaskLimits.unitRange, fallback: 0.1)
        )
    }

    public enum CodingKeys: String, CodingKey {
        case low
        case high
        case lowFeather = "low_feather"
        case highFeather = "high_feather"
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["low", "high", "low_feather", "high_feather"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        low = try container.decode(Double.self, forKey: .low)
        high = try container.decode(Double.self, forKey: .high)
        lowFeather = try container.decodeIfPresent(Double.self, forKey: .lowFeather) ?? 0.1
        highFeather = try container.decodeIfPresent(Double.self, forKey: .highFeather) ?? 0.1
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid luminance range mask"))
        }
    }
}

public struct LocalMaskColorRange: Equatable, Hashable, Codable, Sendable {
    public var srcHue: Double
    public var srcSaturation: Double
    public var srcLuminance: Double
    public var range: Double
    public var hueRange: Double
    public var satRange: Double
    public var lumRange: Double

    public init(
        srcHue: Double = 0.0,
        srcSaturation: Double = 0.5,
        srcLuminance: Double = 0.5,
        range: Double = 50.0,
        hueRange: Double = 50.0,
        satRange: Double = 50.0,
        lumRange: Double = 50.0
    ) {
        self.srcHue = srcHue
        self.srcSaturation = srcSaturation
        self.srcLuminance = srcLuminance
        self.range = range
        self.hueRange = hueRange
        self.satRange = satRange
        self.lumRange = lumRange
    }

    public var isValid: Bool {
        srcHue.isFinite
            && srcHue >= 0.0
            && srcHue < 360.0
            && Float(srcHue) < 360.0
            && LocalEditLabelValidation.inRange(srcSaturation, LocalMaskLimits.unitRange)
            && LocalEditLabelValidation.inRange(srcLuminance, LocalMaskLimits.unitRange)
            && LocalEditLabelValidation.inRange(range, LocalMaskLimits.percentRange)
            && LocalEditLabelValidation.inRange(hueRange, LocalMaskLimits.percentRange)
            && LocalEditLabelValidation.inRange(satRange, LocalMaskLimits.percentRange)
            && LocalEditLabelValidation.inRange(lumRange, LocalMaskLimits.percentRange)
    }

    public func canonicalClamped() -> Self {
        let wrappedHue: Double
        if srcHue.isFinite {
            let mod = srcHue.truncatingRemainder(dividingBy: 360.0)
            let normalized = mod < 0 ? mod + 360.0 : mod
            wrappedHue = Float(normalized) >= 360.0 ? 0.0 : normalized
        } else {
            wrappedHue = 0.0
        }
        return .init(
            srcHue: wrappedHue,
            srcSaturation: LocalEditLabelValidation.clampedFinite(srcSaturation, to: LocalMaskLimits.unitRange, fallback: 0.5),
            srcLuminance: LocalEditLabelValidation.clampedFinite(srcLuminance, to: LocalMaskLimits.unitRange, fallback: 0.5),
            range: LocalEditLabelValidation.clampedFinite(range, to: LocalMaskLimits.percentRange, fallback: 50.0),
            hueRange: LocalEditLabelValidation.clampedFinite(hueRange, to: LocalMaskLimits.percentRange, fallback: 50.0),
            satRange: LocalEditLabelValidation.clampedFinite(satRange, to: LocalMaskLimits.percentRange, fallback: 50.0),
            lumRange: LocalEditLabelValidation.clampedFinite(lumRange, to: LocalMaskLimits.percentRange, fallback: 50.0)
        )
    }

    public enum CodingKeys: String, CodingKey {
        case srcHue = "src_hue"
        case srcSaturation = "src_saturation"
        case srcLuminance = "src_luminance"
        case range
        case hueRange = "hue_range"
        case satRange = "sat_range"
        case lumRange = "lum_range"
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["src_hue", "src_saturation", "src_luminance", "range", "hue_range", "sat_range", "lum_range"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        srcHue = try container.decode(Double.self, forKey: .srcHue)
        srcSaturation = try container.decode(Double.self, forKey: .srcSaturation)
        srcLuminance = try container.decode(Double.self, forKey: .srcLuminance)
        range = try container.decodeIfPresent(Double.self, forKey: .range) ?? 50.0
        hueRange = try container.decodeIfPresent(Double.self, forKey: .hueRange) ?? 50.0
        satRange = try container.decodeIfPresent(Double.self, forKey: .satRange) ?? 50.0
        lumRange = try container.decodeIfPresent(Double.self, forKey: .lumRange) ?? 50.0
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid color range mask"))
        }
    }
}

public struct LocalMaskLowSatProtect: Equatable, Hashable, Codable, Sendable {
    public var threshold: Double
    public var feather: Double
    public var strength: Double

    public init(
        threshold: Double = 0.35,
        feather: Double = 0.25,
        strength: Double = 100.0
    ) {
        self.threshold = threshold
        self.feather = feather
        self.strength = strength
    }

    public var isValid: Bool {
        LocalEditLabelValidation.inRange(threshold, LocalMaskLimits.unitRange)
            && LocalEditLabelValidation.inRange(feather, LocalMaskLimits.unitRange)
            && LocalEditLabelValidation.inRange(strength, LocalMaskLimits.percentRange)
    }

    public func canonicalClamped() -> Self {
        .init(
            threshold: LocalEditLabelValidation.clampedFinite(threshold, to: LocalMaskLimits.unitRange, fallback: 0.35),
            feather: LocalEditLabelValidation.clampedFinite(feather, to: LocalMaskLimits.unitRange, fallback: 0.25),
            strength: LocalEditLabelValidation.clampedFinite(strength, to: LocalMaskLimits.percentRange, fallback: 100.0)
        )
    }

    public enum CodingKeys: String, CodingKey {
        case threshold
        case feather
        case strength
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["threshold", "feather", "strength"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        threshold = try container.decodeIfPresent(Double.self, forKey: .threshold) ?? 0.35
        feather = try container.decodeIfPresent(Double.self, forKey: .feather) ?? 0.25
        strength = try container.decodeIfPresent(Double.self, forKey: .strength) ?? 100.0
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid low sat protect mask"))
        }
    }
}

public enum LocalMaskComponentPayload: Equatable, Hashable, Sendable {
    case linear(LocalMaskLinear)
    case radial(LocalMaskRadial)
    case brush(LocalMaskBrush)
    case luminanceRange(LocalMaskLuminanceRange)
    case colorRange(LocalMaskColorRange)
    case lowSatProtect(LocalMaskLowSatProtect)

    public var kind: LocalMaskComponentKind {
        switch self {
        case .linear: return .linearGradient
        case .radial: return .radialGradient
        case .brush: return .brush
        case .luminanceRange: return .luminanceRange
        case .colorRange: return .colorRange
        case .lowSatProtect: return .lowSatProtect
        }
    }

    public var brushPointCount: Int {
        switch self {
        case .brush(let brush): return brush.totalPoints
        case .linear, .radial, .luminanceRange, .colorRange, .lowSatProtect: return 0
        }
    }

    public var isValid: Bool {
        switch self {
        case .linear(let value): return value.isValid
        case .radial(let value): return value.isValid
        case .brush(let value): return value.isValid
        case .luminanceRange(let value): return value.isValid
        case .colorRange(let value): return value.isValid
        case .lowSatProtect(let value): return value.isValid
        }
    }

    public func canonicalClamped() -> Self {
        switch self {
        case .linear(let value): return .linear(value.canonicalClamped())
        case .radial(let value): return .radial(value.canonicalClamped())
        case .brush(let value): return .brush(value.canonicalClamped())
        case .luminanceRange(let value): return .luminanceRange(value.canonicalClamped())
        case .colorRange(let value): return .colorRange(value.canonicalClamped())
        case .lowSatProtect(let value): return .lowSatProtect(value.canonicalClamped())
        }
    }
}

public struct LocalMaskComponent: Equatable, Hashable, Codable, Sendable {
    public var id: String
    public var op: LocalMaskBooleanOp
    public var enabled: Bool
    public var inverted: Bool
    public var opacity: Double
    public var payload: LocalMaskComponentPayload

    public init(
        id: String = "",
        op: LocalMaskBooleanOp = .add,
        enabled: Bool = true,
        inverted: Bool = false,
        opacity: Double = 100.0,
        payload: LocalMaskComponentPayload = .linear(.init())
    ) {
        self.id = id
        self.op = op
        self.enabled = enabled
        self.inverted = inverted
        self.opacity = opacity
        self.payload = payload
    }

    public var kind: LocalMaskComponentKind { payload.kind }
    public var brushPointCount: Int { payload.brushPointCount }

    public var linear: LocalMaskLinear {
        get { if case .linear(let v) = payload { return v }; return .init() }
        set { payload = .linear(newValue) }
    }

    public var radial: LocalMaskRadial {
        get { if case .radial(let v) = payload { return v }; return .init() }
        set { payload = .radial(newValue) }
    }

    public var brush: LocalMaskBrush {
        get { if case .brush(let v) = payload { return v }; return .init() }
        set { payload = .brush(newValue) }
    }

    public var luminanceRange: LocalMaskLuminanceRange {
        get { if case .luminanceRange(let v) = payload { return v }; return .init() }
        set { payload = .luminanceRange(newValue) }
    }

    public var colorRange: LocalMaskColorRange {
        get { if case .colorRange(let v) = payload { return v }; return .init() }
        set { payload = .colorRange(newValue) }
    }

    public var lowSatProtect: LocalMaskLowSatProtect {
        get { if case .lowSatProtect(let v) = payload { return v }; return .init() }
        set { payload = .lowSatProtect(newValue) }
    }

    public var isValid: Bool {
        LocalEditLabelValidation.isValidUTF8(id, maxBytes: LocalMaskLimits.maxIDBytes)
            && LocalEditLabelValidation.inRange(opacity, LocalMaskLimits.percentRange)
            && payload.isValid
    }

    public func canonicalClamped() -> Self {
        .init(
            id: LocalEditLabelValidation.clampedUTF8(id, maxBytes: LocalMaskLimits.maxIDBytes),
            op: op,
            enabled: enabled,
            inverted: inverted,
            opacity: LocalEditLabelValidation.clampedFinite(opacity, to: LocalMaskLimits.percentRange, fallback: 100.0),
            payload: payload.canonicalClamped()
        )
    }

    public enum CodingKeys: String, CodingKey {
        case id
        case kind
        case op
        case enabled
        case inverted
        case opacity
        case linear
        case radial
        case brush
        case luminanceRange = "luminance_range"
        case colorRange = "color_range"
        case lowSatProtect = "low_sat_protect"
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let kind = try container.decode(LocalMaskComponentKind.self, forKey: .kind)
        let variantKey: String
        switch kind {
        case .linearGradient: variantKey = "linear"
        case .radialGradient: variantKey = "radial"
        case .brush: variantKey = "brush"
        case .luminanceRange: variantKey = "luminance_range"
        case .colorRange: variantKey = "color_range"
        case .lowSatProtect: variantKey = "low_sat_protect"
        }
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["id", "kind", "op", "enabled", "inverted", "opacity", variantKey],
            keyType: CodingKeys.self
        )

        id = try container.decodeIfPresent(String.self, forKey: .id) ?? ""
        op = try container.decodeIfPresent(LocalMaskBooleanOp.self, forKey: .op) ?? .add
        enabled = try container.decodeIfPresent(Bool.self, forKey: .enabled) ?? true
        inverted = try container.decodeIfPresent(Bool.self, forKey: .inverted) ?? false
        opacity = try container.decodeIfPresent(Double.self, forKey: .opacity) ?? 100.0

        switch kind {
        case .linearGradient:
            payload = .linear(try container.decode(LocalMaskLinear.self, forKey: .linear))
        case .radialGradient:
            payload = .radial(try container.decode(LocalMaskRadial.self, forKey: .radial))
        case .brush:
            payload = .brush(try container.decode(LocalMaskBrush.self, forKey: .brush))
        case .luminanceRange:
            payload = .luminanceRange(try container.decode(LocalMaskLuminanceRange.self, forKey: .luminanceRange))
        case .colorRange:
            payload = .colorRange(try container.decode(LocalMaskColorRange.self, forKey: .colorRange))
        case .lowSatProtect:
            payload = .lowSatProtect(try container.decode(LocalMaskLowSatProtect.self, forKey: .lowSatProtect))
        }

        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid local mask component"))
        }
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        if !id.isEmpty {
            try container.encode(id, forKey: .id)
        }
        try container.encode(kind, forKey: .kind)
        try container.encode(op, forKey: .op)
        try container.encode(enabled, forKey: .enabled)
        try container.encode(inverted, forKey: .inverted)
        try container.encode(opacity, forKey: .opacity)
        switch payload {
        case .linear(let value):
            try container.encode(value, forKey: .linear)
        case .radial(let value):
            try container.encode(value, forKey: .radial)
        case .brush(let value):
            try container.encode(value, forKey: .brush)
        case .luminanceRange(let value):
            try container.encode(value, forKey: .luminanceRange)
        case .colorRange(let value):
            try container.encode(value, forKey: .colorRange)
        case .lowSatProtect(let value):
            try container.encode(value, forKey: .lowSatProtect)
        }
    }
}

public struct LocalMaskAdjustments: Equatable, Hashable, Codable {
    public var exposureEv: Double
    public var contrast: Double
    public var highlights: Double
    public var shadows: Double
    public var blackPoint: Double
    public var whitePoint: Double
    public var temperature: Double
    public var tint: Double
    public var toneCurve: ToneCurveShape
    public var saturation: Double
    public var hueShift: Double
    public var texture: Double
    public var clarity: Double
    public var dehaze: Double
    public var sharpening: Double
    public var denoise: Double

    public init(
        exposureEv: Double = 0.0,
        contrast: Double = 0.0,
        highlights: Double = 0.0,
        shadows: Double = 0.0,
        blackPoint: Double = 0.0,
        whitePoint: Double = 0.0,
        temperature: Double = 0.0,
        tint: Double = 0.0,
        toneCurve: ToneCurveShape = .init(),
        saturation: Double = 0.0,
        hueShift: Double = 0.0,
        texture: Double = 0.0,
        clarity: Double = 0.0,
        dehaze: Double = 0.0,
        sharpening: Double = 0.0,
        denoise: Double = 0.0
    ) {
        self.exposureEv = exposureEv
        self.contrast = contrast
        self.highlights = highlights
        self.shadows = shadows
        self.blackPoint = blackPoint
        self.whitePoint = whitePoint
        self.temperature = temperature
        self.tint = tint
        self.toneCurve = toneCurve
        self.saturation = saturation
        self.hueShift = hueShift
        self.texture = texture
        self.clarity = clarity
        self.dehaze = dehaze
        self.sharpening = sharpening
        self.denoise = denoise
    }

    public var isDefault: Bool {
        self == Self()
    }

    public var isActive: Bool {
        exposureEv != 0.0 || contrast != 0.0 || highlights != 0.0 || shadows != 0.0
            || blackPoint != 0.0 || whitePoint != 0.0 || temperature != 0.0 || tint != 0.0
            || saturation != 0.0 || hueShift != 0.0 || texture != 0.0 || clarity != 0.0
            || dehaze != 0.0 || sharpening != 0.0 || denoise != 0.0
            || (toneCurve.mode == .custom && !toneCurve.isIdentity)
    }

    public var isValid: Bool {
        LocalEditLabelValidation.inRange(exposureEv, LocalMaskLimits.exposureEvRange)
            && LocalEditLabelValidation.inRange(contrast, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(highlights, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(shadows, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(blackPoint, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(whitePoint, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(temperature, LocalMaskLimits.whiteBalanceDeltaRange)
            && LocalEditLabelValidation.inRange(tint, LocalMaskLimits.whiteBalanceDeltaRange)
            && toneCurve.isValid
            && LocalEditLabelValidation.inRange(saturation, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(hueShift, LocalMaskLimits.hueShiftRange)
            && LocalEditLabelValidation.inRange(texture, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(clarity, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(dehaze, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(sharpening, LocalMaskLimits.signedUnitRange)
            && LocalEditLabelValidation.inRange(denoise, LocalMaskLimits.unitRange)
    }

    public func canonicalClamped() -> Self {
        let clampedCurve: ToneCurveShape
        if toneCurve.isValid {
            clampedCurve = toneCurve
        } else {
            clampedCurve = .init()
        }
        return .init(
            exposureEv: LocalEditLabelValidation.clampedFinite(exposureEv, to: LocalMaskLimits.exposureEvRange),
            contrast: LocalEditLabelValidation.clampedFinite(contrast, to: LocalMaskLimits.signedUnitRange),
            highlights: LocalEditLabelValidation.clampedFinite(highlights, to: LocalMaskLimits.signedUnitRange),
            shadows: LocalEditLabelValidation.clampedFinite(shadows, to: LocalMaskLimits.signedUnitRange),
            blackPoint: LocalEditLabelValidation.clampedFinite(blackPoint, to: LocalMaskLimits.signedUnitRange),
            whitePoint: LocalEditLabelValidation.clampedFinite(whitePoint, to: LocalMaskLimits.signedUnitRange),
            temperature: LocalEditLabelValidation.clampedFinite(temperature, to: LocalMaskLimits.whiteBalanceDeltaRange),
            tint: LocalEditLabelValidation.clampedFinite(tint, to: LocalMaskLimits.whiteBalanceDeltaRange),
            toneCurve: clampedCurve,
            saturation: LocalEditLabelValidation.clampedFinite(saturation, to: LocalMaskLimits.signedUnitRange),
            hueShift: LocalEditLabelValidation.clampedFinite(hueShift, to: LocalMaskLimits.hueShiftRange),
            texture: LocalEditLabelValidation.clampedFinite(texture, to: LocalMaskLimits.signedUnitRange),
            clarity: LocalEditLabelValidation.clampedFinite(clarity, to: LocalMaskLimits.signedUnitRange),
            dehaze: LocalEditLabelValidation.clampedFinite(dehaze, to: LocalMaskLimits.signedUnitRange),
            sharpening: LocalEditLabelValidation.clampedFinite(sharpening, to: LocalMaskLimits.signedUnitRange),
            denoise: LocalEditLabelValidation.clampedFinite(denoise, to: LocalMaskLimits.unitRange)
        )
    }

    public enum CodingKeys: String, CodingKey {
        case exposureEv = "exposure_ev"
        case contrast
        case highlights
        case shadows
        case blackPoint = "black_point"
        case whitePoint = "white_point"
        case temperature
        case tint
        case toneCurve = "tone_curve"
        case saturation
        case hueShift = "hue_shift"
        case texture
        case clarity
        case dehaze
        case sharpening
        case denoise
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: [
                "exposure_ev", "contrast", "highlights", "shadows", "black_point", "white_point",
                "temperature", "tint", "tone_curve", "saturation", "hue_shift",
                "texture", "clarity", "dehaze", "sharpening", "denoise"
            ],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        exposureEv = try container.decodeIfPresent(Double.self, forKey: .exposureEv) ?? 0.0
        contrast = try container.decodeIfPresent(Double.self, forKey: .contrast) ?? 0.0
        highlights = try container.decodeIfPresent(Double.self, forKey: .highlights) ?? 0.0
        shadows = try container.decodeIfPresent(Double.self, forKey: .shadows) ?? 0.0
        blackPoint = try container.decodeIfPresent(Double.self, forKey: .blackPoint) ?? 0.0
        whitePoint = try container.decodeIfPresent(Double.self, forKey: .whitePoint) ?? 0.0
        temperature = try container.decodeIfPresent(Double.self, forKey: .temperature) ?? 0.0
        tint = try container.decodeIfPresent(Double.self, forKey: .tint) ?? 0.0
        toneCurve = try container.decodeIfPresent(ToneCurveShape.self, forKey: .toneCurve) ?? .init()
        saturation = try container.decodeIfPresent(Double.self, forKey: .saturation) ?? 0.0
        hueShift = try container.decodeIfPresent(Double.self, forKey: .hueShift) ?? 0.0
        texture = try container.decodeIfPresent(Double.self, forKey: .texture) ?? 0.0
        clarity = try container.decodeIfPresent(Double.self, forKey: .clarity) ?? 0.0
        dehaze = try container.decodeIfPresent(Double.self, forKey: .dehaze) ?? 0.0
        sharpening = try container.decodeIfPresent(Double.self, forKey: .sharpening) ?? 0.0
        denoise = try container.decodeIfPresent(Double.self, forKey: .denoise) ?? 0.0
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid local mask adjustments"))
        }
    }
}

public struct LocalMaskLayer: Equatable, Hashable, Codable {
    public var id: String
    public var name: String
    public var enabled: Bool
    public var inverted: Bool
    public var amount: Double
    public var components: [LocalMaskComponent]
    public var adjustments: LocalMaskAdjustments

    public init(
        id: String = "",
        name: String = "",
        enabled: Bool = true,
        inverted: Bool = false,
        amount: Double = 100.0,
        components: [LocalMaskComponent] = [],
        adjustments: LocalMaskAdjustments = .init()
    ) {
        self.id = id
        self.name = name
        self.enabled = enabled
        self.inverted = inverted
        self.amount = amount
        self.components = components
        self.adjustments = adjustments
    }

    public var brushPointCount: Int {
        components.reduce(0) { $0 + $1.brushPointCount }
    }

    public var isMaskActive: Bool {
        guard enabled, amount > 0.0 else { return false }
        if inverted { return true }
        return components.contains { $0.enabled && $0.opacity > 0.0 }
    }

    public var isActive: Bool {
        isMaskActive && adjustments.isActive
    }

    public var isValid: Bool {
        guard LocalEditLabelValidation.isValidUTF8(id, maxBytes: LocalMaskLimits.maxIDBytes),
              LocalEditLabelValidation.isValidUTF8(name, maxBytes: LocalMaskLimits.maxNameBytes),
              LocalEditLabelValidation.inRange(amount, LocalMaskLimits.percentRange),
              components.count <= LocalMaskLimits.maxComponentsPerLayer,
              adjustments.isValid else {
            return false
        }
        var totalPoints = 0
        for comp in components {
            guard comp.isValid else { return false }
            let pts = comp.brushPointCount
            if pts > LocalMaskLimits.maxTotalBrushPoints - totalPoints {
                return false
            }
            totalPoints += pts
        }
        return true
    }

    public func canonicalClamped() -> Self {
        var remaining = LocalMaskLimits.maxTotalBrushPoints
        var clampedComponents: [LocalMaskComponent] = []
        clampedComponents.reserveCapacity(min(components.count, LocalMaskLimits.maxComponentsPerLayer))
        for raw in components.prefix(LocalMaskLimits.maxComponentsPerLayer) {
            var comp = raw.canonicalClamped()
            if case .brush(var brush) = comp.payload {
                var kept: [LocalMaskBrushStroke] = []
                for var stroke in brush.strokes {
                    guard !stroke.points.isEmpty, remaining > 0 else { continue }
                    if stroke.points.count > remaining {
                        stroke.points = Array(stroke.points.prefix(remaining))
                    }
                    remaining -= stroke.points.count
                    kept.append(stroke)
                }
                brush.strokes = kept
                comp.payload = .brush(brush)
            }
            clampedComponents.append(comp)
        }
        return .init(
            id: LocalEditLabelValidation.clampedUTF8(id, maxBytes: LocalMaskLimits.maxIDBytes),
            name: LocalEditLabelValidation.clampedUTF8(name, maxBytes: LocalMaskLimits.maxNameBytes),
            enabled: enabled,
            inverted: inverted,
            amount: LocalEditLabelValidation.clampedFinite(amount, to: LocalMaskLimits.percentRange, fallback: 100.0),
            components: clampedComponents,
            adjustments: adjustments.canonicalClamped()
        )
    }

    public enum CodingKeys: String, CodingKey {
        case id
        case name
        case enabled
        case inverted
        case amount
        case components
        case adjustments
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["id", "name", "enabled", "inverted", "amount", "components", "adjustments"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        id = try container.decodeIfPresent(String.self, forKey: .id) ?? ""
        name = try container.decodeIfPresent(String.self, forKey: .name) ?? ""
        enabled = try container.decodeIfPresent(Bool.self, forKey: .enabled) ?? true
        inverted = try container.decodeIfPresent(Bool.self, forKey: .inverted) ?? false
        amount = try container.decodeIfPresent(Double.self, forKey: .amount) ?? 100.0
        components = try container.decodeIfPresent([LocalMaskComponent].self, forKey: .components) ?? []
        adjustments = try container.decodeIfPresent(LocalMaskAdjustments.self, forKey: .adjustments) ?? .init()
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid local mask layer"))
        }
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        if !id.isEmpty {
            try container.encode(id, forKey: .id)
        }
        if !name.isEmpty {
            try container.encode(name, forKey: .name)
        }
        try container.encode(enabled, forKey: .enabled)
        try container.encode(inverted, forKey: .inverted)
        try container.encode(amount, forKey: .amount)
        try container.encode(components, forKey: .components)
        try container.encode(adjustments, forKey: .adjustments)
    }
}

public struct LocalMaskStackSettings: Equatable, Hashable, Codable {
    public var layers: [LocalMaskLayer]

    public init(layers: [LocalMaskLayer] = []) {
        self.layers = layers
    }

    public var isEmpty: Bool { layers.isEmpty }
    public var isDefault: Bool { layers.isEmpty }

    public var totalBrushPoints: Int {
        layers.reduce(0) { $0 + $1.brushPointCount }
    }

    public var isValid: Bool {
        guard layers.count <= LocalMaskLimits.maxLayers else { return false }
        var totalPoints = 0
        for layer in layers {
            guard layer.isValid else { return false }
            let pts = layer.brushPointCount
            if pts > LocalMaskLimits.maxTotalBrushPoints - totalPoints {
                return false
            }
            totalPoints += pts
        }
        return true
    }

    public func canonicalClamped() -> Self {
        var remaining = LocalMaskLimits.maxTotalBrushPoints
        var clampedLayers: [LocalMaskLayer] = []
        clampedLayers.reserveCapacity(min(layers.count, LocalMaskLimits.maxLayers))
        for raw in layers.prefix(LocalMaskLimits.maxLayers) {
            var layer = raw.canonicalClamped()
            for idx in layer.components.indices {
                if case .brush(var brush) = layer.components[idx].payload {
                    var kept: [LocalMaskBrushStroke] = []
                    for var stroke in brush.strokes {
                        guard !stroke.points.isEmpty, remaining > 0 else { continue }
                        if stroke.points.count > remaining {
                            stroke.points = Array(stroke.points.prefix(remaining))
                        }
                        remaining -= stroke.points.count
                        kept.append(stroke)
                    }
                    brush.strokes = kept
                    layer.components[idx].payload = .brush(brush)
                }
            }
            clampedLayers.append(layer)
        }
        return .init(layers: clampedLayers)
    }

    public enum CodingKeys: String, CodingKey {
        case layers
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(in: decoder, allowed: ["layers"], keyType: CodingKeys.self)
        let container = try decoder.container(keyedBy: CodingKeys.self)
        layers = try container.decode([LocalMaskLayer].self, forKey: .layers)
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid local mask stack"))
        }
    }
}
