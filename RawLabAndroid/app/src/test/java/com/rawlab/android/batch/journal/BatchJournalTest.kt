package com.rawlab.android.batch.journal

import com.rawlab.android.batch.*
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoIdentity
import java.io.File
import java.io.FileOutputStream
import java.util.Properties
import org.junit.Assert.*
import org.junit.Assume.assumeTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder

class BatchJournalTest {
    @get:Rule val temporary = TemporaryFolder()
    private val root get() = temporary.root
    private fun job(count: Int = 2) = BatchJob(
        BatchSourceSnapshot(PhotoIdentity("source"), File("/source.jpg"), EditSettings(exposure = .75f),
            lookFile = File("/look.cube"), inputKind = PhotoInputKind.RASTER),
        (0 until count).map { BatchTarget(PhotoIdentity("target-$it"), File("/$it.raw"), "$it.raw", "content://input/$it") },
        id = "fixture", outputFormat = ExportFormat.DNG, outputLongEdge = 3000, destination = "content://tree/output")
    private fun log() = File(root, "fixture.rows")

    @Test fun snapshotAndRowLogRoundTripMetadataAndLastRowChange() {
        val journal = BatchJournal(root)
        val original = job()
        journal.save(original)
        val snapshot = File(root, "fixture.properties").readBytes()
        val first = original.withRows(original.rows.mapIndexed { i, row ->
            if (i == 1) row.copy(status = BatchRowStatus.PUBLISHING, outputName = "custom.dng", outputUri = "content://output/1") else row
        })
        journal.recordRow(first, 1)
        val latest = first.withRows(first.rows.mapIndexed { i, row -> if (i == 1) row.copy(outputReady = true) else row })
        journal.recordRow(latest, 1)
        assertArrayEquals(snapshot, File(root, "fixture.properties").readBytes())
        val recovered = BatchJournal(root).load(original.id)!!
        assertEquals(latest.copy(rows = latest.rows.map { if (it.status == BatchRowStatus.PUBLISHING) it.copy(status = BatchRowStatus.NEEDS_CONFIRMATION) else it }), recovered)
        val logBytes = log().readBytes()
        assertEquals(recovered, BatchJournal(root).load(original.id))
        assertArrayEquals(logBytes, log().readBytes())
    }

    @Test fun everyTornTrailingRecordKeepsEarlierDurableRow() {
        val journal = BatchJournal(root)
        val original = job()
        journal.save(original)
        val durable = original.withRows(original.rows.mapIndexed { i, row -> if (i == 0) row.copy(status = BatchRowStatus.SUCCESS) else row })
        journal.recordRow(durable, 0)
        val boundary = log().length().toInt()
        val last = durable.withRows(durable.rows.mapIndexed { i, row -> if (i == 1) row.copy(status = BatchRowStatus.SUCCESS) else row })
        journal.recordRow(last, 1)
        val complete = log().readBytes()
        val snapshot = File(root, "fixture.properties").readBytes()
        for (end in boundary until complete.size) {
            File(root, "fixture.properties").writeBytes(snapshot)
            log().writeBytes(complete.copyOf(end))
            assertEquals("truncated at $end", durable, BatchJournal(root).load(original.id))
        }
    }

    @Test fun garbageOrCorruptRecordStopsReplayBeforeLaterRecords() {
        val journal = BatchJournal(root)
        val original = job()
        journal.save(original)
        val snapshot = File(root, "fixture.properties").readBytes()
        val header = log().readBytes()
        val updated = original.withRows(original.rows.map { it.copy(status = BatchRowStatus.SUCCESS) })
        journal.recordRow(updated, 0)
        val valid = log().readBytes().drop(header.size).toByteArray()
        for (garbage in listOf(byteArrayOf(1, 2, 3), byteArrayOf(127, -1, -1, -1), valid.copyOf().also { it[it.lastIndex] = (it.last() + 1).toByte() })) {
            File(root, "fixture.properties").writeBytes(snapshot)
            log().writeBytes(header + garbage + valid)
            assertEquals(original, BatchJournal(root).load(original.id))
        }
    }

    @Test fun newerSnapshotNeverReplaysOldGenerationEvenIfLogResetWasInterrupted() {
        val journal = BatchJournal(root)
        val original = job()
        journal.save(original)
        journal.recordRow(original.withRows(original.rows.map { it.copy(status = BatchRowStatus.SUCCESS) }), 0)
        val staleLog = log().readBytes()
        val newer = original.withRows(original.rows.map { it.copy(status = BatchRowStatus.CANCELLED) }, "cancelled")
        journal.save(newer)
        val snapshot = File(root, "fixture.properties").readBytes()
        log().writeBytes(staleLog)
        repeat(2) {
            assertEquals(newer, BatchJournal(root).load(original.id))
            assertArrayEquals(snapshot, File(root, "fixture.properties").readBytes())
            assertArrayEquals(staleLog, log().readBytes())
        }
        log().delete()
        assertEquals(newer, BatchJournal(root).load(original.id))
    }

