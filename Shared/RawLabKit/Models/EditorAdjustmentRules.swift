import Foundation

public extension Adjustments {
    mutating func clearMasterRecipe(context: EditorAdjustmentContext) -> EditorAdjustmentResetBlock? {
        guard masterRecipeID != nil else { return nil }
        let savedStrength = strength
        switch EditorAdjustmentRules.prepareReset(.tool(.recipe), snapshot: PhotoEditState(settings: self), context: context) {
        case .candidate(let candidate, _):
            self = candidate.settings; strength = savedStrength; return nil
        case .blocked(let reason): return reason
        case .unchanged: return .unrepresentable
        }
    }
}

public enum EditorToolSelection: Hashable, Codable, Sendable {
    case adjustment(AdjustmentKind)
    case film, recipe, lens, geometry
    case pointColor, selectiveColor, bwMixer, cameraCalibration, halation, bloom, captureSharpening
    case hdrPeakLimit, hdrSDRExposure, hdrSDRContrast, hdrSDRSaturation

    public var hdrRenditionKeyPath: WritableKeyPath<HDRRenditionSettings, Double>? {
        switch self {
        case .hdrPeakLimit: return \.peakLimitEV
        case .hdrSDRExposure: return \.sdrExposureEV
        case .hdrSDRContrast: return \.sdrContrast
        case .hdrSDRSaturation: return \.sdrSaturation
        default: return nil
        }
    }

    public var adjustmentTool: EditorAdjustmentTool {
        switch self {
        case .film: return .film; case .recipe: return .recipe; case .lens: return .lens; case .geometry: return .geometry
        case .pointColor: return .pointColor; case .selectiveColor: return .selectiveColor
        case .bwMixer: return .bwMixer; case .cameraCalibration: return .cameraCalibration
        case .halation: return .halation; case .bloom: return .bloom; case .captureSharpening: return .captureSharpening
        case .hdrPeakLimit: return .hdrPeakLimit; case .hdrSDRExposure: return .hdrSDRExposure
        case .hdrSDRContrast: return .hdrSDRContrast; case .hdrSDRSaturation: return .hdrSDRSaturation
        case .adjustment(.temperature), .adjustment(.tint): return .whiteBalance
        case .adjustment(.noiseReduction): return .denoise
        case .adjustment(let kind): return EditorAdjustmentTool(rawValue: kind.rawValue)!
        }
    }
}

public struct EditorToolSourceState: Equatable, Sendable {
    public var collapsedEditorTool: EditorToolSelection?
    public var choosingMasterRecipe: Bool
    public init(collapsedEditorTool: EditorToolSelection? = nil, choosingMasterRecipe: Bool = false) {
        self.collapsedEditorTool = collapsedEditorTool; self.choosingMasterRecipe = choosingMasterRecipe
    }
    public var afterSourceChange: EditorToolSourceState { EditorToolSourceState() }
}

public enum EditorAdjustmentScope: Equatable {
    case tool(EditorToolSelection), group(EditorAdjustmentGroup), hslChannel(Int), allHSL
    case gradingZone(ColorGradingZone), gradingGlobal, allGrading, all

    public var resetScope: EditorResetScope {
        switch self {
        case .tool(let s): return .tool(s.adjustmentTool)
        case .group(let g): return .group(g)
        case .hslChannel(let c): return .hslColor(c)
        case .allHSL: return .hslAll
        case .gradingZone(let z): return .gradingZone(z)
        case .gradingGlobal: return .gradingGlobal
        case .allGrading: return .allGrading
        case .all: return .all
        }
    }
}

public struct EditorAdjustmentContext: Sendable {
    public let isRaw: Bool
    public let isX3f: Bool
    public let isCameraRawHDR: Bool
    public let defaultExposureMode: ExposureMode
    public var cameraTemperature: Double?
    public var cameraTint: Double?
    public let neutralFilmID: String?
    public let requireCameraWhiteBalanceForColorReset: Bool
    /// 没有注册 Analog 引擎时为 false：Analog 参数不再让“外观”组或整体判定为已修改（数据本身保留不动）。
    public var analogAvailable: Bool
    /// 新建 v4 RAW 的默认捕获锐化配置（用于判断是否已修改及复位目标，不改动已保存记录）。
    public var defaultCaptureSharpening: CaptureSharpeningSettings

    public var supportsCaptureSharpeningInSDR: Bool { isRaw && !isX3f }
    public var supportsCaptureSharpeningInHDR: Bool { isRaw && !isX3f && isCameraRawHDR }

    public func baselineWaveletDenoise(for settings: Adjustments) -> WaveletDenoiseSettings {
        WaveletDenoiseSettings.baseline(
            forProcessingVersion: settings.processing.version,
            isRaw: isRaw,
            isX3f: isX3f,
            isHDREditing: settings.isHDREditing
        )
    }

    public init(isRaw: Bool, defaultExposureMode: ExposureMode, cameraTemperature: Double? = nil,
                cameraTint: Double? = nil, neutralFilmID: String? = nil, requireCameraWhiteBalanceForColorReset: Bool = true,
                analogAvailable: Bool, defaultCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault,
                isX3f: Bool = false, isCameraRawHDR: Bool = false) {
        self.analogAvailable = analogAvailable
        self.defaultCaptureSharpening = defaultCaptureSharpening
        self.isRaw = isRaw; self.isX3f = isX3f; self.isCameraRawHDR = isCameraRawHDR
        self.defaultExposureMode = defaultExposureMode
        self.cameraTemperature = cameraTemperature; self.cameraTint = cameraTint
        self.neutralFilmID = neutralFilmID; self.requireCameraWhiteBalanceForColorReset = requireCameraWhiteBalanceForColorReset
    }

