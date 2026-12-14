package com.rawlab.android.settings

import com.rawlab.android.editor.EditorAdjustmentRules
import com.rawlab.android.editor.EditorResetContext
import com.rawlab.android.editor.EditorResetScope
import com.rawlab.android.editor.MasterRecipePreviewPlanner
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.photo.ImportedPhoto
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
import java.nio.file.Files

class CameraInputProfileSettingsTest {
    private val validSha = "a".repeat(64)

    private fun sampleDcp(
        hueSatMap: Boolean = true,
        lookTable: Boolean = true,
        toneCurve: Boolean = false,
    ) = CameraInputProfileSettings(
        source = CameraInputProfileSource.DCP_FILE,
        sha256 = validSha,
        dngProfileIndex = null,
        profileName = "Camera Standard",
        uniqueCameraModel = "Test Camera",
        hueSatMap = hueSatMap,
        lookTable = lookTable,
        toneCurve = toneCurve,
    )

    private fun sampleDng(index: Int = 0) = CameraInputProfileSettings(
        source = CameraInputProfileSource.DNG_EMBEDDED,
        sha256 = null,
        dngProfileIndex = index,
        profileName = "Embedded Vivid",
        uniqueCameraModel = "Test Camera",
        hueSatMap = true,
        lookTable = false,
        toneCurve = true,
    )

    @Test
    fun modelValidationFlagsAndDisplayName() {
        val dcp = sampleDcp(hueSatMap = true, lookTable = false, toneCurve = true)
        assertTrue(dcp.isValid)
        assertEquals(1L or 4L, dcp.flagBitmask)
        assertEquals("Camera Standard", dcp.displayName)

        val dng = sampleDng(index = 2)
        assertTrue(dng.isValid)
        assertEquals(1L or 4L, dng.flagBitmask)
        assertEquals("Embedded Vivid", dng.displayName)

        // Fallback display names when profileName is blank
        assertEquals("DCP (aaaaaaaa)", dcp.copy(profileName = "  ").displayName)
        assertEquals("#3", dng.copy(profileName = null).displayName)

        // Invalid cases
        assertFalse(dcp.copy(sha256 = null).isValid)
        assertFalse(dcp.copy(sha256 = "A".repeat(64)).isValid)
        assertFalse(dcp.copy(sha256 = "a".repeat(63)).isValid)
        assertFalse(dcp.copy(dngProfileIndex = 0).isValid)
        assertFalse(dng.copy(dngProfileIndex = null).isValid)
        assertFalse(dng.copy(dngProfileIndex = -1).isValid)
        assertFalse(dng.copy(dngProfileIndex = CameraInputProfileSettings.MAX_DNG_PROFILE_INDEX + 1).isValid)
        assertFalse(dng.copy(sha256 = "not-hex").isValid)
    }

    @Test
    fun editSettingsValidationProcessingVersionResetAndRasterEffective() {
        assertThrows(IllegalArgumentException::class.java) {
            EditSettings(
                inputProfile = CameraInputProfileSettings(
                    source = CameraInputProfileSource.DCP_FILE,
                    sha256 = "invalid",
                ),
            )
        }

        val withProfile = EditSettings(
            exposure = 1.2f,
            processing = ProcessingIdentity.V4,
            inputProfile = sampleDcp(),
        )
        assertEquals(sampleDcp(), withProfile.selectProcessingVersion(4).inputProfile)
        assertNull(withProfile.selectProcessingVersion(3).inputProfile)
        assertNull(withProfile.selectProcessingVersion(2).inputProfile)
        assertNull(withProfile.selectProcessingVersion(1).inputProfile)

        // reset() preserves inputProfile (processing-level context, not a slider adjustment)
        val reset = withProfile.reset()
        assertEquals(0f, reset.exposure)
        assertEquals(sampleDcp(), reset.inputProfile)

        // effectiveFor(RASTER) strips inputProfile
        assertNull(withProfile.effectiveFor(PhotoInputKind.RASTER).inputProfile)
        assertEquals(sampleDcp(), withProfile.effectiveFor(PhotoInputKind.RAW).inputProfile)
    }

