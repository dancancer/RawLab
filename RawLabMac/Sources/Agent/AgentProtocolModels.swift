import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes


public enum JSONValue: Equatable, Hashable, Sendable, Codable {
    case null
    case bool(Bool)
    case number(Double)
    case string(String)
    case array([JSONValue])
    case object([String: JSONValue])

    public init(from decoder: Decoder) throws {
        let container = try decoder.singleValueContainer()
        if container.decodeNil() {
            self = .null
        } else if let boolVal = try? container.decode(Bool.self) {
            self = .bool(boolVal)
        } else if let intVal = try? container.decode(Int.self) {
            self = .number(Double(intVal))
        } else if let doubleVal = try? container.decode(Double.self) {
            self = .number(doubleVal)
        } else if let strVal = try? container.decode(String.self) {
            self = .string(strVal)
        } else if let arrVal = try? container.decode([JSONValue].self) {
            self = .array(arrVal)
        } else if let objVal = try? container.decode([String: JSONValue].self) {
            self = .object(objVal)
        } else {
            throw DecodingError.dataCorruptedError(in: container, debugDescription: "Unsupported JSON value")
        }
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.singleValueContainer()
        switch self {
        case .null:
            try container.encodeNil()
        case .bool(let value):
            try container.encode(value)
        case .number(let value):
            try container.encode(value.isFinite ? value : 0.0)
        case .string(let value):
            try container.encode(value)
        case .array(let value):
            try container.encode(value)
        case .object(let value):
            try container.encode(value)
        }
    }

    public static func from(foundation value: Any?) -> JSONValue? {
        guard let value, !(value is NSNull) else { return .null }
        if let number = value as? NSNumber {
            if CFGetTypeID(number) == CFBooleanGetTypeID() {
                return .bool(number.boolValue)
            }
            let d = number.doubleValue
            return .number(d.isFinite ? d : 0)
        }
        if let boolVal = value as? Bool { return .bool(boolVal) }
        if let intVal = value as? Int { return .number(Double(intVal)) }
        if let doubleVal = value as? Double { return .number(doubleVal) }
        if let strVal = value as? String { return .string(strVal) }
        if let arrVal = value as? [Any] {
            var out: [JSONValue] = []
            out.reserveCapacity(arrVal.count)
            for item in arrVal {
                guard let parsed = from(foundation: item) else { return nil }
                out.append(parsed)
            }
            return .array(out)
        }
        if let dictVal = value as? [String: Any] {
            var out: [String: JSONValue] = [:]
            out.reserveCapacity(dictVal.count)
            for (k, v) in dictVal {
                guard let parsed = from(foundation: v) else { return nil }
                out[k] = parsed
            }
            return .object(out)
        }
        return nil
    }

    public var foundationObject: Any {
        switch self {
        case .null: return NSNull()
        case .bool(let v): return v
        case .number(let v): return v
        case .string(let v): return v
        case .array(let arr): return arr.map(\.foundationObject)
        case .object(let obj): return obj.mapValues(\.foundationObject)
        }
    }

    public var boolValue: Bool? { if case .bool(let v) = self { return v }; return nil }
    public var numberValue: Double? { if case .number(let v) = self { return v }; return nil }
    public var intValue: Int? {
        guard case .number(let v) = self, v.isFinite else { return nil }
        let r = v.rounded(); return (r >= Double(Int.min) && r < Double(Int.max)) ? Int(r) : nil
    }
    public var stringValue: String? { if case .string(let v) = self { return v }; return nil }
    public var arrayValue: [JSONValue]? { if case .array(let v) = self { return v }; return nil }
    public var objectValue: [String: JSONValue]? { if case .object(let v) = self { return v }; return nil }
}

public enum AgentIpcErrorCode: Int, Sendable, Equatable {
    case invalidRequest = -32600
    case methodNotFound = -32601
    case invalidParams = -32602
    case internalError = -32603
    case windowNotFound = -32004
    case userRevoked = -32010
    case permissionDenied = -32011
    case unsupported = -32012
    case jumpConfirmationRequired = -32013
    case userDeclinedJump = -32014
    case busy = -32015

    public var reason: String {
        switch self {
        case .invalidRequest: return "invalid_request"
        case .methodNotFound: return "method_not_found"
        case .invalidParams: return "invalid_params"
        case .internalError: return "internal_error"
        case .windowNotFound: return "window_not_found"
        case .userRevoked: return "user_revoked"
        case .permissionDenied: return "permission_denied"
        case .unsupported: return "unsupported"
        case .jumpConfirmationRequired: return "jump_confirmation_required"
        case .userDeclinedJump: return "user_declined_jump"
        case .busy: return "busy"
        }
    }
}

public struct AgentRpcError: LocalizedError, Sendable, Equatable {
    public let code: AgentIpcErrorCode
    public let message: String
    public let data: [String: JSONValue]
    public let uiMessage: String?
    public var errorDescription: String? { message }
    /// 应用内界面显示用的本地化说明；对外 JSON-RPC 协议仍保持英文 `message`。
    public var userFacingMessage: String { uiMessage ?? message }

    public init(code: AgentIpcErrorCode, message: String, data: [String: JSONValue] = [:], uiMessage: String? = nil) {
        self.code = code
        self.message = message
        self.uiMessage = uiMessage
        var merged = data
        if merged["reason"] == nil {
            merged["reason"] = .string(code.reason)
        }
        self.data = merged
    }

    public func toJSONObject() -> [String: Any] {
        [
            "code": code.rawValue,
            "message": message,
            "data": data.mapValues(\.foundationObject),
        ]
    }
}

public struct AgentDiscoveryRecord: Codable, Equatable, Sendable {
    public var version: Int
    public var pid: Int32
    public var endpoint: String
    public var token: String
    public var windowID: String
    public var activePhotoPath: String?
    public var startedAtMs: Int64

    enum CodingKeys: String, CodingKey {
        case version
        case pid
        case endpoint
        case token
        case windowID = "window_id"
        case activePhotoPath = "active_photo_path"
        case startedAtMs = "started_at_ms"
    }

    public init(
        version: Int = 1,
        pid: Int32,
        endpoint: String,
        token: String,
        windowID: String,
        activePhotoPath: String?,
        startedAtMs: Int64
    ) {
        self.version = version
        self.pid = pid
        self.endpoint = endpoint
        self.token = token
        self.windowID = windowID
        self.activePhotoPath = activePhotoPath
        self.startedAtMs = startedAtMs
    }
}

public enum AgentSessionSourceKind: String, Codable, Sendable, Equatable {
    case agentMCP = "agent_mcp"
    case agentCLI = "agent_cli"
    case agentAssistant = "agent_assistant"

    public var editSourceKind: EditSourceKind {
        switch self {
        case .agentMCP: return .agentMCP
        case .agentCLI: return .agentCLI
        case .agentAssistant: return .agentAssistant
        }
    }
}

public struct AgentStepRecord: Identifiable, Equatable, Codable, Sendable {
    public enum Status: String, Codable, Sendable {
        case running
        case completed
        case failed
        case cancelled
    }

    public let id: UUID
    public let stepIndex: Int
    public var title: String
    public var detail: String
    public var status: Status
    public var timestampMs: Int64
    /// 有东西没应用时的原因；接管条用它代替标题。
    public var notice: String?

    public init(
        id: UUID = UUID(),
        stepIndex: Int,
        title: String,
        detail: String = "",
        status: Status = .running,
        timestampMs: Int64 = Int64(Date().timeIntervalSince1970 * 1000),
        notice: String? = nil
    ) {
        self.id = id
        self.stepIndex = stepIndex
        self.title = title
        self.detail = detail
        self.status = status
        self.timestampMs = timestampMs
        self.notice = notice
    }
}