    public init(isRaw: Bool, defaultExposureMode: ExposureMode, neutralFilmID: String, analogAvailable: Bool,
                defaultCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault,
                isX3f: Bool = false, isCameraRawHDR: Bool = false) {
        self.init(isRaw: isRaw, defaultExposureMode: defaultExposureMode, neutralFilmID: neutralFilmID,
                  requireCameraWhiteBalanceForColorReset: false, analogAvailable: analogAvailable,
                  defaultCaptureSharpening: defaultCaptureSharpening, isX3f: isX3f, isCameraRawHDR: isCameraRawHDR)
    }
}

public typealias MacEditorAdjustmentContext = EditorAdjustmentContext

public enum EditorAdjustmentResetResult {
    case unchanged, candidate(PhotoEditState, requiresConfirmation: Bool), blocked(EditorAdjustmentResetBlock)
}

public enum EditorAdjustmentResetBlock: Sendable {
    case invalidInput, unknownRecipe, missingCameraWhiteBalance, unrepresentable
}

public enum EditorAdjustmentRules {
    private static let toolGroups: [(group: EditorAdjustmentGroup, tools: [EditorToolSelection])] = [
        (.looks, [.film, .recipe, .adjustment(.strength)]),
        (.light, [.adjustment(.exposure), .adjustment(.highlights), .adjustment(.shadows),
                  .adjustment(.blackPoint), .adjustment(.whitePoint), .adjustment(.contrast), .adjustment(.toneCurve)]),
        (.color, [.adjustment(.temperature), .adjustment(.saturation), .adjustment(.vibrance), .adjustment(.hsl),
                  .pointColor, .selectiveColor, .bwMixer, .adjustment(.colorGrading), .cameraCalibration]),
        (.effects, [.adjustment(.clarity), .adjustment(.dehaze), .adjustment(.texture), .adjustment(.vignette), .adjustment(.grain), .halation, .bloom]),
        (.detail, [.captureSharpening, .adjustment(.noiseReduction), .adjustment(.sharpening)]),
        (.geometry, [.geometry, .lens]),
        (.hdrRendition, [.hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation])
    ]

    public static func tools(_ group: EditorAdjustmentGroup) -> [EditorToolSelection] {
        toolGroups.first { $0.group == group }?.tools ?? []
    }
    public static func defaultTool(_ group: EditorAdjustmentGroup) -> EditorToolSelection { tools(group)[0] }
    public static func groupFor(_ tool: EditorToolSelection) -> EditorAdjustmentGroup {
        if tool == .adjustment(.tint) { return .color }
        guard let group = toolGroups.first(where: { $0.tools.contains(tool) })?.group else {
            preconditionFailure("Editor tool is missing its adjustment group")
        }
        return group
    }
    public static func normalizedTool(_ tool: EditorToolSelection, isHDREditing: Bool) -> EditorToolSelection {
        !isHDREditing && groupFor(tool) == .hdrRendition ? .adjustment(.exposure) : tool
    }

    public static func isModified(_ scope: EditorAdjustmentScope, snapshot: PhotoEditState, context: EditorAdjustmentContext) -> Bool {
        if case .tool(.adjustment(.tint)) = scope, context.requireCameraWhiteBalanceForColorReset, !snapshot.settings.isHDREditing {
            return isWhiteBalanceModified(snapshot.settings, context: context, tintOnly: true)
        }
        return isModified(scope: scope.resetScope, snapshot: snapshot, context: context)
    }

