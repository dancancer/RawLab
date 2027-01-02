import Foundation

public enum AdjustmentTransferError: Error, Equatable {
    case invalidPayload(String)
    case unsupportedVersion
    case emptyScope
    case draftRequiresPreflight
    case incompatible(String)
    case missingLook(String)
    case unrepresentable(String)
}

public enum AdjustmentTransferNotice: Equatable, Hashable {
    case ignoredRawDenoise
    case ignoredPostRGBDenoise
    case ignoredTargetDenoise
    case ignoredRelativeWhiteBalance
    case retainedTargetProcessingVersion
    case replacedTargetCurveAlgorithm

    public var fixtureId: String {
        switch self {
        case .ignoredRawDenoise: return "ignored_raw_denoise"
        case .ignoredPostRGBDenoise: return "ignored_post_rgb_denoise"
        case .ignoredTargetDenoise: return "ignored_target_denoise"
        case .ignoredRelativeWhiteBalance: return "ignored_relative_white_balance"
        case .retainedTargetProcessingVersion: return "retained_target_processing_version"
        case .replacedTargetCurveAlgorithm: return "replaced_target_curve_algorithm"
        }
    }

    public var promptKey: String {
        switch self {
        case .ignoredRawDenoise: return "已忽略旧版 RAW 降噪（FBDD）"
        case .ignoredPostRGBDenoise: return "已忽略渲染后 RGB 降噪"
        case .ignoredTargetDenoise: return "已忽略目标不支持的普通降噪设置"
        case .ignoredRelativeWhiteBalance: return "已忽略非 RAW 相对白平衡"
        case .retainedTargetProcessingVersion: return "处理版本与来源不同，已沿用当前照片的处理版本"
        case .replacedTargetCurveAlgorithm: return "两边曲线的算法不同，已整块换成来源的曲线。"
        }
    }

    public static func localizedStatusSummary(_ notices: [AdjustmentTransferNotice], bundle: Bundle = .main) -> String {
        notices.map { L10n.text($0.promptKey, bundle: bundle) }.joined(separator: "；")
    }
}

