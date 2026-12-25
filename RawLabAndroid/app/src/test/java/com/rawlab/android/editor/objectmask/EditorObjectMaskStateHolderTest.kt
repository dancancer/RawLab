package com.rawlab.android.editor.objectmask

import android.graphics.Bitmap
import com.rawlab.android.R
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorViewModel
import com.rawlab.android.editor.EditorViewModelTestHarness
import com.rawlab.android.editor.TestBitmaps
import com.rawlab.android.engine.AiModelStore
import com.rawlab.android.engine.ObjectMaskCalls
import com.rawlab.android.engine.ObjectMaskEngine
import com.rawlab.android.engine.ObjectMaskNativeResult
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectMaskCalls
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.engine.SubjectMaskNativeResult
import com.rawlab.android.engine.TestModelArchive
import com.rawlab.android.engine.TestModelServer
import com.rawlab.android.settings.*
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.runBlocking
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.ByteBuffer
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import kotlin.coroutines.CoroutineContext

/** 真实 EditorViewModel + Draft + Overlay + ModelStore，仅替身原生 SAM 调用，验证 Holder 全场景。 */
class EditorObjectMaskStateHolderTest {
    private class ScriptedCalls : ObjectMaskCalls {
        private val nextHandle = AtomicInteger(1)
        val openCount = AtomicInteger(0)
        val selectCount = AtomicInteger(0)
        val refineCount = AtomicInteger(0)
        val idleCount = AtomicInteger(0)
        val closeCount = AtomicInteger(0)
        val lastRefineDirs = CopyOnWriteArrayList<List<String?>>()

        @Volatile var available = true
        @Volatile var openOutcome = 0
        @Volatile var selectHandler: (Long, FloatArray?, FloatArray?, IntArray?, ByteBuffer) -> ObjectMaskNativeResult =
            { _, _, _, _, _ -> coarseResult("AAAA", "sam2.1-small/object/1") }
        @Volatile var refineHandler: (Long, FloatArray?, FloatArray?, IntArray?, Array<String?>, Int, ByteBuffer) -> ObjectMaskNativeResult =
            { _, _, _, _, _, _, _ -> fineResult("BBBB", "sam2.1-small/object/1;edge=sam", edge = 1) }

        override fun available() = available
        override fun catalogKey() = "object-mask-onnx-mixed"
        override fun open(bitmap: Bitmap, width: Int, height: Int, modelDirectory: String?, cancelled: ByteBuffer): ObjectMaskNativeResult {
            openCount.incrementAndGet()
            return if (openOutcome == 0) ObjectMaskNativeResult(nextHandle.getAndIncrement().toLong(), 0, 0, 0, 0, null, null, null, null, null)
            else ObjectMaskNativeResult(0L, openOutcome, 0, 0, 0, null, null, null, null, "open-err")
        }

        override fun select(handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?, cancelled: ByteBuffer): ObjectMaskNativeResult {
            selectCount.incrementAndGet()
            return selectHandler(handle, box, pointCoords, pointAdds, cancelled)
        }

        override fun refine(
            handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?,
            fineDirectories: Array<String?>, fineLevel: Int, freePixels: Long, freeChars: Long, cancelled: ByteBuffer,
        ): ObjectMaskNativeResult {
            refineCount.incrementAndGet()
            lastRefineDirs += fineDirectories.toList()
            return refineHandler(handle, box, pointCoords, pointAdds, fineDirectories, fineLevel, cancelled)
        }

        override fun idle(handle: Long) { idleCount.incrementAndGet() }
        override fun close(handle: Long) { closeCount.incrementAndGet() }
    }

