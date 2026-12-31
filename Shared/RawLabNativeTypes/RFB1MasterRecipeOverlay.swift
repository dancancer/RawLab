import Foundation
import RawLabKit

public struct RFB1MasterRecipeOverlay: Equatable {
    public var stacksBase: Bool
    public var exposureDeltaEv: Float
    public var highlightsDelta: Float
    public var shadowsDelta: Float
    public var tintDelta: Float

    public init(
        stacksBase: Bool = false,
        exposureDeltaEv: Float = 0,
        highlightsDelta: Float = 0,
        shadowsDelta: Float = 0,
        tintDelta: Float = 0
    ) {
        self.stacksBase = stacksBase
        self.exposureDeltaEv = norm0(exposureDeltaEv)
        self.highlightsDelta = norm0(highlightsDelta)
        self.shadowsDelta = norm0(shadowsDelta)
        self.tintDelta = norm0(tintDelta)
    }

    public var isNonDefault: Bool {
        stacksBase || exposureDeltaEv != 0 || highlightsDelta != 0 || shadowsDelta != 0 || tintDelta != 0
    }
}

private func norm0(_ v: Float) -> Float { v == 0 ? 0 : v }

internal enum RFB1MasterRecipeCodec {
    struct ResolvedSDR {
        let active: Bool
        let strength: Float
        let customWb: Bool
        let tempKelvin: Float
        let tint: Float
        let overlay: RFB1MasterRecipeOverlay
        let wbMode: RFB1WhiteBalanceMode
        let wbTemp: Float
        let wbTint: Float
    }

    static func resolveSDR(
        _ settings: Adjustments,
        state: CanonicalEditRecipe.State,
        resolved: ResolvedRenderValues,
        isRaster: Bool
    ) throws -> ResolvedSDR {
        let isV6 = settings.hasActiveRecipeOverlay
        let ov = isV6 ? settings.recipeOverlay : nil
        if let ov, !ov.isValid { throw RFB1ParamEncoderError.invalidWhiteBalance }
        let overlayPayload = ov.map {
            RFB1MasterRecipeOverlay(
                stacksBase: true,
                exposureDeltaEv: Float($0.exposure),
                highlightsDelta: Float($0.highlights),
                shadowsDelta: Float($0.shadows),
                tintDelta: Float($0.tint)
            )
        } ?? RFB1MasterRecipeOverlay()

        let hasMaster = isV6 || (!isRaster && settings.masterRecipe != nil)
        let customWB = !isRaster && !settings.usesAsShotWhiteBalance
        let effectiveMasterTemp: Double = customWB ? settings.temperature : 6500
        let effectiveMasterTint: Double
        if isV6 {
            effectiveMasterTint = customWB ? settings.tint : 0
        } else {
            effectiveMasterTint = (!customWB && settings.clampedLUTStrength == 0) ? 0 : settings.tint
        }

        let wbMode: RFB1WhiteBalanceMode
        var wbTemp: Float = 6500
        var wbTint: Float = 0
        if isRaster {
            let rasterRel = state.relativeTemperature != 6500 || state.relativeTint != 0
            if rasterRel {
                guard state.relativeTemperature.isFinite, (2000...50000).contains(state.relativeTemperature),
                      state.relativeTint.isFinite, (-150...150).contains(state.relativeTint) else {
                    throw RFB1ParamEncoderError.invalidWhiteBalance
                }
                wbMode = .relative
                wbTemp = norm0(Float(state.relativeTemperature))
                wbTint = norm0(Float(state.relativeTint))
            } else {
                wbMode = .camera
            }
        } else if hasMaster {
            guard effectiveMasterTemp.isFinite, (2000...50000).contains(effectiveMasterTemp),
                  effectiveMasterTint.isFinite, (-150...150).contains(effectiveMasterTint) else {
                throw RFB1ParamEncoderError.invalidWhiteBalance
            }
            wbMode = customWB ? .temperature : .camera
            wbTemp = customWB ? norm0(Float(effectiveMasterTemp)) : 6500
            wbTint = customWB ? norm0(Float(effectiveMasterTint)) : 0
        } else if resolved.usesTemperatureWB {
            guard resolved.temperature.isFinite, (2000...50000).contains(Double(resolved.temperature)),
                  resolved.tint.isFinite, (-150...150).contains(Double(resolved.tint)) else {
                throw RFB1ParamEncoderError.invalidWhiteBalance
            }
            wbMode = .temperature
            wbTemp = norm0(resolved.temperature)
            wbTint = norm0(resolved.tint)
        } else {
            wbMode = .camera
        }

        return ResolvedSDR(
            active: hasMaster,
            strength: hasMaster ? norm0(settings.clampedLUTStrength) : 1,
            customWb: hasMaster ? customWB : false,
            tempKelvin: hasMaster ? norm0(Float(effectiveMasterTemp)) : 6500,
            tint: hasMaster ? norm0(Float(effectiveMasterTint)) : 0,
            overlay: overlayPayload,
            wbMode: wbMode,
            wbTemp: wbTemp,
            wbTint: wbTint
        )
    }

