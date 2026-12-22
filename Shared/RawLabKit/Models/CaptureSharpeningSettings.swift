import Foundation

public enum CaptureSharpeningRadiusMode: String, Codable, Hashable, Sendable, CaseIterable {
    case v4Legacy = "v4_legacy"
    case auto = "auto"
    case manual = "manual"
}

public enum CaptureSharpeningThresholdMode: String, Codable, Hashable, Sendable, CaseIterable {
    case auto = "auto"
    case manual = "manual"
}

public enum CaptureSharpeningAutoSource: UInt32, Codable, Hashable, Sendable {
    case none = 0
    case exifAndImage = 1
    case exifOnly = 2
    case imageOnly = 3
    case fallback = 4
}

public struct CaptureSharpeningReport: Equatable, Hashable, Sendable {
    public let requested: Bool
    public let eligible: Bool
    public let applied: Bool
    public let autoSource: CaptureSharpeningAutoSource
    public let noiseTiles: Int
    public let iterations: Int
    public let clippedPixels: UInt64
    public let appliedSigma: Double
    public let estimatedAutoSigma: Double
    public let diffractionSigma: Double
    public let imageSigma: Double
    public let pixelPitchUm: Double
    public let aperture: Double
    public let cornerBoost: Double
    public let meanMask: Double

    public init(
        requested: Bool = false,
        eligible: Bool = false,
        applied: Bool = false,
        autoSource: CaptureSharpeningAutoSource = .none,
        noiseTiles: Int = 0,
        iterations: Int = 0,
        clippedPixels: UInt64 = 0,
        appliedSigma: Double = 0,
        estimatedAutoSigma: Double = 0,
        diffractionSigma: Double = 0,
        imageSigma: Double = 0,
        pixelPitchUm: Double = 0,
        aperture: Double = 0,
        cornerBoost: Double = 0,
        meanMask: Double = 0
    ) {
        self.requested = requested
        self.eligible = eligible
        self.applied = applied
        self.autoSource = autoSource
        self.noiseTiles = noiseTiles
        self.iterations = iterations
        self.clippedPixels = clippedPixels
        self.appliedSigma = appliedSigma
        self.estimatedAutoSigma = estimatedAutoSigma
        self.diffractionSigma = diffractionSigma
        self.imageSigma = imageSigma
        self.pixelPitchUm = pixelPitchUm
        self.aperture = aperture
        self.cornerBoost = cornerBoost
        self.meanMask = meanMask
    }
}

public struct CaptureSharpeningSettings: Codable, Hashable, Sendable {
    public static let radiusRange: ClosedRange<Double> = 0.40...1.50
    public static let thresholdRange: ClosedRange<Double> = 0.0...100.0
    public static let iterationsRange: ClosedRange<Int> = 1...10
    public static let cornerBoostRange: ClosedRange<Double> = 0.0...0.50

    public static let defaultRadius: Double = 0.80
    public static let defaultThreshold: Double = 50.0
    public static let defaultIterations: Int = 3
    public static let defaultCornerBoost: Double = 0.0

    public static let flagPresent: UInt32 = 1 << 0
    public static let flagEnabled: UInt32 = 1 << 1
    public static let flagRadiusAuto: UInt32 = 1 << 2
    public static let flagRadiusManual: UInt32 = 1 << 3
    public static let flagThresholdManual: UInt32 = 1 << 4
    public static let flagAntiRinging: UInt32 = 1 << 5

    public var enabled: Bool
    public var radiusMode: CaptureSharpeningRadiusMode
    public var radius: Double
    public var thresholdMode: CaptureSharpeningThresholdMode
    public var threshold: Double
    public var iterations: Int
    public var antiRinging: Bool
    public var cornerBoost: Double

    public init(
        enabled: Bool = true,
        radiusMode: CaptureSharpeningRadiusMode = .v4Legacy,
        radius: Double = 0.80,
        thresholdMode: CaptureSharpeningThresholdMode = .auto,
        threshold: Double = 50.0,
        iterations: Int = 3,
        antiRinging: Bool = true,
        cornerBoost: Double = 0.0
    ) {
        self.enabled = enabled
        self.radiusMode = radiusMode
        self.radius = radius == 0 ? 0 : radius
        self.thresholdMode = thresholdMode
        self.threshold = threshold == 0 ? 0 : threshold
        self.iterations = iterations
        self.antiRinging = antiRinging
        self.cornerBoost = cornerBoost == 0 ? 0 : cornerBoost
    }

