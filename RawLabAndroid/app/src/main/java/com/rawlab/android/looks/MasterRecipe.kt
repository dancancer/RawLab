package com.rawlab.android.looks

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentValue
import com.rawlab.android.adjustments.isValidFilmEmulsion
import com.rawlab.android.adjustments.isValidOpticalDiffusion
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.settings.CameraCalibrationSettings
import com.rawlab.android.settings.ColorGradingSettings
import com.rawlab.android.settings.ColorGradingWheel
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.FilmOpticsSettings
import com.rawlab.android.settings.GrainFormatPreset
import com.rawlab.android.settings.GrainToneCurve
import com.rawlab.android.settings.HslSettings
import com.rawlab.android.settings.PhotoEffectParameter
import com.rawlab.android.settings.RecipeOverlay
import com.rawlab.android.settings.SelectiveColorBand
import com.rawlab.android.settings.SelectiveColorBands
import com.rawlab.android.settings.SelectiveColorMethod
import com.rawlab.android.settings.SelectiveColorSettings
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.canonicalZero
import com.rawlab.android.settings.canonicalZeros

data class MasterRecipeGrainSettings(
    val amount: Float = 0f,
    val size: Float = 25f,
    val roughness: Float = 50f,
    val toneCurve: GrainToneCurve = GrainToneCurve.LEGACY,
    val formatPreset: GrainFormatPreset = GrainFormatPreset.CUSTOM,
) {
    init {
        require(amount.isFinite() && amount in PhotoEffectParameter.GRAIN_AMOUNT.range)
        require(size.isFinite() && size in PhotoEffectParameter.GRAIN_SIZE.range)
        require(roughness.isFinite() && roughness in PhotoEffectParameter.GRAIN_ROUGHNESS.range)
    }
}

data class MasterRecipeLegacyDefaults(
    val exposure: Float,
    val shadows: Float,
    val highlights: Float,
    val contrast: Float,
    val saturation: Float,
    val tint: Float,
)