public struct AgentJumpCheckResult: Equatable, Sendable {
    public let requiresConfirmation: Bool
    public let reasons: [String]
    public let exposureDeltaEV: Double
    public let shadowsDeltaUI: Double

    public static let none = AgentJumpCheckResult(
        requiresConfirmation: false,
        reasons: [],
        exposureDeltaEV: 0,
        shadowsDeltaUI: 0
    )
}


public enum AgentV25ParameterMapper {
    public static let maxLargeJumpExposureEV = 2.0
    public static let maxLargeJumpShadowsUI = 55.0

    /// Validates, drops readonly/unknown keys, and clamps numeric values against `AdjustmentFieldSpec.v25ParametersById` (`macosUI` bounds).
    public static func sanitizeAndClampChanges(
        _ rawChanges: [String: Any],
        isHDREditing: Bool
    ) -> [String: JSONValue] {
        sanitizeAndClampChangesWithReport(
            rawChanges,
            mode: "absolute",
            currentUIState: [:],
            isHDREditing: isHDREditing
        ).sanitizedChanges
    }

    public struct ClampReport: Equatable, Sendable {
        public let sanitizedChanges: [String: JSONValue]
        public let nextUIState: [String: JSONValue]
        public let clampedOrScrubbedFields: [String]
    }

    public static func resolveDiffNumericTarget(fieldID: String, current: Double, input: Double) -> Double {
        if fieldID == "color.white_balance.temperature_kelvin" {
            if current >= 2000.0 && input >= 2000.0 && input <= 50000.0 {
                return input
            }
        } else if fieldID == "effects.halation.threshold"
            || fieldID == "effects.bloom.threshold"
            || fieldID == "detail.sharpening.masking" {
            if current >= 50.0 && input >= 40.0 && input <= 98.0 && (current + input) > 99.0 {
                return input
            }
        } else if fieldID == "geometry.crop.width" || fieldID == "geometry.crop.height" {
            if current >= 50.0 && input >= 10.0 && input <= 99.5 && (current + input) > 100.5 {
                return input
            }
        }
        return current + input
    }

    /// 只处理蒙版以外的字段；蒙版由 `resolveMaskEdit` 合并。
    public static func sanitizeAndClampChangesWithReport(
        _ rawChanges: [String: Any],
        mode: String = "diff",
        currentUIState: [String: JSONValue],
        isHDREditing: Bool,
        disambiguateDiffTargets: Bool = true
    ) -> ClampReport {
        var sanitized: [String: JSONValue] = [:]
        var nextState = currentUIState
        var clampedFields: [String] = []
        let activeMode = isHDREditing ? "hdr" : "sdr"

        for (rawFieldID, rawVal) in rawChanges {
            let fieldID = AgentV25AdvancedMapper.resolveCanonicalFieldID(rawFieldID)
            guard fieldID != "local.masks", let desc = AdjustmentFieldSpec.v25ParametersById[fieldID] else {
                continue
            }
            guard !desc.readonly else {
                continue
            }
            if !desc.macosUI.modes.isEmpty && !desc.macosUI.modes.contains(activeMode) {
                if fieldID == "looks.reference", JSONValue.from(foundation: rawVal) != currentUIState[fieldID] {
                    clampedFields.append(fieldID)
                }
                continue
            }

            if isNonFiniteInput(rawVal) {
                clampedFields.append(fieldID)
                continue
            }

            switch desc.protocolSpec.valueType {
            case .number:
                guard let num = numericValue(rawVal), num.isFinite else {
                    clampedFields.append(fieldID)
                    continue
                }
                let range: ClosedRange<Double>?
                if isHDREditing, let hRange = desc.macosUI.hdrClosedRange {
                    range = hRange
                } else {
                    range = desc.macosUI.closedRange ?? desc.macosModel.closedRange ?? desc.protocolSpec.closedRange
                }
                let cur = nextState[fieldID]?.numberValue ?? desc.macosUI.defaultValue.numberValue ?? 0.0
                var target = (mode == "diff") ? (disambiguateDiffTargets ? resolveDiffNumericTarget(fieldID: fieldID, current: cur, input: num) : (cur + num)) : num
                var wasClamped = false
                if let range {
                    if target < range.lowerBound {
                        target = range.lowerBound
                        wasClamped = true
                    } else if target > range.upperBound {
                        target = range.upperBound
                        wasClamped = true
                    }
                }
                target = (target * 1_000_000).rounded() / 1_000_000
                if wasClamped {
                    clampedFields.append(fieldID)
                }
                nextState[fieldID] = .number(target)
                if mode == "diff" {
                    let appliedDelta = ((target - cur) * 1_000_000).rounded() / 1_000_000
                    sanitized[fieldID] = .number(appliedDelta)
                } else {
                    sanitized[fieldID] = .number(target)
                }

            case .integer:
                guard let num = numericValue(rawVal), num.isFinite else { clampedFields.append(fieldID); continue }
                let cur = nextState[fieldID]?.numberValue ?? desc.macosUI.defaultValue.numberValue ?? 0.0
                let rawTarget = (mode == "diff") ? (cur + num) : num
                guard rawTarget.isFinite else { clampedFields.append(fieldID); continue }
                var roundedTarget = rawTarget.rounded()
                // 转过一整圈就是没转，所以绕回 0…3，不当作超出范围。
                if fieldID == "geometry.quarter_turns" { roundedTarget -= 4 * (roundedTarget / 4).rounded(.down) }
                let range = desc.macosUI.closedRange ?? desc.macosModel.closedRange ?? desc.protocolSpec.closedRange
                let lo = range?.lowerBound ?? Double(Int.min), hi = range?.upperBound ?? Double(Int.max).nextDown
                let clamped = min(max(roundedTarget, lo), hi)
                if clamped != roundedTarget { clampedFields.append(fieldID) }
                let intVal = Int(clamped)
                if !desc.protocolSpec.allowedIntValues.isEmpty && !desc.protocolSpec.allowedIntValues.contains(intVal) { continue }
                nextState[fieldID] = .number(Double(intVal))
                sanitized[fieldID] = .number(mode == "diff" ? (Double(intVal) - cur) : Double(intVal))

            case .boolean:
                if let boolVal = boolValue(rawVal) {
                    sanitized[fieldID] = .bool(boolVal)
                    nextState[fieldID] = .bool(boolVal)
                }

            case .string:
                if rawVal is NSNull {
                    if desc.protocolSpec.nullable {
                        sanitized[fieldID] = .null
                        nextState[fieldID] = .null
                    }
                    continue
                }
                guard let str = rawVal as? String else { continue }
                if !desc.protocolSpec.allowedStringValues.isEmpty && !desc.protocolSpec.allowedStringValues.contains(str) {
                    continue
                }
                if desc.protocolSpec.nonEmpty && str.isEmpty {
                    continue
                }
                sanitized[fieldID] = .string(str)
                nextState[fieldID] = .string(str)

            case .object:
                if rawVal is NSNull {
                    if desc.protocolSpec.nullable || fieldID == "looks.reference" { sanitized[fieldID] = .null; nextState[fieldID] = .null }
                    continue
                }
                if fieldID == "looks.reference" {
                    if !(rawVal is NSNumber), let str = rawVal as? String {
                        sanitized[fieldID] = .string(str); nextState[fieldID] = .string(str)
                    } else if let jsonVal = JSONValue.from(foundation: rawVal), case .object = jsonVal {
                        sanitized[fieldID] = jsonVal; nextState[fieldID] = jsonVal
                    } else if JSONValue.from(foundation: rawVal) != currentUIState[fieldID] {
                        clampedFields.append(fieldID)
                    }
                    continue
                }
                if let adv = AgentV25AdvancedMapper.sanitizeAdvancedObjectField(fieldID, rawVal: rawVal) {
                    sanitized[fieldID] = adv.value; nextState[fieldID] = adv.value
                    if adv.clamped { clampedFields.append(fieldID) }
                } else if let jsonVal = JSONValue.from(foundation: rawVal), case .object = jsonVal {
                    sanitized[fieldID] = jsonVal; nextState[fieldID] = jsonVal
                }
            }
        }
        return ClampReport(
            sanitizedChanges: sanitized,
            nextUIState: nextState,
            clampedOrScrubbedFields: clampedFields.sorted()
        )
    }

