package com.rawlab.android.editor

import androidx.compose.ui.geometry.Offset
import com.rawlab.android.editor.canvas.MaskCanvasGestureSession
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.MaskGeometryMath
import com.rawlab.android.editor.canvas.PhotoImageRect
import com.rawlab.android.editor.inspection.InspectionColorSample
import com.rawlab.android.engine.stage4ProbeSettings
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test

class LocalMaskSpotHealStage4AndGeometryTest {
    @Test fun stage4ProbeStripsAllPostStage4OperatorsAndPreservesStage1To4IncludingSpotHeal() {
        val spot = SpotHealSettings(
            listOf(
                SpotHealItem(
                    id = "s1",
                    mode = SpotHealMode.CLONE,
                    shape = SpotHealShape.CIRCLE,
                    sourceMode = SpotHealSourceMode.MANUAL,
                    target = MaskPoint(0.4f, 0.5f),
                    source = MaskPoint(0.6f, 0.5f),
                ),
            ),
        )
        val masks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "l1", name = "Sky")))
        val rich = EditSettings(
            film = "velvia",
            recipeID = "master-1",
            strength = 0.7f,
            exposure = 0.8f,
            highlights = -0.3f,
            shadows = 0.4f,
            contrast = 1.25f,
            toneCurve = 0.35f,
            saturation = 1.3f,
            customWb = true,
            temperature = 5200f,
            tint = 12f,
            denoise = DenoiseSettings(enabled = true, luma = 12f, chroma = 18f, coarse = 4f),
            sharpening = 0.6f,
            effects = PhotoEffectsSettings(vignetteMidpoint = 30f, grainAmount = 20f),
            hsl = HslSettings(List(24) { 10f }),
            lens = LensSettings(distortion = true, defringePurpleAmount = 10f),
            geometry = GeometrySettings(cropWidth = 0.8f, quarterTurns = 1),
            blackPoint = -15f,
            whitePoint = 20f,
            vibrance = 35f,
            clarity = 25f,
            dehaze = 18f,
            texture = 22f,
            calibration = CameraCalibrationSettings(shadowTint = 10f, redHue = 15f),
            pointColor = PointColorSettings(listOf(PointColorSwatch(srcHue = 120f, hueShift = 10f))),
            selectiveColor = SelectiveColorSettings(
                bands = SelectiveColorBands(reds = SelectiveColorBand(cyan = 15f)),
            ),
            bwMixer = BwMixerSettings(enabled = true),
            sharpenV2 = SharpenV2Settings(luminanceV2 = true, detail = 0.6f),
            filmOptics = FilmOpticsSettings(halationAmount = 30f),
            colorGrading = ColorGradingSettings(global = ColorGradingWheel(hue = 45f, saturation = 20f)),
            curve = ToneCurveSettings(
                ToneCurveMode.CUSTOM,
                listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(1.0, 0.9)),
            ),
            localMasks = masks,
            spotHeal = spot,
        )

        val stage4 = stage4ProbeSettings(rich, PhotoInputKind.RAW)
        assertEquals(0.8f, stage4.exposure)
        assertEquals(-0.3f, stage4.highlights)
        assertEquals(0.4f, stage4.shadows)
        assertTrue(stage4.customWb)
        assertEquals(5200f, stage4.temperature)
        assertEquals(12f, stage4.tint)
        assertEquals(CameraCalibrationSettings(shadowTint = 10f, redHue = 15f), stage4.calibration)
        assertEquals(rich.lens, stage4.lens)
        assertEquals(rich.geometry, stage4.geometry)
        assertEquals(rich.denoise, stage4.denoise)
        assertEquals(spot, stage4.spotHeal)

        assertEquals("neutral", stage4.film)
        assertNull(stage4.recipeID)
        assertEquals(1f, stage4.strength)
        assertEquals(1f, stage4.contrast)
        assertEquals(0f, stage4.toneCurve)
        assertEquals(1f, stage4.saturation)
        assertEquals(0f, stage4.vibrance)
        assertEquals(0f, stage4.blackPoint)
        assertEquals(0f, stage4.whitePoint)
        assertEquals(0f, stage4.clarity)
        assertEquals(0f, stage4.dehaze)
        assertEquals(0f, stage4.texture)
        assertEquals(0f, stage4.sharpening)
        assertEquals(SharpenV2Settings(), stage4.sharpenV2)
        assertEquals(PhotoEffectsSettings(), stage4.effects)
        assertEquals(FilmOpticsSettings(), stage4.filmOptics)
        assertEquals(HslSettings(), stage4.hsl)
        assertEquals(PointColorSettings(), stage4.pointColor)
        assertEquals(SelectiveColorSettings(), stage4.selectiveColor)
        assertEquals(BwMixerSettings(), stage4.bwMixer)
        assertEquals(ColorGradingSettings(), stage4.colorGrading)
        assertEquals(ToneCurveSettings(), stage4.curve)
        assertEquals(LocalMaskStackSettings(), stage4.localMasks)
    }

    @Test fun selectedRasterComponentIsPaintedOnlyInsideThePhoto() {
        fun draft(component: LocalMaskComponent): AdjustmentDraft {
            val settings = EditSettings(
                localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "l1", components = listOf(component)))),
            )
            return AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, settings)
        }
        fun begins(draft: AdjustmentDraft, x: Float = 400f): Boolean = MaskCanvasGestureSession(
            MaskCanvasState(draft, onUpdateDraft = { _, _ -> fail("Canvas must not edit this component") }),
            PhotoImageRect(0f, 0f, 800f, 600f),
            TestBitmaps.pair(),
            hitRadiusPx = 24f,
        ).tryBegin(Offset(x, 300f))

        val raster = draft(
            LocalMaskComponent(id = "c1", kind = MaskComponentKind.RASTER, raster = RasterMask(4, 4, "AQ+/Zg==")),
        )
        assertEquals("c1", raster.activeMaskComponentId)
        assertEquals("raster", raster.maskToolMode)
        assertTrue(begins(raster))
        assertFalse(begins(raster, x = 900f))
        assertTrue(begins(draft(LocalMaskComponent(id = "c1", kind = MaskComponentKind.RADIAL_GRADIENT))))
    }

    @Test fun stage4ProbeKeepsOpticalDiffusionAndStripsFilmEmulsion() {
        val diffusion = """{"enabled":true,"intensity":1.0}"""
        val emulsion = """{"enabled":true,"stock":"portra400"}"""
        val stage4 = stage4ProbeSettings(
            EditSettings(opticalDiffusionJson = diffusion, filmEmulsionJson = emulsion),
            PhotoInputKind.RAW,
        )
        assertEquals(diffusion, stage4.opticalDiffusionJson)
        assertNull(stage4.filmEmulsionJson)
    }

    @Test fun stage4ProbeScalesV5CameraCalibrationByRecipeStrength() {
        val baseCal = CameraCalibrationSettings(shadowTint = 10f, redHue = -12f, greenHue = 12f, blueHue = -16f, blueSaturation = 20f)
        val v5 = EditSettings(
            recipeID = "hamada_daylight_v2",
            masterRecipeSettingsVersion = 5,
            strength = 0.5f,
            calibration = baseCal,
        )

        val halfStage4 = stage4ProbeSettings(v5, PhotoInputKind.RAW)
        assertNull(halfStage4.recipeID)
        assertEquals(3, halfStage4.masterRecipeSettingsVersion)
        assertEquals(1f, halfStage4.strength)
        assertEquals(v5.renderCalibration, halfStage4.calibration)
        assertEquals(-8f, halfStage4.calibration.blueHue, 1e-4f)
        assertEquals(6f, halfStage4.calibration.greenHue, 1e-4f)

        val zeroStage4 = stage4ProbeSettings(v5.copy(strength = 0f), PhotoInputKind.RAW)
        assertEquals(CameraCalibrationSettings(), zeroStage4.calibration)

        val boostedStage4 = stage4ProbeSettings(v5.copy(strength = 1.5f), PhotoInputKind.RAW)
        assertEquals(-24f, boostedStage4.calibration.blueHue, 1e-4f)
        assertEquals(18f, boostedStage4.calibration.greenHue, 1e-4f)

        val v4Stage4 = stage4ProbeSettings(v5.copy(masterRecipeSettingsVersion = 4, strength = 0.5f), PhotoInputKind.RAW)
        assertEquals(baseCal, v4Stage4.calibration)
    }

    @Test fun stage4EyedropperAcceptsNearGrayAndUpdatesColorAndLuminanceRanges() {
        assertTrue(isStage4EyedropperAvailabilityAcceptable(HslTargetAvailability.AVAILABLE))
        assertTrue(isStage4EyedropperAvailabilityAcceptable(HslTargetAvailability.NEAR_GRAY))
        assertFalse(isStage4EyedropperAvailabilityAcceptable(HslTargetAvailability.FAILED))
        assertFalse(isStage4EyedropperAvailabilityAcceptable(HslTargetAvailability.OUTSIDE))
        assertFalse(isStage4EyedropperAvailabilityAcceptable(HslTargetAvailability.NONFINITE))
        assertFalse(isStage4EyedropperAvailabilityAcceptable(HslTargetAvailability.STALE))

        val graySample = InspectionColorSample(
            r = 140,
            g = 140,
            b = 140,
            hueDeg = 0.0,
            saturationPct = 0.0,
            brightnessPct = 54.9,
            luminance = 0.55,
        )
        val colorComp = LocalMaskComponent(id = "c1", kind = MaskComponentKind.COLOR_RANGE)
        val updatedColor = applyStage4EyedropperSample(colorComp, graySample)
        assertEquals(0f, updatedColor.colorRange.srcHue, 1e-4f)
        assertEquals(0f, updatedColor.colorRange.srcSaturation, 1e-4f)
        assertEquals(0.549f, updatedColor.colorRange.srcLuminance, 1e-3f)

        val lumComp = LocalMaskComponent(id = "l1", kind = MaskComponentKind.LUMINANCE_RANGE)
        val updatedLum = applyStage4EyedropperSample(lumComp, graySample)
        assertEquals(0.40f, updatedLum.luminanceRange.low, 1e-4f)
        assertEquals(0.70f, updatedLum.luminanceRange.high, 1e-4f)
    }

    @Test fun radialMidFactorAndPortraitEdgeSpotHealRadiusMatchNativeGeometry() {
        assertEquals(0.75f, MaskGeometryMath.radialMidFactor(feather = 50f, midpoint = 50f), 1e-5f)
        assertEquals(0.30f, MaskGeometryMath.radialMidFactor(feather = 100f, midpoint = 30f), 1e-5f)
        assertEquals(1.00f, MaskGeometryMath.radialMidFactor(feather = 0f, midpoint = 20f), 1e-5f)

        assertEquals(0.2f, MaskGeometryMath.spotHealSourceRadiusDx(0.1f, srcW = 1000, srcH = 2000), 1e-6f)
        val portraitPx = MaskGeometryMath.spotHealRadiusPx(
            target = MaskPoint(0.95f, 0.5f),
            targetPx = Offset(950f, 1000f),
            radius = 0.1f,
            srcW = 1000,
            srcH = 2000,
            minPx = 6f,
        ) { pt ->
            if (pt.x in 0f..1f && pt.y in 0f..1f) Offset(pt.x * 1000f, pt.y * 2000f) else null
        }
        assertEquals(200f, portraitPx, 1e-3f)
    }
}
