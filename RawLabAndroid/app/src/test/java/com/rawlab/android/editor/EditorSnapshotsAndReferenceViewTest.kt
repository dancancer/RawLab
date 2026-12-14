package com.rawlab.android.editor

import android.content.ComponentCallbacks2
import android.net.Uri
import com.rawlab.android.RawLabApplication
import com.rawlab.android.adjustments.AdjustmentHistoryTransaction
import com.rawlab.android.editor.storage.EditorEditStore
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.photo.AlbumPhoto
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditSnapshot
import com.rawlab.android.settings.EditSnapshotRendition
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.HDRMode
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.PhotoIdentity
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

class EditorSnapshotsAndReferenceViewTest {
    private lateinit var harness: EditorViewModelTestHarness

    private class FakeReferenceGateway(
        private val shouldFail: () -> Boolean = { false },
    ) : EditorReferenceRenderGateway {
        val releaseCount = AtomicInteger(0)
        val closeCount = AtomicInteger(0)
        val albumEditStoreReads = AtomicInteger(0)
        val externalCalls = AtomicInteger(0)
        val snapshotCalls = AtomicInteger(0)

        private fun sampleHistogram(): RgbHistogram =
            RgbHistogram.fromNative(2, 2, IntArray(768).also { arr ->
                arr[80] = 4
                arr[256 + 140] = 4
                arr[512 + 200] = 4
            })!!

        override fun renderAlbumPhoto(
            uri: Uri,
            identity: PhotoIdentity,
            gpuMode: Int,
            edge: Int,
            editStore: EditorEditStore,
        ): ReferenceRenderOutput {
            if (shouldFail()) error("Simulated reference failure")
            // Read-only lookup ONLY.
            editStore.load(identity)
            albumEditStoreReads.incrementAndGet()
            return ReferenceRenderOutput(
                bitmap = TestBitmaps.stub(),
                histogram = sampleHistogram(),
                sourceWidth = 1000,
                sourceHeight = 800,
            )
        }

        override fun renderExternalImage(uri: Uri, gpuMode: Int, edge: Int): ReferenceRenderOutput {
            if (shouldFail()) error("Simulated reference failure")
            externalCalls.incrementAndGet()
            return ReferenceRenderOutput(
                bitmap = TestBitmaps.stub(),
                histogram = sampleHistogram(),
                sourceWidth = 1200,
                sourceHeight = 900,
            )
        }

        override fun renderSnapshot(
            photo: ImportedPhoto,
            snapshot: EditSnapshot,
            gpuMode: Int,
            edge: Int,
        ): ReferenceRenderOutput {
            if (shouldFail()) error("Simulated reference failure")
            snapshotCalls.incrementAndGet()
            val decoded = snapshot.decodeSettings()
            return ReferenceRenderOutput(
                bitmap = TestBitmaps.stub(),
                histogram = if (decoded.isHDREditing) null else sampleHistogram(),
                isHdrRendition = decoded.isHDREditing,
                sourceWidth = 1000,
                sourceHeight = 750,
                renderedGeometry = decoded.geometry,
            )
        }

        override fun releaseCaches() {
            releaseCount.incrementAndGet()
        }

        override fun close() {
            closeCount.incrementAndGet()
        }
    }

    @Before
    fun setUp() {
        harness = EditorViewModelTestHarness()
    }

    @After
    fun tearDown() {
        harness.close()
    }

    private fun awaitCondition(timeoutMs: Long = 5_000L, check: () -> Boolean) {
        val deadline = System.currentTimeMillis() + timeoutMs
        while (System.currentTimeMillis() < deadline) {
            if (check()) return
            Thread.sleep(15)
        }
        assertTrue("Timed out waiting for condition", check())
    }

