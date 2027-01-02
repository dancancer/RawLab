import Foundation
import RawLabKit

extension AgentV25AdvancedMapper {
    public static let curveBatchFieldIDs: Set<String> = [
        "light.s_curve", "light.curve", "light.curve.apply_to_luminosity", "light.curve.parametric",
    ]

    private static let allowedLightCurveKeys: Set<String> = [
        "mode", "points", "channels", "apply_to_luminosity", "parametric", "algorithm", "refine_saturation",
    ]

    private static let allowedParametricKeys: Set<String> = [
        "highlights", "lights", "darks", "shadows",
        "split_shadow", "split_midtone", "split_highlight", "algorithm",
    ]

    private struct ParsedWholeLightCurve {
        var curve: ToneCurveSettings
        var explicitRefineSat: Double?
        var nestedApplyLum: Bool?
    }

    private struct ValidatedCurveHeader {
        let explicitAlgo: ToneCurveAlgorithm?
        let resolvedAlgo: ToneCurveAlgorithm
        let validSCurve: Double?
    }

    private static func validateAndResolveCurveHeader(
        canonicalRaw: [String: Any],
        normalizedChanges: [String: Any],
        beforeCurve: ToneCurveSettings,
        beforeLegacySCurve: Double,
        isHDR: Bool
    ) throws -> ValidatedCurveHeader {
        let curveDict = canonicalRaw["light.curve"] as? [String: Any]
        let paramDict = canonicalRaw["light.curve.parametric"] as? [String: Any]
        var curveExplicitAlgo: ToneCurveAlgorithm? = nil
        if let rawAlg = curveDict?["algorithm"] {
            guard let s = rawAlg as? String, let parsed = ToneCurveAlgorithm(rawValue: s) else {
                throw AgentRpcError(code: .invalidParams, message: "Invalid light.curve.algorithm")
            }
            curveExplicitAlgo = parsed
        }
        var paramExplicitAlgo: ToneCurveAlgorithm? = nil
        if let rawPAlg = paramDict?["algorithm"] {
            guard let s = rawPAlg as? String, let parsed = ToneCurveAlgorithm(rawValue: s) else {
                throw AgentRpcError(code: .invalidParams, message: "Invalid light.curve.parametric.algorithm")
            }
            paramExplicitAlgo = parsed
        }
        if let cAlg = curveExplicitAlgo, let pAlg = paramExplicitAlgo, cAlg != pAlg {
            throw AgentRpcError(code: .invalidParams, message: "Conflicting algorithm between light.curve and light.curve.parametric")
        }
        let explicitAlgo = curveExplicitAlgo ?? paramExplicitAlgo
        let hasRefineSatKey = curveDict?["refine_saturation"] != nil && !(curveDict?["refine_saturation"] is NSNull)
        if isHDR && (explicitAlgo == .huePreserving || hasRefineSatKey) {
            throw AgentRpcError(code: .invalidParams, message: "HDR tone curve does not support hue_preserving or refine_saturation")
        }
        var validSCurve: Double? = nil
        if let rawS = normalizedChanges["light.s_curve"], let sPct = AgentV25ParameterMapper.numericValue(rawS) {
            validSCurve = min(max(sPct / 100.0, -1.0), 1.0)
        }
        let wasBlockDefault = !isHDR && beforeCurve.isBlockDefault(legacySCurve: beforeLegacySCurve)
        let resolvedAlgo: ToneCurveAlgorithm
        if let explicitAlgo {
            resolvedAlgo = explicitAlgo
        } else if wasBlockDefault, let sVal = validSCurve, abs(sVal) > 1e-12 {
            resolvedAlgo = .perChannel
        } else {
            resolvedAlgo = ToneCurveSettings.resolveAlgorithmForInteraction(
                before: beforeCurve, legacySCurve: beforeLegacySCurve, isHDR: isHDR
            )
        }
        let prelimNestedLum = curveDict?["apply_to_luminosity"].flatMap(AgentV25ParameterMapper.boolValue)
        let prelimTopLum = canonicalRaw["light.curve.apply_to_luminosity"].flatMap(AgentV25ParameterMapper.boolValue)
        let prelimRequestedLum = prelimTopLum ?? prelimNestedLum
        if resolvedAlgo == .perChannel && hasRefineSatKey {
            throw AgentRpcError(code: .invalidParams, message: "refine_saturation is not allowed when algorithm is per_channel")
        }
        if resolvedAlgo == .huePreserving, let sVal = validSCurve, abs(sVal) > 1e-12 {
            throw AgentRpcError(code: .invalidParams, message: "light.s_curve must be 0 when algorithm is hue_preserving")
        }
        if resolvedAlgo == .huePreserving && prelimRequestedLum == true {
            if hasRefineSatKey {
                throw AgentRpcError(code: .invalidParams, message: "tone_curve cannot combine apply_to_luminosity=true with refine_saturation")
            }
            if explicitAlgo != nil {
                throw AgentRpcError(code: .invalidParams, message: "apply_to_luminosity cannot be true when algorithm is hue_preserving")
            }
        }
        return ValidatedCurveHeader(explicitAlgo: explicitAlgo, resolvedAlgo: resolvedAlgo, validSCurve: validSCurve)
    }

