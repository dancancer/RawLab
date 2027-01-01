package com.rawlab.android.adjustments

import com.rawlab.android.engine.FilmEmulsionSettings
import com.rawlab.android.engine.OpticalDiffusionSettings
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.*

internal object AdjustmentTransferValues {
    val scalars = setOf(AdjustmentField.STRENGTH, AdjustmentField.EXPOSURE, AdjustmentField.CONTRAST,
        AdjustmentField.HIGHLIGHTS, AdjustmentField.SHADOWS, AdjustmentField.S_CURVE,
        AdjustmentField.SATURATION, AdjustmentField.SHARPENING, AdjustmentField.BLACK_POINT, AdjustmentField.WHITE_POINT, AdjustmentField.VIBRANCE, AdjustmentField.CLARITY, AdjustmentField.DEHAZE, AdjustmentField.TEXTURE) +
        AdjustmentField.V5_REFINEMENT_SCALARS
    val effects = AdjustmentField.entries.filter { it.id.startsWith("effects.vignette.") || it.id.startsWith("effects.grain.") }.toSet()
    val scaled = setOf(AdjustmentField.EXPOSURE, AdjustmentField.CONTRAST, AdjustmentField.HIGHLIGHTS,
        AdjustmentField.SHADOWS, AdjustmentField.SATURATION)
    fun logical(settings: EditSettings, field: AdjustmentField): Double = when (field) {
        AdjustmentField.STRENGTH -> settings.strength.toDouble()
        AdjustmentField.EXPOSURE -> settings.exposure.toDouble()
        AdjustmentField.CONTRAST -> settings.contrast.toDouble()
        AdjustmentField.HIGHLIGHTS -> settings.highlights.toDouble()
        AdjustmentField.SHADOWS -> settings.shadows.toDouble()
        AdjustmentField.S_CURVE -> settings.toneCurve.toDouble()
        AdjustmentField.SATURATION -> settings.saturation.toDouble()
        AdjustmentField.BLACK_POINT -> settings.blackPoint.toDouble()
        AdjustmentField.WHITE_POINT -> settings.whitePoint.toDouble()
        AdjustmentField.VIBRANCE -> settings.vibrance.toDouble()
        AdjustmentField.CLARITY -> settings.clarity.toDouble()
        AdjustmentField.DEHAZE -> settings.dehaze.toDouble()
        AdjustmentField.TEXTURE -> settings.texture.toDouble()
        AdjustmentField.CALIBRATION_SHADOW_TINT -> settings.calibration.shadowTint.toDouble()
        AdjustmentField.CALIBRATION_RED_HUE -> settings.calibration.redHue.toDouble()
        AdjustmentField.CALIBRATION_RED_SATURATION -> settings.calibration.redSaturation.toDouble()
        AdjustmentField.CALIBRATION_GREEN_HUE -> settings.calibration.greenHue.toDouble()
        AdjustmentField.CALIBRATION_GREEN_SATURATION -> settings.calibration.greenSaturation.toDouble()
        AdjustmentField.CALIBRATION_BLUE_HUE -> settings.calibration.blueHue.toDouble()
        AdjustmentField.CALIBRATION_BLUE_SATURATION -> settings.calibration.blueSaturation.toDouble()
        AdjustmentField.HALATION_AMOUNT -> settings.filmOptics.halationAmount.toDouble()
        AdjustmentField.BLOOM_AMOUNT -> settings.filmOptics.bloomAmount.toDouble()
        AdjustmentField.GRAIN_AMOUNT -> settings.effects.grainAmount.toDouble()
        AdjustmentField.SHARPENING -> settings.sharpening.toDouble()
        else -> field.hslLocation!!.let { (axis, channel) -> settings.hsl.value(axis, channel).toDouble() }
    }
    fun setLogical(settings: EditSettings, field: AdjustmentField, value: Double): EditSettings = when (field) {
        AdjustmentField.STRENGTH -> settings.copy(strength = value.toFloat())
        AdjustmentField.EXPOSURE -> settings.copy(exposure = value.toFloat())
        AdjustmentField.CONTRAST -> settings.copy(contrast = value.toFloat())
        AdjustmentField.HIGHLIGHTS -> settings.copy(highlights = value.toFloat())
        AdjustmentField.SHADOWS -> settings.copy(shadows = value.toFloat())
        AdjustmentField.S_CURVE -> settings.copy(toneCurve = value.toFloat())
        AdjustmentField.SATURATION -> settings.copy(saturation = value.toFloat())
        AdjustmentField.BLACK_POINT -> settings.copy(blackPoint = value.toFloat())
        AdjustmentField.WHITE_POINT -> settings.copy(whitePoint = value.toFloat())
        AdjustmentField.VIBRANCE -> settings.copy(vibrance = value.toFloat())
        AdjustmentField.CLARITY -> settings.copy(clarity = value.toFloat())
        AdjustmentField.DEHAZE -> settings.copy(dehaze = value.toFloat())
        AdjustmentField.TEXTURE -> settings.copy(texture = value.toFloat())
        AdjustmentField.CALIBRATION_SHADOW_TINT -> settings.copy(calibration = settings.calibration.copy(shadowTint = value.toFloat()))
        AdjustmentField.CALIBRATION_RED_HUE -> settings.copy(calibration = settings.calibration.copy(redHue = value.toFloat()))
        AdjustmentField.CALIBRATION_RED_SATURATION -> settings.copy(calibration = settings.calibration.copy(redSaturation = value.toFloat()))
        AdjustmentField.CALIBRATION_GREEN_HUE -> settings.copy(calibration = settings.calibration.copy(greenHue = value.toFloat()))
        AdjustmentField.CALIBRATION_GREEN_SATURATION -> settings.copy(calibration = settings.calibration.copy(greenSaturation = value.toFloat()))
        AdjustmentField.CALIBRATION_BLUE_HUE -> settings.copy(calibration = settings.calibration.copy(blueHue = value.toFloat()))
        AdjustmentField.CALIBRATION_BLUE_SATURATION -> settings.copy(calibration = settings.calibration.copy(blueSaturation = value.toFloat()))
        AdjustmentField.HALATION_AMOUNT -> settings.copy(filmOptics = settings.filmOptics.copy(halationAmount = value.toFloat()))
        AdjustmentField.BLOOM_AMOUNT -> settings.copy(filmOptics = settings.filmOptics.copy(bloomAmount = value.toFloat()))
        AdjustmentField.GRAIN_AMOUNT -> settings.copy(effects = settings.effects.copy(grainAmount = value.toFloat()))
        AdjustmentField.SHARPENING -> settings.copy(sharpening = value.toFloat())
        else -> {
            val (axis, channel) = field.hslLocation!!
            settings.copy(hsl = HslSettings(settings.hsl.packed().toMutableList().also { it[axis * 8 + channel] = value.toFloat() }))
        }
    }.canonicalZeros()

