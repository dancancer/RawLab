import Foundation

public extension Adjustments {
    /// 当且仅当版本 >= 6、masterRecipeID 有效且 recipeOverlay.id 与之匹配时，采用 v6 叠加模式。
    var hasActiveRecipeOverlay: Bool {
        guard recipeSettingsVersion >= 6, let id = masterRecipeID, let ov = recipeOverlay else { return false }
        return masterRecipe != nil && ov.id == id && ov.isValid
    }

    /// 旧版（v2–v5 或缺少/不匹配 recipeOverlay）已套配方记录，保持原有主字段乘法与色调偏移逻辑。
    var hasLegacyRecipeTint: Bool {
        masterRecipe != nil && !hasActiveRecipeOverlay
    }

    /// v6 配方对 Analog 阶段（柔光 intensity / 胶片 strength）的强度缩放因子。
    var analogRecipeScale: Double {
        hasActiveRecipeOverlay ? recipeScale : 1.0
    }

    var renderOpticalDiffusionSettings: OpticalDiffusionSettings {
        opticalDiffusionSettings.scaled(by: analogRecipeScale)
    }

    var renderFilmEmulsionSettings: FilmEmulsionSettings {
        filmEmulsionSettings.scaled(by: analogRecipeScale)
    }

    internal mutating func sanitizeDecodedRecipeOverlay() {
        guard let ov = recipeOverlay else { return }
        if recipeSettingsVersion < 6 || masterRecipeID == nil || ov.id != masterRecipeID {
            recipeOverlay = nil
        }
    }

    /// 五项基础调整（曝光、色温、色调、高光、阴影）是否偏离原片默认值。
    func hasModifiedRecipeBaseValues(
        isRaw: Bool,
        cameraTemperature: Double? = nil,
        cameraTint: Double? = nil
    ) -> Bool {
        if exposure != 0 || highlights != 0 || shadows != 0 {
            return true
        }
        if isRaw {
            if whiteBalanceMode == .camera {
                return hasLegacyRecipeTint && tint != 0
            }
            if let camT = cameraTemperature ?? asShotWhiteBalance?.temperature,
               let camN = cameraTint ?? asShotWhiteBalance?.tint {
                return temperature != camT || tint != camN
            }
            return true
        }
        return temperature != 6500 || tint != 0
    }

    /// “从原片套用”按钮是否可用：需已选有效（未停用）大师配方、不在 HDR 模式，且五项基础值不全是原片默认。
    func canApplyRecipeFromOriginal(
        isRaw: Bool,
        cameraTemperature: Double? = nil,
        cameraTint: Double? = nil
    ) -> Bool {
        guard !isHDREditing, let recipe = masterRecipe, !recipe.isRetired else { return false }
        return hasModifiedRecipeBaseValues(
            isRaw: isRaw,
            cameraTemperature: cameraTemperature,
            cameraTint: cameraTint
        )
    }

    /// 把曝光、色温、色调、高光、阴影恢复到原片默认，再套用当前大师配方。
    @discardableResult
    mutating func applyCurrentRecipeFromOriginal(
        isRaw: Bool,
        cameraTemperature: Double? = nil,
        cameraTint: Double? = nil
    ) -> Bool {
        guard canApplyRecipeFromOriginal(
            isRaw: isRaw,
            cameraTemperature: cameraTemperature,
            cameraTint: cameraTint
        ), let recipe = masterRecipe else { return false }
        let applied = applyMasterRecipe(recipe, fromOriginal: true, isRaw: isRaw)
        if applied && isRaw && asShotWhiteBalance == nil {
            if let cameraTemperature { temperature = cameraTemperature }
            if let cameraTint { tint = cameraTint }
        }
        return applied
    }

