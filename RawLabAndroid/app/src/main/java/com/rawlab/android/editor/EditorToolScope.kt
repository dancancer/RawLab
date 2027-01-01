package com.rawlab.android.editor

import com.rawlab.android.settings.*

enum class AdjustmentGroup(val tool: Int) {
    LOOK(0), STRENGTH(1), EXPOSURE(2), HIGHLIGHTS(3), SHADOWS(4), CONTRAST(5), CURVE(6),
    SATURATION(7), WHITE_BALANCE(8), SHARPENING(10), DENOISE(11), VIGNETTE(12), GRAIN(13),
    HSL(14), RECIPE(15), LENS(16), GEOMETRY(17), BLACK_POINT(18), WHITE_POINT(19),
    VIBRANCE(20), GRADING(21), CLARITY(22), DEHAZE(23),
    HDR_PEAK_LIMIT(24), HDR_SDR_EXPOSURE(25), HDR_SDR_CONTRAST(26), HDR_SDR_SATURATION(27), TEXTURE(28),
    POINT_COLOR(29), SELECTIVE_COLOR(30), BW_MIXER(31), CAMERA_CALIBRATION(32),
    LOCAL_MASKS(33), SPOT_HEAL(34), HALATION(35), BLOOM(36), CAPTURE_SHARPENING(37);

    companion object {
        fun forTool(tool: Int): AdjustmentGroup = entries.first { it.tool == if (tool == 9) 8 else tool }
    }
}

internal fun AdjustmentGroup.project(value: EditSettings, original: EditSettings, current: EditSettings): EditSettings {
    val result = when (this) {
        AdjustmentGroup.LOOK, AdjustmentGroup.RECIPE -> projectLook(value, original, current)
        AdjustmentGroup.STRENGTH -> current.copy(strength = value.strength)
        AdjustmentGroup.EXPOSURE -> current.copy(exposure = value.exposure, exposureMode = value.exposureMode)
        AdjustmentGroup.HIGHLIGHTS -> current.copy(highlights = value.highlights)
        AdjustmentGroup.SHADOWS -> current.copy(shadows = value.shadows)
        AdjustmentGroup.CONTRAST -> current.copy(contrast = value.contrast)
        AdjustmentGroup.CURVE -> current.withEditingCurve(value.editingCurve).withEditingCurveStrength(value.editingCurveStrength)
        AdjustmentGroup.SATURATION -> current.copy(saturation = value.saturation)
        AdjustmentGroup.WHITE_BALANCE -> current.copy(customWb = value.customWb, temperature = value.temperature, tint = value.tint)
        AdjustmentGroup.SHARPENING -> if (current.isHDREditing) current.withEditingSharpening(value.editingSharpening)
            else current.withEditingSharpening(value.editingSharpening).copy(sharpenV2 = value.sharpenV2)
        AdjustmentGroup.DENOISE -> if (current.isHDREditing) current.withHDRDenoise(value.hdr!!.detailSettings.denoise)
            else current.copy(denoise = value.denoise, displayChromaDenoise = value.displayChromaDenoise)
        AdjustmentGroup.VIGNETTE -> current.withEditingEffects(value.editingEffects.copy(
            grainAmount = current.editingEffects.grainAmount, grainSize = current.editingEffects.grainSize,
            grainRoughness = current.editingEffects.grainRoughness,
            grainToneCurve = current.editingEffects.grainToneCurve,
            grainFormatPreset = current.editingEffects.grainFormatPreset))
        AdjustmentGroup.GRAIN -> current.withEditingEffects(current.editingEffects.copy(
            grainAmount = value.editingEffects.grainAmount, grainSize = value.editingEffects.grainSize,
            grainRoughness = value.editingEffects.grainRoughness,
            grainToneCurve = if (current.isHDREditing) current.editingEffects.grainToneCurve else value.editingEffects.grainToneCurve,
            grainFormatPreset = if (current.isHDREditing) current.editingEffects.grainFormatPreset else value.editingEffects.grainFormatPreset))
        AdjustmentGroup.HSL -> current.withEditingHsl(value.editingHsl)
        AdjustmentGroup.LENS -> current.copy(lens = value.lens)
        AdjustmentGroup.GEOMETRY -> current.copy(geometry = value.geometry)
        AdjustmentGroup.BLACK_POINT -> current.withEditingBlackPoint(value.editingBlackPoint)
        AdjustmentGroup.WHITE_POINT -> current.withEditingWhitePoint(value.editingWhitePoint)
        AdjustmentGroup.VIBRANCE -> current.withEditingVibrance(value.editingVibrance)
        AdjustmentGroup.GRADING -> current.withEditingGrading(value.editingGrading)
        AdjustmentGroup.CLARITY -> current.withEditingClarity(value.editingClarity)
        AdjustmentGroup.DEHAZE -> current.withEditingDehaze(value.editingDehaze)
        AdjustmentGroup.TEXTURE -> current.copy(texture = value.texture)
        AdjustmentGroup.HDR_PEAK_LIMIT -> if (current.isHDREditing) current.copy(hdr = current.hdr!!.withRendition(current.hdr.renditionSettings.copy(peakLimitEV = value.hdr!!.renditionSettings.peakLimitEV))) else current
        AdjustmentGroup.HDR_SDR_EXPOSURE -> if (current.isHDREditing) current.copy(hdr = current.hdr!!.withRendition(current.hdr.renditionSettings.copy(sdrExposureEV = value.hdr!!.renditionSettings.sdrExposureEV))) else current
        AdjustmentGroup.HDR_SDR_CONTRAST -> if (current.isHDREditing) current.copy(hdr = current.hdr!!.withRendition(current.hdr.renditionSettings.copy(sdrContrast = value.hdr!!.renditionSettings.sdrContrast))) else current
        AdjustmentGroup.HDR_SDR_SATURATION -> if (current.isHDREditing) current.copy(hdr = current.hdr!!.withRendition(current.hdr.renditionSettings.copy(sdrSaturation = value.hdr!!.renditionSettings.sdrSaturation))) else current
        AdjustmentGroup.POINT_COLOR -> current.copy(pointColor = value.pointColor)
        AdjustmentGroup.SELECTIVE_COLOR -> current.copy(selectiveColor = value.selectiveColor)
        AdjustmentGroup.BW_MIXER -> current.copy(bwMixer = value.bwMixer)
        AdjustmentGroup.CAMERA_CALIBRATION -> current.copy(calibration = value.calibration)
        AdjustmentGroup.LOCAL_MASKS -> if (current.isHDREditing) current else current.copy(localMasks = value.localMasks)
        AdjustmentGroup.SPOT_HEAL -> if (current.isHDREditing) current else current.copy(spotHeal = value.spotHeal)
        AdjustmentGroup.HALATION -> if (current.isHDREditing) current else current.copy(
            filmOptics = current.filmOptics.copy(
                halationAmount = value.filmOptics.halationAmount,
                halationThreshold = value.filmOptics.halationThreshold,
                halationRadius = value.filmOptics.halationRadius,
                halationHue = value.filmOptics.halationHue,
            ),
        )
        AdjustmentGroup.BLOOM -> if (current.isHDREditing) current else current.copy(
            filmOptics = current.filmOptics.copy(
                bloomAmount = value.filmOptics.bloomAmount,
                bloomThreshold = value.filmOptics.bloomThreshold,
                bloomRadius = value.filmOptics.bloomRadius,
            ),
        )
        AdjustmentGroup.CAPTURE_SHARPENING -> current.withCaptureSharpening(value.effectiveCaptureSharpening)
    }
    return result.canonicalZeros().synchronizeHDR()
}