    @Test fun v2EncoderFixtureKeepsFormatsSettingsAndRecoveryMapping() {
        for (format in ExportFormat.entries) {
            val original = job(7).copy(outputFormat = format).let { base -> base.withRows(base.rows.mapIndexed { i, row ->
                row.copy(status = BatchRowStatus.entries[i], error = "error-$i", outputUri = "content://output/$i", outputReady = i % 2 == 0)
            }, "global failure") }
            writeV2Fixture(root, original)
            val recovered = BatchJournal(root).load(original.id)!!
            assertEquals(original.copy(rows = original.rows.map {
                it.copy(status = when (it.status) {
                    BatchRowStatus.PROCESSING -> BatchRowStatus.PENDING
                    BatchRowStatus.PUBLISHING -> BatchRowStatus.NEEDS_CONFIRMATION
                    else -> it.status
                })
            }), recovered)
            assertEquals(recovered, BatchJournal(root).load(original.id))
        }
    }

    @Test fun rowReplayAppliesRecoveryOnlyAfterAllRecords() {
        val journal = BatchJournal(root)
        val original = job(7)
        journal.save(original)
        var current = original
        BatchRowStatus.entries.forEachIndexed { i, status ->
            current = current.withRows(current.rows.mapIndexed { j, row -> if (i == j) row.copy(status = status) else row })
            journal.recordRow(current, i)
        }
        assertEquals(listOf(BatchRowStatus.PENDING, BatchRowStatus.PENDING, BatchRowStatus.NEEDS_CONFIRMATION,
            BatchRowStatus.NEEDS_CONFIRMATION, BatchRowStatus.SUCCESS, BatchRowStatus.FAILED, BatchRowStatus.CANCELLED),
            BatchJournal(root).load(original.id)!!.rows.map { it.status })
    }

    @Test fun discardRemovesSnapshotLogAndFrozenInputs() {
        val journal = BatchJournal(root)
        journal.save(job())
        File(root, "fixture/inputs").mkdirs()
        journal.discard("fixture")
        assertFalse(journal.contains("fixture"))
        assertTrue(root.listFiles()!!.isEmpty())
    }

    @Test fun loadAndPendingLeaveSnapshotAndLogBytesUntouched() {
        val writer = BatchJournal(root)
        val original = job()
        writer.save(original)
        val current = original.withRows(listOf(
            original.rows[0].copy(status = BatchRowStatus.PROCESSING),
            original.rows[1].copy(status = BatchRowStatus.PUBLISHING, outputUri = "content://output/1", outputReady = true)))
        writer.recordRow(current, 0)
        writer.recordRow(current, 1)
        log().appendBytes(byteArrayOf(1, 2, 3))
        val snapshot = File(root, "fixture.properties").readBytes()
        val logBytes = log().readBytes()
        val reader = BatchJournal(root)
        repeat(2) {
            val recovered = reader.load(original.id)!!
            assertEquals(listOf(BatchRowStatus.PENDING, BatchRowStatus.NEEDS_CONFIRMATION), recovered.rows.map { it.status })
            assertEquals("content://output/1", recovered.rows[1].outputUri)
            assertTrue(recovered.rows[1].outputReady)
            assertArrayEquals(snapshot, File(root, "fixture.properties").readBytes())
            assertArrayEquals(logBytes, log().readBytes())
            assertEquals(listOf(original.id), reader.pending())
            assertArrayEquals(snapshot, File(root, "fixture.properties").readBytes())
            assertArrayEquals(logBytes, log().readBytes())
        }
    }

    @Test fun anotherReaderDoesNotInterruptWritersPublicationCheckpoints() {
        val writer = BatchJournal(root)
        val original = job(3)
        writer.save(original)
        val snapshot = File(root, "fixture.properties").readBytes()
        val reader = BatchJournal(root)
        var current = original
        repeat(2) { index ->
            current = current.withRows(current.rows.mapIndexed { i, row ->
                if (i == index) row.copy(status = BatchRowStatus.PUBLISHING, outputUri = "content://output/$index") else row
            })
            writer.recordRow(current, index)
            val durablePrefix = log().readBytes()
            assertEquals(BatchRowStatus.NEEDS_CONFIRMATION, reader.load(original.id)!!.rows[index].status)
            current = current.withRows(current.rows.mapIndexed { i, row -> if (i == index) row.copy(outputReady = true) else row })
            writer.recordRow(current, index)
            current = current.withRows(current.rows.mapIndexed { i, row -> if (i == index) row.copy(status = BatchRowStatus.SUCCESS) else row })
            writer.recordRow(current, index)
            assertArrayEquals("Reading must not force the writer to replace its snapshot", snapshot, File(root, "fixture.properties").readBytes())
            val appended = log().readBytes()
            assertTrue(appended.size > durablePrefix.size)
            assertArrayEquals(durablePrefix, appended.copyOf(durablePrefix.size))
        }
        val recovered = BatchJournal(root).load(original.id)!!
        assertEquals(current, recovered)
        assertEquals(listOf(BatchRowStatus.SUCCESS, BatchRowStatus.SUCCESS, BatchRowStatus.PENDING), recovered.rows.map { it.status })
        assertEquals(listOf("content://output/0", "content://output/1", null), recovered.rows.map { it.outputUri })
        assertEquals(listOf(true, true, false), recovered.rows.map { it.outputReady })
    }

