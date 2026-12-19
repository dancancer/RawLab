import Foundation

public enum SpotHealLimits {
    public static let maxItems = 128
    public static let maxPointsPerStroke = 256
    public static let maxTotalPoints = 8192
    public static let maxIDBytes = 64

    public static let unitCoordRange: ClosedRange<Double> = 0.0...1.0
    public static let radiusRange: ClosedRange<Double> = 0.0005...0.25
    public static let percentRange: ClosedRange<Double> = 0.0...100.0
}

public enum SpotHealMode: String, Codable, CaseIterable, Hashable, Sendable {
    case heal
    case clone
}

public enum SpotHealShape: String, Codable, CaseIterable, Hashable, Sendable {
    case circle
    case stroke
}

public enum SpotHealSourceMode: String, Codable, CaseIterable, Hashable, Sendable {
    case auto
    case manual
}

public struct SpotHealPoint: Equatable, Hashable, Codable, Sendable {
    public var x: Double
    public var y: Double

    public init(x: Double = 0.5, y: Double = 0.5) {
        self.x = x
        self.y = y
    }

    public var isValid: Bool {
        LocalEditLabelValidation.inRange(x, SpotHealLimits.unitCoordRange)
            && LocalEditLabelValidation.inRange(y, SpotHealLimits.unitCoordRange)
    }

    public func clamped() -> Self {
        .init(
            x: LocalEditLabelValidation.clampedFinite(x, to: SpotHealLimits.unitCoordRange, fallback: 0.5),
            y: LocalEditLabelValidation.clampedFinite(y, to: SpotHealLimits.unitCoordRange, fallback: 0.5)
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
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Spot heal point out of [0, 1]^2"))
        }
    }
}

public struct SpotHealItem: Equatable, Hashable, Codable, Sendable {
    public var id: String
    public var mode: SpotHealMode
    public var shape: SpotHealShape
    public var sourceMode: SpotHealSourceMode
    public var enabled: Bool
    public var radius: Double
    public var feather: Double
    public var opacity: Double
    public var target: SpotHealPoint
    public var source: SpotHealPoint
    public var points: [SpotHealPoint]

    public init(
        id: String = "",
        mode: SpotHealMode = .heal,
        shape: SpotHealShape = .circle,
        sourceMode: SpotHealSourceMode = .auto,
        enabled: Bool = true,
        radius: Double = 0.01,
        feather: Double = 50.0,
        opacity: Double = 100.0,
        target: SpotHealPoint = .init(x: 0.5, y: 0.5),
        source: SpotHealPoint = .init(x: 0.5, y: 0.5),
        points: [SpotHealPoint] = []
    ) {
        self.id = id
        self.mode = mode
        self.shape = shape
        self.sourceMode = sourceMode
        self.enabled = enabled
        self.radius = radius
        self.feather = feather
        self.opacity = opacity
        self.target = target
        self.source = source
        self.points = points
    }

    public var isActive: Bool {
        enabled && opacity > 0.0
    }

    public var isValid: Bool {
        guard LocalEditLabelValidation.isValidUTF8(id, maxBytes: SpotHealLimits.maxIDBytes),
              LocalEditLabelValidation.inRange(radius, SpotHealLimits.radiusRange),
              LocalEditLabelValidation.inRange(feather, SpotHealLimits.percentRange),
              LocalEditLabelValidation.inRange(opacity, SpotHealLimits.percentRange),
              target.isValid else {
            return false
        }
        guard source.isValid else { return false }
        switch shape {
        case .circle:
            return points.isEmpty
        case .stroke:
            return (2...SpotHealLimits.maxPointsPerStroke).contains(points.count)
                && points.allSatisfy(\.isValid)
        }
    }

    public func canonicalClamped() -> Self {
        let clampedShape: SpotHealShape
        let clampedPoints: [SpotHealPoint]
        if shape == .stroke {
            let trimmed = Array(points.prefix(SpotHealLimits.maxPointsPerStroke)).map { $0.clamped() }
            if trimmed.count >= 2 {
                clampedShape = .stroke
                clampedPoints = trimmed
            } else {
                clampedShape = .circle
                clampedPoints = []
            }
        } else {
            clampedShape = .circle
            clampedPoints = []
        }
        return .init(
            id: LocalEditLabelValidation.clampedUTF8(id, maxBytes: SpotHealLimits.maxIDBytes),
            mode: mode,
            shape: clampedShape,
            sourceMode: sourceMode,
            enabled: enabled,
            radius: LocalEditLabelValidation.clampedFinite(radius, to: SpotHealLimits.radiusRange, fallback: 0.01),
            feather: LocalEditLabelValidation.clampedFinite(feather, to: SpotHealLimits.percentRange, fallback: 50.0),
            opacity: LocalEditLabelValidation.clampedFinite(opacity, to: SpotHealLimits.percentRange, fallback: 100.0),
            target: target.clamped(),
            source: sourceMode == .manual ? source.clamped() : .init(x: 0.5, y: 0.5),
            points: clampedPoints
        )
    }

