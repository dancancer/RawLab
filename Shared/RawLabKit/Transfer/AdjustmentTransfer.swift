import Foundation

public enum AdjustmentTransfer {
    public typealias Field = AdjustmentTransferField
    public typealias Value = AdjustmentTransferValue

    public struct ResolvedWB: Equatable {
        public let camera: Bool; public let temperature: Double; public let tint: Double
        public init(camera: Bool, temperature: Double, tint: Double) { self.camera = camera; self.temperature = temperature; self.tint = tint }
        public static func == (l: Self, r: Self) -> Bool { l.camera == r.camera && Float(l.temperature) == Float(r.temperature) && Float(l.tint) == Float(r.tint) }
    }

    public static func previewCapture(scope: AdjustmentTransferScope, snapshot: PhotoEditState,
                                      committed: PhotoEditState?, context: AdjustmentTransferContext) throws -> AdjustmentTransferPayload {
        if context.storesLookOnSettings {
            guard let committed, snapshot.hasSameAdjustments(as: committed) else { throw AdjustmentTransferError.draftRequiresPreflight }
            return try capture(scope: scope, snapshot: committed, context: context)
        }
        var defaults = Adjustments(); defaults.exposureMode = context.isRaw ? context.defaultExposureMode : .sensor
        if context.isRaw && !context.sourceIsX3f && defaults.processing.supportsRawFrontEndV4 { defaults.captureSharpening = context.defaultCaptureSharpening }
        defaults.waveletNoiseReduction = WaveletDenoiseSettings.baseline(forProcessingVersion: defaults.processing.version, isRaw: context.isRaw, isX3f: context.sourceIsX3f, isHDREditing: context.sourceIsHDR)
        if context.sourceIsHDR { defaults.hdr = HDRSettings() }
        let saved = committed ?? PhotoEditState(settings: defaults, filmID: context.neutralFilmID)
        guard snapshot.settings.hdr == saved.settings.hdr, snapshot.settings.processing == saved.settings.processing,
              snapshot.settings.aiDenoiseEnabled == saved.settings.aiDenoiseEnabled,
              snapshot.settings.aiDenoiseMode == saved.settings.aiDenoiseMode,
              snapshot.settings.recipeSettingsVersion == saved.settings.recipeSettingsVersion,
              snapshot.settings.waveletNoiseReduction == saved.settings.waveletNoiseReduction,
              snapshot.settings.chromaNoiseReduction == saved.settings.chromaNoiseReduction,
              snapshot.settings.localMaskSettings == saved.settings.localMaskSettings,
              snapshot.settings.spotHealSettings == saved.settings.spotHealSettings,
              snapshot.settings.captureSharpening == saved.settings.captureSharpening,
              values(snapshot, context: context) == values(saved, context: context) else { throw AdjustmentTransferError.draftRequiresPreflight }
        return try capture(scope: scope, snapshot: saved, context: context)
    }

    public static func capture(scope: AdjustmentTransferScope, snapshot: PhotoEditState,
                               context: AdjustmentTransferContext) throws -> AdjustmentTransferPayload {
        guard !context.hasUncommittedDraft else { throw AdjustmentTransferError.draftRequiresPreflight }
        if snapshot.settings.isHDREditing {
            guard supportsHDRTransfer(context) else { throw AdjustmentTransferError.incompatible("hdr.source") }
            return try HDRAdjustmentTransfer.capture(settings: snapshot.settings.hdr!, identifier: context.identifier,
                processingVersion: snapshot.settings.processing.version, scope: scope, cameraRAW: context.sourceIsBayerHDR)
        }
        if context.supportsAIDenoise && snapshot.settings.aiDenoiseEnabled {
            if scope.isCustom {} else { throw AdjustmentTransferError.incompatible("ai.copy_scope") }
        }
        try validate(snapshot.settings)
        if !context.storesLookOnSettings {
            guard snapshot.masterRecipeID == snapshot.settings.masterRecipeID else { throw AdjustmentTransferError.invalidPayload("recipe identity") }
        }
        var defaults = Adjustments(); defaults.exposureMode = context.isRaw ? context.defaultExposureMode : .sensor
        defaults.waveletNoiseReduction = WaveletDenoiseSettings.baseline(forProcessingVersion: snapshot.settings.processing.version, isRaw: context.isRaw, isX3f: context.sourceIsX3f, isHDREditing: snapshot.settings.isHDREditing)
        let original = values(snapshot, context: context), neutral = values(PhotoEditState(settings: defaults, filmID: context.neutralFilmID), context: context)
        let selected: Set<Field>
        switch scope.kind {
        case .all: selected = Field.legacyFields(analogAvailable: context.analogAvailable)
        case .custom(let fields): selected = context.analogAvailable ? fields : fields.subtracting(Field.analogFields)
        case .modified:
            selected = Set(Field.common(analogAvailable: context.analogAvailable).filter { field in
                let cur = original[field.rawValue], def = neutral[field.rawValue]
                if context.isRaw && field == .exposureMode,
                   let a = cur?.string, let b = def?.string,
                   (a == "preview" || a == "preview_display") && (b == "preview" || b == "preview_display") {
                    return false
                }
                return cur != def
            })
        }
        let s = snapshot.settings
        let capturedMasks: LocalMaskStackSettings?
        if scope.includeMasks {
            capturedMasks = (scope.kind == .modified && s.localMaskSettings.isEmpty) ? nil : s.localMaskSettings
        } else {
            capturedMasks = nil
        }
        let capturedHeal: SpotHealSettings?
        if scope.includeHeal {
            capturedHeal = (scope.kind == .modified && s.spotHealSettings.isEmpty) ? nil : s.spotHealSettings
        } else {
            capturedHeal = nil
        }
        let capturedCaptureSharpening: CaptureSharpeningSettings?
        if scope.includeCaptureSharpening && context.isRaw && !context.sourceIsX3f && s.processing.supportsRawFrontEndV4 {
            capturedCaptureSharpening = (scope.kind == .modified && s.captureSharpening == context.defaultCaptureSharpening) ? nil : s.captureSharpening
        } else {
            capturedCaptureSharpening = nil
        }
        let recipe = s.masterRecipeID.map { AdjustmentRecipeContext(id: $0, strength: s.recipeScale, settingsVersion: s.recipeSettingsVersion) }
        return try AdjustmentTransferPayload(source: .init(identifier: context.identifier, isRaw: context.isRaw,
                                                           processingVersion: s.processing.version, recipe: recipe),
                                             values: original.filter { selected.contains(Field(rawValue: $0.key)!) },
                                             localMasks: capturedMasks,
                                             spotHeal: capturedHeal,
                                             captureSharpening: capturedCaptureSharpening)
    }

