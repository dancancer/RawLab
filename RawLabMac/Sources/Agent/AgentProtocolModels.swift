import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes

// MARK: - JSON Value & JSON-RPC 2.0 Envelopes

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
    public var intValue: Int? { if case .number(let v) = self, v.isFinite { return Int(v.rounded()) }; return nil }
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

public struct AgentRpcError: Error, Sendable, Equatable {
    public let code: AgentIpcErrorCode
    public let message: String
    public let data: [String: JSONValue]

    public init(code: AgentIpcErrorCode, message: String, data: [String: JSONValue] = [:]) {
        self.code = code
        self.message = message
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

    public init(
        id: UUID = UUID(),
        stepIndex: Int,
        title: String,
        detail: String = "",
        status: Status = .running,
        timestampMs: Int64 = Int64(Date().timeIntervalSince1970 * 1000)
    ) {
        self.id = id
        self.stepIndex = stepIndex
        self.title = title
        self.detail = detail
        self.status = status
        self.timestampMs = timestampMs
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

// MARK: - Guardrails & Bidirectional v25 UI <-> Adjustments Mapper

public enum AgentV25ParameterMapper {
    public static let maxLargeJumpExposureEV = 2.0
    public static let maxLargeJumpShadowsUI = 55.0

    /// Validates, drops readonly/unknown keys, and clamps numeric values against `AdjustmentFieldSpec.v25ParametersById` (`macosUI` bounds).
    public static func sanitizeAndClampChanges(
        _ rawChanges: [String: Any],
        isHDREditing: Bool,
        allowLocalMasks: Bool = true
    ) -> [String: JSONValue] {
        var cleaned: [String: JSONValue] = [:]
        let mode = isHDREditing ? "hdr" : "sdr"

        for (fieldID, rawVal) in rawChanges {
            if fieldID == "local.masks" {
                guard allowLocalMasks, !isHDREditing else { continue }
                if let clampedMask = sanitizeLocalMasksJSON(rawVal) {
                    cleaned[fieldID] = clampedMask
                }
                continue
            }

            guard let desc = AdjustmentFieldSpec.v25ParametersById[fieldID] else {
                continue
            }
            guard !desc.readonly else {
                continue
            }
            if !desc.macosUI.modes.isEmpty && !desc.macosUI.modes.contains(mode) {
                continue
            }

            switch desc.protocolSpec.valueType {
            case .number:
                guard let num = numericValue(rawVal), num.isFinite else {
                    continue
                }
                let range: ClosedRange<Double>?
                if isHDREditing, let hRange = desc.macosUI.hdrClosedRange {
                    range = hRange
                } else {
                    range = desc.macosUI.closedRange ?? desc.macosModel.closedRange ?? desc.protocolSpec.closedRange
                }
                var clamped = num
                if let range {
                    clamped = min(range.upperBound, max(range.lowerBound, clamped))
                }
                cleaned[fieldID] = .number(clamped)

            case .integer:
                guard let num = numericValue(rawVal), num.isFinite else {
                    continue
                }
                var intVal = Int(num.rounded())
                if !desc.protocolSpec.allowedIntValues.isEmpty && !desc.protocolSpec.allowedIntValues.contains(intVal) {
                    continue
                }
                if let range = desc.macosUI.closedRange ?? desc.macosModel.closedRange ?? desc.protocolSpec.closedRange {
                    intVal = min(Int(range.upperBound), max(Int(range.lowerBound), intVal))
                }
                cleaned[fieldID] = .number(Double(intVal))

            case .boolean:
                if let boolVal = boolValue(rawVal) {
                    cleaned[fieldID] = .bool(boolVal)
                }

            case .string:
                if rawVal is NSNull {
                    if desc.protocolSpec.nullable {
                        cleaned[fieldID] = .null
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
                cleaned[fieldID] = .string(str)

            case .object:
                if rawVal is NSNull {
                    if desc.protocolSpec.nullable {
                        cleaned[fieldID] = .null
                    }
                    continue
                }
                if let jsonVal = JSONValue.from(foundation: rawVal), case .object = jsonVal {
                    cleaned[fieldID] = jsonVal
                }
            }
        }
        return cleaned
    }

    public static func checkLargeJump(
        changes: [String: JSONValue],
        currentSettings: Adjustments
    ) -> AgentJumpCheckResult {
        var reasons: [String] = []
        var exposureDelta = 0.0
        var shadowsDelta = 0.0

        if let nextExposure = changes["light.exposure"]?.numberValue, nextExposure.isFinite {
            let currentExposure = currentSettings.isHDREditing
                ? (currentSettings.hdr?.exposure ?? 0.0)
                : currentSettings.exposure
            exposureDelta = nextExposure - currentExposure
            if abs(exposureDelta) > maxLargeJumpExposureEV {
                reasons.append(String(format: "light.exposure Δ=%.2f EV (> %.1f EV)", exposureDelta, maxLargeJumpExposureEV))
            }
        }

        if let nextShadows = changes["light.shadows"]?.numberValue, nextShadows.isFinite {
            let currentShadowsUI = currentSettings.isHDREditing
                ? (currentSettings.hdr?.shadows ?? 0.0)
                : (currentSettings.shadows * 100.0)
            shadowsDelta = nextShadows - currentShadowsUI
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

        if !settings.localMaskSettings.isEmpty,
           let maskData = try? JSONEncoder().encode(settings.localMaskSettings),
           let maskAny = try? JSONSerialization.jsonObject(with: maskData),
           let maskJSON = JSONValue.from(foundation: maskAny) {
            params["local.masks"] = maskJSON
        }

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

        return [
            "window_id": .string(windowID),
            "photo_path": activePhotoPath.map(JSONValue.string) ?? .null,
            "mode": .string(settings.isHDREditing ? "hdr" : "sdr"),
            "is_raw": .bool(isRaw),
            "units": .string("ui"),
            "parameters": .object(params),
        ]
    }

    /// Applies UI-scaled or protocol-scaled changes to `Adjustments` & `filmID`.
    public static func applyChanges(
        _ rawChanges: [String: Any],
        to settings: inout Adjustments,
        filmID: inout String,
        films: [Film],
        mode: String = "diff",
        units: String = "ui",
        asShotWB: WhiteBalance? = nil
    ) throws {
        if mode != "diff" && mode != "replace" && mode != "absolute" {
            throw AgentRpcError(code: .invalidParams, message: "Unsupported edit mode: \(mode)")
        }

        let isUI = (units != "protocol")
        let normalizedChanges: [String: Any]
        if isUI {
            normalizedChanges = sanitizeAndClampChanges(
                rawChanges,
                isHDREditing: settings.isHDREditing,
                allowLocalMasks: true
            ).mapValues(\.foundationObject)
        } else {
            normalizedChanges = convertProtocolToUI(rawChanges)
        }

        if mode == "replace" {
            let preservedProcessing = settings.processing
            let preservedRawDetail = settings.rawDetail
            let preservedHDR = settings.hdr
            let preservedX3f = settings.x3fMode
            let preservedAsShot = settings.asShotWhiteBalance ?? asShotWB
            let preservedRawNR = settings.supportsRawNoiseReduction
            var reset = Adjustments()
            reset.processing = preservedProcessing
            reset.rawDetail = preservedRawDetail
            reset.x3fMode = preservedX3f
            if preservedHDR != nil { reset.hdr = preservedHDR }
            reset.resolveWhiteBalance(preservedAsShot)
            reset.resolveRawNoiseReductionSupport(preservedRawNR)
            settings = reset
            filmID = ""
        }

        let hslChannels = ["red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta"]

        for (fieldID, val) in normalizedChanges {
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
                    if s == "camera" {
                        settings.whiteBalanceMode = .camera
                        if let wb = asShotWB ?? settings.asShotWhiteBalance {
                            settings.temperature = wb.temperature
                            settings.tint = wb.tint
                        } else {
                            settings.temperature = 6500.0
                            settings.tint = 0.0
                        }
                    } else if s == "temperature" {
                        if settings.whiteBalanceMode == .camera {
                            let cam = asShotWB ?? settings.asShotWhiteBalance
                            settings = settings.customWhiteBalance(
                                cameraTemperature: cam?.temperature ?? 6500.0,
                                cameraTint: cam?.tint ?? 0.0
                            )
                        }
                        settings.whiteBalanceMode = .custom
                    }
                }
            case "color.white_balance.temperature_kelvin":
                if let v = numericValue(val) {
                    let clamped = min(max(v, Adjustments.temperatureRange.lowerBound), Adjustments.temperatureRange.upperBound)
                    if settings.whiteBalanceMode == .camera {
                        let cam = asShotWB ?? settings.asShotWhiteBalance
                        settings = settings.customWhiteBalance(
                            cameraTemperature: cam?.temperature ?? 6500.0,
                            cameraTint: cam?.tint ?? 0.0
                        )
                    }
                    settings.temperature = clamped
                    settings.whiteBalanceMode = .custom
                }
            case "color.white_balance.tint":
                if let v = numericValue(val) {
                    let clamped = min(max(v, Adjustments.tintRange.lowerBound), Adjustments.tintRange.upperBound)
                    if settings.whiteBalanceMode == .camera && settings.masterRecipeID == nil {
                        let cam = asShotWB ?? settings.asShotWhiteBalance
                        settings = settings.customWhiteBalance(
                            cameraTemperature: cam?.temperature ?? 6500.0,
                            cameraTint: cam?.tint ?? 0.0
                        )
                    }
                    settings.tint = clamped
                }
            case "looks.strength":
                if let v = numericValue(val) {
                    settings.strength = min(max(v / 100.0, 0.0), 2.0)
                }
            case "looks.reference":
                if let obj = val as? [String: Any], let kind = obj["kind"] as? String {
                    let refID = obj["id"] as? String
                    switch kind {
                    case "neutral":
                        settings.masterRecipeID = nil
                        settings.lutID = nil
                        filmID = ""
                    case "recipe":
                        if let refID, MasterRecipe.recipe(for: refID) != nil {
                            settings.masterRecipeID = refID
                            settings.lutID = nil
                            filmID = ""
                        }
                    case "managed", "builtin", "recipe_lut":
                        if let refID {
                            if let matched = films.first(where: { $0.managedID == refID || "builtin:\($0.url.lastPathComponent)" == refID || $0.id == refID }) {
                                settings.masterRecipeID = nil
                                settings.lutID = matched.id
                                filmID = matched.id
                            }
                        }
                    default:
                        break
                    }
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
                if let b = boolValue(val) {
                    var bw = settings.bwMixerSettings
                    bw.enabled = b
                    settings.bwMixerSettings = bw
                }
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
            case "local.masks":
                if let decoded = decodeLocalMaskStack(val) {
                    settings.localMaskSettings = decoded
                }
            default:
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
    }

    private static func convertProtocolToUI(_ raw: [String: Any]) -> [String: Any] {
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
                out[k] = (num - 1.0) * 100.0
            default:
                out[k] = num
            }
        }
        return out
    }

    public static func sanitizeLocalMasksJSON(_ rawVal: Any) -> JSONValue? {
        guard let decoded = decodeLocalMaskStack(rawVal),
              let data = try? JSONEncoder().encode(decoded),
              let obj = try? JSONSerialization.jsonObject(with: data) else {
            return nil
        }
        return JSONValue.from(foundation: obj)
    }

    public static func decodeLocalMaskStack(_ rawVal: Any) -> LocalMaskStackSettings? {
        let obj: Any
        if let arr = rawVal as? [Any] {
            obj = ["layers": arr]
        } else {
            obj = rawVal
        }
        guard JSONSerialization.isValidJSONObject(obj),
              let data = try? JSONSerialization.data(withJSONObject: obj),
              let decoded = try? JSONDecoder().decode(LocalMaskStackSettings.self, from: data) else {
            return nil
        }
        let clamped = decoded.canonicalClamped()
        return clamped.isValid ? clamped : nil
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

// MARK: - Single-Source-of-Math B-S-H + Scopes Telemetry

public struct AgentSkinAnchorTelemetry: Equatable, Codable, Sendable {
    public var detected: Bool
    public var luma: Double
    public var hueDeg: Double
    public var inTargetWindow: Bool

    enum CodingKeys: String, CodingKey {
        case detected
        case luma
        case hueDeg = "hue_deg"
        case inTargetWindow = "in_target_window"
    }

    public init(detected: Bool, luma: Double = 0, hueDeg: Double = 0, inTargetWindow: Bool = true) {
        self.detected = detected
        self.luma = luma
        self.hueDeg = hueDeg
        self.inTargetWindow = inTargetWindow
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
    }

    public func toJSONObject() -> [String: JSONValue] {
        [
            "highlight_clip_pct": .number(highlightClipPct),
            "shadow_clip_pct": .number(shadowClipPct),
            "oversat_pct": .number(oversatPct),
            "luma_mean": .number(lumaMean),
            "dynamic_spread": .number(dynamicSpread),
            "mean_sat_pct": .number(meanSatPct),
            "p95_sat_pct": .number(p95SatPct),
            "cast_hint": .string(castHint),
            "skin_anchor": .object([
                "detected": .bool(skinAnchor.detected),
                "luma": .number(skinAnchor.luma),
                "hue_deg": .number(skinAnchor.hueDeg),
                "in_target_window": .bool(skinAnchor.inTargetWindow),
            ]),
            "histogram": .array(histogramBins.map { .number(Double($0)) }),
        ]
    }
}

public enum AgentBshAnalyzer {
    public static func analyze(
        cgImage: CGImage,
        histogram: [Int] = [],
        anchors: [(id: String, point: CGPoint, sample: InspectionColorSample?)] = []
    ) -> AgentScopesMetrics? {
        guard let buffer = ScopesPixelBuffer(cgImage: cgImage) else { return nil }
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

        let castHint: String
        switch diag.cast_hint {
        case SONY2FUJI_BSH_CAST_BALANCED: castHint = "balanced"
        case SONY2FUJI_BSH_CAST_WARM_YELLOW_AMBER: castHint = "warm_yellow_amber"
        case SONY2FUJI_BSH_CAST_COOL_BLUE: castHint = "cool_blue"
        case SONY2FUJI_BSH_CAST_GREEN: castHint = "green"
        case SONY2FUJI_BSH_CAST_MAGENTA: castHint = "magenta"
        default: castHint = "insufficient_neutrals"
        }

        // Skin anchor check: prefer explicit user probe falling in skin-tone hue range [10, 48] deg,
        // else derive from C B-S-H orange HSL channel statistics.
        var skinAnchor = AgentSkinAnchorTelemetry(detected: false, luma: 0, hueDeg: 0, inTargetWindow: true)
        if let skinSample = anchors.compactMap(\.sample).first(where: {
            (10.0...48.0).contains($0.hueDeg) && (12.0...68.0).contains($0.saturationPct) && $0.brightnessPct >= 25.0
        }) {
            let inWindow = (0.35...0.78).contains(skinSample.luminance) && (16.0...38.0).contains(skinSample.hueDeg)
            skinAnchor = AgentSkinAnchorTelemetry(
                detected: true,
                luma: (skinSample.luminance * 1000).rounded() / 1000,
                hueDeg: (skinSample.hueDeg * 10).rounded() / 10,
                inTargetWindow: inWindow
            )
        } else {
            let orange = diag.hsl_channels.1
            if orange.active != 0 && orange.coverage_pct >= 2.0 && (12.0...45.0).contains(Double(orange.mean_hue_deg)) {
                let luma = Double(orange.mean_brightness_pct) / 100.0
                let hue = Double(orange.mean_hue_deg)
                let inWindow = (0.35...0.78).contains(luma) && (16.0...38.0).contains(hue)
                skinAnchor = AgentSkinAnchorTelemetry(
                    detected: true,
                    luma: (luma * 1000).rounded() / 1000,
                    hueDeg: (hue * 10).rounded() / 10,
                    inTargetWindow: inWindow
                )
            }
        }

        return AgentScopesMetrics(
            highlightClipPct: Double(diag.channel_clip_high_any_pct),
            shadowClipPct: Double(diag.shadow_crush_pct),
            oversatPct: Double(diag.melting_saturation_pct),
            lumaMean: Double(diag.mean_luma_0_1),
            dynamicSpread: Double(diag.dynamic_spread_p95_minus_p05),
            meanSatPct: Double(diag.mean_s_pct),
            p95SatPct: Double(diag.p95_s_pct),
            castHint: castHint,
            skinAnchor: skinAnchor,
            histogramBins: histogram
        )
    }
}