    @Test fun resumingV2JournalCompactsAtRunStartBeforeRendering() {
        val original = job().let { base -> base.withRows(listOf(
            base.rows[0].copy(status = BatchRowStatus.SUCCESS, outputUri = "content://output/0", outputReady = true),
            base.rows[1].copy(status = BatchRowStatus.CANCELLED))) }
        writeV2Fixture(root, original)
        val snapshotFile = File(root, "fixture.properties")
        val v2Snapshot = snapshotFile.readBytes()
        val loaded = BatchJournal(root).load(original.id)!!
        assertArrayEquals(v2Snapshot, snapshotFile.readBytes())
        assertFalse(log().exists())
        var initialSnapshot: ByteArray? = null
        var initialLogLength = 0L
        val resumed = BatchRunner.run(loaded, { target, _ ->
            assertEquals("target-1", target.id)
            assertNotNull("Run-start checkpoint must precede rendering", initialSnapshot)
            Unit
        }, { _, _, _ -> }, journal = BatchJournal(root), didUpdate = {
            if (initialSnapshot == null) {
                val properties = Properties().also { values -> snapshotFile.inputStream().use(values::load) }
                assertEquals("4", properties.getProperty("journal.version"))
                assertFalse(properties.getProperty("journal.generation").isNullOrEmpty())
                assertEquals("CANCELLED", properties.getProperty("row.1.status"))
                initialSnapshot = snapshotFile.readBytes()
                initialLogLength = log().length()
                assertTrue(initialLogLength > 0)
            }
        })
        assertEquals(listOf(BatchRowStatus.SUCCESS, BatchRowStatus.SUCCESS), resumed.rows.map { it.status })
        assertArrayEquals(initialSnapshot, snapshotFile.readBytes())
        assertTrue(log().length() > initialLogLength)
        assertEquals(resumed, BatchJournal(root).load(original.id))
    }

    @Test fun runnerPersistsUriBeforePublishingAndKeepsCancelAndGlobalFailureSnapshots() {
        val original = job()
        val journal = BatchJournal(root)
        var rendered = 0
        val cancelled = BatchRunner.run(original, { _, _ -> rendered++; Unit }, { _, _, _ -> }, journal = journal,
            shouldCancel = { rendered == 1 },
            publish = { _, _, _, checkpoint ->
                checkpoint("content://output/first")
                val persisted = BatchJournal(root).load(original.id)!!.rows.first()
                assertEquals(BatchRowStatus.NEEDS_CONFIRMATION, persisted.status)
                assertEquals("content://output/first", persisted.outputUri)
                assertFalse(persisted.outputReady)
            })
        assertEquals(listOf(BatchRowStatus.SUCCESS, BatchRowStatus.CANCELLED), cancelled.rows.map { it.status })
        assertEquals(cancelled, BatchJournal(root).load(original.id))
        val failed = BatchRunner.run(original, { target, _ ->
            if (target.id == "target-1") throw com.rawlab.android.photo.BatchGlobalFailure("disk full")
            Unit
        }, { _, _, _ -> }, journal = journal)
        assertEquals("disk full", failed.globalError)
        assertEquals(listOf(BatchRowStatus.SUCCESS, BatchRowStatus.FAILED), failed.rows.map { it.status })
        assertEquals(failed, BatchJournal(root).load(original.id))
    }