    public static func prepare(payload: AdjustmentTransferPayload, target: PhotoEditState,
                               context: AdjustmentTransferContext) throws -> PhotoEditState {
        guard !context.hasUncommittedDraft else { throw AdjustmentTransferError.draftRequiresPreflight }
        try payload.validate()
        if target.settings.isHDREditing {
            return try prepareHDRTarget(payload: payload, target: target, context: context)
        }
        if payload.source.isHDR { return try prepare(payload: HDRAdjustmentTransfer.legacyPayload(payload), target: target, context: context) }
        if payload.source.processingVersion != target.settings.processing.version { context.transferNotices?(.retainedTargetProcessingVersion) }
        try validate(target.settings)
        if !context.storesLookOnSettings {
            guard target.masterRecipeID == target.settings.masterRecipeID else { throw AdjustmentTransferError.invalidPayload("target recipe identity") }
        }
        var resultSettings = target.settings, filmID = target.filmID, masterRecipeID = target.masterRecipeID
        let selected = payload.fields, before = effectiveNumbers(target.settings, context: context)
        var fullRecipe = false
        if let look = payload[.look]?.object {
            let kind = look["kind"]!.string!, id = look["id"]!.string
            let lookup = kind == "recipe_lut" ? "recipe:\(id!)" : kind == "managed" ? id! : "\(kind):\(id ?? "")"
            guard kind == "neutral" || context.availableLookIDs.contains(lookup) else { throw AdjustmentTransferError.missingLook(lookup) }
            fullRecipe = kind == "recipe" && Field.recipeDependencies(version: payload.source.recipe?.settingsVersion ?? 3).isSubset(of: selected)
            if fullRecipe {
                guard let recipe = payload.source.recipe, MasterRecipe.recipe(for: recipe.id) != nil else { throw AdjustmentTransferError.missingLook(lookup) }
                resultSettings.setTransferRecipe(recipe.id, settingsVersion: recipe.settingsVersion)
                resultSettings.lutID = nil; masterRecipeID = recipe.id; filmID = context.neutralFilmID
            } else {
                resultSettings.setTransferRecipe(nil); masterRecipeID = nil
                let isParametricV5 = kind == "recipe" && (payload.source.recipe?.settingsVersion ?? 3) >= 5
                if context.storesLookOnSettings {
                    switch kind {
                    case "neutral": resultSettings.lutID = nil
                    case "recipe": resultSettings.lutID = isParametricV5 ? nil : "recipe-lut:\(id!)"
                    case "recipe_lut": resultSettings.lutID = "recipe-lut:\(id!)"
                    case "managed": resultSettings.lutID = id!
                    default:
                        guard let native = context.builtinLookIDs[id!] else { throw AdjustmentTransferError.missingLook(lookup) }
                        resultSettings.lutID = native
                    }
                    filmID = resultSettings.lutID
                } else {
                    filmID = kind == "neutral" || isParametricV5 ? (context.neutralFilmID ?? "") : kind == "managed" ? id! : (kind == "recipe" || kind == "recipe_lut") ? "recipe-lut:\(id!)" : "builtin:\(id!)"
                }
            }
        }
        if let strength = payload[.strength]?.number { resultSettings.strength = strength }
        let contextChanged = resultSettings.masterRecipeID != target.settings.masterRecipeID
            || resultSettings.recipeSettingsVersion != target.settings.recipeSettingsVersion
            || resultSettings.recipeScale != target.settings.recipeScale

        for (field, key) in scalarKeys {
            if let value = payload[field]?.number {
                if fullRecipe { resultSettings[keyPath: key] = value }
                else { try assignEffective(sourceEffective(value, field: field, recipe: payload.source.recipe), field: field, to: &resultSettings, context: context) }
            } else if contextChanged && effectiveNumbers(resultSettings, context: context)[field] != before[field] {
                try assignEffective(before[field]!, field: field, to: &resultSettings, context: context)
            }
        }
        for field in Field.allCases where field.hslLocation != nil {
            if let value = payload[field]?.number {
                if fullRecipe { try assignHSL(value, field: field, to: &resultSettings) }
                else { try assignEffective(sourceEffective(value, field: field, recipe: payload.source.recipe), field: field, to: &resultSettings, context: context) }
            } else if contextChanged && effectiveNumbers(resultSettings, context: context)[field] != before[field] {
                try assignEffective(before[field]!, field: field, to: &resultSettings, context: context)
            }
        }
        if context.storesLookOnSettings {
            for field in before.keys where field != .strength {
                guard let value = payload[field]?.number else { continue }
                let expected = sourceEffective(value, field: field, recipe: payload.source.recipe)
                if Float(effectiveNumbers(resultSettings, context: context)[field]!) != Float(expected) {
                    try assignEffective(expected, field: field, to: &resultSettings, context: context)
                }
            }
        }
        try applyWhiteBalance(payload, target: target.settings, to: &resultSettings, context: context, fullRecipe: fullRecipe, contextChanged: contextChanged)
        if let mode = payload[.exposureMode]?.string, payload.source.isRaw || !context.isRaw {
            if !context.isRaw {
                resultSettings.exposureMode = .sensor
            } else if mode == "preview" || mode == "preview_display" {
                if resultSettings.exposureMode != .preview && resultSettings.exposureMode != .previewDisplay {
                    resultSettings.exposureMode = .previewDisplay
                }
            } else {
                resultSettings.exposureMode = ExposureMode(rawValue: mode) ?? .sensor
            }
        }
        for (field, key) in effectKeys where field != .grainAmount && payload[field]?.number != nil && resultSettings.effectSettings[keyPath: key] != payload[field]!.number! {
            var effects = resultSettings.effectSettings; effects[keyPath: key] = payload[field]!.number!; resultSettings.photoEffects = effects.isDefault ? nil : effects
        }
        try applyObjects(payload, to: &resultSettings, context: context)
        for field in Field.v5RefinementScalars where field != .texture {
            if let value = payload[field]?.number {
                if fullRecipe { setV5Scalar(value, field: field, to: &resultSettings) }
                else { try assignEffective(sourceEffective(value, field: field, recipe: payload.source.recipe), field: field, to: &resultSettings, context: context) }
            } else if contextChanged && effectiveNumbers(resultSettings, context: context)[field] != before[field] {
                try assignEffective(before[field]!, field: field, to: &resultSettings, context: context)
            }
        }
        let refinements = try AdjustmentTransferRefinement.applying(
            payload, original: AdjustmentTransferRefinement.values(
                curve: target.settings.curveSettings, grading: target.settings.gradingSettings,
                selectiveColor: target.settings.selectiveColorSettings
            ),
            previousScale: target.settings.refinementScale, targetScale: resultSettings.refinementScale, fullRecipe: fullRecipe,
            previousV5Scale: target.settings.v5RefinementScale, targetV5Scale: resultSettings.v5RefinementScale
        )
        if let c = refinements[.curve]?.curve { resultSettings.curveSettings.master = c.master; resultSettings.curveSettings.channels = c.channels }
        if let lum = payload[.curveApplyToLuminosity]?.boolean { resultSettings.curveSettings.applyToLuminosity = lum }
        if let p = refinements[.curveParametric]?.parametricCurve { resultSettings.curveSettings.parametric = p }
        for field in Field.refinementObjects { if let z = field.gradingZone, let w = refinements[field]?.gradingWheel { resultSettings.gradingSettings[z] = w } }
        if let g = refinements[.gradingGlobal]?.gradingWheel { resultSettings.gradingSettings.global = g }
        if let b = payload[.gradingBlending]?.number { resultSettings.gradingSettings.blending = b }
        if let bal = payload[.gradingBalance]?.number { resultSettings.gradingSettings.balance = bal }
        if let sc = refinements[.selectiveColor]?.selectiveColorSettings { resultSettings.selectiveColorSettings = sc }
        if let masks = payload.localMasks { resultSettings.localMaskSettings = masks }
        if let heal = payload.spotHeal { resultSettings.spotHealSettings = heal }
        if let cs = payload.captureSharpening, context.isRaw && !context.sourceIsX3f && resultSettings.processing.supportsRawFrontEndV4 { resultSettings.captureSharpening = cs }
        try validate(resultSettings)
        let actual = effectiveNumbers(resultSettings, context: context)
        for field in before.keys where field != .strength {
            let expected = payload[field]?.number.map { sourceEffective($0, field: field, recipe: payload.source.recipe) } ?? before[field]!
            guard Float(actual[field]!) == Float(expected) else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
        }
        var candidate = target.replacing(settings: resultSettings, preservingFilmID: filmID)
        candidate.masterRecipeID = masterRecipeID
        if values(candidate, context: context) == values(target, context: context)
            && resultSettings.recipeSettingsVersion == target.settings.recipeSettingsVersion
            && resultSettings.waveletNoiseReduction == target.settings.waveletNoiseReduction
            && resultSettings.chromaNoiseReduction == target.settings.chromaNoiseReduction
            && resultSettings.localMaskSettings == target.settings.localMaskSettings
            && resultSettings.spotHealSettings == target.settings.spotHealSettings
            && resultSettings.captureSharpening == target.settings.captureSharpening { return target }
        return candidate
    }

