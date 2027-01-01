package com.rawlab.android.editor

import android.app.Application
import android.graphics.Bitmap
import android.net.Uri
import android.os.SystemClock
import androidx.lifecycle.ViewModelStore
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.adjustments.*
import com.rawlab.android.engine.estimateAutoAdjust
import com.rawlab.android.editor.render.RenderQueue
import com.rawlab.android.editor.render.SerialWorkQueue
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.settings.EditStore
import kotlinx.coroutines.launch
import kotlinx.coroutines.flow.first
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.io.IOException
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

@RunWith(AndroidJUnit4::class)
class EditorAsyncOperationTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context = instrumentation.targetContext
    private fun main(work: () -> Unit) = instrumentation.runOnMainSync(work)
    private fun await(timeout: Long = 30_000, condition: () -> Boolean) {
        val until = SystemClock.elapsedRealtime() + timeout
        while (!condition() && SystemClock.elapsedRealtime() < until) SystemClock.sleep(20)
        assertTrue("operation did not finish", condition())
    }
    private fun ready(model: EditorViewModel) = await { model.state.value.canExport }
    private fun <T> callbackResult(action: ((T) -> Unit) -> Unit): T {
        val latch = CountDownLatch(1)
        var value: T? = null
        main { action { value = it; latch.countDown() } }
        assertTrue("callback did not finish", latch.await(30, TimeUnit.SECONDS))
        return value!!
    }
    private fun importedAfterUnavailableStore(model: EditorViewModel) {
        await { model.state.value.photo != null && model.state.value.operation == Operation.NONE && !model.state.value.rendering }
        assertNull(model.state.value.error)
        assertEquals(EditSaveState.FAILED, model.state.value.saveState)
    }
    private fun fixture(): File = File(context.cacheDir, "async-${UUID.randomUUID()}.png").also { file ->
        Bitmap.createBitmap(80, 60, Bitmap.Config.ARGB_8888).apply { eraseColor(0xff777777.toInt()) }.let {
            file.outputStream().use { stream -> it.compress(Bitmap.CompressFormat.PNG, 100, stream) }; it.recycle()
        }
    }
    private fun field(model: EditorViewModel, name: String) = EditorViewModel::class.java.getDeclaredField(name).apply { isAccessible = true }.get(model)
    private fun queue(model: EditorViewModel) = field(model, "adjustmentQueue") as SerialWorkQueue
    private fun block(queue: SerialWorkQueue): CountDownLatch {
        val entered = CountDownLatch(1); val release = CountDownLatch(1)
        queue.submit({ entered.countDown(); check(release.await(30, TimeUnit.SECONDS)) }) {}
        assertTrue(entered.await(5, TimeUnit.SECONDS)); return release
    }
    @Test fun cancelledLookDraftKeepsImportedLibraryButDoesNotCommitSelection() {
        val source = fixture(); val owner = ViewModelStore()
        val look = File(context.cacheDir, "cancelled-${UUID.randomUUID()}.cube").apply {
            writeText("#Gamma:F-Log2 to Synthetic Look\n#Gamut:F-Gamut to ITU-R BT.709\nLUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n")
        }
        val entered = CountDownLatch(1); val release = CountDownLatch(1)
        try {
            lateinit var model: EditorViewModel
            main { model = EditorViewModel(context.applicationContext as Application); owner.put("editor", model)
                model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            ready(model)
            val original = model.state.value.edits
            val identity = model.state.value.photo!!.identity
            val persisted = EditStore(File(context.filesDir, "edits")).readState(identity, isX3f = false)
            val existing = model.state.value.looks.map { it.id }.toSet()
            main { model.beginDraft(AdjustmentGroup.LOOK) }
            model.lookQueue.performAfterPending {
                entered.countDown(); check(release.await(30, TimeUnit.SECONDS))
            }
            assertTrue(entered.await(5, TimeUnit.SECONDS))
            main { model.importLook(Uri.fromFile(look)); model.discardDraft() }
            release.countDown()
            await { model.state.value.operation == Operation.NONE && !model.state.value.rendering &&
                !model.state.value.committingAdjustments && model.state.value.looks.any { it.managed && it.id !in existing } }
            assertNull(model.state.value.draft)
            assertEquals(original, model.state.value.edits)
            assertEquals(persisted, EditStore(File(context.filesDir, "edits")).readState(identity, isX3f = false))
            val added = model.state.value.looks.first { it.managed && it.id !in existing }.id
            main { model.deleteLook(added) }
            await { model.state.value.looks.none { it.id == added } }
        } finally { release.countDown(); main { owner.clear() }; source.delete(); look.delete() }
    }

    private fun darkGreenFixture(): File = File(context.cacheDir, "async-dark-green-${UUID.randomUUID()}.png").also { file ->
        val w = 160; val h = 120
        val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        for (y in 0 until h) {
            for (x in 0 until w) {
                val fx = x.toDouble() / (w - 1)
                val base = 0.03 + 0.22 * fx
                val r = (base * 0.90 * 255.0).toInt().coerceIn(0, 255)
                val g = (base * 1.12 * 255.0).toInt().coerceIn(0, 255)
                val b = (base * 0.90 * 255.0).toInt().coerceIn(0, 255)
                bmp.setPixel(x, y, (0xff shl 24) or (r shl 16) or (g shl 8) or b)
            }
        }
        file.outputStream().use { stream -> bmp.compress(Bitmap.CompressFormat.PNG, 100, stream) }
        bmp.recycle()
    }

    @Test fun repeatedUnchangedAutoAdjustKeepsExactPreviewAndSingleUndoStep() {
        val source = darkGreenFixture(); val owner = ViewModelStore()
        try {
            lateinit var model: EditorViewModel
            main { model = EditorViewModel(context.applicationContext as Application); owner.put("editor", model)
                model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            ready(model)
            main { model.edit(model.state.value.edits.copy(exposure = 1.25f)) }
            ready(model)
            val before = model.state.value.edits
            val txBefore = model.adjustmentTransactions.size
            main { model.autoAdjust() }
            await { !model.state.value.autoAdjusting && model.state.value.canExport }
            val afterFirst = model.state.value.edits
            val preview = model.state.value.preview
            assertNotEquals(before, afterFirst)
            assertTrue("dark green photo should lift exposure", afterFirst.exposure > 0f)
            assertEquals("first autoAdjust records exactly one undo step", txBefore + 1, model.adjustmentTransactions.size)

            main { model.autoAdjust(); assertTrue(model.state.value.autoAdjusting); assertFalse(model.state.value.canAutoAdjust) }
            await { !model.state.value.autoAdjusting && !model.state.value.rendering }
            assertEquals(afterFirst, model.state.value.edits)
            assertSame(preview, model.state.value.preview)
            assertTrue("An unchanged auto-adjust result retains the accepted exact preview", model.state.value.exact)
            assertEquals("second identical autoAdjust does not push duplicate history", txBefore + 1, model.adjustmentTransactions.size)

            val undone = callbackResult<List<AdjustmentOutcome>> { model.undoAdjustment(it) }
            assertEquals(AdjustmentStatus.APPLIED, undone.single().status)
            ready(model)
            assertEquals(before, model.state.value.edits)
        } finally { main { owner.clear() }; source.delete() }
    }

    @Test fun backgroundDiscardsPendingAutoAdjustWithoutChangingSavedEdits() {
        val source = darkGreenFixture(); val owner = ViewModelStore()
        val entered = CountDownLatch(1); val release = CountDownLatch(1)
        try {
            lateinit var model: EditorViewModel
            main { model = EditorViewModel(context.applicationContext as Application); owner.put("editor", model)
                model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            ready(model)
            main { model.edit(model.state.value.edits.copy(exposure = 1.25f)) }
            ready(model)
            val photo = model.state.value.photo!!
            val before = model.state.value.edits
            val computed = com.rawlab.android.engine.NativeProcessor(com.rawlab.android.engine.NativeProcessor.CPU).use {
                com.rawlab.android.engine.applyingAutoAdjust(
                    it.estimateAutoAdjust(photo.file, before, photo.inputKind), before, isRaw = false,
                )
            }
            assertNotEquals("The pending auto-adjust result would change edits", before, computed)
            val persisted = EditStore(File(context.filesDir, "edits")).readState(photo.identity, isX3f = false)
            (field(model, "queue") as RenderQueue<*, *>).performAfterPending {
                entered.countDown(); check(release.await(30, TimeUnit.SECONDS))
            }
            assertTrue(entered.await(5, TimeUnit.SECONDS))
            main { model.autoAdjust(); model.onBackground() }
            release.countDown()
            await { !model.state.value.autoAdjusting && !model.state.value.rendering && !model.state.value.committingAdjustments }
            assertNull(model.state.value.error)
            assertEquals(before, model.state.value.edits)
            assertEquals(persisted, EditStore(File(context.filesDir, "edits")).readState(photo.identity, isX3f = false))
        } finally { release.countDown(); main { owner.clear() }; source.delete() }
    }

    @Test fun nativeAutoAdjustMatchesFullSizeAcrossPreviewEdgesAndHandlesBayerDng() {
        val textured = File(context.cacheDir, "auto-adjust-textured-${UUID.randomUUID()}.jpg")
        val dng = File(context.cacheDir, "auto-adjust-bayer-${UUID.randomUUID()}.dng")
        try {
            val w = 1200; val h = 900
            val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
            for (y in 0 until h) {
                for (x in 0 until w) {
                    val fx = x.toDouble() / (w - 1)
                    val fy = y.toDouble() / (h - 1)
                    val stripe = if (x % 3 == 0) 1.0 else 0.0
                    val checker = if (((x / 2) + (y / 2)) and 1 == 0) 1.0 else 0.0
                    val base = 0.05 + 0.16 * fx + 0.10 * fy
                    val r = ((base * (0.72 + 0.65 * stripe)) * 255.0).toInt().coerceIn(0, 255)
                    val g = ((base * (0.88 + 0.55 * checker)) * 255.0).toInt().coerceIn(0, 255)
                    val b = ((base * (0.66 + 0.70 * (1.0 - checker))) * 255.0).toInt().coerceIn(0, 255)
                    bmp.setPixel(x, y, (0xff shl 24) or (r shl 16) or (g shl 8) or b)
                }
            }
            textured.outputStream().use { bmp.compress(Bitmap.CompressFormat.JPEG, 95, it) }
            bmp.recycle()
            instrumentation.context.assets.open("bayer-demosaic.dng").use { from ->
                dng.outputStream().use { from.copyTo(it) }
            }

            val defaults = com.rawlab.android.settings.EditSettings()
            val cold = com.rawlab.android.engine.NativeProcessor(com.rawlab.android.engine.NativeProcessor.CPU).use {
                it.estimateAutoAdjust(textured, defaults, com.rawlab.android.format.PhotoInputKind.RASTER)
            }
            val afterEdge380 = com.rawlab.android.engine.NativeProcessor(com.rawlab.android.engine.NativeProcessor.CPU).use {
                it.preview(textured, null, defaults, 380, false, com.rawlab.android.format.PhotoInputKind.RASTER)
                it.estimateAutoAdjust(textured, defaults, com.rawlab.android.format.PhotoInputKind.RASTER)
            }
            val afterEdge720 = com.rawlab.android.engine.NativeProcessor(com.rawlab.android.engine.NativeProcessor.CPU).use {
                it.preview(textured, null, defaults, 720, false, com.rawlab.android.format.PhotoInputKind.RASTER)
                it.estimateAutoAdjust(textured, defaults, com.rawlab.android.format.PhotoInputKind.RASTER)
            }
            assertEquals(cold, afterEdge380)
            assertEquals(cold, afterEdge720)

            com.rawlab.android.engine.NativeProcessor(com.rawlab.android.engine.NativeProcessor.CPU).use { processor ->
                val rawClean = processor.estimateAutoAdjust(dng, defaults, com.rawlab.android.format.PhotoInputKind.RAW)
                val rawDirty = processor.estimateAutoAdjust(
                    dng,
                    defaults.copy(exposure = 2.0f, contrast = 1.4f, highlights = 0.5f, shadows = -0.3f),
                    com.rawlab.android.format.PhotoInputKind.RAW,
                )
                assertEquals(rawClean, rawDirty)
            }
        } finally {
            textured.delete()
            dng.delete()
        }
    }

    @Test fun completedPreviewIsCachedAfterDelayedSave() {
        val source = fixture(); val owner = ViewModelStore(); val delay = AtomicBoolean(false)
        val entered = CountDownLatch(1); val release = CountDownLatch(1)
        val cached = CountDownLatch(1)
        val scope = kotlinx.coroutines.CoroutineScope(kotlinx.coroutines.Dispatchers.Default)
        var observer: kotlinx.coroutines.Job? = null
        try {
            lateinit var model: EditorViewModel
            main {
                model = EditorViewModel(context.applicationContext as Application, editStoreFactory = { directory ->
                    EditStore(directory) { from, to ->
                        if (delay.get()) { entered.countDown(); check(release.await(30, TimeUnit.SECONDS)) }
                        Files.move(from.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING)
                    }
                }); owner.put("editor", model); model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source))
            }
            ready(model)
            val identity = model.state.value.photo!!.identity
            observer = scope.launch(start = kotlinx.coroutines.CoroutineStart.UNDISPATCHED) {
                com.rawlab.android.photo.EditedPhotoPreviews.ready.first { it == identity }
                cached.countDown()
            }
            delay.set(true)
            main { model.edit(model.state.value.edits.copy(exposure = 1f)) }
            assertTrue(entered.await(5, TimeUnit.SECONDS))
            await { model.state.value.exact && !model.state.value.rendering }
            assertEquals("The effect frame completes before persistence", 1L, cached.count)
            release.countDown()
            assertTrue("The successful save seeds the completed frame without another render", cached.await(15, TimeUnit.SECONDS))
        } finally { release.countDown(); observer?.cancel(); main { owner.clear() }; source.delete() }
    }
    @Test fun resetSaveFailureSurvivesLatePreview() {
        val source = fixture(); val owner = ViewModelStore(); val fail = AtomicBoolean(false)
        val renderRelease = CountDownLatch(1)
        try {
            lateinit var model: EditorViewModel
            main {
                model = EditorViewModel(context.applicationContext as Application, editStoreFactory = { directory ->
                    EditStore(directory) { from, to ->
                        if (fail.get()) error("injected reset save failure")
                        Files.move(from.toPath(), to.toPath(), StandardCopyOption.REPLACE_EXISTING)
                    }
                }); owner.put("editor", model); model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source))
            }
            ready(model)
            main { model.edit(model.state.value.edits.copy(exposure = .5f)) }; ready(model)
            assertEquals(EditSaveState.SAVED, model.state.value.saveState)
            @Suppress("UNCHECKED_CAST") val render = field(model, "queue") as RenderQueue<Work, WorkResult>
            val entered = CountDownLatch(1)
            render.performAfterPending { entered.countDown(); check(renderRelease.await(30, TimeUnit.SECONDS)) }
            assertTrue(entered.await(5, TimeUnit.SECONDS)); fail.set(true)
            main { assertTrue(model.commitReset(model.prepareReset(EditorResetScope.Tool(2)).prepared!!)) }
            await { !model.state.value.committingAdjustments }
            assertEquals(EditSaveState.FAILED, model.state.value.saveState)
            renderRelease.countDown(); await { !model.state.value.rendering }
            assertEquals(EditSaveState.FAILED, model.state.value.saveState)
        } finally { renderRelease.countDown(); main { owner.clear() }; source.delete() }
    }
    @Test fun blockedPreflightDoesNotBlockSavingAndCloseCancelsItsTargets() {
        val source = fixture(); val target = fixture(); val owner = ViewModelStore()
        val entered = CountDownLatch(1); val release = CountDownLatch(1)
        try {
            lateinit var model: EditorViewModel
            main { model = EditorViewModel(context.applicationContext as Application); owner.put("editor", model)
                model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            ready(model)
            lateinit var payload: AdjustmentPayload
            main { payload = model.copyAdjustments(AdjustmentScope.All)!! }
            val blocker = Thread { synchronized(model.storage) { entered.countDown(); release.await(90, TimeUnit.SECONDS) } }.apply { start() }
            assertTrue(entered.await(5, TimeUnit.SECONDS))
            val root = model.state.value.photo!!.file.parentFile!!
            val before = root.listFiles()!!.toSet()
            main { model.prepareAdjustmentPaste(payload, listOf(Uri.fromFile(target))); model.edit(model.state.value.edits.copy(exposure = .75f)) }
            await(5000) { !model.state.value.committingAdjustments }
            assertEquals(EditSaveState.SAVED, model.state.value.saveState)
            main { model.closeAdjustmentOperation() }
            release.countDown(); blocker.join(5000)
            val preparation = model.adjustmentPreparationQueue
            val drained = CountDownLatch(1); preparation.submit({}) { drained.countDown() }
            assertTrue(drained.await(10, TimeUnit.SECONDS)); main {}
            assertNull(model.adjustmentTransfer.value.prepared)
            assertFalse(model.adjustmentTransfer.value.preparing)
            assertEquals(before, root.listFiles()!!.toSet())
        } finally { release.countDown(); main { owner.clear() }; source.delete(); target.delete() }
    }
    @Test fun lookImportWaitsForBusyCommitAndThenSavesAndRenders() {
        val source = fixture(); val owner = ViewModelStore()
        val look = File(context.cacheDir, "busy-${UUID.randomUUID()}.cube").apply {
            writeText("#Gamma:F-Log2 to Synthetic Look\n#Gamut:F-Gamut to ITU-R BT.709\nLUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n")
        }
        var release: CountDownLatch? = null
        try {
            lateinit var model: EditorViewModel
            main { model = EditorViewModel(context.applicationContext as Application); owner.put("editor", model)
                model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }; ready(model)
            release = block(queue(model))
            main { model.edit(model.state.value.edits.copy(exposure = .3f)); model.importLook(Uri.fromFile(look)) }
            val lookQueue = model.lookQueue
            val loaded = CountDownLatch(1); lookQueue.performAfterPending { loaded.countDown() }
            assertTrue(loaded.await(10, TimeUnit.SECONDS)); main {}
            release.countDown()
            try { await { model.state.value.canExport && model.state.value.edits.film != "neutral" } }
            catch (error: AssertionError) { throw AssertionError("look state: " + model.state.value.copy(preview=null), error) }
            val state = model.state.value
            assertNull(state.error)
            assertEquals(EditSaveState.SAVED, state.saveState)
            assertEquals(state.edits.film, EditStore(File(context.filesDir, "edits")).load(state.photo!!.identity)!!.film)
        } finally { release?.countDown(); main { owner.clear() }; source.delete(); look.delete() }
    }
    @Test fun collectionRemovalDefersDeletionUntilCommitStopsUsingCopies() {
        val source = fixture(); val target = fixture(); val owner = ViewModelStore()
        var release: CountDownLatch? = null
        try {
            lateinit var model: EditorViewModel
            main { model = EditorViewModel(context.applicationContext as Application); owner.put("editor", model)
                model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }; ready(model)
            val collection = model.collections
            main { collection.add(listOf(Uri.fromFile(target))) }
            await { !collection.state.value.busy }
            val imported = collection.photo(Uri.fromFile(target).toString())!!.file
            release = block(queue(model))
            main { model.edit(model.state.value.edits.copy(exposure = .4f)); collection.remove(Uri.fromFile(target).toString()) }
            assertTrue(imported.exists())
            release.countDown(); await { !model.state.value.committingAdjustments }
            assertFalse("retired collection copy must be released after the commit", imported.exists())
        } finally { release?.countDown(); main { owner.clear() }; source.delete(); target.delete() }
    }
    @Test fun cancelledPreflightStopsBetweenTargetsAndDeletesItsImportedCopy() {
        val source = fixture(); val first = fixture(); val second = fixture(); val owner = ViewModelStore()
        try {
            lateinit var model: EditorViewModel
            main { model = EditorViewModel(context.applicationContext as Application); owner.put("editor", model)
                model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }; ready(model)
            lateinit var payload: AdjustmentPayload
            main { payload = model.copyAdjustments(AdjustmentScope.All)!! }
            val root = model.state.value.photo!!.file.parentFile!!
            val before = root.listFiles()!!.toSet()
            var checkedTargets = 0
            val work = AdjustmentPreparationWork(UUID.randomUUID(), payload, listOf(Uri.fromFile(first), Uri.fromFile(second)),
                model.state.value.photo, { true }, validateCollection = { checkedTargets++ })
            val preparation = EditorAdjustmentPreparation(context, model.storage,
                field(model, "editStore") as com.rawlab.android.editor.storage.EditorEditStore)
            val result = runCatching { preparation.prepare(work) { checkedTargets > 0 } }
            assertTrue(result.exceptionOrNull() is java.util.concurrent.CancellationException)
            assertEquals(1, checkedTargets)
            assertEquals(before, root.listFiles()!!.toSet())
        } finally { main { owner.clear() }; source.delete(); first.delete(); second.delete() }
    }
    @Test fun busyPasteReportsFailureAndClosedCommitReleasesOwnedCopy() {
        val source = fixture(); val target = fixture(); val owner = ViewModelStore()
        var release: CountDownLatch? = null
        try {
            lateinit var model: EditorViewModel
            main { model = EditorViewModel(context.applicationContext as Application); owner.put("editor", model)
                model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }; ready(model)
            main { model.edit(model.state.value.edits.copy(exposure = .6f)) }; ready(model)
            main { model.prepareAdjustmentPaste(model.copyAdjustments(AdjustmentScope.All)!!, listOf(Uri.fromFile(target))) }
            await { model.adjustmentTransfer.value.prepared != null }
            val prepared = model.adjustmentTransfer.value.prepared!!
            val owned = model.adjustmentOwnedFiles.values.toList()
            assertEquals(1, owned.size); assertTrue(owned.single().exists())
            release = block(queue(model))
            var calls = 0
            main {
                model.edit(model.state.value.edits.copy(exposure = .8f))
                model.applyAdjustmentPaste(prepared) { calls++; assertTrue(it.all { result -> result.status == AdjustmentStatus.FAILED }) }
            }
            assertEquals("busy operation must complete its callback", 1, calls)
            release.countDown(); ready(model)
            release = block(queue(model))
            main { model.applyAdjustmentPaste(prepared); model.closeAdjustmentOperation() }
            assertTrue("copy must stay alive until commit completes", owned.single().exists())
            release.countDown(); await { !model.state.value.committingAdjustments }
            assertFalse("closed operation must release its copy", owned.single().exists())
            assertNull(model.adjustmentTransfer.value.prepared)
        } finally { release?.countDown(); main { owner.clear() }; source.delete(); target.delete() }
    }

    @Test fun retryAfterInitialEditStoreFailureRestoresSavedRecordInsteadOfDefaults() {
        val source = fixture()
        val identity = com.rawlab.android.settings.PhotoIdentity(Uri.fromFile(source).toString())
        val directory = File(context.filesDir, "edits")
        val saved = com.rawlab.android.settings.EditSettings(exposure = .65f)
        EditStore(directory).save(identity, saved)
        val opens = AtomicInteger(1)
        val owner = ViewModelStore()
        try {
            lateinit var model: EditorViewModel
            main {
                model = EditorViewModel(context.applicationContext as Application, editStoreFactory = { path ->
                    if (opens.getAndDecrement() > 0) throw IOException("injected edit store open failure")
                    EditStore(path)
                })
                owner.put("editor", model); model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source))
            }
            importedAfterUnavailableStore(model)
            assertNotEquals(saved.exposure, model.state.value.edits.exposure)
            main { model.onBackground() }
            await { !model.state.value.committingAdjustments }
            assertEquals(saved, EditStore(directory).load(identity))
            assertFalse(callbackResult<Boolean> { model.resolveCollectionDraft(false, it) })
            assertEquals(saved, EditStore(directory).load(identity))
            assertEquals(com.rawlab.android.i18n.AppStrings.text(com.rawlab.android.R.string.edit_store_unavailable), model.state.value.saveError)
            assertEquals(com.rawlab.android.i18n.AppStrings.text(com.rawlab.android.R.string.collection_source_changed),
                collectionMessage(com.rawlab.android.settings.PhotoChangedException().message!!))
            assertTrue(callbackResult<Boolean> { model.retrySave(it) })
            await { model.state.value.canExport && model.state.value.edits.exposure == saved.exposure }
            assertEquals(saved, EditStore(directory).load(identity))
            assertTrue(model.adjustmentTransactions.isEmpty())
        } finally {
            main { owner.clear() }; EditStore(directory).reset(identity); source.delete()
        }
    }

    @Test fun retryAfterUnsavedEditRecoversRecordSavesParametersAndUndoRestoresIt() {
        val source = fixture()
        val identity = com.rawlab.android.settings.PhotoIdentity(Uri.fromFile(source).toString())
        val directory = File(context.filesDir, "edits")
        val saved = com.rawlab.android.settings.EditSettings(exposure = -.35f)
        EditStore(directory).save(identity, saved)
        val opens = AtomicInteger(1)
        val owner = ViewModelStore()
        try {
            lateinit var model: EditorViewModel
            main {
                model = EditorViewModel(context.applicationContext as Application, editStoreFactory = { path ->
                    if (opens.getAndDecrement() > 0) throw IOException("injected edit store recovery failure")
                    EditStore(path)
                })
                owner.put("editor", model); model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source))
            }
            importedAfterUnavailableStore(model)
            main { model.edit(model.state.value.edits.copy(exposure = 1.15f)) }
            await { model.state.value.saveState == EditSaveState.FAILED && !model.state.value.rendering &&
                !model.state.value.committingAdjustments && model.state.value.edits.exposure == 1.15f }
            assertEquals(saved, EditStore(directory).load(identity))
            assertTrue(callbackResult<Boolean> { model.retrySave(it) })
            await { model.state.value.canExport && model.state.value.edits.exposure == 1.15f }
            assertEquals(1.15f, EditStore(directory).load(identity)!!.exposure)
            assertEquals(1, model.adjustmentTransactions.size)
            val undone = callbackResult<List<AdjustmentOutcome>> { model.undoAdjustment(it) }
            assertEquals(AdjustmentStatus.APPLIED, undone.single().status)
            await { model.state.value.canExport && model.state.value.edits.exposure == saved.exposure }
            assertEquals(saved, EditStore(directory).load(identity))
        } finally {
            main { owner.clear() }; EditStore(directory).reset(identity); source.delete()
        }
    }

    @Test fun retryCannotReplaceCorruptEditRecordAfterInitialStoreFailure() {
        val source = fixture()
        val identity = com.rawlab.android.settings.PhotoIdentity(Uri.fromFile(source).toString())
        val isolatedDir = File(context.cacheDir, "corrupt-edit-${UUID.randomUUID()}").apply { mkdirs() }
        val record = File(isolatedDir, "edits.properties")
        val encoded = java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(identity.value.toByteArray())
        record.writeText("format.version=1\nrecord.$encoded.values=v2:not-a-structured-edit\n")
        val corrupt = record.readBytes()
        val opens = AtomicInteger(1)
        val owner = ViewModelStore()
        try {
            lateinit var model: EditorViewModel
            main {
                model = EditorViewModel(context.applicationContext as Application, editStoreFactory = { _ ->
                    if (opens.getAndDecrement() > 0) throw IOException("injected edit store open failure")
                    EditStore(isolatedDir)
                })
                owner.put("editor", model); model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source))
            }
            importedAfterUnavailableStore(model)
            assertFalse(callbackResult<Boolean> { model.retrySave(it) })
            await { model.state.value.saveState == EditSaveState.FAILED && !model.state.value.committingAdjustments }
            assertArrayEquals(corrupt, record.readBytes())
            val thrown = assertThrows(com.rawlab.android.settings.UnusableEditRecordException::class.java) {
                EditStore(isolatedDir).readState(identity, isX3f = false)
            }
            assertTrue(thrown.message.orEmpty().contains("not-a-structured-edit"))
        } finally {
            main { owner.clear() }
            isolatedDir.deleteRecursively()
            source.delete()
        }
    }
}
