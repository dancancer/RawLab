import Foundation

public enum CanonicalEditRecipeError: Error, Equatable {
    case invalidToneControls
    case invalidAtmosphere
    case invalidToneCurve
    case invalidColorGrading
    case invalidHSL
    case invalidGeometry
    case invalidPhotoEffects
    case invalidWaveletDenoise
    case invalidChromaDenoise
    case invalidRawNoiseReduction
    case invalidWhiteBalance
    case invalidCameraCalibration
    case invalidPointColor
    case invalidSelectiveColor
    case invalidBwMixer
    case invalidSharpenV2
    case invalidFilmOptics
    case invalidOpticalDiffusion
    case invalidFilmEmulsion
    case invalidLensCorrection
    case invalidLocalMasks
    case invalidSpotHeal, invalidCaptureSharpening
}

public enum CanonicalEditRecipe {
    public struct State: Equatable {
        public var processing: ProcessingIdentity
        public var captureSharpening: CaptureSharpeningSettings
        public var rawDetail: Bool { get { captureSharpening.enabled } set { captureSharpening.enabled = newValue } }
        public var x3fMode: X3fMode
        public var exposureMode: String
        public var isRaster: Bool
        public var relativeTemperature: Double
        public var relativeTint: Double
        public var toneControls: ToneControlsSettings
        public var atmosphere: AtmosphereSettings
        public var toneCurve: ToneCurveSettings
        public var colorGrading: ColorGradingSettings
        public var hsl: HSLSettings
        public var geometry: GeometrySettings
        public var lensCorrection: LensCorrectionSettings
        public var photoEffects: PhotoEffectsSettings
        public var waveletDenoise: WaveletDenoiseSettings?
        public var chromaDenoise: Int
        public var rawNoiseReduction: Int
        public var outputSharpening: OutputSharpening
        public var outputFormat: ExportFormat?
        public var tiffCompression: TiffCompression
        public var exportColorSpace: ExportColorSpace
        public var cameraCalibration: CameraCalibrationSettings
        public var pointColor: PointColorSettings
        public var selectiveColor: SelectiveColorSettings
        public var bwMixer: BwMixerSettings
        public var sharpenV2: SharpenV2Settings
        public var filmOptics: FilmOpticsSettings
        public var opticalDiffusion: OpticalDiffusionSettings
        public var filmEmulsion: FilmEmulsionSettings
        public var localMasks: LocalMaskStackSettings
        public var spotHeal: SpotHealSettings
        /// WP4 相机输入配置（仅对 v4 普通 RAW 有效；`.dcpFile` 需提供已解析路径）。
        public var inputProfile: CameraInputProfileSettings?
        public var inputProfilePath: String?

        public init(
            processing: ProcessingIdentity = .current,
            rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil,
            x3fMode: X3fMode = .normal,
            exposureMode: String = "preview",
            isRaster: Bool = false,
            relativeTemperature: Double = 6500,
            relativeTint: Double = 0,
            toneControls: ToneControlsSettings = .init(),
            atmosphere: AtmosphereSettings = .init(),
            toneCurve: ToneCurveSettings = .init(),
            colorGrading: ColorGradingSettings = .init(),
            hsl: HSLSettings = .init(),
            geometry: GeometrySettings = .init(),
            lensCorrection: LensCorrectionSettings = .init(),
            photoEffects: PhotoEffectsSettings = .init(),
            waveletDenoise: WaveletDenoiseSettings? = nil,
            chromaDenoise: Int = 0,
            rawNoiseReduction: Int = 0,
            outputSharpening: OutputSharpening = .off,
            outputFormat: ExportFormat? = nil,
            tiffCompression: TiffCompression = .deflate,
            exportColorSpace: ExportColorSpace = .sRGB,
            cameraCalibration: CameraCalibrationSettings = .init(),
            pointColor: PointColorSettings = .init(),
            selectiveColor: SelectiveColorSettings = .init(),
            bwMixer: BwMixerSettings = .init(),
            sharpenV2: SharpenV2Settings = .init(),
            filmOptics: FilmOpticsSettings = .init(),
            opticalDiffusion: OpticalDiffusionSettings = .init(),
            filmEmulsion: FilmEmulsionSettings = .init(),
            localMasks: LocalMaskStackSettings = .init(),
            spotHeal: SpotHealSettings = .init(),
            inputProfile: CameraInputProfileSettings? = nil,
            inputProfilePath: String? = nil
        ) {
            self.processing = processing
            self.captureSharpening = captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail)
            self.x3fMode = x3fMode
            self.exposureMode = exposureMode
            self.isRaster = isRaster
            self.relativeTemperature = relativeTemperature
            self.relativeTint = relativeTint
            self.toneControls = toneControls
            self.atmosphere = atmosphere
            self.toneCurve = toneCurve
            self.colorGrading = colorGrading
            self.hsl = hsl
            self.geometry = geometry
            self.lensCorrection = lensCorrection
            self.photoEffects = photoEffects
            self.waveletDenoise = waveletDenoise
            self.chromaDenoise = chromaDenoise
            self.rawNoiseReduction = rawNoiseReduction
            self.outputSharpening = outputSharpening
            self.outputFormat = outputFormat
            self.tiffCompression = tiffCompression
            self.exportColorSpace = exportColorSpace
            self.cameraCalibration = cameraCalibration
            self.pointColor = pointColor
            self.selectiveColor = selectiveColor
            self.bwMixer = bwMixer
            self.sharpenV2 = sharpenV2
            self.filmOptics = filmOptics
            self.opticalDiffusion = opticalDiffusion
            self.filmEmulsion = filmEmulsion
            self.localMasks = localMasks
            self.spotHeal = spotHeal
            self.inputProfile = inputProfile
            self.inputProfilePath = inputProfilePath
        }

        public var hasV14Features: Bool {
            !cameraCalibration.isDefault || !pointColor.isDefault || !selectiveColor.isDefault
                || !bwMixer.isDefault || atmosphere.texture != 0 || !sharpenV2.isDefault
                || lensCorrection.hasDefringeSettings || !filmOptics.isDefault
                || photoEffects.grainToneCurve != .legacy || photoEffects.grainFormatPreset != .custom
        }

        public var hasV21Features: Bool {
            opticalDiffusion.enabled || filmEmulsion.enabled
        }

        public var hasV22Features: Bool {
            !localMasks.isEmpty || !spotHeal.isEmpty
        }

        public var effectiveCaptureSharpening: CaptureSharpeningSettings { (!isRaster && processing.supportsRawFrontEndV4) ? captureSharpening : .v4LegacyDefault }
        public var sendsCaptureSharpeningV27: Bool { !isRaster && processing.supportsRawFrontEndV4 && !captureSharpening.isLegacyV4Default && !captureSharpening.isLegacyV4SimpleOff }
        public var sendsRawDetailOff: Bool { !isRaster && processing.supportsRawFrontEndV4 && captureSharpening.isLegacyV4SimpleOff }

        public var hasV24OutputOptions: Bool {
            outputFormat == .tiff || tiffCompression != .deflate || exportColorSpace != .sRGB
        }

        fileprivate var outputPayload: OutputPayload? {
            guard outputSharpening != .off || hasV24OutputOptions else { return nil }
            return OutputPayload(
                path: nil,
                format: outputFormat?.rawValue,
                size: nil,
                outputSharpening: outputSharpening == .off ? nil : outputSharpening.rawValue,
                tiffCompression: (outputFormat == .tiff || tiffCompression != .deflate) ? tiffCompression.rawValue : nil,
                colorSpace: exportColorSpace != .sRGB ? exportColorSpace.rawValue : nil
            )
        }