public enum AdjustmentTransferField: String, CaseIterable, Codable, Hashable {
    case look = "looks.reference", strength = "looks.strength"
    case opticalDiffusion = "looks.optical_diffusion", filmEmulsion = "looks.film_emulsion"
    case exposure = "light.exposure", exposureMode = "light.exposure_mode"
    case contrast = "light.contrast", highlights = "light.highlights", shadows = "light.shadows", sCurve = "light.s_curve"
    case curve = "light.curve"
    case curveApplyToLuminosity = "light.curve.apply_to_luminosity", curveParametric = "light.curve.parametric"
    case blackPoint = "tone.black_point", whitePoint = "tone.white_point", vibrance = "color.vibrance"
    case gradingShadows = "color.grading.shadows", gradingMidtones = "color.grading.midtones", gradingHighlights = "color.grading.highlights"
    case gradingGlobal = "color.grading.global", gradingBlending = "color.grading.blending", gradingBalance = "color.grading.balance"
    case whiteBalanceMode = "color.white_balance.mode", temperature = "color.white_balance.temperature_kelvin"
    case tint = "color.white_balance.tint", saturation = "color.saturation"
    case hdrTemperature = "hdr.relative_temperature", hdrTint = "hdr.relative_tint"
    case hdrPeakLimit = "hdr.peak_limit_ev", hdrSDRExposure = "hdr.sdr_exposure_ev"
    case hdrSDRContrast = "hdr.sdr_contrast", hdrSDRSaturation = "hdr.sdr_saturation"
    case hdrLook = "hdr.look"
    case hdrCameraDevelopment = "hdr.camera_development"
    case hslHueRed = "color.hsl.hue.red", hslHueOrange = "color.hsl.hue.orange", hslHueYellow = "color.hsl.hue.yellow"
    case hslHueGreen = "color.hsl.hue.green", hslHueAqua = "color.hsl.hue.aqua", hslHueBlue = "color.hsl.hue.blue"
    case hslHuePurple = "color.hsl.hue.purple", hslHueMagenta = "color.hsl.hue.magenta"
    case hslSaturationRed = "color.hsl.saturation.red", hslSaturationOrange = "color.hsl.saturation.orange"
    case hslSaturationYellow = "color.hsl.saturation.yellow", hslSaturationGreen = "color.hsl.saturation.green"
    case hslSaturationAqua = "color.hsl.saturation.aqua", hslSaturationBlue = "color.hsl.saturation.blue"
    case hslSaturationPurple = "color.hsl.saturation.purple", hslSaturationMagenta = "color.hsl.saturation.magenta"
    case hslLightnessRed = "color.hsl.lightness.red", hslLightnessOrange = "color.hsl.lightness.orange"
    case hslLightnessYellow = "color.hsl.lightness.yellow", hslLightnessGreen = "color.hsl.lightness.green"
    case hslLightnessAqua = "color.hsl.lightness.aqua", hslLightnessBlue = "color.hsl.lightness.blue"
    case hslLightnessPurple = "color.hsl.lightness.purple", hslLightnessMagenta = "color.hsl.lightness.magenta"
    case calibrationShadowTint = "color.calibration.shadow_tint"
    case calibrationRedHue = "color.calibration.red_hue", calibrationRedSaturation = "color.calibration.red_saturation"
    case calibrationGreenHue = "color.calibration.green_hue", calibrationGreenSaturation = "color.calibration.green_saturation"
    case calibrationBlueHue = "color.calibration.blue_hue", calibrationBlueSaturation = "color.calibration.blue_saturation"
    case pointColor = "color.point_color"
    case selectiveColor = "color.selective_color"
    case bwEnabled = "color.bw.enabled", bwMixer = "color.bw.mixer"
    case vignetteAmount = "effects.vignette.amount", vignetteMidpoint = "effects.vignette.midpoint"
    case vignetteRoundness = "effects.vignette.roundness", vignetteFeather = "effects.vignette.feather"
    case vignetteHighlights = "effects.vignette.highlights", grainAmount = "effects.grain.amount"
    case clarity = "effects.clarity", dehaze = "effects.dehaze", texture = "effects.texture"
    case grainSize = "effects.grain.size", grainRoughness = "effects.grain.roughness"
    case grainToneCurve = "effects.grain.tone_curve", grainFormatPreset = "effects.grain.format_preset"
    case halationAmount = "effects.halation.amount", halationThreshold = "effects.halation.threshold"
    case halationRadius = "effects.halation.radius", halationHue = "effects.halation.hue"
    case bloomAmount = "effects.bloom.amount", bloomThreshold = "effects.bloom.threshold", bloomRadius = "effects.bloom.radius"
    case sharpening = "detail.sharpening"
    case sharpeningLuminanceV2 = "detail.sharpening.luminance_v2", sharpeningRadius = "detail.sharpening.radius"
    case sharpeningDetail = "detail.sharpening.detail", sharpeningMasking = "detail.sharpening.masking"
    case rawDenoise = "detail.denoise.raw_level"
    case postRGBDenoise = "detail.denoise.post_rgb"
    case chromaDenoise = "detail.denoise.chroma_mode", waveletDenoise = "detail.denoise.wavelet"
    case cropX = "geometry.crop.x", cropY = "geometry.crop.y"
    case cropWidth = "geometry.crop.width", cropHeight = "geometry.crop.height", quarterTurns = "geometry.quarter_turns"
    case flipHorizontal = "geometry.flip_horizontal", flipVertical = "geometry.flip_vertical"
    case straighten = "geometry.straighten_degrees"
    case perspectiveHorizontal = "geometry.perspective.horizontal", perspectiveVertical = "geometry.perspective.vertical"
    case lensDistortion = "geometry.lens.distortion", lensTCA = "geometry.lens.tca"
    case lensVignetting = "geometry.lens.vignetting"
    case lensAutoCrop = "geometry.lens.auto_crop", lensProfile = "geometry.lens.profile_id"
    case lensDefringePurpleAmount = "geometry.lens.defringe_purple_amount", lensDefringePurpleHue = "geometry.lens.defringe_purple_hue"
    case lensDefringeGreenAmount = "geometry.lens.defringe_green_amount", lensDefringeGreenHue = "geometry.lens.defringe_green_hue"