    @Test fun corruptEntryIsIsolatedAndDoesNotBlockPendingOrSubsequentSave() {
        val journal = BatchJournal(root)
        val validJob = job().copy(id = "valid-job")
        journal.save(validJob)

        val corruptFile = File(root, "corrupt-job.properties")
        corruptFile.writeText("journal.version=bad\nincomplete-data")
        val corruptRows = File(root, "corrupt-job.rows")
        corruptRows.writeBytes(byteArrayOf(0, 1, 2, 3))

        val pendingJobs = journal.pending()
        assertEquals(listOf("valid-job"), pendingJobs)
        assertFalse("Corrupt properties file must be quarantined from its active path", corruptFile.exists())
        assertFalse("Corrupt rows log must be quarantined from its active path", corruptRows.exists())
        val quarantined = root.listFiles()?.filter { it.name.startsWith("corrupt-job.properties.corrupt-") }.orEmpty()
        assertEquals("Quarantined corrupt properties file must exist", 1, quarantined.size)
        val quarantinedRows = root.listFiles()?.filter { it.name.startsWith("corrupt-job.rows.corrupt-") }.orEmpty()
        assertEquals("Quarantined corrupt rows log must exist", 1, quarantinedRows.size)
        assertTrue("Quarantine must expose the moved names for callers and diagnostics",
            journal.lastQuarantinedPaths.any { it.startsWith("corrupt-job.properties.corrupt-") } &&
                journal.lastQuarantinedPaths.any { it.startsWith("corrupt-job.rows.corrupt-") })

        val anotherJob = job().copy(id = "another-job")
        journal.save(anotherJob)
        assertEquals(setOf("valid-job", "another-job"), journal.pending().toSet())
    }

    @Test fun saveWithSameIdQuarantinesCorruptJournalAndRowsWithoutPendingScan() {
        val journal = BatchJournal(root)
        val corruptID = "same-id-job"
        val corruptFile = File(root, "$corruptID.properties")
        corruptFile.writeText("journal.version=bad\nrow.count=x{")
        val corruptRows = File(root, "$corruptID.rows")
        corruptRows.writeBytes(byteArrayOf(9, 8, 7))

        // No pending() scan first: save() must isolate the corrupt same-ID journal via load(id:).
        val job = job().copy(id = corruptID)
        journal.save(job)

        // save() rewrites the same paths with valid data; the old corrupt bytes must live on only in the isolates.
        val movedProperties = root.listFiles()?.filter { it.name.startsWith("$corruptID.properties.corrupt-") }.orEmpty()
        val movedRows = root.listFiles()?.filter { it.name.startsWith("$corruptID.rows.corrupt-") }.orEmpty()
        assertEquals("save must isolate the corrupt properties file", 1, movedProperties.size)
        assertEquals("save must isolate the corrupt rows log", 1, movedRows.size)
        assertTrue("Isolated properties must keep the corrupt bytes", movedProperties[0].readText().contains("row.count=x{"))
        assertTrue("save must expose isolated names through lastQuarantinedPaths",
            journal.lastQuarantinedPaths.any { it.startsWith("$corruptID.properties.corrupt-") } &&
                journal.lastQuarantinedPaths.any { it.startsWith("$corruptID.rows.corrupt-") })
        assertEquals(listOf(corruptID), journal.pending())
        assertEquals(job, journal.load(corruptID))
    }

    @Test fun futureTopJournalVersionRefusesQuarantineAndOverwrite() {
        val journal = BatchJournal(root)
        val id = "future-top"
        val record = File(root, "$id.properties")
        record.writeText("journal.version=${JournalCodec.VERSION + 5}\nrow.count=0\n")

        var thrown = false
        try { journal.pending() } catch (error: Exception) {
            assertTrue("Future-version load must fail as a hard error", error is java.io.IOException)
            thrown = true
        }
        assertTrue("pending must refuse to quarantine a future-version journal", thrown)
        assertTrue("Future-version journal must stay on its active path", record.exists())
        assertTrue(root.listFiles()?.none { it.name.contains(".corrupt-") } ?: true)

        var saveThrown = false
        try { journal.save(job().copy(id = id)) } catch (_: Exception) { saveThrown = true }
        assertTrue("save must refuse to overwrite a future-version journal", saveThrown)
        assertTrue("Rejected save must leave the future journal untouched", record.exists())
    }

