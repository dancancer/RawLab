import Foundation

public enum OpticalDiffusionEdgeMode: String, CaseIterable, Identifiable, Codable, Hashable, Sendable {
    case mirrored = "mirrored"
    case repeated = "repeated"
    case vignette = "vignette"
    public var id: String { rawValue }
}

public struct OpticalDiffusionHighlightRecovery: Codable, Equatable, Hashable, Sendable {
    public static let radiusRange: ClosedRange<Double> = 1.0...32.0
    public static let saturationRange: ClosedRange<Double> = 0.0...3.0
    public static let clipStartRange: ClosedRange<Double> = 0.5...8.0

    public var enabled: Bool = false
    public var radius: Double = 8.0
    public var saturation: Double = 2.0
    public var clipStart: Double = 0.95

    public init(enabled: Bool = false, radius: Double = 8.0, saturation: Double = 2.0, clipStart: Double = 0.95) {
        self.enabled = enabled
        self.radius = radius
        self.saturation = saturation
        self.clipStart = clipStart
    }

    public var isDefault: Bool { self == Self() }
    public var isValid: Bool {
        radius.isFinite && Self.radiusRange.contains(radius)
            && saturation.isFinite && Self.saturationRange.contains(saturation)
            && clipStart.isFinite && Self.clipStartRange.contains(clipStart)
    }

    enum CodingKeys: String, CodingKey {
        case enabled, radius, saturation
        case clipStart = "clip_start"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let enabled = try c.decodeIfPresent(Bool.self, forKey: .enabled) ?? false
        let radius = try c.decodeIfPresent(Double.self, forKey: .radius) ?? 8.0
        let saturation = try c.decodeIfPresent(Double.self, forKey: .saturation) ?? 2.0
        let clipStart = try c.decodeIfPresent(Double.self, forKey: .clipStart) ?? 0.95
        let candidate = Self(enabled: enabled, radius: radius, saturation: saturation, clipStart: clipStart)
        guard candidate.isValid else {
            throw DecodingError.dataCorruptedError(forKey: .radius, in: c, debugDescription: "Invalid optical diffusion highlight recovery")
        }
        self = candidate
    }
}

public struct OpticalDiffusionSettings: Codable, Equatable, Hashable, Sendable {
    public static let intensityRange: ClosedRange<Double> = 0.0...3.0
    public static let focalRange: ClosedRange<Double> = 12.0...300.0
    public static let edgeGainRange: ClosedRange<Double> = 0.0...3.0
    public static let highlightBoostRange: ClosedRange<Double> = 0.0...4.0

    public var enabled: Bool = false
    public var family: String = "Shadow-Retaining Mist"
    public var preset: String = "Light 1/4"
    public var intensity: Double = 1.0
    public var focalMm: Double? = nil
    public var edgeMode: OpticalDiffusionEdgeMode = .mirrored
    public var edgeGain: Double = 1.0
    public var highlightBoostEV: Double = 0.0
    public var highlightRecovery: OpticalDiffusionHighlightRecovery = .init()

    public init(
        enabled: Bool = false,
        family: String = "Shadow-Retaining Mist",
        preset: String = "Light 1/4",
        intensity: Double = 1.0,
        focalMm: Double? = nil,
        edgeMode: OpticalDiffusionEdgeMode = .mirrored,
        edgeGain: Double = 1.0,
        highlightBoostEV: Double = 0.0,
        highlightRecovery: OpticalDiffusionHighlightRecovery = .init()
    ) {
        self.enabled = enabled
        self.family = family
        self.preset = preset
        self.intensity = intensity == 0 ? 0 : intensity
        self.focalMm = focalMm
        self.edgeMode = edgeMode
        self.edgeGain = edgeGain == 0 ? 0 : edgeGain
        self.highlightBoostEV = highlightBoostEV == 0 ? 0 : highlightBoostEV
        self.highlightRecovery = highlightRecovery
    }

