package com.rawlab.android.photo

import android.net.TestUri
import com.rawlab.android.R
import com.rawlab.android.about.SettingsTab
import com.rawlab.android.batch.BatchJob
import com.rawlab.android.batch.BatchRowStatus
import com.rawlab.android.batch.BatchSourceSnapshot
import com.rawlab.android.batch.BatchTarget
import com.rawlab.android.batch.journal.BatchJournal
import com.rawlab.android.editor.EditorViewModelTestHarness
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoIdentity
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.util.UUID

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
}