data class MasterRecipe(val id: String, val name: String, val subtitle: String, val summary: String,
    val lutFileName: String?, val exposure: Float, val shadows: Float, val highlights: Float,
    val contrast: Float, val saturation: Float, val tint: Float, val hsl: HslSettings,
    val settingsVersion: Int = 3, val blackPoint: Float = 0f, val whitePoint: Float = 0f, val vibrance: Float = 0f,
    val clarity: Float = 0f, val dehaze: Float = 0f, val grading: ColorGradingSettings = ColorGradingSettings(),
    val curve: ToneCurveSettings = ToneCurveSettings(),
    val legacyLutFileName: String? = null,
    val texture: Float = 0f,
    val calibration: CameraCalibrationSettings = CameraCalibrationSettings(),
    val selectiveColor: SelectiveColorSettings = SelectiveColorSettings(),
    val filmOptics: FilmOpticsSettings = FilmOpticsSettings(),
    val grain: MasterRecipeGrainSettings = MasterRecipeGrainSettings(),
    val legacyDefaults: MasterRecipeLegacyDefaults? = null,
    val opticalDiffusionJson: String? = null,
    val filmEmulsionJson: String? = null,
    val retired: Boolean = false) {
    init {
        require(settingsVersion in 3..6)
        require(lutFileName == null || lutFileName.isNotEmpty())
        require(legacyLutFileName == null || legacyLutFileName.isNotEmpty())
        if (settingsVersion < 5) require(lutFileName != null) else require(lutFileName == null)
        require(listOf(blackPoint, whitePoint, vibrance, clarity, dehaze, texture).all { it.isFinite() && it in -100f..100f })
    }

    fun lutFileNameForVersion(version: Int = settingsVersion): String? =
        if (version >= 5) lutFileName else (legacyLutFileName ?: lutFileName)

    fun legacyLutFileNameResolved(): String? = legacyLutFileName ?: lutFileName

    fun isLookAvailable(version: Int = settingsVersion, existsCheck: (String) -> Boolean): Boolean {
        val fileName = lutFileNameForVersion(version) ?: return true
        return fileName.isNotEmpty() && existsCheck(fileName)
    }

    companion object {
        private val v4Keys = listOf("tone", "atmosphere", "grading", "curve")
        private val v5Keys = listOf("calibration", "selectiveColor", "filmOptics", "grain")
        private val v6Keys = listOf("opticalDiffusion", "filmEmulsion")
        private val calibrationAllowedKeys = setOf(
            "shadowTint", "redHue", "redSaturation", "greenHue", "greenSaturation", "blueHue", "blueSaturation",
        )
        private val selectiveColorAllowedBands = setOf(
            "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks",
        )
        private val selectiveColorAllowedComponents = setOf("cyan", "magenta", "yellow", "black")
        private val filmOpticsAllowedKeys = setOf(
            "halationAmount", "halationThreshold", "halationRadius", "halationHue",
            "bloomAmount", "bloomThreshold", "bloomRadius",
        )
        private val grainAllowedKeys = setOf("amount", "size", "roughness", "toneCurve", "formatPreset")

        fun load(context: Context): List<MasterRecipe> {
            val rows = JSONArray(context.assets.open("master-recipes.json").bufferedReader().use { it.readText() })
            val recipes = (0 until rows.length()).map { decode(rows.getJSONObject(it)) }
            require(recipes.size == 14 && recipes.map { it.id }.distinct().size == 14)
            return recipes
        }

        fun loadSelectable(context: Context): List<MasterRecipe> = load(context).selectable()

        fun decode(row: JSONObject): MasterRecipe {
            val version = if (row.has("settingsVersion")) row.getInt("settingsVersion") else 3
            require(version in 3..6 && (!row.has("settingsVersion") || row.getDouble("settingsVersion") == version.toDouble()))
            fun optionalNonEmptyString(key: String): String? {
                if (!row.has(key) || row.isNull(key)) return null
                val raw = row.get(key)
                require(raw is String && raw.isNotEmpty())
                return raw
            }
            val lutFileName = optionalNonEmptyString("lutFileName")
            val legacyLutFileName = optionalNonEmptyString("legacyLutFileName")
            if (version < 5) require(lutFileName != null) else require(lutFileName == null)
            val mixer = row.getJSONObject("hsl")
            val values = listOf("hue", "saturation", "lightness").flatMap { axis ->
                val array = mixer.getJSONArray(axis)
                require(array.length() == 8)
                (0 until 8).map { array.getDouble(it).toFloat() }
            }
            if (version == 3) require((v4Keys + v5Keys + v6Keys).none { row.has(it) && !row.isNull(it) })
            if (version == 4) require((v5Keys + v6Keys).none { row.has(it) && !row.isNull(it) })
            if (version == 5) require(v6Keys.none { row.has(it) && !row.isNull(it) })
            val tone = if (version >= 4) row.getJSONObject("tone") else null
            val atmosphere = if (version >= 4) row.getJSONObject("atmosphere") else null
            val grading = if (version >= 4) decodeGrading(row.getJSONObject("grading")) else ColorGradingSettings()
            fun control(group: JSONObject?, key: String, required: Boolean = true): Float {
                if (group == null) return 0f
                if (!required && (!group.has(key) || group.isNull(key))) return 0f
                val value = group.getDouble(key)
                require(value.isFinite() && value in -100.0..100.0)
                return value.toFloat()
            }
            val calibration = if (version >= 5) decodeCalibration(row.getJSONObject("calibration")) else CameraCalibrationSettings()
            val selectiveColor = if (version >= 5) decodeSelectiveColor(row.getJSONObject("selectiveColor")) else SelectiveColorSettings()
            val filmOptics = if (version >= 5) decodeFilmOptics(row.getJSONObject("filmOptics")) else FilmOpticsSettings()
            val grain = if (version >= 5) decodeGrain(row.getJSONObject("grain")) else MasterRecipeGrainSettings()
            val legacyDefaults = decodeLegacyDefaults(row)
            val opticalDiffusionJson = if (version >= 6) optionalAnalogJson(row, "opticalDiffusion") { it.isValidOpticalDiffusion() } else null
            val filmEmulsionJson = if (version >= 6) optionalAnalogJson(row, "filmEmulsion") { it.isValidFilmEmulsion() } else null
            val retired = if (row.has("retired") && !row.isNull("retired")) {
                val raw = row.get("retired")
                require(raw is Boolean) { "retired must be a boolean" }
                raw
            } else false
            return MasterRecipe(row.getString("id"), row.getString("name"), row.getString("subtitle"),
                row.getString("summary"), lutFileName, row.getDouble("exposureDelta").toFloat(),
                row.getDouble("shadowsDelta").toFloat() / 100, row.getDouble("highlightsDelta").toFloat() / 100,
                row.getDouble("contrastDelta").toFloat() / 100, row.getDouble("saturationDelta").toFloat() / 100,
                row.getDouble("tintDelta").toFloat(), HslSettings(values), version,
                control(tone, "blackPoint"), control(tone, "whitePoint"), control(tone, "vibrance"),
                control(atmosphere, "clarity"), control(atmosphere, "dehaze"),
                grading,
                if (version >= 4) ToneCurveSettings.decode(row.getJSONObject("curve")) else ToneCurveSettings(),
                legacyLutFileName = legacyLutFileName,
                texture = control(atmosphere, "texture", required = false),
                calibration = calibration,
                selectiveColor = selectiveColor,
                filmOptics = filmOptics,
                grain = grain,
                legacyDefaults = legacyDefaults,
                opticalDiffusionJson = opticalDiffusionJson,
                filmEmulsionJson = filmEmulsionJson,
                retired = retired)
        }

        private fun optionalDouble(obj: JSONObject, key: String, defaultValue: Float): Float {
            if (!obj.has(key) || obj.isNull(key)) return defaultValue
            val value = obj.getDouble(key)
            require(value.isFinite())
            return value.toFloat()
        }

        private fun decodeGrading(gradingObj: JSONObject): ColorGradingSettings {
            fun decodeWheel(obj: JSONObject): ColorGradingWheel {
                val lum = if (obj.has("luminance") && !obj.isNull("luminance")) obj.getDouble("luminance") else 0.0
                return ColorGradingWheel.fromNumbers(obj.getDouble("hue"), obj.getDouble("saturation"), lum)
            }
            fun wheel(zone: String): ColorGradingWheel = decodeWheel(gradingObj.getJSONObject(zone))
            val globalWheel = if (gradingObj.has("global") && !gradingObj.isNull("global")) {
                decodeWheel(gradingObj.getJSONObject("global"))
            } else ColorGradingWheel()
            val blending = if (gradingObj.has("blending") && !gradingObj.isNull("blending")) {
                gradingObj.getDouble("blending").toFloat()
            } else 50f
            val balance = if (gradingObj.has("balance") && !gradingObj.isNull("balance")) {
                gradingObj.getDouble("balance").toFloat()
            } else 0f
            return ColorGradingSettings(wheel("shadows"), wheel("midtones"), wheel("highlights"), globalWheel, blending, balance)
        }

        private fun decodeCalibration(cal: JSONObject): CameraCalibrationSettings {
            require(cal.keys().asSequence().all { it in calibrationAllowedKeys })
            return CameraCalibrationSettings(
                shadowTint = optionalDouble(cal, "shadowTint", 0f),
                redHue = optionalDouble(cal, "redHue", 0f),
                redSaturation = optionalDouble(cal, "redSaturation", 0f),
                greenHue = optionalDouble(cal, "greenHue", 0f),
                greenSaturation = optionalDouble(cal, "greenSaturation", 0f),
                blueHue = optionalDouble(cal, "blueHue", 0f),
                blueSaturation = optionalDouble(cal, "blueSaturation", 0f),
            )
        }

        private fun decodeSelectiveColor(sc: JSONObject): SelectiveColorSettings {
            require(sc.keys().asSequence().all { it == "method" || it == "bands" })
            val method = SelectiveColorMethod.fromWire(
                if (sc.has("method") && !sc.isNull("method")) sc.getString("method") else null,
            )
            val bandsObj = if (sc.has("bands") && !sc.isNull("bands")) sc.getJSONObject("bands") else JSONObject()
            require(bandsObj.keys().asSequence().all { it in selectiveColorAllowedBands })
            fun decodeBand(name: String): SelectiveColorBand {
                if (!bandsObj.has(name) || bandsObj.isNull(name)) return SelectiveColorBand()
                val b = bandsObj.getJSONObject(name)
                require(b.keys().asSequence().all { it in selectiveColorAllowedComponents })
                return SelectiveColorBand(
                    cyan = optionalDouble(b, "cyan", 0f),
                    magenta = optionalDouble(b, "magenta", 0f),
                    yellow = optionalDouble(b, "yellow", 0f),
                    black = optionalDouble(b, "black", 0f),
                )
            }
            return SelectiveColorSettings(
                method = method,
                bands = SelectiveColorBands(
                    reds = decodeBand("reds"), yellows = decodeBand("yellows"), greens = decodeBand("greens"),
                    cyans = decodeBand("cyans"), blues = decodeBand("blues"), magentas = decodeBand("magentas"),
                    whites = decodeBand("whites"), neutrals = decodeBand("neutrals"), blacks = decodeBand("blacks"),
                ),
            )
        }

        private fun decodeFilmOptics(optics: JSONObject): FilmOpticsSettings {
            require(optics.keys().asSequence().all { it in filmOpticsAllowedKeys })
            return FilmOpticsSettings(
                halationAmount = optionalDouble(optics, "halationAmount", 0f),
                halationThreshold = optionalDouble(optics, "halationThreshold", 75f),
                halationRadius = optionalDouble(optics, "halationRadius", 35f),
                halationHue = optionalDouble(optics, "halationHue", 0f),
                bloomAmount = optionalDouble(optics, "bloomAmount", 0f),
                bloomThreshold = optionalDouble(optics, "bloomThreshold", 70f),
                bloomRadius = optionalDouble(optics, "bloomRadius", 40f),
            )
        }

        private fun decodeGrain(g: JSONObject): MasterRecipeGrainSettings {
            require(g.keys().asSequence().all { it in grainAllowedKeys })
            return MasterRecipeGrainSettings(
                amount = optionalDouble(g, "amount", 0f),
                size = optionalDouble(g, "size", 25f),
                roughness = optionalDouble(g, "roughness", 50f),
                toneCurve = GrainToneCurve.fromWire(if (g.has("toneCurve") && !g.isNull("toneCurve")) g.getString("toneCurve") else null),
                formatPreset = GrainFormatPreset.fromWire(if (g.has("formatPreset") && !g.isNull("formatPreset")) g.getString("formatPreset") else null),
            )
        }

        private fun decodeLegacyDefaults(row: JSONObject): MasterRecipeLegacyDefaults? {
            if (!row.has("legacyDefaults") || row.isNull("legacyDefaults")) return null
            val ld = row.getJSONObject("legacyDefaults")
            return MasterRecipeLegacyDefaults(
                exposure = ld.getDouble("exposureDelta").toFloat(),
                shadows = ld.getDouble("shadowsDelta").toFloat() / 100f,
                highlights = ld.getDouble("highlightsDelta").toFloat() / 100f,
                contrast = ld.getDouble("contrastDelta").toFloat() / 100f,
                saturation = ld.getDouble("saturationDelta").toFloat() / 100f,
                tint = ld.getDouble("tintDelta").toFloat(),
            )
        }

        private fun optionalAnalogJson(row: JSONObject, key: String, validate: (AdjustmentValue) -> Boolean): String? {
            if (!row.has(key) || row.isNull(key)) return null
            val raw = row.get(key)
            require(raw is JSONObject) { "$key must be a JSON object" }
            val json = raw.toString()
            require(validate(AdjustmentPayload.decodeJsonObject(json))) { "Invalid $key" }
            return json
        }
    }
}