    public var spec: AdjustmentFieldDefinition { AdjustmentFieldSpec.forId(rawValue)! }
    public var isHDRRelative: Bool { spec.protocolSpec.isHDRRelative }
    public var isHDROnly: Bool { spec.protocolSpec.isHDROnly }
    public var group: String { spec.group }
    public var gradingZone: ColorGradingZone? {
        switch self {
        case .gradingShadows: return .shadows
        case .gradingMidtones: return .midtones
        case .gradingHighlights: return .highlights
        default: return nil
        }
    }
    /// RawLab Analog 专属字段；没有注册 Analog 引擎的构建不在前台暴露，也不参与复制/套用。
    public static let analogFields: Set<Self> = [.opticalDiffusion, .filmEmulsion]
    public static var legacyFields: Set<Self> { legacyFields(analogAvailable: true) }
    public static var common: Set<Self> { common(analogAvailable: true) }
    public static func legacyFields(analogAvailable: Bool) -> Set<Self> {
        Set(allCases.filter { !$0.isHDROnly && (analogAvailable || !analogFields.contains($0)) })
    }
    public static func common(analogAvailable: Bool) -> Set<Self> {
        Set(legacyFields(analogAvailable: analogAvailable).filter { $0.group != "geometry" })
    }
    public static let hdrCommon: Set<Self> = [.exposure, .contrast, .highlights, .shadows, .saturation, .hdrTemperature, .hdrTint]
    public static let hdrGeometry: Set<Self> = [.cropX, .cropY, .cropWidth, .cropHeight, .quarterTurns,
        .flipHorizontal, .flipVertical, .straighten, .perspectiveHorizontal, .perspectiveVertical]
    public static let hdrTone: Set<Self> = [.blackPoint, .whitePoint, .sCurve, .curve]
    public static let hdrColor = Set(allCases.filter { $0 == .vibrance || $0.gradingZone != nil || $0.hslLocation != nil })
    public static let hdrRendition: Set<Self> = [.hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation]
    public static let hdrEffects: Set<Self> = [.vignetteAmount, .vignetteMidpoint, .vignetteRoundness,
        .vignetteFeather, .vignetteHighlights, .grainAmount, .grainSize, .grainRoughness]
    public static let hdrDetail: Set<Self> = [.sharpening, .clarity, .dehaze, .postRGBDenoise]
    public static let hdrV1Supported = hdrCommon.union(hdrGeometry)
    public static let hdrV2Supported = hdrV1Supported.union(hdrTone)
    public static let hdrV3Supported = hdrV2Supported.union(hdrColor)
    public static let hdrV4Supported = hdrV3Supported.union(hdrRendition)
    public static let hdrV5Supported = hdrV4Supported.union(hdrEffects)
    public static let hdrV6Supported = hdrV5Supported.union(hdrDetail)
    public static let hdrSupported = hdrV6Supported.union([.hdrLook])
    public static let hdrV9ToneExtensions: Set<Self> = [.curveApplyToLuminosity, .curveParametric]
    public static let hdrV9ColorExtensions: Set<Self> = [.gradingGlobal, .gradingBlending, .gradingBalance]
    public static let hdrV9Supported = hdrSupported.union(hdrV9ToneExtensions).union(hdrV9ColorExtensions)
    public static func hdrTransferFields(cameraRAW: Bool) -> Set<Self> {
        cameraRAW ? hdrV9Supported.union([.hdrCameraDevelopment]) : hdrV9Supported
    }
    public static func hdrSupported(version: Int) -> Set<Self> {
        if version == 1 { return hdrV1Supported }
        if version == 2 { return hdrV2Supported }
        if version == 3 { return hdrV3Supported }
        if version == 4 { return hdrV4Supported }
        if version == 5 { return hdrV5Supported }
        if version == 6 { return hdrV6Supported }
        return version >= 9 ? hdrV9Supported : hdrSupported
    }
    public static let whiteBalanceFields: Set<Self> = [.whiteBalanceMode, .temperature, .tint]
    public static let lensFields: Set<Self> = [.lensDistortion, .lensTCA, .lensVignetting, .lensAutoCrop, .lensProfile]
    public static let denoiseFields: Set<Self> = [.rawDenoise, .postRGBDenoise, .chromaDenoise, .waveletDenoise]
    public static let baseOverlayScalars: Set<Self> = [.exposure, .highlights, .shadows]
    public static var recipeDependencies: Set<Self> {
        Set([.look, .strength, .exposure, .contrast, .highlights, .shadows, .saturation]).union(whiteBalanceFields)
            .union(allCases.filter { $0.hslLocation != nil })
    }
    public static let refinementScalars: Set<Self> = [.sCurve, .blackPoint, .whitePoint, .vibrance, .clarity, .dehaze]
    public static let refinementObjects: Set<Self> = [.curve, .gradingShadows, .gradingMidtones, .gradingHighlights]
    public static let v5SignedScalars: Set<Self> = [
        .texture, .calibrationShadowTint, .calibrationRedHue, .calibrationRedSaturation,
        .calibrationGreenHue, .calibrationGreenSaturation, .calibrationBlueHue, .calibrationBlueSaturation
    ]
    public static let v5UnsignedScalars: Set<Self> = [.halationAmount, .bloomAmount, .grainAmount]
    public static let v5RefinementScalars: Set<Self> = v5SignedScalars.union(v5UnsignedScalars)
    public static let v5ConfigFields: Set<Self> = [
        .curveApplyToLuminosity, .gradingBlending, .gradingBalance,
        .halationThreshold, .halationRadius, .halationHue,
        .bloomThreshold, .bloomRadius,
        .grainSize, .grainRoughness, .grainToneCurve, .grainFormatPreset
    ]
    public static func recipeDependencies(version: Int) -> Set<Self> {
        var deps: Set<Self> = version >= 6
            ? Set([.look, .strength, .contrast, .saturation]).union(allCases.filter { $0.hslLocation != nil })
            : recipeDependencies
        if version >= 4 { deps.formUnion(refinementScalars); deps.formUnion(refinementObjects) }
        if version >= 5 { deps.formUnion(v5RefinementScalars); deps.formUnion(v5ConfigFields); deps.insert(.selectiveColor) }
        return deps
    }
    public var hslLocation: (axis: String, channel: Int)? {
        let parts = rawValue.split(separator: ".").map(String.init)
        guard parts.count == 4, parts[1] == "hsl",
              let channel = ["red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"].firstIndex(of: parts[3]) else { return nil }
        return (parts[2], channel)
    }
    public var scalarRange: ClosedRange<Double>? {
        let proto = spec.protocolSpec
        guard !proto.nullable, proto.valueType == .number || self == .quarterTurns else { return nil }
        return proto.closedRange
    }
}