    private static func isNonFiniteInput(_ value: Any) -> Bool {
        if let str = value as? String {
            let low = str.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
            return ["nan", "inf", "+inf", "-inf", "infinity", "+infinity", "-infinity"].contains(low)
        }
        if let number = value as? NSNumber, CFGetTypeID(number) != CFBooleanGetTypeID() {
            return !number.doubleValue.isFinite
        }
        if let d = value as? Double { return !d.isFinite }
        if let f = value as? Float { return !f.isFinite }
        return false
    }

    public static func checkLargeJump(
        changes: [String: JSONValue],
        mode: String = "diff",
        currentSettings: Adjustments
    ) -> AgentJumpCheckResult {
        var reasons: [String] = []
        var exposureDelta = 0.0
        var shadowsDelta = 0.0

        if let valExposure = changes["light.exposure"]?.numberValue, valExposure.isFinite {
            if mode == "diff" {
                exposureDelta = valExposure
            } else {
                let currentExposure = currentSettings.isHDREditing
                    ? (currentSettings.hdr?.exposure ?? 0.0)
                    : currentSettings.exposure
                exposureDelta = valExposure - currentExposure
            }
            if abs(exposureDelta) > maxLargeJumpExposureEV {
                reasons.append(String(format: "light.exposure Δ=%.2f EV (> %.1f EV)", exposureDelta, maxLargeJumpExposureEV))
            }
        }

        if let valShadows = changes["light.shadows"]?.numberValue, valShadows.isFinite {
            if mode == "diff" {
                shadowsDelta = valShadows
            } else {
                let currentShadowsUI = currentSettings.isHDREditing
                    ? (currentSettings.hdr?.shadows ?? 0.0)
                    : (currentSettings.shadows * 100.0)
                shadowsDelta = valShadows - currentShadowsUI
            }
            if abs(shadowsDelta) > maxLargeJumpShadowsUI {
                reasons.append(String(format: "light.shadows Δ=%.1f (> %.1f)", shadowsDelta, maxLargeJumpShadowsUI))
            }
        }

        return AgentJumpCheckResult(
            requiresConfirmation: !reasons.isEmpty,
            reasons: reasons,
            exposureDeltaEV: exposureDelta,
            shadowsDeltaUI: shadowsDelta
        )
    }

    // replace 只重置全局调色，不丢用户已做的蒙版、污点修复、几何、镜头校正、AI 降噪与处理身份。
    private static func resetForReplaceMode(from settings: Adjustments, asShotWB: WhiteBalance?) -> Adjustments {
        var reset = Adjustments()
        reset.processing = settings.processing
        reset.captureSharpening = settings.captureSharpening
        reset.inputProfile = settings.inputProfile
        reset.proRAWDecodeVersion = settings.proRAWDecodeVersion
        reset.x3fMode = settings.x3fMode
        if let hdr = settings.hdr { reset.hdr = hdr }
        reset.localMasks = settings.localMasks
        reset.spotHeal = settings.spotHeal
        reset.geometry = settings.geometry
        reset.lensCorrection = settings.lensCorrection
        reset.aiDenoiseEnabled = settings.aiDenoiseEnabled
        reset.aiDenoiseStrength = settings.aiDenoiseStrength
        reset.aiDenoiseMode = settings.aiDenoiseMode
        reset.hdrCameraAIEnabled = settings.hdrCameraAIEnabled
        reset.opticalDiffusion = settings.opticalDiffusion
        reset.filmEmulsion = settings.filmEmulsion
        reset.resolveWhiteBalance(settings.asShotWhiteBalance ?? asShotWB)
        reset.resolveRawNoiseReductionSupport(settings.supportsRawNoiseReduction)
        return reset
    }

    public static func snapshotUIState(
        from settings: Adjustments,
        filmID: String?,
        activePhotoPath: String?,
        windowID: String,
        isRaw: Bool
    ) -> [String: JSONValue] {
        var params: [String: JSONValue] = [
            "light.exposure": .number(settings.exposure),
            "light.exposure_mode": .string(settings.exposureMode.rawValue),
            "light.contrast": .number((settings.contrast - 1.0) * 100.0),
            "light.highlights": .number(settings.highlights * 100.0),
            "light.shadows": .number(settings.shadows * 100.0),
            "light.s_curve": .number(settings.toneCurve * 100.0),
            "tone.black_point": .number(settings.blackPoint),
            "tone.white_point": .number(settings.whitePoint),
            "color.vibrance": .number(settings.vibrance),
            "color.saturation": .number((settings.saturation - 1.0) * 100.0),
            "color.white_balance.mode": .string(settings.whiteBalanceMode == .camera ? "camera" : "temperature"),
            "color.white_balance.temperature_kelvin": .number(settings.temperature),
            "color.white_balance.tint": .number(settings.tint),
            "looks.strength": .number(settings.strength * 100.0),
            "effects.clarity": .number(settings.clarity),
            "effects.dehaze": .number(settings.dehaze),
            "effects.texture": .number(settings.texture),
            "effects.vignette.amount": .number(settings.effectSettings.vignetteAmount),
            "effects.vignette.midpoint": .number(settings.effectSettings.vignetteMidpoint),
            "effects.vignette.roundness": .number(settings.effectSettings.vignetteRoundness),
            "effects.vignette.feather": .number(settings.effectSettings.vignetteFeather),
            "effects.vignette.highlights": .number(settings.effectSettings.vignetteHighlights),
            "effects.grain.amount": .number(settings.effectSettings.grainAmount),
            "detail.sharpening": .number(settings.sharpening * 100.0),
            "detail.sharpening.luminance_v2": .bool(settings.sharpenV2Settings.luminanceV2),
            "detail.sharpening.radius": .number(settings.sharpenV2Settings.radius),
            "detail.sharpening.detail": .number(settings.sharpenV2Settings.detail),
            "detail.sharpening.masking": .number(settings.sharpenV2Settings.masking),
            "color.bw.enabled": .bool(settings.bwMixerSettings.enabled),
            "color.calibration.shadow_tint": .number(settings.calibrationSettings.shadowTint),
            "color.calibration.red_hue": .number(settings.calibrationSettings.redHue),
            "color.calibration.red_saturation": .number(settings.calibrationSettings.redSaturation),
            "color.calibration.green_hue": .number(settings.calibrationSettings.greenHue),
            "color.calibration.green_saturation": .number(settings.calibrationSettings.greenSaturation),
            "color.calibration.blue_hue": .number(settings.calibrationSettings.blueHue),
            "color.calibration.blue_saturation": .number(settings.calibrationSettings.blueSaturation),
        ]

        let hslChannels = ["red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"]
        let hsl = settings.hslSettings
        for (idx, name) in hslChannels.enumerated() {
            params["color.hsl.hue.\(name)"] = .number(hsl.hue[idx])
            params["color.hsl.saturation.\(name)"] = .number(hsl.saturation[idx])
            params["color.hsl.lightness.\(name)"] = .number(hsl.lightness[idx])
        }

        if let recipeID = settings.masterRecipeID {
            params["looks.reference"] = .object(["kind": .string("recipe"), "id": .string(recipeID)])
        } else if let filmID, !filmID.isEmpty {
            params["looks.reference"] = .object(["kind": .string("managed"), "id": .string(filmID)])
        } else {
            params["looks.reference"] = .object(["kind": .string("neutral"), "id": .null])
        }

        if !settings.localMaskSettings.isEmpty, let maskJSON = localMasksJSON(settings.localMaskSettings) {
            params["local.masks"] = AgentV25AdvancedMapper.withoutRasterData(maskJSON)
        }
        AgentV25AdvancedMapper.mergeAdvancedSnapshot(from: settings, into: &params)

        if settings.isHDREditing, let hdr = settings.hdr {
            params["light.exposure"] = .number(hdr.exposure)
            params["light.contrast"] = .number(hdr.contrast)
            params["light.highlights"] = .number(hdr.highlights)
            params["light.shadows"] = .number(hdr.shadows)
            params["color.saturation"] = .number(hdr.saturation)
            params["hdr.sdr_exposure_ev"] = .number(hdr.renditionSettings.sdrExposureEV)
            params["hdr.sdr_contrast"] = .number(hdr.renditionSettings.sdrContrast)
            params["hdr.sdr_saturation"] = .number(hdr.renditionSettings.sdrSaturation)
            params["hdr.relative_temperature"] = .number(hdr.temperature)
            params["hdr.relative_tint"] = .number(hdr.tint)
            params["hdr.peak_limit_ev"] = .number(hdr.renditionSettings.peakLimitEV)
        }

        let renditionStr = settings.isHDREditing ? "hdr" : "sdr"
        return [
            "window_id": .string(windowID),
            "photo_path": activePhotoPath.map(JSONValue.string) ?? .null,
            "rendition": .string(renditionStr),
            "mode": .string(renditionStr),
            "processing_version": .number(Double(settings.processing.version)),
            "schema_version": .number(25),
            "is_raw": .bool(isRaw),
            "units": .string("ui"),
            "state_ui": .object(params),
            "parameters": .object(params),
        ]
    }

