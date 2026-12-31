import CSony2Fuji
import Foundation
import RawLabKit

public enum RFB1ParamEncoderError: Error, Equatable {
    case invalidSnapshot(CanonicalEditRecipeError)
    case invalidWhiteBalance
    case invalidHDRSettings
    case stringTooLong
}

public enum RFB1Mode: UInt16, Equatable {
    case sdr = 0
    case hdr = 1
}

public enum RFB1Op: UInt16 {
    case fullSnapshot = 0
    case incrementalPatch = 1
}

private enum RFB1WhiteBalanceMode: UInt32 {
    case camera = 0
    case temperature = 3
    case relative = 4
}

internal enum RFB1ValueType: UInt8 {
    case bool = 0
    case u32 = 1
    case i32 = 2
    case f32 = 3
    case f64 = 4
    case utf8 = 5
    case blob = 6
}

internal enum RFB1Tag: UInt16 {
    case schemaVersion = 0x0001
    case processingVersion = 0x0002
    case x3fMode = 0x0003
    case inputPath = 0x0004
    case rasterInput = 0x0005
    case outputPath = 0x0006
    case outputFormat = 0x0007
    case jpegQuality = 0x0008
    case outputLongEdge = 0x0009
    case outputSharpening = 0x000A
    case rawDetail = 0x000B
    case tiffCompression = 0x000C
    case exportColorSpace = 0x000D
    case inputProfileSource = 0x000E
    case inputProfilePath = 0x000F
    case inputProfileSha256 = 0x0010
    case inputProfileName = 0x0011
    case inputProfileCameraModel = 0x0012
    case inputProfileDngIndex = 0x0013
    case inputProfileFlags = 0x0014
    case captureSharpeningFlags = 0x0015
    case captureSharpeningRadius = 0x0016
    case captureSharpeningThreshold = 0x0017
    case captureSharpeningIterations = 0x0018
    case captureSharpeningCornerBoost = 0x0019
    case lookPath = 0x0100
    case lookStrength = 0x0101
    case masterRecipeActive = 0x0102
    case masterRecipeStrength = 0x0103
    case masterRecipeCustomWb = 0x0104
    case masterRecipeTempKelvin = 0x0105
    case masterRecipeTint = 0x0106
    case masterRecipeWbPolicy = 0x0107
    case masterRecipeStacksBase = 0x0108, masterRecipeExposureDeltaEv = 0x0109, masterRecipeHighlightsDelta = 0x010A
    case masterRecipeShadowsDelta = 0x010B, masterRecipeTintDelta = 0x010C
    case exposureEv = 0x0200
    case exposureMode = 0x0201
    case brightness = 0x0202
    case contrast = 0x0203
    case highlights = 0x0204
    case shadows = 0x0205
    case sCurve = 0x0206
    case toneCurveMaster = 0x0207
    case toneCurveRed = 0x0208
    case toneCurveGreen = 0x0209
    case toneCurveBlue = 0x020A
    case curveApplyToLuminosity = 0x020B
    case parametricCurve = 0x020C
    case toneBlackPoint = 0x020D
    case toneWhitePoint = 0x020E
    case colorVibrance = 0x020F
    case wbMode = 0x0300
    case wbTempKelvin = 0x0301
    case wbTint = 0x0302
    case saturation = 0x0303
    case gradingShadows = 0x0304
    case gradingMidtones = 0x0305
    case gradingHighlights = 0x0306
    case gradingGlobal = 0x0307
    case gradingBlending = 0x0308
    case gradingBalance = 0x0309
    case hslAll = 0x0328
    case calShadowTint = 0x0330
    case calRedHue = 0x0331
    case calRedSat = 0x0332
    case calGreenHue = 0x0333
    case calGreenSat = 0x0334
    case calBlueHue = 0x0335
    case calBlueSat = 0x0336
    case pointColor = 0x0338
    case selectiveColor = 0x0339
    case bwEnabled = 0x033A
    case bwMixer = 0x033B
    case vignetteAmount = 0x0400
    case vignetteMidpoint = 0x0401
    case vignetteRoundness = 0x0402
    case vignetteFeather = 0x0403
    case vignetteHighlights = 0x0404
    case grainAmount = 0x0405
    case grainSize = 0x0406
    case grainRoughness = 0x0407
    case grainToneCurve = 0x0408
    case grainFormatPreset = 0x0409
    case atmosphereClarity = 0x040A
    case atmosphereDehaze = 0x040B
    case atmosphereTexture = 0x040C
    case halationAmount = 0x0410
    case halationThreshold = 0x0411
    case halationRadius = 0x0412
    case halationHue = 0x0413
    case bloomAmount = 0x0414
    case bloomThreshold = 0x0415
    case bloomRadius = 0x0416
    case sharpening = 0x0500
    case sharpenV2Luminance = 0x0501
    case sharpenV2Radius = 0x0502
    case sharpenV2Detail = 0x0503
    case sharpenV2Masking = 0x0504
    case rawNoiseReduction = 0x0505
    case chromaDenoise = 0x0506
    case waveletDenoise = 0x0507
    case aiDenoiseBlend = 0x0508
    case aiDenoiseMode = 0x0509
    case cropX = 0x0600
    case cropY = 0x0601
    case cropWidth = 0x0602
    case cropHeight = 0x0603
    case quarterTurns = 0x0604
    case flipHorizontal = 0x0605
    case flipVertical = 0x0606
    case straightenDegrees = 0x0607
    case perspectiveHorizontal = 0x0608
    case perspectiveVertical = 0x0609

    case lensDistortion = 0x0610
    case lensTca = 0x0611
    case lensVignetting = 0x0612
    case lensAutoCrop = 0x0613
    case lensProfileId = 0x0614
    case defringePurpleAmount = 0x0615
    case defringePurpleHue = 0x0616
    case defringeGreenAmount = 0x0617
    case defringeGreenHue = 0x0618

    case hdrProcessingVersion = 0x0700
    case hdrInputType = 0x0701
    case hdrRelativeTemp = 0x0702
    case hdrRelativeTint = 0x0703
    case hdrPeakLimitEv = 0x0704
    case hdrSdrExposureEv = 0x0705
    case hdrSdrContrast = 0x0706
    case hdrSdrSaturation = 0x0707
    case hdrSharpening = 0x0708
    case hdrClarity = 0x0709
    case hdrDehaze = 0x070A
    case hdrDenoise = 0x070B
    case hdrLookSha256 = 0x070C
    case hdrOutputEnabled = 0x070D
    case hdrBaseColor = 0x070E

    case hdrCamDevPresent = 0x0800
    case hdrCamDevWbMode = 0x0801
    case hdrCamDevTemperature = 0x0802
    case hdrCamDevTint = 0x0803
    case hdrCamDevExposureRef = 0x0804
    case hdrCamDevFbddLevel = 0x0805
    case hdrCamDevLensDistortion = 0x0806
    case hdrCamDevLensTca = 0x0807
    case hdrCamDevLensVignetting = 0x0808
    case hdrCamDevLensAutoCrop = 0x0809
    case hdrCamDevLensProfileId = 0x080A
    case hdrCamDevCameraProfilePath = 0x080B
    case hdrCamDevCameraProfileSha256 = 0x080C
    case hdrCamDevUseAi = 0x080D
    case hdrCamDevProcessingVersion = 0x080E
    case hdrCamDevRawDetail = 0x080F
    case hdrCamDevCaptureSharpeningFlags = 0x0810
    case hdrCamDevCaptureSharpeningRadius = 0x0811
    case hdrCamDevCaptureSharpeningThreshold = 0x0812
    case hdrCamDevCaptureSharpeningIterations = 0x0813
    case hdrCamDevCaptureSharpeningCornerBoost = 0x0814
    case localMasks = 0x0A00
    case spotHeal = 0x0A01
}

public struct RFB1CurveShape: Equatable {
    public let mode: UInt32
    public let points: [(x: Double, y: Double)]

    public init(_ shape: ToneCurveShape) {
        self.mode = shape.mode == .custom ? 1 : 0
        self.points = shape.points.map { (normalize0($0.x), normalize0($0.y)) }
    }

    public static func == (lhs: RFB1CurveShape, rhs: RFB1CurveShape) -> Bool {
        guard lhs.mode == rhs.mode, lhs.points.count == rhs.points.count else { return false }
        for (a, b) in zip(lhs.points, rhs.points) {
            if a.x != b.x || a.y != b.y { return false }
        }
        return true
    }
}

public struct RFB1Wheel: Equatable {
    public let hue: Float
    public let saturation: Float
    public let luminance: Float

    public init(_ w: ColorGradingWheel) {
        let h = normalize0(Float(w.hue))
        self.hue = h == 360 ? 0 : h
        self.saturation = normalize0(Float(w.saturation))
        self.luminance = normalize0(Float(w.luminance))
    }
}

public struct RFB1ParametricCurve: Equatable {
    public let highlights: Float
    public let lights: Float
    public let darks: Float
    public let shadows: Float
    public let splitShadow: Float
    public let splitMidtone: Float
    public let splitHighlight: Float

    public init(_ p: ToneCurveParametric) {
        self.highlights = normalize0(Float(p.highlights))
        self.lights = normalize0(Float(p.lights))
        self.darks = normalize0(Float(p.darks))
        self.shadows = normalize0(Float(p.shadows))
        self.splitShadow = normalize0(Float(p.splitShadow))
        self.splitMidtone = normalize0(Float(p.splitMidtone))
        self.splitHighlight = normalize0(Float(p.splitHighlight))
    }
}

public struct RFB1Hsl: Equatable {
    public let hue: [Float]
    public let saturation: [Float]
    public let lightness: [Float]

    public init(_ h: HSLSettings) {
        self.hue = h.hue.map { normalize0(Float($0)) }
        self.saturation = h.saturation.map { normalize0(Float($0)) }
        self.lightness = h.lightness.map { normalize0(Float($0)) }
    }
}

public struct RFB1PointColorSwatch: Equatable {
    public let srcHue: Float
    public let srcSaturation: Float
    public let srcLuminance: Float
    public let hueShift: Float
    public let saturationShift: Float
    public let luminanceShift: Float
    public let variance: Float
    public let range: Float
    public let hueRange: Float
    public let satRange: Float
    public let lumRange: Float
    public let enabled: Bool

    public init(_ s: PointColorSwatch) {
        let sh = normalize0(Float(s.srcHue))
        self.srcHue = sh == 360 ? 0 : sh
        self.srcSaturation = normalize0(Float(s.srcSaturation))
        self.srcLuminance = normalize0(Float(s.srcLuminance))
        self.hueShift = normalize0(Float(s.hueShift))
        self.saturationShift = normalize0(Float(s.saturationShift))
        self.luminanceShift = normalize0(Float(s.luminanceShift))
        self.variance = normalize0(Float(s.variance))
        self.range = normalize0(Float(s.range))
        self.hueRange = normalize0(Float(s.hueRange))
        self.satRange = normalize0(Float(s.satRange))
        self.lumRange = normalize0(Float(s.lumRange))
        self.enabled = s.enabled
    }
}

public struct RFB1SelectiveBand: Equatable {
    public let cyan: Float
    public let magenta: Float
    public let yellow: Float
    public let black: Float

    public init(_ b: SelectiveColorBand) {
        self.cyan = normalize0(Float(b.cyan))
        self.magenta = normalize0(Float(b.magenta))
        self.yellow = normalize0(Float(b.yellow))
        self.black = normalize0(Float(b.black))
    }
}