    @Test fun futureFrozenVersionRefusesQuarantine() {
        val frozenRoot = temporary.newFolder("frozen-case")
        val journal = BatchJournal(frozenRoot)
        val id = "future-frozen"
        val frozenJob = BatchJob(
            BatchSourceSnapshot(PhotoIdentity("source"), File("/source.jpg"), EditSettings(exposure = .75f),
                lookFile = File("/look.cube"), inputKind = PhotoInputKind.RASTER),
            (0 until 2).map { BatchTarget(PhotoIdentity("target-$it"), File("/$it.raw"), "$it.raw", "content://input/$it",
                frozen = BatchFrozenSettings(ordinal = it, settings = EditSettings(), inputSHA256 = "a".repeat(64),
                    outputFormat = ExportFormat.DNG, longEdge = 3000)) },
            id = id, outputFormat = ExportFormat.DNG, outputLongEdge = 3000,
            destination = "content://tree/output", settingsMode = BatchSettingsMode.PER_TARGET_FROZEN)
        journal.save(frozenJob)

        // A future frozen entry version is a recognizable-but-newer record, not corruption.
        val record = File(frozenRoot, "$id.properties")
        val properties = Properties().also { record.inputStream().use(it::load) }
        properties.setProperty("row.0.frozen.version", "2")
        record.outputStream().use { properties.store(it, null) }

        var thrown = false
        try { journal.pending() } catch (_: Exception) { thrown = true }
        assertTrue("pending must refuse to quarantine a future frozen entry version", thrown)
        assertTrue("Future frozen journal must stay on its active path", record.exists())
        assertTrue(frozenRoot.listFiles()?.none { it.name.contains(".corrupt-") } ?: true)

        var saveThrown = false
        try { journal.save(frozenJob) } catch (_: Exception) { saveThrown = true }
        assertTrue("save must refuse to overwrite a future frozen version record", saveThrown)
    }

    @Test fun futureProcessingVersionInSettingsRefusesQuarantine() {
        val settingsRoot = temporary.newFolder("processing-case")
        val journal = BatchJournal(settingsRoot)
        val id = "future-processing"
        val validJob = job().copy(id = id)
        journal.save(validJob)

        // Bump only the processed-image version inside source.settings to a future value.
        val record = File(settingsRoot, "$id.properties")
        val properties = Properties().also { record.inputStream().use(it::load) }
        val settings = properties.getProperty("source.settings")
        assertTrue("Fixture must carry a processing identity version", settings.contains("\"version\":3"))
        properties.setProperty("source.settings", settings.replace("\"version\":3", "\"version\":9"))
        record.outputStream().use { properties.store(it, null) }

        var thrown = false
        try { journal.pending() } catch (_: Exception) { thrown = true }
        assertTrue("pending must refuse to quarantine a future processing version", thrown)
        assertTrue("Journal with a future processing version must stay on its active path", record.exists())
        assertTrue(settingsRoot.listFiles()?.none { it.name.contains(".corrupt-") } ?: true)
    }

    @Test fun hdrV9ProcessingVersionIsAcceptedWhileV11RefusesQuarantine() {
        val hdrRoot = temporary.newFolder("hdr-v9-case")
        val journal = BatchJournal(hdrRoot)
        val v9Curve = com.rawlab.android.settings.ToneCurveSettings(
            mode = com.rawlab.android.settings.ToneCurveMode.CUSTOM,
            points = listOf(com.rawlab.android.settings.ToneCurvePoint(0.0, 0.1), com.rawlab.android.settings.ToneCurvePoint(1.0, 0.9)),
            applyToLuminosity = true,
        )
        val v9Hdr = com.rawlab.android.settings.HDRSettings().withTone(com.rawlab.android.settings.HDRToneSettings(curve = v9Curve))
        val validJob = job(1).let { base ->
            base.copy(
                id = "hdr-v9",
                source = base.source.copy(settings = EditSettings(hdr = v9Hdr)),
            )
        }
        journal.save(validJob)
        assertEquals(validJob, journal.load("hdr-v9"))

        val record = File(hdrRoot, "hdr-v9.properties")
        val properties = Properties().also { record.inputStream().use(it::load) }
        val settings = properties.getProperty("source.settings")
        assertTrue(settings.contains("\"hdr_processing_version\":9"))
        properties.setProperty("source.settings", settings.replace("\"hdr_processing_version\":9", "\"hdr_processing_version\":11"))
        record.outputStream().use { properties.store(it, null) }

        var thrown = false
        try { journal.pending() } catch (_: Exception) { thrown = true }
        assertTrue("HDR processing version 11 must be refused as future without quarantine", thrown)
        assertTrue(record.exists())
        assertTrue(hdrRoot.listFiles()?.none { it.name.contains(".corrupt-") } ?: true)
    }

    @Test fun quarantineRenameFailurePropagatesInsteadOfSilentOverwrite() {
        val journal = BatchJournal(root)
        val id = "locked-corrupt"
        val record = File(root, "$id.properties")
        record.writeText("journal.version=bad\n{broken")
        File(root, "write-probe").writeText("probe")
        root.setWritable(false)
        try {
            assumeTrue("filesystem must enforce directory write permission for this anchor",
                !File(root, "write-probe").renameTo(File(root, "write-probe-moved")))
            var thrown = false
            try { journal.pending() } catch (error: Exception) {
                thrown = error is java.io.IOException
            }
            assertTrue("pending must report a failed quarantine rename instead of swallowing it", thrown)
            assertTrue("Un-renameable corrupt record must remain for manual recovery", record.exists())
        } finally {
            root.setWritable(true)
        }
    }