    /// Applies UI-scaled or protocol-scaled changes to `Adjustments` & `filmID`.
    /// Returns clamped or scrubbed field IDs.
    @discardableResult
    public static func applyChanges(
        _ rawChanges: [String: Any], to settings: inout Adjustments, filmID: inout String, films: [Film],
        mode: String = "diff", units: String = "ui", asShotWB: WhiteBalance? = nil,
        isRaster: Bool = false, disambiguateDiffTargets: Bool = true
    ) throws -> [String] {
        var ignoredLeftOut: [String] = []
        return try applyChanges(rawChanges, to: &settings, filmID: &filmID, films: films, mode: mode, units: units,
                                asShotWB: asShotWB, isRaster: isRaster, disambiguateDiffTargets: disambiguateDiffTargets, leftOut: &ignoredLeftOut)
    }

    /// 找不到这个外观时返回 false：照片保持原样，由调用方告诉代理这一项没有应用。
    private static func applyLookReference(
        _ val: Any, to settings: inout Adjustments, filmID: inout String, films: [Film], heldFilmID: String, heldLutID: String?
    ) -> Bool {
        if val is NSNull { settings.masterRecipeID = nil; settings.lutID = nil; filmID = ""; return true }
        var rawID: String? = nil, rawKind: String? = nil
        if !(val is NSNumber), let s = val as? String {
            rawID = s
        } else if let obj = val as? [String: Any] {
            if let kVal = obj["kind"] {
                guard let kStr = kVal as? String else { return false }
                rawKind = kStr.trimmingCharacters(in: .whitespacesAndNewlines)
            }
            if let idVal = obj["id"] {
                if idVal is NSNull { rawID = "" }
                else if !(idVal is NSNumber), let idStr = idVal as? String { rawID = idStr }
            }
        } else { return false }
        let kind = rawKind?.lowercased(), isNeutral = (kind == "neutral")
        if rawID == nil && !isNeutral { return false }
        let refID = rawID?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
        if isNeutral || refID.isEmpty { settings.masterRecipeID = nil; settings.lutID = nil; filmID = ""; return true }
        if kind == nil || kind == "recipe" || kind == "master_recipe" {
            if let recipe = MasterRecipe.recipe(for: refID) {
                settings.masterRecipeID = recipe.id; settings.lutID = nil; filmID = ""; return true
            }
            if kind != nil { return false }
        }
        guard kind == nil || kind == "managed" || kind == "builtin" || kind == "recipe_lut" else { return false }
        if let matched = films.first(where: { f in
            f.name.caseInsensitiveCompare(refID) == .orderedSame || f.id.caseInsensitiveCompare(refID) == .orderedSame ||
            (f.managedID?.caseInsensitiveCompare(refID) == .orderedSame) || f.browserID.caseInsensitiveCompare(refID) == .orderedSame ||
            f.url.lastPathComponent.caseInsensitiveCompare(refID) == .orderedSame ||
            f.url.deletingPathExtension().lastPathComponent.caseInsensitiveCompare(refID) == .orderedSame
        }) {
            settings.masterRecipeID = nil; settings.lutID = matched.id; filmID = matched.id; return true
        }
        if kind == "recipe_lut" || refID.hasPrefix("recipe-lut:"),
           let indep = Film.independentRecipe(refID.hasPrefix("recipe-lut:") ? refID : "recipe-lut:\(refID)") {
            settings.masterRecipeID = nil; settings.lutID = indep.id; filmID = indep.id; return true
        }
        if !heldFilmID.isEmpty && heldFilmID.caseInsensitiveCompare(refID) == .orderedSame {
            settings.masterRecipeID = nil; settings.lutID = heldLutID ?? heldFilmID; filmID = heldFilmID; return true
        }
        return false
    }

    public static func isLookReferenceKnown(_ val: Any, films: [Film], heldFilmID: String) -> Bool {
        var dummySettings = Adjustments(), dummyFilm = heldFilmID
        return applyLookReference(val, to: &dummySettings, filmID: &dummyFilm, films: films, heldFilmID: heldFilmID, heldLutID: nil)
    }