public struct RFB1Snapshot: Equatable {
    public var mode: RFB1Mode
    public var schemaVersion: UInt32
    public var processingVersion: UInt32
    public var x3fMode: UInt32
    /// RawDetail（0x000B）：1 = 开（默认），0 = 关；只有 SDR v4 RAW 能为 0。
    public var rawDetail: UInt32 = 1; public var captureSharpening: CaptureSharpeningSettings = .v4LegacyDefault
    /// WP4 相机输入配置（0x000E..0x0014）：仅 SDR v4 RAW 有效；source 0=None, 1=DcpFile, 2=DngEmbedded。
    public var inputProfileSource: UInt32 = 0
    public var inputProfilePath: String? = nil
    public var inputProfileSha256: String? = nil
    public var inputProfileName: String? = nil
    public var inputProfileCameraModel: String? = nil
    public var inputProfileDngIndex: UInt32 = 0
    public var inputProfileFlags: UInt32 = 3
    public var inputPath: String
    public var rasterInput: Bool
    public var outputPath: String
    public var outputFormat: UInt32
    public var jpegQuality: UInt32
    public var outputLongEdge: UInt32
    public var outputSharpening: UInt32
    public var tiffCompression: UInt32 = 0
    public var exportColorSpace: UInt32 = 0

    public var lookPath: String?
    public var lookStrength: Float
    public var masterRecipeActive: Bool
    public var masterRecipeStrength: Float
    public var masterRecipeCustomWb: Bool
    public var masterRecipeTempKelvin: Float
    public var masterRecipeTint: Float
    public var masterRecipeWbPolicy: UInt32

    public var exposureEv: Float
    public var exposureMode: UInt32
    public var brightness: Float
    public var contrast: Float
    public var highlights: Float
    public var shadows: Float
    public var sCurve: Float
    public var toneCurveMaster: RFB1CurveShape
    public var toneCurveRed: RFB1CurveShape
    public var toneCurveGreen: RFB1CurveShape
    public var toneCurveBlue: RFB1CurveShape
    public var curveApplyToLuminosity: Bool
    public var parametricCurve: RFB1ParametricCurve
    public var toneBlackPoint: Float
    public var toneWhitePoint: Float
    public var colorVibrance: Float

    public var wbMode: UInt32
    public var wbTempKelvin: Float
    public var wbTint: Float
    public var saturation: Float
    public var gradingShadows: RFB1Wheel
    public var gradingMidtones: RFB1Wheel
    public var gradingHighlights: RFB1Wheel
    public var gradingGlobal: RFB1Wheel
    public var gradingBlending: Float
    public var gradingBalance: Float
    public var hsl: RFB1Hsl

    public var calShadowTint: Float
    public var calRedHue: Float
    public var calRedSat: Float
    public var calGreenHue: Float
    public var calGreenSat: Float
    public var calBlueHue: Float
    public var calBlueSat: Float
    public var pointColorSwatches: [RFB1PointColorSwatch]
    public var selectiveColorMethod: UInt32
    public var selectiveColorBands: [RFB1SelectiveBand]
    public var bwEnabled: Bool
    public var bwWeights: [Float]

    public var vignetteAmount: Float
    public var vignetteMidpoint: Float
    public var vignetteRoundness: Float
    public var vignetteFeather: Float
    public var vignetteHighlights: Float
    public var grainAmount: Float
    public var grainSize: Float
    public var grainRoughness: Float
    public var grainToneCurve: UInt32
    public var grainFormatPreset: UInt32

    public var atmosphereClarity: Float
    public var atmosphereDehaze: Float
    public var atmosphereTexture: Float

    public var halationAmount: Float
    public var halationThreshold: Float
    public var halationRadius: Float
    public var halationHue: Float
    public var bloomAmount: Float
    public var bloomThreshold: Float
    public var bloomRadius: Float

    public var sharpening: Float
    public var sharpenV2Luminance: Bool
    public var sharpenV2Radius: Float
    public var sharpenV2Detail: Float
    public var sharpenV2Masking: Float
    public var rawNoiseReduction: Int32
    public var chromaDenoise: Int32
    public var waveletEnabled: Bool
    public var waveletLuma: Float
    public var waveletChroma: Float
    public var waveletCoarse: Float
    public var hasAiDenoiseBlend: Bool
    public var aiDenoiseBlend: Float
    public var hasAiDenoiseMode: Bool
    public var aiDenoiseMode: UInt32

    public var cropX: Float
    public var cropY: Float
    public var cropWidth: Float
    public var cropHeight: Float
    public var quarterTurns: Int32
    public var flipHorizontal: Bool
    public var flipVertical: Bool
    public var straightenDegrees: Float
    public var perspectiveHorizontal: Float
    public var perspectiveVertical: Float

    public var lensDistortion: Bool
    public var lensTca: Bool
    public var lensVignetting: Bool
    public var lensAutoCrop: Bool
    public var lensProfileId: String?
    public var defringePurpleAmount: Float
    public var defringePurpleHue: Float
    public var defringeGreenAmount: Float
    public var defringeGreenHue: Float
    public var localMasks: LocalMaskStackSettings
    public var spotHeal: SpotHealSettings

    public var hdrProcessingVersion: UInt32
    public var hdrInputType: UInt32
    public var hdrRelativeTemp: Float
    public var hdrRelativeTint: Float
    public var hdrPeakLimitEv: Float
    public var hdrSdrExposureEv: Float
    public var hdrSdrContrast: Float
    public var hdrSdrSaturation: Float
    public var hdrSharpening: Float
    public var hdrClarity: Float
    public var hdrDehaze: Float
    public var hdrDenoise: Float
    public var hdrLookSha256: String?
    public var hdrOutputEnabled: Bool
    public var hdrBaseColor: UInt32

    public var hdrCamDevPresent: Bool
    public var hdrCamDevWbMode: UInt32
    public var hdrCamDevTemperature: Float
    public var hdrCamDevTint: Float
    public var hdrCamDevExposureRef: UInt32
    public var hdrCamDevFbddLevel: UInt32
    public var hdrCamDevLensDistortion: Bool
    public var hdrCamDevLensTca: Bool
    public var hdrCamDevLensVignetting: Bool
    public var hdrCamDevLensAutoCrop: Bool
    public var hdrCamDevLensProfileId: String?
    public var hdrCamDevCameraProfilePath: String?
    public var hdrCamDevCameraProfileSha256: String?
    public var hdrCamDevUseAi: Bool
    public var hdrCamDevProcessingVersion: UInt32?
    /// HdrCamDevRawDetail（0x080F）：1 = 开（默认），0 = 关；只有 Camera RAW HDR v4 能为 0。
    public var hdrCamDevRawDetail: UInt32 = 1; public var hdrCamDevCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault

    public static func sdr(
        _ settings: Adjustments,
        isRaster: Bool = false,
        lutPath: String? = nil,
        includeDenoise: Bool = true,
        aiDenoiseBlend: Double? = nil,
        outputSharpening: OutputSharpening = .off,
        outputFormat: ExportFormat? = nil,
        tiffCompression: TiffCompression = .deflate,
        exportColorSpace: ExportColorSpace = .sRGB,
        inputProfilePath: String? = nil,
        includeInputProfile: Bool = true
    ) throws -> RFB1Snapshot {
        let state = settings.canonicalEditState(
            isRaster: isRaster,
            includeDenoise: includeDenoise,
            outputSharpening: outputSharpening,
            outputFormat: outputFormat,
            tiffCompression: tiffCompression,
            exportColorSpace: exportColorSpace,
            inputProfilePath: inputProfilePath,
            includeInputProfile: includeInputProfile
        )
        guard state.toneControls.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidToneControls) }
        guard state.atmosphere.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidAtmosphere) }
        guard state.toneCurve.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidToneCurve) }
        guard state.colorGrading.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidColorGrading) }
        guard state.hsl.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidHSL) }
        guard state.geometry.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidGeometry) }
        guard state.lensCorrection.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidLensCorrection) }
        guard state.photoEffects.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidPhotoEffects) }
        guard state.cameraCalibration.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidCameraCalibration) }
        guard state.pointColor.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidPointColor) }
        guard state.selectiveColor.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidSelectiveColor) }
        guard state.bwMixer.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidBwMixer) }
        guard state.sharpenV2.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidSharpenV2) }
        guard state.filmOptics.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidFilmOptics) }
        guard state.localMasks.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidLocalMasks) }
        guard state.spotHeal.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidSpotHeal) }; guard state.captureSharpening.isValid else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidCaptureSharpening) }
        if let wavelet = state.waveletDenoise {
            guard [wavelet.luma, wavelet.chroma, wavelet.coarse].allSatisfy({ $0.isFinite && (0...100).contains($0) }) else {
                throw RFB1ParamEncoderError.invalidSnapshot(.invalidWaveletDenoise)
            }
        }
        guard (0...2).contains(state.chromaDenoise) else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidChromaDenoise) }
        guard (0...2).contains(state.rawNoiseReduction) else { throw RFB1ParamEncoderError.invalidSnapshot(.invalidRawNoiseReduction) }

        let resolved = settings.resolvedRenderValues()
        let customWB = !settings.usesAsShotWhiteBalance
        let effectiveMasterTemp = customWB ? settings.temperature : 6500
        let effectiveMasterTint = (!customWB && settings.clampedLUTStrength == 0) ? 0 : settings.tint
        let hasMaster = !isRaster && settings.masterRecipe != nil

        let expModeCode: UInt32 = isRaster ? 2 : UInt32(settings.exposureMode.core.rawValue)
        let wbMode: RFB1WhiteBalanceMode
        var wbTemp: Float = 6500
        var wbTint: Float = 0
        if isRaster {
            let rasterRel = state.relativeTemperature != 6500 || state.relativeTint != 0
            if rasterRel {
                guard state.relativeTemperature.isFinite, (2000...50000).contains(state.relativeTemperature),
                      state.relativeTint.isFinite, (-150...150).contains(state.relativeTint) else {
                    throw RFB1ParamEncoderError.invalidWhiteBalance
                }
                wbMode = .relative
                wbTemp = normalize0(Float(state.relativeTemperature))
                wbTint = normalize0(Float(state.relativeTint))
            } else {
                wbMode = .camera
            }
        } else if hasMaster {
            guard effectiveMasterTemp.isFinite, (2000...50000).contains(effectiveMasterTemp),
                  effectiveMasterTint.isFinite, (-150...150).contains(effectiveMasterTint) else {
                throw RFB1ParamEncoderError.invalidWhiteBalance
            }
            wbMode = customWB ? .temperature : .camera
            wbTemp = customWB ? normalize0(Float(effectiveMasterTemp)) : 6500
            wbTint = customWB ? normalize0(Float(effectiveMasterTint)) : 0
        } else if resolved.usesTemperatureWB {
            guard resolved.temperature.isFinite, (2000...50000).contains(Double(resolved.temperature)),
                  resolved.tint.isFinite, (-150...150).contains(Double(resolved.tint)) else {
                throw RFB1ParamEncoderError.invalidWhiteBalance
            }
            wbMode = .temperature
            wbTemp = normalize0(resolved.temperature)
            wbTint = normalize0(resolved.tint)
        } else {
            wbMode = .camera
        }

        let effectiveBlend: Double?
        if let aiDenoiseBlend {
            effectiveBlend = aiDenoiseBlend
        } else if includeDenoise {
            effectiveBlend = settings.aiDenoiseEnabled ? (settings.aiDenoiseStrength / 100.0) : 1.0
        } else {
            effectiveBlend = nil
        }

        let schemaVer: UInt32 = state.localMasks.containsRaster ? 28 : state.sendsCaptureSharpeningV27 ? 27 : (state.sendsInputProfile ? 25 : (state.hasV24OutputOptions ? 24 : (state.sendsRawDetailOff ? 23 : state.hasV22Features ? 22 : (state.hasV14Features ? 20 : (state.toneCurve.hasFreeEndpointX ? 18 : 17)))))
        let outputFormatCode: UInt32 = {
            switch outputFormat {
            case .png: return 1
            case .renderedDNG: return 4
            case .tiff: return 5
            default: return 0
            }
        }()
        let ipActive = state.sendsInputProfile
        let ip = ipActive ? state.inputProfile : nil
        let ipSource: UInt32 = {
            guard let ip else { return 0 }
            return ip.source == .dcpFile ? 1 : 2
        }()
        let ipPath: String? = (ip?.source == .dcpFile) ? state.inputProfilePath : nil
        let ipSha: String? = (ip?.sha256?.isEmpty == false) ? ip?.sha256 : nil
        let ipName: String? = (ip?.profileName?.isEmpty == false) ? ip?.profileName : nil
        let ipCamera: String? = (ip?.uniqueCameraModel?.isEmpty == false) ? ip?.uniqueCameraModel : nil
        let ipDngIdx: UInt32 = (ip?.source == .dngEmbedded) ? UInt32(max(0, ip?.dngProfileIndex ?? 0)) : 0
        let ipFlags: UInt32 = ip?.flagBitmask ?? 3
        let sharpeningCode: UInt32 = {
            switch state.outputSharpening {
            case .off: return 0
            case .low: return 1
            case .standard: return 2
            case .high: return 3
            }
        }()
        let emptyCurve = ToneCurveShape()
        let ch = state.toneCurve.channels.isDefault ? nil : state.toneCurve.channels
        let w = state.waveletDenoise
        let sel = state.selectiveColor
        let bw = state.bwMixer

        return RFB1Snapshot(
            mode: .sdr,
            schemaVersion: schemaVer,
            processingVersion: UInt32(state.processing.version),
            x3fMode: ipActive ? 0 : (state.x3fMode == .normal ? 1 : 0),
            rawDetail: state.effectiveCaptureSharpening.enabled ? 1 : 0, captureSharpening: state.effectiveCaptureSharpening,
            inputProfileSource: ipSource,
            inputProfilePath: ipPath,
            inputProfileSha256: ipSha,
            inputProfileName: ipName,
            inputProfileCameraModel: ipCamera,
            inputProfileDngIndex: ipDngIdx,
            inputProfileFlags: ipFlags,
            inputPath: "",
            rasterInput: isRaster,
            outputPath: "",
            outputFormat: outputFormatCode,
            jpegQuality: 95,
            outputLongEdge: 0,
            outputSharpening: sharpeningCode,
            tiffCompression: tiffCompression.coreCode,
            exportColorSpace: exportColorSpace.coreCode,
            lookPath: (lutPath?.isEmpty == false) ? lutPath : nil,
            lookStrength: lutPath == nil ? 0 : normalize0(settings.clampedLUTStrength),
            masterRecipeActive: hasMaster,
            masterRecipeStrength: hasMaster ? normalize0(settings.clampedLUTStrength) : 1,
            masterRecipeCustomWb: hasMaster ? customWB : false,
            masterRecipeTempKelvin: hasMaster ? normalize0(Float(effectiveMasterTemp)) : 6500,
            masterRecipeTint: hasMaster ? normalize0(Float(effectiveMasterTint)) : 0,
            masterRecipeWbPolicy: 0,
            exposureEv: normalize0(resolved.exposureEV),
            exposureMode: expModeCode,
            brightness: normalize0(resolved.brightness),
            contrast: normalize0(min(2, max(0, resolved.contrast))),
            highlights: normalize0(min(1, max(-1, resolved.highlights))),
            shadows: normalize0(min(1, max(-1, resolved.shadows))),
            sCurve: normalize0(resolved.toneCurve),
            toneCurveMaster: RFB1CurveShape(state.toneCurve.master),
            toneCurveRed: RFB1CurveShape(ch?.red ?? emptyCurve),
            toneCurveGreen: RFB1CurveShape(ch?.green ?? emptyCurve),
            toneCurveBlue: RFB1CurveShape(ch?.blue ?? emptyCurve),
            curveApplyToLuminosity: state.toneCurve.applyToLuminosity,
            parametricCurve: RFB1ParametricCurve(state.toneCurve.parametric),
            toneBlackPoint: normalize0(Float(state.toneControls.blackPoint / 100.0)),
            toneWhitePoint: normalize0(Float(state.toneControls.whitePoint / 100.0)),
            colorVibrance: normalize0(Float(state.toneControls.vibrance / 100.0)),
            wbMode: wbMode.rawValue,
            wbTempKelvin: wbTemp,
            wbTint: wbTint,
            saturation: normalize0(min(2, max(0, resolved.saturation))),
            gradingShadows: RFB1Wheel(state.colorGrading.shadows),
            gradingMidtones: RFB1Wheel(state.colorGrading.midtones),
            gradingHighlights: RFB1Wheel(state.colorGrading.highlights),
            gradingGlobal: RFB1Wheel(state.colorGrading.global),
            gradingBlending: normalize0(Float(state.colorGrading.blending)),
            gradingBalance: normalize0(Float(state.colorGrading.balance)),
            hsl: RFB1Hsl(state.hsl),
            calShadowTint: normalize0(Float(state.cameraCalibration.shadowTint)),
            calRedHue: normalize0(Float(state.cameraCalibration.redHue)),
            calRedSat: normalize0(Float(state.cameraCalibration.redSaturation)),
            calGreenHue: normalize0(Float(state.cameraCalibration.greenHue)),
            calGreenSat: normalize0(Float(state.cameraCalibration.greenSaturation)),
            calBlueHue: normalize0(Float(state.cameraCalibration.blueHue)),
            calBlueSat: normalize0(Float(state.cameraCalibration.blueSaturation)),
            pointColorSwatches: state.pointColor.swatches.map(RFB1PointColorSwatch.init),
            selectiveColorMethod: sel.method == .absolute ? 1 : 0,
            selectiveColorBands: [
                sel.bands.reds, sel.bands.yellows, sel.bands.greens, sel.bands.cyans, sel.bands.blues,
                sel.bands.magentas, sel.bands.whites, sel.bands.neutrals, sel.bands.blacks
            ].map(RFB1SelectiveBand.init),
            bwEnabled: bw.enabled,
            bwWeights: [bw.mixer.red, bw.mixer.orange, bw.mixer.yellow, bw.mixer.green, bw.mixer.aqua, bw.mixer.blue, bw.mixer.purple, bw.mixer.magenta].map { normalize0(Float($0)) },
            vignetteAmount: normalize0(Float(state.photoEffects.vignetteAmount)),
            vignetteMidpoint: normalize0(Float(state.photoEffects.vignetteMidpoint)),
            vignetteRoundness: normalize0(Float(state.photoEffects.vignetteRoundness)),
            vignetteFeather: normalize0(Float(state.photoEffects.vignetteFeather)),
            vignetteHighlights: normalize0(Float(state.photoEffects.vignetteHighlights)),
            grainAmount: normalize0(Float(state.photoEffects.grainAmount)),
            grainSize: normalize0(Float(state.photoEffects.grainSize)),
            grainRoughness: normalize0(Float(state.photoEffects.grainRoughness)),
            grainToneCurve: state.photoEffects.grainToneCurve == .negativeAsymmetric ? 1 : 0,
            grainFormatPreset: state.photoEffects.grainFormatPreset == .film135 ? 1 : (state.photoEffects.grainFormatPreset == .film120 ? 2 : 0),
            atmosphereClarity: normalize0(Float(state.atmosphere.clarity / 100.0)),
            atmosphereDehaze: normalize0(Float(state.atmosphere.dehaze / 100.0)),
            atmosphereTexture: normalize0(Float(state.atmosphere.texture / 100.0)),
            halationAmount: normalize0(Float(state.filmOptics.halationAmount)),
            halationThreshold: normalize0(Float(state.filmOptics.halationThreshold)),
            halationRadius: normalize0(Float(state.filmOptics.halationRadius)),
            halationHue: normalize0(Float(state.filmOptics.halationHue)),
            bloomAmount: normalize0(Float(state.filmOptics.bloomAmount)),
            bloomThreshold: normalize0(Float(state.filmOptics.bloomThreshold)),
            bloomRadius: normalize0(Float(state.filmOptics.bloomRadius)),
            sharpening: normalize0(min(2, max(0, resolved.sharpening))),
            sharpenV2Luminance: state.sharpenV2.luminanceV2,
            sharpenV2Radius: normalize0(Float(state.sharpenV2.radius)),
            sharpenV2Detail: normalize0(Float(state.sharpenV2.detail)),
            sharpenV2Masking: normalize0(Float(state.sharpenV2.masking)),
            rawNoiseReduction: Int32(isRaster ? 0 : state.rawNoiseReduction),
            chromaDenoise: Int32(state.chromaDenoise),
            waveletEnabled: w?.enabled ?? false,
            waveletLuma: normalize0(Float(w?.luma ?? 0)),
            waveletChroma: normalize0(Float(w?.chroma ?? 46)),
            waveletCoarse: normalize0(Float(w?.coarse ?? 50)),
            hasAiDenoiseBlend: effectiveBlend != nil,
            aiDenoiseBlend: effectiveBlend.map { normalize0(Float(min(1.0, max(0.0, $0)))) } ?? 1.0,
            hasAiDenoiseMode: settings.aiDenoiseMode != .fast,
            aiDenoiseMode: settings.aiDenoiseMode == .quality ? 1 : 0,
            cropX: normalize0(Float(state.geometry.cropX)),
            cropY: normalize0(Float(state.geometry.cropY)),
            cropWidth: normalize0(Float(state.geometry.cropWidth)),
            cropHeight: normalize0(Float(state.geometry.cropHeight)),
            quarterTurns: Int32(state.geometry.quarterTurns),
            flipHorizontal: state.geometry.flipHorizontal,
            flipVertical: state.geometry.flipVertical,
            straightenDegrees: normalize0(Float(state.geometry.straightenDegrees)),
            perspectiveHorizontal: normalize0(Float(state.geometry.perspectiveHorizontal)),
            perspectiveVertical: normalize0(Float(state.geometry.perspectiveVertical)),
            lensDistortion: state.lensCorrection.distortion,
            lensTca: state.lensCorrection.tca,
            lensVignetting: state.lensCorrection.vignetting,
            lensAutoCrop: state.lensCorrection.autoCrop,
            lensProfileId: state.lensCorrection.coreProfileID.isEmpty ? nil : state.lensCorrection.coreProfileID,
            defringePurpleAmount: normalize0(Float(state.lensCorrection.defringePurpleAmount)),
            defringePurpleHue: normalize0(Float(state.lensCorrection.defringePurpleHue)),
            defringeGreenAmount: normalize0(Float(state.lensCorrection.defringeGreenAmount)),
            defringeGreenHue: normalize0(Float(state.lensCorrection.defringeGreenHue)),
            localMasks: state.localMasks,
            spotHeal: state.spotHeal,
            hdrProcessingVersion: 9,
            hdrInputType: 0,
            hdrRelativeTemp: 6500,
            hdrRelativeTint: 0,
            hdrPeakLimitEv: 0,
            hdrSdrExposureEv: 0,
            hdrSdrContrast: 0,
            hdrSdrSaturation: 0,
            hdrSharpening: 0,
            hdrClarity: 0,
            hdrDehaze: 0,
            hdrDenoise: 0,
            hdrLookSha256: nil,
            hdrOutputEnabled: true,
            hdrBaseColor: 1,
            hdrCamDevPresent: false,
            hdrCamDevWbMode: 0,
            hdrCamDevTemperature: 0,
            hdrCamDevTint: 0,
            hdrCamDevExposureRef: 0,
            hdrCamDevFbddLevel: 0,
            hdrCamDevLensDistortion: false,
            hdrCamDevLensTca: false,
            hdrCamDevLensVignetting: false,
            hdrCamDevLensAutoCrop: true,
            hdrCamDevLensProfileId: nil,
            hdrCamDevCameraProfilePath: nil,
            hdrCamDevCameraProfileSha256: nil,
            hdrCamDevUseAi: false,
            hdrCamDevProcessingVersion: nil
        )
    }

    public static func hdr(
        _ settings: HDRSettings,
        outputSharpening: OutputSharpening = .off,
        lookDirectory: URL = HDRLookSettings.directory,
        inputType: String = "hdr_raster",
        camera: HDRCameraDevelopmentSettings? = nil,
        cameraProfileURL: URL? = nil,
        cameraProcessingVersion: Int? = nil,
        useCameraAI: Bool = false,
        cameraRawDetail: Bool = true, cameraCaptureSharpening: CaptureSharpeningSettings? = nil
    ) throws -> RFB1Snapshot {
        guard settings.mode == .hdr, settings.isValid, camera?.isValid ?? true, cameraCaptureSharpening?.isValid ?? true else {
            throw RFB1ParamEncoderError.invalidHDRSettings
        }
        let inputTypeCode: UInt32 = switch inputType {
        case "raw": 1
        case "proraw": 2
        default: 0
        }
        let version = max(settings.processingVersion, outputSharpening != .off ? 9 : 1)
        let schemaVer: UInt32 = UInt32(version == 10 ? 19 : version == 9 ? 16 : version == 8 ? 15 : version == 1 ? 6 : version + 6)
        let sharpeningCode: UInt32 = {
            switch outputSharpening {
            case .off: return 0
            case .low: return 1
            case .standard: return 2
            case .high: return 3
            }
        }()
        let tone = settings.toneSettings
        let ch = tone.curve.channels.isDefault ? nil : tone.curve.channels
        let emptyCurve = ToneCurveShape()
        let color = settings.colorSettings
        let fx = settings.effectsSettings
        let g = settings.geometry
        let lookAsset = version >= 7 ? settings.lookSettings.asset(in: lookDirectory)?.path : nil
        let lookSha = version >= 7 ? settings.lookSettings.sha256 : nil

        return RFB1Snapshot(
            mode: .hdr,
            schemaVersion: schemaVer,
            processingVersion: 3,
            x3fMode: 0,
            inputPath: "",
            rasterInput: false,
            outputPath: "",
            outputFormat: 0,
            jpegQuality: 95,
            outputLongEdge: 0,
            outputSharpening: sharpeningCode,
            tiffCompression: 0,
            exportColorSpace: 0,
            lookPath: (lookAsset?.isEmpty == false) ? lookAsset : nil,
            lookStrength: version >= 7 ? normalize0(Float(settings.lookSettings.strength)) : 1.0,
            masterRecipeActive: false,
            masterRecipeStrength: 1,
            masterRecipeCustomWb: false,
            masterRecipeTempKelvin: 6500,
            masterRecipeTint: 0,
            masterRecipeWbPolicy: 0,
            exposureEv: normalize0(Float(settings.exposure)),
            exposureMode: 1,
            brightness: 1,
            contrast: normalize0(Float(1 + settings.contrast / 100.0)),
            highlights: normalize0(Float(-settings.highlights / 100.0)),
            shadows: normalize0(Float(settings.shadows / 100.0)),
            sCurve: version >= 2 ? (tone.curve.mode == .custom ? 0 : normalize0(Float(tone.curveStrength / 100.0))) : 0,
            toneCurveMaster: RFB1CurveShape(version >= 2 ? tone.curve.master : emptyCurve),
            toneCurveRed: RFB1CurveShape(ch?.red ?? emptyCurve),
            toneCurveGreen: RFB1CurveShape(ch?.green ?? emptyCurve),
            toneCurveBlue: RFB1CurveShape(ch?.blue ?? emptyCurve),
            curveApplyToLuminosity: version >= 2 ? tone.curve.applyToLuminosity : false,
            parametricCurve: RFB1ParametricCurve(version >= 2 ? tone.curve.parametric : ToneCurveParametric()),
            toneBlackPoint: version >= 2 ? normalize0(Float(tone.blackPoint / 100.0)) : 0,
            toneWhitePoint: version >= 2 ? normalize0(Float(tone.whitePoint / 100.0)) : 0,
            colorVibrance: version >= 3 ? normalize0(Float(color.vibrance / 100.0)) : 0,
            wbMode: 0,
            wbTempKelvin: 6500,
            wbTint: 0,
            saturation: normalize0(Float(1 + settings.saturation / 100.0)),
            gradingShadows: RFB1Wheel(version >= 3 ? color.grading.shadows : ColorGradingWheel()),
            gradingMidtones: RFB1Wheel(version >= 3 ? color.grading.midtones : ColorGradingWheel()),
            gradingHighlights: RFB1Wheel(version >= 3 ? color.grading.highlights : ColorGradingWheel()),
            gradingGlobal: RFB1Wheel(version >= 3 ? color.grading.global : ColorGradingWheel()),
            gradingBlending: version >= 3 ? normalize0(Float(color.grading.blending)) : 50,
            gradingBalance: version >= 3 ? normalize0(Float(color.grading.balance)) : 0,
            hsl: RFB1Hsl(version >= 3 ? color.hsl : HSLSettings()),
            calShadowTint: 0, calRedHue: 0, calRedSat: 0, calGreenHue: 0, calGreenSat: 0, calBlueHue: 0, calBlueSat: 0,
            pointColorSwatches: [],
            selectiveColorMethod: 0,
            selectiveColorBands: Array(repeating: RFB1SelectiveBand(SelectiveColorBand()), count: 9),
            bwEnabled: false,
            bwWeights: Array(repeating: 0, count: 8),
            vignetteAmount: version >= 5 ? normalize0(Float(fx.vignetteAmount)) : 0,
            vignetteMidpoint: version >= 5 ? normalize0(Float(fx.vignetteMidpoint)) : 50,
            vignetteRoundness: version >= 5 ? normalize0(Float(fx.vignetteRoundness)) : 0,
            vignetteFeather: version >= 5 ? normalize0(Float(fx.vignetteFeather)) : 50,
            vignetteHighlights: version >= 5 ? normalize0(Float(fx.vignetteHighlights)) : 0,
            grainAmount: version >= 5 ? normalize0(Float(fx.grainAmount)) : 0,
            grainSize: version >= 5 ? normalize0(Float(fx.grainSize)) : 25,
            grainRoughness: version >= 5 ? normalize0(Float(fx.grainRoughness)) : 50,
            grainToneCurve: 0,
            grainFormatPreset: 0,
            atmosphereClarity: 0, atmosphereDehaze: 0, atmosphereTexture: 0,
            halationAmount: 0, halationThreshold: 75, halationRadius: 35, halationHue: 0,
            bloomAmount: 0, bloomThreshold: 70, bloomRadius: 40,
            sharpening: 0, sharpenV2Luminance: false, sharpenV2Radius: 1, sharpenV2Detail: 25, sharpenV2Masking: 0,
            rawNoiseReduction: 0, chromaDenoise: 0, waveletEnabled: false, waveletLuma: 0, waveletChroma: 46, waveletCoarse: 50,
            hasAiDenoiseBlend: false, aiDenoiseBlend: 1,
            hasAiDenoiseMode: false, aiDenoiseMode: 0,
            cropX: normalize0(Float(g.cropX)),
            cropY: normalize0(Float(g.cropY)),
            cropWidth: normalize0(Float(g.cropWidth)),
            cropHeight: normalize0(Float(g.cropHeight)),
            quarterTurns: Int32(g.quarterTurns),
            flipHorizontal: g.flipHorizontal,
            flipVertical: g.flipVertical,
            straightenDegrees: normalize0(Float(g.straightenDegrees)),
            perspectiveHorizontal: normalize0(Float(g.perspectiveHorizontal)),
            perspectiveVertical: normalize0(Float(g.perspectiveVertical)),
            lensDistortion: false, lensTca: false, lensVignetting: false, lensAutoCrop: true, lensProfileId: nil,
            defringePurpleAmount: 0, defringePurpleHue: 50, defringeGreenAmount: 0, defringeGreenHue: 50,
            localMasks: .init(),
            spotHeal: .init(),
            hdrProcessingVersion: UInt32(version),
            hdrInputType: inputTypeCode,
            hdrRelativeTemp: normalize0(Float(settings.temperature)),
            hdrRelativeTint: normalize0(Float(settings.tint)),
            hdrPeakLimitEv: version >= 4 ? normalize0(Float(settings.renditionSettings.peakLimitEV)) : 0,
            hdrSdrExposureEv: version >= 4 ? normalize0(Float(settings.renditionSettings.sdrExposureEV)) : 0,
            hdrSdrContrast: version >= 4 ? normalize0(Float(settings.renditionSettings.sdrContrast / 100.0)) : 0,
            hdrSdrSaturation: version >= 4 ? normalize0(Float(settings.renditionSettings.sdrSaturation / 100.0)) : 0,
            hdrSharpening: version >= 6 ? normalize0(Float(settings.detailSettings.sharpening)) : 0,
            hdrClarity: version >= 6 ? normalize0(Float(settings.detailSettings.clarity)) : 0,
            hdrDehaze: version >= 6 ? normalize0(Float(settings.detailSettings.dehaze)) : 0,
            hdrDenoise: version >= 6 ? normalize0(Float(settings.detailSettings.denoise)) : 0,
            hdrLookSha256: (lookSha?.isEmpty == false) ? lookSha : nil,
            hdrOutputEnabled: true,
            hdrBaseColor: 1,
            hdrCamDevPresent: camera != nil,
            hdrCamDevWbMode: camera?.whiteBalance == .temperature ? 1 : 0,
            hdrCamDevTemperature: normalize0(Float(camera?.temperature ?? 0)),
            hdrCamDevTint: normalize0(Float(camera?.tint ?? 0)),
            hdrCamDevExposureRef: camera?.exposureReference == .sensor ? 1 : 0,
            hdrCamDevFbddLevel: UInt32(camera?.fbddLevel ?? 0),
            hdrCamDevLensDistortion: camera?.lensDistortion ?? false,
            hdrCamDevLensTca: camera?.lensTCA ?? false,
            hdrCamDevLensVignetting: camera?.lensVignetting ?? false,
            hdrCamDevLensAutoCrop: camera?.lensAutoCrop ?? true,
            hdrCamDevLensProfileId: camera?.lensProfile,
            hdrCamDevCameraProfilePath: cameraProfileURL?.path,
            hdrCamDevCameraProfileSha256: camera?.cameraProfile?.sha256,
            hdrCamDevUseAi: useCameraAI,
            hdrCamDevProcessingVersion: camera != nil ? UInt32(min(ProcessingIdentity.maxSupportedVersion, max(1, cameraProcessingVersion ?? 3))) : nil,
            hdrCamDevRawDetail: RFB1CaptureSharpening.resolveHdrCamDevRawDetail(cameraPresent: camera != nil, processingVersion: cameraProcessingVersion, rawDetail: cameraRawDetail, captureSharpening: cameraCaptureSharpening), hdrCamDevCaptureSharpening: RFB1CaptureSharpening.resolveHdrCamDev(cameraPresent: camera != nil, processingVersion: cameraProcessingVersion, rawDetail: cameraRawDetail, captureSharpening: cameraCaptureSharpening)
        )
    }
}

