package com.rawlab.android.settings

import com.rawlab.android.editor.EditorAdjustmentRules
import com.rawlab.android.editor.EditorResetContext
import com.rawlab.android.editor.EditorResetResult
import com.rawlab.android.editor.EditorResetScope
import com.rawlab.android.format.PhotoInputKind
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.util.Properties

class ProcessingIdentityTest {
    @Test fun ordinaryExposureEndpointsPersistWithoutChangingHDRRange() {
        for (endpoint in listOf(-5f, 5f)) {
            val settings = EditSettings(exposure = endpoint)
            assertEquals(settings, SettingsCodec.decode(SettingsCodec.encode(settings)))
            assertEquals(endpoint.coerceIn(-4f, 4f), settings.withHDRMode(true, true).hdr!!.exposure)
            assertThrows(IllegalArgumentException::class.java) { HDRSettings(exposure = endpoint) }
        }
    }

    @Test fun settingsAndBatchSnapshotsPreserveIdentity() {
        assertEquals(4, ProcessingIdentity.CURRENT.version)
        assertEquals(3, ProcessingIdentity.V3.version)
        assertEquals(4, ProcessingIdentity.V4.version)
        assertEquals(ProcessingIdentity.V4, ProcessingIdentity.CURRENT)
        assertEquals(ProcessingIdentity.CURRENT, EditSettings().processing)
        assertTrue(EditSettings().rawDetail)
        for (identity in listOf(ProcessingIdentity.LEGACY, ProcessingIdentity.C5, ProcessingIdentity.V3, ProcessingIdentity.V4)) {
            val settings = EditSettings(exposure = .5f, processing = identity)
            assertEquals(settings, SettingsCodec.decode(SettingsCodec.encode(settings)))
            assertEquals(identity, settings.reset().processing)
        }
        val old = legacyPipeSettings(EditSettings()).split('|').take(53).joinToString("|")
        assertEquals(ProcessingIdentity.LEGACY, SettingsCodec.decode(old).processing)
        assertEquals(ProcessingIdentity.V4, SettingsCodec.decode("$old|rawlab,4,standard").processing)
        for (invalid in listOf("rawlab,5,standard", "other,2,standard", "rawlab,2,fast", "", "rawlab,2,standard,x")) {
            assertThrows(IllegalArgumentException::class.java) { SettingsCodec.decode("$old|$invalid") }
        }
    }

