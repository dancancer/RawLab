package com.rawlab.android.batch

import com.rawlab.android.batch.journal.BatchJournal
import com.rawlab.android.batch.journal.JournalCodec
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.applyRecipe
import com.rawlab.android.settings.*
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.first
import java.io.File
import java.nio.file.Files
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import org.junit.Assert.*
import org.junit.Test

class BatchSelectionTest {
    @Test fun hdrExportUsesEachSavedModeRatherThanRawDecodeCapability() {
        val raw = BatchTarget(PhotoIdentity("raw"), File("photo.dng"), "photo.dng", sourceIsHDR = true)
        val gainMap = BatchTarget(PhotoIdentity("gain-map"), File("photo.jpg"), "photo.jpg",
            inputKind = PhotoInputKind.RASTER, sourceIsHDR = true)
        val records = mutableMapOf<PhotoIdentity, EditSettings>()
        val read = { identity: PhotoIdentity, _: Boolean -> PhotoEditState(identity, records[identity]) }
        var selection = BatchSelectionState().append(listOf(raw, gainMap))
        assertFalse("Unedited camera RAW starts in SDR", selection.supportsHDRExport(read))
        records[raw.identity] = EditSettings().withHDRMode(true, false, cameraRaw = true)
        assertTrue("Unedited gain maps default to HDR", selection.supportsHDRExport(read))
        assertFalse(BatchSelectionState().append(listOf(raw.copy(sourceIsHDR = false))).supportsHDRExport(read))
        records[gainMap.identity] = EditSettings()
        assertFalse("An explicit saved SDR mode overrides source defaults", selection.supportsHDRExport(read))
        assertTrue(selection.supportsHDRExport(read, skipping = setOf(gainMap.id)))
        records[raw.identity] = records.getValue(raw.identity).withHDRMode(false, false, cameraRaw = true)
        assertFalse(selection.supportsHDRExport(read, skipping = setOf(gainMap.id)))
        selection = selection.select(raw.id, false)
        assertFalse(selection.supportsHDRExport(read))
        assertFalse(selection.supportsHDRExport(read, skipping = setOf(gainMap.id)))
        assertFalse(BatchSelectionState().supportsHDRExport(read))
        assertFalse(selection.supportsHDRExport({ _, _ -> throw java.io.IOException("Unreadable saved record") }))
    }

    @Test fun noRecordRasterCollectionUsesSourceDefaultsWithoutSaving() {
        val root = Files.createTempDirectory("collection-defaults").toFile()
        try {
            val store = EditStore(File(root, "edits"))
            val input = File(root, "photo.png").also { it.writeText("input") }
            val photo = BatchTarget(PhotoIdentity("photo"), input, "photo.png", inputKind = PhotoInputKind.RASTER)
            val exporter = BatchSelectionExport(File(root, "jobs"), store::readState, { null })
            val review = exporter.prepare(BatchSelectionState().append(listOf(photo)), emptySet(), ExportFormat.PNG, null, null) {}
            assertTrue(review.ready)
            assertEquals(2, review.rows.single().settings!!.exposureMode)
            assertNull(store.readState(photo.identity, isX3f = false).settings)
        } finally { root.deleteRecursively() }
    }

    @Test fun navigationSelectionAndSynchronizationAreIndependent() {
        val first = BatchTarget(PhotoIdentity("first"), File("first"), "same.jpg")
        val second = BatchTarget(PhotoIdentity("second"), File("second"), "same.jpg")
        val third = BatchTarget(PhotoIdentity("third"), File("third"), "other.jpg")
        var selection = BatchSelectionState().append(listOf(first, second, first, third))
        assertEquals(listOf("first", "second", "third"), selection.photos.map { it.id })
        selection = selection.select("third", false).beginEditing("second")
        assertEquals(1, selection.returnPosition)
        assertEquals("second", selection.currentID)
        assertEquals(listOf("second"), selection.synchronizationTargets("first").map { it.id })
        val sync = UUID.randomUUID()
        selection = selection.recordSynchronization(sync, true).returnToCollection()
        assertNull(selection.currentID)
        assertEquals(setOf("first", "second"), selection.selected)
        assertEquals(sync, selection.recordSynchronization(UUID.randomUUID(), false).lastSynchronization)
    }