public enum RFB1ParamEncoder {
    public static func encodeFullSnapshot(_ s: RFB1Snapshot) -> Data {
        var b = FrameWriter(op: .fullSnapshot, mode: s.mode)
        b.addU32(.schemaVersion, s.schemaVersion)
        if s.mode == .sdr {
            b.addU32(.processingVersion, s.processingVersion)
            b.addU32(.x3fMode, s.x3fMode)
            RFB1CaptureSharpening.appendFull(to: &b, rawDetail: s.rawDetail != 0, settings: s.captureSharpening, hdrCamDev: false)
            if s.inputProfileSource != 0 {
                b.addU32(.inputProfileSource, s.inputProfileSource)
                b.addOptUtf8(.inputProfilePath, s.inputProfilePath)
                b.addOptUtf8(.inputProfileSha256, s.inputProfileSha256)
                b.addOptUtf8(.inputProfileName, s.inputProfileName)
                b.addOptUtf8(.inputProfileCameraModel, s.inputProfileCameraModel)
                if s.inputProfileSource == 2 {
                    b.addU32(.inputProfileDngIndex, s.inputProfileDngIndex)
                }
                b.addU32(.inputProfileFlags, s.inputProfileFlags)
            }
            b.addBool(.rasterInput, s.rasterInput)
        }
        b.addUtf8(.inputPath, s.inputPath)
        b.addUtf8(.outputPath, s.outputPath)
        b.addU32(.outputFormat, s.outputFormat)
        b.addU32(.jpegQuality, s.jpegQuality)
        b.addU32(.outputLongEdge, s.outputLongEdge)
        b.addU32(.outputSharpening, s.outputSharpening)
        if s.mode == .sdr && (s.outputFormat == 5 || s.tiffCompression != 0) {
            b.addU32(.tiffCompression, s.tiffCompression)
        }
        if s.mode == .sdr && s.exportColorSpace != 0 {
            b.addU32(.exportColorSpace, s.exportColorSpace)
        }

        b.addOptUtf8(.lookPath, s.lookPath)
        b.addF32(.lookStrength, s.lookStrength)

        if s.mode == .sdr {
            b.addBool(.masterRecipeActive, s.masterRecipeActive)
            b.addF32(.masterRecipeStrength, s.masterRecipeStrength)
            b.addBool(.masterRecipeCustomWb, s.masterRecipeCustomWb)
            b.addF32(.masterRecipeTempKelvin, s.masterRecipeTempKelvin)
            b.addF32(.masterRecipeTint, s.masterRecipeTint)
            b.addU32(.masterRecipeWbPolicy, s.masterRecipeWbPolicy)
        }

        b.addF32(.exposureEv, s.exposureEv)
        if s.mode == .sdr {
            b.addU32(.exposureMode, s.exposureMode)
            b.addF32(.brightness, s.brightness)
        }
        b.addF32(.contrast, s.contrast)
        b.addF32(.highlights, s.highlights)
        b.addF32(.shadows, s.shadows)
        b.addF32(.sCurve, s.sCurve)
        b.addToneCurve(.toneCurveMaster, s.toneCurveMaster)
        b.addToneCurve(.toneCurveRed, s.toneCurveRed)
        b.addToneCurve(.toneCurveGreen, s.toneCurveGreen)
        b.addToneCurve(.toneCurveBlue, s.toneCurveBlue)
        b.addBool(.curveApplyToLuminosity, s.curveApplyToLuminosity)
        b.addParametricCurve(s.parametricCurve)
        b.addF32(.toneBlackPoint, s.toneBlackPoint)
        b.addF32(.toneWhitePoint, s.toneWhitePoint)
        b.addF32(.colorVibrance, s.colorVibrance)

        if s.mode == .sdr {
            b.addU32(.wbMode, s.wbMode)
            b.addF32(.wbTempKelvin, s.wbTempKelvin)
            b.addF32(.wbTint, s.wbTint)
        }
        b.addF32(.saturation, s.saturation)
        b.addWheel(.gradingShadows, s.gradingShadows)
        b.addWheel(.gradingMidtones, s.gradingMidtones)
        b.addWheel(.gradingHighlights, s.gradingHighlights)
        b.addWheel(.gradingGlobal, s.gradingGlobal)
        b.addF32(.gradingBlending, s.gradingBlending)
        b.addF32(.gradingBalance, s.gradingBalance)
        b.addHslAll(s.hsl)

        if s.mode == .sdr {
            b.addF32(.calShadowTint, s.calShadowTint)
            b.addF32(.calRedHue, s.calRedHue)
            b.addF32(.calRedSat, s.calRedSat)
            b.addF32(.calGreenHue, s.calGreenHue)
            b.addF32(.calGreenSat, s.calGreenSat)
            b.addF32(.calBlueHue, s.calBlueHue)
            b.addF32(.calBlueSat, s.calBlueSat)
            b.addPointColor(s.pointColorSwatches)
            b.addSelectiveColor(method: s.selectiveColorMethod, bands: s.selectiveColorBands)
            b.addBool(.bwEnabled, s.bwEnabled)
            b.addBwMixer(s.bwWeights)
        }

        b.addF32(.vignetteAmount, s.vignetteAmount)
        b.addF32(.vignetteMidpoint, s.vignetteMidpoint)
        b.addF32(.vignetteRoundness, s.vignetteRoundness)
        b.addF32(.vignetteFeather, s.vignetteFeather)
        b.addF32(.vignetteHighlights, s.vignetteHighlights)
        b.addF32(.grainAmount, s.grainAmount)
        b.addF32(.grainSize, s.grainSize)
        b.addF32(.grainRoughness, s.grainRoughness)
        if s.mode == .sdr {
            b.addU32(.grainToneCurve, s.grainToneCurve)
            b.addU32(.grainFormatPreset, s.grainFormatPreset)
            b.addF32(.atmosphereClarity, s.atmosphereClarity)
            b.addF32(.atmosphereDehaze, s.atmosphereDehaze)
            b.addF32(.atmosphereTexture, s.atmosphereTexture)
            b.addF32(.halationAmount, s.halationAmount)
            b.addF32(.halationThreshold, s.halationThreshold)
            b.addF32(.halationRadius, s.halationRadius)
            b.addF32(.halationHue, s.halationHue)
            b.addF32(.bloomAmount, s.bloomAmount)
            b.addF32(.bloomThreshold, s.bloomThreshold)
            b.addF32(.bloomRadius, s.bloomRadius)
            b.addF32(.sharpening, s.sharpening)
            b.addBool(.sharpenV2Luminance, s.sharpenV2Luminance)
            b.addF32(.sharpenV2Radius, s.sharpenV2Radius)
            b.addF32(.sharpenV2Detail, s.sharpenV2Detail)
            b.addF32(.sharpenV2Masking, s.sharpenV2Masking)
            b.addI32(.rawNoiseReduction, s.rawNoiseReduction)
            b.addI32(.chromaDenoise, s.chromaDenoise)
            b.addWavelet(enabled: s.waveletEnabled, luma: s.waveletLuma, chroma: s.waveletChroma, coarse: s.waveletCoarse)
            if s.hasAiDenoiseBlend {
                b.addF32(.aiDenoiseBlend, s.aiDenoiseBlend)
            }
            if s.hasAiDenoiseMode {
                b.addU32(.aiDenoiseMode, s.aiDenoiseMode)
            }
        }

        b.addF32(.cropX, s.cropX)
        b.addF32(.cropY, s.cropY)
        b.addF32(.cropWidth, s.cropWidth)
        b.addF32(.cropHeight, s.cropHeight)
        b.addI32(.quarterTurns, s.quarterTurns)
        b.addBool(.flipHorizontal, s.flipHorizontal)
        b.addBool(.flipVertical, s.flipVertical)
        b.addF32(.straightenDegrees, s.straightenDegrees)
        b.addF32(.perspectiveHorizontal, s.perspectiveHorizontal)
        b.addF32(.perspectiveVertical, s.perspectiveVertical)

        if s.mode == .sdr {
            b.addBool(.lensDistortion, s.lensDistortion)
            b.addBool(.lensTca, s.lensTca)
            b.addBool(.lensVignetting, s.lensVignetting)
            b.addBool(.lensAutoCrop, s.lensAutoCrop)
            b.addOptUtf8(.lensProfileId, s.lensProfileId)
            b.addF32(.defringePurpleAmount, s.defringePurpleAmount)
            b.addF32(.defringePurpleHue, s.defringePurpleHue)
            b.addF32(.defringeGreenAmount, s.defringeGreenAmount)
            b.addF32(.defringeGreenHue, s.defringeGreenHue)
            if !s.localMasks.isEmpty {
                b.addLocalMasks(s.localMasks)
            }
            if !s.spotHeal.isEmpty {
                b.addSpotHeal(s.spotHeal)
            }
        } else {
            b.addU32(.hdrProcessingVersion, s.hdrProcessingVersion)
            b.addU32(.hdrInputType, s.hdrInputType)
            b.addF32(.hdrRelativeTemp, s.hdrRelativeTemp)
            b.addF32(.hdrRelativeTint, s.hdrRelativeTint)
            b.addF32(.hdrPeakLimitEv, s.hdrPeakLimitEv)
            b.addF32(.hdrSdrExposureEv, s.hdrSdrExposureEv)
            b.addF32(.hdrSdrContrast, s.hdrSdrContrast)
            b.addF32(.hdrSdrSaturation, s.hdrSdrSaturation)
            b.addF32(.hdrSharpening, s.hdrSharpening)
            b.addF32(.hdrClarity, s.hdrClarity)
            b.addF32(.hdrDehaze, s.hdrDehaze)
            b.addF32(.hdrDenoise, s.hdrDenoise)
            b.addOptUtf8(.hdrLookSha256, s.hdrLookSha256)
            b.addBool(.hdrOutputEnabled, s.hdrOutputEnabled)
            b.addU32(.hdrBaseColor, s.hdrBaseColor)
            b.addBool(.hdrCamDevPresent, s.hdrCamDevPresent)
            if s.hdrCamDevPresent {
                addHdrCamDev(&b, s)
            }
        }
        return b.build()
    }

