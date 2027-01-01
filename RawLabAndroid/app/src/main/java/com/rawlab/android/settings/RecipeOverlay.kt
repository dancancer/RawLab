package com.rawlab.android.settings

import com.rawlab.android.format.PhotoInputKind
import org.json.JSONObject
import kotlin.math.abs

data class RecipeOverlay(
    val id: String,
    val exposure: Float = 0f,
    val highlights: Float = 0f,
    val shadows: Float = 0f,
    val tint: Float = 0f,
) {
    init {
        require(id.isNotEmpty() && id.length <= 256 && id.none { it.code < 0x20 || it.code == 0x7F }) {
            "Invalid recipeOverlay.id"
        }
        require(exposure.isFinite() && exposure in -5f..5f) { "recipeOverlay.exposure out of range" }
        require(highlights.isFinite() && highlights in -1f..1f) { "recipeOverlay.highlights out of range" }
        require(shadows.isFinite() && shadows in -1f..1f) { "recipeOverlay.shadows out of range" }
        require(tint.isFinite() && tint in -150f..150f) { "recipeOverlay.tint out of range" }
    }

    fun canonicalZeros(): RecipeOverlay = copy(
        exposure = exposure.canonicalZero(),
        highlights = highlights.canonicalZero(),
        shadows = shadows.canonicalZero(),
        tint = tint.canonicalZero(),
    )

    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("exposure", exposure.canonicalZero().toDouble())
        .put("highlights", highlights.canonicalZero().toDouble())
        .put("shadows", shadows.canonicalZero().toDouble())
        .put("tint", tint.canonicalZero().toDouble())

    companion object {
        private val allowedKeys = setOf("id", "exposure", "highlights", "shadows", "tint")

        fun decode(obj: JSONObject): RecipeOverlay {
            val keys = obj.keys().asSequence().toSet()
            require(keys == allowedKeys) { "recipeOverlay must contain id, exposure, highlights, shadows, tint" }
            val rawId = obj.get("id")
            require(rawId is String) { "recipeOverlay.id must be a string" }
            fun num(key: String, range: ClosedFloatingPointRange<Double>): Float {
                val raw = obj.get(key)
                require(raw is Number && raw.toDouble().isFinite() && raw.toDouble() in range) {
                    "recipeOverlay.$key out of range"
                }
                return raw.toFloat().canonicalZero()
            }
            return RecipeOverlay(
                id = rawId,
                exposure = num("exposure", -5.0..5.0),
                highlights = num("highlights", -1.0..1.0),
                shadows = num("shadows", -1.0..1.0),
                tint = num("tint", -150.0..150.0),
            )
        }
    }
}

internal fun scaleOpticalDiffusionJson(raw: String?, strength: Float): String? {
    if (raw == null || strength == 1f) return raw
    val obj = JSONObject(raw)
    if (!obj.optBoolean("enabled", false)) return raw
    val s = strength.coerceIn(0f, 2f).toDouble()
    if (s == 0.0) {
        obj.put("enabled", false)
        if (obj.has("intensity") && !obj.isNull("intensity")) obj.put("intensity", 0.0)
        return obj.toString()
    }
    if (obj.has("intensity") && !obj.isNull("intensity")) {
        val scaled = (obj.getDouble("intensity") * s).coerceIn(0.0, 3.0).canonicalZero()
        obj.put("intensity", scaled)
    }
    return obj.toString()
}

internal fun scaleFilmEmulsionJson(raw: String?, strength: Float): String? {
    if (raw == null || strength == 1f) return raw
    val obj = JSONObject(raw)
    if (!obj.optBoolean("enabled", false)) return raw
    val s = strength.coerceIn(0f, 2f).toDouble()
    if (s == 0.0) {
        obj.put("enabled", false)
        if (obj.has("strength") && !obj.isNull("strength")) obj.put("strength", 0.0)
        return obj.toString()
    }
    if (obj.has("strength") && !obj.isNull("strength")) {
        val scaled = (obj.getDouble("strength") * s).coerceIn(0.0, 1.0).canonicalZero()
        obj.put("strength", scaled)
    }
    return obj.toString()
}

fun EditSettings.clearMasterRecipeOverlay(filmId: String = "neutral"): EditSettings = copy(
    film = filmId,
    recipeID = null,
    recipeOverlay = null,
    masterRecipeSettingsVersion = 3,
    strength = if (filmId == "neutral") 1f else strength,
    contrast = 1f,
    saturation = 1f,
    toneCurve = 0f,
    hsl = HslSettings(),
    blackPoint = 0f,
    whitePoint = 0f,
    vibrance = 0f,
    clarity = 0f,
    dehaze = 0f,
    texture = 0f,
    colorGrading = ColorGradingSettings(),
    curve = ToneCurveSettings(),
    calibration = CameraCalibrationSettings(),
    selectiveColor = SelectiveColorSettings(),
    filmOptics = FilmOpticsSettings(),
    effects = effects.resetEffects(vignette = false),
    opticalDiffusionJson = null,
    filmEmulsionJson = null,
).canonicalZeros()

fun EditSettings.hasNonOriginalRecipeBase(
    input: PhotoInputKind,
    asShotTemperature: Float? = null,
    asShotTint: Float? = null,
): Boolean {
    if (exposure != 0f || highlights != 0f || shadows != 0f) return true
    return if (input == PhotoInputKind.RAW) {
        if (customWb) {
            val tempChanged = asShotTemperature == null || abs(temperature - asShotTemperature) > 1e-4f
            val tintChanged = asShotTint == null || abs(tint - asShotTint) > 1e-4f
            tempChanged || tintChanged
        } else {
            isLegacyMasterRecipe && tint != 0f
        }
    } else {
        customWb || abs(temperature - 6500f) > 1e-4f || abs(tint) > 1e-4f
    }
}