    public static func validate(_ settings: Adjustments) throws {
        do { try settings.validateResetValues() } catch { throw AdjustmentTransferError.unrepresentable("native range") }
        if let id = settings.masterRecipeID, MasterRecipe.recipe(for: id) == nil { throw AdjustmentTransferError.missingLook("recipe:\(id)") }
    }
    private static func prepareHDRTarget(payload: AdjustmentTransferPayload, target: PhotoEditState, context: AdjustmentTransferContext) throws -> PhotoEditState {
        if payload.localMasks != nil || payload.spotHeal != nil {
            throw AdjustmentTransferError.incompatible("HDR mode does not support SDR local masks or spot heal")
        }
        guard supportsHDRTransfer(context) else { throw AdjustmentTransferError.incompatible("hdr.source") }
        let canApplyCaptureSharpening = context.isRaw && context.sourceIsBayerHDR && !context.sourceIsX3f && target.settings.processing.supportsRawFrontEndV4
        if payload.captureSharpening != nil && !canApplyCaptureSharpening && payload.values.isEmpty {
            throw AdjustmentTransferError.incompatible("capture_sharpening")
        }
        var result = target
        let hdr = try HDRAdjustmentTransfer.prepare(payload: payload, target: target.settings.hdr!, cameraRAW: context.sourceIsBayerHDR)
        guard hdr.lookSettings.assetIsAvailable() else { throw AdjustmentTransferError.missingLook(hdr.lookSettings.name ?? "HDR LUT") }
        result.settings.hdr = hdr
        if let cs = payload.captureSharpening, canApplyCaptureSharpening { result.settings.captureSharpening = cs }
        if payload.fields.contains(.hdrCameraDevelopment) {
            guard let validateHDR = context.validateHDRCameraRequest else { throw AdjustmentTransferError.incompatible("hdr.camera_development") }
            if !context.storesLookOnSettings {
                if hdr.cameraDevelopmentSettings.fbddLevel != 0 { result.settings.hdrCameraAIEnabled = false }
                var dev = result.settings; dev.hdrCameraAIEnabled = false; try validateHDR(dev)
            } else { try validateHDR(result.settings) }
        }
        return result
    }
    private static func supportsHDRTransfer(_ context: AdjustmentTransferContext) -> Bool {
        (!context.isRaw && context.sourceIsHDR) || (context.isRaw && context.sourceSupportsCameraHDR)
    }
    public static func isRecipeScaled(_ field: Field, version: Int = 3) -> Bool {
        [.exposure, .contrast, .highlights, .shadows, .saturation].contains(field)
            || (version >= 4 && Field.refinementScalars.contains(field))
            || (version >= 5 && Field.v5RefinementScalars.contains(field))
    }
    public static func sourceEffective(_ value: Double, field: Field, recipe: AdjustmentRecipeContext?) -> Double {
        let scale = recipe?.strength ?? 1
        if field.hslLocation != nil { return min(100, max(-100, value * ((recipe?.settingsVersion ?? 2) >= 3 ? scale : 1))) }
        if field == .contrast || field == .saturation { return 1 + (value - 1) * scale }
        if (recipe?.settingsVersion ?? 3) >= 4 && Field.refinementScalars.contains(field) {
            let limit = field == .sCurve ? 1.0 : 100.0; return min(limit, max(-limit, value * scale))
        }
        if (recipe?.settingsVersion ?? 3) >= 5 && Field.v5RefinementScalars.contains(field) {
            let lo = Field.v5UnsignedScalars.contains(field) ? 0.0 : -100.0
            return min(100.0, max(lo, value * scale))
        }
        return isRecipeScaled(field) ? value * scale : value
    }
    private static func setV5Scalar(_ value: Double, field: Field, to settings: inout Adjustments) {
        if let key = scalarKeys[field] { settings[keyPath: key] = value; return }
        if let key = calibrationKeys[field] {
            var cal = settings.calibrationSettings; cal[keyPath: key] = value; settings.calibrationSettings = cal; return
        }
        if let key = filmOpticsKeys[field] {
            var opt = settings.filmOpticsSettings; opt[keyPath: key] = value; settings.filmOpticsSettings = opt; return
        }
        if field == .grainAmount {
            var eff = settings.effectSettings; eff.grainAmount = value; settings.photoEffects = eff.isDefault ? nil : eff
        }
    }
    public static func assignEffective(_ value: Double, field: Field, to settings: inout Adjustments,
                                       context: AdjustmentTransferContext? = nil) throws {
        let scale = settings.recipeScale
        let range = (context?.storesLookOnSettings == true ? field.spec.iosModel : field.spec.macosModel).closedRange
        if field.hslLocation != nil {
            let hslScale = settings.recipeSettingsVersion >= 3 ? scale : 1
            guard hslScale != 0 || value == 0 else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            let raw = hslScale == 0 ? 0 : value / hslScale
            let wanted = Float(value)
            if hslScale != 1, raw.isFinite, let range {
                if !range.contains(raw) {
                    var candidate = settings
                    try assignHSL(min(range.upperBound, max(range.lowerBound, raw)), field: field, to: &candidate)
                    if Float(effectiveNumbers(candidate, context: context)[field]!) == wanted {
                        settings = candidate; return
                    }
                } else {
                    var preferred = settings
                    try assignHSL(raw, field: field, to: &preferred)
                    if Float(effectiveNumbers(preferred, context: context)[field]!) == wanted {
                        settings = preferred; return
                    }
                    let rawFloat = hslScale == 0 ? 0 : Double(wanted) / hslScale
                    if rawFloat.isFinite {
                        var fallback = settings
                        try assignHSL(min(range.upperBound, max(range.lowerBound, rawFloat)), field: field, to: &fallback)
                        if Float(effectiveNumbers(fallback, context: context)[field]!) == wanted {
                            settings = fallback; return
                        }
                    }
                }
            }
            try assignHSL(raw, field: field, to: &settings); return
        }
        let identity: Double = [.contrast, .saturation].contains(field) ? 1 : 0
        if isRecipeScaled(field, version: settings.recipeSettingsVersion) {
            guard scale != 0 || value == identity else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
            let raw = scale == 0 ? identity : identity + (value - identity) / scale
            let wanted = Float(value)
            if scale != 1, raw.isFinite, let range {
                if !range.contains(raw) {
                    var candidate = settings
                    setV5Scalar(min(range.upperBound, max(range.lowerBound, raw)), field: field, to: &candidate)
                    if Float(effectiveNumbers(candidate, context: context)[field]!) == wanted {
                        settings = candidate; return
                    }
                } else {
                    var preferred = settings
                    setV5Scalar(raw, field: field, to: &preferred)
                    if Float(effectiveNumbers(preferred, context: context)[field]!) == wanted {
                        settings = preferred; return
                    }
                    let rawFloat = scale == 0 ? identity : identity + (Double(wanted) - identity) / scale
                    if rawFloat.isFinite {
                        var fallback = settings
                        setV5Scalar(min(range.upperBound, max(range.lowerBound, rawFloat)), field: field, to: &fallback)
                        if Float(effectiveNumbers(fallback, context: context)[field]!) == wanted {
                            settings = fallback; return
                        }
                    }
                }
            }
            setV5Scalar(raw, field: field, to: &settings)
        } else { setV5Scalar(value, field: field, to: &settings) }
    }
    public static func assignHSL(_ value: Double, field: Field, to settings: inout Adjustments) throws {
        let loc = field.hslLocation!; var hsl = settings.hslSettings
        if hsl.value(HSLAxis(rawValue: loc.axis)!, channel: loc.channel) == value { return }
        guard hsl.setExact(HSLAxis(rawValue: loc.axis)!, channel: loc.channel, value: value) else { throw AdjustmentTransferError.unrepresentable(field.rawValue) }
        settings.hsl = hsl.isIdentity ? nil : hsl
    }

