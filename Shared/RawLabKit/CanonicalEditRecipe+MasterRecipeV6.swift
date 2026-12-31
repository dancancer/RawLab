import Foundation

extension CanonicalEditRecipe {
    internal struct MasterRecipeInput {
        let active: Bool
        let customWB: Bool
        let temperature: Double
        let tint: Double
        let overlay: MasterRecipeOverlay?
    }

    internal struct MasterRecipePayload: Encodable {
        let active: Bool
        let strength: Double
        let customWb: Bool
        let temperatureKelvin: Double
        let tint: Double
        let uncalibratedFallback: String
        let stacksBase: Bool?
        let exposureDeltaEv: Double?
        let highlightsDelta: Double?
        let shadowsDelta: Double?
        let tintDelta: Double?

        enum CodingKeys: String, CodingKey {
            case active, strength
            case customWb = "custom_wb"
            case temperatureKelvin = "temperature_kelvin"
            case tint
            case uncalibratedFallback = "uncalibrated_fallback"
            case stacksBase = "stacks_base"
            case exposureDeltaEv = "exposure_delta_ev"
            case highlightsDelta = "highlights_delta"
            case shadowsDelta = "shadows_delta"
            case tintDelta = "tint_delta"
        }
    }

    internal static func makeSDRMasterRecipePayload(
        _ masterRecipe: MasterRecipeInput?,
        lutStrength: Double,
        isRaster: Bool
    ) -> MasterRecipePayload? {
        guard let masterRecipe, masterRecipe.active else { return nil }
        if isRaster {
            guard let ov = masterRecipe.overlay else { return nil }
            return MasterRecipePayload(
                active: true,
                strength: lutStrength,
                customWb: false,
                temperatureKelvin: 6500,
                tint: 0,
                uncalibratedFallback: "error",
                stacksBase: true,
                exposureDeltaEv: ov.exposure,
                highlightsDelta: ov.highlights,
                shadowsDelta: ov.shadows,
                tintDelta: ov.tint
            )
        }
        let ov = masterRecipe.overlay
        return MasterRecipePayload(
            active: true,
            strength: lutStrength,
            customWb: masterRecipe.customWB,
            temperatureKelvin: masterRecipe.temperature,
            tint: masterRecipe.tint,
            uncalibratedFallback: "error",
            stacksBase: ov != nil ? true : nil,
            exposureDeltaEv: ov?.exposure,
            highlightsDelta: ov?.highlights,
            shadowsDelta: ov?.shadows,
            tintDelta: ov?.tint
        )
    }
}

internal extension Adjustments {
    func sdrMasterRecipeInput(isRaster: Bool) -> CanonicalEditRecipe.MasterRecipeInput? {
        guard masterRecipe != nil else { return nil }
        if hasActiveRecipeOverlay, let ov = recipeOverlay {
            let customWB = !isRaster && !usesAsShotWhiteBalance
            return CanonicalEditRecipe.MasterRecipeInput(
                active: true,
                customWB: customWB,
                temperature: customWB ? temperature : 6500,
                tint: customWB ? tint : 0,
                overlay: ov
            )
        }
        guard !isRaster else { return nil }
        let customWB = !usesAsShotWhiteBalance
        let effectiveTemp = customWB ? temperature : 6500
        let effectiveTint = (!customWB && clampedLUTStrength == 0) ? 0 : tint
        return CanonicalEditRecipe.MasterRecipeInput(
            active: true,
            customWB: customWB,
            temperature: effectiveTemp,
            tint: effectiveTint,
            overlay: nil
        )
    }
}
