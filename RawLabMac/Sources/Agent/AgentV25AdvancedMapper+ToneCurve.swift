import Foundation
import RawLabKit

extension AgentV25AdvancedMapper {
    public static let curveBatchFieldIDs: Set<String> = [
        "light.s_curve", "light.curve", "light.curve.apply_to_luminosity", "light.curve.parametric",
    ]

    private struct ResolvedAgentCurveOptions {
        let algorithm: ToneCurveAlgorithm
        let applyLuminosity: Bool
        let refineSaturation: Double
        let nextSCurve: Double
        let convertedApplyLum: Bool
    }

    private static func resolveAgentCurveOptions(
        curveDict: [String: Any]?,
        paramDict: [String: Any]?,
        canonicalRaw: [String: Any],
        normalizedChanges: [String: Any],
        beforeCurve: ToneCurveSettings,
        beforeLegacySCurve: Double,
        isHDR: Bool
    ) throws -> ResolvedAgentCurveOptions {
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
        if isHDR && (explicitAlgo == .huePreserving || curveDict?["refine_saturation"] != nil) {
            throw AgentRpcError(code: .invalidParams, message: "HDR tone curve does not support hue_preserving or refine_saturation")
        }

        let wasBlockDefault = !isHDR && beforeCurve.isBlockDefault(legacySCurve: beforeLegacySCurve)
        var nextSCurve = beforeLegacySCurve
        let hasExplicitSCurve = normalizedChanges["light.s_curve"] != nil || canonicalRaw["light.s_curve"] != nil
        if let rawS = normalizedChanges["light.s_curve"], let sPct = AgentV25ParameterMapper.numericValue(rawS) {
            nextSCurve = min(max(sPct / 100.0, -1.0), 1.0)
        }

        let resolvedAlgo: ToneCurveAlgorithm
        if let explicitAlgo {
            resolvedAlgo = explicitAlgo
        } else if wasBlockDefault && hasExplicitSCurve && abs(nextSCurve) > 1e-12 {
            resolvedAlgo = .perChannel
        } else {
            resolvedAlgo = ToneCurveSettings.resolveAlgorithmForInteraction(
                before: beforeCurve,
                legacySCurve: beforeLegacySCurve,
                isHDR: isHDR
            )
        }

        var explicitRefineSat: Double? = nil
        if let rawRS = curveDict?["refine_saturation"] {
            guard !AgentV25ParameterMapper.isNonFiniteInput(rawRS),
                  let rs = AgentV25ParameterMapper.numericValue(rawRS),
                  rs.isFinite,
                  ToneCurveSettings.refineSaturationRange.contains(rs) else {
                throw AgentRpcError(code: .invalidParams, message: "light.curve.refine_saturation must be in [0, 100]")
            }
            explicitRefineSat = rs == 0 ? 0 : rs
        }

        var requestedApplyLum: Bool? = nil
        if let rawNestedLum = curveDict?["apply_to_luminosity"] {
            guard let b = AgentV25ParameterMapper.boolValue(rawNestedLum) else {
                throw AgentRpcError(code: .invalidParams, message: "light.curve.apply_to_luminosity must be boolean")
            }
            requestedApplyLum = b
        }
        if let rawTopLum = normalizedChanges["light.curve.apply_to_luminosity"] ?? canonicalRaw["light.curve.apply_to_luminosity"] {
            guard let b = AgentV25ParameterMapper.boolValue(rawTopLum) else {
                throw AgentRpcError(code: .invalidParams, message: "light.curve.apply_to_luminosity must be boolean")
            }
            requestedApplyLum = b
        }

        var didConvertApplyLum = false
        var effectiveApplyLum = requestedApplyLum ?? beforeCurve.applyToLuminosity
        var effectiveRefineSat = explicitRefineSat ?? (resolvedAlgo == .huePreserving ? beforeCurve.refineSaturation : ToneCurveSettings.defaultRefineSaturation)

        if explicitAlgo == nil && resolvedAlgo == .huePreserving && requestedApplyLum == true {
            if explicitRefineSat != nil {
                throw AgentRpcError(code: .invalidParams, message: "tone_curve cannot combine apply_to_luminosity=true with refine_saturation")
            }
            effectiveApplyLum = false
            effectiveRefineSat = 0.0
            didConvertApplyLum = true
        } else if resolvedAlgo == .perChannel {
            if explicitRefineSat != nil {
                throw AgentRpcError(code: .invalidParams, message: "refine_saturation is not allowed when algorithm is per_channel")
            }
            effectiveRefineSat = ToneCurveSettings.defaultRefineSaturation
        } else {
            if requestedApplyLum == true {
                throw AgentRpcError(code: .invalidParams, message: "apply_to_luminosity cannot be true when algorithm is hue_preserving")
            }
            effectiveApplyLum = false
        }

        if resolvedAlgo == .huePreserving {
            if hasExplicitSCurve && abs(nextSCurve) > 1e-12 {
                throw AgentRpcError(code: .invalidParams, message: "light.s_curve must be 0 when algorithm is hue_preserving")
            }
            nextSCurve = 0
        }

        return ResolvedAgentCurveOptions(
            algorithm: resolvedAlgo,
            applyLuminosity: effectiveApplyLum,
            refineSaturation: effectiveRefineSat,
            nextSCurve: nextSCurve,
            convertedApplyLum: didConvertApplyLum
        )
    }