    private inner class Scene(
        installedObjectModel: Boolean = true,
        damageObjectModel: Boolean = false,
        settleDelayMs: Long = 60L,
    ) : AutoCloseable {
        val harness = EditorViewModelTestHarness()
        val calls = ScriptedCalls()
        val overlayKeys = CopyOnWriteArrayList<Pair<String?, List<String?>>>()
        private val main = harness.onMain { Thread.currentThread() }
        val scope = CoroutineScope(SupervisorJob() + object : CoroutineDispatcher() {
            override fun isDispatchNeeded(context: CoroutineContext) = Thread.currentThread() !== main
            override fun dispatch(context: CoroutineContext, block: Runnable) {
                runCatching { harness.mainExecutor.execute(block) }
            }
        })

        val archive = TestModelArchive(mapOf("manifest.json" to "{}".toByteArray(), "encoder.onnx" to "sam-weights-data".toByteArray()))
        val modelRoot = File(harness.root, "AiModels/object")
        val server = TestModelServer(archive.bytes)
        val objectStore = AiModelStore(modelRoot, archive.catalog(server.url, 0), TestModelArchive.KEY, allowLoopbackHttp = true).also { store ->
            if (installedObjectModel) {
                runBlocking { store.download() }
                if (damageObjectModel) {
                    val dir = store.installedDirectory()!!
                    val file = File(dir, "encoder.onnx")
                    file.writeBytes("Z".repeat(file.length().toInt()).toByteArray())
                }
            }
        }
        val subjectStores = SubjectLevel.entries.map { level ->
            AiModelStore(File(harness.root, "AiModels/subject-$level"), archive.catalog("http://127.0.0.1:1/m.tar.gz", 0), TestModelArchive.KEY, allowLoopbackHttp = true)
        }
        val model = harness.onMain {
            EditorViewModel(
                harness.app,
                harness.createDependencies(
                    editorScope = scope,
                    subjectEngineFactory = {
                        SubjectMaskEngine(
                            object : SubjectMaskCalls {
                                override fun available() = true
                                override fun detect(b: Bitmap, w: Int, h: Int, l: Int, box: FloatArray?, d: Array<String?>, c: ByteBuffer) =
                                    SubjectMaskNativeResult(1, l, 0, 0, null, null, null)
                            },
                            subjectStores,
                        )
                    },
                    objectEngineFactory = { subjectEngine, level ->
                        ObjectMaskEngine(
                            calls,
                            objectStore,
                            fineDirectories = {
                                Array(SubjectLevel.entries.size) { idx ->
                                    subjectEngine?.model(SubjectLevel.entries[idx])?.installedDirectory()?.path
                                }
                            },
                            fineLevel = level,
                        )
                    },
                    objectSettleDelayMs = settleDelayMs,
                    subjectPictureRenderer = { _, _ -> TestBitmaps.stub() },
                    maskOverlayRenderer = { edits, key ->
                        overlayKeys += key.layerId to edits.localMasks.layers.flatMap { it.components }.map { it.raster?.data }
                        TestBitmaps.stub()
                    },
                ),
            )
        }
        val holder get() = model.objectMask
        val ui get() = harness.onMain { holder.state.value }
        val draft get() = harness.onMain { model.state.value.draft!! }
        val layers get() = draft.value.localMasks.layers

        init {
            openPhoto("photo1.raw")
            harness.onMain { model.subjectMask.setWindowReady(true) }
            openMaskTool()
            await("object mask available") { ui.available }
        }

        fun openPhoto(name: String) {
            harness.onMain { model.importPhoto(harness.createTempPhoto(name).second) }
            harness.awaitState(model) { it.canBeginDraft && it.photo?.name == name }
        }

        fun openMaskTool() {
            harness.awaitState(model) { it.canBeginDraft }
            harness.onMain { model.beginDraft(AdjustmentGroup.LOCAL_MASKS) }
            harness.awaitState(model) { it.draft?.group == AdjustmentGroup.LOCAL_MASKS }
        }

        fun ui(vararg steps: () -> Unit) = steps.forEach { harness.onMain(it) }

        fun await(what: String, condition: () -> Boolean) {
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
            while (!condition()) {
                if (System.nanoTime() > deadline) fail("$what; ui=$ui, layers=${layers.size}")
                Thread.sleep(5)
            }
        }

        fun openObjectReady() {
            ui({ holder.open() })
            await("ready to draw") { ui.isOpen && ui.hint == ObjectSelectState.Hint.Draw }
        }

        override fun close() {
            ui({ holder.onCleared() })
            scope.cancel()
            server.close()
            harness.close()
        }
    }

