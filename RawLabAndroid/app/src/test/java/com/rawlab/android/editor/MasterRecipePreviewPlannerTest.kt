package com.rawlab.android.editor

import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.findById
import com.rawlab.android.looks.selectable
import com.rawlab.android.settings.RecipeOverlay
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

class MasterRecipePreviewPlannerTest {

    private fun loadCatalog(): List<MasterRecipe> {
        val rows = JSONArray(File("../../Shared/master-recipes.json").readText())
        return (0 until rows.length()).map { MasterRecipe.decode(rows.getJSONObject(it)) }
    }

    @Test
    fun constantsMatchCrossPlatformContract() {
        assertEquals(192, MasterRecipePreviewPlanner.THUMBNAIL_LONG_EDGE)
        assertEquals(200L, MasterRecipePreviewPlanner.REFRESH_DEBOUNCE_MS)
        assertEquals(2, MasterRecipePreviewPlanner.EXPOSURE_MODE_SENSOR)
    }

    @Test
    fun makeKeyReturnsNullForEmptySourceOrHdrMode() {
        val hdrEdits = EditSettings(hdr = HDRSettings(mode = HDRMode.HDR))
        assertNull(MasterRecipePreviewPlanner.makeKey(null, EditSettings(), PhotoInputKind.RAW))
        assertNull(MasterRecipePreviewPlanner.makeKey("", EditSettings(), PhotoInputKind.RAW))
        assertNull(MasterRecipePreviewPlanner.makeKey("   ", EditSettings(), PhotoInputKind.RASTER))
        assertNull(MasterRecipePreviewPlanner.makeKey("photo://1", hdrEdits, PhotoInputKind.RAW))
        assertNull(MasterRecipePreviewPlanner.makeKey("photo://1", hdrEdits, PhotoInputKind.RASTER))

        val sdrWithHdrRecord = EditSettings(hdr = HDRSettings(mode = HDRMode.SDR))
        assertNotNull(MasterRecipePreviewPlanner.makeKey("photo://1", sdrWithHdrRecord, PhotoInputKind.RAW))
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
        val baseKey = requireNotNull(MasterRecipePreviewPlanner.makeKey("photo://a", base, PhotoInputKind.RAW))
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
        val editedKey = requireNotNull(MasterRecipePreviewPlanner.makeKey("photo://a", heavilyEdited, PhotoInputKind.RAW))
        assertEquals(baseKey, editedKey)

        val switchedRecipe = heavilyEdited.copy(
            recipeID = "takashi_yasui_zen",
            recipeOverlay = RecipeOverlay("takashi_yasui_zen", -0.04f, 0.24f, 0.04f, 0f),
            strength = 0.5f,
        )
        assertEquals(baseKey, MasterRecipePreviewPlanner.makeKey("photo://a", switchedRecipe, PhotoInputKind.RAW))

        // Changing any of the 5 base adjustments MUST invalidate the preview key
        assertNotEquals(baseKey, MasterRecipePreviewPlanner.makeKey("photo://a", heavilyEdited.copy(exposure = 0.5f), PhotoInputKind.RAW))
        assertNotEquals(baseKey, MasterRecipePreviewPlanner.makeKey("photo://a", heavilyEdited.copy(highlights = -0.25f), PhotoInputKind.RAW))
        assertNotEquals(baseKey, MasterRecipePreviewPlanner.makeKey("photo://a", heavilyEdited.copy(shadows = 0.3f), PhotoInputKind.RAW))
        assertNotEquals(baseKey, MasterRecipePreviewPlanner.makeKey("photo://a", heavilyEdited.copy(customWb = true, temperature = 5600f), PhotoInputKind.RAW))
        assertNotEquals(baseKey, MasterRecipePreviewPlanner.makeKey("photo://a", heavilyEdited.copy(customWb = true, tint = 12f), PhotoInputKind.RAW))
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
        val baseKey = requireNotNull(MasterRecipePreviewPlanner.makeKey("photo://a", base, PhotoInputKind.RAW))

        assertNotEquals(baseKey, MasterRecipePreviewPlanner.makeKey("photo://b", base, PhotoInputKind.RAW))
        assertNotEquals(
            baseKey,
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(customWb = true, temperature = 4800f), PhotoInputKind.RAW),
        )
        assertNotEquals(
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(customWb = true, temperature = 4800f), PhotoInputKind.RAW),
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(customWb = true, temperature = 5600f), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            MasterRecipePreviewPlanner.makeKey(
                "photo://a",
                base.copy(geometry = GeometrySettings(cropX = 0.1f, cropY = 0.1f, cropWidth = 0.8f, cropHeight = 0.8f)),
                PhotoInputKind.RAW,
            ),
        )
        assertNotEquals(
            baseKey,
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(geometry = GeometrySettings(quarterTurns = 1)), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(lens = LensSettings(distortion = true)), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(exposureMode = 0), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(processing = ProcessingIdentity.C5), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(x3fMode = X3fMode.LEGACY), PhotoInputKind.RAW),
        )
        assertNotEquals(
            baseKey,
            MasterRecipePreviewPlanner.makeKey("photo://a", base.copy(rawDetail = false), PhotoInputKind.RAW),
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
        val keyA = requireNotNull(MasterRecipePreviewPlanner.makeKey("raster://1", rasterA, PhotoInputKind.RASTER))
        val keyB = requireNotNull(MasterRecipePreviewPlanner.makeKey("raster://1", rasterB.copy(rawDetail = false), PhotoInputKind.RASTER))

        assertEquals(keyA, keyB)
        assertFalse(keyA.customWb)
        assertEquals(6500f, keyA.temperature, 0f)
        assertEquals(0f, keyA.tint, 0f)
        assertEquals(MasterRecipePreviewPlanner.EXPOSURE_MODE_SENSOR, keyA.exposureMode)
        assertEquals(X3fMode.LEGACY, keyA.x3fMode)
        assertEquals(0, keyA.rawDenoise)
        assertEquals(LensSettings(), keyA.lens)

        val warmKey = requireNotNull(
            MasterRecipePreviewPlanner.makeKey("raster://1", rasterA.copy(temperature = 5400f), PhotoInputKind.RASTER),
        )
        assertEquals(5400f, warmKey.temperature, 0f)
        assertNotEquals(keyA, warmKey)
        assertNotEquals(keyA, MasterRecipePreviewPlanner.makeKey("raster://1", rasterA.copy(tint = 10f), PhotoInputKind.RASTER))
        assertNotEquals(keyA, MasterRecipePreviewPlanner.makeKey("raster://1", rasterA.copy(exposure = 0.5f), PhotoInputKind.RASTER))
        assertNotEquals(keyA, MasterRecipePreviewPlanner.makeKey("raster://1", rasterA.copy(highlights = -0.2f), PhotoInputKind.RASTER))
        assertNotEquals(keyA, MasterRecipePreviewPlanner.makeKey("raster://1", rasterA.copy(shadows = 0.2f), PhotoInputKind.RASTER))

        val croppedKey = requireNotNull(
            MasterRecipePreviewPlanner.makeKey(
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

        val preview = MasterRecipePreviewPlanner.previewSettings(base, v4Recipe)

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

        val cameraWbPreview = MasterRecipePreviewPlanner.previewSettings(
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
            val preview = MasterRecipePreviewPlanner.previewSettings(base, recipe)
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
            MasterRecipePreviewPlanner.previewSettings(base, retired)
        }
    }

    @Test
    fun thumbnailRasterSlotIsolatesSmallHdrGainMapDecodesFromMainCanvasCache() {
        assertTrue(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = MasterRecipePreviewPlanner.THUMBNAIL_LONG_EDGE))
        assertTrue(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = NativeProcessor.THUMBNAIL_RASTER_MAX_EDGE))
        assertFalse(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = 0))
        assertFalse(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = NativeProcessor.THUMBNAIL_RASTER_MAX_EDGE + 1))
        assertFalse(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = true, edge = 1600))
        assertFalse(NativeProcessor.shouldUseThumbnailRasterSlot(hasHdrGainMap = false, edge = MasterRecipePreviewPlanner.THUMBNAIL_LONG_EDGE))
    }
}