    @Test fun rawDetailIdentitySemanticsAndVisibilityRules() {
        val v4Off = EditSettings(exposure = 0.75f, processing = ProcessingIdentity.V4, rawDetail = false)
        assertFalse(v4Off.reset().rawDetail)
        assertEquals(ProcessingIdentity.V4, v4Off.reset().processing)

        val downgraded = v4Off.selectProcessing(ProcessingIdentity.V3)
        assertEquals(ProcessingIdentity.V3, downgraded.processing)
        assertTrue(downgraded.rawDetail)

        val downgradedByVersion = v4Off.selectProcessingVersion(3)
        assertEquals(ProcessingIdentity.V3, downgradedByVersion.processing)
        assertTrue(downgradedByVersion.rawDetail)

        val keptV4 = v4Off.selectProcessingVersion(4)
        assertEquals(ProcessingIdentity.V4, keptV4.processing)
        assertFalse(keptV4.rawDetail)

        val resetContext = EditorResetContext(PhotoInputKind.RAW, EditSettings())
        val v4DefaultOff = EditSettings(processing = ProcessingIdentity.V4, rawDetail = false)
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.All, v4DefaultOff, resetContext))
        val afterResetAll = (EditorAdjustmentRules.prepareReset(EditorResetScope.All, v4Off, resetContext) as EditorResetResult.Ready).candidate
        assertEquals(0f, afterResetAll.exposure)
        assertFalse(afterResetAll.rawDetail)

        assertTrue(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RAW, isX3f = false, v4Off))
        assertTrue(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, v4Off))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, v4Off, sourceSupportsRawDetail = false))
        assertFalse(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RASTER, isX3f = false, v4Off))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RASTER, isX3f = false, v4Off))
        assertFalse(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RAW, isX3f = true, v4Off.copy(x3fMode = X3fMode.LEGACY)))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = true, v4Off.copy(x3fMode = X3fMode.LEGACY)))
        assertFalse(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RAW, isX3f = true, v4Off.copy(x3fMode = X3fMode.NORMAL)))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = true, v4Off.copy(x3fMode = X3fMode.NORMAL)))
        assertFalse(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RAW, isX3f = false, v4Off.withHDRMode(true, true)))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, v4Off.withHDRMode(true, true)))
        val camHdrV4Off = v4Off.withHDRMode(true, true)
        assertTrue(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RAW, isX3f = false, camHdrV4Off, isCameraRawHDR = true))
        assertTrue(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, camHdrV4Off, sourceSupportsRawDetail = true, isCameraRawHDR = true))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, camHdrV4Off, sourceSupportsRawDetail = false, isCameraRawHDR = true))
        assertFalse(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RAW, isX3f = false, camHdrV4Off, isCameraRawHDR = false))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, camHdrV4Off, sourceSupportsRawDetail = true, isCameraRawHDR = false))
        assertTrue(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RAW, isX3f = false, downgraded.withHDRMode(true, true), isCameraRawHDR = true))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, downgraded.withHDRMode(true, true), sourceSupportsRawDetail = true, isCameraRawHDR = true))
        assertTrue(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RAW, isX3f = false, downgraded))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, downgraded))
    }

    @Test fun storeRoundTripAndMissingIdentityPreserveReleasedProcessing() {
        val directory = Files.createTempDirectory("rawlab-processing").toFile()
        val legacyDir = Files.createTempDirectory("rawlab-processing-legacy").toFile()
        val badDir = Files.createTempDirectory("rawlab-processing-bad").toFile()
        try {
            val photo = PhotoIdentity("processing-photo")
            EditStore(directory).save(photo, EditSettings())
            assertEquals(ProcessingIdentity.CURRENT, EditStore(directory).load(photo)?.processing)

            val encodedId = java.util.Base64.getUrlEncoder().withoutPadding()
                .encodeToString(photo.value.toByteArray(Charsets.UTF_8))
            val legacyProps = File(legacyDir, "edits.properties")
            Properties().apply {
                setProperty("format.version", "1")
                setProperty("record.$encodedId.values", legacyCSVSettings(EditSettings()))
            }.also { legacyProps.outputStream().use { out -> it.store(out, null) } }
            val legacy = EditStore(legacyDir).load(photo)!!
            assertEquals(ProcessingIdentity.LEGACY, legacy.processing)
            EditStore(legacyDir).save(photo, legacy.copy(exposure = .75f))
            assertEquals(ProcessingIdentity.LEGACY, EditStore(legacyDir).load(photo)?.processing)

            val badProps = File(badDir, "edits.properties")
            Properties().apply {
                setProperty("format.version", "1")
                setProperty("record.$encodedId.values", legacyCSVSettings(EditSettings()))
                setProperty("record.$encodedId.processing", "rawlab,99,standard")
            }.also { badProps.outputStream().use { out -> it.store(out, null) } }
            val reopened = EditStore(badDir)
            assertThrows(UnusableEditRecordException::class.java) { reopened.load(photo) }
            assertThrows(UnusableEditRecordException::class.java) { reopened.readState(photo, isX3f = false) }
            assertThrows(UnusableEditRecordException::class.java) { reopened.save(photo, EditSettings()) }
            val snapshotAfter = StoreNativeLayout.withStore(badDir) { StoreNative.nativeEditsExportSnapshot(it) }
            assertThrows(UnusableEditRecordException::class.java) { EditStore(badDir).load(photo) }
            assertEquals(
                snapshotAfter,
                StoreNativeLayout.withStore(badDir) { StoreNative.nativeEditsExportSnapshot(it) },
            )
        } finally {
            directory.deleteRecursively()
            legacyDir.deleteRecursively()
            badDir.deleteRecursively()
        }
    }
}