    @Test
    fun oneLayerOneUndoStepAndNewLayerOverlaySelectedAfterDoneUndoRedo() = Scene().use { s ->
        // 放一个旧图层，关闭蒙版叠加，验证工具打开仍展示临时选区，Done 后切到新图层且仅 1 步撤销。
        val oldLayer = LocalMaskLayer(id = "old", components = listOf(LocalMaskComponent(id = "old-r", kind = MaskComponentKind.RASTER, raster = RasterMask(4, 4, "CCCC"))))
        s.ui({
            val d = s.model.state.value.draft!!
            s.model.updateWorkspaceDraft(
                d.update(d.value.copy(localMasks = LocalMaskStackSettings(listOf(oldLayer))))
                    .withMaskSelection("old", "old-r", "raster", overlayVisible = false),
            )
        })
        val before = s.draft
        s.openObjectReady()
        s.overlayKeys.clear()

        s.ui({ s.holder.draw(ObjectBox(0.1, 0.2, 0.6, 0.8)) })
        s.await("refined") { s.calls.refineCount.get() >= 1 && s.ui.canFinish }
        assertTrue("overlay rendered even with maskOverlayVisible=false", s.overlayKeys.any { it.first == "__object_select_preview__" })
        assertTrue("BiRefNet directories are all null; SAM refine used", s.calls.lastRefineDirs.last().all { it == null })

        // 工具内撤销应先退一步，不动照片草稿。
        s.ui({ s.holder.click(0.3, 0.3, null) })
        s.await("point added") { s.ui.prompt.points.size == 1 }
        s.ui({ s.model.undoDraft() })
        s.await("stepped back in tool") { s.ui.prompt.points.isEmpty() && s.ui.isOpen }
        assertEquals("draft untouched while stepping back inside tool", before.value, s.draft.value)

        // 先打开蒙版叠加以便观察 Done 后渲染的新图层覆盖图。
        s.ui({ s.model.updateWorkspaceDraft(s.draft.withMaskSelection(overlayVisible = true)) })
        s.overlayKeys.clear()
        s.ui({ s.holder.finish() })
        s.await("new layer written") { !s.ui.isOpen && s.layers.size == 2 }

        val added = s.layers.last()
        assertEquals(s.harness.onMain { s.model.session.strings.text(R.string.object_layer_name) }, added.name)
        assertEquals("new layer selected in same update", added.id, s.draft.activeMaskLayerId)
        assertEquals("exactly one undo step", before.undoSteps.size + 1, s.draft.undoSteps.size)
        assertNull("no edgesNotRefined notice for EDGE_SAM", s.ui.closedNotice)
        s.await("overlay switched to new layer") { s.overlayKeys.any { it.first == added.id } }
        assertFalse("overlay never flashed the old layer after Done", s.overlayKeys.any { it.first == "old" })

        // Undo 回到旧图层，Redo 恢复新图层。
        s.ui({ s.model.undoDraft() })
        s.await("undo back to 1 layer") { s.layers.size == 1 && s.draft.activeMaskLayerId == "old" }
        s.ui({ s.model.redoDraft() })
        s.await("redo restores object layer") { s.layers.size == 2 && s.draft.activeMaskLayerId == added.id }
    }