    public static func encodePatch(from prev: RFB1Snapshot, to next: RFB1Snapshot) -> Data? {
        guard prev.mode == next.mode else {
            return encodeFullSnapshot(next)
        }
        if prev == next { return nil }
        var b = FrameWriter(op: .incrementalPatch, mode: next.mode)
        if prev.schemaVersion != next.schemaVersion { b.addU32(.schemaVersion, next.schemaVersion) }
        if next.mode == .sdr {
            if prev.processingVersion != next.processingVersion { b.addU32(.processingVersion, next.processingVersion) }
            if prev.x3fMode != next.x3fMode { b.addU32(.x3fMode, next.x3fMode) }
            RFB1CaptureSharpening.appendPatch(to: &b, prevRawDetail: prev.rawDetail != 0, prev: prev.captureSharpening, nextRawDetail: next.rawDetail != 0, next: next.captureSharpening, hdrCamDev: false)
            if prev.inputProfileSource != 0 && next.inputProfileSource == 0 {
                b.addU32(.inputProfileSource, 0)
            } else if next.inputProfileSource != 0 {
                if prev.inputProfileSource != next.inputProfileSource {
                    b.addU32(.inputProfileSource, next.inputProfileSource)
                }
                if prev.inputProfileSource == 0 || prev.inputProfilePath != next.inputProfilePath {
                    b.addOptUtf8(.inputProfilePath, next.inputProfilePath)
                }
                if prev.inputProfileSource == 0 || prev.inputProfileSha256 != next.inputProfileSha256 {
                    b.addOptUtf8(.inputProfileSha256, next.inputProfileSha256)
                }
                if prev.inputProfileSource == 0 || prev.inputProfileName != next.inputProfileName {
                    b.addOptUtf8(.inputProfileName, next.inputProfileName)
                }
                if prev.inputProfileSource == 0 || prev.inputProfileCameraModel != next.inputProfileCameraModel {
                    b.addOptUtf8(.inputProfileCameraModel, next.inputProfileCameraModel)
                }
                if next.inputProfileSource == 2 && (prev.inputProfileSource != 2 || prev.inputProfileDngIndex != next.inputProfileDngIndex) {
                    b.addU32(.inputProfileDngIndex, next.inputProfileDngIndex)
                }
                if prev.inputProfileSource == 0 || prev.inputProfileFlags != next.inputProfileFlags {
                    b.addU32(.inputProfileFlags, next.inputProfileFlags)
                }
            }
            if prev.rasterInput != next.rasterInput { b.addBool(.rasterInput, next.rasterInput) }
        }
        if prev.inputPath != next.inputPath { b.addUtf8(.inputPath, next.inputPath) }
        if prev.outputPath != next.outputPath { b.addUtf8(.outputPath, next.outputPath) }
        if prev.outputFormat != next.outputFormat { b.addU32(.outputFormat, next.outputFormat) }
        if prev.jpegQuality != next.jpegQuality { b.addU32(.jpegQuality, next.jpegQuality) }
        if prev.outputLongEdge != next.outputLongEdge { b.addU32(.outputLongEdge, next.outputLongEdge) }
        if prev.outputSharpening != next.outputSharpening { b.addU32(.outputSharpening, next.outputSharpening) }
        if next.mode == .sdr {
            let prevSendsTiff = prev.mode == .sdr && (prev.outputFormat == 5 || prev.tiffCompression != 0)
            let nextSendsTiff = next.outputFormat == 5 || next.tiffCompression != 0
            if (nextSendsTiff && (!prevSendsTiff || prev.tiffCompression != next.tiffCompression))
                || (prevSendsTiff && !nextSendsTiff) {
                b.addU32(.tiffCompression, next.tiffCompression)
            }
            if prev.exportColorSpace != next.exportColorSpace {
                b.addU32(.exportColorSpace, next.exportColorSpace)
            }
        }

        if prev.lookPath != next.lookPath { b.addOptUtf8(.lookPath, next.lookPath) }
        if prev.lookStrength != next.lookStrength { b.addF32(.lookStrength, next.lookStrength) }

        if next.mode == .sdr {
            if prev.masterRecipeActive != next.masterRecipeActive { b.addBool(.masterRecipeActive, next.masterRecipeActive) }
            if prev.masterRecipeStrength != next.masterRecipeStrength { b.addF32(.masterRecipeStrength, next.masterRecipeStrength) }
            if prev.masterRecipeCustomWb != next.masterRecipeCustomWb { b.addBool(.masterRecipeCustomWb, next.masterRecipeCustomWb) }
            if prev.masterRecipeTempKelvin != next.masterRecipeTempKelvin { b.addF32(.masterRecipeTempKelvin, next.masterRecipeTempKelvin) }
            if prev.masterRecipeTint != next.masterRecipeTint { b.addF32(.masterRecipeTint, next.masterRecipeTint) }
            if prev.masterRecipeWbPolicy != next.masterRecipeWbPolicy { b.addU32(.masterRecipeWbPolicy, next.masterRecipeWbPolicy) }
        }

        if prev.exposureEv != next.exposureEv { b.addF32(.exposureEv, next.exposureEv) }
        if next.mode == .sdr {
            if prev.exposureMode != next.exposureMode { b.addU32(.exposureMode, next.exposureMode) }
            if prev.brightness != next.brightness { b.addF32(.brightness, next.brightness) }
        }
        if prev.contrast != next.contrast { b.addF32(.contrast, next.contrast) }
        if prev.highlights != next.highlights { b.addF32(.highlights, next.highlights) }
        if prev.shadows != next.shadows { b.addF32(.shadows, next.shadows) }
        if prev.sCurve != next.sCurve { b.addF32(.sCurve, next.sCurve) }
        if prev.toneCurveMaster != next.toneCurveMaster { b.addToneCurve(.toneCurveMaster, next.toneCurveMaster) }
        if prev.toneCurveRed != next.toneCurveRed { b.addToneCurve(.toneCurveRed, next.toneCurveRed) }
        if prev.toneCurveGreen != next.toneCurveGreen { b.addToneCurve(.toneCurveGreen, next.toneCurveGreen) }
        if prev.toneCurveBlue != next.toneCurveBlue { b.addToneCurve(.toneCurveBlue, next.toneCurveBlue) }
        if prev.curveApplyToLuminosity != next.curveApplyToLuminosity { b.addBool(.curveApplyToLuminosity, next.curveApplyToLuminosity) }
        if prev.parametricCurve != next.parametricCurve { b.addParametricCurve(next.parametricCurve) }
        if prev.toneBlackPoint != next.toneBlackPoint { b.addF32(.toneBlackPoint, next.toneBlackPoint) }
        if prev.toneWhitePoint != next.toneWhitePoint { b.addF32(.toneWhitePoint, next.toneWhitePoint) }
        if prev.colorVibrance != next.colorVibrance { b.addF32(.colorVibrance, next.colorVibrance) }

        if next.mode == .sdr {
            if prev.wbMode != next.wbMode { b.addU32(.wbMode, next.wbMode) }
            if prev.wbTempKelvin != next.wbTempKelvin { b.addF32(.wbTempKelvin, next.wbTempKelvin) }
            if prev.wbTint != next.wbTint { b.addF32(.wbTint, next.wbTint) }
        }
        if prev.saturation != next.saturation { b.addF32(.saturation, next.saturation) }
        if prev.gradingShadows != next.gradingShadows { b.addWheel(.gradingShadows, next.gradingShadows) }
        if prev.gradingMidtones != next.gradingMidtones { b.addWheel(.gradingMidtones, next.gradingMidtones) }
        if prev.gradingHighlights != next.gradingHighlights { b.addWheel(.gradingHighlights, next.gradingHighlights) }
        if prev.gradingGlobal != next.gradingGlobal { b.addWheel(.gradingGlobal, next.gradingGlobal) }
        if prev.gradingBlending != next.gradingBlending { b.addF32(.gradingBlending, next.gradingBlending) }
        if prev.gradingBalance != next.gradingBalance { b.addF32(.gradingBalance, next.gradingBalance) }
        if prev.hsl != next.hsl { b.addHslAll(next.hsl) }

        if next.mode == .sdr {
            if prev.calShadowTint != next.calShadowTint { b.addF32(.calShadowTint, next.calShadowTint) }
            if prev.calRedHue != next.calRedHue { b.addF32(.calRedHue, next.calRedHue) }
            if prev.calRedSat != next.calRedSat { b.addF32(.calRedSat, next.calRedSat) }
            if prev.calGreenHue != next.calGreenHue { b.addF32(.calGreenHue, next.calGreenHue) }
            if prev.calGreenSat != next.calGreenSat { b.addF32(.calGreenSat, next.calGreenSat) }
            if prev.calBlueHue != next.calBlueHue { b.addF32(.calBlueHue, next.calBlueHue) }
            if prev.calBlueSat != next.calBlueSat { b.addF32(.calBlueSat, next.calBlueSat) }
            if prev.pointColorSwatches != next.pointColorSwatches { b.addPointColor(next.pointColorSwatches) }
            if prev.selectiveColorMethod != next.selectiveColorMethod || prev.selectiveColorBands != next.selectiveColorBands {
                b.addSelectiveColor(method: next.selectiveColorMethod, bands: next.selectiveColorBands)
            }
            if prev.bwEnabled != next.bwEnabled { b.addBool(.bwEnabled, next.bwEnabled) }
            if prev.bwWeights != next.bwWeights { b.addBwMixer(next.bwWeights) }
        }

        if prev.vignetteAmount != next.vignetteAmount { b.addF32(.vignetteAmount, next.vignetteAmount) }
        if prev.vignetteMidpoint != next.vignetteMidpoint { b.addF32(.vignetteMidpoint, next.vignetteMidpoint) }
        if prev.vignetteRoundness != next.vignetteRoundness { b.addF32(.vignetteRoundness, next.vignetteRoundness) }
        if prev.vignetteFeather != next.vignetteFeather { b.addF32(.vignetteFeather, next.vignetteFeather) }
        if prev.vignetteHighlights != next.vignetteHighlights { b.addF32(.vignetteHighlights, next.vignetteHighlights) }
        if prev.grainAmount != next.grainAmount { b.addF32(.grainAmount, next.grainAmount) }
        if prev.grainSize != next.grainSize { b.addF32(.grainSize, next.grainSize) }
        if prev.grainRoughness != next.grainRoughness { b.addF32(.grainRoughness, next.grainRoughness) }
        if next.mode == .sdr {
            if prev.grainToneCurve != next.grainToneCurve { b.addU32(.grainToneCurve, next.grainToneCurve) }
            if prev.grainFormatPreset != next.grainFormatPreset { b.addU32(.grainFormatPreset, next.grainFormatPreset) }
            if prev.atmosphereClarity != next.atmosphereClarity { b.addF32(.atmosphereClarity, next.atmosphereClarity) }
            if prev.atmosphereDehaze != next.atmosphereDehaze { b.addF32(.atmosphereDehaze, next.atmosphereDehaze) }
            if prev.atmosphereTexture != next.atmosphereTexture { b.addF32(.atmosphereTexture, next.atmosphereTexture) }
            if prev.halationAmount != next.halationAmount { b.addF32(.halationAmount, next.halationAmount) }
            if prev.halationThreshold != next.halationThreshold { b.addF32(.halationThreshold, next.halationThreshold) }
            if prev.halationRadius != next.halationRadius { b.addF32(.halationRadius, next.halationRadius) }
            if prev.halationHue != next.halationHue { b.addF32(.halationHue, next.halationHue) }
            if prev.bloomAmount != next.bloomAmount { b.addF32(.bloomAmount, next.bloomAmount) }
            if prev.bloomThreshold != next.bloomThreshold { b.addF32(.bloomThreshold, next.bloomThreshold) }
            if prev.bloomRadius != next.bloomRadius { b.addF32(.bloomRadius, next.bloomRadius) }
            if prev.sharpening != next.sharpening { b.addF32(.sharpening, next.sharpening) }
            if prev.sharpenV2Luminance != next.sharpenV2Luminance { b.addBool(.sharpenV2Luminance, next.sharpenV2Luminance) }
            if prev.sharpenV2Radius != next.sharpenV2Radius { b.addF32(.sharpenV2Radius, next.sharpenV2Radius) }
            if prev.sharpenV2Detail != next.sharpenV2Detail { b.addF32(.sharpenV2Detail, next.sharpenV2Detail) }
            if prev.sharpenV2Masking != next.sharpenV2Masking { b.addF32(.sharpenV2Masking, next.sharpenV2Masking) }
            if prev.rawNoiseReduction != next.rawNoiseReduction { b.addI32(.rawNoiseReduction, next.rawNoiseReduction) }
            if prev.chromaDenoise != next.chromaDenoise { b.addI32(.chromaDenoise, next.chromaDenoise) }
            if prev.waveletEnabled != next.waveletEnabled || prev.waveletLuma != next.waveletLuma ||
                prev.waveletChroma != next.waveletChroma || prev.waveletCoarse != next.waveletCoarse {
                b.addWavelet(enabled: next.waveletEnabled, luma: next.waveletLuma, chroma: next.waveletChroma, coarse: next.waveletCoarse)
            }
            if prev.hasAiDenoiseBlend != next.hasAiDenoiseBlend || prev.aiDenoiseBlend != next.aiDenoiseBlend {
                if next.hasAiDenoiseBlend {
                    b.addF32(.aiDenoiseBlend, next.aiDenoiseBlend)
                } else {
                    b.addNull(.aiDenoiseBlend, .f32)
                }
            }
            if prev.aiDenoiseMode != next.aiDenoiseMode {
                b.addU32(.aiDenoiseMode, next.aiDenoiseMode)
            }
        }

        if prev.cropX != next.cropX { b.addF32(.cropX, next.cropX) }
        if prev.cropY != next.cropY { b.addF32(.cropY, next.cropY) }
        if prev.cropWidth != next.cropWidth { b.addF32(.cropWidth, next.cropWidth) }
        if prev.cropHeight != next.cropHeight { b.addF32(.cropHeight, next.cropHeight) }
        if prev.quarterTurns != next.quarterTurns { b.addI32(.quarterTurns, next.quarterTurns) }
        if prev.flipHorizontal != next.flipHorizontal { b.addBool(.flipHorizontal, next.flipHorizontal) }
        if prev.flipVertical != next.flipVertical { b.addBool(.flipVertical, next.flipVertical) }
        if prev.straightenDegrees != next.straightenDegrees { b.addF32(.straightenDegrees, next.straightenDegrees) }
        if prev.perspectiveHorizontal != next.perspectiveHorizontal { b.addF32(.perspectiveHorizontal, next.perspectiveHorizontal) }
        if prev.perspectiveVertical != next.perspectiveVertical { b.addF32(.perspectiveVertical, next.perspectiveVertical) }

        if next.mode == .sdr {
            if prev.lensDistortion != next.lensDistortion { b.addBool(.lensDistortion, next.lensDistortion) }
            if prev.lensTca != next.lensTca { b.addBool(.lensTca, next.lensTca) }
            if prev.lensVignetting != next.lensVignetting { b.addBool(.lensVignetting, next.lensVignetting) }
            if prev.lensAutoCrop != next.lensAutoCrop { b.addBool(.lensAutoCrop, next.lensAutoCrop) }
            if prev.lensProfileId != next.lensProfileId { b.addOptUtf8(.lensProfileId, next.lensProfileId) }
            if prev.defringePurpleAmount != next.defringePurpleAmount { b.addF32(.defringePurpleAmount, next.defringePurpleAmount) }
            if prev.defringePurpleHue != next.defringePurpleHue { b.addF32(.defringePurpleHue, next.defringePurpleHue) }
            if prev.defringeGreenAmount != next.defringeGreenAmount { b.addF32(.defringeGreenAmount, next.defringeGreenAmount) }
            if prev.defringeGreenHue != next.defringeGreenHue { b.addF32(.defringeGreenHue, next.defringeGreenHue) }
            if prev.localMasks != next.localMasks {
                if next.localMasks.isEmpty {
                    b.addNull(.localMasks, .blob)
                } else {
                    b.addLocalMasks(next.localMasks)
                }
            }
            if prev.spotHeal != next.spotHeal {
                if next.spotHeal.isEmpty {
                    b.addNull(.spotHeal, .blob)
                } else {
                    b.addSpotHeal(next.spotHeal)
                }
            }
        } else {
            if prev.hdrProcessingVersion != next.hdrProcessingVersion { b.addU32(.hdrProcessingVersion, next.hdrProcessingVersion) }
            if prev.hdrInputType != next.hdrInputType { b.addU32(.hdrInputType, next.hdrInputType) }
            if prev.hdrRelativeTemp != next.hdrRelativeTemp { b.addF32(.hdrRelativeTemp, next.hdrRelativeTemp) }
            if prev.hdrRelativeTint != next.hdrRelativeTint { b.addF32(.hdrRelativeTint, next.hdrRelativeTint) }
            if prev.hdrPeakLimitEv != next.hdrPeakLimitEv { b.addF32(.hdrPeakLimitEv, next.hdrPeakLimitEv) }
            if prev.hdrSdrExposureEv != next.hdrSdrExposureEv { b.addF32(.hdrSdrExposureEv, next.hdrSdrExposureEv) }
            if prev.hdrSdrContrast != next.hdrSdrContrast { b.addF32(.hdrSdrContrast, next.hdrSdrContrast) }
            if prev.hdrSdrSaturation != next.hdrSdrSaturation { b.addF32(.hdrSdrSaturation, next.hdrSdrSaturation) }
            if prev.hdrSharpening != next.hdrSharpening { b.addF32(.hdrSharpening, next.hdrSharpening) }
            if prev.hdrClarity != next.hdrClarity { b.addF32(.hdrClarity, next.hdrClarity) }
            if prev.hdrDehaze != next.hdrDehaze { b.addF32(.hdrDehaze, next.hdrDehaze) }
            if prev.hdrDenoise != next.hdrDenoise { b.addF32(.hdrDenoise, next.hdrDenoise) }
            if prev.hdrLookSha256 != next.hdrLookSha256 { b.addOptUtf8(.hdrLookSha256, next.hdrLookSha256) }
            if prev.hdrOutputEnabled != next.hdrOutputEnabled { b.addBool(.hdrOutputEnabled, next.hdrOutputEnabled) }
            if prev.hdrBaseColor != next.hdrBaseColor { b.addU32(.hdrBaseColor, next.hdrBaseColor) }

            if prev.hdrCamDevPresent != next.hdrCamDevPresent {
                b.addBool(.hdrCamDevPresent, next.hdrCamDevPresent)
                if next.hdrCamDevPresent {
                    addHdrCamDev(&b, next)
                    RFB1CaptureSharpening.appendAfterHdrCamDevEnable(to: &b, prevRawDetail: prev.hdrCamDevRawDetail != 0, prev: prev.hdrCamDevCaptureSharpening, nextRawDetail: next.hdrCamDevRawDetail != 0, next: next.hdrCamDevCaptureSharpening)
                }
            } else if next.hdrCamDevPresent {
                if prev.hdrCamDevWbMode != next.hdrCamDevWbMode { b.addU32(.hdrCamDevWbMode, next.hdrCamDevWbMode) }
                if prev.hdrCamDevTemperature != next.hdrCamDevTemperature { b.addF32(.hdrCamDevTemperature, next.hdrCamDevTemperature) }
                if prev.hdrCamDevTint != next.hdrCamDevTint { b.addF32(.hdrCamDevTint, next.hdrCamDevTint) }
                if prev.hdrCamDevExposureRef != next.hdrCamDevExposureRef { b.addU32(.hdrCamDevExposureRef, next.hdrCamDevExposureRef) }
                if prev.hdrCamDevFbddLevel != next.hdrCamDevFbddLevel { b.addU32(.hdrCamDevFbddLevel, next.hdrCamDevFbddLevel) }
                if prev.hdrCamDevLensDistortion != next.hdrCamDevLensDistortion { b.addBool(.hdrCamDevLensDistortion, next.hdrCamDevLensDistortion) }
                if prev.hdrCamDevLensTca != next.hdrCamDevLensTca { b.addBool(.hdrCamDevLensTca, next.hdrCamDevLensTca) }
                if prev.hdrCamDevLensVignetting != next.hdrCamDevLensVignetting { b.addBool(.hdrCamDevLensVignetting, next.hdrCamDevLensVignetting) }
                if prev.hdrCamDevLensAutoCrop != next.hdrCamDevLensAutoCrop { b.addBool(.hdrCamDevLensAutoCrop, next.hdrCamDevLensAutoCrop) }
                if prev.hdrCamDevLensProfileId != next.hdrCamDevLensProfileId { b.addOptUtf8(.hdrCamDevLensProfileId, next.hdrCamDevLensProfileId) }
                if prev.hdrCamDevCameraProfilePath != next.hdrCamDevCameraProfilePath { b.addOptUtf8(.hdrCamDevCameraProfilePath, next.hdrCamDevCameraProfilePath) }
                if prev.hdrCamDevCameraProfileSha256 != next.hdrCamDevCameraProfileSha256 { b.addOptUtf8(.hdrCamDevCameraProfileSha256, next.hdrCamDevCameraProfileSha256) }
                if prev.hdrCamDevUseAi != next.hdrCamDevUseAi { b.addBool(.hdrCamDevUseAi, next.hdrCamDevUseAi) }
                if prev.hdrCamDevProcessingVersion != next.hdrCamDevProcessingVersion {
                    if let v = next.hdrCamDevProcessingVersion {
                        b.addU32(.hdrCamDevProcessingVersion, v)
                    } else {
                        b.addNull(.hdrCamDevProcessingVersion, .u32)
                    }
                }
                RFB1CaptureSharpening.appendPatch(to: &b, prevRawDetail: prev.hdrCamDevRawDetail != 0, prev: prev.hdrCamDevCaptureSharpening, nextRawDetail: next.hdrCamDevRawDetail != 0, next: next.hdrCamDevCaptureSharpening, hdrCamDev: true)
            }
        }
        return b.recordCount > 0 ? b.build() : nil
    }