    @discardableResult
    public static func applyChanges(
        _ rawChanges: [String: Any], to settings: inout Adjustments, filmID: inout String, films: [Film],
        mode: String = "diff", units: String = "ui", asShotWB: WhiteBalance? = nil,
        isRaster: Bool = false, disambiguateDiffTargets: Bool = true, leftOut: inout [String]
    ) throws -> [String] {
        if mode != "diff" && mode != "replace" && mode != "absolute" {
            throw AgentRpcError(code: .invalidParams, message: "Unsupported edit mode: \(mode)")
        }
        let storedMasks = settings.localMasks ?? .init()
        let maskResolution = AgentV25AdvancedMapper.resolveMaskEdit(
            in: rawChanges, stored: storedMasks, isHDREditing: settings.isHDREditing
        )
        let heldFilmID = filmID, heldLutID = settings.lutID
        let heldLookUI = snapshotUIState(from: settings, filmID: heldFilmID, activePhotoPath: nil, windowID: "", isRaw: true)["state_ui"]?.objectValue?["looks.reference"]

        if mode == "replace" {
            settings = resetForReplaceMode(from: settings, asShotWB: asShotWB)
            filmID = ""
        }

        let isUI = (units != "protocol")
        let uiDeltaOrValueChanges = isUI ? maskResolution.changes : convertProtocolToUI(maskResolution.changes, isDelta: mode == "diff")

        var currentUI = snapshotUIState(
            from: settings, filmID: filmID, activePhotoPath: nil, windowID: "", isRaw: true
        )["state_ui"]?.objectValue ?? [:]
        if let heldLookUI { currentUI["looks.reference"] = heldLookUI }

        let clampReport = sanitizeAndClampChangesWithReport(
            uiDeltaOrValueChanges,
            mode: mode,
            currentUIState: currentUI,
            isHDREditing: settings.isHDREditing,
            disambiguateDiffTargets: disambiguateDiffTargets
        )
        if clampReport.clampedOrScrubbedFields.contains("looks.reference") { leftOut.append("looks.reference") }

        var normalizedChanges: [String: Any] = [:]
        for fieldID in clampReport.sanitizedChanges.keys {
            if let resolved = clampReport.nextUIState[fieldID] { normalizedChanges[fieldID] = resolved.foundationObject }
        }

        let hslChannels = ["red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"]
        for fieldID in normalizedChanges.keys.sorted(by: { ($0 == "looks.reference" ? 0 : 1, $0) < ($1 == "looks.reference" ? 0 : 1, $1) }) {
            let val = normalizedChanges[fieldID]!
            switch fieldID {
            case "light.exposure":
                if let v = numericValue(val) {
                    if settings.isHDREditing { settings.hdr?.exposure = min(max(v, -4.0), 4.0) }
                    else { settings.exposure = min(max(v, -5.0), 5.0) }
                }
            case "light.exposure_mode":
                if let s = val as? String, let m = ExposureMode(rawValue: s) {
                    settings.exposureMode = m
                }
            case "light.contrast":
                if let v = numericValue(val) {
                    if settings.isHDREditing { settings.hdr?.contrast = min(max(v, -100.0), 100.0) }
                    else { settings.contrast = min(max(1.0 + v / 100.0, 0.0), 2.0) }
                }
            case "light.highlights":
                if let v = numericValue(val) {
                    if settings.isHDREditing { settings.hdr?.highlights = min(max(v, -100.0), 100.0) }
                    else { settings.highlights = min(max(v / 100.0, -1.0), 1.0) }
                }
            case "light.shadows":
                if let v = numericValue(val) {
                    if settings.isHDREditing { settings.hdr?.shadows = min(max(v, -100.0), 100.0) }
                    else { settings.shadows = min(max(v / 100.0, -1.0), 1.0) }
                }
            case "light.s_curve":
                if let v = numericValue(val) {
                    settings.toneCurve = min(max(v / 100.0, -1.0), 1.0)
                }
            case "tone.black_point":
                if let v = numericValue(val) { settings.blackPoint = min(max(v, -100.0), 100.0) }
            case "tone.white_point":
                if let v = numericValue(val) { settings.whitePoint = min(max(v, -100.0), 100.0) }
            case "color.vibrance":
                if let v = numericValue(val) { settings.vibrance = min(max(v, -100.0), 100.0) }
            case "color.saturation":
                if let v = numericValue(val) {
                    if settings.isHDREditing { settings.hdr?.saturation = min(max(v, -100.0), 100.0) }
                    else { settings.saturation = min(max(1.0 + v / 100.0, 0.0), 2.0) }
                }
            case "color.white_balance.mode":
                if let s = val as? String {
                    if isRaster && !settings.isHDREditing {
                        if settings.masterRecipeID != nil { leftOut.append(fieldID); continue }
                        let (t, n) = (s == "camera" || s == "none") ? (6500.0, 0.0) : (settings.temperature, settings.tint)
                        settings.whiteBalanceMode = .camera; settings.resolveWhiteBalance(nil); settings.temperature = t; settings.tint = n
                    } else if s == "camera" {
                        settings.whiteBalanceMode = .camera
                        if let wb = asShotWB ?? settings.asShotWhiteBalance { settings.temperature = wb.temperature; settings.tint = wb.tint }
                        else { settings.temperature = 6500.0; settings.tint = 0.0 }
                    } else if s == "temperature" {
                        if settings.whiteBalanceMode == .camera {
                            let cam = asShotWB ?? settings.asShotWhiteBalance
                            settings = settings.customWhiteBalance(cameraTemperature: cam?.temperature ?? 6500.0, cameraTint: cam?.tint ?? 0.0)
                        }
                        settings.whiteBalanceMode = .custom
                    }
                }
            case "color.white_balance.temperature_kelvin":
                if let v = numericValue(val) {
                    if isRaster && !settings.isHDREditing {
                        if settings.masterRecipeID != nil { leftOut.append(fieldID); continue }
                        let n = settings.tint; settings.whiteBalanceMode = .camera; settings.resolveWhiteBalance(nil)
                        settings.temperature = min(max(v, Adjustments.temperatureRange.lowerBound), Adjustments.temperatureRange.upperBound); settings.tint = n; continue
                    }
                    let clamped = min(max(v, Adjustments.temperatureRange.lowerBound), Adjustments.temperatureRange.upperBound)
                    if settings.whiteBalanceMode == .camera {
                        let cam = asShotWB ?? settings.asShotWhiteBalance
                        settings = settings.customWhiteBalance(cameraTemperature: cam?.temperature ?? 6500.0, cameraTint: cam?.tint ?? 0.0)
                    }
                    settings.temperature = clamped; settings.whiteBalanceMode = .custom
                }
            case "color.white_balance.tint":
                if let v = numericValue(val) {
                    if isRaster && !settings.isHDREditing {
                        if settings.masterRecipeID != nil { leftOut.append(fieldID); continue }
                        let t = settings.temperature; settings.whiteBalanceMode = .camera; settings.resolveWhiteBalance(nil)
                        settings.temperature = t; settings.tint = min(max(v, Adjustments.tintRange.lowerBound), Adjustments.tintRange.upperBound); continue
                    }
                    let clamped = min(max(v, Adjustments.tintRange.lowerBound), Adjustments.tintRange.upperBound)
                    if settings.whiteBalanceMode == .camera && settings.masterRecipeID == nil {
                        let cam = asShotWB ?? settings.asShotWhiteBalance
                        settings = settings.customWhiteBalance(cameraTemperature: cam?.temperature ?? 6500.0, cameraTint: cam?.tint ?? 0.0)
                    }
                    settings.tint = clamped
                }
            case "looks.strength":
                if let v = numericValue(val) { settings.strength = min(max(v / 100.0, 0.0), 2.0) }
            case "looks.reference":
                if !applyLookReference(val, to: &settings, filmID: &filmID, films: films, heldFilmID: heldFilmID, heldLutID: heldLutID) {
                    leftOut.append(fieldID)
                }
            case "effects.clarity":
                if let v = numericValue(val) { settings.clarity = min(max(v, -100.0), 100.0) }
            case "effects.dehaze":
                if let v = numericValue(val) { settings.dehaze = min(max(v, -100.0), 100.0) }
            case "effects.texture":
                if let v = numericValue(val) { settings.texture = min(max(v, -100.0), 100.0) }
            case "effects.vignette.amount":
                if let v = numericValue(val) { var e = settings.effectSettings; e.vignetteAmount = v; settings.photoEffects = e.isDefault ? nil : e }
            case "effects.vignette.midpoint":
                if let v = numericValue(val) { var e = settings.effectSettings; e.vignetteMidpoint = v; settings.photoEffects = e.isDefault ? nil : e }
            case "effects.vignette.roundness":
                if let v = numericValue(val) { var e = settings.effectSettings; e.vignetteRoundness = v; settings.photoEffects = e.isDefault ? nil : e }
            case "effects.vignette.feather":
                if let v = numericValue(val) { var e = settings.effectSettings; e.vignetteFeather = v; settings.photoEffects = e.isDefault ? nil : e }
            case "effects.vignette.highlights":
                if let v = numericValue(val) { var e = settings.effectSettings; e.vignetteHighlights = v; settings.photoEffects = e.isDefault ? nil : e }
            case "effects.grain.amount":
                if let v = numericValue(val) { var e = settings.effectSettings; e.grainAmount = v; settings.photoEffects = e.isDefault ? nil : e }
            case "effects.grain.size":
                if let v = numericValue(val) { var e = settings.effectSettings; e.grainSize = v; settings.photoEffects = e.isDefault ? nil : e }
            case "effects.grain.roughness":
                if let v = numericValue(val) { var e = settings.effectSettings; e.grainRoughness = v; settings.photoEffects = e.isDefault ? nil : e }
            case "detail.sharpening":
                if let v = numericValue(val) { settings.applySharpenV2Edit(amount: min(max(v / 100.0, 0.0), 2.0)) }
            case "detail.sharpening.luminance_v2":
                if let b = boolValue(val) { settings.applySharpenV2Edit(luminanceV2: b) }
            case "detail.sharpening.radius":
                if let v = numericValue(val) { settings.applySharpenV2Edit(radius: v) }
            case "detail.sharpening.detail":
                if let v = numericValue(val) { settings.applySharpenV2Edit(detail: v) }
            case "detail.sharpening.masking":
                if let v = numericValue(val) { settings.applySharpenV2Edit(masking: v) }
            case "color.bw.enabled":
                if let b = boolValue(val) { var bw = settings.bwMixerSettings; bw.enabled = b; settings.bwMixerSettings = bw }
            case "color.calibration.shadow_tint":
                if let v = numericValue(val) { var c = settings.calibrationSettings; c.shadowTint = min(max(v, -100), 100); settings.calibrationSettings = c }
            case "color.calibration.red_hue":
                if let v = numericValue(val) { var c = settings.calibrationSettings; c.redHue = min(max(v, -100), 100); settings.calibrationSettings = c }
            case "color.calibration.red_saturation":
                if let v = numericValue(val) { var c = settings.calibrationSettings; c.redSaturation = min(max(v, -100), 100); settings.calibrationSettings = c }
            case "color.calibration.green_hue":
                if let v = numericValue(val) { var c = settings.calibrationSettings; c.greenHue = min(max(v, -100), 100); settings.calibrationSettings = c }
            case "color.calibration.green_saturation":
                if let v = numericValue(val) { var c = settings.calibrationSettings; c.greenSaturation = min(max(v, -100), 100); settings.calibrationSettings = c }
            case "color.calibration.blue_hue":
                if let v = numericValue(val) { var c = settings.calibrationSettings; c.blueHue = min(max(v, -100), 100); settings.calibrationSettings = c }
            case "color.calibration.blue_saturation":
                if let v = numericValue(val) { var c = settings.calibrationSettings; c.blueSaturation = min(max(v, -100), 100); settings.calibrationSettings = c }
            case "hdr.sdr_exposure_ev":
                if let v = numericValue(val) { settings.hdr?.renditionSettings.sdrExposureEV = v }
            case "hdr.sdr_contrast":
                if let v = numericValue(val) { settings.hdr?.renditionSettings.sdrContrast = v }
            case "hdr.sdr_saturation":
                if let v = numericValue(val) { settings.hdr?.renditionSettings.sdrSaturation = v }
            case "hdr.relative_temperature":
                if let v = numericValue(val) { settings.hdr?.temperature = v }
            case "hdr.relative_tint":
                if let v = numericValue(val) { settings.hdr?.tint = v }
            case "hdr.peak_limit_ev":
                if let v = numericValue(val) { settings.hdr?.renditionSettings.peakLimitEV = v }
            default:
                if AgentV25AdvancedMapper.applyAdvancedField(fieldID, value: val, to: &settings) { break }
                if fieldID.hasPrefix("color.hsl.") {
                    let parts = fieldID.split(separator: ".").map(String.init)
                    if parts.count == 4,
                       let chIdx = hslChannels.firstIndex(of: parts[3]),
                       let v = numericValue(val) {
                        var hsl = settings.hslSettings
                        switch parts[2] {
                        case "hue": _ = hsl.setExact(.hue, channel: chIdx, value: min(max(v, -100), 100))
                        case "saturation": _ = hsl.setExact(.saturation, channel: chIdx, value: min(max(v, -100), 100))
                        case "lightness": _ = hsl.setExact(.lightness, channel: chIdx, value: min(max(v, -100), 100))
                        default: break
                        }
                        settings.hslSettings = hsl
                    }
                }
            }
        }
        AgentV25AdvancedMapper.applyGeometryBatch(from: normalizedChanges, to: &settings)
        if !maskResolution.isRefused, maskResolution.hasChanges, let nextMasks = maskResolution.stack {
            settings.localMaskSettings = nextMasks
        }
        return Array(Set(clampReport.clampedOrScrubbedFields + leftOut + (maskResolution.isRefused ? ["local.masks"] : []))).sorted()
    }