        /// 只有 v4 RAW 且配置有效（dcp_file 需提供路径）时才发送 edits.input_profile（schema 25）。
        public var sendsInputProfile: Bool {
            guard !isRaster, processing.supportsRawFrontEndV4, let ip = inputProfile, ip.isValid else {
                return false
            }
            if ip.source == .dcpFile {
                return inputProfilePath?.isEmpty == false
            }
            return true
        }

        public var sendsNegativeScan: Bool {
            filmEmulsion.enabled && filmEmulsion.usesNegativeScan
        }
    }

    public static func processingSessionStateJSON(processingVersion: Int, aiDenoiseMode: AIDenoiseMode? = nil) -> String {
        let clampedVersion = min(ProcessingIdentity.maxSupportedVersion, max(1, processingVersion))
        let payload = SessionProcessingPayload(
            processing: .init(family: "rawlab", version: clampedVersion, quality: "standard"),
            aiDenoiseMode: aiDenoiseMode?.rawValue
        )
        let data = try! encoder.encode(payload)
        return String(decoding: data, as: UTF8.self)
    }

    public static func encode(_ state: State) throws -> String {
        guard state.toneControls.isValid else { throw CanonicalEditRecipeError.invalidToneControls }
        guard state.atmosphere.isValid else { throw CanonicalEditRecipeError.invalidAtmosphere }
        guard state.toneCurve.isValid else { throw CanonicalEditRecipeError.invalidToneCurve }
        guard state.colorGrading.isValid else { throw CanonicalEditRecipeError.invalidColorGrading }
        guard state.hsl.isValid else { throw CanonicalEditRecipeError.invalidHSL }
        guard state.geometry.isValid else { throw CanonicalEditRecipeError.invalidGeometry }
        guard state.lensCorrection.isValid else { throw CanonicalEditRecipeError.invalidLensCorrection }
        guard state.photoEffects.isValid else { throw CanonicalEditRecipeError.invalidPhotoEffects }
        guard state.cameraCalibration.isValid else { throw CanonicalEditRecipeError.invalidCameraCalibration }
        guard state.pointColor.isValid else { throw CanonicalEditRecipeError.invalidPointColor }
        guard state.selectiveColor.isValid else { throw CanonicalEditRecipeError.invalidSelectiveColor }
        guard state.bwMixer.isValid else { throw CanonicalEditRecipeError.invalidBwMixer }
        guard state.sharpenV2.isValid else { throw CanonicalEditRecipeError.invalidSharpenV2 }
        guard state.filmOptics.isValid else { throw CanonicalEditRecipeError.invalidFilmOptics }
        guard state.opticalDiffusion.isValid else { throw CanonicalEditRecipeError.invalidOpticalDiffusion }
        guard state.filmEmulsion.isValid else { throw CanonicalEditRecipeError.invalidFilmEmulsion }
        guard state.localMasks.isValid else { throw CanonicalEditRecipeError.invalidLocalMasks }
        guard state.spotHeal.isValid else { throw CanonicalEditRecipeError.invalidSpotHeal }; guard state.captureSharpening.isValid else { throw CanonicalEditRecipeError.invalidCaptureSharpening }
        if let wavelet = state.waveletDenoise {
            let valid = [wavelet.luma, wavelet.chroma, wavelet.coarse].allSatisfy {
                $0.isFinite && (0...100).contains($0)
            }
            guard valid else { throw CanonicalEditRecipeError.invalidWaveletDenoise }
        }
        guard (0...2).contains(state.chromaDenoise) else { throw CanonicalEditRecipeError.invalidChromaDenoise }
        guard (0...2).contains(state.rawNoiseReduction) else { throw CanonicalEditRecipeError.invalidRawNoiseReduction }

        let effectiveExposureMode = state.isRaster ? "sensor" : state.exposureMode
        let effectiveRawNR = state.isRaster ? 0 : state.rawNoiseReduction
        let profileID = state.lensCorrection.coreProfileID.isEmpty ? nil : state.lensCorrection.coreProfileID

        let channels: CurveChannelsPayload? = state.toneCurve.channels.isDefault ? nil : CurveChannelsPayload(
            red: CurveShapePayload(state.toneCurve.channels.red),
            green: CurveShapePayload(state.toneCurve.channels.green),
            blue: CurveShapePayload(state.toneCurve.channels.blue)
        )
        let rasterRelativeActive = state.isRaster && (state.relativeTemperature != 6500 || state.relativeTint != 0)
        if rasterRelativeActive {
            guard state.relativeTemperature.isFinite, (2000...50000).contains(state.relativeTemperature),
                  state.relativeTint.isFinite, (-150...150).contains(state.relativeTint) else {
                throw CanonicalEditRecipeError.invalidWhiteBalance
            }
        }
        let hasV12Features = state.toneCurve.hasV2Extensions || state.colorGrading.hasV2Extensions ||
            state.outputSharpening != .off || rasterRelativeActive
        let schemaVersion = effectiveExposureMode == "preview_display" ? 29 : (state.localMasks.containsRaster ? 28 : state.sendsCaptureSharpeningV27 ? 27 : (state.sendsNegativeScan ? 26 : (state.sendsInputProfile ? 25 : (state.hasV24OutputOptions ? 24 : (state.sendsRawDetailOff ? 23 : state.hasV22Features ? 22 : (state.hasV21Features ? 21 : (state.hasV14Features ? 20 : (state.toneCurve.hasFreeEndpointX ? 18 : hasV12Features ? 17 : (state.isRaster ? 5 : 7)))))))))
        let effectiveX3fMode: String? = state.isRaster ? nil : (state.sendsInputProfile ? X3fMode.legacy.rawValue : state.x3fMode.rawValue)
        let inputProfilePayload = state.sendsInputProfile ? state.inputProfile.map { InputProfilePayload($0, path: state.inputProfilePath) } : nil

        var payload = Payload(
            schemaVersion: schemaVersion,
            x3fMode: effectiveX3fMode,
            processing: .init(family: "rawlab", version: state.processing.version, quality: state.processing.quality),
            input: .init(path: nil, type: state.isRaster ? "raster" : "raw"),
            edits: .init(
                exposure: .init(mode: effectiveExposureMode, ev: 0, brightness: 1),
                whiteBalance: rasterRelativeActive
                    ? .init(mode: "relative", relativeTemperature: state.relativeTemperature, relativeTint: state.relativeTint)
                    : .init(mode: state.isRaster ? "none" : "camera"),
                look: .init(path: nil, strength: 1),
                geometry: .init(
                    crop: .init(
                        x: state.geometry.cropX,
                        y: state.geometry.cropY,
                        width: state.geometry.cropWidth,
                        height: state.geometry.cropHeight
                    ),
                    quarterTurns: state.geometry.quarterTurns,
                    flipHorizontal: state.geometry.flipHorizontal,
                    flipVertical: state.geometry.flipVertical,
                    straightenDegrees: state.geometry.straightenDegrees,
                    perspective: .init(
                        horizontal: state.geometry.perspectiveHorizontal,
                        vertical: state.geometry.perspectiveVertical
                    )
                ),
                tone: .init(
                    contrast: 1,
                    saturation: 1,
                    highlights: 0,
                    shadows: 0,
                    sCurve: 0,
                    blackPoint: state.toneControls.blackPoint / 100.0,
                    whitePoint: state.toneControls.whitePoint / 100.0,
                    curve: .init(
                        mode: state.toneCurve.mode.rawValue,
                        points: state.toneCurve.points.map { [$0.x, $0.y] },
                        channels: channels,
                        applyToLuminosity: state.toneCurve.applyToLuminosity ? true : nil,
                        parametric: state.toneCurve.parametric.isDefault ? nil : CurveParametricPayload(state.toneCurve.parametric)
                    )
                ),
                color: .init(state: state, vibrance: state.toneControls.vibrance / 100.0),
                colorGrading: .init(
                    shadows: WheelPayload(state.colorGrading.shadows),
                    midtones: WheelPayload(state.colorGrading.midtones),
                    highlights: WheelPayload(state.colorGrading.highlights),
                    global: state.colorGrading.global.isDefault ? nil : WheelPayload(state.colorGrading.global),
                    blending: state.colorGrading.blending == 50.0 ? nil : state.colorGrading.blending,
                    balance: state.colorGrading.balance == 0.0 ? nil : state.colorGrading.balance
                ),
                detail: .init(sharpening: 0, sharpenV2: state.sharpenV2),
                hsl: .init(
                    hue: state.hsl.hue,
                    saturation: state.hsl.saturation,
                    lightness: state.hsl.lightness
                ),
                effects: .init(state: state),
                denoise: .init(
                    rawLevel: effectiveRawNR,
                    chromaMode: state.chromaDenoise,
                    wavelet: state.waveletDenoise.map {
                        WaveletPayload(enabled: $0.enabled, luma: $0.luma, chroma: $0.chroma, coarse: $0.coarse)
                    },
                    aiDenoiseBlend: nil,
                    aiDenoiseMode: nil
                ),
                lensCorrection: .init(state.lensCorrection, profileId: profileID),
                masterRecipe: nil,
                opticalDiffusion: state.opticalDiffusion.enabled ? state.opticalDiffusion : nil,
                filmEmulsion: state.filmEmulsion.enabled ? state.filmEmulsion : nil,
                localMasks: state.localMasks.isEmpty ? nil : state.localMasks,
                spotHeal: state.spotHeal.isEmpty ? nil : state.spotHeal,
                inputProfile: inputProfilePayload, captureSharpening: state.captureSharpeningPayload
            ),
            output: state.outputPayload
        )
        if state.sendsRawDetailOff { payload.rawDetail = "off" }

        let data = try encoder.encode(payload)
        return String(decoding: data, as: UTF8.self)
    }

    public static func validateFileRecipeJSON(_ json: String) throws {
        if let backend = RawLabCoreBackends.editRecipe {
            try backend.validateJSON(json)
        }
    }

    public static func canonicalizeFileRecipeJSON(_ json: String) throws -> String {
        if let backend = RawLabCoreBackends.editRecipe {
            return try backend.canonicalizeJSON(json)
        }
        return json
    }

    public static func transferPayloadJSON(fromFileRecipeJSON recipeJSON: String) throws -> String? {
        guard let backend = RawLabCoreBackends.editRecipe else { return nil }
        return try backend.toTransferPayloadJSON(recipeJSON)
    }

    private static let encoder: JSONEncoder = {
        let encoder = JSONEncoder()
        encoder.outputFormatting = [.sortedKeys]
        return encoder
    }()

    private struct SessionProcessingPayload: Encodable {
        let processing: ProcessingPayload
        let aiDenoiseMode: String?

        enum CodingKeys: String, CodingKey {
            case processing
            case aiDenoiseMode = "ai_denoise_mode"
        }
    }

    private struct Payload: Encodable {
        let schemaVersion: Int
        let x3fMode: String?
        let processing: ProcessingPayload
        let input: InputPayload
        let edits: EditsPayload
        let output: OutputPayload?
        var rawDetail: String? = nil

        enum CodingKeys: String, CodingKey {
            case schemaVersion = "schema_version"
            case x3fMode = "x3f_mode"
            case rawDetail = "raw_detail"
            case processing, input, edits, output
        }
    }

    private struct ProcessingPayload: Encodable {
        let family: String
        let version: Int
        let quality: String
    }

    private struct InputPayload: Encodable {
        let path: String?
        let type: String
    }

    fileprivate struct OutputPayload: Encodable {
        let path: String?
        let format: String?
        let size: SizePayload?
        let outputSharpening: String?
        let tiffCompression: String?
        let colorSpace: String?

        enum CodingKeys: String, CodingKey {
            case path, format, size
            case outputSharpening = "output_sharpening"
            case tiffCompression = "tiff_compression"
            case colorSpace = "color_space"
        }
    }

    fileprivate struct SizePayload: Encodable {
        let mode: String
    }

    private struct MasterRecipePayload: Encodable {
        let active: Bool
        let strength: Double
        let customWb: Bool
        let temperatureKelvin: Double
        let tint: Double
        let uncalibratedFallback: String

        enum CodingKeys: String, CodingKey {
            case active, strength
            case customWb = "custom_wb"
            case temperatureKelvin = "temperature_kelvin"
            case tint
            case uncalibratedFallback = "uncalibrated_fallback"
        }
    }

    private struct EditsPayload: Encodable {
        let exposure: ExposurePayload
        let whiteBalance: WhiteBalancePayload
        let look: LookPayload
        let geometry: GeometryPayload?
        let tone: TonePayload?
        let color: ColorPayload?
        let colorGrading: ColorGradingPayload?
        let detail: DetailPayload
        let hsl: HSLPayload?
        let effects: EffectsPayload?
        let denoise: DenoisePayload?
        let lensCorrection: LensCorrectionPayload?
        let masterRecipe: MasterRecipePayload?
        let opticalDiffusion: OpticalDiffusionSettings?
        let filmEmulsion: FilmEmulsionSettings?
        let localMasks: LocalMaskStackSettings?
        let spotHeal: SpotHealSettings?
        let inputProfile: InputProfilePayload?; let captureSharpening: CanonicalCaptureSharpeningPayload?

        enum CodingKeys: String, CodingKey {
            case exposure
            case whiteBalance = "white_balance"
            case look, geometry, tone, color
            case colorGrading = "color_grading"
            case detail, hsl, effects, denoise
            case lensCorrection = "lens_correction"
            case masterRecipe = "master_recipe"
            case opticalDiffusion = "optical_diffusion"
            case filmEmulsion = "film_emulsion"
            case localMasks = "local_masks"
            case spotHeal = "spot_heal"
            case inputProfile = "input_profile", captureSharpening = "capture_sharpening"
        }
    }

    private struct InputProfilePayload: Encodable {
        let source: String
        let path: String?
        let sha256: String?
        let profileName: String?
        let uniqueCameraModel: String?
        let dngProfileIndex: Int?
        let hueSatMap: Bool
        let lookTable: Bool
        let toneCurve: Bool

        init(_ settings: CameraInputProfileSettings, path: String?) {
            self.source = settings.source.rawValue
            self.path = settings.source == .dcpFile ? path : nil
            self.sha256 = (settings.sha256?.isEmpty == false) ? settings.sha256 : nil
            self.profileName = (settings.profileName?.isEmpty == false) ? settings.profileName : nil
            self.uniqueCameraModel = (settings.uniqueCameraModel?.isEmpty == false) ? settings.uniqueCameraModel : nil
            self.dngProfileIndex = settings.source == .dngEmbedded ? settings.dngProfileIndex : nil
            self.hueSatMap = settings.hueSatMap
            self.lookTable = settings.lookTable
            self.toneCurve = settings.toneCurve
        }

        enum CodingKeys: String, CodingKey {
            case source, path, sha256
            case profileName = "profile_name"
            case uniqueCameraModel = "unique_camera_model"
            case dngProfileIndex = "dng_profile_index"
            case hueSatMap = "hue_sat_map"
            case lookTable = "look_table"
            case toneCurve = "tone_curve"
        }
    }

    private struct ExposurePayload: Encodable {
        let mode: String
        let ev: Double
        let brightness: Double
    }

    private struct WhiteBalancePayload: Encodable {
        let mode: String
        let temperatureKelvin: Double?
        let tint: Double?
        let relativeTemperature: Double?
        let relativeTint: Double?

        init(mode: String, temperatureKelvin: Double? = nil, tint: Double? = nil,
             relativeTemperature: Double? = nil, relativeTint: Double? = nil) {
            self.mode = mode
            self.temperatureKelvin = temperatureKelvin
            self.tint = tint
            self.relativeTemperature = relativeTemperature
            self.relativeTint = relativeTint
        }

        enum CodingKeys: String, CodingKey {
            case mode
            case temperatureKelvin = "temperature_kelvin"
            case tint
            case relativeTemperature = "relative_temperature"
            case relativeTint = "relative_tint"
        }
    }

    private struct LookPayload: Encodable {
        let path: String?
        let strength: Double
        func encode(to encoder: Encoder) throws {
            var container = encoder.container(keyedBy: CodingKeys.self)
            try container.encode(path, forKey: .path)
            try container.encode(strength, forKey: .strength)
        }
        enum CodingKeys: String, CodingKey { case path, strength }
    }

    private struct GeometryPayload: Encodable {
        let crop: CropPayload
        let quarterTurns: Int
        let flipHorizontal: Bool
        let flipVertical: Bool
        let straightenDegrees: Double
        let perspective: PerspectivePayload

        enum CodingKeys: String, CodingKey {
            case crop
            case quarterTurns = "quarter_turns"
            case flipHorizontal = "flip_horizontal"
            case flipVertical = "flip_vertical"
            case straightenDegrees = "straighten_degrees"
            case perspective
        }
    }

    private struct CropPayload: Encodable {
        let x: Double
        let y: Double
        let width: Double
        let height: Double
    }

    private struct PerspectivePayload: Encodable {
        let horizontal: Double
        let vertical: Double
    }

    private struct TonePayload: Encodable {
        let contrast: Double
        let saturation: Double
        let highlights: Double
        let shadows: Double
        let sCurve: Double
        let blackPoint: Double
        let whitePoint: Double
        let curve: CurvePayload

        enum CodingKeys: String, CodingKey {
            case contrast, saturation, highlights, shadows
            case sCurve = "s_curve"
            case blackPoint = "black_point"
            case whitePoint = "white_point"
            case curve
        }
    }

    private struct CurveShapePayload: Encodable {
        let mode: String
        let points: [[Double]]
        init(_ shape: ToneCurveShape) {
            mode = shape.mode.rawValue
            points = shape.points.map { [$0.x, $0.y] }
        }
    }

    private struct CurveChannelsPayload: Encodable {
        let red: CurveShapePayload
        let green: CurveShapePayload
        let blue: CurveShapePayload
    }

    private struct CurveParametricPayload: Encodable {
        let highlights: Double
        let lights: Double
        let darks: Double
        let shadows: Double
        let splitShadow: Double
        let splitMidtone: Double
        let splitHighlight: Double

        init(_ p: ToneCurveParametric) {
            highlights = p.highlights
            lights = p.lights
            darks = p.darks
            shadows = p.shadows
            splitShadow = p.splitShadow
            splitMidtone = p.splitMidtone
            splitHighlight = p.splitHighlight
        }

        enum CodingKeys: String, CodingKey {
            case highlights, lights, darks, shadows
            case splitShadow = "split_shadow"
            case splitMidtone = "split_midtone"
            case splitHighlight = "split_highlight"
        }
    }

    private struct CurvePayload: Encodable {
        let mode: String
        let points: [[Double]]
        let channels: CurveChannelsPayload?
        let applyToLuminosity: Bool?
        let parametric: CurveParametricPayload?

        enum CodingKeys: String, CodingKey {
            case mode, points, channels
            case applyToLuminosity = "apply_to_luminosity"
            case parametric
        }
    }

    private struct ColorPayload: Encodable {
        let vibrance: Double
        let calibration: CalibrationPayload?
        let pointColor: PointColorPayload?
        let selectiveColor: SelectiveColorPayload?
        let bw: BwPayload?

        init(state: State, vibrance: Double) {
            self.vibrance = vibrance
            self.calibration = state.cameraCalibration.isDefault ? nil : CalibrationPayload(state.cameraCalibration)
            self.pointColor = state.pointColor.isDefault ? nil : PointColorPayload(state.pointColor)
            self.selectiveColor = state.selectiveColor.isDefault ? nil : SelectiveColorPayload(state.selectiveColor)
            self.bw = state.bwMixer.isDefault ? nil : BwPayload(state.bwMixer)
        }

        enum CodingKeys: String, CodingKey {
            case vibrance, calibration
            case pointColor = "point_color"
            case selectiveColor = "selective_color"
            case bw
        }
    }

    private struct CalibrationPayload: Encodable {
        let shadowTint: Double
        let redHue: Double
        let redSaturation: Double
        let greenHue: Double
        let greenSaturation: Double
        let blueHue: Double
        let blueSaturation: Double

        init(_ c: CameraCalibrationSettings) {
            shadowTint = c.shadowTint; redHue = c.redHue; redSaturation = c.redSaturation
            greenHue = c.greenHue; greenSaturation = c.greenSaturation
            blueHue = c.blueHue; blueSaturation = c.blueSaturation
        }

        enum CodingKeys: String, CodingKey {
            case shadowTint = "shadow_tint"
            case redHue = "red_hue"
            case redSaturation = "red_saturation"
            case greenHue = "green_hue"
            case greenSaturation = "green_saturation"
            case blueHue = "blue_hue"
            case blueSaturation = "blue_saturation"
        }
    }

    private struct PointColorSwatchPayload: Encodable {
        let srcHue, srcSaturation, srcLuminance: Double
        let hueShift, saturationShift, luminanceShift: Double
        let range, hueRange, satRange, lumRange, variance: Double
        let enabled: Bool

        init(_ s: PointColorSwatch) {
            srcHue = s.srcHue; srcSaturation = s.srcSaturation; srcLuminance = s.srcLuminance
            hueShift = s.hueShift; saturationShift = s.saturationShift; luminanceShift = s.luminanceShift
            range = s.range; hueRange = s.hueRange; satRange = s.satRange; lumRange = s.lumRange
            variance = s.variance; enabled = s.enabled
        }

        enum CodingKeys: String, CodingKey {
            case srcHue = "src_hue", srcSaturation = "src_saturation", srcLuminance = "src_luminance"
            case hueShift = "hue_shift", saturationShift = "saturation_shift", luminanceShift = "luminance_shift"
            case range, hueRange = "hue_range", satRange = "sat_range", lumRange = "lum_range"
            case variance, enabled
        }
    }

    private struct PointColorPayload: Encodable {
        let swatches: [PointColorSwatchPayload]
        init(_ p: PointColorSettings) { swatches = p.swatches.map(PointColorSwatchPayload.init) }
    }

    private struct SelectiveColorBandPayload: Encodable {
        let cyan, magenta, yellow, black: Double
        init(_ b: SelectiveColorBand) { cyan = b.cyan; magenta = b.magenta; yellow = b.yellow; black = b.black }
    }

    private struct SelectiveColorPayload: Encodable {
        let method: String
        let bands: [String: SelectiveColorBandPayload]
        init(_ s: SelectiveColorSettings) {
            method = s.method.rawValue
            bands = Dictionary(uniqueKeysWithValues: s.bands.allBands.map { ($0.0, SelectiveColorBandPayload($0.1)) })
        }
    }

    private struct BwPayload: Encodable {
        let enabled: Bool
        let mixer: BwMixerChannelWeights
        init(_ b: BwMixerSettings) { enabled = b.enabled; mixer = b.mixer }
    }

    private struct WheelPayload: Encodable {
        let hue: Double
        let saturation: Double
        let luminance: Double?

        init(_ wheel: ColorGradingWheel) {
            hue = wheel.hue
            saturation = wheel.saturation
            luminance = wheel.luminance == 0.0 ? nil : wheel.luminance
        }
    }

    private struct ColorGradingPayload: Encodable {
        let shadows: WheelPayload
        let midtones: WheelPayload
        let highlights: WheelPayload
        let global: WheelPayload?
        let blending: Double?
        let balance: Double?
    }

    private struct DetailPayload: Encodable {
        let sharpening: Double
        let luminanceV2: Bool?
        let sharpeningRadius: Double?
        let sharpeningDetail: Double?
        let sharpeningMasking: Double?

        init(sharpening: Double, sharpenV2: SharpenV2Settings) {
            self.sharpening = sharpening
            if sharpenV2.isDefault {
                luminanceV2 = nil; sharpeningRadius = nil; sharpeningDetail = nil; sharpeningMasking = nil
            } else {
                luminanceV2 = sharpenV2.luminanceV2
                sharpeningRadius = sharpenV2.radius
                sharpeningDetail = sharpenV2.detail
                sharpeningMasking = sharpenV2.masking
            }
        }

        enum CodingKeys: String, CodingKey {
            case sharpening
            case luminanceV2 = "luminance_v2"
            case sharpeningRadius = "sharpening_radius"
            case sharpeningDetail = "sharpening_detail"
            case sharpeningMasking = "sharpening_masking"
        }
    }

    private struct HSLPayload: Encodable {
        let hue: [Double]
        let saturation: [Double]
        let lightness: [Double]
    }

    private struct HalationPayload: Encodable {
        let amount, threshold, radius, hue: Double
    }

    private struct BloomPayload: Encodable {
        let amount, threshold, radius: Double
    }

    private struct EffectsPayload: Encodable {
        let vignetteAmount: Double
        let vignetteMidpoint: Double
        let vignetteRoundness: Double
        let vignetteFeather: Double
        let vignetteHighlights: Double
        let grainAmount: Double
        let grainSize: Double
        let grainRoughness: Double
        let clarity: Double
        let dehaze: Double
        let texture: Double?
        let grainToneCurve: String?
        let grainFormatPreset: String?
        let halation: HalationPayload?
        let bloom: BloomPayload?

        init(state: State) {
            vignetteAmount = state.photoEffects.vignetteAmount
            vignetteMidpoint = state.photoEffects.vignetteMidpoint
            vignetteRoundness = state.photoEffects.vignetteRoundness
            vignetteFeather = state.photoEffects.vignetteFeather
            vignetteHighlights = state.photoEffects.vignetteHighlights
            grainAmount = state.photoEffects.grainAmount
            grainSize = state.photoEffects.grainSize
            grainRoughness = state.photoEffects.grainRoughness
            clarity = state.atmosphere.clarity / 100.0
            dehaze = state.atmosphere.dehaze / 100.0
            texture = state.atmosphere.texture == 0 ? nil : state.atmosphere.texture / 100.0
            grainToneCurve = state.photoEffects.grainToneCurve == .legacy ? nil : state.photoEffects.grainToneCurve.rawValue
            grainFormatPreset = state.photoEffects.grainFormatPreset == .custom ? nil : state.photoEffects.grainFormatPreset.rawValue
            let o = state.filmOptics
            let hasHalation = o.halationAmount != 0 || o.halationThreshold != 75 || o.halationRadius != 35 || o.halationHue != 0
            halation = hasHalation ? HalationPayload(amount: o.halationAmount, threshold: o.halationThreshold, radius: o.halationRadius, hue: o.halationHue) : nil
            let hasBloom = o.bloomAmount != 0 || o.bloomThreshold != 70 || o.bloomRadius != 40
            bloom = hasBloom ? BloomPayload(amount: o.bloomAmount, threshold: o.bloomThreshold, radius: o.bloomRadius) : nil
        }

        enum CodingKeys: String, CodingKey {
            case vignetteAmount = "vignette_amount"
            case vignetteMidpoint = "vignette_midpoint"
            case vignetteRoundness = "vignette_roundness"
            case vignetteFeather = "vignette_feather"
            case vignetteHighlights = "vignette_highlights"
            case grainAmount = "grain_amount"
            case grainSize = "grain_size"
            case grainRoughness = "grain_roughness"
            case clarity, dehaze, texture
            case grainToneCurve = "grain_tone_curve"
            case grainFormatPreset = "grain_format_preset"
            case halation, bloom
        }
    }

    private struct WaveletPayload: Encodable {
        let enabled: Bool
        let luma: Double
        let chroma: Double
        let coarse: Double
    }

    private struct DenoisePayload: Encodable {
        let rawLevel: Int
        let chromaMode: Int
        let wavelet: WaveletPayload?
        let aiDenoiseBlend: Double?
        let aiDenoiseMode: String?

        enum CodingKeys: String, CodingKey {
            case rawLevel = "raw_level"
            case chromaMode = "chroma_mode"
            case wavelet
            case aiDenoiseBlend = "ai_denoise_blend"
            case aiDenoiseMode = "ai_denoise_mode"
        }
    }

    private struct LensCorrectionPayload: Encodable {
        let distortion: Bool
        let tca: Bool
        let vignetting: Bool
        let autoCrop: Bool
        let profileId: String?
        let defringePurpleAmount: Double?
        let defringePurpleHue: Double?
        let defringeGreenAmount: Double?
        let defringeGreenHue: Double?

        init(_ lens: LensCorrectionSettings, profileId: String?) {
            distortion = lens.distortion
            tca = lens.tca
            vignetting = lens.vignetting
            autoCrop = lens.autoCrop
            self.profileId = profileId
            if lens.hasDefringeSettings {
                defringePurpleAmount = lens.defringePurpleAmount
                defringePurpleHue = lens.defringePurpleHue
                defringeGreenAmount = lens.defringeGreenAmount
                defringeGreenHue = lens.defringeGreenHue
            } else {
                defringePurpleAmount = nil; defringePurpleHue = nil
                defringeGreenAmount = nil; defringeGreenHue = nil
            }
        }

        enum CodingKeys: String, CodingKey {
            case distortion, tca, vignetting
            case autoCrop = "auto_crop"
            case profileId = "profile_id"
            case defringePurpleAmount = "defringe_purple_amount"
            case defringePurpleHue = "defringe_purple_hue"
            case defringeGreenAmount = "defringe_green_amount"
            case defringeGreenHue = "defringe_green_hue"
        }
    }

    static func encodeSDRSessionState(
        _ state: State,
        resolved: ResolvedRenderValues,
        lutPath: String?,
        lutStrength: Double,
        masterRecipe: (active: Bool, customWB: Bool, temperature: Double, tint: Double)?,
        aiDenoiseBlend: Double?,
        aiDenoiseMode: AIDenoiseMode? = nil
    ) throws -> String {
        guard state.toneControls.isValid else { throw CanonicalEditRecipeError.invalidToneControls }
        guard state.atmosphere.isValid else { throw CanonicalEditRecipeError.invalidAtmosphere }
        guard state.toneCurve.isValid else { throw CanonicalEditRecipeError.invalidToneCurve }
        guard state.colorGrading.isValid else { throw CanonicalEditRecipeError.invalidColorGrading }
        guard state.hsl.isValid else { throw CanonicalEditRecipeError.invalidHSL }
        guard state.geometry.isValid else { throw CanonicalEditRecipeError.invalidGeometry }
        guard state.lensCorrection.isValid else { throw CanonicalEditRecipeError.invalidLensCorrection }
        guard state.photoEffects.isValid else { throw CanonicalEditRecipeError.invalidPhotoEffects }
        guard state.cameraCalibration.isValid else { throw CanonicalEditRecipeError.invalidCameraCalibration }
        guard state.pointColor.isValid else { throw CanonicalEditRecipeError.invalidPointColor }
        guard state.selectiveColor.isValid else { throw CanonicalEditRecipeError.invalidSelectiveColor }
        guard state.bwMixer.isValid else { throw CanonicalEditRecipeError.invalidBwMixer }
        guard state.sharpenV2.isValid else { throw CanonicalEditRecipeError.invalidSharpenV2 }
        guard state.filmOptics.isValid else { throw CanonicalEditRecipeError.invalidFilmOptics }
        guard state.opticalDiffusion.isValid else { throw CanonicalEditRecipeError.invalidOpticalDiffusion }
        guard state.filmEmulsion.isValid else { throw CanonicalEditRecipeError.invalidFilmEmulsion }
        guard state.localMasks.isValid else { throw CanonicalEditRecipeError.invalidLocalMasks }
        guard state.spotHeal.isValid else { throw CanonicalEditRecipeError.invalidSpotHeal }; guard state.captureSharpening.isValid else { throw CanonicalEditRecipeError.invalidCaptureSharpening }
        if let wavelet = state.waveletDenoise {
            let valid = [wavelet.luma, wavelet.chroma, wavelet.coarse].allSatisfy {
                $0.isFinite && (0...100).contains($0)
            }
            guard valid else { throw CanonicalEditRecipeError.invalidWaveletDenoise }
        }
        guard (0...2).contains(state.chromaDenoise) else { throw CanonicalEditRecipeError.invalidChromaDenoise }
        guard (0...2).contains(state.rawNoiseReduction) else { throw CanonicalEditRecipeError.invalidRawNoiseReduction }

        let effectiveExposureMode = state.isRaster ? "sensor" : state.exposureMode
        let effectiveRawNR = state.isRaster ? 0 : state.rawNoiseReduction
        let profileID = state.lensCorrection.coreProfileID.isEmpty ? nil : state.lensCorrection.coreProfileID
        let channels: CurveChannelsPayload? = state.toneCurve.channels.isDefault ? nil : CurveChannelsPayload(
            red: CurveShapePayload(state.toneCurve.channels.red),
            green: CurveShapePayload(state.toneCurve.channels.green),
            blue: CurveShapePayload(state.toneCurve.channels.blue)
        )

        let whiteBalance: WhiteBalancePayload
        let masterRecipePayload: MasterRecipePayload?
        if state.isRaster {
            masterRecipePayload = nil
            let rasterRelativeActive = state.relativeTemperature != 6500 || state.relativeTint != 0
            if rasterRelativeActive {
                guard state.relativeTemperature.isFinite, (2000...50000).contains(state.relativeTemperature),
                      state.relativeTint.isFinite, (-150...150).contains(state.relativeTint) else {
                    throw CanonicalEditRecipeError.invalidWhiteBalance
                }
                whiteBalance = .init(
                    mode: "relative",
                    relativeTemperature: state.relativeTemperature,
                    relativeTint: state.relativeTint
                )
            } else {
                whiteBalance = .init(mode: "none")
            }
        } else if let masterRecipe, masterRecipe.active {
            guard masterRecipe.temperature.isFinite, (2000...50000).contains(masterRecipe.temperature),
                  masterRecipe.tint.isFinite, (-150...150).contains(masterRecipe.tint) else {
                throw CanonicalEditRecipeError.invalidWhiteBalance
            }
            whiteBalance = masterRecipe.customWB
                ? .init(mode: "temperature", temperatureKelvin: masterRecipe.temperature, tint: masterRecipe.tint)
                : .init(mode: "camera")
            masterRecipePayload = MasterRecipePayload(
                active: true,
                strength: lutStrength,
                customWb: masterRecipe.customWB,
                temperatureKelvin: masterRecipe.temperature,
                tint: masterRecipe.tint,
                uncalibratedFallback: "error"
            )
        } else {
            masterRecipePayload = nil
            if resolved.usesTemperatureWB {
                guard resolved.temperature.isFinite, (2000...50000).contains(Double(resolved.temperature)),
                      resolved.tint.isFinite, (-150...150).contains(Double(resolved.tint)) else {
                    throw CanonicalEditRecipeError.invalidWhiteBalance
                }
                whiteBalance = .init(
                    mode: "temperature",
                    temperatureKelvin: Double(resolved.temperature),
                    tint: Double(resolved.tint)
                )
            } else {
                whiteBalance = .init(mode: "camera")
            }
        }

        let sessionInputProfilePayload = state.sendsInputProfile ? state.inputProfile.map { InputProfilePayload($0, path: state.inputProfilePath) } : nil
        let sessionX3fMode: String? = state.isRaster ? nil : (state.sendsInputProfile ? X3fMode.legacy.rawValue : state.x3fMode.rawValue)
        var payload = Payload(
            schemaVersion: effectiveExposureMode == "preview_display" ? 29 : (state.localMasks.containsRaster ? 28 : state.sendsCaptureSharpeningV27 ? 27 : (state.sendsNegativeScan ? 26 : (state.sendsInputProfile ? 25 : (state.hasV24OutputOptions ? 24 : (state.sendsRawDetailOff ? 23 : state.hasV22Features ? 22 : (state.hasV21Features ? 21 : (state.hasV14Features ? 20 : (state.toneCurve.hasFreeEndpointX ? 18 : 17)))))))),
            x3fMode: sessionX3fMode,
            processing: .init(family: "rawlab", version: state.processing.version, quality: state.processing.quality),
            input: .init(path: nil, type: state.isRaster ? "raster" : "raw"),
            edits: .init(
                exposure: .init(
                    mode: effectiveExposureMode,
                    ev: Double(resolved.exposureEV),
                    brightness: Double(resolved.brightness)
                ),
                whiteBalance: whiteBalance,
                look: .init(path: lutPath, strength: lutPath == nil ? 0 : lutStrength),
                geometry: .init(
                    crop: .init(
                        x: state.geometry.cropX,
                        y: state.geometry.cropY,
                        width: state.geometry.cropWidth,
                        height: state.geometry.cropHeight
                    ),
                    quarterTurns: state.geometry.quarterTurns,
                    flipHorizontal: state.geometry.flipHorizontal,
                    flipVertical: state.geometry.flipVertical,
                    straightenDegrees: state.geometry.straightenDegrees,
                    perspective: .init(
                        horizontal: state.geometry.perspectiveHorizontal,
                        vertical: state.geometry.perspectiveVertical
                    )
                ),
                tone: .init(
                    contrast: min(2, max(0, Double(resolved.contrast))),
                    saturation: min(2, max(0, Double(resolved.saturation))),
                    highlights: min(1, max(-1, Double(resolved.highlights))),
                    shadows: min(1, max(-1, Double(resolved.shadows))),
                    sCurve: Double(resolved.toneCurve),
                    blackPoint: state.toneControls.blackPoint / 100.0,
                    whitePoint: state.toneControls.whitePoint / 100.0,
                    curve: .init(
                        mode: state.toneCurve.mode.rawValue,
                        points: state.toneCurve.points.map { [$0.x, $0.y] },
                        channels: channels,
                        applyToLuminosity: state.toneCurve.applyToLuminosity ? true : nil,
                        parametric: state.toneCurve.parametric.isDefault ? nil : CurveParametricPayload(state.toneCurve.parametric)
                    )
                ),
                color: .init(state: state, vibrance: state.toneControls.vibrance / 100.0),
                colorGrading: .init(
                    shadows: WheelPayload(state.colorGrading.shadows),
                    midtones: WheelPayload(state.colorGrading.midtones),
                    highlights: WheelPayload(state.colorGrading.highlights),
                    global: state.colorGrading.global.isDefault ? nil : WheelPayload(state.colorGrading.global),
                    blending: state.colorGrading.blending == 50.0 ? nil : state.colorGrading.blending,
                    balance: state.colorGrading.balance == 0.0 ? nil : state.colorGrading.balance
                ),
                detail: .init(sharpening: min(2, max(0, Double(resolved.sharpening))), sharpenV2: state.sharpenV2),
                hsl: .init(
                    hue: state.hsl.hue,
                    saturation: state.hsl.saturation,
                    lightness: state.hsl.lightness
                ),
                effects: .init(state: state),
                denoise: .init(
                    rawLevel: effectiveRawNR,
                    chromaMode: state.chromaDenoise,
                    wavelet: state.waveletDenoise.map {
                        WaveletPayload(enabled: $0.enabled, luma: $0.luma, chroma: $0.chroma, coarse: $0.coarse)
                    },
                    aiDenoiseBlend: aiDenoiseBlend.map { min(1.0, max(0.0, $0)) },
                    aiDenoiseMode: aiDenoiseMode?.rawValue
                ),
                lensCorrection: .init(state.lensCorrection, profileId: profileID),
                masterRecipe: masterRecipePayload,
                opticalDiffusion: state.opticalDiffusion.enabled ? state.opticalDiffusion : nil,
                filmEmulsion: state.filmEmulsion.enabled ? state.filmEmulsion : nil,
                localMasks: state.localMasks.isEmpty ? nil : state.localMasks,
                spotHeal: state.spotHeal.isEmpty ? nil : state.spotHeal,
                inputProfile: sessionInputProfilePayload, captureSharpening: state.captureSharpeningPayload
            ),
            output: state.outputPayload
        )
        if state.sendsRawDetailOff { payload.rawDetail = "off" }

        let data = try encoder.encode(payload)
        return String(decoding: data, as: UTF8.self)
    }

    public static func hdrCameraDevelopmentJSON(
        camera: HDRCameraDevelopmentSettings = HDRCameraDevelopmentSettings(),
        cameraProfileURL: URL? = nil,
        processingVersion: Int,
        useAI: Bool = false,
        rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil
    ) throws -> String {
        guard camera.isValid, captureSharpening?.isValid ?? true else { throw HDRRecipe.Failure.invalidSettings }
        let root: [String: Any] = [
            "camera_development": cameraDevelopmentObject(
                camera: camera,
                cameraProfileURL: cameraProfileURL,
                processingVersion: processingVersion,
                useAI: useAI,
                rawDetail: rawDetail, captureSharpening: captureSharpening
            )
        ]
        let data = try JSONSerialization.data(withJSONObject: root, options: [.sortedKeys])
        return String(decoding: data, as: UTF8.self)
    }

    public static func hdrSessionStateJSON(
        settings: HDRSettings,
        outputSharpening: OutputSharpening = .off,
        lookDirectory: URL = HDRLookSettings.directory,
        camera: HDRCameraDevelopmentSettings? = nil,
        cameraProfileURL: URL? = nil,
        cameraProcessingVersion: Int? = nil,
        useCameraAI: Bool = false,
        cameraRawDetail: Bool = true, cameraCaptureSharpening: CaptureSharpeningSettings? = nil
    ) throws -> String {
        guard settings.mode == .hdr, settings.isValid, camera?.isValid ?? true, cameraCaptureSharpening?.isValid ?? true else {
            throw HDRRecipe.Failure.invalidSettings
        }
        let g = settings.geometry
        let version = max(settings.processingVersion, outputSharpening != .off ? 9 : 1)
        let schemaVersion = version == 10 ? 19 : version == 9 ? 16 : version == 8 ? 15 : version == 1 ? 6 : version + 6

        var tone: [String: Any] = [
            "contrast": 1 + settings.contrast / 100,
            "saturation": 1 + settings.saturation / 100,
            "highlights": -settings.highlights / 100,
            "shadows": settings.shadows / 100
        ]
        if version >= 2 {
            let current = settings.toneSettings
            tone["black_point"] = current.blackPoint / 100
            tone["white_point"] = current.whitePoint / 100
            tone["s_curve"] = current.curve.mode == .custom ? 0 : current.curveStrength / 100
            tone["curve"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(current.curve))
        }
        var edits: [String: Any] = [
            "exposure": ["ev": settings.exposure],
            "white_balance": [
                "mode": "relative",
                "relative_temperature": settings.temperature,
                "relative_tint": settings.tint
            ],
            "tone": tone,
            "geometry": [
                "crop": ["x": g.cropX, "y": g.cropY, "width": g.cropWidth, "height": g.cropHeight],
                "quarter_turns": g.quarterTurns,
                "flip_horizontal": g.flipHorizontal,
                "flip_vertical": g.flipVertical,
                "straighten_degrees": g.straightenDegrees,
                "perspective": ["horizontal": g.perspectiveHorizontal, "vertical": g.perspectiveVertical]
            ]
        ]
        if version >= 3 {
            let color = settings.colorSettings
            edits["color"] = ["vibrance": color.vibrance / 100]
            edits["hsl"] = ["hue": color.hsl.hue, "saturation": color.hsl.saturation, "lightness": color.hsl.lightness]
            var gradingDict: [String: Any] = Dictionary(uniqueKeysWithValues: ColorGradingZone.allCases.map { zone in
                let wheel = color.grading[zone]
                var wheelDict: [String: Any] = ["hue": wheel.hue, "saturation": wheel.saturation]
                if wheel.luminance != 0.0 { wheelDict["luminance"] = wheel.luminance }
                return (zone.rawValue, wheelDict)
            })
            if !color.grading.global.isDefault {
                var globalDict: [String: Any] = ["hue": color.grading.global.hue, "saturation": color.grading.global.saturation]
                if color.grading.global.luminance != 0.0 { globalDict["luminance"] = color.grading.global.luminance }
                gradingDict["global"] = globalDict
            }
            if color.grading.blending != 50.0 { gradingDict["blending"] = color.grading.blending }
            if color.grading.balance != 0.0 { gradingDict["balance"] = color.grading.balance }
            edits["color_grading"] = gradingDict
        }
        if version >= 4 {
            let rendition = settings.renditionSettings
            edits["rendition"] = [
                "peak_limit_ev": rendition.peakLimitEV,
                "sdr_exposure_ev": rendition.sdrExposureEV,
                "sdr_contrast": rendition.sdrContrast / 100,
                "sdr_saturation": rendition.sdrSaturation / 100
            ]
        }
        if version >= 5 {
            let fx = settings.effectsSettings
            edits["effects"] = [
                "vignette_amount": fx.vignetteAmount,
                "vignette_midpoint": fx.vignetteMidpoint,
                "vignette_roundness": fx.vignetteRoundness,
                "vignette_feather": fx.vignetteFeather,
                "vignette_highlights": fx.vignetteHighlights,
                "grain_amount": fx.grainAmount,
                "grain_size": fx.grainSize,
                "grain_roughness": fx.grainRoughness
            ]
        }
        if version >= 6 {
            let detail = settings.detailSettings
            edits["detail"] = [
                "sharpening": detail.sharpening,
                "clarity": detail.clarity,
                "dehaze": detail.dehaze,
                "denoise": detail.denoise
            ]
        }
        if version >= 7 {
            var look: [String: Any] = ["strength": settings.lookSettings.strength]
            if let asset = settings.lookSettings.asset(in: lookDirectory) {
                look["path"] = asset.path
            }
            if let sha = settings.lookSettings.sha256 {
                look["sha256"] = sha
            }
            edits["look"] = look
        }
        var root: [String: Any] = [
            "schema_version": schemaVersion,
            "processing": ["family": "rawlab_hdr", "version": version, "quality": "standard"],
            "edits": edits
        ]
        if outputSharpening != .off {
            root["output"] = ["output_sharpening": outputSharpening.rawValue]
        }
        if let camera {
            root["camera_development"] = cameraDevelopmentObject(
                camera: camera,
                cameraProfileURL: cameraProfileURL,
                processingVersion: cameraProcessingVersion ?? 3,
                useAI: useCameraAI,
                rawDetail: cameraRawDetail, captureSharpening: cameraCaptureSharpening
            )
        }
        let data = try JSONSerialization.data(withJSONObject: root, options: [.sortedKeys])
        return String(decoding: data, as: UTF8.self)
    }

    private static func cameraDevelopmentObject(
        camera: HDRCameraDevelopmentSettings,
        cameraProfileURL: URL?,
        processingVersion: Int,
        useAI: Bool,
        rawDetail: Bool = true, captureSharpening: CaptureSharpeningSettings? = nil
    ) -> [String: Any] {
        let clampedVersion = min(ProcessingIdentity.maxSupportedVersion, max(1, processingVersion))
        var object: [String: Any] = [
            "version": 1,
            "wb_mode": camera.whiteBalance == .asShot ? "as_shot" : "temperature",
            "temperature": camera.temperature,
            "tint": camera.tint,
            "exposure_reference": camera.exposureReference == .metadata ? "metadata" : "sensor",
            "fbdd_level": camera.fbddLevel,
            "lens_distortion": camera.lensDistortion,
            "lens_tca": camera.lensTCA,
            "lens_vignetting": camera.lensVignetting,
            "lens_auto_crop": camera.lensAutoCrop,
            "use_ai": useAI,
            "processing_version": clampedVersion
        ]
        Self.applyCaptureSharpening(to: &object, processingVersion: clampedVersion, rawDetail: rawDetail, captureSharpening: captureSharpening)
        if let lensProfile = camera.lensProfile {
            object["lens_profile_id"] = lensProfile
        }
        if let profile = camera.cameraProfile, let cameraProfileURL {
            object["camera_profile"] = [
                "path": cameraProfileURL.path,
                "sha256": profile.sha256
            ]
        }
        return object
    }
}

