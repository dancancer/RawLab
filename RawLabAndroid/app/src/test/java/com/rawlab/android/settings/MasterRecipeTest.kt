package com.rawlab.android.settings

import org.junit.Assert.*
import org.junit.Test
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.applyRecipe
import com.rawlab.android.looks.findById
import com.rawlab.android.looks.selectable

class MasterRecipeTest {
    @Test fun refinedCatalogAppliesAndPersistsEditableControls() {
        val recipe = MasterRecipe.decode(org.json.JSONObject(java.io.File("../../Shared/fixtures/master-recipe-v4.json").readText()))
        val applied = EditSettings(blackPoint = -20f, clarity = -40f, toneCurve = .35f,
            temperature = 8000f, sharpening = .75f).applyRecipe(recipe)
        assertEquals(50f, applied.blackPoint); assertEquals(-60f, applied.whitePoint); assertEquals(15f, applied.vibrance)
        assertEquals(12f, applied.clarity); assertEquals(-6f, applied.dehaze)
        assertEquals(ColorGradingWheel(210f, 8f), applied.colorGrading.shadows)
        assertEquals(ToneCurveMode.CUSTOM, applied.curve.mode); assertEquals(5, applied.curve.points.size)
        assertEquals(0f, applied.toneCurve); assertEquals(8000f, applied.temperature); assertEquals(.75f, applied.sharpening)
        assertEquals(applied, SettingsCodec.decode(SettingsCodec.encode(applied)))
        assertEquals(4, applied.masterRecipeSettingsVersion)
        for (strength in listOf(0f, .5f, 1f, 2f)) {
            val state = applied.copy(strength = strength)
            assertEquals((50f * strength).coerceIn(-100f, 100f), state.renderBlackPoint)
            assertEquals((-60f * strength).coerceIn(-100f, 100f).canonicalZero(), state.renderWhitePoint)
            assertEquals(15f * strength, state.renderVibrance)
            assertEquals(12f * strength, state.renderClarity); assertEquals((-6f * strength).canonicalZero(), state.renderDehaze)
            assertEquals(ColorGradingWheel(210f, 8f * strength), state.renderColorGrading.shadows)
            assertTrue(strength != 0f || state.renderCurve.isIdentity)
            assertEquals(50f, state.blackPoint); assertEquals(5, state.curve.points.size)
            assertEquals(state, SettingsCodec.decode(SettingsCodec.encode(state)))
            val removed = state.selectFilm("neutral", 8f, 5300f)
            assertNull(removed.recipeID)
            assertEquals(state.renderBlackPoint, removed.blackPoint); assertEquals(state.renderWhitePoint, removed.whitePoint)
            assertEquals(state.renderVibrance, removed.vibrance); assertEquals(state.renderClarity, removed.clarity)
            assertEquals(state.renderDehaze, removed.dehaze); assertEquals(state.renderCurve, removed.curve)
            assertEquals(state.renderColorGrading, removed.colorGrading); assertEquals(state.renderHsl, removed.hsl)
            assertEquals(state.exposure * strength, removed.exposure)
        }
        assertThrows(IllegalArgumentException::class.java) { applied.copy(exposure = 4f, strength = 2f).selectFilm("neutral", 8f, 5300f) }
        val legacy = org.json.JSONObject(SettingsCodec.encode(applied.copy(strength = 2f)).removePrefix("v3:"))
        legacy.getJSONObject("settings").remove("masterRecipeSettingsVersion")
        val old = SettingsCodec.decode("v3:$legacy")
        assertEquals(3, old.masterRecipeSettingsVersion); assertEquals(old.blackPoint, old.renderBlackPoint)
        assertEquals(old.curve, old.renderCurve); assertEquals(old.colorGrading, old.renderColorGrading)
        legacy.getJSONObject("settings").put("masterRecipeSettingsVersion", 7)
        assertThrows(IllegalArgumentException::class.java) { SettingsCodec.decode("v3:$legacy") }
        val flat = ToneCurveSettings(ToneCurveMode.CUSTOM, listOf(ToneCurvePoint(0.0, 0.0),
            ToneCurvePoint(.2, .8), ToneCurvePoint(.4, .8), ToneCurvePoint(1.0, 1.0)))
        assertEquals(listOf(0.0, 1.0, 1.0, 1.0), flat.scaled(2f).points.map { it.y })
    }
    @Test fun leavingRecipeRequiresCalibrationOnlyWhenWhiteBalanceContributes() {
        for (cameraTint in listOf(null, Float.NaN, Float.POSITIVE_INFINITY, Float.NEGATIVE_INFINITY)) {
            for (filmID in listOf("neutral", "provia")) {
                val neutral = EditSettings(recipeID = "takashi_yasui_zen").selectFilm(filmID, cameraTint)
                assertNull(neutral.recipeID); assertEquals(filmID, neutral.film)
                assertEquals(0f, neutral.tint); assertFalse(neutral.customWb)
                for (source in listOf(EditSettings(recipeID = "takashi_yasui_zen", tint = 2f),
                    EditSettings(recipeID = "takashi_yasui_zen", customWb = true, temperature = 8000f, tint = 24f))) {
                    assertThrows(IllegalArgumentException::class.java) { source.selectFilm(filmID, cameraTint) }
                }
            }
        }
        val raster = EditSettings(recipeID = "takashi_yasui_zen", tint = 5f, strength = .5f,
            masterRecipeSettingsVersion = 4, blackPoint = 40f)
            .selectFilm("neutral", input = com.rawlab.android.format.PhotoInputKind.RASTER)
        assertNull(raster.recipeID); assertEquals(20f, raster.blackPoint)
    }