    private static func convertProtocolToUI(_ raw: [String: Any], isDelta: Bool = false) -> [String: Any] {
        var out: [String: Any] = [:]
        for (k, v) in raw {
            guard let num = numericValue(v) else {
                out[k] = v
                continue
            }
            switch k {
            case "looks.strength", "light.highlights", "light.shadows", "light.s_curve", "detail.sharpening",
                 "detail.denoise.post_rgb", "geometry.crop.x", "geometry.crop.y", "geometry.crop.width",
                 "geometry.crop.height", "geometry.perspective.horizontal", "geometry.perspective.vertical":
                out[k] = num * 100.0
            case "light.contrast", "color.saturation":
                out[k] = isDelta ? (num * 100.0) : ((num - 1.0) * 100.0)
            default:
                out[k] = num
            }
        }
        return out
    }

    static func localMasksJSON(_ stack: LocalMaskStackSettings) -> JSONValue? {
        guard let data = try? JSONEncoder().encode(AgentV25AdvancedMapper.withMaskIDs(stack)), let obj = try? JSONSerialization.jsonObject(with: data) else { return nil }
        return JSONValue.from(foundation: obj)
    }

    public static func numericValue(_ value: Any) -> Double? {
        if let number = value as? NSNumber {
            if CFGetTypeID(number) == CFBooleanGetTypeID() { return nil }
            let d = number.doubleValue
            return d.isFinite ? d : nil
        }
        if let d = value as? Double { return d.isFinite ? d : nil }
        if let f = value as? Float { return f.isFinite ? Double(f) : nil }
        if let i = value as? Int { return Double(i) }
        return nil
    }

    public static func boolValue(_ value: Any) -> Bool? {
        if let number = value as? NSNumber, CFGetTypeID(number) == CFBooleanGetTypeID() {
            return number.boolValue
        }
        if let b = value as? Bool { return b }
        return nil
    }
}


public struct AgentSkinAnchorTelemetry: Equatable, Codable, Sendable {
    public var detected: Bool
    public var luma: Double
    public var hueDeg: Double?
    public var saturationPct: Double?
    public var lightnessPct: Double?
    public var inTargetWindow: Bool
    public var source: String
    public var anchorIndex: Int

    enum CodingKeys: String, CodingKey {
        case detected
        case luma
        case hueDeg = "hue_deg"
        case saturationPct = "saturation_pct"
        case lightnessPct = "lightness_pct"
        case inTargetWindow = "in_target_window"
        case source
        case anchorIndex = "anchor_index"
    }

    public init(
        detected: Bool,
        luma: Double = 0,
        hueDeg: Double? = nil,
        saturationPct: Double? = nil,
        lightnessPct: Double? = nil,
        inTargetWindow: Bool = true,
        source: String = "none",
        anchorIndex: Int = -1
    ) {
        self.detected = detected
        self.luma = luma
        self.hueDeg = detected ? hueDeg : nil
        self.saturationPct = detected ? saturationPct : nil
        self.lightnessPct = detected ? lightnessPct : nil
        self.inTargetWindow = inTargetWindow
        self.source = source
        self.anchorIndex = anchorIndex
    }
}

public struct AgentScopesMetrics: Equatable, Codable, Sendable {
    public var highlightClipPct: Double
    public var shadowClipPct: Double
    public var oversatPct: Double
    public var lumaMean: Double
    public var dynamicSpread: Double
    public var meanSatPct: Double
    public var p95SatPct: Double
    public var castHint: String
    public var skinAnchor: AgentSkinAnchorTelemetry
    public var histogramBins: [Int]
    public var channelClipHighAnyPct: Double = 0