    public static let scalarKeys: [Field: WritableKeyPath<Adjustments, Double>] = [
        .strength: \.strength, .exposure: \.exposure, .contrast: \.contrast, .highlights: \.highlights,
        .shadows: \.shadows, .sCurve: \.toneCurve, .saturation: \.saturation, .sharpening: \.sharpening,
        .blackPoint: \.blackPoint, .whitePoint: \.whitePoint, .vibrance: \.vibrance,
        .clarity: \.clarity, .dehaze: \.dehaze, .texture: \.texture
    ]
    public static let calibrationKeys: [Field: WritableKeyPath<CameraCalibrationSettings, Double>] = [
        .calibrationShadowTint: \.shadowTint,
        .calibrationRedHue: \.redHue, .calibrationRedSaturation: \.redSaturation,
        .calibrationGreenHue: \.greenHue, .calibrationGreenSaturation: \.greenSaturation,
        .calibrationBlueHue: \.blueHue, .calibrationBlueSaturation: \.blueSaturation
    ]
    public static let filmOpticsKeys: [Field: WritableKeyPath<FilmOpticsSettings, Double>] = [
        .halationAmount: \.halationAmount, .halationThreshold: \.halationThreshold,
        .halationRadius: \.halationRadius, .halationHue: \.halationHue,
        .bloomAmount: \.bloomAmount, .bloomThreshold: \.bloomThreshold, .bloomRadius: \.bloomRadius
    ]
    public static let sharpenV2Keys: [Field: WritableKeyPath<SharpenV2Settings, Double>] = [
        .sharpeningRadius: \.radius, .sharpeningDetail: \.detail, .sharpeningMasking: \.masking
    ]
    public static let defringeKeys: [Field: WritableKeyPath<LensCorrectionSettings, Double>] = [
        .lensDefringePurpleAmount: \.defringePurpleAmount, .lensDefringePurpleHue: \.defringePurpleHue,
        .lensDefringeGreenAmount: \.defringeGreenAmount, .lensDefringeGreenHue: \.defringeGreenHue
    ]
    public static let effectKeys: [Field: WritableKeyPath<PhotoEffectsSettings, Double>] = [
        .vignetteAmount: \.vignetteAmount, .vignetteMidpoint: \.vignetteMidpoint, .vignetteRoundness: \.vignetteRoundness,
        .vignetteFeather: \.vignetteFeather, .vignetteHighlights: \.vignetteHighlights,
        .grainAmount: \.grainAmount, .grainSize: \.grainSize, .grainRoughness: \.grainRoughness
    ]
    public static let geometryKeys: [Field: WritableKeyPath<GeometrySettings, Double>] = [
        .cropX: \.cropX, .cropY: \.cropY, .cropWidth: \.cropWidth, .cropHeight: \.cropHeight,
        .straighten: \.straightenDegrees, .perspectiveHorizontal: \.perspectiveHorizontal, .perspectiveVertical: \.perspectiveVertical
    ]

    public static func effectiveNumbers(_ settings: Adjustments, context: AdjustmentTransferContext? = nil) -> [Field: Double] {
        if context?.usesAsShotWhiteBalanceFromSettings == false {
            let rendered = settings.renderedRecipe(cameraTemperature: 6500, cameraTint: 0)
            var result = scalarKeys.mapValues { Double(Float(rendered[keyPath: $0])) }
            for (f, kp) in calibrationKeys { result[f] = rendered.calibrationSettings[keyPath: kp] }
            result[.halationAmount] = rendered.filmOpticsSettings.halationAmount
            result[.bloomAmount] = rendered.filmOpticsSettings.bloomAmount
            result[.grainAmount] = rendered.effectSettings.grainAmount
            for f in Field.allCases { if let loc = f.hslLocation { result[f] = rendered.hslSettings.value(HSLAxis(rawValue: loc.axis)!, channel: loc.channel) } }
            return result
        }
        let r = settings.resolvedRenderValues()
        let cal = settings.renderCalibrationSettings, opt = settings.renderFilmOpticsSettings, eff = settings.renderEffectSettings
        var result: [Field: Double] = [
            .strength: settings.strength, .exposure: Double(r.exposureEV), .contrast: Double(r.contrast),
            .highlights: Double(r.highlights), .shadows: Double(r.shadows),
            .sCurve: Double(Float(min(1, max(-1, settings.toneCurve * settings.refinementScale)))),
            .saturation: Double(r.saturation), .sharpening: Double(r.sharpening),
            .blackPoint: settings.renderToneSettings.blackPoint, .whitePoint: settings.renderToneSettings.whitePoint,
            .vibrance: settings.renderToneSettings.vibrance,
            .clarity: settings.renderAtmosphereSettings.clarity,
            .dehaze: settings.renderAtmosphereSettings.dehaze,
            .texture: settings.renderAtmosphereSettings.texture,
            .halationAmount: opt.halationAmount,
            .bloomAmount: opt.bloomAmount,
            .grainAmount: eff.grainAmount
        ]
        for (f, kp) in calibrationKeys { result[f] = cal[keyPath: kp] }
        for f in Field.allCases { if let loc = f.hslLocation { result[f] = settings.renderHSLSettings.value(HSLAxis(rawValue: loc.axis)!, channel: loc.channel) } }
        return result
    }