    public static func isModified(scope: EditorResetScope, snapshot: PhotoEditState, context: EditorAdjustmentContext) -> Bool {
        let settings = snapshot.settings
        if settings.isHDREditing { return resettingHDR(scope, settings: settings, context: context) != settings }
        let hasFilm = context.neutralFilmID.map { snapshot.filmID != $0 } ?? (snapshot.filmID != nil || settings.hasLook)
        switch scope {
        case .tool(let tool):
            switch tool {
            case .film: return hasFilm || snapshot.masterRecipeID != nil || settings.masterRecipeID != nil
            case .recipe: return snapshot.masterRecipeID != nil || settings.masterRecipeID != nil
            case .strength: return settings.strength != 1
            case .exposure: return settings.exposure != 0 || (context.isRaw && settings.exposureMode != context.defaultExposureMode)
            case .whiteBalance: return isWhiteBalanceModified(settings, context: context, tintOnly: false)
            case .toneCurve: return settings.toneCurve != 0 || !settings.curveSettings.isDefault
            case .colorGrading: return !settings.gradingSettings.isDefault
            case .hsl: return !settings.hslSettings.isIdentity
            case .pointColor: return !settings.pointColorSettings.isDefault
            case .selectiveColor: return !settings.selectiveColorSettings.isDefault
            case .bwMixer: return !settings.bwMixerSettings.isDefault
            case .cameraCalibration: return !settings.calibrationSettings.isDefault
            case .vignette: return PhotoEffectParameter.allCases.filter(\.isVignette).contains { settings.effectSettings[keyPath: $0.keyPath] != $0.defaultValue }
            case .grain:
                return PhotoEffectParameter.allCases.filter { !$0.isVignette }.contains {
                    settings.effectSettings[keyPath: $0.keyPath] != $0.defaultValue
                } || settings.effectSettings.grainToneCurve != .legacy
                    || settings.effectSettings.grainFormatPreset != .custom
            case .halation:
                return !settings.filmOpticsSettings.isHalationDefault
            case .bloom:
                return !settings.filmOpticsSettings.isBloomDefault
            case .captureSharpening:
                return context.supportsCaptureSharpeningInSDR && settings.processing.supportsRawFrontEndV4 && settings.captureSharpening != context.defaultCaptureSharpening
            case .sharpening:
                return settings.sharpening != 0 || !settings.sharpenV2Settings.isDefault
            case .denoise:
                return settings.aiDenoiseEnabled || settings.aiDenoiseStrength != 100 || settings.aiDenoiseMode != .fast || settings.rawNoiseReduction != 0 ||
                    settings.chromaNoiseReduction != 0 || settings.waveletNoiseReduction != context.baselineWaveletDenoise(for: settings)
            case .geometry: return !settings.geometrySettings.isIdentity
            case .lens: return settings.lensSettings != LensCorrectionSettings()
            case .hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation: return false
            default: return settings[keyPath: tool.parameter!.spec.keyPath] != tool.parameter!.spec.defaultValue
            }
        case .all:
            return EditorAdjustmentGroup.allCases.contains { isModified(scope: .group($0), snapshot: snapshot, context: context) }
                || (context.analogAvailable && !settings.isAnalogDefault)
                || !settings.localMaskSettings.isEmpty
                || !settings.spotHealSettings.isEmpty
        case .allGrading: return !settings.gradingSettings.isDefault
        case .gradingZone(let zone): return !settings.gradingSettings[zone].isDefault
        case .gradingGlobal: return !settings.gradingSettings.global.isDefault
        case .hslAll: return !settings.hslSettings.isIdentity
        case .hslColor(let channel):
            guard (0..<8).contains(channel), settings.hslSettings.isValid else { return true }
            return HSLAxis.allCases.contains { settings.hslSettings.value($0, channel: channel) != 0 }
        case .group(let group):
            if group == .hdrRendition { return false }
            if group == .looks && context.analogAvailable && (!settings.opticalDiffusionSettings.isDefault || !settings.filmEmulsionSettings.isDefault) { return true }
            if group == .color && (!settings.calibrationSettings.isDefault || !settings.pointColorSettings.isDefault
                || !settings.selectiveColorSettings.isDefault || !settings.bwMixerSettings.isDefault) { return true }
            if group == .effects && !settings.filmOpticsSettings.isDefault { return true }
            if group == .detail && !settings.sharpenV2Settings.isDefault { return true }
            return group.tools.contains { isModified(scope: .tool($0), snapshot: snapshot, context: context) }
        }
    }

    private static func isWhiteBalanceModified(_ settings: Adjustments, context: EditorAdjustmentContext, tintOnly: Bool) -> Bool {
        let legacyRecipe = settings.hasLegacyRecipeTint
        if context.requireCameraWhiteBalanceForColorReset {
            if context.isRaw { return settings.whiteBalanceMode != .camera || (legacyRecipe && settings.tint != 0) }
            return !legacyRecipe && settings.whiteBalanceMode == .camera &&
                ((!tintOnly && settings.temperature != 6500) || settings.tint != 0)
        }
        if context.isRaw {
            return (!settings.isWhiteBalanceDefault || !settings.usesAsShotWhiteBalance) || (legacyRecipe && settings.tint != 0)
        }
        return !legacyRecipe && (!settings.isWhiteBalanceDefault || settings.whiteBalanceMode != .asShot)
    }

