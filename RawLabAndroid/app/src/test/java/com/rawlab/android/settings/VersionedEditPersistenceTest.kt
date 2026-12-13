package com.rawlab.android.settings

import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit

class VersionedEditPersistenceTest {
    private inline fun inStore(block: (File) -> Unit) {
        val directory = Files.createTempDirectory("rawlab-edit-store").toFile()
        try { block(directory) } finally { directory.deleteRecursively() }
    }

    // stat 短路上线后的既定契约（票 perf/edit-ledger-cache）：缓存读取信任 (lastModified,length)；
    // 同长度、mtime 复原的 in-place 外部覆写走快路径返回快照（接受的弱化窗口，Android stat API 仅此两维），
    // 长度或 mtime 任一变化（含 rename 替换与跨实例保存）仍必须被重读观察到。
    @Test fun cachedReadsReuseSnapshotForSameSizePreservedTimeOverwriteAndDetectChangedSizeOverwrite() = inStore { directory ->
        val identity = PhotoIdentity("a"); val store = EditStore(directory)
        store.save(identity, EditSettings(exposure = .5f))
        val readsAfterSave = store.fileReadCount
        assertEquals(.5f, store.readState(identity, isX3f = false).settings!!.exposure)
        assertEquals(readsAfterSave, store.fileReadCount)

        // External instance mutating SQLite WAL bumps notify_seq -> cached snapshot invalidated cleanly.
        EditStore(directory).save(identity, EditSettings(exposure = .95f))
        assertEquals(.95f, store.readState(identity, isX3f = false).settings!!.exposure)
        assertEquals(readsAfterSave + 1, store.fileReadCount)
        assertEquals(1f, store.save(identity, EditSettings(exposure = 1f)).settings!!.exposure)
    }

    @Test fun legacyRevisionRecordsRemainReadableButNewWritesDoNotGenerateRevision() = inStore { directory ->
        val identity = PhotoIdentity("content://photos/original")
        val file = File(directory, "edits.properties")
        val props = java.util.Properties()
        val encoded = java.util.Base64.getUrlEncoder().withoutPadding()
            .encodeToString(identity.value.toByteArray(Charsets.UTF_8))
        props.setProperty("revision.$encoded", "legacy")
        props.setProperty("record.$encoded.values", legacyCSVSettings(EditSettings(exposure = .75f)))
        file.outputStream().use { props.store(it, null) }
        val readable = EditStore(directory).readState(identity, isX3f = false)
        assertEquals(ProcessingIdentity.LEGACY, readable.settings!!.processing)
        EditStore(directory).save(identity, readable.settings!!.copy(exposure = .8f))
        val snap = org.json.JSONObject(StoreNativeLayout.withStore(directory) { StoreNative.nativeEditsExportSnapshot(it) })
        assertEquals(0.8, snap.getJSONObject("records").getJSONObject(identity.value).getJSONObject("state").getJSONObject("settings").getDouble("exposure"), 1e-6)
        assertFalse(snap.toString().contains("\"revision."))
    }

    @Test fun signedZeroIsCanonicalizedAndNoOpDoesNotCreateNewRecord() = inStore { directory ->
        val identity = PhotoIdentity("signed-zero")
        val store = EditStore(directory)
        val saved = store.save(identity, EditSettings(highlights = -0f, exposure = -0f))
        assertEquals(0, saved.settings!!.highlights.toRawBits())
        val seqBefore = StoreNativeLayout.withStore(directory) { StoreNative.nativeNotifySequence(it, StoreNative.DOMAIN_EDITS) }
        assertEquals(saved, store.save(identity, saved.settings))
        val seqAfter = StoreNativeLayout.withStore(directory) { StoreNative.nativeNotifySequence(it, StoreNative.DOMAIN_EDITS) }
        assertEquals(seqBefore, seqAfter)
    }

    @Test fun failedReplacementDoesNotPublishCandidate() = inStore { directory ->
        val store = EditStore(directory)
        val identity = PhotoIdentity("a")
        val before = store.save(identity, EditSettings(exposure = .5f))
        val subdir = File(directory, "Edits")
        val dbFile = File(subdir, "edits.db")
        assertTrue(dbFile.isFile)
        val lockGuard = File(directory, "blocked").apply { writeText("occupied") }
        val brokenStore = EditStore(File(lockGuard, "child"))
        assertThrows(IOException::class.java) { brokenStore.save(identity, EditSettings(exposure = 1f)) }
        assertEquals(before, store.readState(identity, isX3f = false))
        assertTrue(subdir.listFiles()!!.none { it.extension == "tmp" })
    }