    @Test fun reviewAndFreezeUseOwnCommittedRecordsAndKeepTaskOwnedInputs() {
        val root = Files.createTempDirectory("collection-freeze").toFile()
        try {
            val store = EditStore(File(root, "edits"))
            val photos = (0..2).map { i -> BatchTarget(PhotoIdentity("$i"), File(root, "$i.jpg").also { it.writeText("input $i") },
                "same.jpg", inputKind = PhotoInputKind.RASTER) }
            val selection = BatchSelectionState().append(photos)
            val look = File(root, "look.cube").also { it.writeText("original look") }
            photos.forEachIndexed { i, photo -> store.save(photo.identity, EditSettings(exposure = i.toFloat(), film = if (i == 1) "custom" else "neutral")) }
            val exporter = BatchSelectionExport(File(root, "jobs"), store::readState, { if (it.film == "custom") look else null })
            val draft: (String) -> Unit = { if (it == "1") error("Apply, discard or skip this draft") }
            val blocked = exporter.prepare(selection, emptySet(), ExportFormat.PNG, 1024, null, draft)
            assertFalse(blocked.ready)
            val skipped = exporter.prepare(selection, setOf("1"), ExportFormat.PNG, 1024, null, draft)
            assertTrue(skipped.ready)
            assertEquals(listOf("0", "2"), skipped.rows.map { it.target.id })
            assertEquals(3, selection.selected.size)
            assertFalse(exporter.prepare(selection, selection.selected, ExportFormat.PNG, null, null) {}.ready)
            val review = exporter.prepare(selection, emptySet(), ExportFormat.PNG, 1024, "output") {}
            store.save(photos[1].identity, EditSettings(exposure = 1.5f, film = "custom"))
            val frozenBeforeDiskChange = exporter.freeze(selection, review) {}
            assertEquals(1f, frozenBeforeDiskChange.settingsFor(frozenBeforeDiskChange.rows[1].target).exposure)
            val refreshed = exporter.prepare(selection, emptySet(), ExportFormat.PNG, 1024, "output") {}
            assertThrows(IllegalStateException::class.java) { exporter.freeze(selection.select("0", false), refreshed) {} }
            assertThrows(IllegalStateException::class.java) { exporter.freeze(selection, refreshed) { if (it == "2") error("new draft") } }
            look.writeText("changed")
            assertThrows(IllegalStateException::class.java) { exporter.freeze(selection, refreshed) {} }
            val finalReview = exporter.prepare(selection, emptySet(), ExportFormat.PNG, 1024, "output") {}
            val job = exporter.freeze(selection, finalReview) {}
            assertEquals(BatchSettingsMode.PER_TARGET_FROZEN, job.settingsMode)
            photos.forEach { it.sourceFile.delete() }; look.delete()
            store.save(photos[1].identity, EditSettings(exposure = 4f))
            val restored = BatchJournal(File(root, "jobs")).load(job.id)!!
            val exposures = mutableListOf<Float>()
            val result = BatchRunner.run(restored, render = { _, settings -> exposures += settings.exposure }, write = { _, _, _ -> })
            assertEquals(listOf(0f, 1.5f, 2f), exposures)
            assertTrue(result.rows.all { it.status == BatchRowStatus.SUCCESS })
            assertEquals(3, job.rows.map { it.outputName }.distinct().size)
        } finally { root.deleteRecursively() }
    }