    enum CodingKeys: String, CodingKey {
        case highlightClipPct = "highlight_clip_pct"
        case shadowClipPct = "shadow_clip_pct"
        case oversatPct = "oversat_pct"
        case lumaMean = "luma_mean"
        case dynamicSpread = "dynamic_spread"
        case meanSatPct = "mean_sat_pct"
        case p95SatPct = "p95_sat_pct"
        case castHint = "cast_hint"
        case skinAnchor = "skin_anchor"
        case histogramBins = "histogram_bins"
        case channelClipHighAnyPct = "channel_clip_high_any_pct"
    }

    public func toJSONObject() -> [String: JSONValue] {
        [
            "highlight_clip_pct": .number(highlightClipPct),
            "shadow_clip_pct": .number(shadowClipPct),
            "oversat_pct": .number(oversatPct),
            "luma_mean": .number(lumaMean),
            "channel_clip_high_any_pct": .number(channelClipHighAnyPct),
            "dynamic_spread": .number(dynamicSpread),
            "mean_sat_pct": .number(meanSatPct),
            "p95_sat_pct": .number(p95SatPct),
            "cast_hint": .string(castHint),
            "skin_anchor": .object([
                "detected": .bool(skinAnchor.detected),
                "source": .string(skinAnchor.source),
                "anchor_index": .number(Double(skinAnchor.anchorIndex)),
                "luma": .number(skinAnchor.luma),
                "hue_deg": skinAnchor.hueDeg.map(JSONValue.number) ?? .null,
                "saturation_pct": skinAnchor.saturationPct.map(JSONValue.number) ?? .null,
                "lightness_pct": skinAnchor.lightnessPct.map(JSONValue.number) ?? .null,
                "in_target_window": .bool(skinAnchor.inTargetWindow),
            ]),
            "histogram": .array(histogramBins.map { .number(Double($0)) }),
        ]
    }
}

/// 传给核心推导的探针样本；颜色值来自核心采样函数，isSkin 对应 IPC 里的 kind == "skin"。
/// probeIndex 是该探针在调用方探针列表里的原始下标：取样失败的探针不会传给核心，
/// 核心返回的下标要经它换回原始下标，后面的探针才不会错位。为 nil 时按数组下标处理。
public struct AgentScopeAnchorSample: Equatable, Sendable {
    public var hueDeg: Double
    public var saturationPct: Double
    public var brightnessPct: Double
    public var luma: Double
    public var isSkin: Bool
    public var probeIndex: Int?

    public init(
        hueDeg: Double,
        saturationPct: Double,
        brightnessPct: Double,
        luma: Double,
        isSkin: Bool = false,
        probeIndex: Int? = nil
    ) {
        self.hueDeg = hueDeg
        self.saturationPct = saturationPct
        self.brightnessPct = brightnessPct
        self.luma = luma
        self.isSkin = isSkin
        self.probeIndex = probeIndex
    }

    public init(_ sample: InspectionColorSample, isSkin: Bool = false, probeIndex: Int? = nil) {
        self.init(
            hueDeg: sample.hueDeg,
            saturationPct: sample.saturationPct,
            brightnessPct: sample.brightnessPct,
            luma: sample.luminance,
            isSkin: isSkin,
            probeIndex: probeIndex
        )
    }
}

public final class AgentProbeSamplerCache: @unchecked Sendable {
    public static let shared = AgentProbeSamplerCache()

    private struct Entry {
        let image: CGImage
        let buffer: ScopesPixelBuffer
    }

    private let lock = NSLock()
    private let maxEntries: Int
    private var entries: [ObjectIdentifier: Entry] = [:]
    private var lru: [ObjectIdentifier] = []

    public init(maxEntries: Int = 6) {
        self.maxEntries = max(1, maxEntries)
    }

    public func clear() {
        lock.lock()
        entries.removeAll()
        lru.removeAll()
        lock.unlock()
    }

    public func sample(_ cgImage: CGImage, atNormalized point: CGPoint, isSkin: Bool = false) -> sony2fuji_agent_probe_result? {
        guard point.x.isFinite, point.y.isFinite,
              let buffer = pixelBuffer(for: cgImage) else {
            return nil
        }
        var out = sony2fuji_agent_probe_result()
        out.version = SONY2FUJI_AGENT_PROBE_VERSION
        out.struct_size = UInt32(MemoryLayout<sony2fuji_agent_probe_result>.size)
        let nx = Float(min(1.0, max(0.0, point.x)))
        let ny = Float(min(1.0, max(0.0, point.y)))
        let status = buffer.data.withUnsafeBytes { rawPtr -> sony2fuji_status in
            guard let ptr = rawPtr.baseAddress else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            var nativeBuf = sony2fuji_buffer(
                data: UnsafeMutableRawPointer(mutating: ptr),
                size_bytes: rawPtr.count,
                width: UInt32(buffer.width),
                height: UInt32(buffer.height),
                stride_bytes: UInt32(buffer.bytesPerRow),
                pixel_format: buffer.pixelFormat
            )
            return sony2fuji_sample_agent_probe(&nativeBuf, nx, ny, isSkin ? 1 : 0, &out)
        }
        return status == SONY2FUJI_STATUS_OK ? out : nil
    }

    private func pixelBuffer(for cgImage: CGImage) -> ScopesPixelBuffer? {
        let key = ObjectIdentifier(cgImage)
        lock.lock()
        if let existing = entries[key], existing.image === cgImage {
            lru.removeAll { $0 == key }
            lru.append(key)
            lock.unlock()
            return existing.buffer
        }
        lock.unlock()

        guard let decoded = ScopesPixelBuffer(cgImage: cgImage) else { return nil }

        lock.lock()
        entries[key] = Entry(image: cgImage, buffer: decoded)
        lru.removeAll { $0 == key }
        lru.append(key)
        while lru.count > maxEntries {
            let evicted = lru.removeFirst()
            entries.removeValue(forKey: evicted)
        }
        lock.unlock()
        return decoded
    }
}

public enum AgentBshAnalyzer {
    /// Parses optional `anchors` from a `get_scopes` RPC request, matching Windows field names (`id`, `norm_x`, `norm_y`, `kind`).
    public static func parseScopeAnchorRequests(from params: [String: Any]) -> [AgentRegionAnchor] {
        guard let rawAnchors = params["anchors"] as? [Any] else { return [] }
        var result: [AgentRegionAnchor] = []
        var index = 0
        for item in rawAnchors {
            guard let dict = item as? [String: Any] else { continue }
            index += 1
            let id = (dict["id"] as? String) ?? "anchor_\(index)"
            let nx = finiteOrRawNumber(dict["norm_x"]) ?? 0.5
            let ny = finiteOrRawNumber(dict["norm_y"]) ?? 0.5
            let kind = (dict["kind"] as? String) ?? "sample"
            result.append(AgentRegionAnchor(
                id: id, x: nx, y: ny,
                r: 0, g: 0, b: 0, luma: 0, hueDeg: 0, satPct: 0,
                kind: kind
            ))
        }
        return result
    }

    private static func finiteOrRawNumber(_ value: Any?) -> Double? {
        guard let value else { return nil }
        if let d = value as? Double { return d }
        if let n = value as? NSNumber {
            if CFGetTypeID(n) == CFBooleanGetTypeID() { return nil }
            return n.doubleValue
        }
        return nil
    }