    fun values(s: EditSettings, context: AdjustmentTransferContext): Map<AdjustmentField, AdjustmentValue> {
        val values = linkedMapOf<AdjustmentField, AdjustmentValue>()
        values[AdjustmentField.CURVE] = AdjustmentPayload.curveValue(s.curve)
        values[AdjustmentField.CURVE_APPLY_TO_LUMINOSITY] = AdjustmentValue.Boolean(s.curve.applyToLuminosity)
        values[AdjustmentField.CURVE_PARAMETRIC] = AdjustmentPayload.parametricCurveValue(s.curve.parametric)
        fun number(field: AdjustmentField, value: Number) { values[field] = AdjustmentValue.Number(value.toDouble()) }
        fun boolean(field: AdjustmentField, value: Boolean) { values[field] = AdjustmentValue.Boolean(value) }
        fun wheelValue(wheel: ColorGradingWheel) = AdjustmentValue.Object(buildMap {
            put("hue", AdjustmentValue.Number(wheel.hue.toDouble()))
            put("saturation", AdjustmentValue.Number(wheel.saturation.toDouble()))
            if (wheel.luminance != 0f) put("luminance", AdjustmentValue.Number(wheel.luminance.toDouble()))
        })
        for (field in scalars + AdjustmentField.entries.filter { it.hslLocation != null }) number(field, logical(s, field))
        for (field in AdjustmentField.entries) field.gradingZone?.let { zone ->
            values[field] = wheelValue(s.colorGrading[zone])
        }
        values[AdjustmentField.GRADING_GLOBAL] = wheelValue(s.colorGrading.global)
        number(AdjustmentField.GRADING_BLENDING, s.colorGrading.blending)
        number(AdjustmentField.GRADING_BALANCE, s.colorGrading.balance)
        val kind: String; val id: String?
        when {
            s.recipeID != null -> { kind = "recipe"; id = s.recipeID }
            s.film == "neutral" -> { kind = "neutral"; id = null }
            s.film.startsWith("recipe-lut:") -> { kind = "recipe_lut"; id = s.film.removePrefix("recipe-lut:") }
            else -> {
                val builtIn = context.builtinLookIDs.entries.firstOrNull { it.value == s.film }?.key
                kind = if (builtIn == null) "managed" else "builtin"; id = builtIn ?: s.film
            }
        }
        values[AdjustmentField.LOOK] = AdjustmentValue.Object(mapOf("kind" to AdjustmentValue.Text(kind),
            "id" to (id?.let(AdjustmentValue::Text) ?: AdjustmentValue.Null)))
        values[AdjustmentField.OPTICAL_DIFFUSION] = s.opticalDiffusionJson?.let {
            OpticalDiffusionSettings.fromJson(it).toNormalizedJson()?.let(AdjustmentPayload::decodeJsonObject)
        } ?: AdjustmentValue.Null
        values[AdjustmentField.FILM_EMULSION] = s.filmEmulsionJson?.let {
            FilmEmulsionSettings.fromJson(it).toNormalizedJson()?.let(AdjustmentPayload::decodeJsonObject)
        } ?: AdjustmentValue.Null
        values[AdjustmentField.EXPOSURE_MODE] = AdjustmentValue.Text(if (!context.isRaw) "sensor" else listOf("scene", "preview", "sensor", "preview_display")[s.exposureMode])
        if (!context.isRaw) {
            val rasterRelative = !s.isLegacyMasterRecipe && (s.temperature != 6500f || s.tint != 0f)
            values[AdjustmentField.WHITE_BALANCE_MODE] = AdjustmentValue.Text(if (rasterRelative) "relative" else "none")
            values[AdjustmentField.TEMPERATURE] = if (rasterRelative) AdjustmentValue.Number(s.temperature.toDouble()) else AdjustmentValue.Null
            values[AdjustmentField.TINT] = if (rasterRelative || s.isLegacyMasterRecipe) AdjustmentValue.Number(s.tint.toDouble()) else AdjustmentValue.Null
        } else {
            val camera = !s.customWb
            values[AdjustmentField.WHITE_BALANCE_MODE] = AdjustmentValue.Text(if (camera) "camera" else "temperature")
            values[AdjustmentField.TEMPERATURE] = if (camera) AdjustmentValue.Null else AdjustmentValue.Number(s.temperature.toDouble())
            values[AdjustmentField.TINT] = if (s.isLegacyMasterRecipe || !camera) AdjustmentValue.Number(s.tint.toDouble()) else AdjustmentValue.Null
        }
        with(s.effects) {
            number(AdjustmentField.VIGNETTE_AMOUNT, vignetteAmount); number(AdjustmentField.VIGNETTE_MIDPOINT, vignetteMidpoint)
            number(AdjustmentField.VIGNETTE_ROUNDNESS, vignetteRoundness); number(AdjustmentField.VIGNETTE_FEATHER, vignetteFeather)
            number(AdjustmentField.VIGNETTE_HIGHLIGHTS, vignetteHighlights); number(AdjustmentField.GRAIN_AMOUNT, grainAmount)
            number(AdjustmentField.GRAIN_SIZE, grainSize); number(AdjustmentField.GRAIN_ROUGHNESS, grainRoughness)
            values[AdjustmentField.GRAIN_TONE_CURVE] = AdjustmentValue.Text(grainToneCurve.wireValue)
            values[AdjustmentField.GRAIN_FORMAT_PRESET] = AdjustmentValue.Text(grainFormatPreset.wireValue)
        }
        with(s.calibration) {
            number(AdjustmentField.CALIBRATION_SHADOW_TINT, shadowTint)
            number(AdjustmentField.CALIBRATION_RED_HUE, redHue); number(AdjustmentField.CALIBRATION_RED_SATURATION, redSaturation)
            number(AdjustmentField.CALIBRATION_GREEN_HUE, greenHue); number(AdjustmentField.CALIBRATION_GREEN_SATURATION, greenSaturation)
            number(AdjustmentField.CALIBRATION_BLUE_HUE, blueHue); number(AdjustmentField.CALIBRATION_BLUE_SATURATION, blueSaturation)
        }
        values[AdjustmentField.POINT_COLOR] = s.pointColor.toAdjustmentValue()
        values[AdjustmentField.SELECTIVE_COLOR] = s.selectiveColor.toAdjustmentValue()
        boolean(AdjustmentField.BW_ENABLED, s.bwMixer.enabled)
        values[AdjustmentField.BW_MIXER] = s.bwMixer.mixer.toAdjustmentValue()
        with(s.filmOptics) {
            number(AdjustmentField.HALATION_AMOUNT, halationAmount); number(AdjustmentField.HALATION_THRESHOLD, halationThreshold)
            number(AdjustmentField.HALATION_RADIUS, halationRadius); number(AdjustmentField.HALATION_HUE, halationHue)
            number(AdjustmentField.BLOOM_AMOUNT, bloomAmount); number(AdjustmentField.BLOOM_THRESHOLD, bloomThreshold)
            number(AdjustmentField.BLOOM_RADIUS, bloomRadius)
        }
        with(s.sharpenV2) {
            boolean(AdjustmentField.SHARPENING_LUMINANCE_V2, luminanceV2)
            number(AdjustmentField.SHARPENING_RADIUS, radius)
            number(AdjustmentField.SHARPENING_DETAIL, detail)
            number(AdjustmentField.SHARPENING_MASKING, masking)
        }
        number(AdjustmentField.RAW_DENOISE, 0); number(AdjustmentField.POST_RGB_DENOISE, 0)
        number(AdjustmentField.CHROMA_DENOISE, s.displayChromaDenoise)
        values[AdjustmentField.WAVELET_DENOISE] = AdjustmentValue.Object(mapOf(
            "enabled" to AdjustmentValue.Boolean(s.denoise.enabled), "luma" to AdjustmentValue.Number(s.denoise.luma.toDouble()),
            "chroma" to AdjustmentValue.Number(s.denoise.chroma.toDouble()), "coarse" to AdjustmentValue.Number(s.denoise.coarse.toDouble()),
            "preset" to AdjustmentValue.Text(s.denoise.preset.name.lowercase())))
        with(s.geometry) {
            number(AdjustmentField.CROP_X, cropX); number(AdjustmentField.CROP_Y, cropY)
            number(AdjustmentField.CROP_WIDTH, cropWidth); number(AdjustmentField.CROP_HEIGHT, cropHeight)
            number(AdjustmentField.QUARTER_TURNS, quarterTurns); boolean(AdjustmentField.FLIP_HORIZONTAL, flipHorizontal)
            boolean(AdjustmentField.FLIP_VERTICAL, flipVertical); number(AdjustmentField.STRAIGHTEN, straightenDegrees)
            number(AdjustmentField.PERSPECTIVE_HORIZONTAL, perspectiveHorizontal); number(AdjustmentField.PERSPECTIVE_VERTICAL, perspectiveVertical)
        }
        val lens = s.lens
        boolean(AdjustmentField.LENS_DISTORTION, lens.distortion); boolean(AdjustmentField.LENS_TCA, lens.tca); boolean(AdjustmentField.LENS_VIGNETTING, lens.vignetting)
        boolean(AdjustmentField.LENS_AUTO_CROP, lens.autoCrop)
        values[AdjustmentField.LENS_PROFILE] = if (!lens.manual) AdjustmentValue.Null else AdjustmentValue.Text(lens.coreProfileId)
        number(AdjustmentField.LENS_DEFRINGE_PURPLE_AMOUNT, s.lens.defringePurpleAmount)
        number(AdjustmentField.LENS_DEFRINGE_PURPLE_HUE, s.lens.defringePurpleHue)
        number(AdjustmentField.LENS_DEFRINGE_GREEN_AMOUNT, s.lens.defringeGreenAmount)
        number(AdjustmentField.LENS_DEFRINGE_GREEN_HUE, s.lens.defringeGreenHue)
        return values
    }