    private static func addHdrCamDev(_ b: inout FrameWriter, _ s: RFB1Snapshot) {
        b.addU32(.hdrCamDevWbMode, s.hdrCamDevWbMode)
        b.addF32(.hdrCamDevTemperature, s.hdrCamDevTemperature)
        b.addF32(.hdrCamDevTint, s.hdrCamDevTint)
        b.addU32(.hdrCamDevExposureRef, s.hdrCamDevExposureRef)
        b.addU32(.hdrCamDevFbddLevel, s.hdrCamDevFbddLevel)
        b.addBool(.hdrCamDevLensDistortion, s.hdrCamDevLensDistortion)
        b.addBool(.hdrCamDevLensTca, s.hdrCamDevLensTca)
        b.addBool(.hdrCamDevLensVignetting, s.hdrCamDevLensVignetting)
        b.addBool(.hdrCamDevLensAutoCrop, s.hdrCamDevLensAutoCrop)
        b.addOptUtf8(.hdrCamDevLensProfileId, s.hdrCamDevLensProfileId)
        b.addOptUtf8(.hdrCamDevCameraProfilePath, s.hdrCamDevCameraProfilePath)
        b.addOptUtf8(.hdrCamDevCameraProfileSha256, s.hdrCamDevCameraProfileSha256)
        b.addBool(.hdrCamDevUseAi, s.hdrCamDevUseAi)
        if let v = s.hdrCamDevProcessingVersion {
            b.addU32(.hdrCamDevProcessingVersion, v)
        } else {
            b.addNull(.hdrCamDevProcessingVersion, .u32)
        }
        RFB1CaptureSharpening.appendFull(to: &b, rawDetail: s.hdrCamDevRawDetail != 0, settings: s.hdrCamDevCaptureSharpening, hdrCamDev: true)
    }
}