    public var isDefault: Bool { self == Self() }
    public var isActive: Bool { enabled && intensity > 1e-5 }
    public func scaled(by strength: Double) -> OpticalDiffusionSettings {
        guard enabled else { return self }
        let s = min(max(strength.isFinite ? strength : 1.0, 0.0), 2.0)
        if s == 1.0 { return self }
        var copy = self
        if s == 0.0 {
            copy.enabled = false
            copy.intensity = 0.0
            return copy
        }
        let scaled = min(Self.intensityRange.upperBound, max(Self.intensityRange.lowerBound, intensity * s))
        copy.intensity = scaled == 0 ? 0 : scaled
        return copy
    }
    public var isValid: Bool {
        !family.isEmpty && !preset.isEmpty
            && intensity.isFinite && Self.intensityRange.contains(intensity)
            && (focalMm.map { $0.isFinite && Self.focalRange.contains($0) } ?? true)
            && edgeGain.isFinite && Self.edgeGainRange.contains(edgeGain)
            && highlightBoostEV.isFinite && Self.highlightBoostRange.contains(highlightBoostEV)
            && highlightRecovery.isValid
    }

    enum CodingKeys: String, CodingKey {
        case enabled, family, preset, intensity
        case focalMm = "focal_mm"
        case edgeMode = "edge_mode"
        case edgeGain = "edge_gain"
        case highlightBoostEV = "highlight_boost_ev"
        case highlightRecovery = "highlight_recovery"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let candidate = Self(
            enabled: try c.decodeIfPresent(Bool.self, forKey: .enabled) ?? false,
            family: try c.decodeIfPresent(String.self, forKey: .family) ?? "Shadow-Retaining Mist",
            preset: try c.decodeIfPresent(String.self, forKey: .preset) ?? "Light 1/4",
            intensity: try c.decodeIfPresent(Double.self, forKey: .intensity) ?? 1.0,
            focalMm: try c.decodeIfPresent(Double.self, forKey: .focalMm),
            edgeMode: try c.decodeIfPresent(OpticalDiffusionEdgeMode.self, forKey: .edgeMode) ?? .mirrored,
            edgeGain: try c.decodeIfPresent(Double.self, forKey: .edgeGain) ?? 1.0,
            highlightBoostEV: try c.decodeIfPresent(Double.self, forKey: .highlightBoostEV) ?? 0.0,
            highlightRecovery: try c.decodeIfPresent(OpticalDiffusionHighlightRecovery.self, forKey: .highlightRecovery) ?? .init()
        )
        guard candidate.isValid else {
            throw DecodingError.dataCorruptedError(forKey: .intensity, in: c, debugDescription: "Invalid optical diffusion settings")
        }
        self = candidate
    }
}

public enum AnalogFilmFormat: String, CaseIterable, Identifiable, Codable, Hashable, Sendable {
    case f8mm = "8mm"
    case f16mm = "16mm"
    case f35mm = "35mm"
    case f135 = "135"
    case f120 = "120"
    case f645 = "645"
    case f65mm = "65mm"
    case f6x7 = "6x7"
    case f4x5 = "4x5"

    /// Primary five formats shown in segmented controls; extended v21 formats remain decodable and preserved.
    public static let uiCases: [AnalogFilmFormat] = [.f8mm, .f16mm, .f35mm, .f120, .f65mm]

    public var id: String { rawValue }
    public var label: String { rawValue }
}

public struct AnalogHalationSettings: Codable, Equatable, Hashable, Sendable {
    public static let amountRange: ClosedRange<Double> = 0.0...2.5
    public static let thresholdRange: ClosedRange<Double> = -1.0...5.0
    public static let radiusScaleRange: ClosedRange<Double> = 0.25...4.0
    public static let amberRatioRange: ClosedRange<Double> = 0.0...1.0