    @Test
    fun editorViewModelSnapshotCreateApplySingleStepUndoRedoAndDormantHdr() {
        val (photoFile, photoUri) = harness.createTempPhoto("snap_test.raw")
        val editsDir = File(harness.app.filesDirectory, "edits")
        val store = EditStore(editsDir)
        val initialDormantHdr = EditSettings(
            film = "velvia",
            exposure = 0.25f,
            hdr = HDRSettings(mode = HDRMode.SDR, exposure = 1.6f, highlights = 30f),
            proRAWDecodeVersion = 1,
        )
        store.save(PhotoIdentity(photoUri.toString()), initialDormantHdr)

        val model = harness.createViewModel()
        harness.onMain { model.importPhoto(photoUri) }
        harness.awaitState(model) { it.photo != null && !it.rendering && it.operation == Operation.NONE }

        // Create SDR snapshot of initial edits.
        val createdLatch = CountDownLatch(1)
        var createdOk = false
        harness.onMain {
            model.createSnapshot("Warm Film") { ok ->
                createdOk = ok
                createdLatch.countDown()
            }
        }
        assertTrue(createdLatch.await(5, TimeUnit.SECONDS))
        assertTrue(createdOk)
        awaitCondition { model.snapshotLibrary.value.snapshots.size == 1 && !model.snapshotLibrary.value.busy }
        val snap = model.snapshotLibrary.value.snapshots.single()
        assertEquals("Warm Film", snap.name)

        // Make a manual edit.
        val modified = model.state.value.edits.copy(exposure = 1.25f, film = "provia")
        harness.onMain { model.edit(modified) }
        harness.awaitState(model) { it.edits.exposure == 1.25f && !it.rendering && !it.committingAdjustments }

        // Apply the saved snapshot and verify dormant HDR is preserved and single-step undo works.
        val applyLatch = CountDownLatch(1)
        var appliedOk = false
        harness.onMain {
            model.applySnapshot(snap) { ok ->
                appliedOk = ok
                applyLatch.countDown()
            }
        }
        assertTrue(applyLatch.await(5, TimeUnit.SECONDS))
        assertTrue(appliedOk)
        harness.awaitState(model) {
            it.edits.exposure == 0.25f &&
                it.edits.film == "velvia" &&
                it.edits.hdr?.mode == HDRMode.SDR &&
                it.edits.hdr?.exposure == 1.6f &&
                !it.rendering
        }
        assertTrue(model.canUndoAdjustment)
        assertEquals(AdjustmentHistoryTransaction.Action.SNAPSHOT, model.adjustmentTransactions.last().action)

        // Single-step Undo restores pre-snapshot edits AND dormant HDR.
        val undoLatch = CountDownLatch(1)
        harness.onMain { model.undoAdjustment { undoLatch.countDown() } }
        assertTrue(undoLatch.await(5, TimeUnit.SECONDS))
        harness.awaitState(model) { it.edits.exposure == 1.25f && it.edits.hdr?.exposure == 1.6f }

        // Single-step Redo reapplies snapshot.
        val redoLatch = CountDownLatch(1)
        harness.onMain { model.redoAdjustment { redoLatch.countDown() } }
        assertTrue(redoLatch.await(5, TimeUnit.SECONDS))
        harness.awaitState(model) { it.edits.exposure == 0.25f && it.edits.film == "velvia" && it.edits.hdr?.exposure == 1.6f }

        photoFile.delete()
    }