    /// Samples probes via the single-source core entry (`sony2fuji_sample_agent_probe`).
    /// Failed probes are skipped while `probeIndex` preserves the caller's original index.
    public static func sampleAgentProbes(
        _ anchors: [AgentRegionAnchor],
        in buffer: ScopesPixelBuffer
    ) -> [AgentScopeAnchorSample] {
        guard !anchors.isEmpty else { return [] }
        return buffer.data.withUnsafeBytes { rawBuf in
            guard let basePtr = rawBuf.baseAddress else { return [] }
            var s2fBuf = sony2fuji_buffer(
                data: UnsafeMutableRawPointer(mutating: basePtr),
                size_bytes: rawBuf.count,
                width: UInt32(buffer.width),
                height: UInt32(buffer.height),
                stride_bytes: UInt32(buffer.bytesPerRow),
                pixel_format: buffer.pixelFormat
            )
            var samples: [AgentScopeAnchorSample] = []
            samples.reserveCapacity(anchors.count)
            for (index, anchor) in anchors.enumerated() {
                let isSkin = anchor.kind.caseInsensitiveCompare("skin") == .orderedSame
                var probe = sony2fuji_agent_probe_result()
                probe.version = SONY2FUJI_AGENT_PROBE_VERSION
                probe.struct_size = UInt32(MemoryLayout<sony2fuji_agent_probe_result>.size)
                let st = sony2fuji_sample_agent_probe(
                    &s2fBuf,
                    Float(anchor.x),
                    Float(anchor.y),
                    isSkin ? 1 : 0,
                    &probe
                )
                guard st == SONY2FUJI_STATUS_OK else { continue }
                samples.append(AgentScopeAnchorSample(
                    hueDeg: probe.anchor.hue_deg,
                    saturationPct: probe.anchor.saturation_pct,
                    brightnessPct: probe.anchor.brightness_pct,
                    luma: probe.anchor.luma,
                    isSkin: probe.anchor.is_skin != 0,
                    probeIndex: index
                ))
            }
            return samples
        }
    }

    /// rgbBins 为核心 sony2fuji_analyze_image 的 768 项通道直方图；为空时不输出直方图。
    public static func analyze(
        cgImage: CGImage,
        rgbBins: [UInt32]? = nil,
        probeAnchors: [AgentRegionAnchor] = []
    ) -> AgentScopesMetrics? {
        guard let buffer = ScopesPixelBuffer(cgImage: cgImage) else { return nil }
        let samples = sampleAgentProbes(probeAnchors, in: buffer)
        return analyze(buffer: buffer, rgbBins: rgbBins, anchors: samples)
    }

    public static func analyze(
        buffer: ScopesPixelBuffer,
        rgbBins: [UInt32]? = nil,
        anchors: [AgentScopeAnchorSample] = []
    ) -> AgentScopesMetrics? {
        var opts = sony2fuji_bsh_diagnose_options()
        opts.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION
        opts.struct_size = UInt32(MemoryLayout<sony2fuji_bsh_diagnose_options>.size)
        opts.sample_stride = 0
        opts.reserved = 0

        var diag = sony2fuji_bsh_diagnosis()
        diag.version = SONY2FUJI_BSH_DIAGNOSIS_VERSION
        diag.struct_size = UInt32(MemoryLayout<sony2fuji_bsh_diagnosis>.size)

        let status: sony2fuji_status = buffer.data.withUnsafeBytes { rawBuf in
            guard let basePtr = rawBuf.baseAddress else { return SONY2FUJI_STATUS_INVALID_ARGUMENT }
            var s2fBuf = sony2fuji_buffer(
                data: UnsafeMutableRawPointer(mutating: basePtr),
                size_bytes: rawBuf.count,
                width: UInt32(buffer.width),
                height: UInt32(buffer.height),
                stride_bytes: UInt32(buffer.bytesPerRow),
                pixel_format: buffer.pixelFormat
            )
            return sony2fuji_diagnose_image(&s2fBuf, &opts, &diag)
        }
        guard status == SONY2FUJI_STATUS_OK else { return nil }
        return deriveMetrics(diagnosis: diag, anchors: anchors, rgbBins: rgbBins)
    }

    public static func deriveMetrics(
        diagnosis: sony2fuji_bsh_diagnosis,
        anchors: [AgentScopeAnchorSample],
        rgbBins: [UInt32]?
    ) -> AgentScopesMetrics? {
        var diag = diagnosis
        let nativeAnchors = anchors.map { a in
            sony2fuji_agent_anchor_sample(
                hue_deg: a.hueDeg,
                saturation_pct: a.saturationPct,
                brightness_pct: a.brightnessPct,
                luma: a.luma,
                is_skin: a.isSkin ? 1 : 0,
                reserved: 0
            )
        }
        let bins = rgbBins.flatMap { $0.count == 768 ? $0 : nil }
        var out = sony2fuji_agent_scopes()
        out.version = SONY2FUJI_AGENT_SCOPES_VERSION
        out.struct_size = UInt32(MemoryLayout<sony2fuji_agent_scopes>.size)
        let status: sony2fuji_status = nativeAnchors.withUnsafeBufferPointer { anchorPtr in
            if let bins {
                return bins.withUnsafeBufferPointer { binPtr in
                    sony2fuji_derive_agent_scopes(&diag, anchorPtr.baseAddress, UInt32(anchorPtr.count), binPtr.baseAddress, &out)
                }
            }
            return sony2fuji_derive_agent_scopes(&diag, anchorPtr.baseAddress, UInt32(anchorPtr.count), nil, &out)
        }
        guard status == SONY2FUJI_STATUS_OK else { return nil }

        let castHint: String
        switch diag.cast_hint {
        case SONY2FUJI_BSH_CAST_BALANCED: castHint = "balanced"
        case SONY2FUJI_BSH_CAST_WARM_YELLOW_AMBER: castHint = "warm_yellow_amber"
        case SONY2FUJI_BSH_CAST_COOL_BLUE: castHint = "cool_blue"
        case SONY2FUJI_BSH_CAST_GREEN: castHint = "green"
        case SONY2FUJI_BSH_CAST_MAGENTA: castHint = "magenta"
        default: castHint = "insufficient_neutrals"
        }

        let detected = out.skin_detected != 0
        let coreIndex = Int(out.skin_anchor_index)
        let anchorIndex = anchors.indices.contains(coreIndex) ? (anchors[coreIndex].probeIndex ?? coreIndex) : coreIndex
        let skinAnchor = AgentSkinAnchorTelemetry(
            detected: detected,
            luma: out.skin_luma,
            hueDeg: out.skin_hue_deg,
            saturationPct: out.skin_saturation_pct,
            lightnessPct: out.skin_lightness_pct,
            inTargetWindow: out.skin_in_target_window != 0,
            source: skinSourceName(out.skin_source),
            anchorIndex: anchorIndex
        )
        let binCount = Int(min(out.histogram_bin_count, SONY2FUJI_AGENT_HISTOGRAM_BINS))
        let histogram: [Int] = withUnsafeBytes(of: &out.histogram) { raw in
            Array(raw.bindMemory(to: UInt32.self).prefix(binCount)).map { Int($0) }
        }

        return AgentScopesMetrics(
            highlightClipPct: out.highlight_clip_pct,
            shadowClipPct: out.shadow_clip_pct,
            oversatPct: out.oversat_pct,
            lumaMean: out.luma_mean,
            dynamicSpread: Double(diag.dynamic_spread_p95_minus_p05),
            meanSatPct: Double(diag.mean_s_pct),
            p95SatPct: Double(diag.p95_s_pct),
            castHint: castHint,
            skinAnchor: skinAnchor,
            histogramBins: histogram,
            channelClipHighAnyPct: out.channel_clip_high_any_pct
        )
    }

    private static func skinSourceName(_ source: sony2fuji_agent_skin_source) -> String {
        switch source {
        case SONY2FUJI_AGENT_SKIN_EXPLICIT_ANCHOR: return "explicit_anchor"
        case SONY2FUJI_AGENT_SKIN_PROBE_SAMPLE: return "probe_sample"
        case SONY2FUJI_AGENT_SKIN_ORANGE_HSL: return "orange_hsl"
        default: return "none"
        }
    }
}