    public static func values(_ snapshot: PhotoEditState, context: AdjustmentTransferContext) -> [String: Value] {
        let s = snapshot.settings, isRaw = context.isRaw
        var result = [String: Value]()
        result[Field.curve.rawValue] = s.curveSettings.transferValue
        result[Field.curveApplyToLuminosity.rawValue] = .boolean(s.curveSettings.applyToLuminosity)
        result[Field.curveParametric.rawValue] = s.curveSettings.parametric.transferValue
        for (field, key) in scalarKeys { result[field.rawValue] = .number(s[keyPath: key]) }
        if context.storesLookOnSettings { result[Field.strength.rawValue] = .number(s.masterRecipeID != nil ? s.recipeScale : Double(s.clampedLUTStrength)) }
        let look: [String: Value]
        if let recipe = s.masterRecipeID { look = ["kind": .string("recipe"), "id": .string(recipe)] }
        else if context.storesLookOnSettings {
            if let id = s.lutID {
                if id.hasPrefix("recipe-lut:") { look = ["kind": .string("recipe_lut"), "id": .string(String(id.dropFirst(11)))] }
                else if let filename = context.builtinLookIDs.first(where: { $0.value == id })?.key { look = ["kind": .string("builtin"), "id": .string(filename)] }
                else { look = ["kind": .string("managed"), "id": .string(id)] }
            } else { look = ["kind": .string("neutral"), "id": .null] }
        } else {
            let filmID = snapshot.filmID ?? ""
            if filmID.isEmpty { look = ["kind": .string("neutral"), "id": .null] }
            else if filmID.hasPrefix("builtin:") { look = ["kind": .string("builtin"), "id": .string(String(filmID.dropFirst(8)))] }
            else if filmID.hasPrefix("recipe-lut:") { look = ["kind": .string("recipe_lut"), "id": .string(String(filmID.dropFirst(11)))] }
            else { look = ["kind": .string("managed"), "id": .string(filmID)] }
        }
        result[Field.look.rawValue] = .object(look)
        result[Field.opticalDiffusion.rawValue] = s.opticalDiffusion.flatMap { $0.isDefault ? nil : $0.transferValue } ?? .null
        result[Field.filmEmulsion.rawValue] = s.filmEmulsion.flatMap { $0.isDefault ? nil : $0.transferValue } ?? .null
        result[Field.exposureMode.rawValue] = .string(!isRaw ? "sensor" : s.exposureMode.rawValue)
        let camera = !isRaw || (context.usesAsShotWhiteBalanceFromSettings ? s.usesAsShotWhiteBalance : s.whiteBalanceMode == .camera), hasRecipe = s.masterRecipeID != nil
        let rasterRelative = !isRaw && !hasRecipe && (s.temperature != 6500 || s.tint != 0)
        result[Field.whiteBalanceMode.rawValue] = .string(!isRaw ? (rasterRelative ? "relative" : "none") : camera ? "camera" : "temperature")
        result[Field.temperature.rawValue] = rasterRelative ? .number(s.temperature) : ((!isRaw || camera) ? .null : .number(s.temperature))
        result[Field.tint.rawValue] = hasRecipe ? .number(s.tint) : rasterRelative ? .number(s.tint) : ((!isRaw || camera) ? .null : .number(s.tint))
        for f in Field.allCases {
            if let loc = f.hslLocation { result[f.rawValue] = .number(s.hslSettings.value(HSLAxis(rawValue: loc.axis)!, channel: loc.channel)) }
            if let zone = f.gradingZone { result[f.rawValue] = s.gradingSettings[zone].transferValue }
        }
        result[Field.gradingGlobal.rawValue] = s.gradingSettings.global.transferValue
        result[Field.gradingBlending.rawValue] = .number(s.gradingSettings.blending)
        result[Field.gradingBalance.rawValue] = .number(s.gradingSettings.balance)
        for (field, key) in calibrationKeys { result[field.rawValue] = .number(s.calibrationSettings[keyPath: key]) }
        result[Field.pointColor.rawValue] = s.pointColorSettings.transferValue
        result[Field.selectiveColor.rawValue] = s.selectiveColorSettings.transferValue
        result[Field.bwEnabled.rawValue] = .boolean(s.bwMixerSettings.enabled)
        result[Field.bwMixer.rawValue] = s.bwMixerSettings.mixer.transferValue
        for (field, key) in effectKeys { result[field.rawValue] = .number(s.effectSettings[keyPath: key]) }
        result[Field.grainToneCurve.rawValue] = .string(s.effectSettings.grainToneCurve.rawValue)
        result[Field.grainFormatPreset.rawValue] = .string(s.effectSettings.grainFormatPreset.rawValue)
        for (field, key) in filmOpticsKeys { result[field.rawValue] = .number(s.filmOpticsSettings[keyPath: key]) }
        for (field, key) in sharpenV2Keys { result[field.rawValue] = .number(s.sharpenV2Settings[keyPath: key]) }
        result[Field.sharpeningLuminanceV2.rawValue] = .boolean(s.sharpenV2Settings.luminanceV2)
        let w = s.waveletNoiseReduction
        result[Field.rawDenoise.rawValue] = .number(context.supportsRawDenoise && isRaw ? s.rawNoiseReduction : 0)
        result[Field.postRGBDenoise.rawValue] = .number(0)
        result[Field.chromaDenoise.rawValue] = .number(Double(s.chromaNoiseReduction))
        result[Field.waveletDenoise.rawValue] = .object(["enabled": .boolean(w.enabled), "luma": .number(w.luma), "chroma": .number(w.chroma), "coarse": .number(w.coarse), "preset": .string(w.preset.rawValue)])
        let g = s.geometrySettings
        result[Field.quarterTurns.rawValue] = .number(Double(g.quarterTurns))
        result[Field.flipHorizontal.rawValue] = .boolean(g.flipHorizontal); result[Field.flipVertical.rawValue] = .boolean(g.flipVertical)
        for (field, key) in geometryKeys { result[field.rawValue] = .number(g[keyPath: key]) }
        let lens = (!context.rejectsNonNeutralLensOnRaster || isRaw) ? s.lensSettings : LensCorrectionSettings()
        result[Field.lensDistortion.rawValue] = .boolean(lens.distortion); result[Field.lensTCA.rawValue] = .boolean(lens.tca)
        result[Field.lensVignetting.rawValue] = .boolean(lens.vignetting); result[Field.lensAutoCrop.rawValue] = .boolean(lens.autoCrop)
        result[Field.lensProfile.rawValue] = lens.mode == .automatic ? .null : .string(lens.coreProfileID)
        for (field, key) in defringeKeys { result[field.rawValue] = .number(s.lensSettings[keyPath: key]) }
        return result
    }

