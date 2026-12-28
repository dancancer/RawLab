package com.rawlab.android.editor

import android.net.Uri
import com.rawlab.android.R
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.engine.HDRProcessingException
import com.rawlab.android.format.PhotoReadException
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.WorkingCopyStorageFull
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.X3fMode
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.io.IOException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

class OpenFailureTest {
    private val unreadable = "str:${R.string.message_unable_to_read_file}"
    private fun hdr(reason: Int) = AppStrings.withResolverForTests(
        text = { "resource:$it" }, format = { id, _ -> "resource:$id" }) { HDRProcessingException(3, reason, 0) }
    private fun kept(name: String, reason: String) = "fmt:${R.string.open_failed_photo_kept}:$name\n$reason"

    @Test fun interruptedPhotoBecomesEditableAgainAfterAFailedOpening() {
        EditorViewModelTestHarness().use { harness ->
            val (_, first) = harness.createTempPhoto("first.arw")
            val (_, broken) = harness.createTempPhoto("broken.heif")
            val refining = CountDownLatch(1)
            val release = CountDownLatch(1)
            val model = harness.createViewModel(renderHandler = { work, _ ->
                when {
                    work is Work.Import && work.uri == broken -> throw IOException("Failed to create image decoder")
                    // 真实的 RAW 先出一张粗略预览，再画精细的；第二步画到一半时用户打开了另一张。
                    work is Work.Import -> (harness.defaultRender(work) as WorkResult.Preview).let {
                        it.copy(request = it.request.copy(interactive = true, refineOnAccept = true))
                    }
                    else -> {
                        if (refining.count > 0) { refining.countDown(); assertTrue(release.await(10, TimeUnit.SECONDS)) }
                        harness.defaultRender(work)
                    }
                }
            })
            try {
                harness.onMain { model.importPhoto(first) }
                assertTrue(refining.await(10, TimeUnit.SECONDS))
                harness.awaitState(model) { it.photo?.uri == first && !it.committingAdjustments }
                harness.onMain { model.importPhoto(broken) }
                harness.awaitState(model) { it.operation == Operation.IMPORT }
                release.countDown()

                harness.awaitState(model) { it.openFailure != null && it.canBeginDraft }
                val state = model.state.value
                assertEquals(first, state.photo?.uri)
                assertEquals(kept("first.arw", unreadable), state.openFailure)
                assertNull("the shown photo itself is fine", state.error)

                harness.onMain { model.beginDraft(AdjustmentGroup.EXPOSURE) }
                harness.awaitState(model) { it.draftReady }
                harness.onMain { model.discardDraft() }
                harness.awaitState(model) { it.canBeginDraft }
                harness.onMain { model.edit(model.state.value.edits.copy(exposure = .5f)) }
                harness.awaitState(model) { it.saveState == EditSaveState.SAVED && it.canBeginDraft }
                val store = EditStore(File(harness.app.filesDirectory, "edits"))
                assertEquals(.5f, store.readState(PhotoIdentity(first.toString()), isX3f = false).settings?.exposure)
                assertNull(store.readState(PhotoIdentity(broken.toString()), isX3f = false).settings)

                harness.onMain { model.dismissOpenFailure() }
                assertNull(model.state.value.openFailure)
            } finally {
                release.countDown()
                harness.onMain { model.clearForTest() }
            }
        }
    }

