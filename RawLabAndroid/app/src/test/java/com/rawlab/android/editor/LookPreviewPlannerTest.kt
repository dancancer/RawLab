package com.rawlab.android.editor

import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.applyRecipe
import com.rawlab.android.looks.findById
import com.rawlab.android.looks.selectable
import com.rawlab.android.settings.BwMixerSettings
import com.rawlab.android.settings.BwMixerWeights
import com.rawlab.android.settings.CameraCalibrationSettings
import com.rawlab.android.settings.ColorGradingSettings
import com.rawlab.android.settings.ColorGradingWheel
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.FilmOpticsSettings
import com.rawlab.android.settings.HDRMode
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HslSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.LocalMaskAdjustments
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.MaskPoint
import com.rawlab.android.settings.PhotoEffectsSettings
import com.rawlab.android.settings.PointColorSettings
import com.rawlab.android.settings.PointColorSwatch
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.RecipeOverlay
import com.rawlab.android.settings.SelectiveColorBand
import com.rawlab.android.settings.SelectiveColorBands
import com.rawlab.android.settings.SelectiveColorMethod
import com.rawlab.android.settings.SelectiveColorSettings
import com.rawlab.android.settings.SettingsCodec
import com.rawlab.android.settings.SharpenV2Settings
import com.rawlab.android.settings.SpotHealItem
import com.rawlab.android.settings.SpotHealSettings
import com.rawlab.android.settings.ToneCurveMode
import com.rawlab.android.settings.ToneCurvePoint
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.X3fMode
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class LookPreviewPlannerTest {

    private fun loadCatalog(): List<MasterRecipe> {
        val rows = JSONArray(File("../../Shared/master-recipes.json").readText())
        return (0 until rows.length()).map { MasterRecipe.decode(rows.getJSONObject(it)) }
    }

    @Test
    fun constantsMatchCrossPlatformContract() {
        assertEquals(192, LookPreviewPlanner.THUMBNAIL_LONG_EDGE)
        assertEquals(200L, LookPreviewPlanner.REFRESH_DEBOUNCE_MS)
        assertEquals(2, LookPreviewPlanner.EXPOSURE_MODE_SENSOR)
        assertEquals("neutral", LookPreviewPlanner.NEUTRAL_FILM_ID)
        assertEquals(20, LookPreviewPlanner.defaultMaxCachedEntries(128L * 1024 * 1024))
        assertEquals(24, LookPreviewPlanner.defaultMaxCachedEntries(256L * 1024 * 1024))
        assertEquals(32, LookPreviewPlanner.defaultMaxCachedEntries(512L * 1024 * 1024))
    }

    @Test
    fun makeKeyReturnsNullForEmptySourceOrHdrMode() {
        val hdrEdits = EditSettings(hdr = HDRSettings(mode = HDRMode.HDR))
        assertNull(LookPreviewPlanner.makeMasterRecipeKey(null, EditSettings(), PhotoInputKind.RAW))
        assertNull(LookPreviewPlanner.makeMasterRecipeKey("", EditSettings(), PhotoInputKind.RAW))
        assertNull(LookPreviewPlanner.makeMasterRecipeKey("   ", EditSettings(), PhotoInputKind.RASTER))
        assertNull(LookPreviewPlanner.makeMasterRecipeKey("photo://1", hdrEdits, PhotoInputKind.RAW))
        assertNull(LookPreviewPlanner.makeMasterRecipeKey("photo://1", hdrEdits, PhotoInputKind.RASTER))

        assertNull(LookPreviewPlanner.makeFilmKey(null, EditSettings(), PhotoInputKind.RAW))
        assertNull(LookPreviewPlanner.makeFilmKey("", EditSettings(), PhotoInputKind.RAW))
        assertNull(LookPreviewPlanner.makeFilmKey("   ", EditSettings(), PhotoInputKind.RASTER))
        assertNull(LookPreviewPlanner.makeFilmKey("photo://1", hdrEdits, PhotoInputKind.RAW))
        assertNull(LookPreviewPlanner.makeFilmKey("photo://1", hdrEdits, PhotoInputKind.RASTER))

        val sdrWithHdrRecord = EditSettings(hdr = HDRSettings(mode = HDRMode.SDR))
        assertNotNull(LookPreviewPlanner.makeMasterRecipeKey("photo://1", sdrWithHdrRecord, PhotoInputKind.RAW))
        assertNotNull(LookPreviewPlanner.makeFilmKey("photo://1", sdrWithHdrRecord, PhotoInputKind.RAW))
        assertNotNull(LookPreviewPlanner.makeFilmKey("photo://1", sdrWithHdrRecord, PhotoInputKind.RASTER))
    }

    @Test
    fun makeKeyIsInvariantAcrossRecipeToneColorAndEffectEdits() {
        val base = EditSettings(
            customWb = false,
            temperature = 5200f,
            exposureMode = 1,
            processing = ProcessingIdentity.CURRENT,
            x3fMode = X3fMode.NORMAL,
            geometry = GeometrySettings(cropX = 0.05f, cropY = 0.05f, cropWidth = 0.9f, cropHeight = 0.9f),
            lens = LensSettings(distortion = true, tca = true),
        )
        val baseKey = requireNotNull(LookPreviewPlanner.makeMasterRecipeKey("photo://a", base, PhotoInputKind.RAW))
        assertFalse(baseKey.customWb)
        assertEquals(6500f, baseKey.temperature, 0f)
        assertEquals(0f, baseKey.tint, 0f)
        assertEquals(0f, baseKey.exposure, 0f)

        val heavilyEdited = base.copy(
            recipeID = "hamada_daylight_v2",
            masterRecipeSettingsVersion = 6,
            recipeOverlay = RecipeOverlay("hamada_daylight_v2", 0.16f, 0.42f, 0.20f, 3f),
            film = "velvia",
            strength = 1.65f,
            contrast = 1.4f,
            saturation = 1.3f,
            toneCurve = 0.4f,
            temperature = 6100f,
            blackPoint = -18f,
            whitePoint = 24f,
            vibrance = 30f,
            clarity = 22f,
            dehaze = 14f,
            texture = 19f,
            hsl = HslSettings().withValue(0, 2, 30f).withValue(1, 5, -40f),
            curve = ToneCurveSettings(
                ToneCurveMode.CUSTOM,
                listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(0.5, 0.62), ToneCurvePoint(1.0, 1.0)),
            ),
            colorGrading = ColorGradingSettings(
                shadows = ColorGradingWheel(210f, 25f, -5f),
                midtones = ColorGradingWheel(35f, 15f, 4f),
                highlights = ColorGradingWheel(50f, 20f, 6f),
            ),
            calibration = CameraCalibrationSettings(shadowTint = 12f, redHue = -15f, blueSaturation = 22f),
            pointColor = PointColorSettings(listOf(PointColorSwatch(srcHue = 200f, hueShift = 10f))),
            selectiveColor = SelectiveColorSettings(
                method = SelectiveColorMethod.ABSOLUTE,
                bands = SelectiveColorBands(reds = SelectiveColorBand(cyan = 15f)),
            ),
            bwMixer = BwMixerSettings(enabled = true, mixer = BwMixerWeights(red = 30f)),
            filmOptics = FilmOpticsSettings(halationAmount = 45f, bloomAmount = 30f),
            effects = PhotoEffectsSettings(vignetteAmount = -35f, grainAmount = 50f),
            sharpening = 0.9f,
            sharpenV2 = SharpenV2Settings(luminanceV2 = true, radius = 1.8f, detail = 60f, masking = 40f),
            denoise = DenoiseSettings(enabled = true, luma = 20f, chroma = 70f, coarse = 80f),
            displayChromaDenoise = 2,
            localMasks = LocalMaskStackSettings(
                layers = listOf(
                    LocalMaskLayer(
                        id = "layer-1",
                        name = "Sky",
                        components = listOf(LocalMaskComponent(id = "comp-1", kind = MaskComponentKind.LINEAR_GRADIENT)),
                        adjustments = LocalMaskAdjustments(exposureEv = -0.8f),
                    ),
                ),
            ),
            spotHeal = SpotHealSettings(items = listOf(SpotHealItem(id = "heal-1", target = MaskPoint(0.5f, 0.5f), radius = 0.03f))),
        )
        val editedKey = requireNotNull(LookPreviewPlanner.makeMasterRecipeKey("photo://a", heavilyEdited, PhotoInputKind.RAW))
        assertEquals(baseKey, editedKey)

        val switchedRecipe = heavilyEdited.copy(
            recipeID = "takashi_yasui_zen",
            recipeOverlay = RecipeOverlay("takashi_yasui_zen", -0.04f, 0.24f, 0.04f, 0f),
            strength = 0.5f,
        )
        assertEquals(baseKey, LookPreviewPlanner.makeMasterRecipeKey("photo://a", switchedRecipe, PhotoInputKind.RAW))

        assertNotEquals(baseKey, LookPreviewPlanner.makeMasterRecipeKey("photo://a", heavilyEdited.copy(exposure = 0.5f), PhotoInputKind.RAW))
        assertNotEquals(baseKey, LookPreviewPlanner.makeMasterRecipeKey("photo://a", heavilyEdited.copy(highlights = -0.25f), PhotoInputKind.RAW))
        assertNotEquals(baseKey, LookPreviewPlanner.makeMasterRecipeKey("photo://a", heavilyEdited.copy(shadows = 0.3f), PhotoInputKind.RAW))
        assertNotEquals(baseKey, LookPreviewPlanner.makeMasterRecipeKey("photo://a", heavilyEdited.copy(customWb = true, temperature = 5600f), PhotoInputKind.RAW))
        assertNotEquals(baseKey, LookPreviewPlanner.makeMasterRecipeKey("photo://a", heavilyEdited.copy(customWb = true, tint = 12f), PhotoInputKind.RAW))
    }

    @Test
    fun makeKeyChangesOnBaselineDevelopmentChangesForRaw() {
        val base = EditSettings(
            customWb = false,
            temperature = 6500f,
            exposureMode = 1,
            processing = ProcessingIdentity.CURRENT,
            x3fMode = X3fMode.NORMAL,
            geometry = GeometrySettings(),
            lens = LensSettings(),
        )
        val baseKey = requireNotNull(LookPreviewPlanner.makeMasterRecipeKey("photo://a", base, PhotoInputKind.RAW))

        assertNotEquals(baseKey, LookPreviewPlanner.makeMasterRecipeKey("photo://b", base, PhotoInputKind.RAW))
        assertNotEquals(
            baseKey,
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(customWb = true, temperature = 4800f), PhotoInputKind.RAW),
        )
        assertNotEquals(
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(customWb = true, temperature = 4800f), PhotoInputKind.RAW),
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(customWb = true, temperature = 5600f), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            LookPreviewPlanner.makeMasterRecipeKey(
                "photo://a",
                base.copy(geometry = GeometrySettings(cropX = 0.1f, cropY = 0.1f, cropWidth = 0.8f, cropHeight = 0.8f)),
                PhotoInputKind.RAW,
            ),
        )
        assertNotEquals(
            baseKey,
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(geometry = GeometrySettings(quarterTurns = 1)), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(lens = LensSettings(distortion = true)), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(exposureMode = 0), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(processing = ProcessingIdentity.C5), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(x3fMode = X3fMode.LEGACY), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            LookPreviewPlanner.makeMasterRecipeKey("photo://a", base.copy(rawDetail = false), PhotoInputKind.RAW),
        )
    }

    @Test
    fun makeKeyNormalizesRasterDefaultsAndTracksRasterTemperatureAndGeometry() {
        val rasterA = EditSettings(
            customWb = false,
            temperature = 6500f,
            exposureMode = 0,
            x3fMode = X3fMode.NORMAL,
            lens = LensSettings(distortion = true, vignetting = true),
            processing = ProcessingIdentity.CURRENT,
            geometry = GeometrySettings(),
        )
        val rasterB = EditSettings(
            customWb = true,
            temperature = 6500f,
            exposureMode = 2,
            x3fMode = X3fMode.LEGACY,
            lens = LensSettings(),
            processing = ProcessingIdentity.CURRENT,
            geometry = GeometrySettings(),
        )
        val keyA = requireNotNull(LookPreviewPlanner.makeMasterRecipeKey("raster://1", rasterA, PhotoInputKind.RASTER))
        val keyB = requireNotNull(LookPreviewPlanner.makeMasterRecipeKey("raster://1", rasterB.copy(rawDetail = false), PhotoInputKind.RASTER))

        assertEquals(keyA, keyB)
        assertFalse(keyA.customWb)
        assertEquals(6500f, keyA.temperature, 0f)
        assertEquals(0f, keyA.tint, 0f)
        assertEquals(LookPreviewPlanner.EXPOSURE_MODE_SENSOR, keyA.exposureMode)
        assertEquals(X3fMode.LEGACY, keyA.x3fMode)
        assertEquals(0, keyA.rawDenoise)
        assertEquals(LensSettings(), keyA.lens)

        val warmKey = requireNotNull(
            LookPreviewPlanner.makeMasterRecipeKey("raster://1", rasterA.copy(temperature = 5400f), PhotoInputKind.RASTER),
        )
        assertEquals(5400f, warmKey.temperature, 0f)
        assertNotEquals(keyA, warmKey)
        assertNotEquals(keyA, LookPreviewPlanner.makeMasterRecipeKey("raster://1", rasterA.copy(tint = 10f), PhotoInputKind.RASTER))
        assertNotEquals(keyA, LookPreviewPlanner.makeMasterRecipeKey("raster://1", rasterA.copy(exposure = 0.5f), PhotoInputKind.RASTER))
        assertNotEquals(keyA, LookPreviewPlanner.makeMasterRecipeKey("raster://1", rasterA.copy(highlights = -0.2f), PhotoInputKind.RASTER))
        assertNotEquals(keyA, LookPreviewPlanner.makeMasterRecipeKey("raster://1", rasterA.copy(shadows = 0.2f), PhotoInputKind.RASTER))

        val croppedKey = requireNotNull(
            LookPreviewPlanner.makeMasterRecipeKey(
                "raster://1",
                rasterA.copy(geometry = GeometrySettings(cropX = 0.2f, cropY = 0.1f, cropWidth = 0.6f, cropHeight = 0.7f)),
                PhotoInputKind.RASTER,
            ),
        )
        assertNotEquals(keyA, croppedKey)
    }

    @Test
    fun previewSettingsStripsHeavyStagesAndPreservesBaselineWhileApplyingRecipe() {
        val v4Recipe = MasterRecipe.decode(JSONObject(File("../../Shared/fixtures/master-recipe-v4.json").readText()))
        val geometry = GeometrySettings(cropX = 0.1f, cropY = 0.05f, cropWidth = 0.8f, cropHeight = 0.85f, quarterTurns = 1)
        val lens = LensSettings(distortion = true, tca = true, vignetting = true, autoCrop = true)
        val sdrSnapshot = SettingsCodec.encode(EditSettings(exposure = 0.4f))
        val base = EditSettings(
            film = "velvia",
            strength = 0.4f,
            exposure = 2.0f,
            customWb = true,
            temperature = 4600f,
            tint = 42f,
            exposureMode = 0,
            processing = ProcessingIdentity.C5,
            x3fMode = X3fMode.LEGACY,
            geometry = geometry,
            lens = lens,
            denoise = DenoiseSettings(enabled = true, luma = 15f, chroma = 72f, coarse = 90f),
            displayChromaDenoise = 2,
            sharpening = 1.2f,
            sharpenV2 = SharpenV2Settings(luminanceV2 = true, radius = 1.5f, detail = 55f, masking = 30f),
            effects = PhotoEffectsSettings(vignetteAmount = -45f, grainAmount = 60f),
            filmOptics = FilmOpticsSettings(halationAmount = 50f, bloomAmount = 40f),
            texture = 35f,
            toneCurve = 0.6f,
            calibration = CameraCalibrationSettings(redHue = 18f),
            pointColor = PointColorSettings(listOf(PointColorSwatch(srcHue = 120f, saturationShift = 20f))),
            selectiveColor = SelectiveColorSettings(
                method = SelectiveColorMethod.ABSOLUTE,
                bands = SelectiveColorBands(blues = SelectiveColorBand(cyan = 25f)),
            ),
            bwMixer = BwMixerSettings(enabled = true, mixer = BwMixerWeights(green = 40f)),
            localMasks = LocalMaskStackSettings(
                layers = listOf(
                    LocalMaskLayer(
                        id = "m1",
                        name = "Mask",
                        components = listOf(LocalMaskComponent(id = "c1", kind = MaskComponentKind.RADIAL_GRADIENT)),
                        adjustments = LocalMaskAdjustments(exposureEv = 1.0f),
                    ),
                ),
            ),
            spotHeal = SpotHealSettings(items = listOf(SpotHealItem(id = "h1", target = MaskPoint(0.4f, 0.4f), radius = 0.02f))),
            hdr = HDRSettings(mode = HDRMode.SDR),
            sdrSnapshot = sdrSnapshot,
        )

        val preview = LookPreviewPlanner.masterRecipePreviewSettings(base, v4Recipe)

        assertNull(preview.hdr)
        assertNull(preview.sdrSnapshot)
        assertFalse(preview.denoise.enabled)
        assertEquals(DenoiseSettings(), preview.denoise)
        assertEquals(0, preview.displayChromaDenoise)
        assertEquals(0f, preview.sharpening, 0f)
        assertEquals(SharpenV2Settings(), preview.sharpenV2)
        assertEquals(LocalMaskStackSettings(), preview.localMasks)
        assertEquals(SpotHealSettings(), preview.spotHeal)
        assertEquals(PointColorSettings(), preview.pointColor)
        assertEquals(SelectiveColorSettings(), preview.selectiveColor)
        assertEquals(CameraCalibrationSettings(), preview.calibration)
        assertEquals(BwMixerSettings(), preview.bwMixer)
        assertEquals(PhotoEffectsSettings(), preview.effects)
        assertEquals(FilmOpticsSettings(), preview.filmOptics)
        assertEquals(0f, preview.texture, 0f)
        assertEquals(0f, preview.toneCurve, 0f)

        assertTrue(preview.customWb)
        assertEquals(4600f, preview.temperature, 0f)
        assertEquals(0, preview.exposureMode)
        assertEquals(geometry, preview.geometry)
        assertEquals(lens, preview.lens)
        assertEquals(ProcessingIdentity.C5, preview.processing)
        assertEquals(X3fMode.LEGACY, preview.x3fMode)

        assertEquals("neutral", preview.film)
        assertEquals(v4Recipe.id, preview.recipeID)
        assertEquals(1f, preview.strength, 0f)
        assertEquals(v4Recipe.exposure, preview.exposure, 0f)
        assertEquals(v4Recipe.tint, preview.tint, 0f)
        assertEquals(v4Recipe.hsl, preview.hsl)
        assertEquals(v4Recipe.blackPoint, preview.blackPoint, 0f)
        assertEquals(v4Recipe.grading, preview.colorGrading)
        assertEquals(v4Recipe.curve, preview.curve)

        val cameraWbPreview = LookPreviewPlanner.masterRecipePreviewSettings(
            base.copy(customWb = false, temperature = 5300f),
            v4Recipe,
        )
        assertFalse(cameraWbPreview.customWb)
        assertEquals(6500f, cameraWbPreview.temperature, 0f)
    }

    @Test
    fun previewSettingsAppliesAllThirteenSelectableCatalogRecipesPreservingBaseAndRejectsRetired() {
        val recipes = loadCatalog()
        assertEquals(14, recipes.size)
        val selectable = recipes.selectable()
        assertEquals(13, selectable.size)
        val base = EditSettings(
            exposure = 0.45f,
            highlights = -0.2f,
            shadows = 0.15f,
            customWb = true,
            temperature = 5100f,
            tint = 9f,
            geometry = GeometrySettings(cropX = 0.05f, cropY = 0.05f, cropWidth = 0.9f, cropHeight = 0.9f),
        )
        selectable.forEach { recipe ->
            val preview = LookPreviewPlanner.masterRecipePreviewSettings(base, recipe)
            assertEquals(recipe.id, preview.recipeID)
            assertEquals("neutral", preview.film)
            assertEquals(1f, preview.strength, 0f)
            assertEquals(6, preview.masterRecipeSettingsVersion)
            assertEquals(recipe.id, preview.activeRecipeOverlay?.id)
            assertEquals(0.45f, preview.exposure, 0f)
            assertEquals(-0.2f, preview.highlights, 0f)
            assertEquals(0.15f, preview.shadows, 0f)
            assertEquals(5100f, preview.temperature, 0f)
            assertEquals(9f, preview.tint, 0f)
            assertEquals(base.geometry, preview.geometry)
        }
        val retired = requireNotNull(recipes.findById("cinestill_800t"))
        org.junit.Assert.assertThrows(IllegalArgumentException::class.java) {
            LookPreviewPlanner.masterRecipePreviewSettings(base, retired)
        }
    }

    @Test
    fun thumbnailRasterSlotIsolatesSmallHdrGainMapDecodesFromMainCanvasCache() {
        assertTrue(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = LookPreviewPlanner.THUMBNAIL_LONG_EDGE))
        assertTrue(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = NativeProcessor.THUMBNAIL_RASTER_MAX_EDGE))
        assertFalse(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = 0))
        assertFalse(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = NativeProcessor.THUMBNAIL_RASTER_MAX_EDGE + 1))
        assertFalse(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = 1600))
        assertFalse(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = false, edge = LookPreviewPlanner.THUMBNAIL_LONG_EDGE))
    }

    @Test
    fun filmKeyIsInvariantAcrossFilmSwitchButTracksStrengthMasksGeometryAndEdits() {
        val activeMask = LocalMaskLayer(
            id = "m1",
            name = "Sky",
            components = listOf(LocalMaskComponent(id = "c1", kind = MaskComponentKind.LINEAR_GRADIENT)),
            adjustments = LocalMaskAdjustments(exposureEv = -0.6f),
        )
        val disabledMask = LocalMaskLayer(
            id = "m2",
            name = "Off",
            enabled = false,
            components = listOf(LocalMaskComponent(id = "c2", kind = MaskComponentKind.RADIAL_GRADIENT)),
            adjustments = LocalMaskAdjustments(exposureEv = 0.9f),
        )
        val base = EditSettings(
            film = "velvia",
            strength = 0.6f,
            exposure = 0.35f,
            contrast = 1.15f,
            saturation = 1.1f,
            geometry = GeometrySettings(cropX = 0.05f, cropY = 0.05f, cropWidth = 0.9f, cropHeight = 0.9f),
            localMasks = LocalMaskStackSettings(listOf(activeMask)),
            hdr = HDRSettings(mode = HDRMode.SDR),
            sdrSnapshot = SettingsCodec.encode(EditSettings(exposure = 0.2f)),
        )
        val keyA = requireNotNull(LookPreviewPlanner.makeFilmKey("photo://1", base, PhotoInputKind.RAW))
        val keyB = requireNotNull(
            LookPreviewPlanner.makeFilmKey(
                "photo://1",
                base.copy(
                    film = "classic-chrome",
                    localMasks = LocalMaskStackSettings(listOf(activeMask, disabledMask)),
                    sdrSnapshot = null,
                ),
                PhotoInputKind.RAW,
            ),
        )
        assertEquals("Switching film or adding disabled masks must not invalidate film preview key", keyA, keyB)

        assertNotEquals(keyA, LookPreviewPlanner.makeFilmKey("photo://1", base.copy(strength = 1.2f), PhotoInputKind.RAW))
        assertNotEquals(keyA, LookPreviewPlanner.makeFilmKey("photo://1", base.copy(exposure = 0.8f), PhotoInputKind.RAW))
        assertNotEquals(keyA, LookPreviewPlanner.makeFilmKey("photo://1", base.copy(contrast = 1.3f), PhotoInputKind.RAW))
        assertNotEquals(keyA, LookPreviewPlanner.makeFilmKey("photo://1", base.copy(localMasks = LocalMaskStackSettings()), PhotoInputKind.RAW))
        assertNotEquals(keyA, LookPreviewPlanner.makeFilmKey("photo://2", base, PhotoInputKind.RAW))

        val previewForAcros = LookPreviewPlanner.filmPreviewSettings(keyA, "acros")
        assertEquals("acros", previewForAcros.film)
        assertEquals(0.6f, previewForAcros.strength, 0f)
        assertEquals(0.35f, previewForAcros.exposure, 0f)
        assertEquals(listOf(activeMask), previewForAcros.localMasks.layers)
        assertNull(previewForAcros.hdr)
        assertNull(previewForAcros.sdrSnapshot)

        val selected = base.selectFilm("acros", input = PhotoInputKind.RAW)
        assertEquals(selected.film, previewForAcros.film)
        assertEquals(selected.strength, previewForAcros.strength, 0f)
        assertEquals(selected.exposure, previewForAcros.exposure, 0f)
        assertEquals(selected.contrast, previewForAcros.contrast, 0f)
        assertEquals(selected.geometry, previewForAcros.geometry)
        assertEquals(selected.localMasks, previewForAcros.localMasks)
    }

    @Test
    fun filmPreviewSettingsMatchesSelectFilmFromActiveMasterRecipeAndRaster() {
        val recipe = loadCatalog().selectable().first()
        val withRecipe = EditSettings(
            exposure = 0.5f,
            shadows = 0.2f,
            temperature = 5800f,
            tint = 6f,
        ).applyRecipe(recipe, isRaw = false).copy(strength = 0.75f)

        val preview = LookPreviewPlanner.filmPreviewSettings(
            base = withRecipe,
            filmId = "provia",
            inputKind = PhotoInputKind.RASTER,
        )
        val selected = withRecipe.selectFilm("provia", input = PhotoInputKind.RASTER).effectiveFor(PhotoInputKind.RASTER)
        assertEquals("provia", preview.film)
        assertNull(preview.recipeID)
        assertNull(preview.recipeOverlay)
        assertEquals(0.75f, preview.strength, 0f)
        assertEquals(selected.exposure, preview.exposure, 0f)
        assertEquals(selected.shadows, preview.shadows, 0f)
        assertEquals(selected.temperature, preview.temperature, 0f)
        assertEquals(selected.tint, preview.tint, 0f)
        assertEquals(selected.exposureMode, preview.exposureMode)
        assertEquals(selected.hsl, preview.hsl)
    }

    @Test
    fun prioritizedFilmWindowReturnsVisibleThenNearbyInDistanceOrderAndExcludesFarItems() {
        val ordered = (0 until 20).map { "film-$it" }
        val (vis, nearby) = LookPreviewPlanner.prioritizedFilmWindow(
            ordered = ordered,
            visible = setOf("film-8", "film-9", "film-10"),
            neighborPadding = 3,
        )
        assertEquals(listOf("film-8", "film-9", "film-10"), vis)
        assertEquals(listOf("film-11", "film-7", "film-12", "film-6", "film-13", "film-5"), nearby)
        assertFalse("Items outside visible +/- padding must never be queued", "film-0" in nearby || "film-19" in nearby)

        assertEquals(
            emptyList<String>() to emptyList<String>(),
            LookPreviewPlanner.prioritizedFilmWindow(ordered, emptySet(), neighborPadding = 4),
        )
    }

    @Test
    fun cacheKeepsStaleImagesOnSamePhotoEditEvictsOnPhotoSwitchFailureInvalidationAndCap() {
        val cache = LookPreviewCache<String>(maxEntries = 3)
        val key1 = requireNotNull(LookPreviewPlanner.makeFilmKey("photo://A", EditSettings(exposure = 0f), PhotoInputKind.RAW))
        val key2 = requireNotNull(LookPreviewPlanner.makeFilmKey("photo://A", EditSettings(exposure = 0.5f), PhotoInputKind.RAW))
        val keyB = requireNotNull(LookPreviewPlanner.makeFilmKey("photo://B", EditSettings(exposure = 0.5f), PhotoInputKind.RAW))

        assertTrue(cache.syncFilmKey(key1))
        val gen1 = cache.filmGeneration
        assertTrue(cache.acceptFilm("img-a-1", "provia", gen1, key1))
        assertTrue(cache.acceptFilm("img-a-2", "velvia", gen1, key1))
        assertEquals(mapOf("provia" to "img-a-1", "velvia" to "img-a-2"), cache.filmImages())

        // 同一张照片改参数：旧图仍保留显示，但两项都重新进入待算队列
        assertTrue(cache.syncFilmKey(key2))
        val gen2 = cache.filmGeneration
        assertEquals(mapOf("provia" to "img-a-1", "velvia" to "img-a-2"), cache.filmImages())
        assertEquals(
            listOf("provia", "velvia"),
            cache.pendingIds(
                domain = LookPreviewDomain.FILM,
                masterPanelVisible = false,
                masterRecipes = emptyList(),
                filmPanelVisible = true,
                orderedFilmIds = listOf("provia", "velvia"),
                visibleFilmIds = setOf("provia", "velvia"),
            ),
        )
        // 旧代号结果必须被忽略
        assertFalse(cache.acceptFilm("stale-late", "provia", gen1, key1))
        // 新图算好一张换一张
        assertTrue(cache.acceptFilm("img-a2-1", "provia", gen2, key2))
        assertEquals("img-a2-1", cache.filmImages()["provia"])
        assertEquals("img-a-2", cache.filmImages()["velvia"])

        // 失败项移除旧图退回图标
        assertTrue(cache.markFilmFailed("velvia", gen2, key2))
        assertFalse("velvia" in cache.filmImages())
        assertEquals("img-a2-1", cache.filmImages()["provia"])

        // 超出上限时按 LRU 淘汰非可见项，受保护的可见项不被淘汰
        val protected = setOf(LookPreviewItemId(LookPreviewDomain.FILM, "provia"))
        assertTrue(cache.acceptFilm("img-3", "astia", gen2, key2, protectedVisible = protected))
        assertTrue(cache.acceptFilm("img-4", "acros", gen2, key2, protectedVisible = protected))
        assertTrue(cache.acceptFilm("img-5", "eterna", gen2, key2, protectedVisible = protected))
        assertEquals(3, cache.totalCount)
        assertTrue("Protected visible entry must survive LRU eviction", "provia" in cache.filmImages())
        assertFalse("Oldest non-visible entry must be evicted", "astia" in cache.filmImages())

        // 删除/改名外观立即移除该项
        assertTrue(cache.invalidateFilmItems(setOf("acros")))
        assertFalse("acros" in cache.filmImages())

        // 换照片立即清空所有旧图
        assertTrue(cache.syncFilmKey(keyB))
        assertTrue(cache.filmImages().isEmpty())
    }
}