    @Test fun applicationScalingAndFrozenSettingsMatchMac() {
        val hsl = HslSettings().withValue(1, 4, 4f)
        val recipe = MasterRecipe("hamada_daylight_v2", "Hamada", "daylight", "daylight", "hamada_daylight_pro_v2.cube",
            .4f, .2f, -.15f, -.15f, -.08f, 5f, hsl)
        val applied = EditSettings(film = "velvia", exposure = 2f, tint = 80f, temperature = 8000f, sharpening = .75f,
            hsl = HslSettings().withValue(0, 7, 80f)).applyRecipe(recipe)
        assertEquals(recipe.id, applied.recipeID); assertEquals("neutral", applied.film)
        assertEquals(.4f, applied.exposure); assertEquals(hsl, applied.hsl)
        assertEquals(8000f, applied.temperature); assertEquals(.75f, applied.sharpening)
        val edited = applied.copy(hsl = hsl.withValue(0, 7, 37f).withValue(1, 5, -80f))
        for (strength in listOf(0f, .5f, 1f, 2f)) {
            val state = edited.copy(strength = strength)
            assertEquals(37f * strength, state.renderHsl.value(0, 7))
            assertEquals(if (strength == 0f) 0f else (-80f * strength).coerceIn(-100f, 100f), state.renderHsl.value(1, 5))
            assertEquals(edited.hsl, state.hsl)
            assertEquals(state, SettingsCodec.decode(SettingsCodec.encode(state)))
        }
        val directory = java.nio.file.Files.createTempDirectory("recipe-edits").toFile()
        try {
            val identity = PhotoIdentity("recipe-photo")
            EditStore(directory).save(identity, edited.copy(strength = .5f))
            assertEquals(18.5f, EditStore(directory).load(identity)!!.renderHsl.value(0, 7))
        } finally { directory.deleteRecursively() }
        val film = edited.selectFilm("provia", 8f, 5300f)
        assertNull(film.recipeID); assertEquals(13f, film.tint); assertTrue(film.customWb)
        assertEquals(film.hsl, film.copy(strength = 0f).renderHsl)
    }