    @Test
    fun doneDuringRefineWritesOnceAndCancelLeavesDraftUnchanged() = Scene(settleDelayMs = 40L).use { s ->
        val gate = CountDownLatch(1)
        val started = CountDownLatch(1)
        s.calls.refineHandler = { _, _, _, _, _, _, _ ->
            started.countDown()
            gate.await(5, TimeUnit.SECONDS)
            fineResult("DDDD", "sam2.1-small/object/1;edge=sam", edge = 1)
        }
        val before = s.draft
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.2, 0.2, 0.7, 0.7)) })
        assertTrue(started.await(5, TimeUnit.SECONDS))
        s.ui({ s.holder.finish() }, { s.holder.finish() })
        gate.countDown()
        s.await("written once") { !s.ui.isOpen && s.layers.size == 1 }
        Thread.sleep(150)
        assertEquals("still only one layer", 1, s.layers.size)
        assertEquals("refine ran only once", 1, s.calls.refineCount.get())

        // Cancel 保留草稿不变。
        val afterFirst = s.draft.value
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.4, 0.4)) })
        s.ui({ s.holder.cancel() })
        s.await("tool closed") { !s.ui.isOpen }
        assertEquals(afterFirst, s.draft.value)
        assertNotEquals(before.value, afterFirst)
    }

    @Test
    fun lateResultsAfterNewBoxLensChangeReopenAndOtherPhotoAreIgnored() = Scene(settleDelayMs = 5000L).use { s ->
        val firstGate = CountDownLatch(1)
        val firstStarted = CountDownLatch(1)
        s.calls.selectHandler = { _, _, _, _, _ ->
            if (s.calls.selectCount.get() == 1) {
                firstStarted.countDown()
                firstGate.await(5, TimeUnit.SECONDS)
                coarseResult("AAAA", "stale-1")
            } else {
                coarseResult("BBBB", "fresh-2")
            }
        }
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.5, 0.5)) })
        assertTrue(firstStarted.await(5, TimeUnit.SECONDS))
        // 画新框，再放行旧结果：最终覆盖图必须是 fresh-2，不是 stale-1。
        s.ui({ s.holder.draw(ObjectBox(0.4, 0.4, 0.9, 0.9)) })
        firstGate.countDown()
        s.await("fresh selection applied") { s.holder.activeSelectionRaster?.source == "fresh-2" }

        // 改镜头校正：旧步骤清空、提示 photoChanged、会话重开。
        val opensBefore = s.calls.openCount.get()
        s.ui({
            val cur = s.model.state.value
            val nextEdits = cur.edits.copy(lens = cur.edits.lens.copy(distortion = true))
            s.model.session.mutable.value = cur.copy(edits = nextEdits, draft = cur.draft?.update(nextEdits))
        })
        s.await("reopened on lens change") { s.calls.openCount.get() > opensBefore && s.ui.prompt.isEmpty }
        assertEquals(ObjectSelectState.Hint.NoticeHint(ObjectSelectState.Notice.PHOTO_CHANGED), s.ui.hint)

        // 换照片（离开草稿并打开新照片）：工具关闭，不写入任何图层。
        s.ui({ s.model.discardDraft() })
        s.openPhoto("photo2.raw")
        s.await("closed on photo switch") { !s.ui.isOpen }
        assertEquals(0, s.harness.onMain { s.model.state.value.edits.localMasks.layers.size })
    }

    @Test
    fun backgroundAndMemoryPressureKeepStepsAndAllowContinuing() = Scene(settleDelayMs = 5000L).use { s ->
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.2, 0.2, 0.6, 0.6)) })
        s.await("selection ready") { s.holder.activeSelectionRaster != null }

        s.ui({ s.model.setEditorActive(false) })
        s.await("idled on background") { s.calls.idleCount.get() >= 1 }
        assertTrue("tool stays open across background", s.ui.isOpen)
        assertNotNull("box kept across background", s.ui.prompt.box)

        s.ui({ s.model.setEditorActive(true) })
        s.ui({ s.holder.onMemoryPressure(inForeground = true) })
        s.ui({ s.holder.click(0.3, 0.3, null) })
        s.await("can continue adding points after resume") { s.ui.prompt.points.size == 1 && s.holder.activeSelectionRaster != null }
    }

    @Test
    fun fullStackIsReportedBeforeWorkAndDamagedModelStaysOpen() {
        Scene().use { s ->
            val sixteen = List(LocalMaskConstants.MAX_LAYERS) { LocalMaskLayer(id = "l$it") }
            s.ui({
                val d = s.draft
                s.model.updateWorkspaceDraft(d.update(d.value.copy(localMasks = LocalMaskStackSettings(sixteen))))
            })
            s.ui({ s.holder.open() })
            s.await("stack full notice") { s.ui.closedNotice == ObjectSelectState.Notice.STACK_FULL }
            assertFalse("tool did not open when stack is full", s.ui.isOpen)
            assertEquals("no native open ran", 0, s.calls.openCount.get())
        }

        Scene(installedObjectModel = true, damageObjectModel = true).use { s ->
            s.ui({ s.holder.open() })
            s.await("damaged model prompts redownload without closing") {
                s.ui.isOpen && s.ui.hint == ObjectSelectState.Hint.ModelMissing && s.ui.damagedModel
            }
            assertNull("damaged model package removed", s.objectStore.installedDirectory())
            // 重新下载后自动继续打开。
            s.ui({ s.holder.download() })
            s.await("re-downloaded and ready") { s.ui.isOpen && s.ui.hint == ObjectSelectState.Hint.Draw }
        }
    }

    @Test
    fun removingAiModelsWaitsForInFlightObjectRefine() = Scene(settleDelayMs = 30L).use { s ->
        val started = CountDownLatch(1)
        val gate = CountDownLatch(1)
        s.calls.refineHandler = { _, _, _, _, _, _, _ ->
            started.countDown()
            gate.await(5, TimeUnit.SECONDS)
            fineResult("EEEE", "sam2.1-small/object/1;edge=sam", edge = 1)
        }
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.5, 0.5)) })
        assertTrue(started.await(5, TimeUnit.SECONDS))
        // 关闭工具（触发 cancel + idle），在 refine 还没退出时从设置页删模型：必须等后台线程完成。
        s.ui({ s.holder.cancel() })
        var removed = false
        val deleter = Thread {
            runBlocking { s.model.removeAiModels() }
            removed = true
        }
        deleter.start()
        Thread.sleep(80)
        assertFalse("must not delete model files while refine is still running", removed)
        gate.countDown()
        deleter.join(5_000)
        assertTrue(removed)
        assertEquals(0L, runBlocking { s.model.aiModelBytes() })
    }

    companion object {
        private fun coarseResult(data: String, source: String) = ObjectMaskNativeResult(
            0L, 0, 0, 2, 1, floatArrayOf(0f, 0f, 1f, 1f), data, source, byteArrayOf(255.toByte(), 0), null,
        )

        private fun fineResult(data: String, source: String, edge: Int) = ObjectMaskNativeResult(
            0L, 0, edge, 2, 1, floatArrayOf(0f, 0f, 1f, 1f), data, source, byteArrayOf(255.toByte(), 0), null,
        )
    }
}