    public static func prepareReset(_ scope: EditorAdjustmentScope, snapshot: PhotoEditState, context: EditorAdjustmentContext) -> EditorAdjustmentResetResult {
        if snapshot.settings.isHDREditing {
            guard snapshot.settings.hdr?.isValid == true, snapshot.settings.captureSharpening.isValid else { return .blocked(.invalidInput) }
            let candidate = resettingHDR(scope.resetScope, settings: snapshot.settings, context: context)
            return candidate == snapshot.settings ? .unchanged :
                .candidate(snapshot.replacing(settings: candidate, preservingFilmID: snapshot.filmID), requiresConfirmation: requiresConfirmation(scope))
        }
        guard valid(snapshot.settings), snapshot.updatedAt.timeIntervalSince1970.isFinite else { return .blocked(.invalidInput) }
        if let id = snapshot.settings.masterRecipeID, MasterRecipe.recipe(for: id) == nil { return .blocked(.unknownRecipe) }
        if case .hslChannel(let channel) = scope, !(0..<8).contains(channel) { return .blocked(.invalidInput) }
        if let temperature = context.cameraTemperature, !temperature.isFinite || !Adjustments.temperatureRange.contains(temperature) { return .blocked(.invalidInput) }
        if let tint = context.cameraTint, !tint.isFinite || !Adjustments.tintRange.contains(tint) { return .blocked(.invalidInput) }
        guard isModified(scope, snapshot: snapshot, context: context) else { return .unchanged }
        let resetsWB: Bool = { switch scope { case .group(.color), .tool(.adjustment(.temperature)), .tool(.adjustment(.tint)): return true; default: return false } }()
        if resetsWB && context.requireCameraWhiteBalanceForColorReset && context.isRaw && (context.cameraTemperature == nil || context.cameraTint == nil) {
            return .blocked(.missingCameraWhiteBalance)
        }
        var settings = snapshot.settings, filmID = snapshot.filmID
        let removesLook: Bool = { switch scope { case .group(.looks): return true; case .tool(.film), .tool(.recipe): return settings.masterRecipeID != nil; default: return false } }()
        let wasV6Recipe = settings.hasActiveRecipeOverlay
        if removesLook {
            if settings.masterRecipeID != nil {
                if wasV6Recipe {
                    settings.clearMasterRecipeV6(clearAnalog: context.analogAvailable)
                } else if context.requireCameraWhiteBalanceForColorReset {
                    let needsCamera = settings.whiteBalanceMode == .custom || settings.tint * settings.recipeScale != 0
                    if context.isRaw && needsCamera && (context.cameraTemperature == nil || context.cameraTint == nil) { return .blocked(.missingCameraWhiteBalance) }
                    let cameraTemperature = needsCamera ? context.cameraTemperature ?? settings.temperature : settings.temperature
                    let cameraTint = needsCamera ? context.cameraTint ?? 0 : 0
                    let before = settings.editorEffectiveValues(isRaw: context.isRaw, cameraTemperature: cameraTemperature, cameraTint: cameraTint)
                    let original = settings
                    settings = settings.renderedRecipe(cameraTemperature: cameraTemperature, cameraTint: cameraTint)
                    if !context.isRaw { settings.temperature = original.temperature; settings.tint = original.tint; settings.whiteBalanceMode = original.whiteBalanceMode }
                    guard valid(settings), before == settings.editorEffectiveValues(isRaw: context.isRaw, cameraTemperature: cameraTemperature, cameraTint: cameraTint) else {
                        return .blocked(.unrepresentable)
                    }
                } else {
                    guard let detached = try? settings.detachingRecipeForReset(context: context) else { return .blocked(.unrepresentable) }
                    settings = detached
                }
            }
            settings.lutID = nil; settings.masterRecipeID = nil; settings.recipeOverlay = nil; settings.strength = 1; filmID = context.neutralFilmID
            if case .group(.looks) = scope, context.analogAvailable {
                settings.opticalDiffusionSettings = .init()
                settings.filmEmulsionSettings = .init()
            }
        } else {
            settings = resetting(scope.resetScope, settings: settings, context: context)
            if case .all = scope { filmID = context.neutralFilmID }
            if case .tool(.film) = scope { settings.lutID = nil; filmID = context.neutralFilmID }
        }
        guard valid(settings) else { return .blocked(.unrepresentable) }
        let candidate = snapshot.replacing(settings: settings, preservingFilmID: filmID)
        guard candidate != snapshot else { return .unchanged }
        let hasMaterialized = removesLook && !wasV6Recipe && !materializedFields(before: snapshot.settings, after: settings).isEmpty
        return .candidate(candidate, requiresConfirmation: requiresConfirmation(scope, hasMaterializedFields: hasMaterialized))
    }

    public static func prepareReset(scope: EditorResetScope, snapshot: PhotoEditState, context: EditorAdjustmentContext) -> EditorResetResult {
        var result = snapshot
        do {
            try snapshot.settings.validateResetValues()
            if snapshot.settings.isHDREditing {
                result.settings = resettingHDR(scope, settings: snapshot.settings, context: context)
                return result == snapshot ? .unchanged : .candidate(result)
            }
            if case .hslColor(let channel) = scope, !(0..<8).contains(channel) { throw EditorResetBlockedReason.invalidHSLChannel }
            guard isModified(scope: scope, snapshot: snapshot, context: context) else { return .unchanged }
            let neutralFilm = context.neutralFilmID ?? ""
            switch scope {
            case .tool(.film), .tool(.recipe):
                if snapshot.masterRecipeID != nil || snapshot.settings.masterRecipeID != nil {
                    guard snapshot.masterRecipeID == snapshot.settings.masterRecipeID else { throw EditorResetBlockedReason.invalidSnapshot("masterRecipeID") }
                    if result.settings.hasActiveRecipeOverlay {
                        result.settings.clearMasterRecipeV6(clearAnalog: context.analogAvailable)
                    } else {
                        result.settings = try result.settings.detachingRecipeForReset(context: context)
                    }
                    result.masterRecipeID = nil
                }
                result.settings.lutID = nil; result.filmID = neutralFilm
            case .group(.looks):
                guard snapshot.masterRecipeID == snapshot.settings.masterRecipeID else { throw EditorResetBlockedReason.invalidSnapshot("masterRecipeID") }
                if result.settings.hasActiveRecipeOverlay {
                    result.settings.clearMasterRecipeV6(clearAnalog: context.analogAvailable)
                } else {
                    result.settings = try result.settings.detachingRecipeForReset(context: context)
                }
                result.settings.lutID = nil; result.filmID = neutralFilm; result.masterRecipeID = nil
                if context.analogAvailable {
                    result.settings.opticalDiffusionSettings = .init()
                    result.settings.filmEmulsionSettings = .init()
                }
            case .all:
                result.settings = resetting(.all, settings: result.settings, context: context)
                result.filmID = neutralFilm; result.masterRecipeID = nil
            default:
                result.settings = resetting(scope, settings: result.settings, context: context)
            }
            try result.settings.validateResetValues()
            return result == snapshot ? .unchanged : .candidate(result)
        } catch let reason as EditorResetBlockedReason {
            return .blocked(reason)
        } catch {
            return .blocked(.invalidSnapshot(String(describing: error)))
        }
    }

    private static func requiresConfirmation(_ scope: EditorAdjustmentScope, hasMaterializedFields: Bool = false) -> Bool {
        switch scope {
        case .group, .allHSL, .allGrading, .all, .tool(.adjustment(.hsl)), .tool(.adjustment(.colorGrading)): return true
        case .hslChannel, .gradingZone, .gradingGlobal: return false
        case .tool: return hasMaterializedFields
        }
    }