    public var enabled: Bool = false
    public var amount: Double = 0.65
    public var thresholdEV: Double = 1.6
    public var radiusScale: Double = 1.0
    public var amberRatio: Double = 0.26

    public init(enabled: Bool = false, amount: Double = 0.65, thresholdEV: Double = 1.6, radiusScale: Double = 1.0, amberRatio: Double = 0.26) {
        self.enabled = enabled
        self.amount = amount == 0 ? 0 : amount
        self.thresholdEV = thresholdEV == 0 ? 0 : thresholdEV
        self.radiusScale = radiusScale
        self.amberRatio = amberRatio == 0 ? 0 : amberRatio
    }

    public var isDefault: Bool { self == Self() }
    public var isValid: Bool {
        amount.isFinite && Self.amountRange.contains(amount)
            && thresholdEV.isFinite && Self.thresholdRange.contains(thresholdEV)
            && radiusScale.isFinite && Self.radiusScaleRange.contains(radiusScale)
            && amberRatio.isFinite && Self.amberRatioRange.contains(amberRatio)
    }

    enum CodingKeys: String, CodingKey {
        case enabled, amount
        case thresholdEV = "threshold_ev"
        case radiusScale = "radius_scale"
        case amberRatio = "amber_ratio"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let candidate = Self(
            enabled: try c.decodeIfPresent(Bool.self, forKey: .enabled) ?? false,
            amount: try c.decodeIfPresent(Double.self, forKey: .amount) ?? 0.65,
            thresholdEV: try c.decodeIfPresent(Double.self, forKey: .thresholdEV) ?? 1.6,
            radiusScale: try c.decodeIfPresent(Double.self, forKey: .radiusScale) ?? 1.0,
            amberRatio: try c.decodeIfPresent(Double.self, forKey: .amberRatio) ?? 0.26
        )
        guard candidate.isValid else {
            throw DecodingError.dataCorruptedError(forKey: .amount, in: c, debugDescription: "Invalid analog halation settings")
        }
        self = candidate
    }
}

public struct AnalogGrainSettings: Codable, Equatable, Hashable, Sendable {
    public static let amountRange: ClosedRange<Double> = 0.0...2.5
    public static let isoRange: ClosedRange<Double> = 0.0...6400.0
    public static let manualIsoSliderRange: ClosedRange<Double> = 25.0...6400.0
    public static let chromaRange: ClosedRange<Double> = 0.0...1.0
    public static let exposureCouplingRange: ClosedRange<Double> = 0.0...2.0

    public var enabled: Bool = false
    public var amount: Double = 1.0
    public var isoOverride: Double? = nil
    public var chromaCoupling: Double? = nil
    public var exposureCoupling: Double = 1.0
    public var seed: UInt32? = nil

    public init(
        enabled: Bool = false,
        amount: Double = 1.0,
        isoOverride: Double? = nil,
        chromaCoupling: Double? = nil,
        exposureCoupling: Double = 1.0,
        seed: UInt32? = nil
    ) {
        self.enabled = enabled
        self.amount = amount == 0 ? 0 : amount
        self.isoOverride = isoOverride
        self.chromaCoupling = chromaCoupling
        self.exposureCoupling = exposureCoupling == 0 ? 0 : exposureCoupling
        self.seed = seed
    }

    public var isDefault: Bool {
        !enabled && amount == 1.0
            && (isoOverride == nil || isoOverride == 0.0)
            && chromaCoupling == nil
            && exposureCoupling == 1.0
            && seed == nil
    }
    public var isValid: Bool {
        amount.isFinite && Self.amountRange.contains(amount)
            && (isoOverride.map { $0.isFinite && Self.isoRange.contains($0) } ?? true)
            && (chromaCoupling.map { $0.isFinite && Self.chromaRange.contains($0) } ?? true)
            && exposureCoupling.isFinite && Self.exposureCouplingRange.contains(exposureCoupling)
    }