    // 「读不了」≠「坏了」：读 I/O 失败必须原样上抛，好文件不隔离、未来日志不被覆盖（对齐 Mac readJob）。

    @Test fun unreadableHealthyJournalPropagatesFromPendingWithoutQuarantine() {
        val unreadableRoot = temporary.newFolder("unreadable-pending")
        val journal = BatchJournal(unreadableRoot)
        val id = "healthy-unreadable"
        journal.save(job().copy(id = id))
        val record = File(unreadableRoot, "$id.properties")
        assumeTrue("filesystem must enforce file read permission for this anchor", record.setReadable(false))
        try {
            var thrown = false
            try { journal.pending() } catch (error: Exception) { thrown = error is java.io.IOException }
            assertTrue("pending must surface an unreadable healthy journal instead of quarantining it", thrown)
            assertTrue("Unreadable snapshot must stay on its active path", record.exists())
            assertTrue("Unreadable rows log must stay on its active path", File(unreadableRoot, "$id.rows").exists())
            assertTrue("A read failure must not quarantine anything",
                unreadableRoot.listFiles()?.none { it.name.contains(".corrupt-") } ?: true)
        } finally {
            record.setReadable(true)
        }
    }

    @Test fun unreadableFutureJournalSaveRefusesQuarantineAndOverwrite() {
        val unreadableRoot = temporary.newFolder("unreadable-future")
        val journal = BatchJournal(unreadableRoot)
        val id = "future-unreadable"
        journal.save(job().copy(id = id))
        val record = File(unreadableRoot, "$id.properties")
        record.writeText(record.readText().replace("journal.version=${JournalCodec.VERSION}", "journal.version=${JournalCodec.VERSION + 5}"))
        assumeTrue("filesystem must enforce file read permission for this anchor", record.setReadable(false))
        try {
            var thrown = false
            try { journal.save(job().copy(id = id)) } catch (error: Exception) { thrown = error is java.io.IOException }
            assertTrue("save must refuse to overwrite an unreadable future-version journal", thrown)
            assertTrue("An unreadable future journal must not be quarantined away",
                unreadableRoot.listFiles()?.none { it.name.contains(".corrupt-") } ?: true)
            record.setReadable(true)
            assertTrue("Refused save must leave the future version bytes in place",
                record.readText().contains("journal.version=${JournalCodec.VERSION + 5}"))
        } finally {
            record.setReadable(true)
        }
    }

    @Test fun unreadableRowsLogPropagatesWithoutQuarantine() {
        val unreadableRoot = temporary.newFolder("unreadable-rows")
        val journal = BatchJournal(unreadableRoot)
        val id = "rows-unreadable"
        journal.save(job().copy(id = id))
        val rows = File(unreadableRoot, "$id.rows")
        assumeTrue("filesystem must enforce file read permission for this anchor", rows.setReadable(false))
        try {
            var thrown = false
            try { journal.pending() } catch (error: Exception) { thrown = error is java.io.IOException }
            assertTrue("pending must surface an unreadable rows log instead of quarantining the healthy journal", thrown)
            assertTrue("Healthy snapshot must stay on its active path", File(unreadableRoot, "$id.properties").exists())
            assertTrue("Unreadable rows log must stay on its active path", rows.exists())
            assertTrue("An unreadable rows log must not quarantine the whole journal",
                unreadableRoot.listFiles()?.none { it.name.contains(".corrupt-") } ?: true)
        } finally {
            rows.setReadable(true)
        }
    }

    @Test fun batchRunnerReusesLogStreamAndSyncsAtMostTwicePerPhoto() {
        val count = 3
        val original = job(count)
        var openCount = 0
        var syncCount = 0
        val streams = mutableListOf<FileOutputStream>()
        val journal = BatchJournal(
            directory = root,
            openLogOutputStream = { file, append ->
                openCount++
                object : FileOutputStream(file, append) {}.also { streams += it }
            },
            syncOutputStream = { stream ->
                assertTrue("Log stream must be a FileOutputStream", stream is FileOutputStream)
                syncCount++
            },
        )
        var updates = 0
        var syncsAtFirstRender = -1
        var syncsRightAfterFirstUri = -1
        val result = BatchRunner.run(
            original,
            render = { target, _ ->
                if (target.id == "target-0") syncsAtFirstRender = syncCount
            },
            write = { _, _, _ -> },
            journal = journal,
            didUpdate = { updates++ },
            publish = { _, _, target, checkpoint ->
                checkpoint("content://output/${target.id}")
                if (target.id == "target-0") syncsRightAfterFirstUri = syncCount
            },
            stage3Concurrency = 1,
        )
        assertEquals(5 * count + 1, updates)
        assertEquals(1, openCount)
        assertEquals(0, syncsAtFirstRender)
        assertEquals(1, syncsRightAfterFirstUri)
        assertTrue("Expected at most 2 syncs per photo (<= ${2 * count}), got $syncCount", syncCount <= 2 * count)
        assertEquals(2 * count, syncCount)
        assertEquals(result, BatchJournal(root).load(original.id))
    }

