package com.rawlab.android.editor.objectmask

import android.content.ComponentCallbacks2
import android.graphics.Bitmap
import com.rawlab.android.R
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorViewModel
import com.rawlab.android.editor.EditorViewModelTestHarness
import com.rawlab.android.editor.SubjectMaskNotice
import com.rawlab.android.editor.SubjectMaskPhase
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
        subjectModelUrl: String = "http://127.0.0.1:1/m.tar.gz",
    ) : AutoCloseable {
        val harness = EditorViewModelTestHarness()
        val calls = ScriptedCalls()
        val subjectFound = AtomicInteger(0)
        /** 没有主体模型时识别返回什么，默认是要先下载。 */
        @Volatile var subjectOutcome = 3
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
            AiModelStore(File(harness.root, "AiModels/subject-$level"), archive.catalog(subjectModelUrl, 0), TestModelArchive.KEY, allowLoopbackHttp = true)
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
                                override fun detect(b: Bitmap, w: Int, h: Int, l: Int, d: Array<String?>, c: ByteBuffer) =
                                    if (d[l] == null) SubjectMaskNativeResult(subjectOutcome, l, 0, 0, null, null, null)
                                    else SubjectMaskNativeResult(0, l, 2, 1, "FFFF", "birefnet-768/subject/1", null).also { subjectFound.incrementAndGet() }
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
                        overlayEdits += edits
                        overlayKeys += key.layerId to edits.localMasks.layers.flatMap { it.components }.map { it.raster?.data }
                        TestBitmaps.stub()
                    },
                ),
            )
        }
        val overlayEdits = CopyOnWriteArrayList<EditSettings>()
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
    fun leavingTheAppKeepsTheStepsWhenTheSystemAsksForMemory() = Scene(settleDelayMs = 5000L).use { s ->
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.2, 0.2, 0.6, 0.6)) }, { s.holder.click(0.3, 0.3, null) })
        s.await("selection ready") { s.holder.activeSelectionRaster != null && s.ui.prompt.points.size == 1 }
        val prompt = s.ui.prompt

        // 每次退到后台，系统停下界面之后都会发这个信号。
        s.ui({ s.model.setEditorActive(false) }, { s.harness.app.dispatchTrimMemory(ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN) },
            { s.harness.app.dispatchLowMemory() }, { s.model.setEditorActive(true) })
        assertTrue("tool still open", s.ui.isOpen)
        assertEquals("box and point kept", prompt, s.ui.prompt)
        s.ui({ s.holder.finish() })
        s.await("the tool goes on working") { !s.ui.isOpen && s.layers.size == 1 }

        // 工具关着时没有步骤可丢，收到同样的信号就把留下的照片特征也放掉。
        val closes = s.calls.closeCount.get()
        s.ui({ s.model.setEditorActive(false) }, { s.harness.app.dispatchTrimMemory(ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN) })
        s.await("closed tool releases the session") { s.calls.closeCount.get() == closes + 1 }
    }

    @Test
    fun donePressedBeforeLeavingTheAppIsWrittenOnceAfterComingBack() = Scene(settleDelayMs = 20L).use { s ->
        val started = CountDownLatch(1)
        s.calls.refineHandler = { _, _, _, _, _, _, cancelled ->
            if (s.calls.refineCount.get() > 1) fineResult("BBBB", "sam2.1-small/object/1;edge=sam", edge = 1)
            else {
                started.countDown()
                while (cancelled.get(0) == 0.toByte()) Thread.sleep(1)
                ObjectMaskNativeResult(0L, 5, 0, 0, 0, null, null, null, null, null)
            }
        }
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.5, 0.5)) }, { s.holder.finish() })
        assertTrue(started.await(5, TimeUnit.SECONDS))
        s.ui({ s.model.setEditorActive(false) }, { s.harness.app.dispatchTrimMemory(ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN) })
        Thread.sleep(100)
        assertEquals("nothing is written in the background", 0, s.layers.size)
        assertTrue("Done is not forgotten", s.ui.isFinishing)
        s.ui({ s.model.setEditorActive(true) })
        s.await("written after coming back") { !s.ui.isOpen && s.layers.size == 1 }
        Thread.sleep(150)
        assertEquals("written once", 1, s.layers.size)
    }

    @Test
    fun aSubjectModelThatArrivesWhileTheObjectToolIsOpenStartsNothing() {
        val bytes = TestModelArchive(mapOf("manifest.json" to "{}".toByteArray(), "encoder.onnx" to "sam-weights-data".toByteArray())).bytes
        for (toolOpen in listOf(true, false)) TestModelServer(bytes, limit = 10, stall = true).use { server ->
            Scene(settleDelayMs = 5000L, subjectModelUrl = server.url).use { s ->
                fun subject() = s.harness.onMain { s.model.subjectMask.state.value }
                s.await("subject available") { subject().available }
                s.ui({ s.model.subjectMask.select() })
                s.await("asks for the subject model") { subject().phase is SubjectMaskPhase.NeedsModel }
                s.ui({ s.model.subjectMask.download() })
                assertTrue(server.started.await(5, TimeUnit.SECONDS))
                s.openObjectReady()
                s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.5, 0.5)) })
                s.await("selection ready") { s.holder.activeSelectionRaster != null }
                if (!toolOpen) s.ui({ s.holder.cancel() })

                server.resume()
                s.await("subject model installed") { subject().download == null && subject().installed.isNotEmpty() }
                if (toolOpen) {
                    Thread.sleep(600)
                    assertEquals("both tools never work at the same time", 0, s.subjectFound.get())
                    assertEquals("no layer the user is not waiting for", 0, s.layers.size)
                    assertTrue(s.ui.isOpen && s.ui.canFinish)
                } else {
                    s.await("the subject still follows when the object tool is closed again") { s.layers.size == 1 }
                }
            }
        }
    }

    @Test
    fun openingTheToolPutsAwayWhatWasSaidAboutTheSubject() = Scene().use { s ->
        fun subject() = s.harness.onMain { s.model.subjectMask.state.value }
        s.subjectOutcome = 1
        s.await("subject available") { subject().available }
        s.ui({ s.model.subjectMask.select() })
        s.await("no subject was found") { subject().notice == SubjectMaskNotice.NoSubject }
        s.openObjectReady()
        s.ui({ s.holder.cancel() })
        assertNull("the old message does not come back", subject().notice)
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
            // 关闭工具后再打开：包已不在，不应继续显示「文件不完整」，而应回到常规下载提示（LOW-2）。
            s.ui({ s.holder.cancel() })
            assertFalse(s.ui.isOpen)
            s.ui({ s.holder.open() })
            s.await("reopened after cancel shows normal missing prompt") {
                s.ui.isOpen && s.ui.hint == ObjectSelectState.Hint.ModelMissing && !s.ui.damagedModel
            }
            // 重新下载后自动继续打开。
            s.ui({ s.holder.download() })
            s.await("re-downloaded and ready") { s.ui.isOpen && s.ui.hint == ObjectSelectState.Hint.Draw }
        }
    }

    @Test
    fun removingAiModelsWaitsForInFlightObjectRefine() = Scene(settleDelayMs = 30L).use { s ->
        val subjectStore = s.subjectStores[SubjectLevel.BALANCED.ordinal]
        // 先装好一档「选择主体」模型，验证第 909 行等待精修结束前主体模型文件绝不被提前删掉。
        val installedSubject = AiModelStore(
            File(s.harness.root, "AiModels/subject-${SubjectLevel.BALANCED}"),
            s.archive.catalog(s.server.url, 0),
            TestModelArchive.KEY,
            allowLoopbackHttp = true,
        )
        runBlocking { installedSubject.download() }
        assertNotNull(subjectStore.installedDirectory())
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
        // 关闭工具（触发 cancel + idle），在 refine 还没退出时从设置页删模型：必须等后台线程完成，主体模型文件在此期间仍在。
        s.ui({ s.holder.cancel() })
        var removed = false
        val deleter = Thread {
            runBlocking { s.model.removeAiModels() }
            removed = true
        }
        deleter.start()
        Thread.sleep(80)
        assertFalse("must not finish deleting while refine is still running", removed)
        assertNotNull("Select Subject files must still exist while object refine is blocked", subjectStore.installedDirectory())
        gate.countDown()
        deleter.join(5_000)
        assertTrue(removed)
        assertNull(subjectStore.installedDirectory())
        assertEquals(0L, runBlocking { s.model.aiModelBytes() })
    }

    @Test
    fun whileDoneWaitsForRefineScreenSaysSoAndCancelBackAndLeavingPhotoWorkAtOnce() {
        for (exitAction in listOf("cancel", "back", "leavePhoto")) {
            Scene(settleDelayMs = 5_000L).use { s ->
                val refineStarted = CountDownLatch(1)
                val releaseRefine = CountDownLatch(1)
                s.calls.refineHandler = { _, _, _, _, _, _, _ ->
                    refineStarted.countDown()
                    releaseRefine.await(5, TimeUnit.SECONDS)
                    fineResult("FFFF", "birefnet-768/object/1;edge=birefnet-768", edge = 2)
                }
                s.openObjectReady()
                s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.6, 0.6)) })
                s.await("coarse selection ready") { s.holder.activeSelectionRaster != null && s.ui.canFinish }
                s.ui({ s.holder.finish() })
                assertTrue("refine started for Done", refineStarted.await(5, TimeUnit.SECONDS))
                assertEquals(ObjectSelectState.Hint.Refining, s.ui.hint)
                assertTrue(s.ui.isFinishing && s.ui.canStepBack && !s.ui.canFinish)

                // 后台精修仍卡在 GPU 推理中时，取消、返回键和切走照片都必须在界面线程立刻生效。
                when (exitAction) {
                    "cancel" -> s.ui({ s.holder.cancel() })
                    "back" -> s.ui({ s.holder.back() })
                    "leavePhoto" -> {
                        s.ui({ s.model.discardDraft() })
                        s.openPhoto("other-$exitAction.raw")
                    }
                }
                assertFalse("exit=$exitAction must close tool immediately while refine is still blocked", s.ui.isOpen)
                releaseRefine.countDown()
                Thread.sleep(100)
                if (exitAction != "leavePhoto") assertEquals("no layer written after $exitAction", 0, s.layers.size)
            }
        }
    }

    @Test
    fun newTapDuringRefiningShowsPointAtOnceBeforeAreaFollows() = Scene(settleDelayMs = 20L).use { s ->
        val refineStarted = CountDownLatch(1)
        val releaseRefine = CountDownLatch(1)
        s.calls.refineHandler = { _, _, _, _, _, _, _ ->
            refineStarted.countDown()
            releaseRefine.await(5, TimeUnit.SECONDS)
            ObjectMaskNativeResult(0L, 5, 0, 0, 0, null, null, null, null, null)
        }
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.6, 0.6)) })
        assertTrue("background refine started", refineStarted.await(5, TimeUnit.SECONDS))
        assertEquals("AAAA", s.holder.activeSelectionRaster?.data)

        // 精修进行中点击新点：点位立刻出现在 UI prompt 中，选区等排队 select 回来后跟上。
        s.ui({ s.holder.click(0.85, 0.45, null) })
        assertEquals("point visible at once while refine is still running", 1, s.ui.prompt.points.size)
        assertEquals(0.85, s.ui.prompt.points.single().x, 1e-6)
        assertEquals("coarse selection kept until new select finishes", "AAAA", s.holder.activeSelectionRaster?.data)

        s.calls.selectHandler = { _, _, _, _, _ -> coarseResult("DDDD", "sam2.1-small/object/2") }
        releaseRefine.countDown()
        s.await("updated area follows once blocked refine exits") { s.holder.activeSelectionRaster?.data == "DDDD" }
    }

    @Test
    fun otherLayersAreNotColouredWhileTheToolIsOpen() = Scene(settleDelayMs = 5000L).use { s ->
        fun shown() = s.harness.onMain { s.model.localMaskOverlay.value } != null
        s.ui({
            val draft = s.model.state.value.draft!!
            val component = LocalMaskComponent(id = "old-part", kind = MaskComponentKind.RASTER, raster = RasterMask(4, 4, "CCCC"))
            val stack = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "old", components = listOf(component))))
            s.model.updateWorkspaceDraft(draft.update(draft.value.copy(localMasks = stack)).withMaskSelection("old", "old-part", "raster"))
        })
        s.await("area of the old layer") { shown() }

        s.openObjectReady()
        assertFalse("nothing is selected yet, so nothing may be coloured", shown())
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.5, 0.5)) })
        s.await("area of the object") { shown() && s.overlayKeys.last().second == listOf("AAAA") }
        s.ui({ s.holder.stepBack() })
        assertFalse("back at the start", shown())

        s.ui({ s.holder.cancel() })
        s.await("area of the old layer is back") { shown() && s.overlayKeys.last().first == "old" }
    }

    @Test
    fun areaOfNormalX3fDoesNotDecodeThePhoto() = Scene(settleDelayMs = 5000L).use { s ->
        s.ui({ s.model.discardDraft() })
        s.openPhoto("photo.x3f")
        s.openMaskTool()
        s.await("available") { s.ui.available }
        assertEquals(X3fMode.NORMAL, s.harness.onMain { s.model.state.value.visibleEdits.x3fMode })
        s.ui({
            val cur = s.model.state.value
            val withLens = cur.edits.copy(lens = cur.edits.lens.copy(distortion = true))
            s.model.session.mutable.value = cur.copy(edits = withLens, draft = cur.draft?.update(withLens))
        })
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.1, 0.5, 0.5)) })
        s.await("area") { s.overlayEdits.isNotEmpty() }
        assertEquals("only the header is read", X3fMode.LEGACY, s.overlayEdits.last().x3fMode)
        assertEquals("a Normal photo is shown without lens correction, so is its area", LensSettings(), s.overlayEdits.last().lens)
        s.ui({ s.holder.finish() })
        s.await("layer written") { !s.ui.isOpen && s.layers.size == 1 && s.overlayKeys.last().first == s.layers[0].id }
        assertEquals(X3fMode.LEGACY, s.overlayEdits.last().x3fMode)
        assertEquals("the edits stay as they are", X3fMode.NORMAL, s.draft.value.x3fMode)

        // 带自动蒙版的画笔图层要看照片像素，必须保持 Normal 模式。
        val beforeBrush = s.overlayEdits.size
        s.ui({
            val current = s.model.state.value.draft!!
            val brushComp = LocalMaskComponent(
                id = "auto-brush-comp",
                kind = MaskComponentKind.BRUSH,
                brush = com.rawlab.android.settings.BrushMask(
                    listOf(com.rawlab.android.settings.BrushStroke(autoMask = true, points = listOf(com.rawlab.android.settings.MaskPoint(0.4f, 0.4f), com.rawlab.android.settings.MaskPoint(0.6f, 0.6f)))),
                ),
            )
            val brushLayer = LocalMaskLayer(id = "auto-brush", components = listOf(brushComp))
            val next = current.value.copy(localMasks = LocalMaskStackSettings(current.value.localMasks.layers + brushLayer))
            s.model.updateWorkspaceDraft(current.update(next).withMaskSelection("auto-brush", "auto-brush-comp", "brush"))
        })
        s.await("auto-mask brush area") { s.overlayEdits.size > beforeBrush && s.overlayKeys.last().first == "auto-brush" }
        assertEquals("an area with auto mask reads pixels and stays in Normal mode", X3fMode.NORMAL, s.overlayEdits.last().x3fMode)
    }

    @Test
    fun panTipComesWithTheToolUntilItIsTurnedOffForGood() {
        val preferences = Scene().use { s ->
            assertFalse(s.ui.showsPanTip)
            s.ui({ s.holder.open() })
            assertTrue("shown at once, before the photo is ready", s.ui.showsPanTip)
            s.await("ready to draw") { s.ui.hint == ObjectSelectState.Hint.Draw }
            assertTrue(s.ui.showsPanTip)

            // 关掉后这一次不再出现，照片设置变了要重新选时也一样。
            s.ui({ s.holder.closePanTip(false) }, { s.holder.click(0.3, 0.3, null) })
            s.ui({
                val cur = s.model.state.value
                val nextEdits = cur.edits.copy(lens = cur.edits.lens.copy(distortion = true))
                s.model.session.mutable.value = cur.copy(edits = nextEdits, draft = cur.draft?.update(nextEdits))
            })
            s.await("photo changed") { s.ui.hint == ObjectSelectState.Hint.NoticeHint(ObjectSelectState.Notice.PHOTO_CHANGED) }
            assertTrue(s.ui.isOpen && !s.ui.showsPanTip)

            // 下次打开又有，跟着工具一起消失。
            s.ui({ s.holder.cancel() })
            s.openObjectReady()
            assertTrue(s.ui.showsPanTip)
            s.ui({ s.holder.back() })
            assertFalse(s.ui.isOpen || s.ui.showsPanTip)

            s.openObjectReady()
            val before = s.draft.value
            s.ui({ s.holder.closePanTip(true) })
            assertTrue(s.ui.isOpen && !s.ui.showsPanTip)
            assertEquals("not part of the edits", before, s.draft.value)
            s.ui({ s.holder.cancel() })
            s.openObjectReady()
            assertFalse(s.ui.showsPanTip)
            s.harness.app.sharedPrefsMap.getValue("editor")
        }
        // 重启：新的一套对象，只有存下来的设置还在。
        Scene().use { s ->
            s.harness.app.sharedPrefsMap["editor"] = preferences
            s.openObjectReady()
            assertFalse("still off after a restart", s.ui.showsPanTip)
        }
    }

    @Test
    fun panTipStaysAwayWhileTheModelIsMissing() = Scene(installedObjectModel = false).use { s ->
        s.ui({ s.holder.open() })
        s.await("model missing") { s.ui.hint == ObjectSelectState.Hint.ModelMissing }
        assertTrue(s.ui.isOpen && !s.ui.showsPanTip)
        s.ui({ s.holder.download() })
        s.await("ready to draw") { s.ui.hint == ObjectSelectState.Hint.Draw }
        assertTrue("shown once the tool can be used", s.ui.showsPanTip)
    }

    @Test
    fun edgesNotRefinedNoticeStaysAcrossLeavingWithHomeAndComingBack() = Scene(settleDelayMs = 20L).use { s ->
        s.calls.refineHandler = { _, _, _, _, _, _, _ -> coarseResult("CCCC", "sam2.1-small/object/1") }
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.2, 0.6, 0.8)) })
        s.await("refine fell back to coarse edge") { s.calls.refineCount.get() >= 1 && s.ui.canFinish }
        s.ui({ s.holder.finish() })
        s.await("layer written with edgesNotRefined notice") {
            !s.ui.isOpen && s.layers.size == 1 && s.ui.closedNotice == ObjectSelectState.Notice.EDGES_NOT_REFINED
        }
        val closesBefore = s.calls.closeCount.get()

        // 按 Home 离开应用（ON_PAUSE -> ON_STOP -> TRIM_MEMORY_UI_HIDDEN）再回来：释放照片特征会话，提示继续留给用户阅读。
        s.ui(
            { s.model.setEditorActive(false) },
            { s.model.onBackground() },
            { s.harness.app.dispatchTrimMemory(ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN) },
            { s.model.setEditorActive(true) },
        )
        s.await("closed tool released native session") { s.calls.closeCount.get() == closesBefore + 1 }
        assertEquals("edgesNotRefined notice survives Home and return", ObjectSelectState.Notice.EDGES_NOT_REFINED, s.ui.closedNotice)
    }

    @Test
    fun temporaryObjectOverlayRefreshesWhenVisibleGeometryChanges() = Scene(settleDelayMs = 20L).use { s ->
        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.2, 0.6, 0.8)) })
        s.await("refined object overlay rendered") {
            s.calls.refineCount.get() >= 1 &&
                s.overlayKeys.lastOrNull() == ("__object_select_preview__" to listOf("BBBB"))
        }
        assertEquals(0, s.overlayEdits.last().geometry.quarterTurns)
        val countBefore = s.overlayEdits.size

        s.ui({
            val cur = s.model.state.value
            val rotated = cur.edits.copy(geometry = cur.edits.geometry.copy(quarterTurns = 1))
            s.model.session.mutable.value = cur.copy(edits = rotated)
        })
        s.await("object overlay re-rendered for updated geometry") {
            s.overlayEdits.size > countBefore && s.overlayEdits.last().geometry.quarterTurns == 1
        }
        assertTrue("tool stays open with its box", s.ui.isOpen && s.ui.prompt.box != null)
    }

    @Test
    fun doneWritesDetectedLayerAfterGradientHandleDrag() = Scene(settleDelayMs = 20L).use { s ->
        s.ui({
            val d = s.model.state.value.draft!!
            s.model.updateWorkspaceDraft(
                d.update(
                    d.value.copy(
                        localMasks = LocalMaskStackSettings(
                            listOf(
                                LocalMaskLayer(
                                    id = "g",
                                    components = listOf(LocalMaskComponent(id = "gc", kind = MaskComponentKind.LINEAR_GRADIENT)),
                                ),
                            ),
                        ),
                    ),
                ).withMaskSelection("g", "gc"),
            )
        })
        s.ui({
            val state = com.rawlab.android.editor.canvas.MaskCanvasState(
                s.model.state.value.draft!!,
                onUpdateDraft = s.model::updateWorkspaceDraft,
            )
            com.rawlab.android.editor.canvas.MaskCanvasGestureSession(
                state,
                com.rawlab.android.editor.canvas.PhotoImageRect(0f, 0f, 800f, 600f),
                com.rawlab.android.editor.TestBitmaps.pair(),
                24f,
            ).run {
                assertTrue(tryBegin(androidx.compose.ui.geometry.Offset(200f, 150f)))
                onMove(androidx.compose.ui.geometry.Offset(280f, 190f), true)
                onUp(androidx.compose.ui.geometry.Offset(280f, 190f), true)
            }
        })
        assertFalse("gradient handle drag ends interacting state", s.draft.interacting)

        s.openObjectReady()
        s.ui({ s.holder.draw(ObjectBox(0.1, 0.2, 0.6, 0.8)) }, { s.holder.finish() })
        s.await("Done wrote detected layer and closed object tool") {
            !s.ui.isOpen && s.draft.value.localMasks.layers.size == 2
        }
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