    enum CodingKeys: String, CodingKey {
        case enabled, amount
        case isoOverride = "iso"
        case chromaCoupling = "chroma_coupling"
        case exposureCoupling = "exposure_coupling"
        case seed
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let candidate = Self(
            enabled: try c.decodeIfPresent(Bool.self, forKey: .enabled) ?? false,
            amount: try c.decodeIfPresent(Double.self, forKey: .amount) ?? 1.0,
            isoOverride: try c.decodeIfPresent(Double.self, forKey: .isoOverride),
            chromaCoupling: try c.decodeIfPresent(Double.self, forKey: .chromaCoupling),
            exposureCoupling: try c.decodeIfPresent(Double.self, forKey: .exposureCoupling) ?? 1.0,
            seed: try c.decodeIfPresent(UInt32.self, forKey: .seed)
        )
        guard candidate.isValid else {
            throw DecodingError.dataCorruptedError(forKey: .amount, in: c, debugDescription: "Invalid analog grain settings")
        }
        self = candidate
    }
}

public struct AnalogLabSettings: Codable, Equatable, Hashable, Sendable {
    public static let componentRange: ClosedRange<Double> = -1.0...1.0

    public var vibrance: Double = 0.0
    public var density: Double = 0.0
    public var separation: Double = 0.0

    public init(vibrance: Double = 0.0, density: Double = 0.0, separation: Double = 0.0) {
        self.vibrance = vibrance == 0 ? 0 : vibrance
        self.density = density == 0 ? 0 : density
        self.separation = separation == 0 ? 0 : separation
    }

    public var isDefault: Bool { self == Self() }
    public var isActive: Bool { abs(vibrance) > 1e-4 || abs(density) > 1e-4 || abs(separation) > 1e-4 }
    public var isValid: Bool {
        [vibrance, density, separation].allSatisfy { $0.isFinite && Self.componentRange.contains($0) }
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let candidate = Self(
            vibrance: try c.decodeIfPresent(Double.self, forKey: .vibrance) ?? 0.0,
            density: try c.decodeIfPresent(Double.self, forKey: .density) ?? 0.0,
            separation: try c.decodeIfPresent(Double.self, forKey: .separation) ?? 0.0
        )
        guard candidate.isValid else {
            throw DecodingError.dataCorruptedError(forKey: .vibrance, in: c, debugDescription: "Invalid analog lab settings")
        }
        self = candidate
    }

    enum CodingKeys: String, CodingKey { case vibrance, density, separation }
}

public struct AnalogAcutanceSettings: Codable, Equatable, Hashable, Sendable {
    public static let amountRange: ClosedRange<Double> = 0.0...1.5
    public static let radiusRange: ClosedRange<Double> = 0.4...6.0
    public static let ringingRange: ClosedRange<Double> = 0.0...1.0

    public var enabled: Bool = false
    public var amount: Double = 0.25
    public var radius: Double = 1.5
    public var ringing: Double = 0.25

    public init(enabled: Bool = false, amount: Double = 0.25, radius: Double = 1.5, ringing: Double = 0.25) {
        self.enabled = enabled
        self.amount = amount == 0 ? 0 : amount
        self.radius = radius
        self.ringing = ringing == 0 ? 0 : ringing
    }

    public var isDefault: Bool { self == Self() }
    public var isActive: Bool { enabled && amount > 1e-4 }
    public var isValid: Bool {
        amount.isFinite && Self.amountRange.contains(amount)
            && radius.isFinite && Self.radiusRange.contains(radius)
            && ringing.isFinite && Self.ringingRange.contains(ringing)
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let candidate = Self(
            enabled: try c.decodeIfPresent(Bool.self, forKey: .enabled) ?? false,
            amount: try c.decodeIfPresent(Double.self, forKey: .amount) ?? 0.25,
            radius: try c.decodeIfPresent(Double.self, forKey: .radius) ?? 1.5,
            ringing: try c.decodeIfPresent(Double.self, forKey: .ringing) ?? 0.25
        )
        guard candidate.isValid else {
            throw DecodingError.dataCorruptedError(forKey: .amount, in: c, debugDescription: "Invalid analog acutance settings")
        }
        self = candidate
    }