    fun applyObjects(
        payload: AdjustmentPayload,
        original: EditSettings,
        context: AdjustmentTransferContext,
        fullRecipe: Boolean = false,
    ): EditSettings {
        fun number(field: AdjustmentField, fallback: Float) = payload[field]?.number?.toFloat() ?: fallback
        fun boolean(field: AdjustmentField, fallback: Boolean) = payload[field]?.boolean ?: fallback
        for (field in listOf(AdjustmentField.RAW_DENOISE, AdjustmentField.POST_RGB_DENOISE)) {
            if (payload[field]?.number?.let { it != 0.0 } == true) context.onTransferNotice?.invoke(
                if (field == AdjustmentField.RAW_DENOISE) AdjustmentTransferNotice.IGNORED_RAW_DENOISE
                else AdjustmentTransferNotice.IGNORED_POST_RGB_DENOISE)
        }
        var result = original
        payload[AdjustmentField.CHROMA_DENOISE]?.let { result = result.copy(displayChromaDenoise = it.number?.toInt() ?: 0) }
        payload[AdjustmentField.WAVELET_DENOISE]?.let { value ->
            val wavelet = value.objectValue
            val denoise = if (wavelet == null) DenoiseSettings() else DenoiseSettings(wavelet["enabled"]!!.boolean!!,
                wavelet["luma"]!!.number!!.toFloat(), wavelet["chroma"]!!.number!!.toFloat(), wavelet["coarse"]!!.number!!.toFloat())
            if (wavelet != null && denoise.preset.name.lowercase() != wavelet["preset"]!!.text)
                throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, "detail.denoise.wavelet.preset")
            result = result.copy(denoise = denoise)
        }
        val directEffects = effects - AdjustmentField.GRAIN_AMOUNT
        if (payload.fields.any { it in directEffects } || payload[AdjustmentField.GRAIN_TONE_CURVE] != null || payload[AdjustmentField.GRAIN_FORMAT_PRESET] != null) {
            result = result.copy(effects = with(result.effects) {
                PhotoEffectsSettings(number(AdjustmentField.VIGNETTE_AMOUNT, vignetteAmount), number(AdjustmentField.VIGNETTE_MIDPOINT, vignetteMidpoint),
                    number(AdjustmentField.VIGNETTE_ROUNDNESS, vignetteRoundness), number(AdjustmentField.VIGNETTE_FEATHER, vignetteFeather),
                    number(AdjustmentField.VIGNETTE_HIGHLIGHTS, vignetteHighlights), grainAmount,
                    number(AdjustmentField.GRAIN_SIZE, grainSize), number(AdjustmentField.GRAIN_ROUGHNESS, grainRoughness),
                    grainToneCurve = payload[AdjustmentField.GRAIN_TONE_CURVE]?.text?.let { GrainToneCurve.fromWire(it) } ?: grainToneCurve,
                    grainFormatPreset = payload[AdjustmentField.GRAIN_FORMAT_PRESET]?.text?.let { GrainFormatPreset.fromWire(it) } ?: grainFormatPreset)
            })
        }
        payload[AdjustmentField.POINT_COLOR]?.pointColor()?.let { result = result.copy(pointColor = it) }
        val scaleAnalog = !fullRecipe && payload.source.recipe?.stacksBase == true
        val analogStrength = payload.source.recipe?.strength?.toFloat() ?: 1f
        payload[AdjustmentField.OPTICAL_DIFFUSION]?.let { value ->
            val raw = if (value == AdjustmentValue.Null) null
            else OpticalDiffusionSettings.fromJson(AdjustmentPayload.encodeJsonObject(value)).toNormalizedJson()
            result = result.copy(
                opticalDiffusionJson = if (scaleAnalog) scaleOpticalDiffusionJson(raw, analogStrength) else raw,
            )
        }
        payload[AdjustmentField.FILM_EMULSION]?.let { value ->
            val raw = if (value == AdjustmentValue.Null) null
            else FilmEmulsionSettings.fromJson(AdjustmentPayload.encodeJsonObject(value)).toNormalizedJson()
            result = result.copy(
                filmEmulsionJson = if (scaleAnalog) scaleFilmEmulsionJson(raw, analogStrength) else raw,
            )
        }
        if (payload[AdjustmentField.BW_ENABLED] != null || payload[AdjustmentField.BW_MIXER] != null) {
            result = result.copy(bwMixer = BwMixerSettings(
                enabled = boolean(AdjustmentField.BW_ENABLED, result.bwMixer.enabled),
                mixer = payload[AdjustmentField.BW_MIXER]?.bwMixerWeights() ?: result.bwMixer.mixer,
            ))
        }
        val directOpticsFields = setOf(
            AdjustmentField.HALATION_THRESHOLD, AdjustmentField.HALATION_RADIUS, AdjustmentField.HALATION_HUE,
            AdjustmentField.BLOOM_THRESHOLD, AdjustmentField.BLOOM_RADIUS,
        )
        if (payload.fields.any { it in directOpticsFields }) {
            result = result.copy(filmOptics = with(result.filmOptics) {
                FilmOpticsSettings(
                    halationAmount = halationAmount,
                    halationThreshold = number(AdjustmentField.HALATION_THRESHOLD, halationThreshold),
                    halationRadius = number(AdjustmentField.HALATION_RADIUS, halationRadius),
                    halationHue = number(AdjustmentField.HALATION_HUE, halationHue),
                    bloomAmount = bloomAmount,
                    bloomThreshold = number(AdjustmentField.BLOOM_THRESHOLD, bloomThreshold),
                    bloomRadius = number(AdjustmentField.BLOOM_RADIUS, bloomRadius),
                )
            })
        }
        val sharpenFields = setOf(
            AdjustmentField.SHARPENING_LUMINANCE_V2, AdjustmentField.SHARPENING_RADIUS,
            AdjustmentField.SHARPENING_DETAIL, AdjustmentField.SHARPENING_MASKING,
        )
        if (payload.fields.any { it in sharpenFields }) {
            result = result.copy(sharpenV2 = with(result.sharpenV2) {
                SharpenV2Settings(
                    luminanceV2 = boolean(AdjustmentField.SHARPENING_LUMINANCE_V2, luminanceV2),
                    radius = number(AdjustmentField.SHARPENING_RADIUS, radius),
                    detail = number(AdjustmentField.SHARPENING_DETAIL, detail),
                    masking = number(AdjustmentField.SHARPENING_MASKING, masking),
                )
            })
        }
        val defringeFields = setOf(
            AdjustmentField.LENS_DEFRINGE_PURPLE_AMOUNT, AdjustmentField.LENS_DEFRINGE_PURPLE_HUE,
            AdjustmentField.LENS_DEFRINGE_GREEN_AMOUNT, AdjustmentField.LENS_DEFRINGE_GREEN_HUE,
        )
        if (payload.fields.any { it in defringeFields }) {
            result = result.copy(lens = with(result.lens) {
                copy(
                    defringePurpleAmount = number(AdjustmentField.LENS_DEFRINGE_PURPLE_AMOUNT, defringePurpleAmount),
                    defringePurpleHue = number(AdjustmentField.LENS_DEFRINGE_PURPLE_HUE, defringePurpleHue),
                    defringeGreenAmount = number(AdjustmentField.LENS_DEFRINGE_GREEN_AMOUNT, defringeGreenAmount),
                    defringeGreenHue = number(AdjustmentField.LENS_DEFRINGE_GREEN_HUE, defringeGreenHue),
                )
            })
        }
        if (payload.fields.any { it.group == "geometry" && it !in AdjustmentField.LENS && it !in defringeFields }) result = result.copy(geometry = with(original.geometry) {
            GeometrySettings(number(AdjustmentField.CROP_X, cropX), number(AdjustmentField.CROP_Y, cropY),
                number(AdjustmentField.CROP_WIDTH, cropWidth), number(AdjustmentField.CROP_HEIGHT, cropHeight),
                payload[AdjustmentField.QUARTER_TURNS]?.number?.toInt() ?: quarterTurns,
                boolean(AdjustmentField.FLIP_HORIZONTAL, flipHorizontal), boolean(AdjustmentField.FLIP_VERTICAL, flipVertical),
                number(AdjustmentField.STRAIGHTEN, straightenDegrees), number(AdjustmentField.PERSPECTIVE_HORIZONTAL, perspectiveHorizontal),
                number(AdjustmentField.PERSPECTIVE_VERTICAL, perspectiveVertical))
        })
        if (payload.fields.any { it in AdjustmentField.LENS }) {
            val neutral = mapOf(
                AdjustmentField.LENS_DISTORTION to AdjustmentValue.Boolean(false),
                AdjustmentField.LENS_TCA to AdjustmentValue.Boolean(false),
                AdjustmentField.LENS_VIGNETTING to AdjustmentValue.Boolean(false),
                AdjustmentField.LENS_AUTO_CROP to AdjustmentValue.Boolean(true),
                AdjustmentField.LENS_PROFILE to AdjustmentValue.Null,
            )
            val isNeutralLens = neutral.all { (field, defaultValue) -> payload[field] == null || payload[field] == defaultValue }
            if (payload.source.isRaw || !context.isRaw || !isNeutralLens) {
                val profile = payload[AdjustmentField.LENS_PROFILE]
                val lens = with(result.lens) { copy(distortion = boolean(AdjustmentField.LENS_DISTORTION, distortion),
                    tca = boolean(AdjustmentField.LENS_TCA, tca), vignetting = boolean(AdjustmentField.LENS_VIGNETTING, vignetting), autoCrop = boolean(AdjustmentField.LENS_AUTO_CROP, autoCrop),
                    manual = if (profile != null) profile != AdjustmentValue.Null else manual,
                    profileId = if (profile != null) profile.text?.takeUnless { it == LensSettings(manual = true).coreProfileId } else profileId) }
                if (lens.enabled && lens.manual && lens.profileId == null)
                    throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, AdjustmentField.LENS_PROFILE.id)
                if (lens.enabled) {
                    if (context.validateLens == null) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "target lens calibration unavailable")
                    context.validateLens.invoke(lens)
                }
                result = result.copy(lens = lens)
            }
        }
        return result.canonicalZeros()
    }
}
