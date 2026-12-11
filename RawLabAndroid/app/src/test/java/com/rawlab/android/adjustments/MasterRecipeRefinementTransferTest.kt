package com.rawlab.android.adjustments

import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.applyRecipe
import com.rawlab.android.settings.*
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import java.io.File

class MasterRecipeRefinementTransferTest {
    private val recipe = MasterRecipe.decode(JSONObject(File("../../Shared/fixtures/master-recipe-v4.json").readText()))
    private val context = AdjustmentTransferContext("source", true, setOf("recipe:${recipe.id}"), cameraTemperature = 5200f, cameraTint = 10f)
    private val fields = setOf(AdjustmentField.BLACK_POINT, AdjustmentField.WHITE_POINT, AdjustmentField.VIBRANCE,
        AdjustmentField.CLARITY, AdjustmentField.DEHAZE, AdjustmentField.CURVE, AdjustmentField.S_CURVE,
        AdjustmentField.GRADING_SHADOWS, AdjustmentField.GRADING_MIDTONES, AdjustmentField.GRADING_HIGHLIGHTS)

    @Test fun fullAndPartialTransfersRespectVersionFour() {
        for (strength in listOf(0f, .5f, 1f, 2f)) {
            val source = EditSettings().applyRecipe(recipe).copy(strength = strength)
            val partial = AdjustmentTransfer.capture(AdjustmentScope.Custom(fields), source, context)
            val plain = AdjustmentTransfer.prepare(partial, EditSettings(), context)
            assertNull(plain.recipeID)
            assertEquals(source.renderBlackPoint, plain.blackPoint); assertEquals(source.renderWhitePoint, plain.whitePoint)
            assertEquals(source.renderVibrance, plain.vibrance); assertEquals(source.renderClarity, plain.clarity)
            assertEquals(source.renderDehaze, plain.dehaze); assertEquals(source.renderCurve, plain.curve)
            assertEquals(source.renderColorGrading, plain.colorGrading)
            val full = AdjustmentTransfer.capture(AdjustmentScope.All, source, context)
            val copied = AdjustmentTransfer.prepare(full, EditSettings(), context)
            assertEquals(4, copied.masterRecipeSettingsVersion); assertEquals(source.recipeID, copied.recipeID)
            assertEquals(source.blackPoint, copied.blackPoint); assertEquals(source.curve, copied.curve)
            assertEquals(source.colorGrading, copied.colorGrading); assertEquals(strength, copied.strength)
        }
    }

