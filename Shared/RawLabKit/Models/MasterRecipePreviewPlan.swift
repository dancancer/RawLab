import Foundation

/// Recipe-independent photo baseline that determines the rendered pixels of all 14 live master recipe thumbnails.
/// Switching recipes or tweaking recipe-owned tone/color/curve/grading/HSL/strength controls leaves this key unchanged.
public struct MasterRecipePreviewKey: Equatable {
    public let sourceID: String
    public let customTemperature: Double?
    public let exposureMode: ExposureMode
    public let processing: ProcessingIdentity
    /// RAW 捕获锐化改变解码基线，缩略图需随之重渲染。
    public let captureSharpening: CaptureSharpeningSettings
    public var rawDetail: Bool { captureSharpening.enabled }
    /// WP4 相机输入配置改变 RAW 色彩解码基线，缩略图需随之重渲染。
    public let inputProfile: CameraInputProfileSettings?
    public let x3fMode: X3fMode
    public let rawNoiseReduction: Double
    public let geometry: GeometrySettings
    public let lens: LensCorrectionSettings

    public init(
        sourceID: String,
        customTemperature: Double?,
        exposureMode: ExposureMode,
        processing: ProcessingIdentity,
        rawDetail: Bool = true,
        captureSharpening: CaptureSharpeningSettings? = nil,
        inputProfile: CameraInputProfileSettings? = nil,
        x3fMode: X3fMode,
        rawNoiseReduction: Double,
        geometry: GeometrySettings,
        lens: LensCorrectionSettings
    ) {
        self.sourceID = sourceID
        self.customTemperature = customTemperature
        self.exposureMode = exposureMode
        self.processing = processing
        self.captureSharpening = captureSharpening ?? CaptureSharpeningSettings(enabled: rawDetail)
        self.inputProfile = inputProfile
        self.x3fMode = x3fMode
        self.rawNoiseReduction = rawNoiseReduction
        self.geometry = geometry
        self.lens = lens
    }
}

public enum MasterRecipePreviewPlan {
    public static let thumbnailLongEdge = 192
    public static let refreshDebounceMilliseconds = 200

    public static func makeKey(
        sourceID: String?,
        settings: Adjustments,
        isRaw: Bool
    ) -> MasterRecipePreviewKey? {
        guard let sourceID, !sourceID.isEmpty, !settings.isHDREditing else { return nil }
        let customTemp: Double? = isRaw
            ? (settings.usesCustomWhiteBalance ? settings.temperature : nil)
            : (settings.temperature != 6500 ? settings.temperature : nil)
        return MasterRecipePreviewKey(
            sourceID: sourceID,
            customTemperature: customTemp,
            exposureMode: isRaw ? settings.exposureMode : .sensor,
            processing: settings.processing,
            rawDetail: isRaw ? settings.rawDetail : true,
            captureSharpening: isRaw ? settings.captureSharpening.normalized(forProcessingVersion: settings.processing.version) : .v4LegacyDefault,
            inputProfile: isRaw ? settings.inputProfile : nil,
            x3fMode: isRaw ? settings.x3fMode : .legacy,
            rawNoiseReduction: isRaw ? settings.rawNoiseReduction : 0,
            geometry: settings.geometrySettings,
            lens: isRaw ? settings.lensSettings : LensCorrectionSettings()
        )
    }

    /// Builds lightweight thumbnail render settings for one master recipe on top of the photo's recipe-independent baseline.
    /// Keeps RAW decode parameters (`exposureMode`, `x3fMode`, `rawNoiseReduction`, `processing`) intact so the active
    /// native RAW cache hits without re-decoding, while stripping heavy or non-baseline user post-stages (HDR,
    /// AI/wavelet/chroma denoise, sharpening, local masks, spot heal, point/selective color, calibration, B&W mixer,
    /// film optics, Analog optical diffusion / film emulsion, photo effects, and base tone/curve/atmosphere/grading)
    /// before applying the recipe's own v5 parameters.
    public static func previewSettings(from base: Adjustments, recipe: MasterRecipe) -> Adjustments {
        var result = base
        result.hdr = nil
        result.hdrCameraAIEnabled = false
        result.proRAWDecodeVersion = nil
        result.aiDenoiseEnabled = false
        result.waveletNoiseReduction = WaveletDenoiseSettings()
        result.chromaNoiseReduction = 0
        result.sharpening = 0
        result.sharpenV2 = nil
        result.toneCurve = 0
        result.toneCurveConfig = nil
        result.toneControls = nil
        result.atmosphere = nil
        result.colorGrading = nil
        result.cameraCalibration = nil
        result.selectiveColor = nil
        result.filmOptics = nil
        result.opticalDiffusion = nil
        result.filmEmulsion = nil
        result.localMasks = nil
        result.spotHeal = nil
        result.pointColor = nil
        result.bwMixer = nil
        result.photoEffects = nil
        result.applyMasterRecipe(recipe)
        return result
    }
}

/// Pure state/generation tracker shared by macOS and iOS for live master-recipe thumbnail previews.
/// Holds at most one photo's 14 small thumbnails, clears immediately on source switch / HDR / memory pressure,
/// and rejects stale out-of-order completions.
public struct MasterRecipePreviewCache<Image> {
    public private(set) var key: MasterRecipePreviewKey?
    public private(set) var generation: UInt64 = 0
    public private(set) var images: [String: Image] = [:]

    public init() {}

    public mutating func clear() {
        generation &+= 1
        key = nil
        images.removeAll(keepingCapacity: false)
    }

    public mutating func cancelInFlight() {
        generation &+= 1
    }

    /// Synchronizes the cache to `nextKey` and returns the remaining recipes that still need rendering,
    /// or `nil` when `nextKey == nil` or all recipes are already cached for `nextKey`.
    public mutating func prepare(
        for nextKey: MasterRecipePreviewKey?,
        recipes: [MasterRecipe] = MasterRecipe.allRecipes
    ) -> (generation: UInt64, pending: [MasterRecipe])? {
        guard let nextKey else {
            clear()
            return nil
        }
        if key != nextKey {
            let sourceChanged = key?.sourceID != nextKey.sourceID
            key = nextKey
            if sourceChanged {
                images.removeAll(keepingCapacity: false)
            } else {
                images.removeAll(keepingCapacity: true)
            }
        }
        let pending = recipes.filter { images[$0.id] == nil }
        guard !pending.isEmpty else { return nil }
        generation &+= 1
        return (generation, pending)
    }

    @discardableResult
    public mutating func accept(
        _ image: Image,
        for recipeID: String,
        generation: UInt64,
        key: MasterRecipePreviewKey
    ) -> Bool {
        guard self.generation == generation, self.key == key else { return false }
        images[recipeID] = image
        return true
    }
}
