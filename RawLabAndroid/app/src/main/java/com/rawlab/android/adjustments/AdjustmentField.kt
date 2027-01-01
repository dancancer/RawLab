package com.rawlab.android.adjustments

import com.rawlab.android.settings.ColorGradingZone

enum class AdjustmentField(val id: String) {
    LOOK("looks.reference"),
    STRENGTH("looks.strength"),
    OPTICAL_DIFFUSION("looks.optical_diffusion"),
    FILM_EMULSION("looks.film_emulsion"),
    EXPOSURE("light.exposure"),
    EXPOSURE_MODE("light.exposure_mode"),
    CONTRAST("light.contrast"),
    HIGHLIGHTS("light.highlights"),
    SHADOWS("light.shadows"),
    S_CURVE("light.s_curve"),
    CURVE("light.curve"),
    CURVE_APPLY_TO_LUMINOSITY("light.curve.apply_to_luminosity"),
    CURVE_PARAMETRIC("light.curve.parametric"),
    BLACK_POINT("tone.black_point"),
    WHITE_POINT("tone.white_point"),
    VIBRANCE("color.vibrance"),
    GRADING_SHADOWS("color.grading.shadows"), GRADING_MIDTONES("color.grading.midtones"), GRADING_HIGHLIGHTS("color.grading.highlights"),
    GRADING_GLOBAL("color.grading.global"),
    GRADING_BLENDING("color.grading.blending"),
    GRADING_BALANCE("color.grading.balance"),
    WHITE_BALANCE_MODE("color.white_balance.mode"),
    TEMPERATURE("color.white_balance.temperature_kelvin"),
    TINT("color.white_balance.tint"),
    HDR_TEMPERATURE("hdr.relative_temperature"),
    HDR_TINT("hdr.relative_tint"),
    SATURATION("color.saturation"),
    HSL_HUE_RED("color.hsl.hue.red"),
    HSL_HUE_ORANGE("color.hsl.hue.orange"),
    HSL_HUE_YELLOW("color.hsl.hue.yellow"),
    HSL_HUE_GREEN("color.hsl.hue.green"),
    HSL_HUE_AQUA("color.hsl.hue.aqua"),
    HSL_HUE_BLUE("color.hsl.hue.blue"),
    HSL_HUE_PURPLE("color.hsl.hue.purple"),
    HSL_HUE_MAGENTA("color.hsl.hue.magenta"),
    HSL_SATURATION_RED("color.hsl.saturation.red"),
    HSL_SATURATION_ORANGE("color.hsl.saturation.orange"),
    HSL_SATURATION_YELLOW("color.hsl.saturation.yellow"),
    HSL_SATURATION_GREEN("color.hsl.saturation.green"),
    HSL_SATURATION_AQUA("color.hsl.saturation.aqua"),
    HSL_SATURATION_BLUE("color.hsl.saturation.blue"),
    HSL_SATURATION_PURPLE("color.hsl.saturation.purple"),
    HSL_SATURATION_MAGENTA("color.hsl.saturation.magenta"),
    HSL_LIGHTNESS_RED("color.hsl.lightness.red"),
    HSL_LIGHTNESS_ORANGE("color.hsl.lightness.orange"),
    HSL_LIGHTNESS_YELLOW("color.hsl.lightness.yellow"),
    HSL_LIGHTNESS_GREEN("color.hsl.lightness.green"),
    HSL_LIGHTNESS_AQUA("color.hsl.lightness.aqua"),
    HSL_LIGHTNESS_BLUE("color.hsl.lightness.blue"),
    HSL_LIGHTNESS_PURPLE("color.hsl.lightness.purple"),
    HSL_LIGHTNESS_MAGENTA("color.hsl.lightness.magenta"),
    CALIBRATION_SHADOW_TINT("color.calibration.shadow_tint"),
    CALIBRATION_RED_HUE("color.calibration.red_hue"),
    CALIBRATION_RED_SATURATION("color.calibration.red_saturation"),
    CALIBRATION_GREEN_HUE("color.calibration.green_hue"),
    CALIBRATION_GREEN_SATURATION("color.calibration.green_saturation"),
    CALIBRATION_BLUE_HUE("color.calibration.blue_hue"),
    CALIBRATION_BLUE_SATURATION("color.calibration.blue_saturation"),
    POINT_COLOR("color.point_color"),
    SELECTIVE_COLOR("color.selective_color"),
    BW_ENABLED("color.bw.enabled"),
    BW_MIXER("color.bw.mixer"),
    VIGNETTE_AMOUNT("effects.vignette.amount"),
    VIGNETTE_MIDPOINT("effects.vignette.midpoint"),
    VIGNETTE_ROUNDNESS("effects.vignette.roundness"),
    VIGNETTE_FEATHER("effects.vignette.feather"),
    VIGNETTE_HIGHLIGHTS("effects.vignette.highlights"),
    GRAIN_AMOUNT("effects.grain.amount"),
    CLARITY("effects.clarity"), DEHAZE("effects.dehaze"), TEXTURE("effects.texture"),
    GRAIN_SIZE("effects.grain.size"),
    GRAIN_ROUGHNESS("effects.grain.roughness"),
    GRAIN_TONE_CURVE("effects.grain.tone_curve"),
    GRAIN_FORMAT_PRESET("effects.grain.format_preset"),
    HALATION_AMOUNT("effects.halation.amount"),
    HALATION_THRESHOLD("effects.halation.threshold"),
    HALATION_RADIUS("effects.halation.radius"),
    HALATION_HUE("effects.halation.hue"),
    BLOOM_AMOUNT("effects.bloom.amount"),
    BLOOM_THRESHOLD("effects.bloom.threshold"),
    BLOOM_RADIUS("effects.bloom.radius"),
    SHARPENING("detail.sharpening"),
    SHARPENING_LUMINANCE_V2("detail.sharpening.luminance_v2"),
    SHARPENING_RADIUS("detail.sharpening.radius"),
    SHARPENING_DETAIL("detail.sharpening.detail"),
    SHARPENING_MASKING("detail.sharpening.masking"),
    RAW_DENOISE("detail.denoise.raw_level"),
    POST_RGB_DENOISE("detail.denoise.post_rgb"),
    CHROMA_DENOISE("detail.denoise.chroma_mode"),
    WAVELET_DENOISE("detail.denoise.wavelet"),
    CROP_X("geometry.crop.x"),
    CROP_Y("geometry.crop.y"),
    CROP_WIDTH("geometry.crop.width"),
    CROP_HEIGHT("geometry.crop.height"),
    QUARTER_TURNS("geometry.quarter_turns"),
    FLIP_HORIZONTAL("geometry.flip_horizontal"),
    FLIP_VERTICAL("geometry.flip_vertical"),
    STRAIGHTEN("geometry.straighten_degrees"),
    PERSPECTIVE_HORIZONTAL("geometry.perspective.horizontal"),
    PERSPECTIVE_VERTICAL("geometry.perspective.vertical"),
    LENS_DISTORTION("geometry.lens.distortion"),
    LENS_TCA("geometry.lens.tca"),
    LENS_VIGNETTING("geometry.lens.vignetting"),
    LENS_AUTO_CROP("geometry.lens.auto_crop"),
    LENS_PROFILE("geometry.lens.profile_id"),
    LENS_DEFRINGE_PURPLE_AMOUNT("geometry.lens.defringe_purple_amount"),
    LENS_DEFRINGE_PURPLE_HUE("geometry.lens.defringe_purple_hue"),
    LENS_DEFRINGE_GREEN_AMOUNT("geometry.lens.defringe_green_amount"),
    LENS_DEFRINGE_GREEN_HUE("geometry.lens.defringe_green_hue"),
    HDR_PEAK_LIMIT("hdr.peak_limit_ev"),
    HDR_SDR_EXPOSURE("hdr.sdr_exposure_ev"),
    HDR_SDR_CONTRAST("hdr.sdr_contrast"),
    HDR_SDR_SATURATION("hdr.sdr_saturation"),
    HDR_LOOK("hdr.look"),
    HDR_CAMERA_DEVELOPMENT("hdr.camera_development");

