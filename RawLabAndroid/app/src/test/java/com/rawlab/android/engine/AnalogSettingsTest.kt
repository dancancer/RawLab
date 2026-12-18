package com.rawlab.android.engine

import com.rawlab.android.adjustments.AdjustmentFailure
import com.rawlab.android.adjustments.AdjustmentField
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentScope
import com.rawlab.android.adjustments.AdjustmentSource
import com.rawlab.android.adjustments.AdjustmentSummary
import com.rawlab.android.adjustments.AdjustmentTransfer
import com.rawlab.android.adjustments.AdjustmentTransferContext
import com.rawlab.android.adjustments.AdjustmentTransferException
import com.rawlab.android.adjustments.AdjustmentValue
import com.rawlab.android.adjustments.transferItemCount
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorAdjustmentGroup
import com.rawlab.android.editor.EditorAdjustmentRules
import com.rawlab.android.editor.EditorResetContext
import com.rawlab.android.editor.EditorResetResult
import com.rawlab.android.editor.EditorResetScope
import com.rawlab.android.editor.project
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.EditSettings
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class AnalogSettingsTest {

    @Test
    fun filmEmulsionPreservesExtendedV21FormatsIsoZeroAndUnknownKeys() {
        val raw = """{"enabled":true,"stock":"500T","format":"6x7","strength":0.85,"grain":{"enabled":true,"iso":0.0},"future_field":"keep"}"""
        val parsed = FilmEmulsionSettings.fromJson(raw)
        assertTrue(parsed.enabled)
        assertEquals("500T", parsed.stock)
        assertEquals("6x7", parsed.format)
        assertEquals(0.0, parsed.grain.iso, 1e-6)

        val encoded = JSONObject(parsed.toJson(raw))
        assertEquals("6x7", encoded.getString("format"))
        assertEquals("keep", encoded.getString("future_field"))
        assertEquals(0.0, encoded.getJSONObject("grain").getDouble("iso"), 1e-6)
    }

    @Test
    fun lookDraftProjectsOpticalDiffusionAndFilmEmulsion() {
        val original = EditSettings()
        val diffJson = OpticalDiffusionSettings(enabled = true, family = "Shadow-Retaining Mist", preset = "Light 1/4").toJson()
        val filmJson = FilmEmulsionSettings(enabled = true, stock = "Portra 160", format = "120").toJson()
        val draftValue = original.copy(opticalDiffusionJson = diffJson, filmEmulsionJson = filmJson)
        val projected = AdjustmentGroup.LOOK.project(draftValue, original, original)
        assertEquals(diffJson, projected.opticalDiffusionJson)
        assertEquals(filmJson, projected.filmEmulsionJson)
    }

    @Test
    fun looksGroupResetClearsAnalogStateCleanly() {
        val diffJson = OpticalDiffusionSettings(enabled = true).toJson()
        val filmJson = FilmEmulsionSettings(enabled = true).toJson()
        val edited = EditSettings(opticalDiffusionJson = diffJson, filmEmulsionJson = filmJson)
        val ctx = EditorResetContext(
            input = PhotoInputKind.RAW,
            defaults = EditSettings(),
            knownRecipeIds = emptySet(),
            asShot = null,
        )
        val scope = EditorResetScope.Group(EditorAdjustmentGroup.LOOKS)

        assertTrue(EditorAdjustmentRules.isModified(scope, edited, ctx))
        val res = EditorAdjustmentRules.prepareReset(scope, edited, ctx)
        assertTrue(res is EditorResetResult.Ready)
        val ready = res as EditorResetResult.Ready
        assertNull(ready.candidate.opticalDiffusionJson)
        assertNull(ready.candidate.filmEmulsionJson)
        assertFalse(EditorAdjustmentRules.isModified(scope, ready.candidate, ctx))
    }

    @Test
    fun defaultStateToggleNormalizesToNullAndPreservesUnknownFields() {
        val diffEnabledJson = OpticalDiffusionSettings(enabled = true).toNormalizedJson(null)
        assertTrue(diffEnabledJson != null)
        val diffToggledOff = OpticalDiffusionSettings.fromJson(diffEnabledJson).copy(enabled = false)
        assertTrue(diffToggledOff.isDefault(diffEnabledJson))
        assertNull(diffToggledOff.toNormalizedJson(diffEnabledJson))

        val filmEnabledJson = FilmEmulsionSettings(enabled = true).toNormalizedJson(null)
        assertTrue(filmEnabledJson != null)
        val filmToggledOff = FilmEmulsionSettings.fromJson(filmEnabledJson).copy(enabled = false)
        assertTrue(filmToggledOff.isDefault(filmEnabledJson))
        assertNull(filmToggledOff.toNormalizedJson(filmEnabledJson))

        // Unknown future fields must prevent collapsing to null so cross-version edits stay lossless.
        val futureDiff = """{"enabled":false,"future_diff_flag":true}"""
        val parsedFutureDiff = OpticalDiffusionSettings.fromJson(futureDiff)
        assertFalse(parsedFutureDiff.isDefault(futureDiff))
        val preservedDiff = parsedFutureDiff.toNormalizedJson(futureDiff)
        assertTrue(preservedDiff != null && JSONObject(preservedDiff).getBoolean("future_diff_flag"))

        val futureFilm = """{"enabled":false,"grain":{"enabled":false,"future_grain_mode":"fine"}}"""
        val parsedFutureFilm = FilmEmulsionSettings.fromJson(futureFilm)
        assertFalse(parsedFutureFilm.isDefault(futureFilm))
        val preservedFilm = parsedFutureFilm.toNormalizedJson(futureFilm)
        assertTrue(
            preservedFilm != null &&
                JSONObject(preservedFilm).getJSONObject("grain").getString("future_grain_mode") == "fine",
        )
    }

    @Test
    fun analogBridgeDoesNotMarkInitializedBeforeContextProvided() {
        AnalogBridge.awaitReady()
        assertFalse(
            "Calling AnalogBridge before initializeAsync(context) must not permanently lock initializedOnce=true",
            AnalogBridge.isInitializedForTest(),
        )
    }

    @Test
    fun analogCopyPastePresetRoundTripSummaryAndValidation() {
        val diff = OpticalDiffusionSettings(
            enabled = true,
            family = "Shadow-Retaining Mist",
            preset = "Light 1/4",
            intensity = 1.25,
            focalMm = 50.0,
            edgeMode = "repeated",
            edgeGain = 1.15,
            highlightBoostEv = 0.5,
            highlightRecovery = AnalogHighlightRecoverySettings(enabled = true, radius = 10.0, saturation = 1.75, clipStart = 1.0),
        )
        val film = FilmEmulsionSettings(
            enabled = true,
            stock = "Portra 400",
            printProfile = "Kodak 2383",
            format = "35mm",
            strength = 0.85,
            exposureEv = 0.25,
            halation = AnalogHalationSettings(enabled = true, amount = 0.75, thresholdEv = 1.4, radiusScale = 1.2, amberRatio = 0.3),
            grain = AnalogGrainSettings(enabled = true, amount = 0.8, iso = 400.0, chromaCoupling = 0.5, exposureCoupling = 1.1, seed = 42L),
            lab = AnalogLabSettings(vibrance = 0.15, density = -0.1, separation = 0.2),
            acutance = AnalogAcutanceSettings(enabled = true, amount = 0.4, radius = 1.5, ringing = 0.2),
        )
        val src = EditSettings(opticalDiffusionJson = diff.toJson(), filmEmulsionJson = film.toJson())
        val ctx = AdjustmentTransferContext("analog-src.ARW", isRaw = true)

        val payload = AdjustmentTransfer.capture(AdjustmentScope.Modified, src, ctx)
        assertEquals(setOf(AdjustmentField.OPTICAL_DIFFUSION, AdjustmentField.FILM_EMULSION), payload.fields)

        val decoded = AdjustmentPayload.decode(payload.encode())
        assertEquals(payload, decoded)

        val applied = AdjustmentTransfer.prepare(decoded, EditSettings(), ctx)
        assertEquals(diff, OpticalDiffusionSettings.fromJson(applied.opticalDiffusionJson))
        assertEquals(film, FilmEmulsionSettings.fromJson(applied.filmEmulsionJson))

        val summary = AdjustmentSummary(decoded, java.util.Locale.SIMPLIFIED_CHINESE)
        assertEquals("Shadow-Retaining Mist · Light 1/4 · 125%", summary.valueText(AdjustmentField.OPTICAL_DIFFUSION))
        assertEquals("Portra 400 · 35mm · 85%", summary.valueText(AdjustmentField.FILM_EMULSION))

        val clearPayload = AdjustmentPayload(
            AdjustmentSource("clear.ARW", isRaw = true, processingVersion = 3),
            mapOf(
                AdjustmentField.OPTICAL_DIFFUSION to AdjustmentValue.Null,
                AdjustmentField.FILM_EMULSION to AdjustmentValue.Null,
            ),
        )
        val cleared = AdjustmentTransfer.prepare(clearPayload, applied, ctx)
        assertNull(cleared.opticalDiffusionJson)
        assertNull(cleared.filmEmulsionJson)

        val badSource = AdjustmentSource("bad.ARW", isRaw = true, processingVersion = 3)
        org.junit.Assert.assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentPayload(badSource, mapOf(AdjustmentField.OPTICAL_DIFFUSION to AdjustmentValue.Object(mapOf("enabled" to AdjustmentValue.Boolean(true), "intensity" to AdjustmentValue.Number(5.0)))))
        }
        org.junit.Assert.assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentPayload(badSource, mapOf(AdjustmentField.OPTICAL_DIFFUSION to AdjustmentValue.Object(mapOf("enabled" to AdjustmentValue.Boolean(true), "bogus" to AdjustmentValue.Number(1.0)))))
        }
        org.junit.Assert.assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentPayload(badSource, mapOf(AdjustmentField.FILM_EMULSION to AdjustmentValue.Object(mapOf("enabled" to AdjustmentValue.Boolean(true), "format" to AdjustmentValue.Text("999mm")))))
        }
        org.junit.Assert.assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentPayload(badSource, mapOf(AdjustmentField.FILM_EMULSION to AdjustmentValue.Object(mapOf("enabled" to AdjustmentValue.Boolean(true), "grain" to AdjustmentValue.Object(mapOf("seed" to AdjustmentValue.Number(-1.0)))))))
        }
    }

    @Test
    fun analogTransferOmittedGrainAndDisabledNormalization() {
        assertFalse(AnalogGrainSettings().enabled)
        assertFalse(FilmEmulsionSettings().grain.enabled)

        val ctx = AdjustmentTransferContext("analog-norm.ARW", isRaw = true)
        val source = AdjustmentSource("omitted-grain.ARW", isRaw = true, processingVersion = 3)
        val omittedGrainPayload = AdjustmentPayload(
            source,
            mapOf(
                AdjustmentField.FILM_EMULSION to AdjustmentValue.Object(
                    mapOf(
                        "enabled" to AdjustmentValue.Boolean(true),
                        "stock" to AdjustmentValue.Text("Portra 400"),
                        "format" to AdjustmentValue.Text("35mm"),
                        "strength" to AdjustmentValue.Number(0.85),
                    ),
                ),
            ),
        )
        val applied = AdjustmentTransfer.prepare(omittedGrainPayload, EditSettings(), ctx)
        val appliedFilm = FilmEmulsionSettings.fromJson(applied.filmEmulsionJson)
        assertTrue(appliedFilm.enabled)
        assertEquals("Portra 400", appliedFilm.stock)
        assertFalse(appliedFilm.grain.enabled)

        // Pasting explicit disabled default objects must normalize back to null so Capture(Modified) stays clean.
        val disabledPayload = AdjustmentPayload(
            source,
            mapOf(
                AdjustmentField.OPTICAL_DIFFUSION to AdjustmentValue.Object(mapOf("enabled" to AdjustmentValue.Boolean(false))),
                AdjustmentField.FILM_EMULSION to AdjustmentValue.Object(mapOf("enabled" to AdjustmentValue.Boolean(false))),
            ),
        )
        val normalized = AdjustmentTransfer.prepare(disabledPayload, applied, ctx)
        assertNull(normalized.opticalDiffusionJson)
        assertNull(normalized.filmEmulsionJson)

        val empty = org.junit.Assert.assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.capture(AdjustmentScope.Modified, normalized, ctx)
        }
        assertEquals(AdjustmentFailure.EMPTY_SCOPE, empty.reason)
    }

    private val analogEdits = EditSettings(
        opticalDiffusionJson = OpticalDiffusionSettings(enabled = true).toJson(),
        filmEmulsionJson = FilmEmulsionSettings(enabled = true).toJson(),
    )

    @Test
    fun transferFieldSetHidesAnalogWithoutEngineAndKeepsItWithEngine() {
        val without = com.rawlab.android.editor.adjustmentTransferFieldSet(false, false, analogAvailable = false)
        assertTrue(without.none { it in AdjustmentField.ANALOG })
        assertTrue(AdjustmentField.EXPOSURE in without)
        val with = com.rawlab.android.editor.adjustmentTransferFieldSet(false, false, analogAvailable = true)
        assertTrue(with.containsAll(AdjustmentField.ANALOG))
    }

    @Test
    fun captureWithoutEngineExcludesAnalogForEveryScope() {
        val edited = analogEdits.copy(exposure = 0.5f)
        val ctx = AdjustmentTransferContext("src.ARW", isRaw = true, analogAvailable = false)
        for (scope in listOf(AdjustmentScope.All, AdjustmentScope.Modified,
            AdjustmentScope.Custom(setOf(AdjustmentField.EXPOSURE) + AdjustmentField.ANALOG))) {
            val payload = AdjustmentTransfer.capture(scope, edited, ctx)
            assertTrue("$scope", payload.fields.none { it in AdjustmentField.ANALOG })
            assertTrue("$scope", AdjustmentField.EXPOSURE in payload.fields)
        }
        val onlyAnalog = org.junit.Assert.assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.capture(AdjustmentScope.Modified, analogEdits, ctx)
        }
        assertEquals(AdjustmentFailure.EMPTY_SCOPE, onlyAnalog.reason)
    }

    @Test
    fun captureWithEngineStillIncludesAnalog() {
        val ctx = AdjustmentTransferContext("src.ARW", isRaw = true, analogAvailable = true)
        val payload = AdjustmentTransfer.capture(AdjustmentScope.Modified, analogEdits, ctx)
        assertEquals(AdjustmentField.ANALOG, payload.fields)
    }

    @Test
    fun applyWithoutEngineLeavesTargetAnalogUntouched() {
        val withEngine = AdjustmentTransferContext("src.ARW", isRaw = true)
        val payload = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.EXPOSURE) + AdjustmentField.ANALOG),
            analogEdits.copy(exposure = 0.5f), withEngine)
        val target = EditSettings(
            opticalDiffusionJson = OpticalDiffusionSettings(enabled = true, family = "Shadow-Retaining Mist", preset = "Medium 1/2").toJson(),
            filmEmulsionJson = null,
        )
        val result = AdjustmentTransfer.prepare(payload, target, AdjustmentTransferContext("dst.ARW", true, analogAvailable = false))
        assertEquals(0.5f, result.exposure, 1e-6f)
        assertEquals(target.opticalDiffusionJson, result.opticalDiffusionJson)
        assertNull(result.filmEmulsionJson)
    }

    @Test
    fun summaryWithoutEngineHidesAnalogGroupsAndCount() {
        val ctx = AdjustmentTransferContext("src.ARW", isRaw = true)
        val payload = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.EXPOSURE) + AdjustmentField.ANALOG),
            analogEdits.copy(exposure = 0.5f), ctx)
        val shown = AdjustmentSummary(payload, java.util.Locale.ENGLISH)
        val hidden = AdjustmentSummary(payload, java.util.Locale.ENGLISH).also { it.analogAvailable = false }
        assertTrue(shown.groups.flatMap { it.fields }.containsAll(AdjustmentField.ANALOG))
        assertTrue(hidden.groups.flatMap { it.fields }.none { it in AdjustmentField.ANALOG })
        assertEquals(shown.count - 2, hidden.count)
    }

    @Test
    fun looksGroupDotIgnoresAnalogWithoutEngine() {
        val scope = EditorResetScope.Group(EditorAdjustmentGroup.LOOKS)
        // enabled=false 但参数非默认，也不能让“外观”亮起。
        val dormant = EditSettings(opticalDiffusionJson = OpticalDiffusionSettings(enabled = false, intensity = 1.7).toJson())
        fun ctx(available: Boolean) = EditorResetContext(PhotoInputKind.RAW, EditSettings(), analogAvailable = available)
        assertFalse(EditorAdjustmentRules.isModified(scope, analogEdits, ctx(false)))
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.All, analogEdits, ctx(false)))
        assertFalse(EditorAdjustmentRules.isModified(scope, dormant, ctx(false)))
        assertTrue(EditorAdjustmentRules.isModified(scope, analogEdits, ctx(true)))
        // 其他外观参数仍然生效，且复位不改动已存的 Analog 数据。
        val mixed = analogEdits.copy(strength = 0.5f)
        assertTrue(EditorAdjustmentRules.isModified(scope, mixed, ctx(false)))
        val ready = EditorAdjustmentRules.prepareReset(scope, mixed, ctx(false)) as EditorResetResult.Ready
        assertEquals(analogEdits.opticalDiffusionJson, ready.candidate.opticalDiffusionJson)
        assertEquals(analogEdits.filmEmulsionJson, ready.candidate.filmEmulsionJson)
    }

    @Test
    fun transferItemCountExcludesAnalogWithoutEngine() {
        val ctx = AdjustmentTransferContext("src.ARW", isRaw = true)
        val mixed = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.EXPOSURE) + AdjustmentField.ANALOG),
            analogEdits.copy(exposure = 0.5f), ctx)
        assertEquals(3, mixed.transferItemCount(analogAvailable = true))
        assertEquals(1, mixed.transferItemCount(analogAvailable = false))
    }

    @Test
    fun analogOnlyPayloadShowsZeroItemsAndAppliesAsEmptyScopeWithoutEngine() {
        val ctx = AdjustmentTransferContext("src.ARW", isRaw = true)
        val onlyAnalog = AdjustmentTransfer.capture(AdjustmentScope.Custom(AdjustmentField.ANALOG), analogEdits, ctx)
        assertEquals(2, onlyAnalog.transferItemCount(analogAvailable = true))
        assertEquals(0, onlyAnalog.transferItemCount(analogAvailable = false))
        val hidden = AdjustmentSummary(onlyAnalog, java.util.Locale.ENGLISH).also { it.analogAvailable = false }
        assertTrue(hidden.groups.isEmpty())
        val error = runCatching {
            AdjustmentTransfer.prepare(onlyAnalog, EditSettings(), AdjustmentTransferContext("dst.ARW", isRaw = true, analogAvailable = false))
        }.exceptionOrNull() as? AdjustmentTransferException
        assertEquals(AdjustmentFailure.EMPTY_SCOPE, error?.reason)
    }

    @Test
    fun legacyDiffusionAliasesLoadAndOmittedFieldsUseDescriptiveDefaults() {
        val defaults = OpticalDiffusionSettings()
        assertEquals("Shadow-Retaining Mist", defaults.family)
        assertEquals("Light 1/4", defaults.preset)

        val omittedPayload = AdjustmentPayload(
            AdjustmentSource("omitted.ARW", isRaw = true, processingVersion = 3),
            mapOf(AdjustmentField.OPTICAL_DIFFUSION to AdjustmentValue.Object(mapOf("enabled" to AdjustmentValue.Boolean(true)))),
        )
        assertEquals(
            "Shadow-Retaining Mist · Light 1/4 · 100%",
            AdjustmentSummary(omittedPayload, java.util.Locale.SIMPLIFIED_CHINESE).valueText(AdjustmentField.OPTICAL_DIFFUSION),
        )

        val legacyRaw = """{"enabled":true,"family":"Black Pro-Mist","preset":"Quarter","intensity":0.85}"""
        val legacy = OpticalDiffusionSettings.fromJson(legacyRaw)
        assertEquals("Black Pro-Mist", legacy.family)
        assertEquals("Quarter", legacy.preset)
        assertFalse(legacy.isDefault(legacyRaw))
    }

    @Test
    fun negativeScanEightPresetsAndCustomFallback() {
        assertEquals(8, AnalogNegativeScanPreset.entries.size)
        for (preset in AnalogNegativeScanPreset.entries) {
            assertEquals(preset, AnalogNegativeScanPreset.matching(preset.settings))
            assertEquals(preset.id, AnalogNegativeScanPreset.selectionId(preset.settings))
        }
        val within = AnalogNegativeScanPreset.EXPOSURE_PLUS_07.settings.copy(exposureEv = 0.7 + 5e-5)
        assertEquals(AnalogNegativeScanPreset.EXPOSURE_PLUS_07, AnalogNegativeScanPreset.matching(within))

        val custom = AnalogNegativeScanPreset.EXPOSURE_PLUS_07.settings.copy(exposureEv = 0.7 + 2e-4)
        assertNull(AnalogNegativeScanPreset.matching(custom))
        assertEquals(AnalogNegativeScanPreset.CUSTOM_ID, AnalogNegativeScanPreset.selectionId(custom))
    }
}