    @Test fun finishedPhotoKeepsItsFrameAndItsMissingLookNotice() {
        EditorViewModelTestHarness().use { harness ->
            val (_, plain) = harness.createTempPhoto("plain.arw")
            val (_, degraded) = harness.createTempPhoto("degraded.arw")
            val (_, broken) = harness.createTempPhoto("broken.heif")
            val model = harness.createViewModel(renderHandler = { work, _ ->
                if (work is Work.Import && work.uri == broken) throw IOException("damaged")
                val result = harness.defaultRender(work)
                if (result is WorkResult.Preview && result.request.photo.uri == degraded) result.copy(lookDegraded = true) else result
            })
            try {
                harness.onMain { model.importPhoto(plain) }
                harness.awaitState(model) { it.canExport }
                val frame = model.state.value.preview
                harness.onMain { model.importPhoto(broken) }
                harness.awaitState(model) { it.openFailure != null }
                assertSame(frame, model.state.value.preview)
                assertTrue(model.state.value.canExport)

                harness.onMain { model.importPhoto(degraded) }
                harness.awaitState(model) { it.photo?.uri == degraded && it.lookDegraded && it.exact && !it.committingAdjustments }
                assertNull("a photo that opens clears the notice", model.state.value.openFailure)
                harness.onMain { model.importPhoto(broken) }
                harness.awaitState(model) { it.openFailure != null && it.lookDegraded && it.exact }
                assertFalse(model.state.value.canExport)
            } finally { harness.onMain { model.clearForTest() } }
        }
    }

    @Test fun reasonIsInTheUsersLanguage() {
        EditorViewModelTestHarness().use { harness ->
            val (_, photo) = harness.createTempPhoto("photo.heif")
            var failure: Throwable = IOException()
            val model = harness.createViewModel(renderHandler = { work, _ ->
                if (work is Work.Import) throw failure else harness.defaultRender(work)
            })
            try {
                for ((error, expected) in listOf(
                    IOException("Failed to create image decoder with message 'invalid input'") to unreadable,
                    SecurityException("Permission Denial") to unreadable,
                    PhotoReadException("too many pixels") to "too many pixels",
                    hdr(reason = 2) to "resource:${R.string.hdr_unsupported}",
                    hdr(reason = 5) to unreadable,
                    WorkingCopyStorageFull() to "str:${R.string.system_open_storage_full}",
                    OutOfMemoryError("Failed to allocate") to "str:${R.string.memory_error}",
                )) {
                    failure = error
                    harness.onMain { model.importPhoto(photo) }
                    harness.awaitState(model) { it.operation == Operation.NONE && it.openFailure != null }
                    assertEquals(expected, model.state.value.openFailure)
                    assertNull(model.state.value.error)
                    assertNull(model.state.value.photo)
                }
            } finally { harness.onMain { model.clearForTest() } }
        }
    }

    @Test fun recoverableFailuresAlsoSayWhichPhotoIsShown() {
        EditorViewModelTestHarness().use { harness ->
            val (_, first) = harness.createTempPhoto("first.arw")
            val (x3fFile, x3f) = harness.createTempPhoto("photo.x3f")
            val (recordFile, record) = harness.createTempPhoto("record.arw")
            fun Work.Import.keeping(uri: Uri, file: File) =
                copy(retained = ImportedPhoto(uri, file.name, file), ownsRetained = true, x3fModeOverride = X3fMode.LEGACY)
            val model = harness.createViewModel(renderHandler = { work, _ ->
                when {
                    work is Work.Import && work.uri == x3f ->
                        WorkResult.X3fImportFailure(work.keeping(x3f, x3fFile), IOException("Normal X3F failed"))
                    work is Work.Import && work.uri == record -> WorkResult.UnusableEditImportFailure(
                        work.keeping(record, recordFile), PhotoIdentity(record.toString()), IOException("Corrupt edit record"))
                    else -> harness.defaultRender(work)
                }
            })
            try {
                harness.onMain { model.importPhoto(first) }
                harness.awaitState(model) { it.canExport }
                harness.onMain { model.importPhoto(x3f) }
                harness.awaitState(model) { it.retryLegacyX3f }
                assertEquals(kept("first.arw", unreadable), model.state.value.openFailure)
                assertTrue(model.state.value.canExport)
                harness.onMain { model.dismissOpenFailure() }
                assertFalse(model.state.value.retryLegacyX3f)
                assertFalse("the copy kept for the retry is gone", x3fFile.exists())

                harness.onMain { model.importPhoto(record) }
                harness.awaitState(model) { it.recoverUnusableRecord }
                assertTrue(model.state.value.openFailure.orEmpty().startsWith(kept("first.arw", "")))
                assertTrue(model.state.value.canExport)
            } finally { harness.onMain { model.clearForTest() } }
        }
    }
}