    @Test
    fun adjustmentRulesGatingDefaultsAndMarkerSnapshot() {
        val v4 = EditSettings(processing = ProcessingIdentity.V4, inputProfile = sampleDcp())
        val v3 = EditSettings(processing = ProcessingIdentity.V3)
        val hdr = EditSettings(processing = ProcessingIdentity.V4).withHDRMode(true, sourceIsHDR = false, cameraRaw = true)

        assertTrue(EditorAdjustmentRules.showsCameraInputProfileControls(PhotoInputKind.RAW, isX3f = false, edits = v4))
        assertTrue(EditorAdjustmentRules.canEditCameraInputProfile(PhotoInputKind.RAW, isX3f = false, edits = v4, locked = false))
        assertFalse(EditorAdjustmentRules.canEditCameraInputProfile(PhotoInputKind.RAW, isX3f = false, edits = v4, locked = true))
        assertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(PhotoInputKind.RASTER, isX3f = false, edits = v4))
        assertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(PhotoInputKind.RAW, isX3f = true, edits = v4))
        assertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(PhotoInputKind.RAW, isX3f = false, edits = v3))
        assertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(PhotoInputKind.RAW, isX3f = false, edits = hdr))

        // Reset All preserves inputProfile on RAW
        val ctx = EditorResetContext(input = PhotoInputKind.RAW, defaults = EditSettings(processing = ProcessingIdentity.V4))
        val resetResult = EditorAdjustmentRules.prepareReset(EditorResetScope.All, v4.copy(exposure = 1.5f), ctx)
        assertTrue(resetResult is com.rawlab.android.editor.EditorResetResult.Ready)
        assertEquals(sampleDcp(), (resetResult as com.rawlab.android.editor.EditorResetResult.Ready).candidate.inputProfile)

        // isModified treats inputProfile-only edits on RASTER as not modified
        val rasterCtx = EditorResetContext(input = PhotoInputKind.RASTER, defaults = EditSettings(processing = ProcessingIdentity.V4))
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.All, v4, rasterCtx))
    }

    @Test
    fun structuredSettingsCodecRoundTripsDcpAndDngEmbeddedAndDropsOnV3() {
        val dcpSettings = EditSettings(processing = ProcessingIdentity.V4, inputProfile = sampleDcp(toneCurve = true))
        val dcpJson = StructuredSettingsCodec.encode(dcpSettings, "photo_edit")
        val decodedDcp = StructuredSettingsCodec.decode(dcpJson, "photo_edit")
        assertEquals(dcpSettings.inputProfile, decodedDcp.inputProfile)

        // Specifically verify integer dngProfileIndex survives parseStrictJSONObject
        val dngSettings = EditSettings(processing = ProcessingIdentity.V4, inputProfile = sampleDng(index = 3))
        val dngJson = StructuredSettingsCodec.encode(dngSettings, "photo_edit")
        val decodedDng = StructuredSettingsCodec.decode(dngJson, "photo_edit")
        assertEquals(dngSettings.inputProfile, decodedDng.inputProfile)
        assertEquals(3, decodedDng.inputProfile?.dngProfileIndex)

        // v3 drops inputProfile silently
        assertTrue(dcpJson.startsWith("v3:"))
        val v3Root = JSONObject(dcpJson.removePrefix("v3:"))
        v3Root.getJSONObject("settings").put(
            "processing",
            JSONObject().put("family", "rawlab").put("version", 3).put("quality", "standard"),
        )
        val decodedV3 = StructuredSettingsCodec.decode("v3:$v3Root", "photo_edit")
        assertNull(decodedV3.inputProfile)

        // Malformed inputProfile is rejected
        val badRoot = JSONObject(dcpJson.removePrefix("v3:"))
        badRoot.getJSONObject("settings").put(
            "inputProfile",
            JSONObject().put("source", "dcp_file").put("sha256", "not-valid"),
        )
        assertThrows(IllegalArgumentException::class.java) {
            StructuredSettingsCodec.decode("v3:$badRoot", "photo_edit")
        }
    }

    @Test
    fun sqliteEditStoreRoundTripAndClearDoesNotResurrectInputProfile() {
        val dir = Files.createTempDirectory("input-profile-sqlite").toFile()
        try {
            val store = EditStore(dir)
            val id = PhotoIdentity("photo-wp4-sqlite")
            val withDcp = EditSettings(processing = ProcessingIdentity.V4, inputProfile = sampleDcp(toneCurve = true))
            store.save(id, withDcp)
            val loaded1 = store.readState(id, isX3f = false).settings
            assertNotNull(loaded1)
            assertEquals(withDcp.inputProfile, loaded1?.inputProfile)

            // Switch to DNG embedded
            val withDng = withDcp.copy(inputProfile = sampleDng(index = 1))
            store.save(id, withDng)
            val loaded2 = store.readState(id, isX3f = false).settings
            assertEquals(withDng.inputProfile, loaded2?.inputProfile)

            // Clear back to null and verify it does NOT resurrect from unknown-settings bag
            val cleared = withDng.copy(inputProfile = null)
            store.save(id, cleared)
            val loaded3 = store.readState(id, isX3f = false).settings
            assertNotNull(loaded3)
            assertNull(loaded3?.inputProfile)
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun masterRecipePreviewPlannerIncludesInputProfileInKeyAndSettings() {
        val base = EditSettings(processing = ProcessingIdentity.V4, inputProfile = null)
        val withDcp = base.copy(inputProfile = sampleDcp())
        val keyBase = MasterRecipePreviewPlanner.makeKey("photo:test.dng", base, PhotoInputKind.RAW)
        val keyDcp = MasterRecipePreviewPlanner.makeKey("photo:test.dng", withDcp, PhotoInputKind.RAW)
        assertNotEquals(keyBase, keyDcp)
        assertEquals(sampleDcp(), keyDcp?.inputProfile)

        val recipe = com.rawlab.android.looks.MasterRecipe.decode(
            JSONObject(File("../../Shared/fixtures/master-recipe-v5.json").readText()),
        )
        val preview = MasterRecipePreviewPlanner.previewSettings(withDcp, recipe)
        assertEquals(sampleDcp(), preview.inputProfile)
    }
}