    /// 统一处理曲线相关字段：按共用判断函数决定未写 `algorithm` 时的算法，处理新曲线明度转换说明并校验非法组合。
    public static func applyCurveBatch(
        from rawInputChanges: [String: Any],
        normalizedChanges: [String: Any],
        to settings: inout Adjustments,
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
        let curveDict = (canonicalRaw["light.curve"] as? [String: Any]) ?? (normalizedChanges["light.curve"] as? [String: Any])
        if canonicalRaw["light.curve"] != nil && curveDict == nil {
            throw AgentRpcError(code: .invalidParams, message: "light.curve must be an object")
        }
        let paramDict = (canonicalRaw["light.curve.parametric"] as? [String: Any]) ?? (normalizedChanges["light.curve.parametric"] as? [String: Any])
        if canonicalRaw["light.curve.parametric"] != nil && paramDict == nil {
            throw AgentRpcError(code: .invalidParams, message: "light.curve.parametric must be an object")
        }

        let opts = try resolveAgentCurveOptions(
            curveDict: curveDict,
            paramDict: paramDict,
            canonicalRaw: canonicalRaw,
            normalizedChanges: normalizedChanges,
            beforeCurve: beforeCurve,
            beforeLegacySCurve: beforeLegacySCurve,
            isHDR: isHDR
        )

        var nextCurve = beforeCurve
        var nextSCurve = opts.nextSCurve
        if let curveDict {
            let allowedKeys: Set<String> = [
                "mode", "points", "channels", "apply_to_luminosity", "parametric", "algorithm", "refine_saturation",
            ]
            guard Set(curveDict.keys).isSubset(of: allowedKeys) else {
                throw AgentRpcError(code: .invalidParams, message: "light.curve contains unexpected keys")
            }
            let master = try parseShapeDict(
                ["mode": curveDict["mode"] ?? "legacy", "points": curveDict["points"] ?? [Any]()],
                algorithm: opts.algorithm,
                field: "light.curve"
            )
            nextCurve.master = master
            if master.mode == .custom { nextSCurve = 0 }
            if let chRaw = curveDict["channels"], !(chRaw is NSNull) {
                guard let chDict = chRaw as? [String: Any],
                      Set(chDict.keys).isSubset(of: ["red", "green", "blue"]) else {
                    throw AgentRpcError(code: .invalidParams, message: "Invalid light.curve.channels")
                }
                var channels = ToneCurveChannels()
                if let r = chDict["red"] { channels.red = try parseShapeDict(r, algorithm: opts.algorithm, field: "light.curve.channels.red") }
                if let g = chDict["green"] { channels.green = try parseShapeDict(g, algorithm: opts.algorithm, field: "light.curve.channels.green") }
                if let b = chDict["blue"] { channels.blue = try parseShapeDict(b, algorithm: opts.algorithm, field: "light.curve.channels.blue") }
                nextCurve.channels = channels
            } else {
                nextCurve.channels = ToneCurveChannels()
            }
            if let nestedParam = curveDict["parametric"], !(nestedParam is NSNull) {
                guard let p = parseParametricCurve(nestedParam) else {
                    throw AgentRpcError(code: .invalidParams, message: "Invalid light.curve.parametric")
                }
                nextCurve.parametric = p.parametric
            }
        }

        if let paramDict {
            let allowedParamKeys: Set<String> = [
                "highlights", "lights", "darks", "shadows",
                "split_shadow", "split_midtone", "split_highlight", "algorithm",
            ]
            guard Set(paramDict.keys).isSubset(of: allowedParamKeys),
                  let p = parseParametricCurve(paramDict) else {
                throw AgentRpcError(code: .invalidParams, message: "Invalid light.curve.parametric")
            }
            nextCurve.parametric = p.parametric
        }

        nextCurve.algorithm = opts.algorithm
        nextCurve.applyToLuminosity = opts.applyLuminosity
        nextCurve.refineSaturation = opts.refineSaturation
        let normalizedCurve = nextCurve.normalized(legacySCurve: nextSCurve)
        guard normalizedCurve.isValid else {
            throw AgentRpcError(code: .invalidParams, message: "Invalid tone curve configuration")
        }

        if isHDR {
            settings.hdr?.toneSettings.curveStrength = nextSCurve * 100.0
            settings.hdr?.toneSettings.curve = normalizedCurve
        } else {
            settings.toneCurve = nextSCurve
            settings.curveSettings = normalizedCurve
            if opts.convertedApplyLum && normalizedCurve.usesHuePreserving {
                notes.append(luminosityConvertedNote)
            }
        }
    }

    private static func parseShapeDict(_ raw: Any, algorithm: ToneCurveAlgorithm, field: String) throws -> ToneCurveShape {
        guard let d = raw as? [String: Any],
              Set(d.keys) == ["mode", "points"],
              let modeStr = d["mode"] as? String,
              let mode = ToneCurveMode(rawValue: modeStr),
              let rawPts = d["points"] as? [Any] else {
            throw AgentRpcError(code: .invalidParams, message: "Invalid \(field)")
        }
        var points: [ToneCurvePoint] = []
        points.reserveCapacity(rawPts.count)
        for item in rawPts {
            guard let pair = item as? [Any], pair.count == 2,
                  !AgentV25ParameterMapper.isNonFiniteInput(pair[0]),
                  !AgentV25ParameterMapper.isNonFiniteInput(pair[1]),
                  let x = AgentV25ParameterMapper.numericValue(pair[0]),
                  let y = AgentV25ParameterMapper.numericValue(pair[1]) else {
                throw AgentRpcError(code: .invalidParams, message: "Invalid point in \(field)")
            }
            points.append(ToneCurvePoint(x: x, y: y))
        }
        let shape = ToneCurveShape(mode: mode, points: points)
        guard shape.isValid(algorithm: algorithm) else {
            throw AgentRpcError(code: .invalidParams, message: "Curve points out of bounds or invalid ordering in \(field)")
        }
        return shape
    }
}