public final class RFB1SessionChannelState: @unchecked Sendable {
    private let lock = NSLock()
    private var committed: RFB1Snapshot?

    public init() {}

    public func invalidate() {
        lock.lock()
        committed = nil
        lock.unlock()
    }

    @discardableResult
    public func apply(_ target: RFB1Snapshot, applyFrame: (UnsafePointer<UInt8>, Int) -> sony2fuji_status) -> sony2fuji_status {
        lock.lock()
        defer { lock.unlock() }
        let frame: Data?
        if let previous = committed, previous.mode == target.mode {
            frame = RFB1ParamEncoder.encodePatch(from: previous, to: target)
        } else {
            frame = RFB1ParamEncoder.encodeFullSnapshot(target)
        }
        guard let frame else { return SONY2FUJI_STATUS_OK }
        let status: sony2fuji_status = frame.withUnsafeBytes { raw in
            guard let ptr = raw.baseAddress?.assumingMemoryBound(to: UInt8.self) else {
                return SONY2FUJI_STATUS_INVALID_ARGUMENT
            }
            return applyFrame(ptr, raw.count)
        }
        if status == SONY2FUJI_STATUS_OK {
            committed = target
        }
        return status
    }
}

private func normalize0(_ v: Float) -> Float { v == 0 ? 0 : v }
private func normalize0(_ v: Double) -> Double { v == 0 ? 0 : v }

internal struct FrameWriter {
    let op: RFB1Op
    let mode: RFB1Mode
    private(set) var recordCount: UInt32 = 0
    private var payload = Data()

    init(op: RFB1Op, mode: RFB1Mode) {
        self.op = op
        self.mode = mode
    }

    mutating func addRawRecord(tag: RFB1Tag, type: RFB1ValueType, flags: UInt8, bytes: UnsafeRawBufferPointer?) {
        appendU16(&payload, tag.rawValue)
        payload.append(type.rawValue)
        payload.append(flags)
        let len = UInt32(bytes?.count ?? 0)
        appendU32(&payload, len)
        if let base = bytes?.baseAddress, len > 0 {
            payload.append(base.assumingMemoryBound(to: UInt8.self), count: Int(len))
        }
        recordCount += 1
    }

    mutating func addBool(_ tag: RFB1Tag, _ value: Bool) {
        var b: UInt8 = value ? 1 : 0
        withUnsafeBytes(of: &b) { addRawRecord(tag: tag, type: .bool, flags: 0, bytes: $0) }
    }

    mutating func addU32(_ tag: RFB1Tag, _ value: UInt32) {
        var v = value.littleEndian
        withUnsafeBytes(of: &v) { addRawRecord(tag: tag, type: .u32, flags: 0, bytes: $0) }
    }

    mutating func addI32(_ tag: RFB1Tag, _ value: Int32) {
        var v = value.littleEndian
        withUnsafeBytes(of: &v) { addRawRecord(tag: tag, type: .i32, flags: 0, bytes: $0) }
    }

    mutating func addF32(_ tag: RFB1Tag, _ value: Float) {
        var v = normalize0(value).bitPattern.littleEndian
        withUnsafeBytes(of: &v) { addRawRecord(tag: tag, type: .f32, flags: 0, bytes: $0) }
    }

    mutating func addUtf8(_ tag: RFB1Tag, _ value: String) {
        let data = Data(value.utf8)
        data.withUnsafeBytes { addRawRecord(tag: tag, type: .utf8, flags: 0, bytes: $0) }
    }

    mutating func addOptUtf8(_ tag: RFB1Tag, _ value: String?) {
        if let value, !value.isEmpty {
            addUtf8(tag, value)
        } else {
            addNull(tag, .utf8)
        }
    }