    enum CodingKeys: String, CodingKey { case enabled, amount, radius, ringing }
}

public enum AnalogFilmOutputMode: String, Codable, Equatable, Hashable, CaseIterable, Sendable {
    case print
    case negativeScan = "negative_scan"
}

public enum AnalogScanAutoWbMode: String, Codable, Equatable, Hashable, CaseIterable, Sendable {
    case off
    case smallerCast = "smaller_cast"
}

public struct AnalogNegativeScanSettings: Codable, Equatable, Hashable, Sendable {
    public static let redNmRange: ClosedRange<Double> = 590.0...700.0
    public static let greenNmRange: ClosedRange<Double> = 500.0...590.0
    public static let blueNmRange: ClosedRange<Double> = 410.0...495.0
    public static let bandwidthNmRange: ClosedRange<Double> = 10.0...100.0
    public static let exposureEVRange: ClosedRange<Double> = -4.0...4.0
    public static let contrastRange: ClosedRange<Double> = 0.5...2.0
    public static let filterRange: ClosedRange<Double> = -1.0...1.0

    public var redNm: Double = 650.0
    public var greenNm: Double = 545.0
    public var blueNm: Double = 450.0
    public var bandwidthNm: Double = 40.0
    public var autoWb: AnalogScanAutoWbMode = .off
    public var exposureEV: Double = 0.0
    public var contrast: Double = 1.0
    public var cyan: Double = 0.0
    public var magenta: Double = 0.0
    public var yellow: Double = 0.0

    public init(
        redNm: Double = 650.0,
        greenNm: Double = 545.0,
        blueNm: Double = 450.0,
        bandwidthNm: Double = 40.0,
        autoWb: AnalogScanAutoWbMode = .off,
        exposureEV: Double = 0.0,
        contrast: Double = 1.0,
        cyan: Double = 0.0,
        magenta: Double = 0.0,
        yellow: Double = 0.0
    ) {
        self.redNm = redNm
        self.greenNm = greenNm
        self.blueNm = blueNm
        self.bandwidthNm = bandwidthNm
        self.autoWb = autoWb
        self.exposureEV = exposureEV == 0 ? 0 : exposureEV
        self.contrast = contrast
        self.cyan = cyan == 0 ? 0 : cyan
        self.magenta = magenta == 0 ? 0 : magenta
        self.yellow = yellow == 0 ? 0 : yellow
    }

    public var isDefault: Bool { self == Self() }
    public var isValid: Bool {
        redNm.isFinite && Self.redNmRange.contains(redNm)
            && greenNm.isFinite && Self.greenNmRange.contains(greenNm)
            && blueNm.isFinite && Self.blueNmRange.contains(blueNm)
            && bandwidthNm.isFinite && Self.bandwidthNmRange.contains(bandwidthNm)
            && exposureEV.isFinite && Self.exposureEVRange.contains(exposureEV)
            && contrast.isFinite && Self.contrastRange.contains(contrast)
            && cyan.isFinite && Self.filterRange.contains(cyan)
            && magenta.isFinite && Self.filterRange.contains(magenta)
            && yellow.isFinite && Self.filterRange.contains(yellow)
    }