    val spec: AdjustmentFieldDefinition get() = AdjustmentFieldSpec.requireById(id)
    val isHDRRelative get() = spec.protocol.isHDRRelative
    val isHDRRendition get() = spec.protocol.isHDRRendition
    val isHDROnly get() = spec.protocol.isHDROnly
    val group get() = spec.group
    val gradingZone: ColorGradingZone? get() = when (this) {
        GRADING_SHADOWS -> ColorGradingZone.SHADOWS; GRADING_MIDTONES -> ColorGradingZone.MIDTONES
        GRADING_HIGHLIGHTS -> ColorGradingZone.HIGHLIGHTS; else -> null
    }
    val hslLocation: Pair<Int, Int>? get() {
        val parts = id.split('.')
        if (parts.size != 4 || parts[1] != "hsl") return null
        return listOf("hue", "saturation", "lightness").indexOf(parts[2]) to
            listOf("red", "orange", "yellow", "green", "aqua", "blue", "purple", "magenta").indexOf(parts[3])
    }
    val scalarRange: ClosedFloatingPointRange<Double>? get() {
        val proto = spec.protocol
        return if (!proto.nullable && (proto.valueType == AdjustmentProtocolValueType.NUMBER || this == QUARTER_TURNS)) {
            proto.doubleRange
        } else null
    }