    @Test fun oldDependencySelectionDetachesAndStrengthOnlyPreservesUnselectedEffects() {
        val source = EditSettings().applyRecipe(recipe).copy(strength = .5f)
        val incomplete = AdjustmentTransfer.capture(AdjustmentScope.Custom(AdjustmentField.RECIPE_DEPENDENCIES), source, context)
        val separate = AdjustmentTransfer.prepare(incomplete, EditSettings(), context)
        assertNull(separate.recipeID); assertEquals("recipe-lut:${recipe.id}", separate.film)
        val target = source.copy(tint = 0f)
        val strength = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.STRENGTH)), source.copy(strength = 1f), context)
        val changed = AdjustmentTransfer.prepare(strength, target, context)
        assertEquals(target.renderBlackPoint, changed.renderBlackPoint); assertEquals(target.renderWhitePoint, changed.renderWhitePoint)
        assertEquals(target.renderVibrance, changed.renderVibrance); assertEquals(target.renderClarity, changed.renderClarity)
        assertEquals(target.renderDehaze, changed.renderDehaze); assertEquals(target.renderColorGrading, changed.renderColorGrading)
        assertEquals(target.renderCurve, changed.renderCurve)
    }

    @Test fun fullAndPartialTransfersRespectVersionFive() {
        val v5 = MasterRecipe.decode(JSONObject(File("../../Shared/fixtures/master-recipe-v5.json").readText()))
        val v5Context = AdjustmentTransferContext(
            "source", true, setOf("recipe:${v5.id}"),
            cameraTemperature = 5200f, cameraTint = 10f,
            recipeTintDefaults = mapOf(v5.id to v5.tint),
        )
        val v5Fields = AdjustmentField.V5_REFINEMENT_SCALARS + AdjustmentField.V5_CONFIG_FIELDS + AdjustmentField.SELECTIVE_COLOR

        for (strength in listOf(0f, 0.5f, 1f, 1.5f, 2f)) {
            val source = EditSettings(effects = PhotoEffectsSettings(vignetteAmount = -25f))
                .applyRecipe(v5).copy(strength = strength)
            // Full transfer preserves settingsVersion = 5 and logical values.
            val full = AdjustmentTransfer.capture(AdjustmentScope.All, source, v5Context)
            val copied = AdjustmentTransfer.prepare(full, EditSettings(), v5Context)
            assertEquals(5, copied.masterRecipeSettingsVersion)
            assertEquals(v5.id, copied.recipeID)
            assertEquals(strength, copied.strength)
            assertEquals(source.texture, copied.texture)
            assertEquals(source.calibration, copied.calibration)
            assertEquals(source.selectiveColor, copied.selectiveColor)
            assertEquals(source.filmOptics, copied.filmOptics)
            assertEquals(source.effects.grainAmount, copied.effects.grainAmount)
            assertEquals(source.effects.grainSize, copied.effects.grainSize)
            assertEquals(source.effects.grainRoughness, copied.effects.grainRoughness)
            assertEquals(source.effects.grainToneCurve, copied.effects.grainToneCurve)
            assertEquals(source.effects.grainFormatPreset, copied.effects.grainFormatPreset)
            assertEquals(source.curve, copied.curve)
            assertEquals(source.colorGrading, copied.colorGrading)

            // Exact v5 recipe dependency set also transfers full v5 recipe without touching target vignette.
            val depsPayload = AdjustmentTransfer.capture(AdjustmentScope.Custom(AdjustmentField.recipeDependencies(5)), source, v5Context)
            val depsCopied = AdjustmentTransfer.prepare(depsPayload, EditSettings(effects = PhotoEffectsSettings(vignetteAmount = -50f)), v5Context)
            assertEquals(5, depsCopied.masterRecipeSettingsVersion)
            assertEquals(v5.id, depsCopied.recipeID)
            assertEquals(-50f, depsCopied.effects.vignetteAmount)
            assertEquals(source.effects.grainAmount, depsCopied.effects.grainAmount)

            // Partial v5 fields onto plain target materialize scaled render values.
            val partial = AdjustmentTransfer.capture(AdjustmentScope.Custom(v5Fields), source, v5Context)
            val plain = AdjustmentTransfer.prepare(partial, EditSettings(), v5Context)
            assertNull(plain.recipeID)
            assertEquals(source.renderTexture, plain.texture)
            assertEquals(source.renderCalibration, plain.calibration)
            assertEquals(source.renderSelectiveColor, plain.selectiveColor)
            assertEquals(source.renderFilmOptics, plain.filmOptics)
            assertEquals(source.renderEffects.grainAmount, plain.effects.grainAmount)
            assertEquals(source.effects.grainSize, plain.effects.grainSize)
            assertEquals(source.effects.grainRoughness, plain.effects.grainRoughness)
            assertEquals(source.effects.grainToneCurve, plain.effects.grainToneCurve)
            assertEquals(source.effects.grainFormatPreset, plain.effects.grainFormatPreset)
        }
    }

    @Test fun partialV5LookDowngradesToNeutralAndInvertsOrRejectsSelectiveColorAndV5Scalars() {
        val v5 = MasterRecipe.decode(JSONObject(File("../../Shared/fixtures/master-recipe-v5.json").readText()))
        val v5Context = AdjustmentTransferContext(
            "source", true, setOf("recipe:${v5.id}"),
            cameraTemperature = 5200f, cameraTint = 10f,
        )
        val source = EditSettings().applyRecipe(v5).copy(strength = 0.5f)

        // Incomplete v5 dependencies (only v4 deps, missing v5 controls) detach to neutral (NOT recipe-lut!).
        val incomplete = AdjustmentTransfer.capture(AdjustmentScope.Custom(AdjustmentField.recipeDependencies(4)), source, v5Context)
        val detached = AdjustmentTransfer.prepare(incomplete, EditSettings(), v5Context)
        assertNull(detached.recipeID)
        assertEquals("neutral", detached.film)
        assertEquals(3, detached.masterRecipeSettingsVersion)

        // Look-only transfer from v5 also downgrades to neutral.
        val lookOnly = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.LOOK)), source, v5Context)
        val lookOnlyResult = AdjustmentTransfer.prepare(lookOnly, EditSettings(exposure = 0.5f), v5Context)
        assertNull(lookOnlyResult.recipeID)
        assertEquals("neutral", lookOnlyResult.film)
        assertEquals(0.5f, lookOnlyResult.exposure)

        // Selective color & v5 scalars invert losslessly onto a v5 target at different strength.
        val scAndScalars = AdjustmentTransfer.capture(
            AdjustmentScope.Custom(setOf(
                AdjustmentField.SELECTIVE_COLOR,
                AdjustmentField.TEXTURE,
                AdjustmentField.CALIBRATION_RED_HUE,
                AdjustmentField.HALATION_AMOUNT,
                AdjustmentField.BLOOM_AMOUNT,
                AdjustmentField.GRAIN_AMOUNT,
            )),
            source,
            v5Context,
        )
        val v5TargetQuarter = EditSettings().applyRecipe(v5).copy(strength = 0.25f, tint = 0f)
        val inverted = AdjustmentTransfer.prepare(scAndScalars, v5TargetQuarter, v5Context)
        assertEquals(5, inverted.masterRecipeSettingsVersion)
        assertEquals(source.renderSelectiveColor, inverted.renderSelectiveColor)
        assertEquals(source.renderTexture, inverted.renderTexture)
        assertEquals(source.renderCalibration.redHue, inverted.renderCalibration.redHue)
        assertEquals(source.renderFilmOptics.halationAmount, inverted.renderFilmOptics.halationAmount)
        assertEquals(source.renderFilmOptics.bloomAmount, inverted.renderFilmOptics.bloomAmount)
        assertEquals(source.renderEffects.grainAmount, inverted.renderEffects.grainAmount)
        // Stored logical value was doubled (0.5 / 0.25 = 2x) to preserve effective contribution at 0.25 strength.
        assertEquals(12f, inverted.selectiveColor.bands.blacks.cyan)
        assertEquals(12f, inverted.texture)
        assertEquals(20f, inverted.effects.grainAmount)

        // Non-zero selective color onto v5 target at strength = 0 must reject as UNREPRESENTABLE.
        val v5TargetZero = EditSettings().applyRecipe(v5).copy(strength = 0f, tint = 0f)
        val scOnly = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.SELECTIVE_COLOR)), source, v5Context)
        val scError = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.prepare(scOnly, v5TargetZero, v5Context)
        }
        assertEquals(AdjustmentFailure.UNREPRESENTABLE, scError.reason)

        // Non-zero v5 scalar (grain amount) onto v5 target at strength = 0 must reject as UNREPRESENTABLE.
        val grainOnly = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.GRAIN_AMOUNT)), source, v5Context)
        val grainError = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.prepare(grainOnly, v5TargetZero, v5Context)
        }
        assertEquals(AdjustmentFailure.UNREPRESENTABLE, grainError.reason)

        // Strength-only change on v5 target preserves unselected effective v5 contributions.
        val v5Half = source.copy(tint = 0f)
        val strengthOne = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.STRENGTH)), v5Half.copy(strength = 1f), v5Context)
        val preserved = AdjustmentTransfer.prepare(strengthOne, v5Half, v5Context)
        assertEquals(v5Half.renderTexture, preserved.renderTexture)
        assertEquals(v5Half.renderCalibration, preserved.renderCalibration)
        assertEquals(v5Half.renderSelectiveColor, preserved.renderSelectiveColor)
        assertEquals(v5Half.renderFilmOptics, preserved.renderFilmOptics)
        assertEquals(v5Half.renderEffects.grainAmount, preserved.renderEffects.grainAmount)
    }
}