    enum CodingKeys: String, CodingKey {
        case contrast, cyan, magenta, yellow
        case redNm = "red_nm"
        case greenNm = "green_nm"
        case blueNm = "blue_nm"
        case bandwidthNm = "bandwidth_nm"
        case autoWb = "auto_wb"
        case exposureEV = "exposure_ev"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let candidate = Self(
            redNm: try c.decodeIfPresent(Double.self, forKey: .redNm) ?? 650.0,
            greenNm: try c.decodeIfPresent(Double.self, forKey: .greenNm) ?? 545.0,
            blueNm: try c.decodeIfPresent(Double.self, forKey: .blueNm) ?? 450.0,
            bandwidthNm: try c.decodeIfPresent(Double.self, forKey: .bandwidthNm) ?? 40.0,
            autoWb: try c.decodeIfPresent(AnalogScanAutoWbMode.self, forKey: .autoWb) ?? .off,
            exposureEV: try c.decodeIfPresent(Double.self, forKey: .exposureEV) ?? 0.0,
            contrast: try c.decodeIfPresent(Double.self, forKey: .contrast) ?? 1.0,
            cyan: try c.decodeIfPresent(Double.self, forKey: .cyan) ?? 0.0,
            magenta: try c.decodeIfPresent(Double.self, forKey: .magenta) ?? 0.0,
            yellow: try c.decodeIfPresent(Double.self, forKey: .yellow) ?? 0.0
        )
        guard candidate.isValid else {
            throw DecodingError.dataCorruptedError(forKey: .exposureEV, in: c, debugDescription: "Invalid analog negative scan settings")
        }
        self = candidate
    }
}

public struct FilmEmulsionSettings: Codable, Equatable, Hashable, Sendable {
    public static let strengthRange: ClosedRange<Double> = 0.0...1.0
    public static let exposureEVRange: ClosedRange<Double> = -4.0...4.0

    public var enabled: Bool = false
    public var stock: String = "Portra 160"
    public var printProfile: String = "auto"
    public var format: AnalogFilmFormat = .f35mm
    public var strength: Double = 1.0
    public var exposureEV: Double = 0.0
    public var halation: AnalogHalationSettings = .init()
    public var grain: AnalogGrainSettings = .init()
    public var lab: AnalogLabSettings = .init()
    public var acutance: AnalogAcutanceSettings = .init()
    public var outputMode: AnalogFilmOutputMode = .print
    public var negativeScan: AnalogNegativeScanSettings = .init()

    public init(
        enabled: Bool = false,
        stock: String = "Portra 160",
        printProfile: String = "auto",
        format: AnalogFilmFormat = .f35mm,
        strength: Double = 1.0,
        exposureEV: Double = 0.0,
        halation: AnalogHalationSettings = .init(),
        grain: AnalogGrainSettings = .init(),
        lab: AnalogLabSettings = .init(),
        acutance: AnalogAcutanceSettings = .init(),
        outputMode: AnalogFilmOutputMode = .print,
        negativeScan: AnalogNegativeScanSettings = .init()
    ) {
        self.enabled = enabled
        self.stock = stock
        self.printProfile = printProfile
        self.format = format
        self.strength = strength == 0 ? 0 : strength
        self.exposureEV = exposureEV == 0 ? 0 : exposureEV
        self.halation = halation
        self.grain = grain
        self.lab = lab
        self.acutance = acutance
        self.outputMode = outputMode
        self.negativeScan = negativeScan
    }

    public var isDefault: Bool {
        !enabled && stock == "Portra 160" && printProfile == "auto" && format == .f35mm
            && strength == 1.0 && exposureEV == 0.0
            && halation.isDefault && grain.isDefault && lab.isDefault && acutance.isDefault
            && outputMode == .print && negativeScan.isDefault
    }
    public var isActive: Bool { enabled }
    public func scaled(by scale: Double) -> FilmEmulsionSettings {
        guard enabled else { return self }
        let s = min(max(scale.isFinite ? scale : 1.0, 0.0), 2.0)
        if s == 1.0 { return self }
        var copy = self
        if s == 0.0 {
            copy.enabled = false
            copy.strength = 0.0
            return copy
        }
        let scaled = min(Self.strengthRange.upperBound, max(Self.strengthRange.lowerBound, strength * s))
        copy.strength = scaled == 0 ? 0 : scaled
        return copy
    }
    public var usesNegativeScan: Bool { outputMode == .negativeScan || !negativeScan.isDefault }
    public var usesProAdvanced: Bool { lab.isActive || acutance.isActive }
    public var isValid: Bool {
        !stock.isEmpty && !printProfile.isEmpty
            && strength.isFinite && Self.strengthRange.contains(strength)
            && exposureEV.isFinite && Self.exposureEVRange.contains(exposureEV)
            && halation.isValid && grain.isValid && lab.isValid && acutance.isValid
            && negativeScan.isValid
    }

