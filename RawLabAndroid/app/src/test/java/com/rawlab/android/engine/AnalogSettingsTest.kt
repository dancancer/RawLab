package com.rawlab.android.engine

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
        val diffJson = OpticalDiffusionSettings(enabled = true, family = "Black Pro-Mist", preset = "Quarter").toJson()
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
    fun freemiumExportEntitlementDetectsFreeVsPro() {
        val catalog = AnalogCatalog(
            diffusion = listOf(
                AnalogDiffusionCatalogItem("Black Pro-Mist", "Quarter", 3, "free"),
                AnalogDiffusionCatalogItem("Glimmer Glass", "One", 3, "pro"),
            ),
            stocks = listOf(
                AnalogStockCatalogItem("Portra 160", "kodak", "auto", false, false, 160.0, 1.0, "free"),
                AnalogStockCatalogItem("500T", "kodak", "auto", false, false, 500.0, 1.2, "pro"),
            ),
            prints = listOf("vv83_v3_std"),
            formats = listOf("35mm", "120"),
        )
        val freeDiff = OpticalDiffusionSettings(enabled = true, family = "Black Pro-Mist", preset = "Quarter")
        val freeFilm = FilmEmulsionSettings(enabled = true, stock = "Portra 160")
        assertFalse(AnalogBridge.requiresProLicenseForExport(freeDiff, freeFilm, catalog, AnalogLicenseStatus.UNLICENSED))

        val proFilm = FilmEmulsionSettings(enabled = true, stock = "500T")
        assertTrue(AnalogBridge.requiresProLicenseForExport(freeDiff, proFilm, catalog, AnalogLicenseStatus.UNLICENSED))

        val proLabFilm = freeFilm.copy(lab = AnalogLabSettings(vibrance = 0.25))
        assertTrue(AnalogBridge.requiresProLicenseForExport(freeDiff, proLabFilm, catalog, AnalogLicenseStatus.UNLICENSED))

        val licensed = AnalogLicenseStatus(true, "pro", "dev", 2, 1000L, null, "ok")
        assertFalse(AnalogBridge.requiresProLicenseForExport(freeDiff, proFilm, catalog, licensed))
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
}
