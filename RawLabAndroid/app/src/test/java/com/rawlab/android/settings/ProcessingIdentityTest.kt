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
        assertEquals(5, ProcessingIdentity.CURRENT.version)
        assertEquals(3, ProcessingIdentity.V3.version)
        assertEquals(4, ProcessingIdentity.V4.version)
        assertEquals(ProcessingIdentity.V5, ProcessingIdentity.CURRENT)
        assertEquals(ProcessingIdentity.CURRENT, EditSettings().processing)
        assertEquals(ProcessingIdentity.CURRENT, ProcessingIdentity())
        assertTrue(EditSettings().rawDetail)
        for (identity in listOf(ProcessingIdentity.LEGACY, ProcessingIdentity.C5, ProcessingIdentity.V3, ProcessingIdentity.V4, ProcessingIdentity.V5)) {
            val settings = EditSettings(exposure = .5f, processing = identity)
            assertEquals(settings, SettingsCodec.decode(SettingsCodec.encode(settings)))
            assertEquals(identity, settings.reset().processing)
        }
        val old = legacyPipeSettings(EditSettings()).split('|').take(53).joinToString("|")
        assertEquals(ProcessingIdentity.LEGACY, SettingsCodec.decode(old).processing)
        assertEquals(ProcessingIdentity.V4, SettingsCodec.decode("$old|rawlab,4,standard").processing)
        assertEquals(ProcessingIdentity.V5, SettingsCodec.decode("$old|rawlab,5,standard").processing)
        for (invalid in listOf("rawlab,6,standard", "other,2,standard", "rawlab,2,fast", "", "rawlab,2,standard,x")) {
            assertThrows(IllegalArgumentException::class.java) { SettingsCodec.decode("$old|$invalid") }
        }
    }

    @Test fun processingV5CoreHeaderConsistencyRoundTripFrontEndAndTransfer() {
        var dir: File? = File(System.getProperty("user.dir") ?: ".").canonicalFile
        var header: File? = null
        while (dir != null) {
            val candidate = File(dir, "lutools/include/sony2fuji/ffi/sony2fuji_c.h")
            if (candidate.isFile) { header = candidate; break }
            dir = dir.parentFile
        }
        assertNotNull("Failed to locate sony2fuji_c.h from user.dir", header)
        val versions = Regex("""SONY2FUJI_PROCESSING_[A-Z0-9_]+\s*=\s*(\d+)""")
            .findAll(header!!.readText())
            .map { it.groupValues[1].toInt() }
            .toList()
        assertTrue(versions.isNotEmpty())
        assertEquals(versions.max(), ProcessingIdentity.MAX_SUPPORTED_VERSION)
        assertEquals(ProcessingIdentity.V5, ProcessingIdentity.CURRENT)
        assertTrue(ProcessingIdentity.V5.supportsRawFrontEndV4)
        assertTrue(ProcessingIdentity.V4.supportsRawFrontEndV4)
        assertFalse(ProcessingIdentity.V3.supportsRawFrontEndV4)

        val customCs = CaptureSharpeningSettings(enabled = true, radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.05f, iterations = 4)
        val dngProfile = CameraInputProfileSettings(source = CameraInputProfileSource.DNG_EMBEDDED, dngProfileIndex = 1, profileName = "Camera Standard")
        val v5 = EditSettings(exposure = 0.4f, processing = ProcessingIdentity.V5, inputProfile = dngProfile).withCaptureSharpening(customCs)
        val encoded = StructuredSettingsCodec.encode(v5, "photo_edit")
        val decoded = StructuredSettingsCodec.decode(encoded, "photo_edit")
        assertEquals(ProcessingIdentity.V5, decoded.processing)
        assertEquals(customCs, decoded.effectiveCaptureSharpening)
        assertEquals(dngProfile, decoded.inputProfile)
        assertEquals(customCs, v5.selectProcessing(ProcessingIdentity.V4).effectiveCaptureSharpening)
        assertEquals(dngProfile, v5.selectProcessing(ProcessingIdentity.V4).inputProfile)
        assertEquals(CaptureSharpeningSettings(), v5.selectProcessing(ProcessingIdentity.V3).effectiveCaptureSharpening)
        assertNull(v5.selectProcessing(ProcessingIdentity.V3).inputProfile)

        assertTrue(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RAW, isX3f = false, v5))
        assertTrue(EditorAdjustmentRules.showsCameraInputProfileControls(PhotoInputKind.RAW, isX3f = false, v5))
        val sessionJson = com.rawlab.android.engine.CanonicalEditRecipe.processingSessionStateJson(5)
        assertTrue(sessionJson.contains("\"version\":5"))

        val srcCtx = com.rawlab.android.adjustments.AdjustmentTransferContext("src-v5.ARW", isRaw = true, supportsCaptureSharpening = true)
        val payload = com.rawlab.android.adjustments.AdjustmentTransfer.capture(
            com.rawlab.android.adjustments.AdjustmentScope.Full(modifiedOnly = false, includeCaptureSharpening = true),
            v5,
            srcCtx,
        )
        assertEquals(5, payload.source.processingVersion)
        assertEquals(customCs, payload.captureSharpening)
        val appliedToV5 = com.rawlab.android.adjustments.AdjustmentTransfer.prepare(
            payload,
            EditSettings(processing = ProcessingIdentity.V5),
            srcCtx.copy(identifier = "dst-v5.ARW"),
        )
        assertEquals(ProcessingIdentity.V5, appliedToV5.processing)
        assertEquals(customCs, appliedToV5.effectiveCaptureSharpening)
    }

    @Test fun v5InputProfileResolutionMatchesV4() {
        val dngProfile = CameraInputProfileSettings(
            source = CameraInputProfileSource.DNG_EMBEDDED,
            dngProfileIndex = 1,
            profileName = "Camera Standard",
        )
        for (identity in listOf(ProcessingIdentity.V4, ProcessingIdentity.V5)) {
            val rawSettings = EditSettings(processing = identity, inputProfile = dngProfile)
            assertEquals(
                "version ${identity.version} RAW should resolve DNG input profile",
                null to true,
                com.rawlab.android.engine.resolveCameraInputProfile(rawSettings, isRaster = false, isExport = false, inputProfileDirectory = null),
            )
            assertEquals(
                "version ${identity.version} raster should ignore camera input profile",
                null to false,
                com.rawlab.android.engine.resolveCameraInputProfile(rawSettings, isRaster = true, isExport = false, inputProfileDirectory = null),
            )
            assertEquals(
                "version ${identity.version} HDR should ignore SDR input profile",
                null to false,
                com.rawlab.android.engine.resolveCameraInputProfile(rawSettings.withHDRMode(true, true), isRaster = false, isExport = false, inputProfileDirectory = null),
            )
        }
        val v3Settings = EditSettings(processing = ProcessingIdentity.V3)
        assertEquals(
            null to false,
            com.rawlab.android.engine.resolveCameraInputProfile(v3Settings, isRaster = false, isExport = false, inputProfileDirectory = null),
        )
    }

    @Test fun v5CameraRawHdrVersionClampMatchesV4() {
        for (version in listOf(4, 5)) {
            assertEquals(version, com.rawlab.android.engine.clampCameraRawProcessingVersion(version))
        }
        assertEquals(1, com.rawlab.android.engine.clampCameraRawProcessingVersion(0))
        assertEquals(
            ProcessingIdentity.MAX_SUPPORTED_VERSION,
            com.rawlab.android.engine.clampCameraRawProcessingVersion(ProcessingIdentity.MAX_SUPPORTED_VERSION + 1),
        )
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
        assertTrue(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RASTER, isX3f = false, v4Off))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RASTER, isX3f = false, v4Off))
        assertFalse(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RASTER, isX3f = false, v4Off))
        assertFalse(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RASTER, isX3f = false, downgraded))
        assertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(PhotoInputKind.RASTER, isX3f = false, v4Off))
        assertFalse(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RASTER, isX3f = false, v4Off.withHDRMode(true, true)))
        assertFalse(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RASTER, isX3f = false, v4Off.withHDRMode(true, true), isCameraRawHDR = true))
        assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RASTER, isX3f = false, v4Off.withHDRMode(true, true), isCameraRawHDR = true))
        assertFalse(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RASTER, isX3f = false, v4Off.withHDRMode(true, true), isCameraRawHDR = true))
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

    @Test fun editedRasterSwitchesV4ToV5PersistsReopensAndUndoes() {
        val root = Files.createTempDirectory("rawlab-raster-v5-switch").toFile()
        try {
            val jpegFile = File(root, "edited.jpg").apply { writeText("jpg-bytes") }
            val photo = com.rawlab.android.photo.ImportedPhoto(
                android.net.TestUri.value,
                "edited.jpg",
                jpegFile,
                inputKind = PhotoInputKind.RASTER,
                identity = PhotoIdentity("content://test/edited.jpg"),
            )
            val editsDir = File(root, "edits")
            val store = com.rawlab.android.editor.storage.EditorEditStore(editsDir)
            val v4 = EditSettings(
                exposure = 0.6f,
                highlights = -0.25f,
                shadows = 0.35f,
                contrast = 1.15f,
                exposureMode = 2,
                customWb = false,
                temperature = 7200f,
                tint = 120f,
                processing = ProcessingIdentity.V4,
            )
            EditStore(editsDir).save(photo.identity, v4)

            val history = com.rawlab.android.editor.EditorAdjustmentHistory(store) { {} }
            val initialRecord = store.readState(photo.identity, isX3f = false)
            history.acceptSource(photo, initialRecord)

            // 普通照片在 v4 下允许打开处理版本选择器，但只属于 RAW 的控件保持隐藏
            assertTrue(EditorAdjustmentRules.showsProcessingVersionPicker(PhotoInputKind.RASTER, isX3f = false, v4))
            assertFalse(EditorAdjustmentRules.showsRawDetailToggle(PhotoInputKind.RASTER, isX3f = false, v4))
            assertFalse(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RASTER, isX3f = false, v4))
            assertFalse(EditorAdjustmentRules.showsCameraInputProfileControls(PhotoInputKind.RASTER, isX3f = false, v4))
            assertFalse(com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.usesRelativeSlider(v4, isRaw = false))

            val switchedV5 = v4.selectProcessingVersion(5)
            assertEquals(ProcessingIdentity.V5, switchedV5.processing)
            assertEquals(v4.exposure, switchedV5.exposure, 0f)
            assertEquals(v4.highlights, switchedV5.highlights, 0f)
            assertEquals(v4.shadows, switchedV5.shadows, 0f)
            assertEquals(v4.contrast, switchedV5.contrast, 0f)
            assertEquals(7200f, switchedV5.temperature, 0f)
            assertEquals(120f, switchedV5.tint, 0f)
            assertFalse(switchedV5.customWb)
            assertTrue(com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.usesRelativeSlider(switchedV5, isRaw = false))
            assertEquals(
                com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.sliderFromKelvin(7200f),
                com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.sliderFromKelvin(switchedV5.temperature),
                1e-6f,
            )
            assertEquals(100f, com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.clampedTint(switchedV5.tint), 0f)

            // 确认 TLV 和复制负载都下发 v5
            val canonical = com.rawlab.android.engine.ParamsCanonicalState.fromSdr(switchedV5, isRaster = true)
            val versionPayload = canonical.records.getValue(com.rawlab.android.engine.TlvTag.PROCESSING_VERSION).payload
            val versionValue = java.nio.ByteBuffer.wrap(versionPayload).order(java.nio.ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFFFFFFL
            assertEquals(5L, versionValue)
            val payload = com.rawlab.android.adjustments.AdjustmentTransfer.capture(
                com.rawlab.android.adjustments.AdjustmentScope.Full(modifiedOnly = false),
                switchedV5,
                com.rawlab.android.adjustments.AdjustmentTransferContext("edited.jpg", isRaw = false),
            )
            assertEquals(5, payload.source.processingVersion)

            assertEquals(com.rawlab.android.editor.EditSaveState.SAVED, history.commit(photo, switchedV5).state)
            val reopened = EditStore(editsDir).load(photo.identity)!!
            assertEquals(ProcessingIdentity.V5, reopened.processing)
            assertEquals(switchedV5, reopened)

            // 撤销一步回到切换前的 v4，数值完全一致
            val undone = history.session!!.undoPhoto(photo.identity).single()
            assertEquals(com.rawlab.android.adjustments.AdjustmentStatus.APPLIED, undone.status)
            assertEquals(v4, undone.saved?.settings)
            assertEquals(v4, EditStore(editsDir).load(photo.identity))

            // 切回 v4 也保留原有白平衡和调整数值
            val switchedBack = switchedV5.selectProcessingVersion(4)
            assertEquals(v4, switchedBack)
        } finally {
            root.deleteRecursively()
        }
    }
}
