import Foundation

extension AdjustmentTransfer {
    static let toneCurveTransferFields: Set<Field> = [
        .sCurve, .curve, .curveApplyToLuminosity, .curveParametric
    ]

    struct SDRCurvePrepass {
        let touched: Bool
        let replacedBlock: Bool
        let emitNotice: Bool
        let resolvedAlgorithm: ToneCurveAlgorithm
    }

    static func isModifiedSDRCurveField(_ field: Field, value: Value?) -> Bool {
        switch field {
        case .curve:
            guard let curve = value?.curve else { return false }
            return !curve.master.isDefault || !curve.channels.isDefault ||
                abs(curve.refineSaturation - ToneCurveSettings.defaultRefineSaturation) > 1e-12
        case .curveParametric:
            guard let param = value?.parametricCurve else { return false }
            return !param.isDefault
        default:
            return false
        }
    }

    static func isTransferCurveSubsetActive(_ values: [String: Value]) -> Bool {
        if let s = values[Field.sCurve.rawValue]?.number, abs(s) > 1e-12 {
            return true
        }
        if values[Field.curveApplyToLuminosity.rawValue]?.boolean == true {
            return true
        }
        if let c = values[Field.curve.rawValue]?.curve, (!c.master.isDefault || !c.channels.isDefault) {
            return true
        }
        if let p = values[Field.curveParametric.rawValue]?.parametricCurve, !p.isDefault {
            return true
        }
        return false
    }

    static func effectiveTransferCurveAlgorithm(_ values: [String: Value]) -> ToneCurveAlgorithm {
        if values[Field.curve.rawValue]?.transferCurveAlgorithm == .huePreserving ||
            values[Field.curveParametric.rawValue]?.transferCurveAlgorithm == .huePreserving {
            return .huePreserving
        }
        return .perChannel
    }

    /// 规范化捕获出的曲线字段：未改动曲线时剥离新字段，使用保持色相算法时保证选中字段算法标记一致。
    static func normalizeCapturedCurveValues(
        _ selectedValues: inout [String: Value],
        sourceAlgorithm: ToneCurveAlgorithm
    ) {
        let touchesCurve = toneCurveTransferFields.contains { selectedValues[$0.rawValue] != nil }
        guard touchesCurve else { return }
        let hasRefineSatMod = (selectedValues[Field.curve.rawValue]?.curve).map {
            abs($0.refineSaturation - ToneCurveSettings.defaultRefineSaturation) > 1e-12
        } ?? false
        if (!isTransferCurveSubsetActive(selectedValues) && !hasRefineSatMod) || sourceAlgorithm != .huePreserving {
            stripCurveAlgorithmMetadata(&selectedValues)
            return
        }
        if var cObj = selectedValues[Field.curve.rawValue]?.object {
            cObj["algorithm"] = .string(ToneCurveAlgorithm.huePreserving.rawValue)
            if let rs = cObj["refine_saturation"]?.number,
               abs(rs - ToneCurveSettings.defaultRefineSaturation) <= 1e-12 {
                cObj.removeValue(forKey: "refine_saturation")
            }
            selectedValues[Field.curve.rawValue] = .object(cObj)
        }
        if var pObj = selectedValues[Field.curveParametric.rawValue]?.object {
            pObj["algorithm"] = .string(ToneCurveAlgorithm.huePreserving.rawValue)
            selectedValues[Field.curveParametric.rawValue] = .object(pObj)
        }
    }

    private static func stripCurveAlgorithmMetadata(_ values: inout [String: Value]) {
        if var cObj = values[Field.curve.rawValue]?.object {
            cObj.removeValue(forKey: "algorithm")
            cObj.removeValue(forKey: "refine_saturation")
            values[Field.curve.rawValue] = .object(cObj)
        }
        if var pObj = values[Field.curveParametric.rawValue]?.object {
            pObj.removeValue(forKey: "algorithm")
            values[Field.curveParametric.rawValue] = .object(pObj)
        }
    }

    /// 复制粘贴/套用预设前检查目标与来源曲线算法是否冲突；两边皆有有效曲线且算法不同时整块重置并给出提示。
    static func resolveSDRCurvePrepass(
        payload: AdjustmentTransferPayload,
        target: Adjustments
    ) -> SDRCurvePrepass {
        let cleanTarget = target.curveSettings.normalized(legacySCurve: target.toneCurve)
        let dstActive = !cleanTarget.isBlockDefault(legacySCurve: target.toneCurve)
        let dstAlgo: ToneCurveAlgorithm = dstActive ? cleanTarget.algorithm : .perChannel
        let touched = !payload.fields.isDisjoint(with: toneCurveTransferFields)
        guard touched else {
            return SDRCurvePrepass(touched: false, replacedBlock: false, emitNotice: false, resolvedAlgorithm: dstAlgo)
        }
        let srcActive = isTransferCurveSubsetActive(payload.values)
        let srcAlgo = effectiveTransferCurveAlgorithm(payload.values)
        let resolved = srcActive ? srcAlgo : dstAlgo
        let replaced = dstActive && srcActive && srcAlgo != dstAlgo
        return SDRCurvePrepass(
            touched: true,
            replacedBlock: replaced,
            emitNotice: replaced,
            resolvedAlgorithm: resolved
        )
    }

    static func applyPreparedSDRCurve(
        payload: AdjustmentTransferPayload,
        refinements: [Field: Value],
        prepass: SDRCurvePrepass,
        to resultSettings: inout Adjustments
    ) {
        var nextCurve = resultSettings.curveSettings
        if let c = refinements[.curve]?.curve {
            nextCurve.master = c.master
            nextCurve.channels = c.channels
            nextCurve.refineSaturation = c.refineSaturation
        }
        if let lum = payload[.curveApplyToLuminosity]?.boolean {
            nextCurve.applyToLuminosity = lum
        }
        if let p = refinements[.curveParametric]?.parametricCurve {
            nextCurve.parametric = p
        }
        if prepass.touched {
            nextCurve.algorithm = prepass.resolvedAlgorithm
            if prepass.resolvedAlgorithm == .huePreserving {
                resultSettings.toneCurve = 0
                nextCurve.applyToLuminosity = false
            } else {
                nextCurve.refineSaturation = ToneCurveSettings.defaultRefineSaturation
            }
        }
        resultSettings.curveSettings = nextCurve.normalized(legacySCurve: resultSettings.toneCurve)
    }
}