    static func appendFull(to b: inout FrameWriter, _ s: RFB1Snapshot) {
        b.addBool(.masterRecipeActive, s.masterRecipeActive)
        b.addF32(.masterRecipeStrength, s.masterRecipeStrength)
        b.addBool(.masterRecipeCustomWb, s.masterRecipeCustomWb)
        b.addF32(.masterRecipeTempKelvin, s.masterRecipeTempKelvin)
        b.addF32(.masterRecipeTint, s.masterRecipeTint)
        b.addU32(.masterRecipeWbPolicy, s.masterRecipeWbPolicy)
        let ov = s.masterRecipeOverlay
        if ov.isNonDefault {
            b.addBool(.masterRecipeStacksBase, ov.stacksBase)
            b.addF32(.masterRecipeExposureDeltaEv, ov.exposureDeltaEv)
            b.addF32(.masterRecipeHighlightsDelta, ov.highlightsDelta)
            b.addF32(.masterRecipeShadowsDelta, ov.shadowsDelta)
            b.addF32(.masterRecipeTintDelta, ov.tintDelta)
        }
    }

    static func appendPatch(to b: inout FrameWriter, from prev: RFB1Snapshot, to next: RFB1Snapshot) {
        if prev.masterRecipeActive != next.masterRecipeActive { b.addBool(.masterRecipeActive, next.masterRecipeActive) }
        if prev.masterRecipeStrength != next.masterRecipeStrength { b.addF32(.masterRecipeStrength, next.masterRecipeStrength) }
        if prev.masterRecipeCustomWb != next.masterRecipeCustomWb { b.addBool(.masterRecipeCustomWb, next.masterRecipeCustomWb) }
        if prev.masterRecipeTempKelvin != next.masterRecipeTempKelvin { b.addF32(.masterRecipeTempKelvin, next.masterRecipeTempKelvin) }
        if prev.masterRecipeTint != next.masterRecipeTint { b.addF32(.masterRecipeTint, next.masterRecipeTint) }
        if prev.masterRecipeWbPolicy != next.masterRecipeWbPolicy { b.addU32(.masterRecipeWbPolicy, next.masterRecipeWbPolicy) }
        let p = prev.masterRecipeOverlay, n = next.masterRecipeOverlay
        if p.stacksBase != n.stacksBase { b.addBool(.masterRecipeStacksBase, n.stacksBase) }
        if p.exposureDeltaEv != n.exposureDeltaEv { b.addF32(.masterRecipeExposureDeltaEv, n.exposureDeltaEv) }
        if p.highlightsDelta != n.highlightsDelta { b.addF32(.masterRecipeHighlightsDelta, n.highlightsDelta) }
        if p.shadowsDelta != n.shadowsDelta { b.addF32(.masterRecipeShadowsDelta, n.shadowsDelta) }
        if p.tintDelta != n.tintDelta { b.addF32(.masterRecipeTintDelta, n.tintDelta) }
    }
}