    public enum CodingKeys: String, CodingKey {
        case id
        case mode
        case shape
        case sourceMode = "source_mode"
        case enabled
        case radius
        case feather
        case opacity
        case target
        case source
        case points
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(
            in: decoder,
            allowed: ["id", "mode", "shape", "source_mode", "enabled", "radius", "feather", "opacity", "target", "source", "points"],
            keyType: CodingKeys.self
        )
        let container = try decoder.container(keyedBy: CodingKeys.self)
        id = try container.decodeIfPresent(String.self, forKey: .id) ?? ""
        mode = try container.decode(SpotHealMode.self, forKey: .mode)
        shape = try container.decode(SpotHealShape.self, forKey: .shape)
        sourceMode = try container.decode(SpotHealSourceMode.self, forKey: .sourceMode)
        enabled = try container.decodeIfPresent(Bool.self, forKey: .enabled) ?? true
        radius = try container.decode(Double.self, forKey: .radius)
        feather = try container.decodeIfPresent(Double.self, forKey: .feather) ?? 50.0
        opacity = try container.decodeIfPresent(Double.self, forKey: .opacity) ?? 100.0
        target = try container.decode(SpotHealPoint.self, forKey: .target)

        if sourceMode == .manual {
            guard let decodedSource = try container.decodeIfPresent(SpotHealPoint.self, forKey: .source) else {
                throw DecodingError.dataCorruptedError(
                    forKey: .source,
                    in: container,
                    debugDescription: "spot_heal item requires source when source_mode is manual"
                )
            }
            source = decodedSource
        } else {
            if container.contains(.source), try !container.decodeNil(forKey: .source) {
                throw DecodingError.dataCorruptedError(
                    forKey: .source,
                    in: container,
                    debugDescription: "spot_heal source requires source_mode=manual"
                )
            }
            source = .init(x: 0.5, y: 0.5)
        }

        if shape == .stroke {
            guard let decodedPoints = try container.decodeIfPresent([SpotHealPoint].self, forKey: .points) else {
                throw DecodingError.dataCorruptedError(
                    forKey: .points,
                    in: container,
                    debugDescription: "spot_heal item requires points when shape is stroke"
                )
            }
            points = decodedPoints
        } else {
            if container.contains(.points), try !container.decodeNil(forKey: .points) {
                throw DecodingError.dataCorruptedError(
                    forKey: .points,
                    in: container,
                    debugDescription: "spot_heal points requires shape=stroke"
                )
            }
            points = []
        }

        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid spot heal item"))
        }
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        if !id.isEmpty {
            try container.encode(id, forKey: .id)
        }
        try container.encode(mode, forKey: .mode)
        try container.encode(shape, forKey: .shape)
        try container.encode(sourceMode, forKey: .sourceMode)
        try container.encode(enabled, forKey: .enabled)
        try container.encode(radius, forKey: .radius)
        try container.encode(feather, forKey: .feather)
        try container.encode(opacity, forKey: .opacity)
        try container.encode(target, forKey: .target)
        if sourceMode == .manual {
            try container.encode(source, forKey: .source)
        }
        if shape == .stroke {
            try container.encode(points, forKey: .points)
        }
    }
}

public struct SpotHealSettings: Equatable, Hashable, Codable, Sendable {
    public var items: [SpotHealItem]

    public init(items: [SpotHealItem] = []) {
        self.items = items
    }

    public var isEmpty: Bool { items.isEmpty }
    public var isDefault: Bool { items.isEmpty }

    public var totalStrokePoints: Int {
        items.reduce(0) { $0 + ($1.shape == .stroke ? $1.points.count : 0) }
    }

    public var isValid: Bool {
        guard items.count <= SpotHealLimits.maxItems else { return false }
        var totalPoints = 0
        for item in items {
            guard item.isValid else { return false }
            let pts = item.shape == .stroke ? item.points.count : 0
            if pts > SpotHealLimits.maxTotalPoints - totalPoints {
                return false
            }
            totalPoints += pts
        }
        return true
    }

    public func canonicalClamped() -> Self {
        var remaining = SpotHealLimits.maxTotalPoints
        var clampedItems: [SpotHealItem] = []
        clampedItems.reserveCapacity(min(items.count, SpotHealLimits.maxItems))
        for raw in items.prefix(SpotHealLimits.maxItems) {
            var item = raw.canonicalClamped()
            if item.shape == .stroke {
                if remaining < 2 {
                    continue
                }
                if item.points.count > remaining {
                    item.points = Array(item.points.prefix(remaining))
                }
                remaining -= item.points.count
            }
            clampedItems.append(item)
        }
        return .init(items: clampedItems)
    }

    public enum CodingKeys: String, CodingKey {
        case items
    }

    public init(from decoder: Decoder) throws {
        try LocalEditLabelValidation.validateKnownKeys(in: decoder, allowed: ["items"], keyType: CodingKeys.self)
        let container = try decoder.container(keyedBy: CodingKeys.self)
        items = try container.decode([SpotHealItem].self, forKey: .items)
        guard isValid else {
            throw DecodingError.dataCorrupted(.init(codingPath: decoder.codingPath, debugDescription: "Invalid spot heal settings"))
        }
    }
}
