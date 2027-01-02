import Foundation

public struct AdjustmentRecipeContext: Codable, Equatable {
    public let id: String; public let strength: Double; public let settingsVersion: Int; public let recipeOverlay: MasterRecipeOverlay?
    public var stacksBase: Bool { settingsVersion >= 6 && recipeOverlay?.id == id }
    public var refinementScale: Double { settingsVersion >= 4 ? strength : 1 }
    public var v5RefinementScale: Double { settingsVersion >= 5 ? strength : 1 }
    enum CodingKeys: String, CodingKey { case id, strength; case settingsVersion = "settings_version", recipeOverlay = "recipe_overlay" }
    public init(id: String, strength: Double, settingsVersion: Int, recipeOverlay: MasterRecipeOverlay? = nil) {
        self.id = id; self.strength = strength; self.settingsVersion = settingsVersion; self.recipeOverlay = recipeOverlay
    }
    public init(from decoder: Decoder) throws {
        try TransferCodingKey.rejectUnknown(decoder, allowed: ["id", "strength", "settings_version", "recipe_overlay"])
        let v = try decoder.container(keyedBy: CodingKeys.self)
        id = try v.decode(String.self, forKey: .id); strength = try v.decode(Double.self, forKey: .strength)
        settingsVersion = try v.decode(Int.self, forKey: .settingsVersion)
        recipeOverlay = try v.decodeIfPresent(MasterRecipeOverlay.self, forKey: .recipeOverlay)
    }
}

public struct AdjustmentTransferSource: Codable, Equatable {
    public let identifier: String; public let isRaw: Bool; public let processingVersion: Int; public let recipe: AdjustmentRecipeContext?; public let hdrProcessingVersion: Int?
    public var isHDR: Bool { hdrProcessingVersion != nil }
    enum CodingKeys: String, CodingKey { case identifier, recipe; case isRaw = "is_raw", processingVersion = "processing_version", hdrProcessingVersion = "hdr_processing_version" }
    public init(identifier: String, isRaw: Bool, processingVersion: Int, recipe: AdjustmentRecipeContext?, hdrProcessingVersion: Int? = nil) {
        self.identifier = identifier; self.isRaw = isRaw; self.processingVersion = processingVersion; self.recipe = recipe; self.hdrProcessingVersion = hdrProcessingVersion
    }
    public init(from decoder: Decoder) throws {
        try TransferCodingKey.rejectUnknown(decoder, allowed: ["identifier", "is_raw", "processing_version", "recipe", "hdr_processing_version"])
        let v = try decoder.container(keyedBy: CodingKeys.self)
        identifier = try v.decode(String.self, forKey: .identifier); isRaw = try v.decode(Bool.self, forKey: .isRaw)
        processingVersion = try v.decode(Int.self, forKey: .processingVersion); recipe = try v.decodeIfPresent(AdjustmentRecipeContext.self, forKey: .recipe)
        hdrProcessingVersion = v.contains(.hdrProcessingVersion) ? try v.decode(Int.self, forKey: .hdrProcessingVersion) : nil
    }

    /// 离开应用写进导出文件时，只保留照片文件名，去掉本机目录、用户名和盘符。
    public static func exportFileName(for identifier: String) -> String {
        var trimmed = identifier[...]
        while let last = trimmed.last, last == "/" || last == "\\" {
            trimmed = trimmed.dropLast()
        }
        if let sep = trimmed.lastIndex(where: { $0 == "/" || $0 == "\\" }) {
            trimmed = trimmed[trimmed.index(after: sep)...]
        }
        if trimmed.count >= 2 {
            let first = trimmed[trimmed.startIndex]
            let second = trimmed[trimmed.index(after: trimmed.startIndex)]
            if first.isASCII && first.isLetter && second == ":" {
                trimmed = trimmed.dropFirst(2)
            }
        }
        let name = String(trimmed)
        return (name.isEmpty || name == "." || name == "..") ? "photo" : name
    }