    public static func applyObjects(_ payload: AdjustmentTransferPayload, to settings: inout Adjustments, context: AdjustmentTransferContext) throws {
        if let pc = payload[.pointColor]?.pointColorSettings { settings.pointColorSettings = pc }
        if context.analogAvailable, let diffValue = payload[.opticalDiffusion] {
            if diffValue == .null { settings.opticalDiffusion = nil }
            else if let decoded = diffValue.opticalDiffusionSettings { settings.opticalDiffusion = decoded.isDefault ? nil : decoded }
        }
        if context.analogAvailable, let filmValue = payload[.filmEmulsion] {
            if filmValue == .null { settings.filmEmulsion = nil }
            else if let decoded = filmValue.filmEmulsionSettings { settings.filmEmulsion = decoded.isDefault ? nil : decoded }
        }
        if payload[.bwEnabled] != nil || payload[.bwMixer] != nil {
            var bw = settings.bwMixerSettings
            if let b = payload[.bwEnabled]?.boolean { bw.enabled = b }
            if let m = payload[.bwMixer]?.bwMixerWeights { bw.mixer = m }
            settings.bwMixerSettings = bw
        }
        if let rawCurve = payload[.grainToneCurve]?.string, let curve = GrainToneCurve(rawValue: rawCurve) {
            var effects = settings.effectSettings; effects.grainToneCurve = curve
            settings.photoEffects = effects.isDefault ? nil : effects
        }
        if let rawPreset = payload[.grainFormatPreset]?.string, let preset = GrainFormatPreset(rawValue: rawPreset) {
            var effects = settings.effectSettings; effects.grainFormatPreset = preset
            settings.photoEffects = effects.isDefault ? nil : effects
        }
        if !payload.fields.isDisjoint(with: Set(filmOpticsKeys.keys)) {
            var optics = settings.filmOpticsSettings
            for (field, key) in filmOpticsKeys where field != .halationAmount && field != .bloomAmount {
                if let v = payload[field]?.number { optics[keyPath: key] = v }
            }
            settings.filmOpticsSettings = optics
        }
        if payload[.sharpeningLuminanceV2] != nil || !payload.fields.isDisjoint(with: Set(sharpenV2Keys.keys)) {
            var sh = settings.sharpenV2Settings
            if let b = payload[.sharpeningLuminanceV2]?.boolean { sh.luminanceV2 = b }
            for (field, key) in sharpenV2Keys { if let v = payload[field]?.number { sh[keyPath: key] = v } }
            settings.sharpenV2Settings = sh
        }
        if !context.supportsRawDenoise {
            if (payload[.rawDenoise]?.number ?? 0) != 0 { context.transferNotices?(.ignoredRawDenoise) }
        } else if let raw = payload[.rawDenoise]?.number, payload.source.isRaw || !context.isRaw {
            if raw != 0 && (settings.aiDenoiseEnabled || !context.isRaw || !settings.supportsRawNoiseReduction) { context.transferNotices?(.ignoredRawDenoise) }
            else if !settings.aiDenoiseEnabled {
                settings.rawNoiseReduction = raw
                if raw != 0, !settings.waveletNoiseReduction.enabled { settings.waveletNoiseReduction = WaveletDenoiseSettings() }
            }
        }
        if (payload[.postRGBDenoise]?.number ?? 0) != 0 { context.transferNotices?(.ignoredPostRGBDenoise) }
        if let value = payload[.chromaDenoise] {
            let chroma = Int((value.number ?? 0).rounded())
            if context.supportsAIDenoise && settings.aiDenoiseEnabled { if chroma != 0 { context.transferNotices?(.ignoredTargetDenoise) } }
            else {
                settings.chromaNoiseReduction = chroma
                if context.supportsRawDenoise && chroma != 0, !settings.waveletNoiseReduction.enabled { settings.waveletNoiseReduction = WaveletDenoiseSettings() }
            }
        }
        if let value = payload[.waveletDenoise] {
            let decoded: WaveletDenoiseSettings
            if let w = value.object {
                let luma = w["luma"]!.number!, chroma = w["chroma"]!.number!, coarse = w["coarse"]!.number!, ps = w["preset"]!.string!
                if context.storesLookOnSettings {
                    guard WaveletDenoiseSettings.computedPreset(luma: luma, chroma: chroma, coarse: coarse).rawValue == ps else {
                        throw AdjustmentTransferError.unrepresentable("detail.denoise.wavelet.preset")
                    }
                }
                decoded = WaveletDenoiseSettings(enabled: w["enabled"]!.boolean!, luma: luma, chroma: chroma, coarse: coarse, preset: DenoisePreset(rawValue: ps)!)
            } else { decoded = WaveletDenoiseSettings() }
            if context.supportsAIDenoise && settings.aiDenoiseEnabled { if decoded != WaveletDenoiseSettings() { context.transferNotices?(.ignoredTargetDenoise) } }
            else { settings.waveletNoiseReduction = decoded }
        }
        if payload.fields.contains(where: { $0.group == "geometry" && !Field.lensFields.contains($0) }) {
            var g = settings.geometrySettings
            if let t = payload[.quarterTurns]?.number { g.quarterTurns = Int(t) }
            if let f = payload[.flipHorizontal]?.boolean { g.flipHorizontal = f }
            if let f = payload[.flipVertical]?.boolean { g.flipVertical = f }
            for (field, key) in geometryKeys { if let v = payload[field]?.number { g[keyPath: key] = v } }
            guard g.isValid else { throw AdjustmentTransferError.unrepresentable("geometry.crop") }
            if g != settings.geometrySettings { settings.setGeometrySettings(g) }
        }
        if !payload.fields.isDisjoint(with: Field.lensFields) {
            let neutral: [Field: Value] = [.lensDistortion: .boolean(false), .lensTCA: .boolean(false), .lensVignetting: .boolean(false), .lensAutoCrop: .boolean(true), .lensProfile: .null]
            let isNeutralLens = neutral.allSatisfy { payload[$0.key] == nil || payload[$0.key] == $0.value }
            if context.rejectsNonNeutralLensOnRaster && !context.isRaw { guard isNeutralLens else { throw AdjustmentTransferError.incompatible("geometry.lens") } }
            if payload.source.isRaw || !context.isRaw || !isNeutralLens {
                var lens = settings.lensSettings
                if let v = payload[.lensDistortion]?.boolean { lens.distortion = v }
                if let v = payload[.lensTCA]?.boolean { lens.tca = v }
                if let v = payload[.lensVignetting]?.boolean { lens.vignetting = v }
                if let v = payload[.lensAutoCrop]?.boolean { lens.autoCrop = v }
                if let v = payload[.lensProfile] {
                    lens.mode = v == .null ? .automatic : .manual
                    lens.profileID = v.string == "__rawlab_manual_selection_required__" ? nil : v.string
                }
                if lens.isEnabled && lens.mode == .manual && lens.profileID == nil { throw AdjustmentTransferError.unrepresentable(Field.lensProfile.rawValue) }
                if context.rejectsNonNeutralLensOnRaster { guard context.isRaw || !lens.isEnabled else { throw AdjustmentTransferError.incompatible("geometry.lens") } }
                if lens.isEnabled {
                    guard let validate = context.validateLensRequest else { throw AdjustmentTransferError.incompatible("target lens calibration unavailable") }
                    try validate(lens)
                }
                let e = settings.lensSettings
                if lens.distortion != e.distortion || lens.tca != e.tca || lens.vignetting != e.vignetting || lens.autoCrop != e.autoCrop || lens.mode != e.mode || (lens.mode == .manual && lens.profileID != e.profileID) {
                    settings.lensCorrection = lens == LensCorrectionSettings() ? nil : lens
                }
            }
        }
        if !payload.fields.isDisjoint(with: Set(defringeKeys.keys)) {
            var lens = settings.lensSettings
            for (field, key) in defringeKeys { if let v = payload[field]?.number { lens[keyPath: key] = v } }
            settings.lensCorrection = lens == LensCorrectionSettings() ? nil : lens
        }
    }