    /// 统一处理曲线相关字段：
    /// - 自相矛盾的算法组合（两处 algorithm 冲突、HDR 带新曲线字段、hue_preserving 配明度或非零 s_curve、per_channel 配 refine_saturation）抛错；
    /// - 格式损坏的单项曲线字段（点越界、顺序错、缺键、类型错）仅记入 `leftOut` 跳过，不作废同请求的其他调整；
    /// - `light.curve` 为整块替换（未写子项回默认），单独的 `light.curve.parametric` / `light.curve.apply_to_luminosity` 只改各自子项。
    public static func applyCurveBatch(
        from rawInputChanges: [String: Any],
        normalizedChanges: [String: Any],
        to settings: inout Adjustments,
        leftOut: inout [String],
        notes: inout [String]
    ) throws {
        var canonicalRaw: [String: Any] = [:]
        for (k, v) in rawInputChanges {
            canonicalRaw[resolveCanonicalFieldID(k)] = v
        }
        let touched = curveBatchFieldIDs.contains { normalizedChanges[$0] != nil || canonicalRaw[$0] != nil }
        guard touched else { return }

        let isHDR = settings.isHDREditing
        let beforeCurve = settings.editingCurveSettings
        let beforeLegacySCurve = isHDR ? ((settings.hdr?.toneSettings.curveStrength ?? 0) / 100.0) : settings.toneCurve
        func resolveHeader() throws -> ValidatedCurveHeader {
            try validateAndResolveCurveHeader(
                canonicalRaw: canonicalRaw,
                normalizedChanges: normalizedChanges,
                beforeCurve: beforeCurve,
                beforeLegacySCurve: beforeLegacySCurve,
                isHDR: isHDR
            )
        }
        var header = try resolveHeader()

        // 坏字段整项跳过时，里面写的算法也一起作废，不能再影响同请求的其他项和照片原有的曲线。
        var validStandaloneParam: ToneCurveParametric? = nil
        if let rawParamVal = canonicalRaw["light.curve.parametric"] {
            if let pDict = rawParamVal as? [String: Any],
               Set(pDict.keys).isSubset(of: allowedParametricKeys),
               let p = parseParametricCurve(pDict) {
                validStandaloneParam = p.parametric
            } else {
                leftOut.append("light.curve.parametric")
                canonicalRaw["light.curve.parametric"] = nil
                header = try resolveHeader()
            }
        }

        var validWholeCurve: ParsedWholeLightCurve? = nil
        if let rawCurveVal = canonicalRaw["light.curve"] {
            if let parsed = parseWholeLightCurve(rawCurveVal, algorithm: header.resolvedAlgo) {
                validWholeCurve = parsed
            } else {
                leftOut.append("light.curve")
                canonicalRaw["light.curve"] = nil
                header = try resolveHeader()
            }
        }
        let explicitAlgo = header.explicitAlgo
        let resolvedAlgo = header.resolvedAlgo
        let validSCurve = header.validSCurve

        var validStandaloneLum: Bool? = nil
        if let rawTopLum = canonicalRaw["light.curve.apply_to_luminosity"] {
            if let b = AgentV25ParameterMapper.boolValue(rawTopLum) {
                validStandaloneLum = b
            } else {
                leftOut.append("light.curve.apply_to_luminosity")
            }
        }

        let appliedAny = (validWholeCurve != nil) || (validStandaloneParam != nil) || (validStandaloneLum != nil) || (validSCurve != nil)
        guard appliedAny else { return }

        var nextSCurve = validSCurve ?? beforeLegacySCurve
        var nextCurve: ToneCurveSettings
        var didConvertApplyLum = false

        if let whole = validWholeCurve {
            nextCurve = whole.curve
            if whole.curve.master.mode == .custom {
                nextSCurve = 0
            }
            let reqLum = validStandaloneLum ?? whole.nestedApplyLum
            var effLum = reqLum ?? false
            var effRS = whole.explicitRefineSat ?? ToneCurveSettings.defaultRefineSaturation
            if explicitAlgo == nil && resolvedAlgo == .huePreserving && reqLum == true {
                effLum = false
                effRS = 0.0
                didConvertApplyLum = true
            } else if resolvedAlgo == .perChannel {
                effRS = ToneCurveSettings.defaultRefineSaturation
            } else {
                effLum = false
            }
            nextCurve.applyToLuminosity = effLum
            nextCurve.refineSaturation = effRS
        } else {
            nextCurve = beforeCurve
            var effLum = validStandaloneLum ?? beforeCurve.applyToLuminosity
            var effRS = (resolvedAlgo == .huePreserving) ? beforeCurve.refineSaturation : ToneCurveSettings.defaultRefineSaturation
            if explicitAlgo == nil && resolvedAlgo == .huePreserving && validStandaloneLum == true {
                effLum = false
                effRS = 0.0
                didConvertApplyLum = true
            } else if resolvedAlgo == .huePreserving {
                effLum = false
            }
            nextCurve.applyToLuminosity = effLum
            nextCurve.refineSaturation = effRS
        }

        if let standaloneParam = validStandaloneParam {
            nextCurve.parametric = standaloneParam
        }
        if resolvedAlgo == .huePreserving {
            nextSCurve = 0
        }
        nextCurve.algorithm = resolvedAlgo
        let normalizedCurve = nextCurve.normalized(legacySCurve: nextSCurve)
        guard normalizedCurve.isValid else {
            leftOut.append("light.curve")
            return
        }

        if isHDR {
            settings.hdr?.toneSettings.curveStrength = nextSCurve * 100.0
            settings.hdr?.toneSettings.curve = normalizedCurve
        } else {
            settings.toneCurve = nextSCurve
            settings.curveSettings = normalizedCurve
            if didConvertApplyLum && normalizedCurve.usesHuePreserving {
                notes.append(luminosityConvertedNote)
            }
        }
    }