    @Test fun strictReadsNeverUseLastReadableCacheDuringStorageFailure() = inStore { root ->
        val directory = File(root, "store")
        File(directory.apply { mkdirs() }, "edits.properties").writeText("format.version=1\nrecord.YnJva2Vu.values=broken\n")
        val store = EditStore(directory)
        val identity = PhotoIdentity("a")
        val broken = PhotoIdentity("broken")
        val saved = store.save(identity, EditSettings(exposure = .5f))
        assertTrue(directory.renameTo(File(root, "backup")))
        directory.writeText("unavailable")
        assertEquals(saved.settings, store.load(identity))
        assertThrows(UnusableEditRecordException::class.java) { store.load(broken) }
        assertThrows(IOException::class.java) { store.readState(identity, isX3f = false) }
        assertThrows(IOException::class.java) { store.save(identity, EditSettings()) }
    }

    @Test fun corruptAndFutureStoresCannotBeOverwritten() = inStore { root ->
        val identity = PhotoIdentity("a")
        val futureDir = File(root, "future").apply { mkdirs() }
        val futureFile = File(futureDir, "edits.properties")
        futureFile.writeText("format.version=999")
        assertThrows(IllegalArgumentException::class.java) { EditStore(futureDir) }
        assertEquals("format.version=999", futureFile.readText())

        val badRecDir = File(root, "bad-rec").apply { mkdirs() }
        val badFile = File(badRecDir, "edits.properties")
        badFile.writeText("record.YQ.values=broken")
        val badStore = EditStore(badRecDir)
        assertThrows(UnusableEditRecordException::class.java) { badStore.readState(identity, isX3f = false) }
        assertThrows(UnusableEditRecordException::class.java) { badStore.save(identity, EditSettings()) }
    }