    @Test fun bundledCatalogDecodesAllFourteenRecipesWithThirteenSelectableV6AndOneRetired() {
        val rows = org.json.JSONArray(java.io.File("../../Shared/master-recipes.json").readText())
        val recipes = (0 until rows.length()).map { MasterRecipe.decode(rows.getJSONObject(it)) }
        assertEquals(14, recipes.size)
        assertEquals(14, recipes.map { it.id }.distinct().size)
        val selectable = recipes.selectable()
        assertEquals(13, selectable.size)
        assertFalse(selectable.any { it.id == "cinestill_800t" })
        val retired = requireNotNull(recipes.findById("cinestill_800t"))
        assertTrue(retired.retired)
        assertEquals(5, retired.settingsVersion)
        assertNull(retired.lutFileName)
        assertEquals("cinestill_800t.cube", retired.legacyLutFileName)
        assertNotNull(retired.legacyDefaults)
        for (recipe in selectable) {
            assertFalse("${recipe.id} must not be retired", recipe.retired)
            assertEquals("${recipe.id} must be v6", 6, recipe.settingsVersion)
            assertNull("${recipe.id} v6 lutFileName must be null", recipe.lutFileName)
            assertFalse("${recipe.id} legacyLutFileName must be non-empty", recipe.legacyLutFileName.isNullOrEmpty())
            assertNull(recipe.lutFileNameForVersion(6))
            assertNull(recipe.lutFileNameForVersion(5))
            assertEquals(recipe.legacyLutFileName, recipe.lutFileNameForVersion(4))
            assertEquals(recipe.legacyLutFileName, recipe.legacyLutFileNameResolved())
            assertTrue(recipe.isLookAvailable(6) { false })
            assertTrue(recipe.isLookAvailable(4) { it == recipe.legacyLutFileName })
            assertFalse(recipe.isLookAvailable(4) { false })
            assertNotNull("${recipe.id} should decode legacyDefaults", recipe.legacyDefaults)
        }
        val invalidV4NullLut = org.json.JSONObject(java.io.File("../../Shared/fixtures/master-recipe-v4.json").readText())
            .put("lutFileName", org.json.JSONObject.NULL)
        assertThrows(IllegalArgumentException::class.java) { MasterRecipe.decode(invalidV4NullLut) }
        val invalidV5MissingGrain = org.json.JSONObject(java.io.File("../../Shared/fixtures/master-recipe-v5.json").readText())
        invalidV5MissingGrain.remove("grain")
        assertThrows(Exception::class.java) { MasterRecipe.decode(invalidV5MissingGrain) }
        val invalidV5NonNullLut = org.json.JSONObject(java.io.File("../../Shared/fixtures/master-recipe-v5.json").readText())
            .put("lutFileName", "takashi_yasui_zen.cube")
        assertThrows(IllegalArgumentException::class.java) { MasterRecipe.decode(invalidV5NonNullLut) }
        val invalidV7 = org.json.JSONObject(java.io.File("../../Shared/fixtures/master-recipe-v5.json").readText())
            .put("settingsVersion", 7)
        assertThrows(IllegalArgumentException::class.java) { MasterRecipe.decode(invalidV7) }
    }