    public var sanitizedForExport: AdjustmentTransferSource {
        AdjustmentTransferSource(
            identifier: Self.exportFileName(for: identifier),
            isRaw: isRaw,
            processingVersion: processingVersion,
            recipe: recipe,
            hdrProcessingVersion: hdrProcessingVersion
        )
    }
}

public struct AdjustmentTransferPayload: Codable, Equatable {
    public let payloadVersion: Int; public let scopeVersion: Int; public let source: AdjustmentTransferSource; public let values: [String: AdjustmentTransferValue]
    public let localMasks: LocalMaskStackSettings?; public let spotHeal: SpotHealSettings?; public let captureSharpening: CaptureSharpeningSettings?
    public var fields: Set<AdjustmentTransferField> { Set(values.keys.compactMap(AdjustmentTransferField.init(rawValue:))) }
    public subscript(_ field: AdjustmentTransferField) -> AdjustmentTransferValue? { values[field.rawValue] }
    enum CodingKeys: String, CodingKey {
        case payloadVersion = "payload_version", scopeVersion = "scope_version", source, values
        case localMasks = "local_masks", spotHeal = "spot_heal", captureSharpening = "capture_sharpening"
    }

    public init(source: AdjustmentTransferSource, values: [String: AdjustmentTransferValue],
                localMasks: LocalMaskStackSettings? = nil, spotHeal: SpotHealSettings? = nil,
                captureSharpening: CaptureSharpeningSettings? = nil) throws {
        payloadVersion = source.isHDR ? 2 : 1; scopeVersion = payloadVersion; self.source = source; self.values = values
        self.localMasks = localMasks; self.spotHeal = spotHeal; self.captureSharpening = captureSharpening; try validate()
    }
    public init(from decoder: Decoder) throws {
        try TransferCodingKey.rejectUnknown(decoder, allowed: ["payload_version", "scope_version", "source", "values", "local_masks", "spot_heal", "capture_sharpening"])
        let c = try decoder.container(keyedBy: CodingKeys.self)
        payloadVersion = try c.decode(Int.self, forKey: .payloadVersion); scopeVersion = try c.decode(Int.self, forKey: .scopeVersion)
        source = try c.decode(AdjustmentTransferSource.self, forKey: .source); values = try c.decode([String: AdjustmentTransferValue].self, forKey: .values)
        localMasks = try c.decodeIfPresent(LocalMaskStackSettings.self, forKey: .localMasks)
        spotHeal = try c.decodeIfPresent(SpotHealSettings.self, forKey: .spotHeal)
        captureSharpening = c.contains(.captureSharpening)
            ? try c.decode(TransferCaptureSharpeningWire.self, forKey: .captureSharpening).settings
            : nil
        try validate()
    }