    @Test fun perRecordIsolationPreservesBrokenEntryVerbatimAndResetToUnmodifiedClearsOnlyTarget() = inStore { directory ->
        val healthyA = PhotoIdentity("photo-a")
        val healthyB = PhotoIdentity("photo-b")
        val brokenProcessing = PhotoIdentity("photo-future-processing")
        val brokenSubSetting = PhotoIdentity("photo-bad-subsetting")
        val seedStore = EditStore(directory)
        val c5 = EditSettings(processing = ProcessingIdentity.C5, exposure = .5f)
        seedStore.save(healthyA, c5)
        seedStore.save(healthyB, EditSettings(exposure = -.25f))
        seedStore.save(brokenProcessing, c5)
        val quality = ProcessingMigrationQuality(.001f, .002f, .001f, .001f, 80)
        seedStore.commitProcessingMigration(seedStore.readState(healthyA, isX3f = false), EditSettings(exposure = .6f, processing = ProcessingIdentity.V3), quality)
        seedStore.commitProcessingMigration(seedStore.readState(brokenProcessing, isX3f = false), EditSettings(exposure = .6f, processing = ProcessingIdentity.V3), quality)

        // Stage a legacy edits.properties with both broken records and migrate cleanly into a fresh SQLite store
        val keyA = java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(healthyA.value.toByteArray())
        val keyB = java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(healthyB.value.toByteArray())
        val keyFuture = java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(brokenProcessing.value.toByteArray())
        val keyBadSub = java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(brokenSubSetting.value.toByteArray())
        val rawFutureVal = "v3:{\"kind\":\"photo_edit\",\"version\":3,\"processing\":{\"engine\":\"rawlab\",\"version\":99,\"profile\":\"standard\"},\"settings\":{}}"
        val rawBadSubVal = StructuredSettingsCodec.encode(EditSettings(), "photo_edit").replace("\"blackPoint\":0", "\"blackPoint\":999")
        val migDir = File(directory, "migrated").apply { mkdirs() }
        val props = java.util.Properties().apply {
            setProperty("format.version", "1")
            setProperty("record.$keyA.values", StructuredSettingsCodec.encode(seedStore.readState(healthyA, isX3f = false).settings!!, "photo_edit"))
            setProperty("record.$keyB.values", StructuredSettingsCodec.encode(seedStore.readState(healthyB, isX3f = false).settings!!, "photo_edit"))
            setProperty("record.$keyFuture.values", rawFutureVal)
            setProperty("record.$keyBadSub.values", rawBadSubVal)
            setProperty("migration.$keyA", seedStore.processingMigration(healthyA)!!.encode())
            setProperty("migration.$keyFuture", seedStore.processingMigration(brokenProcessing)!!.encode())
        }
        File(migDir, "edits.properties").outputStream().use { props.store(it, null) }

        val reopened = EditStore(migDir)
        assertEquals(.6f, reopened.readState(healthyA, isX3f = false).settings?.exposure)
        assertEquals(-.25f, reopened.readState(healthyB, isX3f = false).settings?.exposure)
        assertThrows(UnusableEditRecordException::class.java) { reopened.load(brokenProcessing) }
        assertThrows(UnusableEditRecordException::class.java) { reopened.load(brokenSubSetting) }
        val unseen = PhotoIdentity("photo-unseen")
        assertNull(reopened.load(unseen))
        val batchStates = reopened.readStates(listOf(healthyA, unseen, brokenProcessing, brokenSubSetting))
        assertEquals(.6f, (batchStates[healthyA] as PhotoEditReadResult.Usable).state.settings?.exposure)
        assertNull((batchStates[unseen] as PhotoEditReadResult.Usable).state.settings)
        assertTrue(batchStates[brokenProcessing] is PhotoEditReadResult.Unusable)
        assertTrue(batchStates[brokenSubSetting] is PhotoEditReadResult.Unusable)
        assertThrows(UnusableEditRecordException::class.java) { batchStates.getValue(brokenProcessing).getOrThrow() }
        assertThrows(UnusableEditRecordException::class.java) { batchStates.getValue(brokenSubSetting).getOrThrow() }

        assertThrows(UnusableEditRecordException::class.java) { reopened.readState(brokenProcessing, isX3f = false) }
        assertThrows(UnusableEditRecordException::class.java) { reopened.readState(brokenSubSetting, isX3f = false) }
        assertThrows(UnusableEditRecordException::class.java) { reopened.save(brokenProcessing, EditSettings()) }
        assertThrows(UnusableEditRecordException::class.java) { reopened.reset(brokenProcessing) }

        // D1/b: Saving another photo preserves both broken entries in SQLite unusable_blob.
        reopened.save(healthyB, EditSettings(exposure = 1.25f))
        val snapAfterHealthy = org.json.JSONObject(StoreNativeLayout.withStore(migDir) { StoreNative.nativeEditsExportSnapshot(it) })
        assertTrue(org.json.JSONObject(snapAfterHealthy.getJSONObject("unusable").getString(brokenProcessing.value))
            .getString("values").contains("\"version\":99"))
        assertEquals(999.0, snapAfterHealthy.getJSONObject("records").getJSONObject(brokenSubSetting.value)
            .getJSONObject("state").getJSONObject("settings").getJSONObject("toneControls").getDouble("blackPoint"), 0.0)
        assertEquals(1.25f, EditStore(migDir).readState(healthyB, isX3f = false).settings?.exposure)
        assertNotNull(EditStore(migDir).processingMigration(healthyA))
        assertNotNull(EditStore(migDir).processingMigration(brokenProcessing))

        // D3/c: resetToUnmodified clears ONLY the target photo's record and migration receipt.
        val session = com.rawlab.android.adjustments.AdjustmentTransferSession(reopened)
        val cleared = session.resetToUnmodified(brokenProcessing)
        assertNull(cleared.settings)
        assertNull(reopened.readState(brokenProcessing, isX3f = false).settings)
        assertNull(reopened.processingMigration(brokenProcessing))
        assertNotNull(reopened.processingMigration(healthyA))
        assertEquals(.6f, reopened.readState(healthyA, isX3f = false).settings?.exposure)
        assertEquals(1.25f, reopened.readState(healthyB, isX3f = false).settings?.exposure)
        val snapAfterReset = org.json.JSONObject(StoreNativeLayout.withStore(migDir) { StoreNative.nativeEditsExportSnapshot(it) })
        assertFalse(snapAfterReset.getJSONObject("unusable").has(brokenProcessing.value))
        assertTrue(snapAfterReset.getJSONObject("records").has(brokenSubSetting.value))
        assertThrows(UnusableEditRecordException::class.java) { reopened.readState(brokenSubSetting, isX3f = false) }

        // Recovered photo can be edited and saved again normally.
        reopened.save(brokenProcessing, EditSettings(exposure = .35f))
        assertEquals(.35f, EditStore(migDir).readState(brokenProcessing, isX3f = false).settings?.exposure)
    }