fun List<MasterRecipe>.selectable(): List<MasterRecipe> = filterNot { it.retired }

fun List<MasterRecipe>.findById(id: String?): MasterRecipe? = if (id == null) null else firstOrNull { it.id == id }

fun EditSettings.applyRecipe(recipe: MasterRecipe, isRaw: Boolean = true): EditSettings {
    require(!recipe.retired) { "Master recipe ${recipe.id} is retired and cannot be newly applied" }
    if (recipe.settingsVersion >= 6) {
        val base = if (isLegacyMasterRecipe) {
            val keepCustomTemp = isRaw && customWb
            copy(
                exposure = 0f,
                highlights = 0f,
                shadows = 0f,
                customWb = keepCustomTemp,
                temperature = if (keepCustomTemp) temperature else 6500f,
                tint = 0f,
            )
        } else this
        val overlay = RecipeOverlay(
            id = recipe.id,
            exposure = recipe.exposure,
            highlights = (-recipe.highlights).canonicalZero(),
            shadows = recipe.shadows,
            tint = recipe.tint,
        ).canonicalZeros()
        return base.copy(
            film = "neutral",
            recipeID = recipe.id,
            strength = 1f,
            masterRecipeSettingsVersion = recipe.settingsVersion,
            recipeOverlay = overlay,
            contrast = 1f + recipe.contrast,
            saturation = 1f + recipe.saturation,
            hsl = recipe.hsl,
            blackPoint = recipe.blackPoint,
            whitePoint = recipe.whitePoint,
            vibrance = recipe.vibrance,
            clarity = recipe.clarity,
            dehaze = recipe.dehaze,
            colorGrading = recipe.grading,
            curve = recipe.curve,
            toneCurve = 0f,
            texture = recipe.texture,
            calibration = recipe.calibration,
            selectiveColor = recipe.selectiveColor,
            filmOptics = recipe.filmOptics,
            effects = effects.copy(
                grainAmount = recipe.grain.amount,
                grainSize = recipe.grain.size,
                grainRoughness = recipe.grain.roughness,
                grainToneCurve = recipe.grain.toneCurve,
                grainFormatPreset = recipe.grain.formatPreset,
            ),
            opticalDiffusionJson = recipe.opticalDiffusionJson,
            filmEmulsionJson = recipe.filmEmulsionJson,
        ).canonicalZeros()
    }
    val applied = copy(film = "neutral", recipeID = recipe.id, strength = 1f, masterRecipeSettingsVersion = recipe.settingsVersion,
        recipeOverlay = null,
        exposure = recipe.exposure, shadows = recipe.shadows, highlights = (-recipe.highlights).canonicalZero(),
        contrast = 1f + recipe.contrast, saturation = 1f + recipe.saturation, tint = recipe.tint, hsl = recipe.hsl)
    if (recipe.settingsVersion < 4) return applied
    val v4 = applied.copy(blackPoint = recipe.blackPoint,
        whitePoint = recipe.whitePoint, vibrance = recipe.vibrance, clarity = recipe.clarity, dehaze = recipe.dehaze,
        colorGrading = recipe.grading, curve = recipe.curve, toneCurve = 0f)
    if (recipe.settingsVersion < 5) return v4
    return v4.copy(
        texture = recipe.texture,
        calibration = recipe.calibration,
        selectiveColor = recipe.selectiveColor,
        filmOptics = recipe.filmOptics,
        effects = effects.copy(
            grainAmount = recipe.grain.amount,
            grainSize = recipe.grain.size,
            grainRoughness = recipe.grain.roughness,
            grainToneCurve = recipe.grain.toneCurve,
            grainFormatPreset = recipe.grain.formatPreset,
        ),
    )
}