    public static func materializedFields(before: Adjustments, after: Adjustments) -> [String] {
        var fields = [String]()
        let scalars: [(KeyPath<Adjustments, Double>, String)] = [
            (\.exposure, "曝光"), (\.highlights, "高光"), (\.shadows, "阴影"), (\.contrast, "对比度"),
            (\.saturation, "饱和度"), (\.toneCurve, "S 曲线")
        ]
        for (kp, name) in scalars where before[keyPath: kp] != after[keyPath: kp] { fields.append(name) }
        if before.whiteBalanceMode != after.whiteBalanceMode || before.temperature != after.temperature || before.tint != after.tint { fields.append("白平衡") }
        if before.hslSettings != after.hslSettings { fields.append("HSL") }
        let extras: [(KeyPath<Adjustments, Double>, String)] = [(\.blackPoint, "黑场"), (\.whitePoint, "白场"), (\.vibrance, "鲜艳度"), (\.clarity, "清晰度"), (\.dehaze, "去朦胧"), (\.texture, "纹理")]
        for (kp, name) in extras where before[keyPath: kp] != after[keyPath: kp] { fields.append(name) }
        if before.curveSettings != after.curveSettings { fields.append("曲线") }
        if before.gradingSettings != after.gradingSettings { fields.append("颜色分级") }
        if before.calibrationSettings != after.calibrationSettings { fields.append("相机校准") }
        if before.selectiveColorSettings != after.selectiveColorSettings { fields.append("可选颜色") }
        let beforeOptics = before.filmOpticsSettings, afterOptics = after.filmOpticsSettings
        if beforeOptics.halationAmount != afterOptics.halationAmount || beforeOptics.halationThreshold != afterOptics.halationThreshold ||
            beforeOptics.halationRadius != afterOptics.halationRadius || beforeOptics.halationHue != afterOptics.halationHue {
            fields.append("光晕")
        }
        if beforeOptics.bloomAmount != afterOptics.bloomAmount || beforeOptics.bloomThreshold != afterOptics.bloomThreshold ||
            beforeOptics.bloomRadius != afterOptics.bloomRadius {
            fields.append("柔光")
        }
        if before.effectSettings.grainAmount != after.effectSettings.grainAmount { fields.append("颗粒") }
        return fields
    }

    private static func defaults(_ context: EditorAdjustmentContext, recipe: Bool = false) -> Adjustments {
        var result = Adjustments.default
        result.exposureMode = context.isRaw ? context.defaultExposureMode : .sensor
        if context.isRaw {
            result.temperature = context.cameraTemperature ?? result.temperature
            result.tint = recipe ? 0 : (context.cameraTint ?? result.tint)
        }
        return result
    }

    private static func resetting(_ scope: EditorResetScope, settings: Adjustments, context: EditorAdjustmentContext) -> Adjustments {
        var result = settings
        let defaults = defaults(context, recipe: settings.hasLegacyRecipeTint)
        switch scope {
        case .all:
            let keptDiffusion = settings.opticalDiffusion, keptEmulsion = settings.filmEmulsion
            func keepingAnalog(_ value: Adjustments) -> Adjustments {
                guard !context.analogAvailable else { return value }
                var v = value; v.opticalDiffusion = keptDiffusion; v.filmEmulsion = keptEmulsion; return v
            }
            if context.requireCameraWhiteBalanceForColorReset {
                var neutral = self.defaults(context)
                neutral.processing = settings.processing
                neutral.captureSharpening = (context.supportsCaptureSharpeningInSDR && settings.processing.supportsRawFrontEndV4) ? context.defaultCaptureSharpening : .v4LegacyDefault
                neutral.waveletNoiseReduction = context.baselineWaveletDenoise(for: settings)
                neutral.inputProfile = settings.inputProfile; neutral.x3fMode = settings.x3fMode
                neutral.hdr = settings.hdr; neutral.proRAWDecodeVersion = settings.proRAWDecodeVersion
                return keepingAnalog(neutral)
            }
            result.resetAll(); result.exposureMode = context.defaultExposureMode
            if context.supportsCaptureSharpeningInSDR && result.processing.supportsRawFrontEndV4 { result.captureSharpening = context.defaultCaptureSharpening }
            result.waveletNoiseReduction = context.baselineWaveletDenoise(for: result)
            return keepingAnalog(context.isRaw ? result : result.resolvedForRaster)
        case .tool(let tool):
            switch tool {
            case .film: result.lutID = nil
            case .recipe, .hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation: break
            case .geometry: result.geometry = nil
            case .lens: result.lensCorrection = nil
            case .exposure: result.exposure = defaults.exposure; result.exposureMode = context.isRaw ? context.defaultExposureMode : defaults.exposureMode
            case .whiteBalance:
                if context.requireCameraWhiteBalanceForColorReset {
                    result.whiteBalanceMode = defaults.whiteBalanceMode; result.temperature = defaults.temperature; result.tint = defaults.tint
                } else { result.resetWhiteBalance() }
            case .toneCurve: result.toneCurve = defaults.toneCurve; result.toneCurveConfig = nil
            case .colorGrading: result.colorGrading = nil
            case .hsl: result.hsl = nil
            case .pointColor: result.pointColor = nil
            case .selectiveColor: result.selectiveColor = nil
            case .bwMixer: result.bwMixer = nil
            case .cameraCalibration: result.cameraCalibration = nil
            case .vignette: result.resetEffect(.vignetteAmount)
            case .grain: result.resetEffect(.grainAmount)
            case .halation:
                var optics = result.filmOpticsSettings
                optics.resetHalation()
                result.filmOptics = optics.isDefault ? nil : optics
            case .bloom:
                var optics = result.filmOpticsSettings
                optics.resetBloom()
                result.filmOptics = optics.isDefault ? nil : optics
            case .captureSharpening:
                result.captureSharpening = (context.supportsCaptureSharpeningInSDR && result.processing.supportsRawFrontEndV4) ? context.defaultCaptureSharpening : .v4LegacyDefault
            case .sharpening:
                result.sharpening = defaults.sharpening
                result.sharpenV2 = nil
            case .denoise:
                result.aiDenoiseEnabled = false; result.aiDenoiseStrength = 100; result.aiDenoiseMode = .fast
                result.rawNoiseReduction = 0; result.chromaNoiseReduction = 0; result.waveletNoiseReduction = context.baselineWaveletDenoise(for: result)
            default:
                if let parameter = tool.parameter { result[keyPath: parameter.spec.keyPath] = parameter.spec.defaultValue }
            }
        case .allGrading: result.colorGrading = nil
        case .gradingZone(let zone): result.gradingSettings[zone] = ColorGradingWheel()
        case .gradingGlobal: result.gradingSettings.global = ColorGradingWheel()
        case .hslAll: result.hsl = nil
        case .hslColor(let channel):
            if (0..<8).contains(channel) {
                var hsl = result.hslSettings; hsl.reset(channel: channel); result.hsl = hsl.isIdentity ? nil : hsl
            }
        case .group(.looks):
            result.lutID = nil; result.masterRecipeID = nil; result.recipeOverlay = nil; result.strength = 1
        case .group(let group):
            for tool in group.tools { result = resetting(.tool(tool), settings: result, context: context) }
            if group == .color {
                result.cameraCalibration = nil; result.pointColor = nil; result.selectiveColor = nil; result.bwMixer = nil
            } else if group == .effects {
                result.atmosphere = nil; result.filmOptics = nil
            } else if group == .detail {
                result.sharpenV2 = nil
            }
        }
        return result
    }