    enum CodingKeys: String, CodingKey {
        case enabled, stock, format, strength, halation, grain, lab, acutance
        case printProfile = "print_profile"
        case exposureEV = "exposure_ev"
        case outputMode = "output_mode"
        case negativeScan = "negative_scan"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let candidate = Self(
            enabled: try c.decodeIfPresent(Bool.self, forKey: .enabled) ?? false,
            stock: try c.decodeIfPresent(String.self, forKey: .stock) ?? "Portra 160",
            printProfile: try c.decodeIfPresent(String.self, forKey: .printProfile) ?? "auto",
            format: try c.decodeIfPresent(AnalogFilmFormat.self, forKey: .format) ?? .f35mm,
            strength: try c.decodeIfPresent(Double.self, forKey: .strength) ?? 1.0,
            exposureEV: try c.decodeIfPresent(Double.self, forKey: .exposureEV) ?? 0.0,
            halation: try c.decodeIfPresent(AnalogHalationSettings.self, forKey: .halation) ?? .init(),
            grain: try c.decodeIfPresent(AnalogGrainSettings.self, forKey: .grain) ?? .init(),
            lab: try c.decodeIfPresent(AnalogLabSettings.self, forKey: .lab) ?? .init(),
            acutance: try c.decodeIfPresent(AnalogAcutanceSettings.self, forKey: .acutance) ?? .init(),
            outputMode: try c.decodeIfPresent(AnalogFilmOutputMode.self, forKey: .outputMode) ?? .print,
            negativeScan: try c.decodeIfPresent(AnalogNegativeScanSettings.self, forKey: .negativeScan) ?? .init()
        )
        guard candidate.isValid else {
            throw DecodingError.dataCorruptedError(forKey: .strength, in: c, debugDescription: "Invalid film emulsion settings")
        }
        self = candidate
    }

    public func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(enabled, forKey: .enabled)
        try c.encode(stock, forKey: .stock)
        try c.encode(printProfile, forKey: .printProfile)
        try c.encode(format, forKey: .format)
        try c.encode(strength, forKey: .strength)
        try c.encode(exposureEV, forKey: .exposureEV)
        try c.encode(halation, forKey: .halation)
        try c.encode(grain, forKey: .grain)
        try c.encode(lab, forKey: .lab)
        try c.encode(acutance, forKey: .acutance)
        if usesNegativeScan {
            try c.encode(outputMode, forKey: .outputMode)
            if !negativeScan.isDefault {
                try c.encode(negativeScan, forKey: .negativeScan)
            }
        }
    }
}


public enum AnalogTier: String, Codable, Equatable, Hashable, Sendable {
    case free
    case pro
}

public struct AnalogDiffusionCatalogItem: Codable, Equatable, Hashable, Identifiable, Sendable {
    public let family: String
    public let preset: String
    public let scales: Int
    public let tier: AnalogTier

    public var id: String { "\(family)|\(preset)" }
    public var displayName: String { "\(family) \(preset)" }
}

public struct AnalogStockCatalogItem: Codable, Equatable, Hashable, Identifiable, Sendable {
    public let name: String
    public let displayName: String
    public let system: String
    public let defaultPrint: String
    public let monochrome: Bool
    public let reversal: Bool
    public let unbackedHalation: Bool
    public let halationDefaultAmount: Double
    public let halationDefaultAmber: Double
    public let nativeIso: Double
    public let grainFactor: Double
    public let tier: AnalogTier