public struct AdjustmentTransferScope: Equatable, Hashable {
    public enum Kind: Equatable, Hashable {
        case all
        case modified
        case custom(Set<AdjustmentTransferField>)
    }

    public var kind: Kind
    public var includeMasks: Bool
    public var includeHeal: Bool
    public var includeCaptureSharpening: Bool

    public init(kind: Kind, includeMasks: Bool = false, includeHeal: Bool = false, includeCaptureSharpening: Bool = false) {
        self.kind = kind
        self.includeMasks = includeMasks
        self.includeHeal = includeHeal
        self.includeCaptureSharpening = includeCaptureSharpening
    }

    public static var all: Self { .init(kind: .all) }
    public static var modified: Self { .init(kind: .modified) }
    public static func all(includeMasks: Bool = false, includeHeal: Bool = false, includeCaptureSharpening: Bool = false) -> Self {
        .init(kind: .all, includeMasks: includeMasks, includeHeal: includeHeal, includeCaptureSharpening: includeCaptureSharpening)
    }
    public static func modified(includeMasks: Bool = false, includeHeal: Bool = false, includeCaptureSharpening: Bool = false) -> Self {
        .init(kind: .modified, includeMasks: includeMasks, includeHeal: includeHeal, includeCaptureSharpening: includeCaptureSharpening)
    }
    public static func custom(
        _ fields: Set<AdjustmentTransferField>,
        includeMasks: Bool = false,
        includeHeal: Bool = false,
        includeCaptureSharpening: Bool = false
    ) -> Self {
        .init(kind: .custom(fields), includeMasks: includeMasks, includeHeal: includeHeal, includeCaptureSharpening: includeCaptureSharpening)
    }
    public static var standard: Self { .custom(AdjustmentTransferField.common) }
    public static func standard(isHDR: Bool, analogAvailable: Bool = true) -> Self {
        .custom(isHDR ? AdjustmentTransferField.hdrCommon : AdjustmentTransferField.common(analogAvailable: analogAvailable))
    }
    public var isCustom: Bool { if case .custom = kind { return true }; return false }
}