    public func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(payloadVersion, forKey: .payloadVersion)
        try c.encode(scopeVersion, forKey: .scopeVersion)
        try c.encode(source, forKey: .source)
        try c.encode(values, forKey: .values)
        try c.encodeIfPresent(localMasks, forKey: .localMasks)
        try c.encodeIfPresent(spotHeal, forKey: .spotHeal)
        try c.encodeIfPresent(captureSharpening.map(TransferCaptureSharpeningWire.init), forKey: .captureSharpening)
    }

    private struct CoreValidationEnvelope: Encodable {
        let payloadVersion: Int
        let scopeVersion: Int
        let source: AdjustmentTransferSource
        let values: [String: AdjustmentTransferValue]
        var localMasks: LocalMaskStackSettings?
        enum CodingKeys: String, CodingKey {
            case payloadVersion = "payload_version", scopeVersion = "scope_version", source, values
            case localMasks = "local_masks"
        }
    }

    public func validate() throws {
        guard (payloadVersion == 1 && scopeVersion == 1 && !source.isHDR) ||
            (payloadVersion == 2 && scopeVersion == 2 && source.isHDR) else { throw AdjustmentTransferError.unsupportedVersion }
        if source.isHDR {
            guard localMasks == nil, spotHeal == nil, captureSharpening == nil else {
                throw AdjustmentTransferError.invalidPayload("hdr context")
            }
            guard let version = source.hdrProcessingVersion, (1...10).contains(version) else {
                throw AdjustmentTransferError.unsupportedVersion
            }
            let supported = AdjustmentTransferField.hdrSupported(version: version).union([.hdrCameraDevelopment])
            guard !source.isRaw, source.recipe == nil, fields.isSubset(of: supported) else {
                throw AdjustmentTransferError.invalidPayload("hdr context")
            }
        } else if fields.contains(where: \.isHDROnly) {
            throw AdjustmentTransferError.invalidPayload("hdr context")
        }
        guard !values.isEmpty || localMasks != nil || spotHeal != nil || captureSharpening != nil else { throw AdjustmentTransferError.emptyScope }
        if let localMasks {
            guard localMasks.isValid else { throw AdjustmentTransferError.invalidPayload("local_masks") }
        }
        if let spotHeal {
            guard spotHeal.isValid else { throw AdjustmentTransferError.invalidPayload("spot_heal") }
        }
        if let captureSharpening {
            guard source.isRaw, ProcessingIdentity.supportsRawFrontEndV4(source.processingVersion), captureSharpening.isValid else {
                throw AdjustmentTransferError.invalidPayload("capture_sharpening")
            }
        }
        guard !source.identifier.isEmpty, ProcessingIdentity.isSupportedVersion(source.processingVersion) else {
            throw AdjustmentTransferError.invalidPayload("source")
        }
        if let recipe = source.recipe {
            guard !recipe.id.isEmpty, recipe.strength.isFinite, (0...2).contains(recipe.strength),
                  [2, 3, 4, 5, 6].contains(recipe.settingsVersion) else { throw AdjustmentTransferError.invalidPayload("recipe") }
            if recipe.settingsVersion >= 6 {
                guard let ov = recipe.recipeOverlay, ov.isValid, ov.id == recipe.id else {
                    throw AdjustmentTransferError.invalidPayload("recipe.recipe_overlay")
                }
            } else if recipe.recipeOverlay != nil {
                throw AdjustmentTransferError.invalidPayload("recipe.recipe_overlay")
            }
            if let strength = self[.strength]?.number, strength != recipe.strength {
                throw AdjustmentTransferError.invalidPayload("recipe.strength")
            }
        }
        for (id, value) in values {
            guard let field = AdjustmentTransferField(rawValue: id), Self.valid(value, for: field) else {
                throw AdjustmentTransferError.invalidPayload(id)
            }
        }
        if let look = self[.look]?.object, look["kind"]?.string == "recipe" {
            guard look["id"]?.string == source.recipe?.id else { throw AdjustmentTransferError.invalidPayload("recipe.look") }
        }
        try validateWhiteBalance()
        try validateToneCurveFields()
        if !source.isRaw {
            guard self[.exposureMode] == nil || self[.exposureMode] == .string("sensor"),
                  self[.rawDenoise] == nil || self[.rawDenoise] == .number(0),
                  source.isHDR || self[.postRGBDenoise] == nil || self[.postRGBDenoise] == .number(0) else {
                throw AdjustmentTransferError.invalidPayload("raster request")
            }
        }
        if let backend = RawLabCoreBackends.transfer, !values.isEmpty {
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.sortedKeys]
            let jsonData: Data
            if localMasks == nil && spotHeal == nil && captureSharpening == nil {
                jsonData = try encoder.encode(self)
            } else {
                jsonData = try encoder.encode(CoreValidationEnvelope(
                    payloadVersion: payloadVersion, scopeVersion: scopeVersion, source: source, values: values
                ))
            }
            try Self.validateInCore(jsonData, backend: backend)
        }
    }

    private static func validateInCore(_ json: Data, backend: CoreTransferBackend) throws {
        do {
            _ = try backend.validatePayloadJSON(String(decoding: json, as: UTF8.self))
        } catch let error as CoreBackendError {
            switch error.reason {
            case "unsupported_version": throw AdjustmentTransferError.unsupportedVersion
            case "empty_scope": throw AdjustmentTransferError.emptyScope
            case "incompatible": throw AdjustmentTransferError.incompatible(error.message)
            default: throw AdjustmentTransferError.invalidPayload(error.message)
            }
        }
    }

    private func validateWhiteBalance() throws {
        let mode = self[.whiteBalanceMode]?.string
        let legacyRecipe = source.recipe.map { !$0.stacksBase } ?? false
        if let mode, source.isRaw ? (mode == "none" || mode == "relative") : (mode != "none" && mode != "relative") {
            throw AdjustmentTransferError.invalidPayload("white_balance.mode")
        }
        if !source.isRaw {
            if mode == "relative" {
                if self[.temperature] == .null || self[.tint] == .null {
                    throw AdjustmentTransferError.invalidPayload("white_balance values conflict with mode")
                }
            } else if self[.temperature]?.number != nil || !legacyRecipe && self[.tint]?.number != nil {
                throw AdjustmentTransferError.invalidPayload("raster.white_balance")
            }
        }
        if legacyRecipe && self[.tint] == .null {
            throw AdjustmentTransferError.invalidPayload("recipe.white_balance.tint")
        }
        if mode == "camera" && (self[.temperature]?.number != nil || !legacyRecipe && self[.tint]?.number != nil)
            || mode == "temperature" && (self[.temperature] == .null || self[.tint] == .null) {
            throw AdjustmentTransferError.invalidPayload("white_balance values conflict with mode")
        }
    }

    private func validateToneCurveFields() throws {
        let curveVal = self[.curve]
        let paramVal = self[.curveParametric]
        if source.isHDR {
            if let curveObj = curveVal?.object,
               curveObj["algorithm"] != nil || curveObj["refine_saturation"] != nil {
                throw AdjustmentTransferError.invalidPayload("light.curve")
            }
            if let paramObj = paramVal?.object, paramObj["algorithm"] != nil {
                throw AdjustmentTransferError.invalidPayload("light.curve.parametric")
            }
        }
        if let curveVal, let paramVal, curveVal.transferCurveAlgorithm != paramVal.transferCurveAlgorithm {
            throw AdjustmentTransferError.invalidPayload("light.curve.algorithm")
        }
        let effectiveAlgo: ToneCurveAlgorithm =
            (curveVal?.transferCurveAlgorithm == .huePreserving || paramVal?.transferCurveAlgorithm == .huePreserving)
            ? .huePreserving : .perChannel
        if effectiveAlgo == .huePreserving {
            if self[.curveApplyToLuminosity]?.boolean == true {
                throw AdjustmentTransferError.invalidPayload("light.curve.apply_to_luminosity")
            }
            if let sCurve = self[.sCurve]?.number, sCurve != 0 {
                throw AdjustmentTransferError.invalidPayload("light.s_curve")
            }
        }
    }

    private static func valid(_ value: AdjustmentTransferValue, for field: AdjustmentTransferField) -> Bool {
        let proto = field.spec.protocolSpec
        if value == .null { return proto.nullable }
        if field == .curve { return value.curve != nil }
        if field == .curveParametric { return value.parametricCurve != nil }
        if field.gradingZone != nil || field == .gradingGlobal { return value.gradingWheel != nil }
        switch field {
        case .hdrLook: return value.hdrLookSettings != nil
        case .hdrCameraDevelopment: return value.hdrCameraDevelopment != nil
        case .pointColor: return value.pointColorSettings != nil
        case .selectiveColor: return value.selectiveColorSettings != nil
        case .bwMixer: return value.bwMixerWeights != nil
        case .opticalDiffusion: return value.opticalDiffusionSettings != nil
        case .filmEmulsion: return value.filmEmulsionSettings != nil
        case .look:
            guard let object = value.object, Set(object.keys) == Set(proto.objectKeys),
                  let kind = object["kind"]?.string, AdjustmentFieldSpec.SubFields.LookReference.allowedKinds.contains(kind) else { return false }
            if kind == AdjustmentFieldSpec.SubFields.LookReference.idNullableWhenKind { return object["id"] == .null }
            guard let id = object["id"]?.string, !id.isEmpty, !id.contains("/"), !id.contains("\\"), id != ".", id != ".." else { return false }
            return true
        case .waveletDenoise: return validWavelet(value)
        default: break
        }
        switch proto.valueType {
        case .boolean: return value.boolean != nil
        case .string:
            guard let text = value.string, !proto.nonEmpty || !text.isEmpty else { return false }
            return proto.allowedStringValues.isEmpty || proto.allowedStringValues.contains(text)
        case .integer:
            guard let number = value.number, number.isFinite, number.rounded() == number else { return false }
            return (proto.closedRange?.contains(number) ?? true) && (proto.allowedIntValues.isEmpty || proto.allowedIntValues.contains(Int(number)))
        case .number:
            guard let number = value.number, number.isFinite else { return false }
            return (proto.min.map { proto.exclusiveMin ? number > $0 : number >= $0 } ?? true) && (proto.max.map { number <= $0 } ?? true)
        case .object: return false
        }
    }

    private static func validWavelet(_ value: AdjustmentTransferValue) -> Bool {
        let proto = AdjustmentFieldSpec.Fields.detailDenoiseWavelet.protocolSpec
        if value == .null { return proto.nullable }
        guard let wavelet = value.object, Set(wavelet.keys) == Set(proto.objectKeys), wavelet["enabled"]?.boolean != nil,
              AdjustmentFieldSpec.SubFields.WaveletDenoise.allowedPresets.contains(wavelet["preset"]?.string ?? "") else { return false }
        let sub = AdjustmentFieldSpec.SubFields.WaveletDenoise.self
        return [("luma", sub.lumaRange), ("chroma", sub.chromaRange), ("coarse", sub.coarseRange)].allSatisfy { k, r in
            wavelet[k]?.number.map { $0.isFinite && r.contains($0) } == true
        }
    }

    private init(copying payload: AdjustmentTransferPayload, source: AdjustmentTransferSource) {
        self.payloadVersion = payload.payloadVersion
        self.scopeVersion = payload.scopeVersion
        self.source = source
        self.values = payload.values
        self.localMasks = payload.localMasks
        self.spotHeal = payload.spotHeal
        self.captureSharpening = payload.captureSharpening
    }

    public var sanitizedForExport: AdjustmentTransferPayload {
        AdjustmentTransferPayload(copying: self, source: source.sanitizedForExport)
    }

    public func encodeTransferJSONData(prettyPrinted: Bool = true) throws -> Data {
        try validate()
        let encoder = JSONEncoder(); encoder.outputFormatting = prettyPrinted ? [.prettyPrinted, .sortedKeys] : [.sortedKeys]
        return try encoder.encode(sanitizedForExport)
    }
    public static func decodeTransferJSON(_ data: Data) throws -> AdjustmentTransferPayload {
        let payload = try JSONDecoder().decode(AdjustmentTransferPayload.self, from: data)
        if let masks = payload.localMasks { try validateRasterData(in: masks) }
        return payload
    }

    /// 栅格数据只有 lutools 能解码。外部来的蒙版（文件、代理）先查一次，否则坏数据会存进编辑，照片随后无法渲染。
    public static func validateRasterData(in masks: LocalMaskStackSettings) throws {
        guard let backend = RawLabCoreBackends.transfer,
              masks.layers.contains(where: { $0.components.contains { $0.kind == .raster } }) else { return }
        let source = AdjustmentTransferSource(identifier: "masks", isRaw: false, processingVersion: 1, recipe: nil)
        try validateInCore(JSONEncoder().encode(CoreValidationEnvelope(
            payloadVersion: 1, scopeVersion: 1, source: source, values: [:], localMasks: masks
        )), backend: backend)
    }
}