    private static func parseWholeLightCurve(_ raw: Any, algorithm: ToneCurveAlgorithm) -> ParsedWholeLightCurve? {
        guard let d = raw as? [String: Any],
              Set(d.keys).isSubset(of: allowedLightCurveKeys),
              let rawMode = d["mode"],
              let rawPoints = d["points"],
              let master = parseShapeDictOptional(["mode": rawMode, "points": rawPoints], algorithm: algorithm) else {
            return nil
        }
        var curve = ToneCurveSettings()
        curve.master = master
        if let chRaw = d["channels"], !(chRaw is NSNull) {
            guard let chDict = chRaw as? [String: Any],
                  Set(chDict.keys).isSubset(of: ["red", "green", "blue"]) else {
                return nil
            }
            var channels = ToneCurveChannels()
            if let r = chDict["red"], !(r is NSNull) {
                guard let parsed = parseShapeDictOptional(r, algorithm: algorithm) else { return nil }
                channels.red = parsed
            }
            if let g = chDict["green"], !(g is NSNull) {
                guard let parsed = parseShapeDictOptional(g, algorithm: algorithm) else { return nil }
                channels.green = parsed
            }
            if let b = chDict["blue"], !(b is NSNull) {
                guard let parsed = parseShapeDictOptional(b, algorithm: algorithm) else { return nil }
                channels.blue = parsed
            }
            curve.channels = channels
        }
        if let nestedParam = d["parametric"], !(nestedParam is NSNull) {
            guard let npDict = nestedParam as? [String: Any],
                  Set(npDict.keys).isSubset(of: allowedParametricKeys),
                  let p = parseParametricCurve(npDict) else {
                return nil
            }
            curve.parametric = p.parametric
        }
        var explicitRefineSat: Double? = nil
        if let rawRS = d["refine_saturation"], !(rawRS is NSNull) {
            guard !AgentV25ParameterMapper.isNonFiniteInput(rawRS),
                  let rs = AgentV25ParameterMapper.numericValue(rawRS),
                  rs.isFinite,
                  ToneCurveSettings.refineSaturationRange.contains(rs) else {
                return nil
            }
            explicitRefineSat = rs == 0 ? 0 : rs
        }
        var nestedApplyLum: Bool? = nil
        if let rawNL = d["apply_to_luminosity"], !(rawNL is NSNull) {
            guard let b = AgentV25ParameterMapper.boolValue(rawNL) else { return nil }
            nestedApplyLum = b
        }
        return ParsedWholeLightCurve(curve: curve, explicitRefineSat: explicitRefineSat, nestedApplyLum: nestedApplyLum)
    }

    private static func parseShapeDictOptional(_ raw: Any, algorithm: ToneCurveAlgorithm) -> ToneCurveShape? {
        guard let d = raw as? [String: Any],
              Set(d.keys) == ["mode", "points"],
              let modeStr = d["mode"] as? String,
              let mode = ToneCurveMode(rawValue: modeStr),
              let rawPts = d["points"] as? [Any] else {
            return nil
        }
        var points: [ToneCurvePoint] = []
        points.reserveCapacity(rawPts.count)
        for item in rawPts {
            guard let pair = item as? [Any], pair.count == 2,
                  !AgentV25ParameterMapper.isNonFiniteInput(pair[0]),
                  !AgentV25ParameterMapper.isNonFiniteInput(pair[1]),
                  let x = AgentV25ParameterMapper.numericValue(pair[0]),
                  let y = AgentV25ParameterMapper.numericValue(pair[1]) else {
                return nil
            }
            points.append(ToneCurvePoint(x: x, y: y))
        }
        let shape = ToneCurveShape(mode: mode, points: points)
        return shape.isValid(algorithm: algorithm) ? shape : nil
    }
}