fun EditSettings.applyRecipeFromOriginal(
    recipe: MasterRecipe,
    asShotTemperature: Float? = null,
    asShotTint: Float? = null,
    isRaw: Boolean = true,
): EditSettings {
    require(!recipe.retired) { "Master recipe ${recipe.id} is retired and cannot be newly applied" }
    val resetBase = copy(
        exposure = 0f,
        highlights = 0f,
        shadows = 0f,
        customWb = false,
        temperature = if (isRaw) (asShotTemperature ?: 6500f) else 6500f,
        tint = if (isRaw) (asShotTint ?: 0f) else 0f,
    )
    return resetBase.applyRecipe(recipe, isRaw = isRaw)
}

private val recipeTitles = mapOf(
    "hamada_daylight_v2" to R.string.recipe_name_hamada_daylight_v2,
    "takashi_yasui_zen" to R.string.recipe_name_takashi_yasui_zen,
    "takahiro_sakai_blue" to R.string.recipe_name_takahiro_sakai_blue,
)

private val recipeSubtitles = mapOf(
    "hamada_daylight_v2" to R.string.recipe_subtitle_hamada_daylight_v2,
    "takashi_yasui_zen" to R.string.recipe_subtitle_takashi_yasui_zen,
    "takahiro_sakai_blue" to R.string.recipe_subtitle_takahiro_sakai_blue,
    "withluke_epic" to R.string.recipe_subtitle_withluke_epic,
    "daniel_casson_autumn" to R.string.recipe_subtitle_daniel_casson_autumn,
    "billy_dinh_cinema" to R.string.recipe_subtitle_billy_dinh_cinema,
    "rkrkrk_cyberpunk" to R.string.recipe_subtitle_rkrkrk_cyberpunk,
    "samalive_vintage" to R.string.recipe_subtitle_samalive_vintage,
    "iwona_fairy_tale" to R.string.recipe_subtitle_iwona_fairy_tale,
    "cinestill_800t" to R.string.recipe_subtitle_cinestill_800t,
    "wilson_lee_golden" to R.string.recipe_subtitle_wilson_lee_golden,
    "luizclas_portrait" to R.string.recipe_subtitle_luizclas_portrait,
    "ivan_ivanchenko_twilight" to R.string.recipe_subtitle_ivan_ivanchenko_twilight,
    "jungraphy_neon" to R.string.recipe_subtitle_jungraphy_neon,
)

val MasterRecipe.localizedName: String get() = recipeTitles[id]?.let(AppStrings::text) ?: name

val MasterRecipe.localizedSubtitle: String get() = recipeSubtitles[id]?.let(AppStrings::text) ?: subtitle