    @Test fun v5FixtureAppliesPreservesVignetteAndIndependentControlsAndScalesAllV5Groups() {
        val recipe = MasterRecipe.decode(org.json.JSONObject(java.io.File("../../Shared/fixtures/master-recipe-v5.json").readText()))
        assertEquals(5, recipe.settingsVersion)
        assertNull(recipe.lutFileName)
        assertEquals("takashi_yasui_zen.cube", recipe.legacyLutFileName)
        assertEquals(6f, recipe.texture)
        assertEquals(CameraCalibrationSettings(-4f, 8f, 4f, 12f, -10f, -14f, 8f), recipe.calibration)
        assertTrue(recipe.curve.applyToLuminosity)
        assertEquals(ToneCurveMode.CUSTOM, recipe.curve.channels.blue.mode)
        assertEquals(SelectiveColorMethod.RELATIVE, recipe.selectiveColor.method)
        assertEquals(SelectiveColorBand(6f, 0f, -4f, 4f), recipe.selectiveColor.bands.blacks)
        assertEquals(SelectiveColorBand(-6f, 4f, 6f, 2f), recipe.selectiveColor.bands.reds)
        assertEquals(SelectiveColorBand(), recipe.selectiveColor.bands.greens)
        assertEquals(-4f, recipe.grading.shadows.luminance)
        assertEquals(4f, recipe.grading.highlights.luminance)
        assertEquals(42f, recipe.grading.blending)
        assertEquals(-12f, recipe.grading.balance)
        assertEquals(FilmOpticsSettings(12f, 78f, 36f, -8f, 10f, 80f, 40f), recipe.filmOptics)
        assertEquals(10f, recipe.grain.amount)
        assertEquals(18f, recipe.grain.size)
        assertEquals(65f, recipe.grain.roughness)
        assertEquals(GrainToneCurve.NEGATIVE_ASYMMETRIC, recipe.grain.toneCurve)
        assertEquals(GrainFormatPreset.FILM_135, recipe.grain.formatPreset)

        val existingPointColor = PointColorSettings(listOf(PointColorSwatch(srcHue = 30f, hueShift = 10f)))
        val existingBw = BwMixerSettings(enabled = true, mixer = BwMixerWeights(red = 25f))
        val existingSharpenV2 = SharpenV2Settings(luminanceV2 = true, radius = 1.5f, detail = 40f, masking = 15f)
        val existingDenoise = DenoiseSettings(enabled = true, luma = 12f, chroma = 55f, coarse = 60f)
        val existingLens = LensSettings(distortion = true, tca = true, defringePurpleAmount = 20f)
        val existingGeometry = com.rawlab.android.geometry.GeometrySettings(straightenDegrees = 2.5f)
        val existingMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "m1", name = "Sky")))
        val existingHeal = SpotHealSettings(listOf(SpotHealItem(id = "h1", target = MaskPoint(0.5f, 0.5f))))
        val starting = EditSettings(
            film = "velvia",
            temperature = 7800f,
            sharpening = 0.8f,
            sharpenV2 = existingSharpenV2,
            denoise = existingDenoise,
            lens = existingLens,
            geometry = existingGeometry,
            localMasks = existingMasks,
            spotHeal = existingHeal,
            pointColor = existingPointColor,
            bwMixer = existingBw,
            effects = PhotoEffectsSettings(
                vignetteAmount = -40f, vignetteMidpoint = 35f, vignetteRoundness = 20f,
                vignetteFeather = 70f, vignetteHighlights = 30f,
                grainAmount = 80f, grainSize = 90f, grainRoughness = 10f,
            ),
        )
        val applied = starting.applyRecipe(recipe)
        assertEquals(5, applied.masterRecipeSettingsVersion)
        assertEquals(recipe.id, applied.recipeID)
        assertEquals("neutral", applied.film)
        assertTrue(applied.hasLook)
        assertFalse(applied.requiresLutFile)
        assertFalse(applied.requiresLutFile(listOf(recipe)))
        assertTrue(applied.copy(masterRecipeSettingsVersion = 4).requiresLutFile)
        assertTrue(applied.copy(masterRecipeSettingsVersion = 4).requiresLutFile(listOf(recipe)))
        assertTrue(EditSettings(film = "recipe-lut:${recipe.id}").requiresLutFile)
        assertTrue(EditSettings(film = "velvia").requiresLutFile)
        assertFalse(EditSettings().requiresLutFile)

        assertEquals(recipe.texture, applied.texture)
        assertEquals(recipe.calibration, applied.calibration)
        assertEquals(recipe.selectiveColor, applied.selectiveColor)
        assertEquals(recipe.filmOptics, applied.filmOptics)
        assertEquals(recipe.curve, applied.curve)
        assertEquals(recipe.grading, applied.colorGrading)
        assertEquals(10f, applied.effects.grainAmount)
        assertEquals(18f, applied.effects.grainSize)
        assertEquals(65f, applied.effects.grainRoughness)
        assertEquals(GrainToneCurve.NEGATIVE_ASYMMETRIC, applied.effects.grainToneCurve)
        assertEquals(GrainFormatPreset.FILM_135, applied.effects.grainFormatPreset)
        assertEquals(-40f, applied.effects.vignetteAmount)
        assertEquals(35f, applied.effects.vignetteMidpoint)
        assertEquals(20f, applied.effects.vignetteRoundness)
        assertEquals(70f, applied.effects.vignetteFeather)
        assertEquals(30f, applied.effects.vignetteHighlights)
        assertEquals(7800f, applied.temperature)
        assertEquals(0.8f, applied.sharpening)
        assertEquals(existingSharpenV2, applied.sharpenV2)
        assertEquals(existingDenoise, applied.denoise)
        assertEquals(existingLens, applied.lens)
        assertEquals(existingGeometry, applied.geometry)
        assertEquals(existingMasks, applied.localMasks)
        assertEquals(existingHeal, applied.spotHeal)
        assertEquals(existingPointColor, applied.pointColor)
        assertEquals(existingBw, applied.bwMixer)

        assertEquals(applied, SettingsCodec.decode(SettingsCodec.encode(applied)))

        for (strength in listOf(0f, 0.5f, 1f, 1.5f, 2f)) {
            val state = applied.copy(strength = strength)
            assertEquals((6f * strength).canonicalZero(), state.renderTexture)
            assertEquals((-4f * strength).canonicalZero(), state.renderCalibration.shadowTint)
            assertEquals((8f * strength).canonicalZero(), state.renderCalibration.redHue)
            assertEquals((4f * strength).canonicalZero(), state.renderCalibration.redSaturation)
            assertEquals((12f * strength).canonicalZero(), state.renderCalibration.greenHue)
            assertEquals((-10f * strength).canonicalZero(), state.renderCalibration.greenSaturation)
            assertEquals((-14f * strength).canonicalZero(), state.renderCalibration.blueHue)
            assertEquals((8f * strength).canonicalZero(), state.renderCalibration.blueSaturation)
            assertEquals(SelectiveColorMethod.RELATIVE, state.renderSelectiveColor.method)
            assertEquals((6f * strength).canonicalZero(), state.renderSelectiveColor.bands.blacks.cyan)
            assertEquals((-4f * strength).canonicalZero(), state.renderSelectiveColor.bands.blacks.yellow)
            assertEquals((-6f * strength).canonicalZero(), state.renderSelectiveColor.bands.reds.cyan)
            assertEquals((12f * strength).canonicalZero(), state.renderFilmOptics.halationAmount)
            assertEquals(78f, state.renderFilmOptics.halationThreshold)
            assertEquals(36f, state.renderFilmOptics.halationRadius)
            assertEquals(-8f, state.renderFilmOptics.halationHue)
            assertEquals((10f * strength).canonicalZero(), state.renderFilmOptics.bloomAmount)
            assertEquals(80f, state.renderFilmOptics.bloomThreshold)
            assertEquals(40f, state.renderFilmOptics.bloomRadius)
            assertEquals((10f * strength).canonicalZero(), state.renderEffects.grainAmount)
            assertEquals(18f, state.renderEffects.grainSize)
            assertEquals(65f, state.renderEffects.grainRoughness)
            assertEquals(GrainToneCurve.NEGATIVE_ASYMMETRIC, state.renderEffects.grainToneCurve)
            assertEquals(GrainFormatPreset.FILM_135, state.renderEffects.grainFormatPreset)
            assertEquals(-40f, state.renderEffects.vignetteAmount)
            assertEquals((-4f * strength).canonicalZero(), state.renderColorGrading.shadows.luminance)
            assertEquals((4f * strength).canonicalZero(), state.renderColorGrading.highlights.luminance)
            assertEquals(42f, state.renderColorGrading.blending)
            assertEquals(-12f, state.renderColorGrading.balance)
            assertTrue(state.renderCurve.applyToLuminosity)
            assertTrue(strength != 0f || state.renderCurve.channels.blue.isIdentity)

            val detached = state.selectFilm("neutral", 8f, 5300f)
            assertNull(detached.recipeID)
            assertEquals(3, detached.masterRecipeSettingsVersion)
            assertEquals(state.renderTexture, detached.texture)
            assertEquals(state.renderCalibration, detached.calibration)
            assertEquals(state.renderSelectiveColor, detached.selectiveColor)
            assertEquals(state.renderFilmOptics, detached.filmOptics)
            assertEquals(state.renderEffects, detached.effects)
            assertEquals(state.renderCurve, detached.curve)
            assertEquals(state.renderColorGrading, detached.colorGrading)
            assertEquals(-40f, detached.effects.vignetteAmount)
        }

        val v4State = applied.copy(masterRecipeSettingsVersion = 4, strength = 0.5f)
        assertEquals(6f, v4State.renderTexture)
        assertEquals(applied.calibration, v4State.renderCalibration)
        assertEquals(applied.selectiveColor, v4State.renderSelectiveColor)
        assertEquals(applied.filmOptics, v4State.renderFilmOptics)
        assertEquals(applied.effects, v4State.renderEffects)
        assertThrows(IllegalArgumentException::class.java) { applied.copy(exposure = 4f, strength = 2f).selectFilm("neutral", 8f, 5300f) }
    }
}