    /// 套用大师配方。停用配方拒绝新套；v6 配方保留 5 项基础值并写入 recipeOverlay；
    /// 从旧记录（无 recipeOverlay）切到 v6 时，曝光/高光/阴影/色调清零并仅保留 RAW 自定义色温。
    @discardableResult
    mutating func applyMasterRecipe(
        _ recipe: MasterRecipe,
        fromOriginal: Bool,
        isRaw: Bool = true
    ) -> Bool {
        guard !recipe.isRetired else { return false }
        let wasLegacyRecipe = hasLegacyRecipeTint
        masterRecipeID = recipe.id
        lutID = nil
        masterRecipeSettingsVersion = recipe.version
        strength = 1
        contrast = 1 + recipe.contrastDelta / 100
        saturation = 1 + recipe.saturationDelta / 100
        hsl = recipe.hsl.isIdentity ? nil : recipe.hsl

        if recipe.version >= 6 {
            recipeOverlay = recipe.overlay
            if fromOriginal {
                exposure = 0
                highlights = 0
                shadows = 0
                if isRaw {
                    resetWhiteBalance()
                } else {
                    whiteBalanceMode = .asShot
                    temperature = 6500
                    tint = 0
                }
            } else if wasLegacyRecipe {
                exposure = 0
                highlights = 0
                shadows = 0
                if isRaw && whiteBalanceMode == .custom {
                    tint = 0
                } else if isRaw {
                    resetWhiteBalance()
                } else {
                    whiteBalanceMode = .asShot
                    temperature = 6500
                    tint = 0
                }
            }
        } else {
            recipeOverlay = nil
            exposure = recipe.exposureDelta
            shadows = recipe.shadowsDelta / 100
            highlights = -recipe.highlightsDelta / 100
            tint = recipe.tintDelta
        }

        if recipe.version >= 4 {
            toneControls = recipe.tone?.isIdentity == true ? nil : recipe.tone
            atmosphere = recipe.atmosphere?.isIdentity == true ? nil : recipe.atmosphere
            gradingSettings = recipe.grading ?? ColorGradingSettings()
            curveSettings = recipe.curve ?? ToneCurveSettings()
            toneCurve = 0
        }
        if recipe.version >= 5 {
            calibrationSettings = recipe.calibration ?? CameraCalibrationSettings()
            selectiveColorSettings = recipe.selectiveColor ?? SelectiveColorSettings()
            filmOpticsSettings = recipe.filmOptics ?? FilmOpticsSettings()
            var effects = effectSettings
            let g = recipe.grain ?? MasterRecipe.GrainSettings()
            effects.grainAmount = g.amount
            effects.grainSize = g.size
            effects.grainRoughness = g.roughness
            effects.grainToneCurve = g.toneCurve
            effects.grainFormatPreset = g.formatPreset
            photoEffects = effects.isDefault ? nil : effects
        }
        if recipe.version >= 6 {
            opticalDiffusionSettings = recipe.opticalDiffusion ?? OpticalDiffusionSettings()
            filmEmulsionSettings = recipe.filmEmulsion ?? FilmEmulsionSettings()
        }
        return true
    }

    /// 取消 v6 大师配方：清配方、recipeOverlay 和风格项，完整保留 5 项基础调整与非风格用户编辑。
    mutating func clearMasterRecipeV6(clearAnalog: Bool = true) {
        masterRecipeID = nil
        masterRecipeSettingsVersion = 3
        recipeOverlay = nil
        strength = 1
        contrast = 1.0
        saturation = 1.0
        toneCurve = 0.0
        toneCurveConfig = nil
        toneControls = nil
        atmosphere = nil
        hsl = nil
        colorGrading = nil
        cameraCalibration = nil
        selectiveColor = nil
        filmOptics = nil
        var effects = effectSettings
        effects.resetGrain()
        effects.grainToneCurve = .legacy
        effects.grainFormatPreset = .custom
        photoEffects = effects.isDefault ? nil : effects
        if clearAnalog {
            opticalDiffusion = nil
            filmEmulsion = nil
        }
    }
}