    @Test fun futureStructuredSettingsV4RefusesQuarantineWhileV2AndV3LoadCleanly() {
        val upgradeRoot = temporary.newFolder("v2-v3-v4-settings")
        val journal = BatchJournal(upgradeRoot)

        // 1. Legacy v2: JSON source.settings loads and upgrades into canonical EditSettings.
        val canonical = EditSettings(exposure = .5f, highlights = .35f, contrast = 1.25f, saturation = 0.8f)
        val v2Job = job().copy(
            id = "legacy-v2-job",
            source = job().source.copy(settings = canonical),
        )
        journal.save(v2Job)
        val v2File = File(upgradeRoot, "legacy-v2-job.properties")
        val v2Props = Properties().also { v2File.inputStream().use(it::load) }
        val v3Settings = v2Props.getProperty("source.settings")
        assertTrue(v3Settings.startsWith("v3:"))
        val v2Root = org.json.JSONObject(v3Settings.removePrefix("v3:")).put("version", 2)
        v2Root.getJSONObject("settings")
            .put("contrast", 0.25)
            .put("saturation", -0.2)
            .put("highlights", -0.35)
        v2Props.setProperty("source.settings", "v2:$v2Root")
        v2File.outputStream().use { v2Props.store(it, null) }

        val loadedV2 = journal.load("legacy-v2-job")!!
        assertEquals(0.35f, loadedV2.source.settings.highlights, 1e-6f)
        assertEquals(1.25f, loadedV2.source.settings.contrast, 1e-6f)
        assertEquals(0.8f, loadedV2.source.settings.saturation, 1e-6f)

        // 2. Future v4: prefix or inner "version": 4 in source.settings refuses quarantine & overwrite.
        for ((suffix, mutator) in listOf(
            "prefix" to { raw: String -> raw.replaceFirst("v3:", "v4:").replace("\"version\":3", "\"version\":4") },
            "inner" to { raw: String -> raw.replace("\"version\":3", "\"version\":4") },
            "opaque" to { _: String -> "v4:opaque-future-format" },
        )) {
            val id = "future-v4-$suffix"
            val futureJob = job().copy(id = id)
            journal.save(futureJob)
            val record = File(upgradeRoot, "$id.properties")
            val props = Properties().also { record.inputStream().use(it::load) }
            props.setProperty("source.settings", mutator(props.getProperty("source.settings")))
            record.outputStream().use { props.store(it, null) }
            val originalBytes = record.readBytes()

            assertThrows(Exception::class.java) { journal.pending() }
            assertTrue("Future v4 journal ($suffix) must remain in place", record.exists())
            assertArrayEquals(originalBytes, record.readBytes())
            assertTrue(upgradeRoot.listFiles()?.none { it.name.contains(".corrupt-") } ?: true)
            assertThrows(Exception::class.java) { journal.save(futureJob) }
            assertArrayEquals(originalBytes, record.readBytes())
            journal.discard(id)
        }
    }

    @Test
    fun tiffCompressionAndExportColorSpaceRoundTripThroughJournalCodec() {
        val job = BatchJob(
            source = BatchSourceSnapshot(PhotoIdentity("src"), File(root, "src.arw"), EditSettings()),
            targets = listOf(BatchTarget(PhotoIdentity("tgt"), File(root, "tgt.arw"), "tgt.arw")),
            outputFormat = ExportFormat.TIFF,
            tiffCompression = com.rawlab.android.format.TiffCompression.LZW,
            exportColorSpace = com.rawlab.android.format.ExportColorSpace.ADOBE_RGB,
        )
        val props = JournalCodec.snapshot(job, "gen-1")
        assertEquals("tiff", props.getProperty("output.format"))
        assertEquals("lzw", props.getProperty("output.tiffCompression"))
        assertEquals("adobe_rgb", props.getProperty("output.colorSpace"))

        val decoded = JournalCodec.readSnapshot(job.id, props)
        assertEquals(ExportFormat.TIFF, decoded.outputFormat)
        assertEquals(com.rawlab.android.format.TiffCompression.LZW, decoded.tiffCompression)
        assertEquals(com.rawlab.android.format.ExportColorSpace.ADOBE_RGB, decoded.exportColorSpace)

        val dngJob = job.copy(
            outputFormat = ExportFormat.DNG,
            exportColorSpace = com.rawlab.android.format.ExportColorSpace.PROPHOTO_RGB,
        )
        val dngDecoded = JournalCodec.readSnapshot(dngJob.id, JournalCodec.snapshot(dngJob, "gen-2"))
        assertEquals(ExportFormat.DNG, dngDecoded.outputFormat)
        assertEquals(com.rawlab.android.format.ExportColorSpace.SRGB, dngDecoded.exportColorSpace)
    }

