import Foundation

extension AdjustmentTransfer {
    public struct ResolvedWB: Equatable {
        public let camera: Bool
        public let temperature: Double
        public let tint: Double

        public init(camera: Bool, temperature: Double, tint: Double) {
            self.camera = camera
            self.temperature = temperature
            self.tint = tint
        }

        public static func == (l: Self, r: Self) -> Bool {
            l.camera == r.camera && Float(l.temperature) == Float(r.temperature) && Float(l.tint) == Float(r.tint)
        }
    }

    public static func renderWB(_ settings: Adjustments, context: AdjustmentTransferContext) -> ResolvedWB {
        if context.usesAsShotWhiteBalanceFromSettings {
            let r = settings.resolvedRenderValues()
            return ResolvedWB(camera: !r.usesTemperatureWB, temperature: Double(r.temperature), tint: Double(r.tint))
        }
        let r = settings.renderedRecipe(cameraTemperature: context.cameraTemperature ?? 6500, cameraTint: context.cameraTint ?? 0)
        let camera = r.whiteBalanceMode == .camera
        return ResolvedWB(
            camera: camera,
            temperature: camera ? 6500 : Double(Float(r.temperature)),
            tint: camera ? 0 : Double(Float(r.tint))
        )
    }

    internal static func targetCamera(_ target: Adjustments, context: AdjustmentTransferContext) throws -> WhiteBalance {
        if context.usesAsShotWhiteBalanceFromSettings {
            guard let camera = target.asShotWhiteBalance else {
                throw AdjustmentTransferError.incompatible("target camera white balance unavailable")
            }
            return camera
        }
        guard let t = context.cameraTemperature, let n = context.cameraTint, t.isFinite, n.isFinite,
              Adjustments.temperatureRange.contains(t), Adjustments.tintRange.contains(n) else {
            throw AdjustmentTransferError.incompatible("target camera white balance unavailable")
        }
        return WhiteBalance(temperature: t, tint: n)
    }

    public static func resolvedWB(
        _ value: [String: Value],
        recipe: AdjustmentRecipeContext?,
        target: Adjustments,
        context: AdjustmentTransferContext
    ) throws -> ResolvedWB {
        guard context.isRaw else { return ResolvedWB(camera: true, temperature: 6500, tint: 0) }
        let camera = value["mode"]!.string == "camera"
        let offset = value["tint_mode"]!.string == "camera_offset"
        let tint = value["tint"]!.number! * (offset ? recipe?.strength ?? 1 : 1)
        if camera && tint == 0 { return ResolvedWB(camera: true, temperature: 6500, tint: 0) }
        let calibration = (camera || offset) ? try targetCamera(target, context: context) : nil
        let resolvedTint = offset ? calibration!.tint + tint : tint
        guard resolvedTint.isFinite, Adjustments.tintRange.contains(resolvedTint) else {
            throw AdjustmentTransferError.unrepresentable(Field.tint.rawValue)
        }
        return ResolvedWB(
            camera: false,
            temperature: camera ? calibration!.temperature : value["temperature"]!.number!,
            tint: resolvedTint
        )
    }

    public static func applyResolvedWB(
        _ desired: ResolvedWB,
        to settings: inout Adjustments,
        target: Adjustments? = nil,
        context: AdjustmentTransferContext
    ) throws {
        if desired.camera {
            if context.usesAsShotWhiteBalanceFromSettings {
                settings.resetWhiteBalance()
            } else {
                settings.whiteBalanceMode = .camera
                settings.temperature = 6500
                settings.tint = 0
            }
            return
        }
        settings.whiteBalanceMode = .custom
        settings.temperature = desired.temperature
        if settings.hasLegacyRecipeTint {
            let camTint = (try targetCamera(target ?? settings, context: context)).tint
            let delta = desired.tint - camTint
            let scale = settings.recipeScale
            guard scale != 0 || delta == 0 else {
                throw AdjustmentTransferError.unrepresentable("color.white_balance")
            }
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
        } else {
            settings.tint = desired.tint
        }
        guard renderWB(settings, context: context) == desired else {
            throw AdjustmentTransferError.unrepresentable("color.white_balance")
        }
    }

    internal static func applyLogicalWB(
        _ value: [String: Value],
        to settings: inout Adjustments,
        context: AdjustmentTransferContext
    ) {
        if context.usesAsShotWhiteBalanceFromSettings {
            if value["mode"]!.string == "temperature" {
                settings.whiteBalanceMode = .custom
                settings.temperature = value["temperature"]!.number!
                settings.tint = value["tint"]!.number!
            } else {
                settings.resetWhiteBalance()
                if settings.hasLegacyRecipeTint { settings.tint = value["tint"]!.number! }
            }
        } else {
            settings.whiteBalanceMode = value["mode"]!.string == "temperature" ? .custom : .camera
            settings.temperature = value["temperature"]!.number ?? 6500
            settings.tint = (value["mode"]!.string == "temperature" || settings.hasLegacyRecipeTint) ? value["tint"]!.number! : 0
        }
    }
}