public extension Adjustments {
    func canonicalEditState(
        isRaster: Bool = false,
        includeDenoise: Bool = true,
        outputSharpening: OutputSharpening = .off,
        outputFormat: ExportFormat? = nil,
        tiffCompression: TiffCompression = .deflate,
        exportColorSpace: ExportColorSpace = .sRGB,
        inputProfilePath: String? = nil,
        includeInputProfile: Bool = true
    ) -> CanonicalEditRecipe.State {
        let exposureString: String
        switch exposureMode {
        case .scene: exposureString = "scene"
        case .preview: exposureString = "preview"
        case .sensor: exposureString = "sensor"
        case .previewDisplay: exposureString = "preview_display"
        }
        let hasWavelet = waveletNoiseReduction != WaveletDenoiseSettings()
        let wavelet: WaveletDenoiseSettings? = (includeDenoise && hasWavelet) ? waveletNoiseReduction : nil
        let chromaMode = (includeDenoise && !hasWavelet) ? chromaNoiseReduction : 0
        let legacyLevel = (includeDenoise && !hasWavelet && chromaMode == 0) ? Int(rawNoiseReduction) : 0
        return CanonicalEditRecipe.State(
            processing: processing,
            rawDetail: rawDetail, captureSharpening: captureSharpening,
            x3fMode: x3fMode,
            exposureMode: isRaster ? "sensor" : exposureString,
            isRaster: isRaster,
            relativeTemperature: isRaster && masterRecipe == nil ? temperature : 6500,
            relativeTint: isRaster && masterRecipe == nil ? tint : 0,
            toneControls: renderToneSettings,
            atmosphere: renderAtmosphereSettings,
            toneCurve: renderCurveSettings,
            colorGrading: renderGradingSettings,
            hsl: renderHSLSettings,
            geometry: geometrySettings,
            lensCorrection: lensSettings,
            photoEffects: renderEffectSettings,
            waveletDenoise: wavelet,
            chromaDenoise: chromaMode,
            rawNoiseReduction: legacyLevel,
            outputSharpening: outputSharpening,
            outputFormat: outputFormat,
            tiffCompression: tiffCompression,
            exportColorSpace: exportColorSpace,
            cameraCalibration: renderCalibrationSettings,
            pointColor: pointColorSettings,
            selectiveColor: renderSelectiveColorSettings,
            bwMixer: bwMixerSettings,
            sharpenV2: sharpenV2Settings,
            filmOptics: renderFilmOpticsSettings,
            opticalDiffusion: opticalDiffusionSettings,
            filmEmulsion: filmEmulsionSettings,
            localMasks: localMaskSettings,
            spotHeal: spotHealSettings,
            inputProfile: (includeInputProfile && !isRaster) ? inputProfile : nil,
            inputProfilePath: (includeInputProfile && !isRaster) ? inputProfilePath : nil
        )
    }

