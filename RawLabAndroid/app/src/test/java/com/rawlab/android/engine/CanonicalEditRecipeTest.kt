package com.rawlab.android.engine

import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.BwMixerSettings
import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.CameraInputProfileSource
import com.rawlab.android.settings.BwMixerWeights
import com.rawlab.android.settings.CameraCalibrationSettings
import com.rawlab.android.settings.ColorGradingSettings
import com.rawlab.android.settings.ColorGradingWheel
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.FilmOpticsSettings
import com.rawlab.android.settings.GrainFormatPreset
import com.rawlab.android.settings.GrainToneCurve
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HslSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.PhotoEffectsSettings
import com.rawlab.android.settings.PointColorSettings
import com.rawlab.android.settings.PointColorSwatch
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.SelectiveColorBand
import com.rawlab.android.settings.SelectiveColorBands
import com.rawlab.android.settings.SelectiveColorMethod
import com.rawlab.android.settings.SelectiveColorSettings
import com.rawlab.android.settings.SharpenV2Settings
import com.rawlab.android.settings.ToneCurveChannels
import com.rawlab.android.settings.ToneCurveMode
import com.rawlab.android.settings.ToneCurveParametric
import com.rawlab.android.settings.ToneCurvePoint
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.ToneCurveShape
import com.rawlab.android.settings.X3fMode
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class CanonicalEditRecipeTest {
    @Test
    fun rawSettingsSerializeToCanonicalV7Json() {
        val settings = EditSettings(
            processing = ProcessingIdentity.C5,
            x3fMode = X3fMode.LEGACY,
            exposureMode = 0,
            blackPoint = -25f,
            whitePoint = 40f,
            vibrance = 15f,
            clarity = 30f,
            dehaze = -10f,
            colorGrading = ColorGradingSettings(
                shadows = ColorGradingWheel(200f, 30f),
                midtones = ColorGradingWheel(45f, 10f),
                highlights = ColorGradingWheel(350f, 20f),
            ),
            curve = ToneCurveSettings(
                mode = ToneCurveMode.CUSTOM,
                points = listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(0.5, 0.6), ToneCurvePoint(1.0, 1.0)),
                channels = ToneCurveChannels(
                    red = ToneCurveShape(ToneCurveMode.CUSTOM, listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(0.5, 0.55), ToneCurvePoint(1.0, 1.0))),
                ),
            ),
            hsl = HslSettings().withValue(0, 0, 12f),
            geometry = GeometrySettings(0.1f, 0.2f, 0.7f, 0.6f, 1, true, false, -2.5f, 0.2f, -0.1f),
            lens = LensSettings(distortion = true, tca = true, autoCrop = false, manual = true, profileId = "lens-and", vignetting = true),
            effects = PhotoEffectsSettings(vignetteAmount = -50f, grainAmount = 25f),
            denoise = DenoiseSettings(enabled = true, luma = 15f, chroma = 60f, coarse = 70f),
            displayChromaDenoise = 1,
        )

        val root = JSONObject(settings.toCanonicalRecipeJson(isRaster = false))
        assertEquals(7, root.getInt("schema_version"))
        assertEquals("legacy", root.getString("x3f_mode"))
        assertEquals(2, root.getJSONObject("processing").getInt("version"))

        val edits = root.getJSONObject("edits")
        assertEquals("scene", edits.getJSONObject("exposure").getString("mode"))
        val tone = edits.getJSONObject("tone")
        assertEquals(-0.25, tone.getDouble("black_point"), 1e-6)
        assertEquals(0.40, tone.getDouble("white_point"), 1e-6)
        assertTrue(tone.getJSONObject("curve").has("channels"))
        assertEquals(0.15, edits.getJSONObject("color").getDouble("vibrance"), 1e-6)
        assertEquals(0.30, edits.getJSONObject("effects").getDouble("clarity"), 1e-6)
        assertEquals(-0.10, edits.getJSONObject("effects").getDouble("dehaze"), 1e-6)
        assertEquals("lens-and", edits.getJSONObject("lens_correction").getString("profile_id"))
        assertEquals(1, edits.getJSONObject("denoise").getInt("chroma_mode"))
        assertTrue(edits.getJSONObject("denoise").getJSONObject("wavelet").getBoolean("enabled"))
    }

    @Test
    fun rasterSettingsSerializeToCanonicalV5WithoutX3fAndForcesSensor() {
        val settings = EditSettings(
            processing = ProcessingIdentity.LEGACY,
            exposureMode = 1,
            lens = LensSettings(distortion = true, manual = false),
            displayChromaDenoise = 2,
        )

        val root = JSONObject(settings.toCanonicalRecipeJson(isRaster = true, includeDenoise = false))
        assertEquals(5, root.getInt("schema_version"))
        assertFalse(root.has("x3f_mode"))
        assertEquals("raster", root.getJSONObject("input").getString("type"))
        val edits = root.getJSONObject("edits")
        assertEquals("sensor", edits.getJSONObject("exposure").getString("mode"))
        assertEquals("none", edits.getJSONObject("white_balance").getString("mode"))
        assertFalse(edits.getJSONObject("lens_correction").has("profile_id"))
        assertEquals(0, edits.getJSONObject("denoise").getInt("chroma_mode"))
        assertFalse(edits.getJSONObject("denoise").has("wavelet"))
    }

    @Test
    fun v012ExtensionsSerializeToCanonicalV17Json() {
        val settings = EditSettings(
            exposureMode = 1,
            colorGrading = ColorGradingSettings(
                shadows = ColorGradingWheel(200f, 30f, -10f),
                global = ColorGradingWheel(45f, 15f, 8f),
                blending = 65f,
                balance = -20f,
            ),
            curve = ToneCurveSettings(
                mode = ToneCurveMode.CUSTOM,
                points = listOf(ToneCurvePoint(0.0, 0.08), ToneCurvePoint(1.0, 0.94)),
                applyToLuminosity = true,
                parametric = ToneCurveParametric(highlights = -12.0, shadows = 18.0),
            ),
        )
        val root = JSONObject(settings.toCanonicalRecipeJson(outputSharpening = OutputSharpening.STANDARD))
        assertEquals(17, root.getInt("schema_version"))
        assertFalse(root.getJSONObject("output").has("sharpening"))
        assertEquals("standard", root.getJSONObject("output").getString("output_sharpening"))
        val curve = root.getJSONObject("edits").getJSONObject("tone").getJSONObject("curve")
        assertTrue(curve.getBoolean("apply_to_luminosity"))
        assertEquals(-12.0, curve.getJSONObject("parametric").getDouble("highlights"), 1e-6)
        val grading = root.getJSONObject("edits").getJSONObject("color_grading")
        assertEquals(-10.0, grading.getJSONObject("shadows").getDouble("luminance"), 1e-6)
        assertEquals(65.0, grading.getDouble("blending"), 1e-6)
        assertEquals(-20.0, grading.getDouble("balance"), 1e-6)
    }

    @Test
    fun unpinnedCurveEndpointsPromoteSchemaVersionTo17WhilePinnedStaysLegacy() {
        val pinned = EditSettings(
            exposureMode = 1,
            curve = ToneCurveSettings(
                mode = ToneCurveMode.CUSTOM,
                points = listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(0.5, 0.6), ToneCurvePoint(1.0, 1.0)),
            ),
        )
        assertEquals(7, JSONObject(pinned.toCanonicalRecipeJson(isRaster = false)).getInt("schema_version"))
        assertEquals(5, JSONObject(pinned.toCanonicalRecipeJson(isRaster = true)).getInt("schema_version"))

        val unpinnedMaster = EditSettings(
            exposureMode = 1,
            curve = ToneCurveSettings(
                mode = ToneCurveMode.CUSTOM,
                points = listOf(ToneCurvePoint(0.0, 0.2), ToneCurvePoint(1.0, 0.8)),
            ),
        )
        assertEquals(17, JSONObject(unpinnedMaster.toCanonicalRecipeJson(isRaster = false)).getInt("schema_version"))
        assertEquals(17, JSONObject(unpinnedMaster.toCanonicalRecipeJson(isRaster = true)).getInt("schema_version"))

        val unpinnedChannel = EditSettings(
            exposureMode = 1,
            curve = ToneCurveSettings(
                channels = ToneCurveChannels(
                    red = ToneCurveShape(ToneCurveMode.CUSTOM, listOf(ToneCurvePoint(0.0, 0.1), ToneCurvePoint(1.0, 1.0))),
                ),
            ),
        )
        assertEquals(17, JSONObject(unpinnedChannel.toCanonicalRecipeJson(isRaster = false)).getInt("schema_version"))

        val freeXMaster = EditSettings(
            exposureMode = 1,
            curve = ToneCurveSettings(
                mode = ToneCurveMode.CUSTOM,
                points = listOf(ToneCurvePoint(0.15, 0.0), ToneCurvePoint(0.85, 1.0)),
            ),
        )
        assertEquals(18, JSONObject(freeXMaster.toCanonicalRecipeJson(isRaster = false)).getInt("schema_version"))
        assertEquals(18, JSONObject(freeXMaster.toCanonicalRecipeJson(isRaster = true)).getInt("schema_version"))
        val freeXChannel = EditSettings(
            exposureMode = 1,
            curve = ToneCurveSettings(
                channels = ToneCurveChannels(
                    blue = ToneCurveShape(ToneCurveMode.CUSTOM, listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(0.9, 1.0))),
                ),
            ),
        )
        assertEquals(18, JSONObject(freeXChannel.toCanonicalRecipeJson(isRaster = false)).getInt("schema_version"))
    }

    @Test
    fun rasterRelativeWhiteBalanceSerializesToCanonicalV17Json() {
        val neutral = EditSettings(customWb = false, temperature = 6500f, tint = 0f)
        val neutralRoot = JSONObject(neutral.toCanonicalRecipeJson(isRaster = true))
        assertEquals("none", neutralRoot.getJSONObject("edits").getJSONObject("white_balance").getString("mode"))

        val relative = EditSettings(customWb = false, temperature = 5800f, tint = 14f)
        val relativeRoot = JSONObject(relative.toCanonicalRecipeJson(isRaster = true))
        assertEquals(17, relativeRoot.getInt("schema_version"))
        val wb = relativeRoot.getJSONObject("edits").getJSONObject("white_balance")
        assertEquals("relative", wb.getString("mode"))
        assertEquals(5800.0, wb.getDouble("relative_temperature"), 1e-6)
        assertEquals(14.0, wb.getDouble("relative_tint"), 1e-6)
    }

    @Test
    fun sdrAndHdrSessionStatesOmitFakePathsAndPreserveCameraVersionAndCoreClamp() {
        val clamped = EditSettings(
            recipeID = "classic",
            strength = 2.0f,
            contrast = 1.9f,
            saturation = 0.1f,
            highlights = 0.9f,
            shadows = -0.9f,
            sharpening = 1.8f,
        )
        val sdrJson = clamped.toSdrSessionStateJson(isRaster = false, lutPath = "/tmp/look.cube")
        assertFalse(sdrJson.contains("session.raw"))
        assertFalse(sdrJson.contains("session.png"))
        val sdrTone = JSONObject(sdrJson).getJSONObject("edits").getJSONObject("tone")
        assertEquals(2.0, sdrTone.getDouble("contrast"), 1e-6)
        assertEquals(0.0, sdrTone.getDouble("saturation"), 1e-6)
        assertEquals(1.0, sdrTone.getDouble("highlights"), 1e-6)
        assertEquals(-1.0, sdrTone.getDouble("shadows"), 1e-6)
        assertEquals(1.8, JSONObject(sdrJson).getJSONObject("edits").getJSONObject("detail").getDouble("sharpening"), 1e-6)

        val cam = HDRCameraDevelopmentSettings(customWhiteBalance = true, temperature = 5100f, tint = -4f)
        for (version in listOf(1, 2, 3)) {
            val devJson = cam.toCameraDevelopmentJson(processingVersion = version)
            assertFalse(devJson.contains("session.raw"))
            assertEquals(version, JSONObject(devJson).getJSONObject("camera_development").getInt("processing_version"))

            val hdrJson = HDRSettings().toHdrSessionStateJson(camera = cam, cameraProcessingVersion = version)
            assertFalse(hdrJson.contains("session.raw"))
            assertEquals(version, JSONObject(hdrJson).getJSONObject("camera_development").getInt("processing_version"))
        }
    }

    @Test
    fun v014FeaturesPromoteToSchemaVersion20AndDefaultsStayLegacy() {
        val neutralRaw = JSONObject(EditSettings(exposureMode = 1).toCanonicalRecipeJson(isRaster = false))
        assertEquals(7, neutralRaw.getInt("schema_version"))
        val neutralEdits = neutralRaw.getJSONObject("edits")
        assertFalse(neutralEdits.getJSONObject("color").has("calibration"))
        assertFalse(neutralEdits.getJSONObject("color").has("point_color"))
        assertFalse(neutralEdits.getJSONObject("color").has("selective_color"))
        assertFalse(neutralEdits.getJSONObject("color").has("bw"))
        assertFalse(neutralEdits.getJSONObject("effects").has("texture"))
        assertFalse(neutralEdits.getJSONObject("detail").has("luminance_v2"))

        val v14 = EditSettings(
            texture = 25f,
            calibration = CameraCalibrationSettings(shadowTint = -10f),
            pointColor = PointColorSettings(listOf(PointColorSwatch(srcHue = 200f, hueShift = 10f))),
            selectiveColor = SelectiveColorSettings(
                method = SelectiveColorMethod.ABSOLUTE,
                bands = SelectiveColorBands(reds = SelectiveColorBand(cyan = 12f)),
            ),
            bwMixer = BwMixerSettings(enabled = true, mixer = BwMixerWeights(red = 30f)),
            sharpenV2 = SharpenV2Settings(luminanceV2 = true, radius = 1.5f),
            filmOptics = FilmOpticsSettings(halationAmount = 20f, bloomAmount = 15f),
            effects = PhotoEffectsSettings(grainToneCurve = GrainToneCurve.NEGATIVE_ASYMMETRIC, grainFormatPreset = GrainFormatPreset.FILM_135),
            lens = LensSettings(defringePurpleAmount = 8f),
        )
        val v14Root = JSONObject(v14.toCanonicalRecipeJson(isRaster = true))
        assertEquals(20, v14Root.getInt("schema_version"))
        val edits = v14Root.getJSONObject("edits")
        assertEquals(-10.0, edits.getJSONObject("color").getJSONObject("calibration").getDouble("shadow_tint"), 1e-6)
        assertEquals("absolute", edits.getJSONObject("color").getJSONObject("selective_color").getString("method"))
        assertTrue(edits.getJSONObject("color").getJSONObject("bw").getBoolean("enabled"))
        assertEquals(0.25, edits.getJSONObject("effects").getDouble("texture"), 1e-6)
        assertEquals("negative_asymmetric", edits.getJSONObject("effects").getString("grain_tone_curve"))
        assertEquals("135", edits.getJSONObject("effects").getString("grain_format_preset"))
        assertEquals(20.0, edits.getJSONObject("effects").getJSONObject("halation").getDouble("amount"), 1e-6)
        assertEquals(15.0, edits.getJSONObject("effects").getJSONObject("bloom").getDouble("amount"), 1e-6)
        assertTrue(edits.getJSONObject("detail").getBoolean("luminance_v2"))
        assertEquals(1.5, edits.getJSONObject("detail").getDouble("sharpening_radius"), 1e-6)
        assertEquals(8.0, edits.getJSONObject("lens_correction").getDouble("defringe_purple_amount"), 1e-6)
    }

    @Test
    fun analogLosslessPassThroughRoundTripsAndEmitsV21() {
        val diffJson = """{"enabled":true,"family":"Shadow-Retaining Mist","preset":"Light 1/4","intensity":0.85}"""
        val filmJson = """{"enabled":true,"stock":"Portra 160","format":"120","strength":0.9}"""
        val withAnalog = EditSettings(
            exposureMode = 1,
            opticalDiffusionJson = diffJson,
            filmEmulsionJson = filmJson,
        )
        val encoded = com.rawlab.android.settings.StructuredSettingsCodec.encode(withAnalog, "photo_edit")
        val decoded = com.rawlab.android.settings.StructuredSettingsCodec.decode(encoded, "photo_edit")
        assertEquals(JSONObject(diffJson).toString(), JSONObject(decoded.opticalDiffusionJson!!).toString())
        assertEquals(JSONObject(filmJson).toString(), JSONObject(decoded.filmEmulsionJson!!).toString())

        val recipeRoot = JSONObject(decoded.toCanonicalRecipeJson(isRaster = false))
        assertEquals(21, recipeRoot.getInt("schema_version"))
        val edits = recipeRoot.getJSONObject("edits")
        assertEquals("Shadow-Retaining Mist", edits.getJSONObject("optical_diffusion").getString("family"))
        assertEquals("Light 1/4", edits.getJSONObject("optical_diffusion").getString("preset"))
        assertEquals("Portra 160", edits.getJSONObject("film_emulsion").getString("stock"))

        val legacyDiffJson = """{"enabled":true,"family":"Black Pro-Mist","preset":"Quarter","intensity":0.85}"""
        val legacyDecoded = com.rawlab.android.settings.StructuredSettingsCodec.decode(
            com.rawlab.android.settings.StructuredSettingsCodec.encode(EditSettings(opticalDiffusionJson = legacyDiffJson), "photo_edit"),
            "photo_edit",
        )
        val legacyRecipe = JSONObject(legacyDecoded.toCanonicalRecipeJson(isRaster = false))
        assertEquals("Black Pro-Mist", legacyRecipe.getJSONObject("edits").getJSONObject("optical_diffusion").getString("family"))

        val basePayload = JSONObject(com.rawlab.android.settings.StructuredSettingsCodec.encode(EditSettings(), "photo_edit").removePrefix("v3:"))
        basePayload.getJSONObject("settings").put("opticalDiffusion", JSONObject.NULL)
        basePayload.getJSONObject("settings").put("filmEmulsion", JSONObject.NULL)
        val decodedNull = com.rawlab.android.settings.StructuredSettingsCodec.decode("v3:" + basePayload.toString(), "photo_edit")
        assertEquals(null, decodedNull.opticalDiffusionJson)
        assertEquals(null, decodedNull.filmEmulsionJson)

        val badPayload = JSONObject(basePayload.toString())
        badPayload.getJSONObject("settings").put("opticalDiffusion", "not-an-object")
        var rejected = false
        try {
            com.rawlab.android.settings.StructuredSettingsCodec.decode("v3:" + badPayload.toString(), "photo_edit")
        } catch (_: IllegalArgumentException) {
            rejected = true
        }
        assertTrue(rejected)
    }

    @Test
    fun tiffAndWideGamutOptionsPromoteToSchema24WhileDngForcesSrgb() {
        val base = EditSettings(exposureMode = 1)

        val tiffRoot = JSONObject(
            base.toCanonicalRecipeJson(
                isRaster = false,
                outputFormat = ExportFormat.TIFF,
                tiffCompression = TiffCompression.LZW,
                exportColorSpace = ExportColorSpace.DISPLAY_P3,
            ),
        )
        assertEquals(24, tiffRoot.getInt("schema_version"))
        val tiffOutput = tiffRoot.getJSONObject("output")
        assertEquals("tiff", tiffOutput.getString("format"))
        assertEquals("lzw", tiffOutput.getString("tiff_compression"))
        assertEquals("display_p3", tiffOutput.getString("color_space"))

        val tiffDefaultDeflate = JSONObject(
            base.toCanonicalRecipeJson(
                isRaster = false,
                outputFormat = ExportFormat.TIFF,
                tiffCompression = TiffCompression.DEFLATE,
                exportColorSpace = ExportColorSpace.SRGB,
            ),
        )
        assertEquals(24, tiffDefaultDeflate.getInt("schema_version"))
        assertEquals("deflate", tiffDefaultDeflate.getJSONObject("output").getString("tiff_compression"))
        assertFalse(tiffDefaultDeflate.getJSONObject("output").has("color_space"))

        val jpegProPhoto = JSONObject(
            base.toCanonicalRecipeJson(
                isRaster = false,
                outputFormat = ExportFormat.JPEG,
                exportColorSpace = ExportColorSpace.PROPHOTO_RGB,
            ),
        )
        assertEquals(24, jpegProPhoto.getInt("schema_version"))
        val jpegOutput = jpegProPhoto.getJSONObject("output")
        assertEquals("jpeg", jpegOutput.getString("format"))
        assertFalse(jpegOutput.has("tiff_compression"))
        assertEquals("prophoto_rgb", jpegOutput.getString("color_space"))

        val dngIgnoredWideGamut = JSONObject(
            base.toCanonicalRecipeJson(
                isRaster = false,
                outputFormat = ExportFormat.DNG,
                tiffCompression = TiffCompression.LZW,
                exportColorSpace = ExportColorSpace.ADOBE_RGB,
            ),
        )
        assertEquals(7, dngIgnoredWideGamut.getInt("schema_version"))
        assertFalse(dngIgnoredWideGamut.has("output"))

        val sessionState = JSONObject(
            base.toSdrSessionStateJson(
                isRaster = false,
                outputFormat = ExportFormat.TIFF,
                tiffCompression = TiffCompression.LZW,
                exportColorSpace = ExportColorSpace.ADOBE_RGB,
            ),
        )
        assertTrue(sessionState.getInt("schema_version") >= 24)
        assertEquals("lzw", sessionState.getJSONObject("output").getString("tiff_compression"))
        assertEquals("adobe_rgb", sessionState.getJSONObject("output").getString("color_space"))

        fun validateWithOutputPath(recipe: JSONObject, outPath: String) {
            val copy = JSONObject(recipe.toString())
            copy.getJSONObject("input").put("path", "test.dng")
            copy.getJSONObject("output").put("path", outPath)
            CanonicalEditRecipe.validateRecipeJson(copy.toString())
        }
        validateWithOutputPath(tiffRoot, "out.tif")
        validateWithOutputPath(jpegProPhoto, "out.jpg")
        val v25Settings = EditSettings(
            exposureMode = 1,
            processing = ProcessingIdentity.V4,
            inputProfile = CameraInputProfileSettings(
                source = CameraInputProfileSource.DNG_EMBEDDED,
                dngProfileIndex = 0,
            ),
        )
        val v25Coexistence = JSONObject(
            v25Settings.toCanonicalRecipeJson(
                isRaster = false,
                outputFormat = ExportFormat.TIFF,
                tiffCompression = TiffCompression.LZW,
                exportColorSpace = ExportColorSpace.PROPHOTO_RGB,
            ),
        )
        assertEquals(25, v25Coexistence.getInt("schema_version"))
        assertEquals("dng_embedded", v25Coexistence.getJSONObject("edits").getJSONObject("input_profile").getString("source"))
        val v25Out = v25Coexistence.getJSONObject("output")
        assertEquals("tiff", v25Out.getString("format"))
        assertEquals("lzw", v25Out.getString("tiff_compression"))
        assertEquals("prophoto_rgb", v25Out.getString("color_space"))
        validateWithOutputPath(v25Coexistence, "out.tif")
    }

    @Test
    fun previewDisplayExposureModeEmitsSchema29AndTlv3WhileLegacyPreviewStaysUnchanged() {
        val defaultRaw = EditSettings()
        assertEquals(3, defaultRaw.exposureMode)
        val rawRecipe = JSONObject(defaultRaw.toCanonicalRecipeJson(isRaster = false))
        assertEquals(29, rawRecipe.getInt("schema_version"))
        assertEquals("preview_display", rawRecipe.getJSONObject("edits").getJSONObject("exposure").getString("mode"))
        val rawForValidation = JSONObject(rawRecipe.toString())
        rawForValidation.getJSONObject("input").put("path", "test.dng")
        rawForValidation.put("output", JSONObject().put("path", "out.jpg").put("format", "jpeg"))
        CanonicalEditRecipe.validateRecipeJson(rawForValidation.toString())

        val tlvState = ParamsCanonicalState.fromSdr(defaultRaw, isRaster = false)
        val expRec = requireNotNull(tlvState.records[TlvTag.EXPOSURE_MODE])
        val expVal = java.nio.ByteBuffer.wrap(expRec.payload).order(java.nio.ByteOrder.LITTLE_ENDIAN).int
        assertEquals(3, expVal)

        val rasterRecipe = JSONObject(defaultRaw.toCanonicalRecipeJson(isRaster = true))
        assertEquals(5, rasterRecipe.getInt("schema_version"))
        assertEquals("sensor", rasterRecipe.getJSONObject("edits").getJSONObject("exposure").getString("mode"))

        val legacyPreview = EditSettings(exposureMode = 1)
        val legacyRecipe = JSONObject(legacyPreview.toCanonicalRecipeJson(isRaster = false))
        assertEquals(7, legacyRecipe.getInt("schema_version"))
        assertEquals("preview", legacyRecipe.getJSONObject("edits").getJSONObject("exposure").getString("mode"))

        assertEquals(listOf(0, 3, 2, 1), com.rawlab.android.settings.ExposureModeOrder.displayToMode.toList())
        for (i in 0..3) {
            val mode = com.rawlab.android.settings.ExposureModeOrder.modeForDisplayIndex(i)
            assertEquals(i, com.rawlab.android.settings.ExposureModeOrder.displayIndexForMode(mode))
        }
    }
}