    companion object {
        val ANALOG = setOf(OPTICAL_DIFFUSION, FILM_EMULSION)
        fun withoutUnavailableAnalog(fields: Set<AdjustmentField>, analogAvailable: Boolean): Set<AdjustmentField> =
            if (analogAvailable) fields else fields - ANALOG
        val COMMON = entries.filterTo(linkedSetOf()) { it.group != "geometry" && !it.isHDROnly }
        val HDR_COMMON = setOf(EXPOSURE, CONTRAST, HIGHLIGHTS, SHADOWS, SATURATION, HDR_TEMPERATURE, HDR_TINT)
        val HDR_GEOMETRY = setOf(CROP_X, CROP_Y, CROP_WIDTH, CROP_HEIGHT, QUARTER_TURNS,
            FLIP_HORIZONTAL, FLIP_VERTICAL, STRAIGHTEN, PERSPECTIVE_HORIZONTAL, PERSPECTIVE_VERTICAL)
        val HDR_TONE = setOf(BLACK_POINT, WHITE_POINT, S_CURVE, CURVE)
        val HDR_COLOR = entries.filterTo(linkedSetOf()) { it == VIBRANCE || it.hslLocation != null || it.gradingZone != null }
        val HDR_V1_SUPPORTED = HDR_COMMON + HDR_GEOMETRY
        val HDR_V2_SUPPORTED = HDR_V1_SUPPORTED + HDR_TONE
        val HDR_RENDITION = entries.filterTo(linkedSetOf()) { it.isHDRRendition }
        val HDR_V3_SUPPORTED = HDR_V2_SUPPORTED + HDR_COLOR
        val HDR_EFFECTS = setOf(VIGNETTE_AMOUNT, VIGNETTE_MIDPOINT, VIGNETTE_ROUNDNESS, VIGNETTE_FEATHER,
            VIGNETTE_HIGHLIGHTS, GRAIN_AMOUNT, GRAIN_SIZE, GRAIN_ROUGHNESS)
        val HDR_DETAIL = setOf(SHARPENING, CLARITY, DEHAZE, POST_RGB_DENOISE)
        val HDR_V4_SUPPORTED = HDR_V3_SUPPORTED + HDR_RENDITION
        val HDR_V5_SUPPORTED = HDR_V4_SUPPORTED + HDR_EFFECTS
        val HDR_V6_SUPPORTED = HDR_V5_SUPPORTED + HDR_DETAIL
        val HDR_SUPPORTED = HDR_V6_SUPPORTED + HDR_LOOK
        val HDR_V9_TONE_EXTENSIONS = setOf(CURVE_APPLY_TO_LUMINOSITY, CURVE_PARAMETRIC)
        val HDR_V9_COLOR_EXTENSIONS = setOf(GRADING_GLOBAL, GRADING_BLENDING, GRADING_BALANCE)
        val HDR_V9_SUPPORTED = HDR_SUPPORTED + HDR_V9_TONE_EXTENSIONS + HDR_V9_COLOR_EXTENSIONS
        fun hdrTransferFields(cameraRAW: Boolean) = if (cameraRAW) HDR_V9_SUPPORTED + HDR_CAMERA_DEVELOPMENT else HDR_V9_SUPPORTED
        fun hdrSupported(version: Int) = when (version) {
            1 -> HDR_V1_SUPPORTED
            2 -> HDR_V2_SUPPORTED
            3 -> HDR_V3_SUPPORTED
            4 -> HDR_V4_SUPPORTED
            5 -> HDR_V5_SUPPORTED
            6 -> HDR_V6_SUPPORTED
            7, 8 -> HDR_SUPPORTED
            9, 10 -> HDR_V9_SUPPORTED
            else -> error("Unsupported HDR processing version")
        }
        val WHITE_BALANCE = setOf(WHITE_BALANCE_MODE, TEMPERATURE, TINT)
        val LENS = setOf(LENS_DISTORTION, LENS_TCA, LENS_VIGNETTING, LENS_AUTO_CROP, LENS_PROFILE)
        val DENOISE = setOf(RAW_DENOISE, POST_RGB_DENOISE, CHROMA_DENOISE, WAVELET_DENOISE)
        val BASE_OVERLAY_SCALARS = setOf(EXPOSURE, HIGHLIGHTS, SHADOWS)
        val RECIPE_DEPENDENCIES = setOf(LOOK, STRENGTH, EXPOSURE, CONTRAST, HIGHLIGHTS, SHADOWS, SATURATION) +
            WHITE_BALANCE + entries.filter { it.hslLocation != null }
        val REFINEMENT_SCALARS = setOf(S_CURVE, BLACK_POINT, WHITE_POINT, VIBRANCE, CLARITY, DEHAZE)
        val REFINEMENT_OBJECTS = setOf(CURVE, GRADING_SHADOWS, GRADING_MIDTONES, GRADING_HIGHLIGHTS)
        val V5_SIGNED_SCALARS = setOf(
            TEXTURE,
            CALIBRATION_SHADOW_TINT, CALIBRATION_RED_HUE, CALIBRATION_RED_SATURATION,
            CALIBRATION_GREEN_HUE, CALIBRATION_GREEN_SATURATION,
            CALIBRATION_BLUE_HUE, CALIBRATION_BLUE_SATURATION,
        )
        val V5_UNSIGNED_SCALARS = setOf(HALATION_AMOUNT, BLOOM_AMOUNT, GRAIN_AMOUNT)
        val V5_REFINEMENT_SCALARS = V5_SIGNED_SCALARS + V5_UNSIGNED_SCALARS
        val V5_CONFIG_FIELDS = setOf(
            CURVE_APPLY_TO_LUMINOSITY, GRADING_BLENDING, GRADING_BALANCE,
            HALATION_THRESHOLD, HALATION_RADIUS, HALATION_HUE,
            BLOOM_THRESHOLD, BLOOM_RADIUS,
            GRAIN_SIZE, GRAIN_ROUGHNESS, GRAIN_TONE_CURVE, GRAIN_FORMAT_PRESET,
        )
        fun recipeDependencies(version: Int): Set<AdjustmentField> = buildSet {
            if (version >= 6) {
                addAll(setOf(LOOK, STRENGTH, CONTRAST, SATURATION))
                addAll(entries.filter { it.hslLocation != null })
            } else {
                addAll(RECIPE_DEPENDENCIES)
            }
            if (version >= 4) {
                addAll(REFINEMENT_SCALARS)
                addAll(REFINEMENT_OBJECTS)
            }
            if (version >= 5) {
                addAll(V5_REFINEMENT_SCALARS)
                addAll(V5_CONFIG_FIELDS)
                add(SELECTIVE_COLOR)
            }
        }
        fun fromID(id: String) = entries.firstOrNull { it.id == id }
    }
}

sealed interface AdjustmentScope {
    val includeMasks: Boolean get() = false
    val includeHeal: Boolean get() = false
    val includeCaptureSharpening: Boolean get() = false

    data object All : AdjustmentScope
    data object Modified : AdjustmentScope
    data class Custom(
        val fields: Set<AdjustmentField>,
        override val includeMasks: Boolean = false,
        override val includeHeal: Boolean = false,
        override val includeCaptureSharpening: Boolean = false,
    ) : AdjustmentScope
    data class Full(
        val modifiedOnly: Boolean,
        override val includeMasks: Boolean = false,
        override val includeHeal: Boolean = false,
        override val includeCaptureSharpening: Boolean = false,
    ) : AdjustmentScope
}