private struct TransferCodingKey: CodingKey {
    let stringValue: String; var intValue: Int? { nil }
    init?(stringValue: String) { self.stringValue = stringValue }; init?(intValue: Int) { nil }
    static func rejectUnknown(_ decoder: Decoder, allowed: Set<String>) throws {
        guard try decoder.container(keyedBy: Self.self).allKeys.allSatisfy({ allowed.contains($0.stringValue) }) else {
            throw AdjustmentTransferError.invalidPayload("unknown field")
        }
    }
}

private struct TransferCaptureSharpeningWire: Codable {
    let settings: CaptureSharpeningSettings
    private static let allowedKeys: Set<String> = [
        "enabled", "radius_mode", "radius", "threshold_mode",
        "threshold", "iterations", "anti_ringing", "corner_boost"
    ]
    private enum CodingKeys: String, CodingKey {
        case enabled
        case radiusMode = "radius_mode"
        case radius
        case thresholdMode = "threshold_mode"
        case threshold
        case iterations
        case antiRinging = "anti_ringing"
        case cornerBoost = "corner_boost"
    }

    init(_ settings: CaptureSharpeningSettings) {
        self.settings = settings
    }

    init(from decoder: Decoder) throws {
        try TransferCodingKey.rejectUnknown(decoder, allowed: Self.allowedKeys)
        let c = try decoder.container(keyedBy: CodingKeys.self)
        let enabled = c.contains(.enabled) ? try c.decode(Bool.self, forKey: .enabled) : true
        let radiusMode = c.contains(.radiusMode) ? try c.decode(CaptureSharpeningRadiusMode.self, forKey: .radiusMode) : .v4Legacy
        let radius = c.contains(.radius) ? try c.decode(Double.self, forKey: .radius) : CaptureSharpeningSettings.defaultRadius
        let thresholdMode = c.contains(.thresholdMode) ? try c.decode(CaptureSharpeningThresholdMode.self, forKey: .thresholdMode) : .auto
        let threshold = c.contains(.threshold) ? try c.decode(Double.self, forKey: .threshold) : CaptureSharpeningSettings.defaultThreshold
        let iterations = c.contains(.iterations) ? try c.decode(Int.self, forKey: .iterations) : CaptureSharpeningSettings.defaultIterations
        let antiRinging = c.contains(.antiRinging) ? try c.decode(Bool.self, forKey: .antiRinging) : true
        let cornerBoost = c.contains(.cornerBoost) ? try c.decode(Double.self, forKey: .cornerBoost) : CaptureSharpeningSettings.defaultCornerBoost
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
        guard parsed.isValid else { throw AdjustmentTransferError.invalidPayload("capture_sharpening") }
        self.settings = parsed
    }