    public static func renderWB(_ settings: Adjustments, context: AdjustmentTransferContext) -> ResolvedWB {
        if context.usesAsShotWhiteBalanceFromSettings {
            let r = settings.resolvedRenderValues()
            return ResolvedWB(camera: !r.usesTemperatureWB, temperature: Double(r.temperature), tint: Double(r.tint))
        }
        let r = settings.renderedRecipe(cameraTemperature: context.cameraTemperature ?? 6500, cameraTint: context.cameraTint ?? 0)
        let camera = r.whiteBalanceMode == .camera
        return ResolvedWB(camera: camera, temperature: camera ? 6500 : Double(Float(r.temperature)), tint: camera ? 0 : Double(Float(r.tint)))
    }

    private static func targetCamera(_ target: Adjustments, context: AdjustmentTransferContext) throws -> WhiteBalance {
        if context.usesAsShotWhiteBalanceFromSettings {
            guard let camera = target.asShotWhiteBalance else { throw AdjustmentTransferError.incompatible("target camera white balance unavailable") }
            return camera
        }
        guard let t = context.cameraTemperature, let n = context.cameraTint, t.isFinite, n.isFinite,
              Adjustments.temperatureRange.contains(t), Adjustments.tintRange.contains(n) else {
            throw AdjustmentTransferError.incompatible("target camera white balance unavailable")
        }
        return WhiteBalance(temperature: t, tint: n)
    }

    private static func requireTargetCalibration(_ target: Adjustments, context: AdjustmentTransferContext) throws {
        let usesAsShot = context.usesAsShotWhiteBalanceFromSettings ? target.usesAsShotWhiteBalance : (target.whiteBalanceMode == .camera)
        if target.masterRecipeID != nil && (target.tint * target.recipeScale != 0 || !usesAsShot) { _ = try targetCamera(target, context: context) }
    }

    public static func applyWhiteBalance(_ payload: AdjustmentTransferPayload, target: Adjustments, to result: inout Adjustments,
                                         context: AdjustmentTransferContext, fullRecipe: Bool, contextChanged: Bool) throws {
        var selected = payload.fields.intersection(Field.whiteBalanceFields)
        if !payload.source.isRaw && context.isRaw && (payload.source.recipe == nil || !selected.contains(.tint)) { selected.removeAll() }
        if selected.isEmpty {
            if context.isRaw && contextChanged && renderWB(result, context: context) != renderWB(target, context: context) {
                try requireTargetCalibration(target, context: context)
                let desired = renderWB(target, context: context)
                try applyResolvedWB(desired, to: &result, target: target, context: context)
                let targetIsAsShot = context.usesAsShotWhiteBalanceFromSettings ? target.usesAsShotWhiteBalance : (target.whiteBalanceMode == .camera)
                if targetIsAsShot && result.masterRecipeID != nil {
                    var camera = result
                    camera.whiteBalanceMode = .camera
                    camera.temperature = target.temperature
                    if renderWB(camera, context: context) == desired { result = camera }
                }
            }
            return
        }
        if !context.isRaw && payload.source.isRaw {
            let neutral: [Field: Value] = [.whiteBalanceMode: .string("camera"), .temperature: .null, .tint: payload.source.recipe == nil ? .null : .number(0)]
            let recipe = payload.source.recipe.flatMap { MasterRecipe.recipe(for: $0.id) }
            let recipeTint = recipe?.tintDelta
            let legacyTint = (payload.source.recipe?.settingsVersion ?? 5) <= 4 ? recipe?.legacyDefaults?.tintDelta : nil
            let defaultRecipeTint = fullRecipe && ((recipeTint != nil && payload[.tint]?.number == recipeTint) || (legacyTint != nil && payload[.tint]?.number == legacyTint))
            guard neutral.allSatisfy({ payload[$0.key] == nil || payload[$0.key] == $0.value || ($0.key == .tint && defaultRecipeTint) }) else {
                throw AdjustmentTransferError.incompatible("color.white_balance")
            }
            if !fullRecipe { return }
        }
        let targetValues = values(PhotoEditState(settings: target, filmID: context.neutralFilmID ?? "", masterRecipeID: target.masterRecipeID), context: context)
        let targetRecipe = target.masterRecipeID.map { AdjustmentRecipeContext(id: $0, strength: target.recipeScale, settingsVersion: target.recipeSettingsVersion) }
        if !contextChanged && payload.source.isRaw == context.isRaw && payload.source.recipe == targetRecipe && selected.allSatisfy({ payload[$0] == targetValues[$0.rawValue] }) { return }
        if selected == Field.whiteBalanceFields {
            let mode = payload[.whiteBalanceMode]!.string!
            if !context.isRaw && !payload.source.isRaw {
                if mode == "relative", let temp = payload[.temperature]?.number, let tint = payload[.tint]?.number {
                    result.whiteBalanceMode = .camera; result.temperature = temp; result.tint = tint
                } else if context.usesAsShotWhiteBalanceFromSettings { result.resetWhiteBalance() }
                else { result.whiteBalanceMode = .camera; result.temperature = 6500; result.tint = 0 }
                return
            }
            let balance: [String: Value] = [
                "mode": .string(mode == "none" && payload.source.recipe != nil ? "camera" : mode),
                "temperature": payload[.temperature]!, "tint": .number(payload[.tint]?.number ?? 0),
                "tint_mode": .string(payload.source.recipe != nil || mode == "camera" ? "camera_offset" : "absolute")
            ]
            let desired = try resolvedWB(balance, recipe: payload.source.recipe, target: target, context: context)
            if fullRecipe {
                applyLogicalWB(balance, to: &result, context: context)
                if !context.usesAsShotWhiteBalanceFromSettings && context.isRaw && renderWB(result, context: context) != desired {
                    try applyResolvedWB(desired, to: &result, target: target, context: context)
                    if balance["mode"]!.string == "camera" { result.whiteBalanceMode = .camera }
                }
            } else if context.isRaw { try applyResolvedWB(desired, to: &result, target: target, context: context) }
            return
        }
        if !context.isRaw {
            guard !payload.source.isRaw else { return }
            if payload[.whiteBalanceMode]?.string == "none" {
                if payload[.temperature]?.number != nil || payload[.tint]?.number != nil { throw AdjustmentTransferError.incompatible("select white balance mode with temperature/tint") }
                if context.usesAsShotWhiteBalanceFromSettings { result.resetWhiteBalance() } else { result.whiteBalanceMode = .camera; result.temperature = 6500; result.tint = 0 }
                return
            }
            if let temp = payload[.temperature]?.number { result.whiteBalanceMode = .camera; result.temperature = temp }
            if let tint = payload[.tint]?.number { result.whiteBalanceMode = .camera; result.tint = tint }
            return
        }
        let selectedMode = payload[.whiteBalanceMode]?.string
        let targetIsAsShot = context.usesAsShotWhiteBalanceFromSettings ? target.usesAsShotWhiteBalance : (target.whiteBalanceMode == .camera)
        let cameraMode = selectedMode.map { $0 != "temperature" } ?? targetIsAsShot
        let temperature = payload[.temperature], tint = payload[.tint]
        if temperature != nil && (cameraMode ? temperature != .null : temperature?.number == nil) { throw AdjustmentTransferError.incompatible("select white balance mode with temperature") }
        if let tint, cameraMode ? tint.number != nil && payload.source.recipe == nil : tint == .null { throw AdjustmentTransferError.incompatible("select white balance mode with tint") }
        try requireTargetCalibration(target, context: context)
        let previous = renderWB(target, context: context), desired: ResolvedWB
        if cameraMode {
            let offset: Double
            if let tint { offset = (tint.number ?? 0) * (payload.source.recipe?.strength ?? 1) }
            else if target.masterRecipeID != nil { offset = target.tint * target.recipeScale }
            else if targetIsAsShot { offset = 0 }
            else { offset = previous.tint - (try targetCamera(target, context: context)).tint }
            if temperature == nil && !targetIsAsShot {
                guard Float(previous.temperature) == Float(try targetCamera(target, context: context).temperature) else { throw AdjustmentTransferError.unrepresentable("unselected white balance temperature") }
            }
            if offset == 0 { desired = ResolvedWB(camera: true, temperature: 6500, tint: 0) }
            else {
                let cam = try targetCamera(target, context: context), value = cam.tint + offset
                guard Adjustments.tintRange.contains(value) else { throw AdjustmentTransferError.unrepresentable(Field.tint.rawValue) }
                desired = ResolvedWB(camera: false, temperature: cam.temperature, tint: value)
            }
            if result.masterRecipeID == nil && offset != 0 && selectedMode == nil && !contextChanged { throw AdjustmentTransferError.incompatible("select white balance mode with relative tint") }
            if result.masterRecipeID == nil && offset != 0 && selectedMode != nil && tint == nil { throw AdjustmentTransferError.unrepresentable("unselected white balance tint") }
        } else {
            let fixedT = try temperature?.number ?? (previous.camera ? targetCamera(target, context: context).temperature : previous.temperature)
            let fixedTint = try tint?.number.map { v in try payload.source.recipe.map { (try targetCamera(target, context: context)).tint + v * $0.strength } ?? v }
                ?? (previous.camera ? targetCamera(target, context: context).tint : previous.tint)
            guard Adjustments.tintRange.contains(fixedTint) else { throw AdjustmentTransferError.unrepresentable(Field.tint.rawValue) }
            desired = ResolvedWB(camera: false, temperature: fixedT, tint: fixedTint)
        }
        try applyResolvedWB(desired, to: &result, target: target, context: context)
        if cameraMode && result.masterRecipeID != nil { result.whiteBalanceMode = .camera }
        if !contextChanged {
            if temperature == nil { result.temperature = target.temperature }
            if tint == nil { result.tint = target.tint }
            if selectedMode == nil { result.whiteBalanceMode = target.whiteBalanceMode }
        }
        guard renderWB(result, context: context) == desired else { throw AdjustmentTransferError.unrepresentable("color.white_balance") }
    }