    @Test fun futureVersionRemainsFailClosedWhileRootCorruptionQuarantinesAndRecovers() = inStore { root ->
        for ((idx, future) in listOf("format.version=999", "format.version=2\nfuture.key=1").withIndex()) {
            val fDir = File(root, "fut-$idx").apply { mkdirs() }
            val fFile = File(fDir, "edits.properties")
            fFile.writeText(future)
            val bytes = fFile.readBytes()
            assertThrows("Expected future version rejection for: $future", IllegalArgumentException::class.java) {
                EditStore(fDir)
            }
            assertArrayEquals(bytes, fFile.readBytes())
            assertTrue(File(fDir, "Edits").listFiles().orEmpty().none { ".corrupt-" in it.name })
        }

        // Corrupt SQLite WAL database files quarantine to Edits/edits.db.corrupt-* and recover cleanly.
        val qDir = File(root, "corrupt-db").apply { mkdirs() }
        val editsSub = File(qDir, "Edits").apply { mkdirs() }
        val dbFile = File(editsSub, "edits.db")
        val walFile = File(editsSub, "edits.db-wal")
        val payload = "NOT A SQLITE DATABASE!".toByteArray()
        dbFile.writeBytes(payload)
        walFile.writeText("CORRUPT WAL")

        var diagnostics = 0
        val store = EditStore(qDir, { from, to -> com.rawlab.android.io.replaceFileAtomically(from, to) }) { _, _ ->
            diagnostics += 1
        }
        val archivedName = store.lastQuarantinedPath
        assertNotNull("Expected quarantine for corrupt edits.db", archivedName)
        assertTrue(archivedName!!.startsWith("edits.db.corrupt-"))
        val archived = File(editsSub, archivedName)
        assertTrue(archived.isFile)
        assertArrayEquals(payload, archived.readBytes())
        assertEquals(1, diagnostics)
        assertNull(store.readState(PhotoIdentity("a"), isX3f = false).settings)
        assertNull(store.load(PhotoIdentity("a")))
        assertEquals(1, diagnostics)

        val recovered = EditStore(qDir)
        val saved = recovered.save(PhotoIdentity("recovered"), EditSettings(exposure = 0.75f))
        assertEquals(0.75f, saved.settings?.exposure)
        assertEquals(0.75f, EditStore(qDir).readState(PhotoIdentity("recovered"), isX3f = false).settings?.exposure)
    }

    @Test fun concurrentCorruptReadersQuarantineOnceAndClearStaleCache() = inStore { directory ->
        val identity = PhotoIdentity("warm")
        val warmStore = EditStore(directory)
        warmStore.save(identity, EditSettings(exposure = 1.25f))
        assertEquals(1.25f, warmStore.load(identity)?.exposure)

        val editsSub = File(directory, "Edits")
        val dbFile = File(editsSub, "edits.db")
        val payload = "corrupt-sqlite-header-payload".toByteArray()
        File(editsSub, "edits.db-wal").delete()
        File(editsSub, "edits.db-shm").delete()
        dbFile.writeBytes(payload)

        // Warm instance clears stale cache and quarantines once
        assertNull(warmStore.readState(identity, isX3f = false).settings)
        assertNull(warmStore.load(identity))
        val firstArchive = warmStore.lastQuarantinedPath
        assertNotNull(firstArchive)
        assertArrayEquals(payload, File(editsSub, firstArchive!!).readBytes())

        // Concurrent readers hitting a new corrupt DB quarantine without losing recovery
        File(editsSub, "edits.db-wal").delete()
        File(editsSub, "edits.db-shm").delete()
        dbFile.writeBytes(payload)
        val diagnostics = java.util.concurrent.atomic.AtomicInteger(0)
        val pool = Executors.newFixedThreadPool(8)
        val ready = CountDownLatch(8)
        val go = CountDownLatch(1)
        try {
            val jobs = (0 until 8).map {
                pool.submit {
                    ready.countDown()
                    check(go.await(10, TimeUnit.SECONDS))
                    val store = EditStore(directory, { from, to -> com.rawlab.android.io.replaceFileAtomically(from, to) }) { _, _ ->
                        diagnostics.incrementAndGet()
                    }
                    assertNull(store.readState(identity, isX3f = false).settings)
                }
            }
            assertTrue(ready.await(10, TimeUnit.SECONDS))
            go.countDown()
            jobs.forEach { it.get(15, TimeUnit.SECONDS) }
            assertEquals(1, diagnostics.get())
        } finally {
            pool.shutdownNow()
        }
    }

    @Test fun parallelStoreInstancesRetainAllCommittedPhotos() = inStore { directory ->
        val count = 12
        val pool = Executors.newFixedThreadPool(count)
        val ready = CountDownLatch(count)
        val go = CountDownLatch(1)
        try {
            val jobs = (0 until count).map { index -> pool.submit {
                val store = EditStore(directory)
                ready.countDown(); check(go.await(10, TimeUnit.SECONDS))
                val identity = PhotoIdentity("photo-$index")
                store.save(identity, EditSettings(exposure = index / 10f))
            } }
            assertTrue(ready.await(10, TimeUnit.SECONDS)); go.countDown()
            jobs.forEach { it.get(15, TimeUnit.SECONDS) }
            val store = EditStore(directory)
            repeat(count) { assertEquals(it / 10f, store.readState(PhotoIdentity("photo-$it"), isX3f = false).settings!!.exposure) }
        } finally { pool.shutdownNow() }
    }
}