    func canonicalParamsJSON(
        isRaster: Bool = false,
        includeDenoise: Bool = true,
        outputSharpening: OutputSharpening = .off,
        outputFormat: ExportFormat? = nil,
        tiffCompression: TiffCompression = .deflate,
        exportColorSpace: ExportColorSpace = .sRGB,
        inputProfilePath: String? = nil,
        includeInputProfile: Bool = true
    ) throws -> String {
        try CanonicalEditRecipe.encode(
            canonicalEditState(
                isRaster: isRaster,
                includeDenoise: includeDenoise,
                outputSharpening: outputSharpening,
                outputFormat: outputFormat,
                tiffCompression: tiffCompression,
                exportColorSpace: exportColorSpace,
                inputProfilePath: inputProfilePath,
                includeInputProfile: includeInputProfile
            )
        )
    }

    func sdrSessionStateJSON(
        isRaster: Bool = false,
        lutPath: String? = nil,
        includeDenoise: Bool = true,
        aiDenoiseBlend: Double? = nil,
        aiDenoiseMode: AIDenoiseMode? = nil,
        outputSharpening: OutputSharpening = .off,
        outputFormat: ExportFormat? = nil,
        tiffCompression: TiffCompression = .deflate,
        exportColorSpace: ExportColorSpace = .sRGB,
        inputProfilePath: String? = nil,
        includeInputProfile: Bool = true
    ) throws -> String {
        let state = canonicalEditState(
            isRaster: isRaster,
            includeDenoise: includeDenoise,
            outputSharpening: outputSharpening,
            outputFormat: outputFormat,
            tiffCompression: tiffCompression,
            exportColorSpace: exportColorSpace,
            inputProfilePath: inputProfilePath,
            includeInputProfile: includeInputProfile
        )
        let resolved = resolvedRenderValues()
        let customWB = !usesAsShotWhiteBalance
        let effectiveMasterTemp = customWB ? temperature : 6500
        let effectiveMasterTint = (!customWB && clampedLUTStrength == 0) ? 0 : tint
        let master = (!isRaster && masterRecipe != nil)
            ? (active: true, customWB: customWB, temperature: effectiveMasterTemp, tint: effectiveMasterTint)
            : nil
        let effectiveBlend: Double?
        if let aiDenoiseBlend {
            effectiveBlend = aiDenoiseBlend
        } else if includeDenoise {
            effectiveBlend = aiDenoiseEnabled ? (aiDenoiseStrength / 100.0) : 1.0
        } else {
            effectiveBlend = nil
        }
        let resolvedMode = aiDenoiseMode ?? self.aiDenoiseMode
        let effectiveMode: AIDenoiseMode? = (isRaster || resolvedMode == .fast) ? nil : resolvedMode
        return try CanonicalEditRecipe.encodeSDRSessionState(
            state,
            resolved: resolved,
            lutPath: lutPath,
            lutStrength: Double(clampedLUTStrength),
            masterRecipe: master,
            aiDenoiseBlend: effectiveBlend,
            aiDenoiseMode: effectiveMode
        )
    }
}