    private static func resettingHDR(_ scope: EditorResetScope, settings: Adjustments, context: EditorAdjustmentContext) -> Adjustments {
        var result = settings
        guard result.isHDREditing else { return result }
        switch scope {
        case .all:
            result.hdr?.reset(); result.hdrCameraAIEnabled = false; result.aiDenoiseMode = .fast
            if context.supportsCaptureSharpeningInHDR && result.processing.supportsRawFrontEndV4 { result.captureSharpening = context.defaultCaptureSharpening }
        case .group(.looks), .tool(.film): result.hdr?.lookSettings = HDRLookSettings()
        case .group(.hdrRendition): result.hdr?.renditionSettings = HDRRenditionSettings()
        case .group(let group): for tool in group.tools { result = resettingHDR(.tool(tool), settings: result, context: context) }
        case .tool(.captureSharpening):
            if context.supportsCaptureSharpeningInHDR && result.processing.supportsRawFrontEndV4 { result.captureSharpening = context.defaultCaptureSharpening }
        case .tool(.geometry): result.setGeometrySettings(GeometrySettings())
        case .tool(.whiteBalance): result.hdr?.temperature = 6500; result.hdr?.tint = 0
        case .tool(.toneCurve): result.set(.toneCurve, to: 0); result.editingCurveSettings = ToneCurveSettings()
        case .tool(.colorGrading), .allGrading: result.editingGradingSettings = ColorGradingSettings()
        case .gradingZone(let zone): result.editingGradingSettings[zone] = ColorGradingWheel()
        case .gradingGlobal: result.editingGradingSettings.global = ColorGradingWheel()
        case .tool(.hsl), .hslAll: result.editingHSLSettings = HSLSettings()
        case .hslColor(let channel): result.editingHSLSettings.reset(channel: channel)
        case .tool(.vignette): result.hdr?.effectsSettings.reset(vignette: true)
        case .tool(.grain): result.hdr?.effectsSettings.reset(vignette: false)
        case .tool(.halation), .tool(.bloom): break
        case .tool(.denoise): result.hdr?.detailSettings.denoise = 0; result.hdrCameraAIEnabled = false; result.aiDenoiseMode = .fast
        case .tool(let tool):
            if let key = tool.hdrRenditionKeyPath { result.hdr?.renditionSettings[keyPath: key] = HDRRenditionSettings()[keyPath: key] }
            else if let parameter = tool.parameter, let key = parameter.hdrKeyPath { result.hdr?[keyPath: key] = HDRSettings()[keyPath: key] }
        }
        return result
    }

    public static func valid(_ settings: Adjustments) -> Bool {
        (try? settings.validateResetValues()) != nil
    }

    public static func resetLocalMasks(in snapshot: PhotoEditState) -> EditorAdjustmentResetResult {
        guard !snapshot.settings.isHDREditing else { return .unchanged }
        guard valid(snapshot.settings), snapshot.updatedAt.timeIntervalSince1970.isFinite else { return .blocked(.invalidInput) }
        guard !snapshot.settings.localMaskSettings.isEmpty else { return .unchanged }
        var next = snapshot.settings
        next.localMasks = nil
        return .candidate(snapshot.replacing(settings: next, preservingFilmID: snapshot.filmID), requiresConfirmation: true)
    }