    @Test
    fun referenceViewIsStrictlyReadOnlyAndReleasesCachesAcrossAllLifecycleEvents() {
        val (_, photoAUri) = harness.createTempPhoto("active_hdr.dng")
        val (_, photoBUri) = harness.createTempPhoto("next_photo.dng")
        val (_, albumRefUri) = harness.createTempPhoto("album_ref.dng")
        val (_, externalRefUri) = harness.createTempPhoto("external_ref.jpg")

        val hdrInfo = HDRSourceInfo(
            width = 1000,
            height = 800,
            orientation = 1,
            container = 1,
            protocol = 1,
            colorDescription = 0,
            contentHeadroom = 4f,
            headroomKind = 1,
            fingerprint = ByteArray(32),
        )
        val referenceGateway = FakeReferenceGateway()
        val renderHandler: (com.rawlab.android.editor.render.Work, com.rawlab.android.editor.render.RenderCancellation) -> com.rawlab.android.editor.render.WorkResult =
            { work, _ ->
                if (work is com.rawlab.android.editor.render.Work.Import) {
                    val file = File(work.uri.path!!)
                    val photo = ImportedPhoto(
                        uri = work.uri,
                        name = file.name,
                        file = file,
                        hdrSource = if (file.name == "active_hdr.dng") hdrInfo else null,
                    )
                    val record = EditStore(File(harness.app.filesDirectory, "edits")).readState(photo.identity, isX3f = false)
                    val restored = record.settings ?: photo.defaultEditSettings()
                    com.rawlab.android.editor.render.WorkResult.Preview(
                        com.rawlab.android.editor.render.Work.Preview(
                            photo = photo,
                            edits = restored,
                            interactive = false,
                            gpuMode = work.gpuMode,
                            importing = true,
                            restored = record.settings != null,
                            importedRecord = record,
                            persistOnImport = false,
                            ownsImportedInput = false,
                        ),
                        TestBitmaps.pair(1600, 1200),
                    )
                } else {
                    harness.defaultRender(work)
                }
            }

        val albumCandidate = AlbumPhoto(albumRefUri, "album_ref.dng", "Camera")
        val model = harness.createViewModel(
            renderHandler = renderHandler,
            referenceRenderGateway = referenceGateway,
            albumPhotosLoader = { listOf(albumCandidate) },
            displayNameResolver = { uri -> File(uri.path!!).name },
        )

        harness.onMain { model.importPhoto(photoAUri) }
        harness.awaitState(model) { it.photo != null && !it.rendering && it.operation == Operation.NONE }

        val store = EditStore(File(harness.app.filesDirectory, "edits"))
        val notifyBefore = store.currentNotifySequence()

        // 1) Load AlbumPhotoRef -> verify read-only (zero store writes / notify seq bump / migrations).
        harness.onMain { model.selectReferenceAlbumPhoto(albumCandidate) }
        awaitCondition { model.referenceView.value.frame != null && !model.referenceView.value.loading }
        assertNotNull(model.referenceView.value.frame?.histogram)
        assertEquals(1, referenceGateway.albumEditStoreReads.get())
        assertEquals(notifyBefore, store.currentNotifySequence())
        assertNull(store.load(PhotoIdentity(albumRefUri.toString())))
        assertNull(store.processingMigration(PhotoIdentity(albumRefUri.toString())))

        // 2) Load ExternalImageRef -> verify strict read-only (zero editStore reads or writes).
        harness.onMain { model.selectReferenceExternalUri(externalRefUri) }
        awaitCondition {
            model.referenceView.value.source is ReferenceSource.ExternalImageRef &&
                model.referenceView.value.frame != null
        }
        assertEquals(1, referenceGateway.externalCalls.get())
        assertEquals(notifyBefore, store.currentNotifySequence())
        assertNull(store.load(PhotoIdentity(externalRefUri.toString())))

        // 3) RawLabApplication.onTrimMemory releases reference bitmap, histogram & native caches immediately.
        RawLabApplication().onTrimMemory(ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW)
        awaitCondition { model.referenceView.value.frame == null }
        assertNull(model.referenceView.value.frame?.bitmap)
        assertNull(model.referenceView.value.frame?.histogram)
        assertTrue(referenceGateway.releaseCount.get() >= 1)

        // 4) Reload SavedSnapshotRef, then toggle SDR->HDR -> referenceView cleared & snapshot list switches rendition.
        val snapLatch = CountDownLatch(1)
        harness.onMain { model.createSnapshot("Base SDR") { snapLatch.countDown() } }
        assertTrue(snapLatch.await(5, TimeUnit.SECONDS))
        awaitCondition { model.snapshotLibrary.value.snapshots.isNotEmpty() }
        val sdrSnap = model.snapshotLibrary.value.snapshots.single()

        harness.onMain { model.selectReferenceSavedSnapshot(sdrSnap) }
        awaitCondition { model.referenceView.value.frame != null }
        assertEquals(1, referenceGateway.snapshotCalls.get())

        val releasesBeforeHdr = referenceGateway.releaseCount.get()
        harness.onMain { model.setHDRMode(false) }
        awaitCondition { !model.referenceView.value.isActive && model.referenceView.value.frame == null }
        assertTrue(referenceGateway.releaseCount.get() > releasesBeforeHdr)
        harness.awaitState(model) { !it.edits.isHDREditing && !it.rendering && !it.committingAdjustments }
        awaitCondition { model.snapshotLibrary.value.rendition == EditSnapshotRendition.SDR }

        // Toggle back to HDR, re-open Reference View, then switch to photo B -> reference cleared immediately.
        harness.onMain { model.setHDRMode(true) }
        harness.awaitState(model) { it.edits.isHDREditing && !it.rendering && !it.committingAdjustments }
        awaitCondition { model.snapshotLibrary.value.rendition == EditSnapshotRendition.HDR }

        harness.onMain { model.selectReferenceSavedSnapshot(sdrSnap) }
        awaitCondition { model.referenceView.value.frame != null }
        val releasesBeforeSwitch = referenceGateway.releaseCount.get()
        harness.onMain { model.importPhoto(photoBUri) }
        awaitCondition { !model.referenceView.value.isActive && model.referenceView.value.frame == null }
        assertTrue(referenceGateway.releaseCount.get() > releasesBeforeSwitch)

        // Wait for photo B import to settle, load reference again, then trigger onCleared via ViewModelStore clear.
        harness.awaitState(model) { it.photo?.name == "next_photo.dng" && !it.rendering }
        harness.onMain { model.selectReferenceExternalUri(externalRefUri) }
        awaitCondition { model.referenceView.value.frame != null }
        val method = EditorViewModel::class.java.getDeclaredMethod("onCleared")
        method.isAccessible = true
        harness.onMain { method.invoke(model) }
        assertFalse(model.referenceView.value.isActive)
        assertNull(model.referenceView.value.frame)
        assertEquals(1, referenceGateway.closeCount.get())
    }

    @Test
    fun referenceFailureImmediatelyClearsCachesAndPublishesError() {
        val (_, photoUri) = harness.createTempPhoto("fail_host.raw")
        val (_, extUri) = harness.createTempPhoto("broken_ext.jpg")
        val failingGateway = FakeReferenceGateway(shouldFail = { true })
        val model = harness.createViewModel(referenceRenderGateway = failingGateway)
        harness.onMain { model.importPhoto(photoUri) }
        harness.awaitState(model) { it.photo != null && !it.rendering }

        harness.onMain { model.selectReferenceExternalUri(extUri) }
        awaitCondition { !model.referenceView.value.loading && model.referenceView.value.errorMessage != null }
        assertNull(model.referenceView.value.frame)
        assertTrue(failingGateway.releaseCount.get() >= 1)
    }
}