    @Test fun collectionFreezeStoresOneContentAddressedCopyPerLook() {
        val root = Files.createTempDirectory("collection-look-dedupe").toFile()
        try {
            val store = EditStore(File(root, "edits"))
            val photos = (0..1).map { i -> BatchTarget(PhotoIdentity("$i"), File(root, "$i.jpg").also { it.writeText("input $i") },
                "same.jpg", inputKind = PhotoInputKind.RASTER) }
            val selection = BatchSelectionState().append(photos)
            val look = File(root, "shared.cube").also { it.writeText("shared look") }
            photos.forEach { store.save(it.identity, EditSettings(film = "custom")) }
            val exporter = BatchSelectionExport(File(root, "jobs"), store::readState, { if (it.film == "custom") look else null })
            val review = exporter.prepare(selection, emptySet(), ExportFormat.PNG, 1024, "output") {}
            val job = exporter.freeze(selection, review) {}
            val lookFiles = File(File(root, "jobs"), job.id).listFiles()!!.filter { it.extension == "cube" }
            assertEquals(1, lookFiles.size)
            assertEquals(1, job.rows.map { it.target.frozen!!.lookFile!!.path }.distinct().size)
            assertEquals(BatchFrozenSettings.checksum(look), lookFiles.first().nameWithoutExtension)
            assertEquals(look.readText(), lookFiles.first().readText())
        } finally { root.deleteRecursively() }
    }