    public static func resetSpotHeal(in snapshot: PhotoEditState) -> EditorAdjustmentResetResult {
        guard !snapshot.settings.isHDREditing else { return .unchanged }
        guard valid(snapshot.settings), snapshot.updatedAt.timeIntervalSince1970.isFinite else { return .blocked(.invalidInput) }
        guard !snapshot.settings.spotHealSettings.isEmpty else { return .unchanged }
        var next = snapshot.settings
        next.spotHeal = nil
        return .candidate(snapshot.replacing(settings: next, preservingFilmID: snapshot.filmID), requiresConfirmation: true)
    }

    public static func resetAllLocalAdjustments(in snapshot: PhotoEditState) -> EditorAdjustmentResetResult {
        guard !snapshot.settings.isHDREditing else { return .unchanged }
        guard valid(snapshot.settings), snapshot.updatedAt.timeIntervalSince1970.isFinite else { return .blocked(.invalidInput) }
        guard !snapshot.settings.localMaskSettings.isEmpty || !snapshot.settings.spotHealSettings.isEmpty else { return .unchanged }
        var next = snapshot.settings
        next.localMasks = nil
        next.spotHeal = nil
        return .candidate(snapshot.replacing(settings: next, preservingFilmID: snapshot.filmID), requiresConfirmation: true)
    }

    public static func collapsedSummary(
        for tool: EditorAdjustmentTool,
        snapshot: PhotoEditState,
        context: EditorAdjustmentContext,
        activeFilmName: String? = nil
    ) -> String? {
        guard isModified(scope: .tool(tool), snapshot: snapshot, context: context) else { return nil }
        let settings = snapshot.settings
        let posix = Locale(identifier: "en_US_POSIX")
        switch tool {
        case .film:
            if settings.isHDREditing {
                let look = settings.hdr?.lookSettings ?? HDRLookSettings()
                guard look.sha256 != nil, look.strength > 0 else { return nil }
                let name = (look.name?.trimmingCharacters(in: .whitespacesAndNewlines)).flatMap { $0.isEmpty ? nil : $0 } ?? "HDR LUT"
                let pct = Int((look.strength * 100).rounded())
                return pct == 100 ? name : "\(name) · \(pct)%"
            }
            if let activeFilmName, !activeFilmName.isEmpty { return activeFilmName }
            if let recipe = settings.masterRecipe?.title { return recipe }
            return (snapshot.filmID?.isEmpty == false) ? snapshot.filmID : nil
        case .recipe:
            return settings.masterRecipe?.title
        case .strength:
            let spec = AdjustmentParameter.strength.spec(for: settings, isRaw: context.isRaw)
            return spec.display(AdjustmentParameter.strength.value(from: settings))
        case .whiteBalance:
            let tSpec = AdjustmentParameter.temperature.spec(for: settings, isRaw: context.isRaw)
            let nSpec = AdjustmentParameter.tint.spec(for: settings, isRaw: context.isRaw)
            let temp = tSpec.display(AdjustmentParameter.temperature.value(from: settings))
            let tintVal = AdjustmentParameter.tint.value(from: settings)
            return abs(tintVal) >= 0.5 ? "\(temp) · \(nSpec.display(tintVal))" : temp
        case .toneCurve:
            if !settings.editingCurveSettings.isDefault { return L10n.text("自定义") }
            let spec = AdjustmentParameter.toneCurve.spec(for: settings, isRaw: context.isRaw)
            return spec.display(AdjustmentParameter.toneCurve.value(from: settings))
        case .hsl:
            let count = (0..<8).filter { ch in HSLAxis.allCases.contains { settings.editingHSLSettings.value($0, channel: ch) != 0 } }.count
            return L10n.format("%d 通道", max(1, count))
        case .pointColor:
            return L10n.format("%d 色板", settings.pointColorSettings.swatches.count)
        case .selectiveColor:
            let count = settings.selectiveColorSettings.bands.allBands.filter { !$0.1.isDefault }.count
            return count > 0 ? L10n.format("%d 通道", count) : L10n.text("自定义")
        case .bwMixer:
            return settings.bwMixerSettings.enabled ? L10n.text("已开启") : L10n.text("自定义")
        case .colorGrading:
            let count = [ColorGradingZone.shadows, .midtones, .highlights].filter { !settings.editingGradingSettings[$0].isDefault }.count
                + (settings.editingGradingSettings.global.isDefault ? 0 : 1)
            return count > 0 ? L10n.format("%d 通道", count) : L10n.text("自定义")
        case .cameraCalibration:
            return L10n.text("自定义")
        case .vignette:
            let amt = settings.editingEffectValue(.vignetteAmount)
            return amt != 0 ? String(format: "%+.0f", locale: posix, amt) : L10n.text("自定义")
        case .grain:
            let amt = settings.editingEffectValue(.grainAmount)
            return amt > 0 ? String(format: "+%.0f", locale: posix, amt) : L10n.text("自定义")
        case .halation:
            let amt = settings.filmOpticsSettings.halationAmount
            return amt > 0 ? String(format: "+%.0f", locale: posix, amt) : L10n.text("自定义")
        case .bloom:
            let amt = settings.filmOpticsSettings.bloomAmount
            return amt > 0 ? String(format: "+%.0f", locale: posix, amt) : L10n.text("自定义")
        case .captureSharpening:
            let cs = settings.captureSharpening
            if !cs.enabled { return L10n.text("停用") }
            if cs.radiusMode == .auto { return L10n.text("自动") }
            return String(format: "%.2f px", locale: posix, cs.radius)
        case .denoise:
            if !settings.isHDREditing && settings.aiDenoiseEnabled {
                return "AI \(Int(settings.aiDenoiseStrength.rounded()))%"
            }
            if settings.isHDREditing {
                let spec = AdjustmentParameter.denoiseMode.spec(for: settings, isRaw: context.isRaw)
                return spec.display(AdjustmentParameter.denoiseMode.value(from: settings))
            }
            if settings.waveletNoiseReduction.enabled {
                return settings.waveletNoiseReduction.preset.title
            }
            return L10n.text("自定义")
        case .sharpening:
            let spec = AdjustmentParameter.sharpening.spec(for: settings, isRaw: context.isRaw)
            let val = AdjustmentParameter.sharpening.value(from: settings)
            return val != 0 ? spec.display(val) : L10n.text("自定义")
        case .geometry:
            let deg = settings.geometrySettings.straightenDegrees
            return abs(deg) >= 0.05 ? String(format: "%+.1f°", locale: posix, deg) : L10n.text("已开启")
        case .lens:
            let active = settings.lensSettings.distortion || settings.lensSettings.tca || settings.lensSettings.vignetting
            return active ? L10n.text("已开启") : L10n.text("自定义")
        case .hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation:
            guard let keyPath = tool.hdrRenditionKeyPath else { return nil }
            let v = settings.hdr?.renditionSettings[keyPath: keyPath] ?? 0
            if tool == .hdrPeakLimit { return String(format: "%.1f EV", locale: posix, v) }
            if tool == .hdrSDRExposure { return String(format: "%+.1f EV", locale: posix, v) }
            return String(format: "%+.0f%%", locale: posix, v)
        default:
            guard let p = tool.parameter else { return nil }
            return p.spec(for: settings, isRaw: context.isRaw).display(p.value(from: settings))
        }
    }
}