    public var id: String { name }

    public init(
        name: String,
        displayName: String? = nil,
        system: String,
        defaultPrint: String,
        monochrome: Bool,
        reversal: Bool,
        unbackedHalation: Bool = false,
        halationDefaultAmount: Double = 0.65,
        halationDefaultAmber: Double = 0.26,
        nativeIso: Double,
        grainFactor: Double,
        tier: AnalogTier
    ) {
        self.name = name
        self.displayName = (displayName?.isEmpty == false) ? displayName! : name
        self.system = system
        self.defaultPrint = defaultPrint
        self.monochrome = monochrome
        self.reversal = reversal
        self.unbackedHalation = unbackedHalation
        self.halationDefaultAmount = halationDefaultAmount
        self.halationDefaultAmber = halationDefaultAmber
        self.nativeIso = nativeIso
        self.grainFactor = grainFactor
        self.tier = tier
    }

    enum CodingKeys: String, CodingKey {
        case name, system, monochrome, reversal, tier
        case displayName = "display_name"
        case defaultPrint = "default_print"
        case unbackedHalation = "unbacked_halation"
        case halationDefaultAmount = "halation_default_amount"
        case halationDefaultAmber = "halation_default_amber"
        case nativeIso = "native_iso"
        case grainFactor = "grain_factor"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let name = try c.decode(String.self, forKey: .name)
        let rawDisplay = try c.decodeIfPresent(String.self, forKey: .displayName)
        self.init(
            name: name,
            displayName: (rawDisplay?.isEmpty == false) ? rawDisplay! : name,
            system: try c.decode(String.self, forKey: .system),
            defaultPrint: try c.decode(String.self, forKey: .defaultPrint),
            monochrome: try c.decode(Bool.self, forKey: .monochrome),
            reversal: try c.decode(Bool.self, forKey: .reversal),
            unbackedHalation: try c.decodeIfPresent(Bool.self, forKey: .unbackedHalation) ?? false,
            halationDefaultAmount: try c.decodeIfPresent(Double.self, forKey: .halationDefaultAmount) ?? 0.65,
            halationDefaultAmber: try c.decodeIfPresent(Double.self, forKey: .halationDefaultAmber) ?? 0.26,
            nativeIso: try c.decode(Double.self, forKey: .nativeIso),
            grainFactor: try c.decode(Double.self, forKey: .grainFactor),
            tier: try c.decode(AnalogTier.self, forKey: .tier)
        )
    }
}

public struct AnalogCatalog: Codable, Equatable, Sendable {
    public let diffusion: [AnalogDiffusionCatalogItem]
    public let stocks: [AnalogStockCatalogItem]
    public let prints: [String]
    public let formats: [String]

    public var diffusionFamilies: [String] {
        var seen = Set<String>()
        var result: [String] = []
        for item in diffusion where seen.insert(item.family).inserted {
            result.append(item.family)
        }
        return result
    }

    public func presets(forFamily family: String) -> [AnalogDiffusionCatalogItem] {
        diffusion.filter { $0.family == family }
    }

    public func diffusionItem(family: String, preset: String) -> AnalogDiffusionCatalogItem? {
        diffusion.first { $0.family == family && $0.preset == preset }
    }

    public func stockItem(named name: String) -> AnalogStockCatalogItem? {
        stocks.first { $0.name == name }
    }
}

extension Adjustments {
    /// 已启用 Analog（柔光或胶片任一）时，缩略图缓存键要区分引擎是否可用：没有引擎时渲染会跳过这两个阶段。
    /// 其他照片的键保持原样，避免全部缩略图失效。
    public func previewCacheAdjustments(_ encodedState: Data, analogAvailable: Bool) -> Data {
        guard renderOpticalDiffusionSettings.enabled || renderFilmEmulsionSettings.enabled else { return encodedState }
        return encodedState + Data("|analogAvailable=\(analogAvailable)".utf8)
    }
}