    public static func resolvedWB(_ value: [String: Value], recipe: AdjustmentRecipeContext?,
                                  target: Adjustments, context: AdjustmentTransferContext) throws -> ResolvedWB {
        guard context.isRaw else { return ResolvedWB(camera: true, temperature: 6500, tint: 0) }
        let camera = value["mode"]!.string == "camera", offset = value["tint_mode"]!.string == "camera_offset"
        let tint = value["tint"]!.number! * (offset ? recipe?.strength ?? 1 : 1)
        if camera && tint == 0 { return ResolvedWB(camera: true, temperature: 6500, tint: 0) }
        let calibration = (camera || offset) ? try targetCamera(target, context: context) : nil
        let resolvedTint = offset ? calibration!.tint + tint : tint
        guard resolvedTint.isFinite, Adjustments.tintRange.contains(resolvedTint) else { throw AdjustmentTransferError.unrepresentable(Field.tint.rawValue) }
        return ResolvedWB(camera: false, temperature: camera ? calibration!.temperature : value["temperature"]!.number!, tint: resolvedTint)
    }

    public static func applyResolvedWB(_ desired: ResolvedWB, to settings: inout Adjustments, target: Adjustments? = nil, context: AdjustmentTransferContext) throws {
        if desired.camera {
            if context.usesAsShotWhiteBalanceFromSettings { settings.resetWhiteBalance() }
            else { settings.whiteBalanceMode = .camera; settings.temperature = 6500; settings.tint = 0 }
            return
        }
        settings.whiteBalanceMode = .custom; settings.temperature = desired.temperature
        if settings.masterRecipeID != nil {
            let camTint = (try targetCamera(target ?? settings, context: context)).tint
            let delta = desired.tint - camTint, scale = settings.recipeScale
            guard scale != 0 || delta == 0 else { throw AdjustmentTransferError.unrepresentable("color.white_balance") }
            let raw = scale == 0 ? 0 : delta / scale
            settings.tint = raw
            if raw.isFinite {
                if !Adjustments.tintRange.contains(raw) {
                    var clamped = settings
                    clamped.tint = min(Adjustments.tintRange.upperBound, max(Adjustments.tintRange.lowerBound, raw))
                    if renderWB(clamped, context: context) == desired { settings = clamped }
                } else if scale != 0, renderWB(settings, context: context) != desired {
                    let rawFloat = (Double(Float(desired.tint)) - camTint) / scale
                    if rawFloat.isFinite {
                        var fallback = settings
                        fallback.tint = min(Adjustments.tintRange.upperBound, max(Adjustments.tintRange.lowerBound, rawFloat))
                        if renderWB(fallback, context: context) == desired { settings = fallback }
                    }
                }
            }
        } else { settings.tint = desired.tint }
        guard renderWB(settings, context: context) == desired else { throw AdjustmentTransferError.unrepresentable("color.white_balance") }
    }

    private static func applyLogicalWB(_ value: [String: Value], to settings: inout Adjustments, context: AdjustmentTransferContext) {
        if context.usesAsShotWhiteBalanceFromSettings {
            if value["mode"]!.string == "temperature" { settings.whiteBalanceMode = .custom; settings.temperature = value["temperature"]!.number! }
            else { settings.resetWhiteBalance() }
            settings.tint = value["tint"]!.number!
        } else {
            settings.whiteBalanceMode = value["mode"]!.string == "temperature" ? .custom : .camera
            settings.temperature = value["temperature"]!.number ?? 6500; settings.tint = value["tint"]!.number!
        }
    }
}