    @Test fun missingOrChangedInputIsMarkedPerPhotoAndFailedFreezeLeavesNoJob() {
        val root = Files.createTempDirectory("collection-missing").toFile()
        try {
            val store = EditStore(File(root, "edits"))
            val input = File(root, "photo.jpg").also { it.writeText("input") }
            val target = BatchTarget(PhotoIdentity("photo"), input, "photo.jpg")
            val exporter = BatchSelectionExport(File(root, "jobs"), store::readState, { null })
            val selection = BatchSelectionState().append(listOf(target))
            val review = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, null, null) {}
            var validations = 0
            assertThrows(IllegalStateException::class.java) { exporter.freeze(selection, review) {
                validations++; if (validations > 1) error("late edit")
            } }
            assertTrue(File(root, "jobs").listFiles().orEmpty().isEmpty())
            input.delete()
            assertFalse(exporter.prepare(selection, emptySet(), ExportFormat.JPEG, null, null) {}.ready)
        } finally { root.deleteRecursively() }
    }

    @Test fun reviewExpiresWhenThisSessionChangesACommittedTarget() {
        val root = Files.createTempDirectory("collection-generation").toFile()
        try {
            val store = EditStore(File(root, "edits"))
            val input = File(root, "photo.jpg").also { it.writeText("input") }
            val target = BatchTarget(PhotoIdentity("photo"), input, "photo.jpg")
            val generations = mutableMapOf<PhotoIdentity, Long>()
            val exporter = BatchSelectionExport(File(root, "jobs"), store::readState, { null },
                editGeneration = { generations[it] ?: 0L })
            val selection = BatchSelectionState().append(listOf(target))
            val review = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, null, null) {}
            generations[target.identity] = 1L
            val error = assertThrows(AdjustmentOperationExpiredException::class.java) {
                exporter.freeze(selection, review) {}
            }
            assertEquals("This adjustment operation is no longer current.", error.message)
        } finally { root.deleteRecursively() }
    }

    @Test fun futureJournalCannotBeOverwrittenByAnOlderInMemoryJob() {
        val root = Files.createTempDirectory("future-collection").toFile()
        try {
            val job = BatchJob(BatchSourceSnapshot(PhotoIdentity("source"), File(root, "source.raw"), EditSettings()), emptyList())
            val journal = BatchJournal(root); journal.save(job)
            val file = File(root, "${job.id}.properties")
            val properties = java.util.Properties().also { file.inputStream().use(it::load) }
            properties.setProperty("journal.version", "999")
            file.outputStream().use { properties.store(it, null) }
            val bytes = file.readBytes()
            assertThrows(java.io.IOException::class.java) { journal.save(job) }
            assertArrayEquals(bytes, file.readBytes())
        } finally { root.deleteRecursively() }
    }

    @Test fun importFailuresKeepTheirOrderedRowsAndRetryDoesNotChangeSelection() {
        val missing = BatchTarget(PhotoIdentity("missing"), File("missing"), "same.raw")
        val good = BatchTarget(PhotoIdentity("good"), File("good"), "same.raw")
        val selection = BatchSelectionState().acceptImports(listOf(missing, good), mapOf("missing" to "permission denied"))
            .select("missing", false)
        assertEquals(listOf("missing", "good"), selection.photos.map { it.id })
        assertEquals("permission denied", selection.failures["missing"])
        val restored = selection.acceptImports(listOf(missing.copy(sourceFile = File("restored"))), emptyMap())
        assertTrue(restored.failures.isEmpty())
        assertEquals(setOf("good"), restored.selected)
        assertEquals(File("restored"), restored.photos.first().sourceFile)
    }

    @Test fun prepareCollectionReviewAwaitsInFlightEditBeforeReadingStore() = runBlocking {
        val root = Files.createTempDirectory("collection-flush-race").toFile()
        val releaseWrite = CountDownLatch(1)
        try {
            val store = EditStore(File(root, "edits"))
            val input = File(root, "photo.png").also { it.writeText("input") }
            val photo = BatchTarget(PhotoIdentity("photo"), input, "photo.png", inputKind = PhotoInputKind.RASTER)
            val selection = BatchSelectionState().append(listOf(photo))
            val exporter = BatchSelectionExport(File(root, "jobs"), store::readState, { null })
            val writeEntered = CountDownLatch(1)
            val committing = MutableStateFlow(true)
            val writer = launch(Dispatchers.IO) {
                writeEntered.countDown()
                assertTrue(releaseWrite.await(5, TimeUnit.SECONDS))
                store.save(photo.identity, EditSettings(exposure = .4f))
                committing.value = false
            }
            assertTrue(writeEntered.await(5, TimeUnit.SECONDS))
            val prepared = async(Dispatchers.Default) {
                prepareCollectionReview(
                    awaitPending = { committing.first { !it } },
                    captureActiveValidation = {
                        check(!committing.value) { "Validation captured before pending edit flushed" }
                        val active: (String) -> Unit = {}
                        active
                    },
                ) { validateActive ->
                    exporter.prepare(selection, emptySet(), ExportFormat.JPEG, null, null, validateActive)
                }
            }
            delay(50)
            assertFalse("Prepare must wait for the in-flight edit flush", prepared.isCompleted)
            releaseWrite.countDown()
            val review = withTimeout(5_000) { prepared.await() }
            writer.join()
            assertTrue(review.ready)
            assertEquals(.4f, review.rows.single().settings!!.exposure)
            val job = exporter.freeze(selection, review) {}
            assertEquals(.4f, job.rows.single().target.frozen!!.settings.exposure)
        } finally {
            releaseWrite.countDown()
            root.deleteRecursively()
        }
    }

    @Test fun freezeChecksTotalBatchSpaceBeforeCreatingJobFolder() {
        val root = Files.createTempDirectory("batch-freeze-space").toFile()
        try {
            val batchDir = object : File(root, "batch") {
                override fun getUsableSpace(): Long = 100L
            }.apply { mkdirs() }
            val source1 = File(root, "a.dng").apply { writeBytes(ByteArray(60) { 1 }) }
            val source2 = File(root, "b.dng").apply { writeBytes(ByteArray(60) { 2 }) }
            val t1 = BatchTarget(PhotoIdentity("a"), source1, "a.dng", inputKind = PhotoInputKind.RAW)
            val t2 = BatchTarget(PhotoIdentity("b"), source2, "b.dng", inputKind = PhotoInputKind.RAW)
            val selection = BatchSelectionState().append(listOf(t1, t2))
            val store = EditStore(File(root, "edits"))
            val exporter = BatchSelectionExport(
                directory = batchDir,
                readRecord = store::readState,
                resolveLook = { null },
            )
            val review = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, null, null) {}
            assertTrue(review.ready)

            val result = runCatching { exporter.freeze(selection, review) {} }
            assertTrue(result.exceptionOrNull() is com.rawlab.android.photo.WorkingCopyStorageFull)
            assertEquals("Total space preflight must fail before creating any batch job folder",
                emptyList<String>(), batchDir.list()?.toList().orEmpty())
        } finally { root.deleteRecursively() }
    }

    @Test fun freezeDetectsSourceModificationViaSinglePassChecksum() {
        val root = Files.createTempDirectory("batch-freeze-sha").toFile()
        try {
            val batchDir = File(root, "batch").apply { mkdirs() }
            val source = File(root, "a.dng").apply { writeBytes(ByteArray(64) { 7 }) }
            val target = BatchTarget(PhotoIdentity("a"), source, "a.dng", inputKind = PhotoInputKind.RAW)
            val selection = BatchSelectionState().append(listOf(target))
            val store = EditStore(File(root, "edits"))
            val exporter = BatchSelectionExport(
                directory = batchDir,
                readRecord = store::readState,
                resolveLook = { null },
            )
            val review = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, null, null) {}
            assertTrue(review.ready)

            source.writeBytes(ByteArray(64) { 9 })
            val result = runCatching { exporter.freeze(selection, review) {} }
            val error = result.exceptionOrNull()
            assertTrue(error is IllegalStateException && error.message == "Photo source changed")
            assertEquals("Failed freeze must discard partial job folder",
                emptyList<String>(), batchDir.list()?.toList().orEmpty())
        } finally { root.deleteRecursively() }
    }

    @Test fun batchOutputSharpeningPersistsInJournalAndDngForcesOff() {
        val root = Files.createTempDirectory("batch-sharpening").toFile()
        try {
            val batchDir = File(root, "batch").apply { mkdirs() }
            val source = File(root, "a.dng").apply { writeBytes(ByteArray(32) { 3 }) }
            val target = BatchTarget(PhotoIdentity("a"), source, "a.dng", inputKind = PhotoInputKind.RAW)
            val selection = BatchSelectionState().append(listOf(target))
            val store = EditStore(File(root, "edits"))
            val exporter = BatchSelectionExport(
                directory = batchDir,
                readRecord = store::readState,
                resolveLook = { null },
            )
            val jpegReview = exporter.prepare(
                selection, emptySet(), ExportFormat.JPEG, 2048, null, OutputSharpening.HIGH
            ) {}
            assertTrue(jpegReview.ready)
            assertEquals(OutputSharpening.HIGH, jpegReview.outputSharpening)
            val jpegJob = exporter.freeze(selection, jpegReview) {}
            assertEquals(OutputSharpening.HIGH, jpegJob.effectiveOutputSharpening)
            assertEquals(OutputSharpening.HIGH, jpegJob.outputSharpeningFor(jpegJob.targets.single()))

            val props = JournalCodec.snapshot(jpegJob, "gen-1")
            val decoded = JournalCodec.readSnapshot(jpegJob.id, props)
            assertEquals(OutputSharpening.HIGH, decoded.effectiveOutputSharpening)
            assertEquals(OutputSharpening.HIGH, decoded.outputSharpeningFor(decoded.targets.single()))

            val dngReview = exporter.prepare(
                selection, emptySet(), ExportFormat.DNG, 2048, "/out", OutputSharpening.STANDARD
            ) {}
            assertEquals(OutputSharpening.OFF, dngReview.outputSharpening)
            val dngJob = exporter.freeze(selection, dngReview) {}
            assertEquals(OutputSharpening.OFF, dngJob.effectiveOutputSharpening)
            assertEquals(OutputSharpening.OFF, dngJob.outputSharpeningFor(dngJob.targets.single()))
        } finally { root.deleteRecursively() }
    }

    @Test fun v5WhiteBoxRecipeFreezesAndRoundTripsJournalWithoutLutFileWhileV4RequiresLut() {
        val root = Files.createTempDirectory("batch-v5-recipe").toFile()
        try {
            val batchDir = File(root, "batch").apply { mkdirs() }
            val source = File(root, "a.dng").apply { writeBytes(ByteArray(32) { 7 }) }
            val target = BatchTarget(PhotoIdentity("a"), source, "a.dng", inputKind = PhotoInputKind.RAW)
            val selection = BatchSelectionState().append(listOf(target))
            val store = EditStore(File(root, "edits"))
            val recipe = MasterRecipe.decode(
                org.json.JSONObject(File("../../Shared/fixtures/master-recipe-v5.json").readText()),
            )
            val v5Settings = EditSettings().applyRecipe(recipe)
            store.save(target.identity, v5Settings)
            val exporter = BatchSelectionExport(
                directory = batchDir,
                readRecord = store::readState,
                resolveLook = { null },
            )
            val v5Review = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, 2048, null) {}
            assertTrue("v5 white-box recipe must not require a LUT file", v5Review.ready)
            assertNull(v5Review.rows.single().look)
            val v5Job = exporter.freeze(selection, v5Review) {}
            assertEquals(5, v5Job.rows.single().target.frozen!!.settings.masterRecipeSettingsVersion)
            val props = JournalCodec.snapshot(v5Job, "gen-v5")
            val decoded = JournalCodec.readSnapshot(v5Job.id, props)
            assertEquals(5, decoded.rows.single().target.frozen!!.settings.masterRecipeSettingsVersion)
            assertNull(decoded.rows.single().target.frozen!!.lookFile)

            // v4 recipe still requires a LUT file and fails prepare when resolveLook returns null.
            store.save(target.identity, v5Settings.copy(masterRecipeSettingsVersion = 4))
            val v4Review = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, 2048, null) {}
            assertFalse("v4 recipe must still fail when LUT is unavailable", v4Review.ready)
            assertEquals("Photo look is unavailable", v4Review.rows.single().error)
        } finally { root.deleteRecursively() }
    }

    @Test fun tiffPreflightRejectsHdrPhotosAndFreezesSdrCompressionAndColorSpace() {
        val root = Files.createTempDirectory("rawlab-selection-tiff").toFile()
        try {
            val batchDir = File(root, "batch").apply { mkdirs() }
            val sdrFile = File(root, "sdr.dng").apply { writeBytes(ByteArray(32) { 1 }) }
            val hdrFile = File(root, "hdr.dng").apply { writeBytes(ByteArray(32) { 2 }) }
            val sdrPhoto = BatchTarget(PhotoIdentity("sdr"), sdrFile, "sdr.dng", inputKind = PhotoInputKind.RAW)
            val hdrPhoto = BatchTarget(PhotoIdentity("hdr"), hdrFile, "hdr.dng", inputKind = PhotoInputKind.RAW, sourceIsHDR = true)
            val store = EditStore(File(root, "edits"))
            store.save(hdrPhoto.identity, EditSettings().withHDRMode(true, false, cameraRaw = true))

            val exporter = BatchSelectionExport(
                directory = batchDir,
                readRecord = store::readState,
                resolveLook = { null },
            )
            val mixedReview = exporter.prepare(
                selection = BatchSelectionState().append(listOf(sdrPhoto, hdrPhoto)),
                skipping = emptySet(),
                format = ExportFormat.TIFF,
                longEdge = 2048,
                destination = null,
                outputSharpening = OutputSharpening.OFF,
                tiffCompression = com.rawlab.android.format.TiffCompression.LZW,
                exportColorSpace = com.rawlab.android.format.ExportColorSpace.PROPHOTO_RGB,
            ) {}
            assertFalse(mixedReview.ready)
            assertNull(mixedReview.rows[0].error)
            assertEquals("16-bit TIFF export is not supported in HDR mode", mixedReview.rows[1].error)

            val sdrSelection = BatchSelectionState().append(listOf(sdrPhoto))
            val sdrReview = exporter.prepare(
                selection = sdrSelection,
                skipping = emptySet(),
                format = ExportFormat.TIFF,
                longEdge = 2048,
                destination = null,
                outputSharpening = OutputSharpening.OFF,
                tiffCompression = com.rawlab.android.format.TiffCompression.LZW,
                exportColorSpace = com.rawlab.android.format.ExportColorSpace.PROPHOTO_RGB,
            ) {}
            assertTrue(sdrReview.ready)
            val job = exporter.freeze(sdrSelection, sdrReview) {}
            val frozen = job.rows.single().target.frozen!!
            assertEquals(ExportFormat.TIFF, frozen.outputFormat)
            assertEquals(com.rawlab.android.format.TiffCompression.LZW, frozen.tiffCompression)
            assertEquals(com.rawlab.android.format.ExportColorSpace.PROPHOTO_RGB, frozen.exportColorSpace)
        } finally { root.deleteRecursively() }
    }

    @Test fun inputProfileValidationBlocksMissingOrTamperedDcpInPrepareAndFreezeToctou() {
        val root = Files.createTempDirectory("batch-input-profile").toFile()
        try {
            val batchDir = File(root, "batch").apply { mkdirs() }
            val profileDir = File(root, "CameraInputProfiles").apply { mkdirs() }
            val source = File(root, "a.dng").apply { writeBytes(ByteArray(32) { 7 }) }
            val target = BatchTarget(PhotoIdentity("a"), source, "a.dng", inputKind = PhotoInputKind.RAW)
            val selection = BatchSelectionState().append(listOf(target))
            val store = EditStore(File(root, "edits"))

            val payload = "synthetic-dcp-bytes".toByteArray()
            val digest = java.security.MessageDigest.getInstance("SHA-256")
                .digest(payload).joinToString("") { "%02x".format(it) }
            val dcpFile = File(profileDir, "$digest.dcp")
            val dcpProfile = CameraInputProfileSettings(
                source = CameraInputProfileSource.DCP_FILE,
                sha256 = digest,
                profileName = "Batch DCP",
            )
            store.save(target.identity, EditSettings(processing = ProcessingIdentity.V4, inputProfile = dcpProfile))

            val exporter = BatchSelectionExport(
                directory = batchDir,
                readRecord = store::readState,
                resolveLook = { null },
                validateInputProfile = { p ->
                    if (p.source == CameraInputProfileSource.DCP_FILE) {
                        com.rawlab.android.engine.CameraInputProfileStore.verifiedFile(p, profileDir)
                    }
                },
            )

            // Missing DCP blocks prepare
            val missingReview = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, 2048, null) {}
            assertFalse("Missing DCP must block batch prepare", missingReview.ready)
            assertNotNull(missingReview.rows.single().error)

            // Valid DCP passes prepare
            dcpFile.writeBytes(payload)
            val validReview = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, 2048, null) {}
            assertTrue("Valid DCP must pass batch prepare", validReview.ready)

            // Tampering between prepare and freeze fails TOCTOU check in freeze
            dcpFile.appendBytes(byteArrayOf(1))
            assertThrows(IllegalStateException::class.java) {
                exporter.freeze(selection, validReview) {}
            }

            // DNG embedded profile does not require external file
            val dngProfile = CameraInputProfileSettings(
                source = CameraInputProfileSource.DNG_EMBEDDED,
                dngProfileIndex = 0,
            )
            store.save(target.identity, EditSettings(processing = ProcessingIdentity.V4, inputProfile = dngProfile))
            val dngReview = exporter.prepare(selection, emptySet(), ExportFormat.JPEG, 2048, null) {}
            assertTrue("DNG embedded profile must pass batch prepare", dngReview.ready)

            // BatchSourceSnapshot.settingsFor strips inputProfile on RASTER and X3F targets
            val uniform = EditSettings(processing = ProcessingIdentity.V4, inputProfile = dcpProfile)
            val snapshot = BatchSourceSnapshot(
                identity = target.identity,
                sourceFile = source,
                settings = uniform,
                inputKind = PhotoInputKind.RAW,
            )
            val rasterTarget = BatchTarget(PhotoIdentity("r"), File(root, "r.jpg"), "r.jpg", inputKind = PhotoInputKind.RASTER)
            val x3fTarget = BatchTarget(PhotoIdentity("x"), File(root, "x.x3f"), "x.x3f", inputKind = PhotoInputKind.RAW)
            assertEquals(dcpProfile, snapshot.settingsFor(target) { X3fMode.LEGACY }.inputProfile)
            assertNull(snapshot.settingsFor(rasterTarget) { X3fMode.LEGACY }.inputProfile)
            assertNull(snapshot.settingsFor(x3fTarget) { X3fMode.LEGACY }.inputProfile)
        } finally { root.deleteRecursively() }
    }

}