    public static let v4LegacyDefault = CaptureSharpeningSettings()
    public static let v4LegacyOff = CaptureSharpeningSettings(enabled: false)

    public var isValid: Bool {
        radius.isFinite && Self.radiusRange.contains(radius)
            && threshold.isFinite && Self.thresholdRange.contains(threshold)
            && Self.iterationsRange.contains(iterations)
            && cornerBoost.isFinite && Self.cornerBoostRange.contains(cornerBoost)
    }

    private var hasLegacyV4Parameters: Bool {
        radiusMode == .v4Legacy
            && abs(radius - Self.defaultRadius) <= 1e-5
            && thresholdMode == .auto
            && abs(threshold - Self.defaultThreshold) <= 1e-5
            && iterations == Self.defaultIterations
            && antiRinging
            && abs(cornerBoost) <= 1e-6
    }

    public var isLegacyV4Default: Bool {
        enabled && hasLegacyV4Parameters
    }

    public var isLegacyV4SimpleOff: Bool {
        !enabled && hasLegacyV4Parameters
    }

    public var hasFineAdjustmentsModified: Bool {
        iterations != Self.defaultIterations || !antiRinging || cornerBoost > 1e-4
    }

    public func normalized(forProcessingVersion version: Int) -> CaptureSharpeningSettings {
        version == 4 ? self : .v4LegacyDefault
    }

    /// Matches `encodeCaptureSharpeningFlags` in `lutools/src/domain/recipe/capture_sharpening_recipe.cpp`.
    public var flagBitmask: UInt32 {
        var flags = Self.flagPresent
        if enabled { flags |= Self.flagEnabled }
        switch radiusMode {
        case .v4Legacy: break
        case .auto: flags |= Self.flagRadiusAuto
        case .manual: flags |= Self.flagRadiusManual
        }
        if thresholdMode == .manual { flags |= Self.flagThresholdManual }
        if antiRinging { flags |= Self.flagAntiRinging }
        return flags
    }

    private enum CodingKeys: String, CodingKey {
        case enabled, radiusMode, radius, thresholdMode, threshold, iterations, antiRinging, cornerBoost
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let enabled = try c.decodeIfPresent(Bool.self, forKey: .enabled) ?? true
        let radiusMode = try c.decodeIfPresent(CaptureSharpeningRadiusMode.self, forKey: .radiusMode) ?? .v4Legacy
        let radius = try c.decodeIfPresent(Double.self, forKey: .radius) ?? Self.defaultRadius
        let thresholdMode = try c.decodeIfPresent(CaptureSharpeningThresholdMode.self, forKey: .thresholdMode) ?? .auto
        let threshold = try c.decodeIfPresent(Double.self, forKey: .threshold) ?? Self.defaultThreshold
        let iterations = try c.decodeIfPresent(Int.self, forKey: .iterations) ?? Self.defaultIterations
        let antiRinging = try c.decodeIfPresent(Bool.self, forKey: .antiRinging) ?? true
        let cornerBoost = try c.decodeIfPresent(Double.self, forKey: .cornerBoost) ?? Self.defaultCornerBoost
        let parsed = CaptureSharpeningSettings(
            enabled: enabled,
            radiusMode: radiusMode,
            radius: radius,
            thresholdMode: thresholdMode,
            threshold: threshold,
            iterations: iterations,
            antiRinging: antiRinging,
            cornerBoost: cornerBoost
        )
        guard parsed.isValid else {
            throw DecodingError.dataCorrupted(.init(
                codingPath: decoder.codingPath,
                debugDescription: "Invalid CaptureSharpeningSettings parameters"
            ))
        }
        self = parsed
    }