    func encode(to encoder: Encoder) throws {
        var c = encoder.container(keyedBy: CodingKeys.self)
        try c.encode(settings.enabled, forKey: .enabled)
        try c.encode(settings.radiusMode, forKey: .radiusMode)
        try c.encode(settings.radius == 0 ? 0 : settings.radius, forKey: .radius)
        try c.encode(settings.thresholdMode, forKey: .thresholdMode)
        try c.encode(settings.threshold == 0 ? 0 : settings.threshold, forKey: .threshold)
        try c.encode(settings.iterations, forKey: .iterations)
        try c.encode(settings.antiRinging, forKey: .antiRinging)
        try c.encode(settings.cornerBoost == 0 ? 0 : settings.cornerBoost, forKey: .cornerBoost)
    }
}

public struct AdjustmentTransferContext {
    public var identifier: String, isRaw: Bool
    public var sourceIsHDR = false, sourceSupportsCameraHDR = false, sourceIsBayerHDR = false, sourceIsX3f = false
    public var availableLookIDs: Set<String> = [], builtinLookIDs: [String: String] = [:]
    public var cameraTemperature: Double? = nil, cameraTint: Double? = nil, defaultExposureMode = ExposureMode.previewDisplay, hasUncommittedDraft = false
    public var validateLensRequest: ((LensCorrectionSettings) throws -> Void)? = nil, validateHDRCameraRequest: ((Adjustments) throws -> Void)? = nil
    public var transferNotices: ((AdjustmentTransferNotice) -> Void)? = nil
    public var storesLookOnSettings: Bool, supportsAIDenoise: Bool, supportsRawDenoise: Bool, rejectsNonNeutralLensOnRaster: Bool, usesAsShotWhiteBalanceFromSettings: Bool
    public var neutralFilmID: String?
    /// 是否注册了 Analog 引擎。为 false 时复制/套用都不包含物理柔光镜与胶片显影，目标上已有的值保持不动。
    public var analogAvailable = true
    public var defaultCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault

    public init(identifier: String, isRaw: Bool, sourceIsHDR: Bool = false, sourceSupportsCameraHDR: Bool = false, sourceIsBayerHDR: Bool = false,
                sourceIsX3f: Bool = false,
                availableLookIDs: Set<String> = [], builtinLookIDs: [String: String] = [:], cameraTemperature: Double? = nil, cameraTint: Double? = nil,
                defaultExposureMode: ExposureMode = .previewDisplay, hasUncommittedDraft: Bool = false, validateLensRequest: ((LensCorrectionSettings) throws -> Void)? = nil,
                validateHDRCameraRequest: ((Adjustments) throws -> Void)? = nil, transferNotices: ((AdjustmentTransferNotice) -> Void)? = nil,
                storesLookOnSettings: Bool = false, supportsAIDenoise: Bool = true, supportsRawDenoise: Bool = true, rejectsNonNeutralLensOnRaster: Bool = true,
                usesAsShotWhiteBalanceFromSettings: Bool = true, neutralFilmID: String? = "", analogAvailable: Bool = true,
                defaultCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault) {
        self.analogAvailable = analogAvailable
        self.defaultCaptureSharpening = defaultCaptureSharpening
        self.identifier = identifier; self.isRaw = isRaw; self.sourceIsHDR = sourceIsHDR; self.sourceSupportsCameraHDR = sourceSupportsCameraHDR
        self.sourceIsBayerHDR = sourceIsBayerHDR; self.sourceIsX3f = sourceIsX3f; self.availableLookIDs = availableLookIDs; self.builtinLookIDs = builtinLookIDs
        self.cameraTemperature = cameraTemperature; self.cameraTint = cameraTint; self.defaultExposureMode = defaultExposureMode
        self.hasUncommittedDraft = hasUncommittedDraft; self.validateLensRequest = validateLensRequest; self.validateHDRCameraRequest = validateHDRCameraRequest
        self.transferNotices = transferNotices; self.storesLookOnSettings = storesLookOnSettings; self.supportsAIDenoise = supportsAIDenoise
        self.supportsRawDenoise = supportsRawDenoise; self.rejectsNonNeutralLensOnRaster = rejectsNonNeutralLensOnRaster
        self.usesAsShotWhiteBalanceFromSettings = usesAsShotWhiteBalanceFromSettings; self.neutralFilmID = neutralFilmID
    }
    public func withIOSCapabilities() -> Self {
        var c = self; c.storesLookOnSettings = true; c.supportsAIDenoise = false; c.supportsRawDenoise = false
        c.rejectsNonNeutralLensOnRaster = false; c.usesAsShotWhiteBalanceFromSettings = false; c.neutralFilmID = nil; return c
    }
    public func withMacCapabilities() -> Self {
        var c = self; c.storesLookOnSettings = false; c.supportsAIDenoise = true; c.supportsRawDenoise = true
        c.rejectsNonNeutralLensOnRaster = true; c.usesAsShotWhiteBalanceFromSettings = true; c.neutralFilmID = c.neutralFilmID ?? ""; return c
    }
}

public typealias IOSAdjustmentTransferContext = AdjustmentTransferContext
public typealias MacAdjustmentTransferContext = AdjustmentTransferContext