    @Test
    fun privacyOptionsDefaultOffRoundTripAndStripOnDng() {
        val base = BatchJob(
            source = BatchSourceSnapshot(PhotoIdentity("src"), File(root, "src.arw"), EditSettings()),
            targets = listOf(BatchTarget(PhotoIdentity("tgt"), File(root, "tgt.arw"), "tgt.arw")),
            outputFormat = ExportFormat.JPEG,
        )
        assertFalse(base.includeLocation)
        assertFalse(base.includeSerialNumbers)
        val baseProps = JournalCodec.snapshot(base, "gen-p0")
        assertNull(baseProps.getProperty("output.includeLocation"))
        assertNull(baseProps.getProperty("output.includeSerialNumbers"))
        val decodedBase = JournalCodec.readSnapshot(base.id, baseProps)
        assertFalse(decodedBase.includeLocation)
        assertFalse(decodedBase.includeSerialNumbers)

        val optedIn = base.copy(includeLocation = true, includeSerialNumbers = true)
        val optProps = JournalCodec.snapshot(optedIn, "gen-p1")
        assertEquals("true", optProps.getProperty("output.includeLocation"))
        assertEquals("true", optProps.getProperty("output.includeSerialNumbers"))
        val decodedOpt = JournalCodec.readSnapshot(optedIn.id, optProps)
        assertTrue(decodedOpt.includeLocation)
        assertTrue(decodedOpt.includeSerialNumbers)

        val dngJob = optedIn.copy(outputFormat = ExportFormat.DNG)
        assertFalse(dngJob.effectiveIncludeLocation)
        assertFalse(dngJob.effectiveIncludeSerialNumbers)
        val dngDecoded = JournalCodec.readSnapshot(dngJob.id, JournalCodec.snapshot(dngJob, "gen-p2"))
        assertFalse(dngDecoded.includeLocation)
        assertFalse(dngDecoded.includeSerialNumbers)
    }

    @Test
    fun jpegQualityRoundTripDefaultsTo95NormalizesOnPngAndRejectsOutOfRange() {
        val jpegJob = BatchJob(
            source = BatchSourceSnapshot(PhotoIdentity("src"), File(root, "src.arw"), EditSettings()),
            targets = listOf(BatchTarget(PhotoIdentity("tgt"), File(root, "tgt.arw"), "tgt.arw")),
            outputFormat = ExportFormat.JPEG,
            jpegQuality = 82,
        )
        val jpegProps = JournalCodec.snapshot(jpegJob, "gen-q1")
        assertEquals("82", jpegProps.getProperty("output.jpegQuality"))
        assertTrue(jpegJob.toNativeJson().contains("\"jpeg_quality\":82"))
        val decodedJpeg = JournalCodec.readSnapshot(jpegJob.id, jpegProps)
        assertEquals(82, decodedJpeg.jpegQuality)
        assertEquals(82, decodedJpeg.effectiveJpegQuality)

        jpegProps.remove("output.jpegQuality")
        val fallback = JournalCodec.readSnapshot(jpegJob.id, jpegProps)
        assertEquals(95, fallback.jpegQuality)

        val pngJob = jpegJob.copy(outputFormat = ExportFormat.PNG, jpegQuality = 60)
        assertEquals(95, pngJob.effectiveJpegQuality)
        val pngDecoded = JournalCodec.readSnapshot(pngJob.id, JournalCodec.snapshot(pngJob, "gen-q2"))
        assertEquals(95, pngDecoded.effectiveJpegQuality)

        assertThrows(IllegalArgumentException::class.java) {
            BatchJob(
                source = BatchSourceSnapshot(PhotoIdentity("src"), File(root, "src.arw"), EditSettings()),
                targets = listOf(BatchTarget(PhotoIdentity("tgt"), File(root, "tgt.arw"), "tgt.arw")),
                outputFormat = ExportFormat.JPEG,
                jpegQuality = 0,
            ).validate()
        }
        assertThrows(IllegalArgumentException::class.java) {
            BatchJob(
                source = BatchSourceSnapshot(PhotoIdentity("src"), File(root, "src.arw"), EditSettings()),
                targets = listOf(BatchTarget(PhotoIdentity("tgt"), File(root, "tgt.arw"), "tgt.arw")),
                outputFormat = ExportFormat.JPEG,
                jpegQuality = 101,
            ).validate()
        }
    }
}
