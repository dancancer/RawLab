package com.rawlab.android.photo

import android.net.TestUri
import com.rawlab.android.R
import com.rawlab.android.about.SettingsTab
import com.rawlab.android.adjustments.AdjustmentHistoryTransaction
import com.rawlab.android.adjustments.AdjustmentScope
import com.rawlab.android.adjustments.PreparedAdjustmentTransfer
import com.rawlab.android.batch.BatchJob
import com.rawlab.android.batch.BatchRowStatus
import com.rawlab.android.batch.BatchSourceSnapshot
import com.rawlab.android.batch.BatchTarget
import com.rawlab.android.batch.journal.BatchJournal
import com.rawlab.android.editor.AdjustmentPreparationResult
import com.rawlab.android.editor.EditorViewModel
import com.rawlab.android.editor.EditorViewModelTestHarness
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.editor.ui.canCreatePresetFromEditor
import com.rawlab.android.engine.applyLibRawFlipToMatrix
import com.rawlab.android.engine.computeEmbeddedThumbnailSampleSize
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.X3fMode
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

class SettingsCacheCleanerTest {
    private fun validJpegBytes(payloadSize: Int): ByteArray {
        require(payloadSize >= 4)
        return ByteArray(payloadSize).also { bytes ->
            bytes[0] = 0xFF.toByte()
            bytes[1] = 0xD8.toByte()
            for (i in 2 until payloadSize - 2) bytes[i] = (i and 0x7F).toByte()
            bytes[payloadSize - 2] = 0xFF.toByte()
            bytes[payloadSize - 1] = 0xD9.toByte()
        }
    }