private fun projectLook(value: EditSettings, original: EditSettings, current: EditSettings): EditSettings {
    fun <T> changed(before: T, after: T, committed: T): T = if (before != after) after else committed
    var result = current.copy(film = value.film, recipeID = value.recipeID, strength = value.strength,
        masterRecipeSettingsVersion = value.masterRecipeSettingsVersion,
        recipeOverlay = value.recipeOverlay,
        exposure = changed(original.exposure, value.exposure, current.exposure),
        highlights = changed(original.highlights, value.highlights, current.highlights),
        shadows = changed(original.shadows, value.shadows, current.shadows),
        contrast = changed(original.contrast, value.contrast, current.contrast),
        saturation = changed(original.saturation, value.saturation, current.saturation),
        customWb = changed(original.customWb, value.customWb, current.customWb),
        temperature = changed(original.temperature, value.temperature, current.temperature),
        tint = changed(original.tint, value.tint, current.tint),
        toneCurve = changed(original.toneCurve, value.toneCurve, current.toneCurve),
        hsl = changed(original.hsl, value.hsl, current.hsl),
        blackPoint = changed(original.blackPoint, value.blackPoint, current.blackPoint),
        whitePoint = changed(original.whitePoint, value.whitePoint, current.whitePoint),
        vibrance = changed(original.vibrance, value.vibrance, current.vibrance),
        clarity = changed(original.clarity, value.clarity, current.clarity),
        dehaze = changed(original.dehaze, value.dehaze, current.dehaze),
        texture = changed(original.texture, value.texture, current.texture),
        calibration = changed(original.calibration, value.calibration, current.calibration),
        selectiveColor = changed(original.selectiveColor, value.selectiveColor, current.selectiveColor),
        filmOptics = changed(original.filmOptics, value.filmOptics, current.filmOptics),
        effects = current.effects.copy(
            grainAmount = changed(original.effects.grainAmount, value.effects.grainAmount, current.effects.grainAmount),
            grainSize = changed(original.effects.grainSize, value.effects.grainSize, current.effects.grainSize),
            grainRoughness = changed(original.effects.grainRoughness, value.effects.grainRoughness, current.effects.grainRoughness),
            grainToneCurve = changed(original.effects.grainToneCurve, value.effects.grainToneCurve, current.effects.grainToneCurve),
            grainFormatPreset = changed(original.effects.grainFormatPreset, value.effects.grainFormatPreset, current.effects.grainFormatPreset),
        ),
        colorGrading = changed(original.colorGrading, value.colorGrading, current.colorGrading),
        curve = changed(original.curve, value.curve, current.curve),
        opticalDiffusionJson = changed(original.opticalDiffusionJson, value.opticalDiffusionJson, current.opticalDiffusionJson),
        filmEmulsionJson = changed(original.filmEmulsionJson, value.filmEmulsionJson, current.filmEmulsionJson))
    if (current.isHDREditing && value.isHDREditing && original.isHDREditing && value.hdr != original.hdr) {
        val before = original.hdr!!; val after = value.hdr!!; val committed = current.hdr!!
        result = result.copy(hdr = committed.withLook(after.lookSettings)
            .withTone(changed(before.toneSettings, after.toneSettings, committed.toneSettings))
            .withColor(changed(before.colorSettings, after.colorSettings, committed.colorSettings))
            .withEffects(changed(before.effectSettings, after.effectSettings, committed.effectSettings))
            .withDetail(changed(before.detailSettings, after.detailSettings, committed.detailSettings)))
    }
    return result
}