    mutating func addNull(_ tag: RFB1Tag, _ type: RFB1ValueType) {
        addRawRecord(tag: tag, type: type, flags: 0x01, bytes: nil)
    }

    mutating func addBlob(_ tag: RFB1Tag, _ data: Data) {
        data.withUnsafeBytes { addRawRecord(tag: tag, type: .blob, flags: 0, bytes: $0) }
    }

    mutating func addToneCurve(_ tag: RFB1Tag, _ curve: RFB1CurveShape) {
        var buf = Data()
        buf.reserveCapacity(8 + curve.points.count * 16)
        appendU32(&buf, curve.mode)
        appendU32(&buf, UInt32(curve.points.count))
        for p in curve.points.prefix(33) {
            appendF64(&buf, p.x)
            appendF64(&buf, p.y)
        }
        addBlob(tag, buf)
    }

    mutating func addParametricCurve(_ p: RFB1ParametricCurve) {
        var buf = Data()
        buf.reserveCapacity(28)
        appendF32(&buf, p.highlights)
        appendF32(&buf, p.lights)
        appendF32(&buf, p.darks)
        appendF32(&buf, p.shadows)
        appendF32(&buf, p.splitShadow)
        appendF32(&buf, p.splitMidtone)
        appendF32(&buf, p.splitHighlight)
        addBlob(.parametricCurve, buf)
    }

    mutating func addWheel(_ tag: RFB1Tag, _ w: RFB1Wheel) {
        var buf = Data()
        buf.reserveCapacity(12)
        appendF32(&buf, w.hue)
        appendF32(&buf, w.saturation)
        appendF32(&buf, w.luminance)
        addBlob(tag, buf)
    }

    mutating func addHslAll(_ h: RFB1Hsl) {
        var buf = Data()
        buf.reserveCapacity(96)
        for v in h.hue.prefix(8) { appendF32(&buf, v) }
        for v in h.saturation.prefix(8) { appendF32(&buf, v) }
        for v in h.lightness.prefix(8) { appendF32(&buf, v) }
        addBlob(.hslAll, buf)
    }

    mutating func addPointColor(_ swatches: [RFB1PointColorSwatch]) {
        var buf = Data()
        buf.reserveCapacity(4 + swatches.count * 48)
        appendU32(&buf, UInt32(swatches.count))
        for s in swatches {
            appendF32(&buf, s.srcHue)
            appendF32(&buf, s.srcSaturation)
            appendF32(&buf, s.srcLuminance)
            appendF32(&buf, s.hueShift)
            appendF32(&buf, s.saturationShift)
            appendF32(&buf, s.luminanceShift)
            appendF32(&buf, s.variance)
            appendF32(&buf, s.range)
            appendF32(&buf, s.hueRange)
            appendF32(&buf, s.satRange)
            appendF32(&buf, s.lumRange)
            buf.append(s.enabled ? 1 : 0)
            buf.append(0); buf.append(0); buf.append(0)
        }
        addBlob(.pointColor, buf)
    }

    mutating func addSelectiveColor(method: UInt32, bands: [RFB1SelectiveBand]) {
        var buf = Data()
        buf.reserveCapacity(148)
        appendU32(&buf, method)
        for b in bands.prefix(9) {
            appendF32(&buf, b.cyan)
            appendF32(&buf, b.magenta)
            appendF32(&buf, b.yellow)
            appendF32(&buf, b.black)
        }
        addBlob(.selectiveColor, buf)
    }

    mutating func addBwMixer(_ weights: [Float]) {
        var buf = Data()
        buf.reserveCapacity(32)
        for w in weights.prefix(8) { appendF32(&buf, w) }
        addBlob(.bwMixer, buf)
    }

    mutating func addWavelet(enabled: Bool, luma: Float, chroma: Float, coarse: Float) {
        var buf = Data()
        buf.reserveCapacity(16)
        appendU32(&buf, enabled ? 1 : 0)
        appendF32(&buf, luma)
        appendF32(&buf, chroma)
        appendF32(&buf, coarse)
        addBlob(.waveletDenoise, buf)
    }

    mutating func addLocalMasks(_ localMasks: LocalMaskStackSettings) {
        var buf = Data()
        appendU32(&buf, 1)
        appendU32(&buf, UInt32(localMasks.layers.count))
        for layer in localMasks.layers {
            appendLabel(&buf, layer.id)
            appendLabel(&buf, layer.name)
            let flags: UInt8 = (layer.enabled ? 0x01 : 0) | (layer.inverted ? 0x02 : 0)
            buf.append(flags)
            appendF32(&buf, Float(layer.amount))
            appendU32(&buf, UInt32(layer.components.count))
            for comp in layer.components {
                appendLabel(&buf, comp.id)
                let kindCode: UInt32
                switch comp.kind {
                case .linearGradient: kindCode = 0
                case .radialGradient: kindCode = 1
                case .brush: kindCode = 2
                case .luminanceRange: kindCode = 3
                case .colorRange: kindCode = 4
                case .lowSatProtect: kindCode = 5
                case .raster: kindCode = 6
                }
                appendU32(&buf, kindCode)
                let opCode: UInt32
                switch comp.op {
                case .add: opCode = 0
                case .subtract: opCode = 1
                case .intersect: opCode = 2
                }
                appendU32(&buf, opCode)
                let cflags: UInt8 = (comp.enabled ? 0x01 : 0) | (comp.inverted ? 0x02 : 0)
                buf.append(cflags)
                appendF32(&buf, Float(comp.opacity))
                switch comp.payload {
                case .linear(let l):
                    appendF32(&buf, Float(l.start.x))
                    appendF32(&buf, Float(l.start.y))
                    appendF32(&buf, Float(l.end.x))
                    appendF32(&buf, Float(l.end.y))
                    appendF32(&buf, Float(l.feather))
                case .radial(let r):
                    appendF32(&buf, Float(r.center.x))
                    appendF32(&buf, Float(r.center.y))
                    appendF32(&buf, Float(r.radiusX))
                    appendF32(&buf, Float(r.radiusY))
                    appendF32(&buf, Float(r.rotationDeg))
                    appendF32(&buf, Float(r.feather))
                    appendF32(&buf, Float(r.midpoint))
                case .brush(let brush):
                    appendU32(&buf, UInt32(brush.strokes.count))
                    for bs in brush.strokes {
                        appendF32(&buf, Float(bs.radius))
                        appendF32(&buf, Float(bs.feather))
                        appendF32(&buf, Float(bs.flow))
                        appendF32(&buf, Float(bs.density))
                        let sflags: UInt8 = (bs.autoMask ? 0x01 : 0) | (bs.erase ? 0x02 : 0)
                        buf.append(sflags)
                        appendU32(&buf, UInt32(bs.points.count))
                        for pt in bs.points {
                            appendF32(&buf, Float(pt.x))
                            appendF32(&buf, Float(pt.y))
                        }
                    }
                case .luminanceRange(let lr):
                    appendF32(&buf, Float(lr.low))
                    appendF32(&buf, Float(lr.high))
                    appendF32(&buf, Float(lr.lowFeather))
                    appendF32(&buf, Float(lr.highFeather))
                case .colorRange(let cr):
                    let hue = Float(cr.srcHue)
                    appendF32(&buf, hue >= 360 ? 0 : hue)
                    appendF32(&buf, Float(cr.srcSaturation))
                    appendF32(&buf, Float(cr.srcLuminance))
                    appendF32(&buf, Float(cr.range))
                    appendF32(&buf, Float(cr.hueRange))
                    appendF32(&buf, Float(cr.satRange))
                    appendF32(&buf, Float(cr.lumRange))
                case .lowSatProtect(let lsp):
                    appendF32(&buf, Float(lsp.threshold))
                    appendF32(&buf, Float(lsp.feather))
                    appendF32(&buf, Float(lsp.strength))
                case .raster(let raster):
                    appendU32(&buf, UInt32(raster.width))
                    appendU32(&buf, UInt32(raster.height))
                    appendF32(&buf, Float(raster.feather))
                    for edge in raster.rect.edges { appendF32(&buf, Float(edge)) }
                    appendLabel(&buf, raster.source ?? "")
                    appendLabel(&buf, raster.data)
                }
            }
            let adj = layer.adjustments
            appendF32(&buf, Float(adj.exposureEv))
            appendF32(&buf, Float(adj.contrast))
            appendF32(&buf, Float(adj.highlights))
            appendF32(&buf, Float(adj.shadows))
            appendF32(&buf, Float(adj.blackPoint))
            appendF32(&buf, Float(adj.whitePoint))
            appendF32(&buf, Float(adj.temperature))
            appendF32(&buf, Float(adj.tint))
            appendF32(&buf, Float(adj.saturation))
            appendF32(&buf, Float(adj.hueShift))
            appendF32(&buf, Float(adj.texture))
            appendF32(&buf, Float(adj.clarity))
            appendF32(&buf, Float(adj.dehaze))
            appendF32(&buf, Float(adj.sharpening))
            appendF32(&buf, Float(adj.denoise))
            let tcMode: UInt32 = adj.toneCurve.mode == .custom ? 1 : 0
            appendU32(&buf, tcMode)
            let tcCount: UInt32 = tcMode == 1 ? UInt32(min(adj.toneCurve.points.count, 33)) : 0
            appendU32(&buf, tcCount)
            for pt in adj.toneCurve.points.prefix(Int(tcCount)) {
                appendF64(&buf, pt.x)
                appendF64(&buf, pt.y)
            }
        }
        addBlob(.localMasks, buf)
    }

    mutating func addSpotHeal(_ spotHeal: SpotHealSettings) {
        var buf = Data()
        appendU32(&buf, 1)
        appendU32(&buf, UInt32(spotHeal.items.count))
        for item in spotHeal.items {
            appendLabel(&buf, item.id)
            buf.append(item.mode == .clone ? 1 : 0)
            buf.append(item.shape == .stroke ? 1 : 0)
            buf.append(item.sourceMode == .manual ? 1 : 0)
            buf.append(item.enabled ? 1 : 0)
            appendF32(&buf, Float(item.radius))
            appendF32(&buf, Float(item.feather))
            appendF32(&buf, Float(item.opacity))
            appendF32(&buf, Float(item.target.x))
            appendF32(&buf, Float(item.target.y))
            appendF32(&buf, Float(item.source.x))
            appendF32(&buf, Float(item.source.y))
            let pts = item.shape == .stroke ? item.points : []
            appendU32(&buf, UInt32(pts.count))
            for pt in pts {
                appendF32(&buf, Float(pt.x))
                appendF32(&buf, Float(pt.y))
            }
        }
        addBlob(.spotHeal, buf)
    }

    private func appendLabel(_ d: inout Data, _ s: String) {
        appendU32(&d, UInt32(s.utf8.count))
        d.append(contentsOf: s.utf8)
    }

    func build() -> Data {
        var out = Data()
        out.reserveCapacity(16 + payload.count)
        out.append(contentsOf: [0x52, 0x46, 0x42, 0x31])
        appendU16(&out, 1)
        let modeFlags = op.rawValue | (mode == .hdr ? 0x0004 : 0)
        appendU16(&out, modeFlags)
        appendU32(&out, recordCount)
        appendU32(&out, UInt32(payload.count))
        out.append(payload)
        return out
    }
}

private func appendU16(_ d: inout Data, _ v: UInt16) {
    var le = v.littleEndian
    withUnsafeBytes(of: &le) { d.append(contentsOf: $0) }
}

private func appendU32(_ d: inout Data, _ v: UInt32) {
    var le = v.littleEndian
    withUnsafeBytes(of: &le) { d.append(contentsOf: $0) }
}

private func appendF32(_ d: inout Data, _ v: Float) {
    appendU32(&d, normalize0(v).bitPattern)
}

private func appendF64(_ d: inout Data, _ v: Double) {
    var le = normalize0(v).bitPattern.littleEndian
    withUnsafeBytes(of: &le) { d.append(contentsOf: $0) }
}