public extension EditorAdjustmentRules {
    /// RAW 细节优化只对处理 v4 且核心支持捕获锐化的 RAW 有意义：核心只对普通三色 Bayer/X-Trans 做捕获锐化，
    /// 普通图像、所有 X3F（旧版与正常显影）、Apple ProRAW / LinearRaw DNG 以及非普通 Camera RAW 的 HDR 编辑都不显示开关。
    static func showsRawDetailToggle(
        isRawSource: Bool,
        isX3fSource: Bool,
        settings: Adjustments,
        sourceSupportsRawDetail: Bool = true,
        isCameraRawHDR: Bool = false
    ) -> Bool {
        isRawSource && !isX3fSource && sourceSupportsRawDetail &&
            settings.processing.supportsRawFrontEndV4 && (!settings.isHDREditing || isCameraRawHDR)
    }

    /// AI 降噪开启时核心跳过捕获锐化，开关保留显示但不可用；编辑草稿或忙碌状态由调用方以 locked 传入。
    static func canToggleRawDetail(
        isRawSource: Bool,
        isX3fSource: Bool,
        settings: Adjustments,
        locked: Bool,
        sourceSupportsRawDetail: Bool = true,
        isCameraRawHDR: Bool = false
    ) -> Bool {
        showsRawDetailToggle(
            isRawSource: isRawSource,
            isX3fSource: isX3fSource,
            settings: settings,
            sourceSupportsRawDetail: sourceSupportsRawDetail,
            isCameraRawHDR: isCameraRawHDR
        ) && !settings.activeAIDenoise && !locked
    }

    static func showsCaptureSharpeningControls(
        isRawSource: Bool,
        isX3fSource: Bool,
        settings: Adjustments,
        sourceSupportsCaptureSharpening: Bool = true,
        isCameraRawHDR: Bool = false
    ) -> Bool {
        showsRawDetailToggle(
            isRawSource: isRawSource,
            isX3fSource: isX3fSource,
            settings: settings,
            sourceSupportsRawDetail: sourceSupportsCaptureSharpening,
            isCameraRawHDR: isCameraRawHDR
        )
    }

    static func canEditCaptureSharpening(
        isRawSource: Bool,
        isX3fSource: Bool,
        settings: Adjustments,
        locked: Bool,
        sourceSupportsCaptureSharpening: Bool = true,
        isCameraRawHDR: Bool = false
    ) -> Bool {
        canToggleRawDetail(
            isRawSource: isRawSource,
            isX3fSource: isX3fSource,
            settings: settings,
            locked: locked,
            sourceSupportsRawDetail: sourceSupportsCaptureSharpening,
            isCameraRawHDR: isCameraRawHDR
        )
    }

    /// WP4 相机输入配置仅对 SDR 普通三色 RAW（Bayer/X-Trans）且处理版本 v4 显示；
    /// 光栅图、X3F、HDR 编辑及非 v4 照片不显示。
    static func showsCameraInputProfileControls(
        isRawSource: Bool,
        isX3fSource: Bool,
        settings: Adjustments,
        sourceSupportsInputProfile: Bool = true
    ) -> Bool {
        isRawSource && !isX3fSource && !settings.isHDREditing &&
            settings.processing.supportsRawFrontEndV4 && sourceSupportsInputProfile
    }

    static func canEditCameraInputProfile(
        isRawSource: Bool,
        isX3fSource: Bool,
        settings: Adjustments,
        locked: Bool,
        sourceSupportsInputProfile: Bool = true
    ) -> Bool {
        showsCameraInputProfileControls(
            isRawSource: isRawSource,
            isX3fSource: isX3fSource,
            settings: settings,
            sourceSupportsInputProfile: sourceSupportsInputProfile
        ) && !locked
    }
}

public typealias MacEditorAdjustmentRules = EditorAdjustmentRules