    public func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(enabled, forKey: .enabled)
        try c.encode(radiusMode, forKey: .radiusMode)
        try c.encode(radius == 0 ? 0 : radius, forKey: .radius)
        try c.encode(thresholdMode, forKey: .thresholdMode)
        try c.encode(threshold == 0 ? 0 : threshold, forKey: .threshold)
        try c.encode(iterations, forKey: .iterations)
        try c.encode(antiRinging, forKey: .antiRinging)
        try c.encode(cornerBoost == 0 ? 0 : cornerBoost, forKey: .cornerBoost)
    }

    internal static func resolveDecoded<K: CodingKey>(
        processingVersion: Int,
        storedRawDetail: Bool?,
        storedSettings: CaptureSharpeningSettings?,
        container: KeyedDecodingContainer<K>,
        key: K
    ) throws -> CaptureSharpeningSettings {
        guard processingVersion == 4 else { return .v4LegacyDefault }
        if let settings = storedSettings {
            if let rawDetail = storedRawDetail, rawDetail != settings.enabled {
                throw DecodingError.dataCorruptedError(
                    forKey: key,
                    in: container,
                    debugDescription: "rawDetail conflicts with captureSharpening.enabled"
                )
            }
            return settings
        }
        return storedRawDetail == false ? .v4LegacyOff : .v4LegacyDefault
    }
}

public enum CaptureSharpeningDefaultRadiusMode: String, Codable, Hashable, Sendable, CaseIterable {
    case auto = "auto"
    case fixed = "fixed"
}

public struct CaptureSharpeningDefaults: Equatable, Hashable, Sendable {
    public static let enabledPreferenceKey = "rawlab.defaultCaptureSharpeningEnabled"
    public static let radiusModePreferenceKey = "rawlab.defaultCaptureSharpeningRadiusMode"
    public static let radiusPxPreferenceKey = "rawlab.defaultCaptureSharpeningRadiusPx"

    public var enabled: Bool
    public var radiusMode: CaptureSharpeningDefaultRadiusMode
    public var fixedRadiusPx: Double

    public init(
        enabled: Bool = true,
        radiusMode: CaptureSharpeningDefaultRadiusMode = .auto,
        fixedRadiusPx: Double = 0.80
    ) {
        self.enabled = enabled
        self.radiusMode = radiusMode
        self.fixedRadiusPx = Self.clampedRadius(fixedRadiusPx)
    }

    public static let factoryDefault = CaptureSharpeningDefaults()

    public static func clampedRadius(_ value: Double) -> Double {
        guard value.isFinite else { return CaptureSharpeningSettings.defaultRadius }
        return min(
            CaptureSharpeningSettings.radiusRange.upperBound,
            max(CaptureSharpeningSettings.radiusRange.lowerBound, value)
        )
    }

    public static func load(from defaults: UserDefaults = .standard) -> CaptureSharpeningDefaults {
        let enabled = defaults.object(forKey: enabledPreferenceKey) != nil
            ? defaults.bool(forKey: enabledPreferenceKey)
            : true
        let radiusMode = defaults.string(forKey: radiusModePreferenceKey)
            .flatMap(CaptureSharpeningDefaultRadiusMode.init(rawValue:)) ?? .auto
        let rawRadius: Double
        if defaults.object(forKey: radiusPxPreferenceKey) != nil {
            rawRadius = defaults.double(forKey: radiusPxPreferenceKey)
        } else {
            rawRadius = CaptureSharpeningSettings.defaultRadius
        }
        return CaptureSharpeningDefaults(
            enabled: enabled,
            radiusMode: radiusMode,
            fixedRadiusPx: clampedRadius(rawRadius)
        )
    }

    public func save(to defaults: UserDefaults = .standard) {
        defaults.set(enabled, forKey: Self.enabledPreferenceKey)
        defaults.set(radiusMode.rawValue, forKey: Self.radiusModePreferenceKey)
        defaults.set(Self.clampedRadius(fixedRadiusPx), forKey: Self.radiusPxPreferenceKey)
    }

    public var initialSettings: CaptureSharpeningSettings {
        let clamped = Self.clampedRadius(fixedRadiusPx)
        switch radiusMode {
        case .auto:
            return CaptureSharpeningSettings(
                enabled: enabled,
                radiusMode: .auto,
                radius: clamped
            )
        case .fixed:
            if abs(clamped - CaptureSharpeningSettings.defaultRadius) < 1e-4 {
                return CaptureSharpeningSettings(
                    enabled: enabled,
                    radiusMode: .v4Legacy,
                    radius: CaptureSharpeningSettings.defaultRadius
                )
            }
            return CaptureSharpeningSettings(
                enabled: enabled,
                radiusMode: .manual,
                radius: clamped
            )
        }
    }
}
