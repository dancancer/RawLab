package com.rawlab.android.editor

import android.net.Uri
import com.rawlab.android.editor.render.LookResult
import com.rawlab.android.editor.render.LookWork
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.editor.render.runLookWork
import com.rawlab.android.format.ExportFormat
import org.junit.Assert.*
import org.junit.Test
import java.io.IOException
import java.util.concurrent.CancellationException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** “预览未更新”和重试按钮只在画面真的没画出来时出现。 */
class PreviewNoticeTest {
    private class Gate {
        val entered = CountDownLatch(1)
        private val released = CountDownLatch(1)
        fun release() = released.countDown()
        fun pass() { entered.countDown(); check(released.await(10, TimeUnit.SECONDS)) }
        fun awaitEntered() = assertTrue(entered.await(10, TimeUnit.SECONDS))
    }

    // 真实的 RAW 先出一张粗略预览，再画精细的。
    private fun EditorViewModelTestHarness.rough(work: Work.Import) = (defaultRender(work) as WorkResult.Preview).let {
        it.copy(request = it.request.copy(interactive = true, refineOnAccept = true))
    }

    private fun Work.refines(uri: Uri) = this is Work.Preview && !interactive && photo.uri == uri

    @Test fun roughPictureAndMovedSliderAreStillDeveloping() {
        EditorViewModelTestHarness().use { harness ->
            val (_, uri) = harness.createTempPhoto("cold.arw")
            val refining = Gate()
            val model = harness.createViewModel(renderHandler = { work, _ ->
                if (work is Work.Import) harness.rough(work)
                else { if (work.refines(uri)) refining.pass(); harness.defaultRender(work) }
            })
            try {
                harness.onMain { model.importPhoto(uri) }
                refining.awaitEntered()
                harness.awaitState(model) { it.preview != null && it.rendering && !it.exact && !it.committingAdjustments }
                assertNull(model.state.value.error)
                assertFalse(model.state.value.previewOutdated)

                harness.onMain { model.edit(model.state.value.edits.copy(exposure = .5f), interactive = true) }
                assertTrue(model.state.value.rendering)
                assertFalse(model.state.value.previewOutdated)
                harness.onMain { model.edit(model.state.value.edits.copy(exposure = .6f)) }
                refining.release()
                harness.awaitState(model) { it.canExport }
                assertNull(model.state.value.error)
            } finally { refining.release(); harness.onMain { model.clearForTest() } }
        }
    }

    @Test fun photoSwitchedAwayFromCannotPutItsFailureOnTheNextOne() {
        for (failure in listOf(CancellationException("superseded"), IOException("damaged"))) {
            EditorViewModelTestHarness().use { harness ->
                val (_, first) = harness.createTempPhoto("first.arw")
                val (_, next) = harness.createTempPhoto("next.arw")
                val refining = Gate()
                val opening = Gate()
                val model = harness.createViewModel(renderHandler = { work, _ ->
                    if (work.refines(first)) { refining.pass(); throw failure }
                    if (work is Work.Import && work.uri == next) opening.pass()
                    if (work is Work.Import) harness.rough(work) else harness.defaultRender(work)
                })
                try {
                    harness.onMain { model.importPhoto(first) }
                    refining.awaitEntered()
                    harness.awaitState(model) { it.photo?.uri == first && !it.committingAdjustments }
                    harness.onMain { model.importPhoto(next) }
                    harness.awaitState(model) { it.operation == Operation.IMPORT }
                    refining.release()
                    opening.awaitEntered()
                    harness.drainMain()
                    assertNull("$failure", model.state.value.error)
                    assertTrue(model.state.value.rendering)

                    opening.release()
                    harness.awaitState(model) { it.photo?.uri == next && it.canExport }
                    assertNull(model.state.value.error)
                } finally { refining.release(); opening.release(); harness.onMain { model.clearForTest() } }
            }
        }
    }

    @Test fun failedPictureSaysSoUntilARetrySucceeds() {
        EditorViewModelTestHarness().use { harness ->
            val (_, uri) = harness.createTempPhoto("broken.arw")
            var broken = true
            val model = harness.createViewModel(renderHandler = { work, _ ->
                if (work is Work.Import) harness.rough(work)
                else if (broken) throw IOException("damaged") else harness.defaultRender(work)
            })
            try {
                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) { it.previewOutdated && !it.committingAdjustments }
                harness.onMain { model.dismissOpenFailure() }
                assertTrue("a missing picture is not closed away", model.state.value.previewOutdated)

                broken = false
                harness.onMain { model.retry(); assertFalse(model.state.value.previewOutdated) }
                harness.awaitState(model) { it.canExport }
                assertNull(model.state.value.error)
            } finally { harness.onMain { model.clearForTest() } }
        }
    }

    @Test fun otherFailuresDoNotBlameThePicture() {
        EditorViewModelTestHarness().use { harness ->
            val (_, uri) = harness.createTempPhoto("photo.arw")
            val refining = Gate()
            val storage = harness.createStorage()
            val model = harness.createViewModel(
                storage = storage,
                lookWorkRunner = { if (it is LookWork.Import) LookResult.Failed(IOException("disk"), false) else runLookWork(storage, it) },
                renderHandler = { work, _ ->
                    if (work is Work.Export) throw IOException("no space")
                    if (work.refines(uri)) refining.pass()
                    if (work is Work.Import) harness.rough(work) else harness.defaultRender(work)
                },
            )
            try {
                harness.onMain { model.importPhoto(uri) }
                refining.awaitEntered()
                harness.awaitState(model) { it.preview != null && it.rendering && it.controlsEnabled }
                harness.onMain { model.importLook(uri) }
                harness.awaitState(model) { it.error != null }
                assertTrue(model.state.value.rendering)
                assertFalse("still developing", model.state.value.previewOutdated)
                refining.release()
                harness.awaitState(model) { it.canExport }

                harness.onMain { model.beginExport { assertTrue(it) } }
                harness.awaitState(model) { it.operation == Operation.PICK_EXPORT }
                harness.onMain { model.export(null, ExportFormat.JPEG) }
                harness.awaitState(model) { it.operation == Operation.NONE && it.error != null }
                assertFalse("the picture is fine", model.state.value.previewOutdated)
                harness.onMain { model.dismissOpenFailure() }
                assertNull(model.state.value.error)
                assertTrue(model.state.value.canExport)
            } finally { refining.release(); harness.onMain { model.clearForTest() } }
        }
    }
}