    @Test
    fun editedThumbnailCacheInspectAndClearResetsDiskFilesAndSharedMemoryIndex() {
        val root = Files.createTempDirectory("rawlab-edited-thumb-cache").toFile()
        try {
            val previewDir = SettingsCacheCleaner.editedThumbnailsDirectory(root)
            val sharedCache = EditedPhotoPreviewCache.shared(previewDir)
            val keyA = "a".repeat(64)
            val keyB = "b".repeat(64)
            val dataA = validJpegBytes(320)
            val dataB = validJpegBytes(480)
            sharedCache.write(keyA, dataA)
            sharedCache.write(keyB, dataB)
            val tempFile = File(previewDir, "preview-staging.tmp").apply { writeBytes(ByteArray(100)) }
            val unrelated = File(previewDir, "keep.json").apply { writeText("{\"keep\":true}") }

            val expectedBytes = dataA.size.toLong() + dataB.size.toLong() + 100L
            assertEquals(expectedBytes, SettingsCacheCleaner.inspectEditedThumbnailCacheBytes(previewDir))
            assertEquals(dataA.size.toLong() + dataB.size.toLong(), sharedCache.sizeBytes())

            val freed = SettingsCacheCleaner.clearEditedThumbnailCache(previewDir)
            assertEquals(expectedBytes, freed)
            assertEquals(0L, SettingsCacheCleaner.inspectEditedThumbnailCacheBytes(previewDir))
            assertEquals(0L, sharedCache.sizeBytes())
            assertNull(sharedCache.read(keyA))
            assertNull(sharedCache.read(keyB))
            assertFalse(tempFile.exists())
            assertTrue(unrelated.isFile)
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun localImportedCopiesCleanupProtectsOpenCollectionJournaledAndExtractedLutFiles() {
        val root = Files.createTempDirectory("rawlab-local-copies").toFile()
        try {
            val cache = File(root, "cache").apply { mkdirs() }
            val jobs = File(root, "files/RawLab/BatchJobs").apply { mkdirs() }
            val external = File(root, "external").apply { mkdirs() }
            val externalFile = File(external, "raw-external.input").apply { writeBytes(ByteArray(512)) }

            val workingDir = File(cache, "rawlab-${UUID.randomUUID()}").apply { mkdirs() }
            val openCopy = File(workingDir, "raw-open.input").apply { writeBytes(ByteArray(1_000)) }
            val collectionCopy = File(workingDir, "raw-collection.x3f").apply { writeBytes(ByteArray(2_000)) }
            val journalCopy = File(workingDir, "raw-batch.input").apply { writeBytes(ByteArray(3_000)) }
            val staleCopy1 = File(workingDir, "raw-stale1.input").apply { writeBytes(ByteArray(1_500)) }
            val staleCopy2 = File(workingDir, "raw-stale2.x3f").apply { writeBytes(ByteArray(2_500)) }
            val extractedLut = File(workingDir, "Provia.cube").apply { writeText("LUT_3D_SIZE 2\n") }
            val symlinkEscape = File(workingDir, "raw-symlink.input").also {
                Files.createSymbolicLink(it.toPath(), externalFile.toPath())
            }

            val sysImports = File(cache, "system-photo-imports").apply { mkdirs() }
            val tempSysImport = File(sysImports, "raw-staging.input").apply { writeBytes(ByteArray(700)) }

            val journal = BatchJournal(jobs)
            val job = BatchJob(
                BatchSourceSnapshot(PhotoIdentity("batch-src"), journalCopy, EditSettings()),
                listOf(BatchTarget(PhotoIdentity("batch-dst"), journalCopy, "photo.raw")),
            )
            journal.save(job.withRows(job.rows.map { it.copy(status = BatchRowStatus.PENDING) }))

            val protectedSet = listOf(openCopy, collectionCopy)
            val expectedCleanable = 1_500L + 2_500L + 700L
            assertEquals(
                expectedCleanable,
                SettingsCacheCleaner.inspectLocalImportedCopiesBytes(
                    cacheDir = cache,
                    journalRoot = jobs,
                    protectedFiles = protectedSet,
                    includeSystemPhotoImports = true,
                ),
            )

            // Unreadable batch snapshot forces conservative bail-out (0 bytes deleted)
            val badSnapshot = File(jobs, "corrupt.properties").apply { writeText("corrupt") }
            assertEquals(
                0L,
                SettingsCacheCleaner.clearLocalImportedCopies(
                    cacheDir = cache,
                    journalRoot = jobs,
                    protectedFiles = protectedSet,
                ),
            )
            assertTrue(staleCopy1.isFile)
            badSnapshot.delete()

            val freed = SettingsCacheCleaner.clearLocalImportedCopies(
                cacheDir = cache,
                journalRoot = jobs,
                protectedFiles = protectedSet,
                includeSystemPhotoImports = true,
            )
            assertEquals(expectedCleanable, freed)
            assertEquals(
                0L,
                SettingsCacheCleaner.inspectLocalImportedCopiesBytes(
                    cacheDir = cache,
                    journalRoot = jobs,
                    protectedFiles = protectedSet,
                ),
            )

            assertFalse(staleCopy1.exists())
            assertFalse(staleCopy2.exists())
            assertFalse(tempSysImport.exists())

            assertTrue(openCopy.isFile)
            assertTrue(collectionCopy.isFile)
            assertTrue(journalCopy.isFile)
            assertTrue(extractedLut.isFile)
            assertTrue(Files.isSymbolicLink(symlinkEscape.toPath()))
            assertTrue(externalFile.isFile)
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun cameraTransferCacheCleanupClearsPreviewsAndPartialsOnly() {
        val root = Files.createTempDirectory("rawlab-camera-cache").toFile()
        try {
            val cache = File(root, "cache").apply { mkdirs() }
            val previews = File(cache, "camera-previews").apply { mkdirs() }
            val partials = File(cache, "camera-media-partials").apply { mkdirs() }
            val other = File(cache, "edited-photo-previews").apply { mkdirs() }

            val thumb = File(previews, "thumb-1.jpg").apply { writeBytes(ByteArray(640)) }
            val partial = File(partials, "job-0.part").apply { writeBytes(ByteArray(1_280)) }
            val keepPreview = File(other, "a".repeat(64) + ".preview").apply { writeBytes(validJpegBytes(256)) }

            assertEquals(640L + 1_280L, SettingsCacheCleaner.inspectCameraTransferCacheBytes(cache))
            val freed = SettingsCacheCleaner.clearCameraTransferCache(cache)
            assertEquals(640L + 1_280L, freed)
            assertEquals(0L, SettingsCacheCleaner.inspectCameraTransferCacheBytes(cache))
            assertFalse(thumb.exists())
            assertFalse(partial.exists())
            assertTrue(keepPreview.isFile)
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun editorViewModelLocalCacheCleanupProtectsOpenPhotoAndSettingsTabsMatchSpec() {
        assertEquals(
            listOf(
                R.string.settings_tab_general to "settings.tab.general",
                R.string.settings_tab_storage to "settings.tab.storage",
                R.string.settings_tab_privacy to "settings.tab.privacy",
                R.string.settings_tab_assistant to "settings.tab.assistant",
            ),
            SettingsTab.entries.map { it.titleRes to it.tag },
        )

        EditorViewModelTestHarness().use { harness ->
            val model = harness.createViewModel()
            val workingDir = File(harness.app.cacheDirectory, "rawlab-${UUID.randomUUID()}").apply { mkdirs() }
            val activeFile = File(workingDir, "raw-active.input").apply { writeBytes(ByteArray(900)) }
            val staleFile = File(workingDir, "raw-stale.input").apply { writeBytes(ByteArray(1_400)) }
            val activeUri = TestUri.of("/${activeFile.absolutePath.trimStart('/')}", scheme = "file", authority = "")

            harness.onMain { model.importPhoto(activeUri) }
            harness.awaitState(model) { it.photo?.file == activeFile && it.exact }

            val inspectBefore = runBlocking { model.inspectLocalImportedCopiesBytes() }
            assertEquals(1_400L, inspectBefore)

            val cleared = runBlocking { model.clearLocalImportedCopiesCache() }
            assertEquals(1_400L, cleared)
            assertFalse(staleFile.exists())
            assertTrue(activeFile.isFile)
            assertEquals(0L, runBlocking { model.inspectLocalImportedCopiesBytes() })
        }
    }

    @Test
    fun inFlightSystemPhotoImportRecoveryTransferAndPreviewCopiesStayProtected() {
        // 1. EditedPhotoPreviews active background working directory protection
        val previewCacheRoot = Files.createTempDirectory("rawlab-active-preview-dir").toFile()
        try {
            val previewWorkingDir = File(previewCacheRoot, "rawlab-${UUID.randomUUID()}").apply { mkdirs() }
            val activePreviewInput = File(previewWorkingDir, "raw-preview.x3f").apply { writeBytes(ByteArray(2_048)) }
            val token = EditedPhotoPreviews.beginActiveWorkingDirectory(previewWorkingDir)
            try {
                assertEquals(0L, SettingsCacheCleaner.inspectLocalImportedCopiesBytes(previewCacheRoot))
                assertEquals(0L, SettingsCacheCleaner.clearLocalImportedCopies(previewCacheRoot))
                assertTrue(activePreviewInput.isFile)
            } finally {
                EditedPhotoPreviews.endActiveWorkingDirectory(token)
            }
            assertEquals(2_048L, SettingsCacheCleaner.inspectLocalImportedCopiesBytes(previewCacheRoot))
            assertEquals(2_048L, SettingsCacheCleaner.clearLocalImportedCopies(previewCacheRoot))
            assertFalse(activePreviewInput.exists())
        } finally {
            previewCacheRoot.deleteRecursively()
        }

        // 2. In-flight system-photo-imports streaming before mutableRequests enqueue completes
        val enteredRetain = CountDownLatch(1)
        val releaseRetain = CountDownLatch(1)
        val multiIoPool = Executors.newFixedThreadPool(2)
        try {
            EditorViewModelTestHarness().use { harness ->
                val sysImports = File(harness.app.cacheDirectory, "system-photo-imports").apply { mkdirs() }
                val inFlightSysFile = File(sysImports, "raw-streaming.input")
                val deps = harness.createDependencies(
                    retainSystemPhoto = { uri ->
                        inFlightSysFile.writeBytes(ByteArray(1_234))
                        enteredRetain.countDown()
                        check(releaseRetain.await(10, TimeUnit.SECONDS))
                        uri
                    },
                    ioDispatcherOverride = multiIoPool.asCoroutineDispatcher(),
                )
                val model = harness.onMain { EditorViewModel(harness.app, deps) }
                try {
                    val (_, incomingUri) = harness.createTempPhoto("incoming.arw")
                    harness.onMain { model.receiveSystemPhotos(listOf(incomingUri), "req-inflight") }
                    assertTrue(enteredRetain.await(10, TimeUnit.SECONDS))
                    assertTrue(model.systemPhotoRequests.value.isEmpty())
                    assertTrue(inFlightSysFile.isFile)

                    assertEquals(0L, runBlocking { model.inspectLocalImportedCopiesBytes() })
                    assertEquals(0L, runBlocking { model.clearLocalImportedCopiesCache() })
                    assertTrue(inFlightSysFile.isFile)
                } finally {
                    releaseRetain.countDown()
                }
            }
        } finally {
            multiIoPool.shutdownNow()
        }

        // 3. X3F Legacy retry recovery, unusable-record recovery, and adjustmentOwnedFiles staging copies
        EditorViewModelTestHarness().use { harness ->
            val workingDir = File(harness.app.cacheDirectory, "rawlab-${UUID.randomUUID()}").apply { mkdirs() }
            val x3fRecoveryFile = File(workingDir, "raw-x3f-retry.x3f").apply { writeBytes(ByteArray(1_100)) }
            val unusableRecoveryFile = File(workingDir, "raw-unusable.input").apply { writeBytes(ByteArray(1_200)) }
            val transferStagingFile = File(workingDir, "raw-transfer.input").apply { writeBytes(ByteArray(1_300)) }
            val staleFile = File(workingDir, "raw-orphan.input").apply { writeBytes(ByteArray(800)) }

            val x3fUri = TestUri.of("/${x3fRecoveryFile.absolutePath.trimStart('/')}", scheme = "file", authority = "")
            val unusableUri = TestUri.of("/${unusableRecoveryFile.absolutePath.trimStart('/')}", scheme = "file", authority = "")
            val openFile = File(workingDir, "raw-open-src.input").apply { writeBytes(ByteArray(900)) }
            val openUri = TestUri.of("/${openFile.absolutePath.trimStart('/')}", scheme = "file", authority = "")
            val pasteTargetUri = TestUri.of("/tmp/paste-target.arw", scheme = "file", authority = "")

            val model = harness.createViewModel(
                renderHandler = { work, _ ->
                    when {
                        work is Work.Import && work.uri == x3fUri -> {
                            val retained = ImportedPhoto(x3fUri, "photo.x3f", x3fRecoveryFile)
                            WorkResult.X3fImportFailure(
                                work.copy(x3fModeOverride = X3fMode.LEGACY, retained = retained, ownsRetained = true),
                                IOException("Normal X3F failed"),
                            )
                        }
                        work is Work.Import && work.uri == unusableUri -> {
                            val retained = ImportedPhoto(unusableUri, "corrupt.arw", unusableRecoveryFile)
                            WorkResult.UnusableEditImportFailure(
                                work.copy(retained = retained, ownsRetained = true),
                                PhotoIdentity(unusableUri.toString()),
                                IOException("Corrupt edit record"),
                            )
                        }
                        else -> harness.defaultRender(work)
                    }
                },
            )

            // X3F failure holds x3fRecoveryFile while operation returns to NONE
            harness.onMain { model.importPhoto(x3fUri) }
            harness.awaitState(model) { it.retryLegacyX3f }
            assertEquals(1_200L + 1_300L + 800L + 900L, runBlocking { model.inspectLocalImportedCopiesBytes() })
            assertTrue(x3fRecoveryFile in model.protectedWorkingCopyFiles())

            // Unusable record failure replaces recovery with unusableRecoveryFile
            harness.onMain { model.importPhoto(unusableUri) }
            harness.awaitState(model) { it.recoverUnusableRecord }
            assertTrue(unusableRecoveryFile in model.protectedWorkingCopyFiles())

            // Open valid photo and prepare paste holding transferStagingFile in adjustmentOwnedFiles
            harness.onMain { model.importPhoto(openUri) }
            harness.awaitState(model) { it.photo?.file == openFile && it.exact }
            harness.onMain { model.edit(model.state.value.edits.copy(exposure = 0.5f)) }
            harness.awaitState(model) { it.edits.exposure == 0.5f && it.exact && it.controlsEnabled }
            val payload = harness.onMain {
                checkNotNull(model.copyAdjustments(AdjustmentScope.All))
            }
            model.prepareAdjustmentOperation = { prepWork, _ ->
                AdjustmentPreparationResult(
                    prepWork.generation,
                    PreparedAdjustmentTransfer(
                        UUID.randomUUID(),
                        prepWork.payload,
                        emptyList(),
                        AdjustmentHistoryTransaction.Action.PASTE,
                    ),
                    mapOf(pasteTargetUri.toString() to transferStagingFile),
                )
            }
            harness.onMain { model.prepareAdjustmentPaste(payload, listOf(pasteTargetUri)) }
            val deadline = System.currentTimeMillis() + 5_000L
            while (System.currentTimeMillis() < deadline && model.adjustmentOwnedFiles.isEmpty()) {
                harness.drainMain()
                Thread.sleep(10)
            }
            assertTrue(transferStagingFile in model.protectedWorkingCopyFiles())

            // Cleaning now deletes ONLY orphans (not openFile and not transferStagingFile)
            runBlocking { model.clearLocalImportedCopiesCache() }
            assertTrue(openFile.isFile)
            assertTrue(transferStagingFile.isFile)
            assertFalse(staleFile.exists())
        }
    }

    @Test
    fun degradedLookGateAndEmbeddedThumbnailHelpersFollowContract() {
        assertTrue(canCreatePresetFromEditor(controlsEnabled = true, lookDegraded = false))
        assertFalse(canCreatePresetFromEditor(controlsEnabled = true, lookDegraded = true))
        assertFalse(canCreatePresetFromEditor(controlsEnabled = false, lookDegraded = false))

        assertEquals(1, computeEmbeddedThumbnailSampleSize(256, 192, 256))
        assertEquals(4, computeEmbeddedThumbnailSampleSize(2048, 1536, 512))
        assertFalse(applyLibRawFlipToMatrix(android.graphics.Matrix(), 0))
        assertFalse(applyLibRawFlipToMatrix(android.graphics.Matrix(), 3))
        assertTrue(applyLibRawFlipToMatrix(android.graphics.Matrix(), 5))
        assertTrue(applyLibRawFlipToMatrix(android.graphics.Matrix(), 6))
    }
}
