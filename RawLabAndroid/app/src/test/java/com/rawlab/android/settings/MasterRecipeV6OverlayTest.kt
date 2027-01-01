package com.rawlab.android.settings

import com.rawlab.android.adjustments.AdjustmentField
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentScope
import com.rawlab.android.adjustments.AdjustmentTransfer
import com.rawlab.android.adjustments.AdjustmentTransferContext
import com.rawlab.android.batch.BatchSourceSnapshot
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.AsShotWhiteBalance
import com.rawlab.android.editor.EditorAdjustmentRules
import com.rawlab.android.editor.EditorResetContext
import com.rawlab.android.editor.EditorResetResult
import com.rawlab.android.editor.EditorResetScope
import com.rawlab.android.editor.LookPreviewPlanner
import com.rawlab.android.engine.ParamsBinaryTlv
import com.rawlab.android.engine.ParamsCanonicalState
import com.rawlab.android.engine.TlvFrameBuilder
import com.rawlab.android.engine.TlvMode
import com.rawlab.android.engine.TlvOp
import com.rawlab.android.engine.TlvTag
import com.rawlab.android.engine.toSdrSessionStateJson
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.applyRecipe
import com.rawlab.android.looks.applyRecipeFromOriginal
import com.rawlab.android.looks.findById
import com.rawlab.android.looks.selectable
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class MasterRecipeV6OverlayTest {
    private val catalog: List<MasterRecipe> by lazy {
        val rows = JSONArray(File("../../Shared/master-recipes.json").readText())
        (0 until rows.length()).map { MasterRecipe.decode(rows.getJSONObject(it)) }
    }

    private fun recipe(id: String): MasterRecipe = requireNotNull(catalog.findById(id))

    @Test
    fun baseSlidersRemainStableAcrossRecipeSwitchStrengthDragCancelAndZeroStrength() {
        val hamada = recipe("hamada_daylight_v2")
        val yasui = recipe("takashi_yasui_zen")
        val userBase = EditSettings(
            exposure = 0.65f,
            highlights = 0.25f,
            shadows = 0.15f,
            customWb = true,
            temperature = 5400f,
            tint = -7f,
        )

        val appliedA = userBase.applyRecipe(hamada)
        assertEquals(hamada.id, appliedA.recipeID)
        assertEquals(6, appliedA.masterRecipeSettingsVersion)
        assertEquals(RecipeOverlay(hamada.id, 0.16f, 0.42f, 0.20f, 3f), appliedA.activeRecipeOverlay)
        assertEquals(0.65f, appliedA.exposure, 0f)
        assertEquals(0.25f, appliedA.highlights, 0f)
        assertEquals(0.15f, appliedA.shadows, 0f)
        assertTrue(appliedA.customWb)
        assertEquals(5400f, appliedA.temperature, 0f)
        assertEquals(-7f, appliedA.tint, 0f)

        // Switching recipes back and forth never accumulates base or overlay values
        val appliedB = appliedA.applyRecipe(yasui)
        val backToA = appliedB.applyRecipe(hamada)
        assertEquals(appliedA, backToA)

        // Dragging strength 0%..200% does not move base slider readings; 0% still passes base exposure to lutools
        val atZero = appliedA.copy(strength = 0f, exposure = 1.2f)
        val sdrZero = JSONObject(atZero.toSdrSessionStateJson(isRaster = false))
        assertEquals(1.2, sdrZero.getJSONObject("edits").getJSONObject("exposure").getDouble("ev"), 1e-6)
        val mrZero = sdrZero.getJSONObject("edits").getJSONObject("master_recipe")
        assertTrue(mrZero.getBoolean("stacks_base"))
        assertEquals(0.0, mrZero.getDouble("strength"), 1e-6)
        assertEquals(0.16, mrZero.getDouble("exposure_delta_ev"), 1e-5)
        assertEquals(0.42, mrZero.getDouble("highlights_delta"), 1e-5)
        assertEquals(0.20, mrZero.getDouble("shadows_delta"), 1e-5)
        assertEquals(3.0, mrZero.getDouble("tint_delta"), 1e-5)

        val canceled = appliedA.copy(strength = 1.5f).selectFilm("neutral", cameraTint = null, cameraTemperature = null)
        assertNull(canceled.recipeID)
        assertNull(canceled.recipeOverlay)
        assertEquals(0.65f, canceled.exposure, 0f)
        assertEquals(0.25f, canceled.highlights, 0f)
        assertEquals(0.15f, canceled.shadows, 0f)
        assertTrue(canceled.customWb)
        assertEquals(5400f, canceled.temperature, 0f)
        assertEquals(-7f, canceled.tint, 0f)
        assertEquals(1f, canceled.contrast, 0f)
        assertEquals(1f, canceled.saturation, 0f)
        assertEquals(HslSettings(), canceled.hsl)
        assertEquals(ToneCurveSettings(), canceled.curve)
        assertEquals(ColorGradingSettings(), canceled.colorGrading)
        assertEquals(CameraCalibrationSettings(), canceled.calibration)
        assertEquals(SelectiveColorSettings(), canceled.selectiveColor)
        assertEquals(FilmOpticsSettings(), canceled.filmOptics)
        assertNull(canceled.opticalDiffusionJson)
        assertNull(canceled.filmEmulsionJson)
    }

    @Test
    fun singleBaseSliderResetKeepsRecipeAndFullResetClearsEverything() {
        val hamada = recipe("hamada_daylight_v2")
        val state = EditSettings(
            exposure = 0.5f,
            highlights = 0.2f,
            shadows = -0.1f,
            customWb = true,
            temperature = 5800f,
            tint = 6f,
            effects = PhotoEffectsSettings(vignetteAmount = -30f),
        ).applyRecipe(hamada)
        val ctx = EditorResetContext(
            PhotoInputKind.RAW,
            EditSettings(),
            AsShotWhiteBalance(5200f, 2f),
            knownRecipeIds = catalog.map { it.id }.toSet(),
        )

        val expReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(2), state, ctx) as EditorResetResult.Ready).candidate
        assertEquals(0f, expReset.exposure, 0f)
        assertEquals(hamada.id, expReset.recipeID)
        assertEquals(state.activeRecipeOverlay, expReset.activeRecipeOverlay)
        assertEquals(0.2f, expReset.highlights, 0f)

        val wbReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(8), state, ctx) as EditorResetResult.Ready).candidate
        assertFalse(wbReset.customWb)
        assertEquals(5200f, wbReset.temperature, 0f)
        assertEquals(2f, wbReset.tint, 0f)
        assertEquals(hamada.id, wbReset.recipeID)
        assertEquals(state.activeRecipeOverlay, wbReset.activeRecipeOverlay)

        val recipeReset = EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(15), state, ctx) as EditorResetResult.Ready
        assertFalse(recipeReset.requiresConfirmation)
        assertNull(recipeReset.candidate.recipeID)
        assertNull(recipeReset.candidate.recipeOverlay)
        assertEquals(0.5f, recipeReset.candidate.exposure, 0f)
        assertEquals(-30f, recipeReset.candidate.effects.vignetteAmount, 0f)

        val allReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.All, state, ctx) as EditorResetResult.Ready).candidate
        assertNull(allReset.recipeID)
        assertNull(allReset.recipeOverlay)
        assertEquals(0f, allReset.exposure, 0f)
        assertEquals(0f, allReset.effects.vignetteAmount, 0f)
    }

    @Test
    fun applyFromOriginalResetsFiveBaseFieldsInOneUndoStepAndDisablesWhenOriginalOrRetired() {
        val hamada = recipe("hamada_daylight_v2")
        val originalRaw = EditSettings()
        assertFalse(originalRaw.hasNonOriginalRecipeBase(PhotoInputKind.RAW, 5200f, 3f))

        val edited = EditSettings(
            exposure = 0.8f,
            highlights = 0.3f,
            shadows = 0.2f,
            customWb = true,
            temperature = 6100f,
            tint = -5f,
        ).applyRecipe(hamada)
        assertTrue(edited.hasNonOriginalRecipeBase(PhotoInputKind.RAW, 5200f, 3f))

        val draft0 = AdjustmentDraft.begin(AdjustmentGroup.RECIPE, edited)
        val fromOriginal = edited.applyRecipeFromOriginal(hamada, asShotTemperature = 5200f, asShotTint = 3f, isRaw = true)
        val draft1 = draft0.update(fromOriginal)
        assertEquals(hamada.id, draft1.value.recipeID)
        assertEquals(edited.activeRecipeOverlay, draft1.value.activeRecipeOverlay)
        assertEquals(0f, draft1.value.exposure, 0f)
        assertEquals(0f, draft1.value.highlights, 0f)
        assertEquals(0f, draft1.value.shadows, 0f)
        assertFalse(draft1.value.customWb)
        assertEquals(5200f, draft1.value.temperature, 0f)
        assertEquals(3f, draft1.value.tint, 0f)
        assertFalse(draft1.value.hasNonOriginalRecipeBase(PhotoInputKind.RAW, 5200f, 3f))

        val undone = draft1.undo()
        assertEquals(edited, undone.value)

        val retired = recipe("cinestill_800t")
        assertThrows(IllegalArgumentException::class.java) {
            edited.applyRecipeFromOriginal(retired, isRaw = true)
        }
    }

    @Test
    fun rasterPhotosAllowRelativeWhiteBalanceWithV6RecipeInEffectiveJsonTlvAndBatch() {
        val hamada = recipe("hamada_daylight_v2")
        val rasterState = EditSettings(
            exposure = 0.3f,
            customWb = false,
            temperature = 5800f,
            tint = -6f,
        ).applyRecipe(hamada, isRaw = false)

        val effective = rasterState.effectiveFor(PhotoInputKind.RASTER)
        assertEquals(5800f, effective.temperature, 0f)
        assertEquals(-6f, effective.tint, 0f)

        val json = JSONObject(effective.toSdrSessionStateJson(isRaster = true))
        val wb = json.getJSONObject("edits").getJSONObject("white_balance")
        assertEquals("relative", wb.getString("mode"))
        assertEquals(5800.0, wb.getDouble("relative_temperature"), 1e-4)
        assertEquals(-6.0, wb.getDouble("relative_tint"), 1e-4)
        val mr = json.getJSONObject("edits").getJSONObject("master_recipe")
        assertTrue(mr.getBoolean("active"))
        assertTrue(mr.getBoolean("stacks_base"))
        assertEquals(3.0, mr.getDouble("tint_delta"), 1e-5)

        val tlvState = ParamsCanonicalState.fromSdr(effective, isRaster = true)
        assertTrue(tlvState.hasMasterRecipeOverlayTags)
        assertNotNull(tlvState.records[TlvTag.MASTER_RECIPE_STACKS_BASE])
        assertNotNull(tlvState.records[TlvTag.MASTER_RECIPE_TINT_DELTA])
        assertTrue(TlvTag.isSdrOnlyTag(TlvTag.MASTER_RECIPE_STACKS_BASE))
        assertTrue(TlvTag.isSdrOnlyTag(TlvTag.MASTER_RECIPE_TINT_DELTA))
        assertThrows(IllegalArgumentException::class.java) {
            TlvFrameBuilder(TlvOp.FULL_SNAPSHOT, TlvMode.HDR).addBool(TlvTag.MASTER_RECIPE_STACKS_BASE, true)
        }

        // Batch export keeps raster relative WB for raster->raster and clears it for raster->raw while keeping overlay
        val snapshot = BatchSourceSnapshot(PhotoIdentity("jpg-1"), File("a.jpg"), rasterState, inputKind = PhotoInputKind.RASTER)
        val toRaster = snapshot.settingsFor(PhotoInputKind.RASTER)
        assertEquals(5800f, toRaster.temperature, 0f)
        assertEquals(-6f, toRaster.tint, 0f)
        assertEquals(rasterState.activeRecipeOverlay, toRaster.activeRecipeOverlay)
        val toRaw = snapshot.settingsFor(PhotoInputKind.RAW)
        assertEquals(6500f, toRaw.temperature, 0f)
        assertEquals(0f, toRaw.tint, 0f)
        assertEquals(rasterState.activeRecipeOverlay, toRaw.activeRecipeOverlay)
    }

    @Test
    fun legacyRecordStaysUnchangedMismatchedOverlayDiscardedAndLegacyToV6SwitchResetsCleanly() {
        val hamada = recipe("hamada_daylight_v2")
        val legacyRaw = EditSettings(
            recipeID = "takashi_yasui_zen",
            masterRecipeSettingsVersion = 5,
            exposure = 0.25f,
            highlights = 0.30f,
            shadows = 0.12f,
            customWb = true,
            temperature = 5300f,
            tint = 4f,
            strength = 0.5f,
        )
        assertTrue(legacyRaw.isLegacyMasterRecipe)
        assertFalse(legacyRaw.hasActiveRecipeOverlay)

        // Legacy render JSON keeps stacks_base absent/false and scales exposure/highlights/shadows by strength
        val legacyJson = JSONObject(legacyRaw.toSdrSessionStateJson(isRaster = false))
        assertEquals(0.125, legacyJson.getJSONObject("edits").getJSONObject("exposure").getDouble("ev"), 1e-6)
        assertFalse(legacyJson.getJSONObject("edits").getJSONObject("master_recipe").optBoolean("stacks_base", false))

        // Mismatched recipeOverlay in v3: JSON is discarded on decode -> treated as legacy
        val encodedV6 = StructuredSettingsCodec.encode(EditSettings().applyRecipe(hamada), "photo_edit")
        val tampered = JSONObject(encodedV6.removePrefix("v3:"))
        tampered.getJSONObject("settings").put("recipeID", "takashi_yasui_zen")
        val decodedTampered = StructuredSettingsCodec.decode("v3:$tampered", "photo_edit")
        assertEquals("takashi_yasui_zen", decodedTampered.recipeID)
        assertNull(decodedTampered.recipeOverlay)
        assertTrue(decodedTampered.isLegacyMasterRecipe)

        // Switching legacy -> v6 resets exposure/highlights/shadows/tint to 0, keeps RAW custom temperature, one undo step
        val draft0 = AdjustmentDraft.begin(AdjustmentGroup.RECIPE, legacyRaw)
        val switched = legacyRaw.applyRecipe(hamada, isRaw = true)
        val draft1 = draft0.update(switched)
        assertEquals(hamada.id, draft1.value.recipeID)
        assertEquals(6, draft1.value.masterRecipeSettingsVersion)
        assertEquals(0f, draft1.value.exposure, 0f)
        assertEquals(0f, draft1.value.highlights, 0f)
        assertEquals(0f, draft1.value.shadows, 0f)
        assertTrue(draft1.value.customWb)
        assertEquals(5300f, draft1.value.temperature, 0f)
        assertEquals(0f, draft1.value.tint, 0f)
        assertEquals(legacyRaw, draft1.undo().value)
    }

    @Test
    fun v3AndCanonicalStateCodecsRoundTripRecipeOverlay() {
        val iwona = recipe("iwona_fairy_tale")
        val source = EditSettings(
            exposure = -0.35f,
            highlights = 0.18f,
            shadows = 0.22f,
            customWb = true,
            temperature = 5100f,
            tint = 5f,
        ).applyRecipe(iwona)

        val v3 = StructuredSettingsCodec.encode(source, "photo_edit")
        assertTrue(v3.contains("\"recipeOverlay\""))
        assertEquals(source, StructuredSettingsCodec.decode(v3, "photo_edit"))

        val canonicalRecord = JSONObject(CanonicalStateCodec.encodeRecordJson(source))
        val stateObj = canonicalRecord.getJSONObject("state")
        assertTrue(stateObj.getJSONObject("settings").has("recipeOverlay"))
        assertEquals(source, CanonicalStateCodec.decodeStateJson(stateObj))
    }

    @Test
    fun analogOpticalDiffusionAndFilmEmulsionApplyAndScalePerV6Rules() {
        val billy = recipe("billy_dinh_cinema")
        val iwona = recipe("iwona_fairy_tale")
        val hamada = recipe("hamada_daylight_v2")
        assertNotNull(billy.opticalDiffusionJson)
        assertNull(billy.filmEmulsionJson)
        assertNotNull(iwona.opticalDiffusionJson)
        assertNotNull(iwona.filmEmulsionJson)

        val appliedIwona = EditSettings().applyRecipe(iwona)
        val rawOd = JSONObject(requireNotNull(appliedIwona.opticalDiffusionJson))
        val rawFe = JSONObject(requireNotNull(appliedIwona.filmEmulsionJson))
        val baseOdIntensity = rawOd.getDouble("intensity")
        val baseFeStrength = rawFe.getDouble("strength")
        val baseFeExposure = rawFe.getDouble("exposure_ev")

        // Strength 0.5 scales opticalDiffusion.intensity and filmEmulsion.strength only (exposure_ev untouched)
        val half = appliedIwona.copy(strength = 0.5f)
        val halfJson = JSONObject(half.toSdrSessionStateJson(isRaster = false)).getJSONObject("edits")
        assertEquals(baseOdIntensity * 0.5, halfJson.getJSONObject("optical_diffusion").getDouble("intensity"), 1e-6)
        assertEquals(baseFeStrength * 0.5, halfJson.getJSONObject("film_emulsion").getDouble("strength"), 1e-6)
        assertEquals(baseFeExposure, halfJson.getJSONObject("film_emulsion").getDouble("exposure_ev"), 1e-6)

        // Strength 2.0 clamps filmEmulsion.strength to [0, 1] and opticalDiffusion.intensity to [0, 3]
        val doubleStr = appliedIwona.copy(strength = 2.0f)
        val doubleJson = JSONObject(doubleStr.toSdrSessionStateJson(isRaster = false)).getJSONObject("edits")
        assertEquals((baseOdIntensity * 2.0).coerceIn(0.0, 3.0), doubleJson.getJSONObject("optical_diffusion").getDouble("intensity"), 1e-6)
        assertEquals((baseFeStrength * 2.0).coerceIn(0.0, 1.0), doubleJson.getJSONObject("film_emulsion").getDouble("strength"), 1e-6)
        assertEquals(baseFeExposure, doubleJson.getJSONObject("film_emulsion").getDouble("exposure_ev"), 1e-6)

        // Strength 0.0 disables both analog stages so SessionState omits them
        val zero = appliedIwona.copy(strength = 0.0f)
        val zeroEdits = JSONObject(zero.toSdrSessionStateJson(isRaster = false)).getJSONObject("edits")
        assertFalse(zeroEdits.has("optical_diffusion"))
        assertFalse(zeroEdits.has("film_emulsion"))

        // Switching to a recipe without analog clears opticalDiffusionJson and filmEmulsionJson
        val switchedToHamada = appliedIwona.applyRecipe(hamada)
        assertNull(switchedToHamada.opticalDiffusionJson)
        assertNull(switchedToHamada.filmEmulsionJson)
    }

    @Test
    fun looksOnlyTransferAndPresetsPreserveTargetBaseValuesAndCarryRecipeOverlay() {
        val iwona = recipe("iwona_fairy_tale")
        val source = EditSettings(
            exposure = -0.9f,
            highlights = -0.4f,
            shadows = 0.3f,
            customWb = true,
            temperature = 4800f,
            tint = -12f,
        ).applyRecipe(iwona)

        val ctx = AdjustmentTransferContext(
            identifier = "src",
            isRaw = true,
            availableLookIDs = setOf("recipe:${iwona.id}"),
            cameraTemperature = 5500f,
            cameraTint = 4f,
        )
        val looksOnlyScope = AdjustmentScope.Custom(AdjustmentField.recipeDependencies(6) + AdjustmentField.ANALOG)
        assertFalse(AdjustmentField.EXPOSURE in looksOnlyScope.fields)
        assertFalse(AdjustmentField.HIGHLIGHTS in looksOnlyScope.fields)
        assertFalse(AdjustmentField.SHADOWS in looksOnlyScope.fields)
        assertFalse(AdjustmentField.TEMPERATURE in looksOnlyScope.fields)
        assertFalse(AdjustmentField.TINT in looksOnlyScope.fields)

        val payload = AdjustmentTransfer.capture(looksOnlyScope, source, ctx)
        val encoded = payload.encode()
        val decoded = AdjustmentPayload.decode(encoded)
        assertEquals(6, decoded.source.recipe?.settingsVersion)
        assertEquals(source.activeRecipeOverlay, decoded.source.recipe?.overlay)

        // RAW target preserves its own 5 base values and gets complete v6 recipe + overlay + analog
        val rawTarget = EditSettings(
            exposure = 0.7f,
            highlights = 0.25f,
            shadows = -0.15f,
            customWb = true,
            temperature = 6200f,
            tint = 8f,
        )
        val rawResult = AdjustmentTransfer.prepare(decoded, rawTarget, ctx)
        assertEquals(iwona.id, rawResult.recipeID)
        assertEquals(6, rawResult.masterRecipeSettingsVersion)
        assertEquals(source.activeRecipeOverlay, rawResult.activeRecipeOverlay)
        assertEquals(0.7f, rawResult.exposure, 0f)
        assertEquals(0.25f, rawResult.highlights, 0f)
        assertEquals(-0.15f, rawResult.shadows, 0f)
        assertTrue(rawResult.customWb)
        assertEquals(6200f, rawResult.temperature, 0f)
        assertEquals(8f, rawResult.tint, 0f)
        assertNotNull(rawResult.opticalDiffusionJson)
        assertNotNull(rawResult.filmEmulsionJson)

        // RASTER target preserves its relative WB + base values and gets complete v6 recipe
        val rasterTarget = EditSettings(
            exposure = -0.25f,
            highlights = 0.1f,
            shadows = 0.2f,
            customWb = false,
            temperature = 5600f,
            tint = 9f,
        )
        val rasterCtx = ctx.copy(identifier = "dst-jpg", isRaw = false)
        val rasterResult = AdjustmentTransfer.prepare(decoded, rasterTarget, rasterCtx)
        assertEquals(iwona.id, rasterResult.recipeID)
        assertEquals(source.activeRecipeOverlay, rasterResult.activeRecipeOverlay)
        assertEquals(-0.25f, rasterResult.exposure, 0f)
        assertEquals(0.1f, rasterResult.highlights, 0f)
        assertEquals(0.2f, rasterResult.shadows, 0f)
        assertEquals(5600f, rasterResult.temperature, 0f)
        assertEquals(9f, rasterResult.tint, 0f)

        // Legacy RAW target switched to v6 via looks-only transfer resets legacy exposure/highlights/shadows/tint, keeps custom temp
        val legacyTarget = EditSettings(
            recipeID = "hamada_daylight_v2",
            masterRecipeSettingsVersion = 5,
            exposure = 0.2f,
            highlights = 0.35f,
            shadows = 0.1f,
            customWb = true,
            temperature = 5100f,
            tint = 4f,
        )
        val switched = AdjustmentTransfer.prepare(decoded, legacyTarget, ctx)
        assertEquals(iwona.id, switched.recipeID)
        assertEquals(6, switched.masterRecipeSettingsVersion)
        assertEquals(0f, switched.exposure, 0f)
        assertEquals(0f, switched.highlights, 0f)
        assertEquals(0f, switched.shadows, 0f)
        assertTrue(switched.customWb)
        assertEquals(5100f, switched.temperature, 0f)
        assertEquals(0f, switched.tint, 0f)
    }

    @Test
    fun retiredCineStill800TIsExcludedFromSelectableFoundByIdLegacyWorksAndNewApplyRejected() {
        assertEquals(14, catalog.size)
        val selectable = catalog.selectable()
        assertEquals(13, selectable.size)
        assertFalse(selectable.any { it.id == "cinestill_800t" })

        val retired = requireNotNull(catalog.findById("cinestill_800t"))
        assertTrue(retired.retired)
        assertThrows(IllegalArgumentException::class.java) { EditSettings().applyRecipe(retired) }

        // Legacy photo using retired cinestill_800t renders with legacy stacks_base=false, resets cleanly, and copies cleanly
        val legacyEdit = EditSettings(
            recipeID = "cinestill_800t",
            masterRecipeSettingsVersion = 5,
            exposure = 0.02f,
            highlights = 0.36f,
            shadows = 0.14f,
            contrast = 1.12f,
            saturation = 1.02f,
            tint = -4f,
        )
        val json = JSONObject(legacyEdit.toSdrSessionStateJson(isRaster = false))
        assertEquals(0.02, json.getJSONObject("edits").getJSONObject("exposure").getDouble("ev"), 1e-6)
        assertFalse(json.getJSONObject("edits").getJSONObject("master_recipe").optBoolean("stacks_base", false))

        val resetCtx = EditorResetContext(
            PhotoInputKind.RAW,
            EditSettings(),
            AsShotWhiteBalance(5200f, 4f),
            knownRecipeIds = catalog.map { it.id }.toSet(),
        )
        assertTrue(EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(15), legacyEdit, resetCtx) is EditorResetResult.Ready)

        val transferCtx = AdjustmentTransferContext(
            identifier = "legacy-cine",
            isRaw = true,
            availableLookIDs = setOf("recipe:cinestill_800t"),
            cameraTemperature = 5200f,
            cameraTint = 4f,
        )
        val copied = AdjustmentTransfer.capture(AdjustmentScope.All, legacyEdit, transferCtx)
        val pasted = AdjustmentTransfer.prepare(copied, EditSettings(), transferCtx)
        assertEquals("cinestill_800t", pasted.recipeID)
        assertEquals(5, pasted.masterRecipeSettingsVersion)
        assertNull(pasted.recipeOverlay)

        // Switching from retired legacy cinestill_800t to an active v6 recipe uses clean legacy->v6 switch
        val hamada = recipe("hamada_daylight_v2")
        val switched = legacyEdit.copy(customWb = true, temperature = 4900f).applyRecipe(hamada)
        assertEquals(hamada.id, switched.recipeID)
        assertEquals(6, switched.masterRecipeSettingsVersion)
        assertEquals(0f, switched.exposure, 0f)
        assertEquals(4900f, switched.temperature, 0f)
        assertEquals(0f, switched.tint, 0f)
    }

    @Test
    fun v3InteropWithNativeEditStoreRoundTripsRecipeOverlayAndAnalog() {
        val iwona = recipe("iwona_fairy_tale")
        val source = EditSettings(
            exposure = 0.45f,
            highlights = -0.2f,
            shadows = 0.3f,
            customWb = true,
            temperature = 5400f,
            tint = -6f,
        ).applyRecipe(iwona)
        val identity = PhotoIdentity("content://photos/v6_interop.ARW")

        fun assertSettingsEqualIgnoringAnalogKeyOrder(expected: EditSettings, actual: EditSettings) {
            assertEquals(
                expected.copy(opticalDiffusionJson = null, filmEmulsionJson = null),
                actual.copy(opticalDiffusionJson = null, filmEmulsionJson = null),
            )
            assertEquals(
                com.rawlab.android.engine.OpticalDiffusionSettings.fromJson(expected.opticalDiffusionJson),
                com.rawlab.android.engine.OpticalDiffusionSettings.fromJson(actual.opticalDiffusionJson),
            )
            assertEquals(
                com.rawlab.android.engine.FilmEmulsionSettings.fromJson(expected.filmEmulsionJson),
                com.rawlab.android.engine.FilmEmulsionSettings.fromJson(actual.filmEmulsionJson),
            )
        }

        // Direction 1: Android EditStore (canonical SQLite via StoreNative) round-trip
        val sqliteDir = java.nio.file.Files.createTempDirectory("rawlab-v6-sqlite").toFile()
        try {
            EditStore(sqliteDir).save(identity, source)
            val reloaded = requireNotNull(EditStore(sqliteDir).load(identity))
            assertSettingsEqualIgnoringAnalogKeyOrder(source, reloaded)
        } finally {
            sqliteDir.deleteRecursively()
        }

        // Direction 2: Android v3: payload -> C++ edit_store_legacy_canon.cpp migration -> SQLite -> Android
        val v3Dir = java.nio.file.Files.createTempDirectory("rawlab-v6-v3-interop").toFile()
        try {
            val encodedId = java.util.Base64.getUrlEncoder().withoutPadding()
                .encodeToString(identity.value.toByteArray(Charsets.UTF_8))
            val props = java.util.Properties()
            props.setProperty("record.$encodedId.values", StructuredSettingsCodec.encode(source, "photo_edit"))
            File(v3Dir, "edits.properties").outputStream().use { props.store(it, null) }
            val migrated = requireNotNull(EditStore(v3Dir).load(identity))
            assertSettingsEqualIgnoringAnalogKeyOrder(source, migrated)
        } finally {
            v3Dir.deleteRecursively()
        }
        // Writing format 6 recipe without matching recipeOverlay is rejected before persisting
        val missingOverlay = EditSettings(recipeID = "hamada_daylight_v2", masterRecipeSettingsVersion = 6, recipeOverlay = null)
        assertThrows(IllegalArgumentException::class.java) { StructuredSettingsCodec.encode(missingOverlay, "photo_edit") }
        val mismatchedOverlay = EditSettings(
            recipeID = "hamada_daylight_v2",
            masterRecipeSettingsVersion = 6,
            recipeOverlay = RecipeOverlay("takashi_yasui_zen", 0f, 0f, 0f, 0f),
        )
        assertThrows(IllegalArgumentException::class.java) { StructuredSettingsCodec.encode(mismatchedOverlay, "photo_edit") }
    }

    @Test
    fun rawV6AllCopyToRasterEmitsNullTintAndCanRecopyAndSaveAsPreset() {
        val hamada = recipe("hamada_daylight_v2")
        val rawSource = EditSettings(exposure = 0.25f).applyRecipe(hamada, isRaw = true)
        val rawCtx = AdjustmentTransferContext(
            identifier = "src.arw",
            isRaw = true,
            availableLookIDs = setOf("recipe:${hamada.id}"),
            cameraTemperature = 5400f,
            cameraTint = 2f,
        )
        val rasterCtx = rawCtx.copy(identifier = "dst.jpg", isRaw = false, cameraTemperature = null, cameraTint = null)

        val copiedAll = AdjustmentTransfer.capture(AdjustmentScope.All, rawSource, rawCtx)
        val pastedRaster = AdjustmentTransfer.prepare(copiedAll, EditSettings(exposureMode = 2), rasterCtx)
        assertEquals(hamada.id, pastedRaster.recipeID)
        assertEquals(rawSource.activeRecipeOverlay, pastedRaster.activeRecipeOverlay)
        assertEquals(6500f, pastedRaster.temperature, 0f)
        assertEquals(0f, pastedRaster.tint, 0f)

        // Resulting raster payload passes strict validation (tint is null, not 0.0) and can be re-copied and saved as preset
        val reCopied = AdjustmentTransfer.capture(AdjustmentScope.All, pastedRaster, rasterCtx)
        assertEquals(com.rawlab.android.adjustments.AdjustmentValue.Null, reCopied[AdjustmentField.TINT])
        val validated = AdjustmentPayload.decode(reCopied.encode())
        val pastedAgain = AdjustmentTransfer.prepare(validated, EditSettings(exposureMode = 2), rasterCtx)
        assertEquals(pastedRaster, pastedAgain)

        val presetDir = java.nio.file.Files.createTempDirectory("rawlab-v6-preset").toFile()
        try {
            val presetStore = com.rawlab.android.presets.AdjustmentPresetStore(presetDir)
            val saved = presetStore.create("V6 Hamada Raster", validated)
            assertEquals(validated.values, saved.payload.values)
            assertEquals(validated.source.recipe, saved.payload.source.recipe)
            assertEquals(1, presetStore.list().size)
        } finally {
            presetDir.deleteRecursively()
        }
    }

    @Test
    fun previewPlannerKeyIncludesAllFiveBaseFields() {
        val base = EditSettings(exposure = 0f, highlights = 0f, shadows = 0f, customWb = false, temperature = 6500f, tint = 0f)
        val k0 = requireNotNull(LookPreviewPlanner.makeMasterRecipeKey("raw://1", base, PhotoInputKind.RAW))
        assertNotEquals(k0, LookPreviewPlanner.makeMasterRecipeKey("raw://1", base.copy(exposure = 0.25f), PhotoInputKind.RAW))
        assertNotEquals(k0, LookPreviewPlanner.makeMasterRecipeKey("raw://1", base.copy(highlights = 0.15f), PhotoInputKind.RAW))
        assertNotEquals(k0, LookPreviewPlanner.makeMasterRecipeKey("raw://1", base.copy(shadows = -0.15f), PhotoInputKind.RAW))
        assertNotEquals(k0, LookPreviewPlanner.makeMasterRecipeKey("raw://1", base.copy(customWb = true, temperature = 5200f), PhotoInputKind.RAW))
        assertNotEquals(k0, LookPreviewPlanner.makeMasterRecipeKey("raw://1", base.copy(customWb = true, tint = 8f), PhotoInputKind.RAW))
    }

    @Test
    fun rasterRelativeWhiteBalanceCrossPlatformInteropPreservesTempAndTint() {
        val fixture = JSONObject(File("../../lutools/tests/store/raster-relative-wb-v6-interop.json").readText())
        val expected = fixture.getJSONObject("expected")
        val expTemp = expected.getDouble("temperature").toFloat()
        val expTint = expected.getDouble("tint").toFloat()
        val canonical = fixture.getJSONObject("canonical_record")

        for (mode in listOf("camera", "拍摄时设置", "relative", "none")) {
            val stateObj = JSONObject(canonical.toString())
            stateObj.getJSONObject("settings").put("whiteBalanceMode", mode)
            val decoded = CanonicalStateCodec.decodeStateJson(stateObj)
            assertFalse("mode=$mode must decode customWb=false", decoded.customWb)
            assertEquals(expTemp, decoded.temperature, 0f)
            assertEquals(expTint, decoded.tint, 0f)
            assertEquals("hamada_daylight_v2", decoded.recipeID)
            assertNotNull(decoded.activeRecipeOverlay)

            val effective = decoded.effectiveFor(PhotoInputKind.RASTER)
            assertEquals(expTemp, effective.temperature, 0f)
            assertEquals(expTint, effective.tint, 0f)
            val wire = JSONObject(effective.toSdrSessionStateJson(isRaster = true))
            val wb = wire.getJSONObject("edits").getJSONObject("white_balance")
            assertEquals("relative", wb.getString("mode"))
            assertEquals(expTemp.toDouble(), wb.getDouble("relative_temperature"), 1e-4)
            assertEquals(expTint.toDouble(), wb.getDouble("relative_tint"), 1e-4)
            assertTrue(wire.getJSONObject("edits").getJSONObject("master_recipe").getBoolean("stacks_base"))
        }

        // Plain JPG without recipe keeps identical relative WB preservation
        val plainState = JSONObject(canonical.toString())
        plainState.put("masterRecipeID", JSONObject.NULL)
        plainState.getJSONObject("settings").apply {
            remove("masterRecipeID")
            remove("recipeOverlay")
            put("masterRecipeSettingsVersion", 3)
        }
        val plainEffective = CanonicalStateCodec.decodeStateJson(plainState).effectiveFor(PhotoInputKind.RASTER)
        assertFalse(plainEffective.customWb)
        assertEquals(expTemp, plainEffective.temperature, 0f)
        assertEquals(expTint, plainEffective.tint, 0f)
    }
}
