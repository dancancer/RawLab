package com.rawlab.android.editor

import android.graphics.Bitmap
import androidx.compose.ui.geometry.Offset
import com.rawlab.android.editor.canvas.MaskCanvasGestureSession
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.PhotoImageRect
import com.rawlab.android.editor.canvas.gesture
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.engine.AiModelFailure
import com.rawlab.android.engine.AiModelStore
import com.rawlab.android.engine.SubjectBox
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectLevel.BALANCED
import com.rawlab.android.engine.SubjectLevel.FAST
import com.rawlab.android.engine.SubjectLevel.FINE
import com.rawlab.android.engine.SubjectMaskCalls
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.engine.SubjectMaskNativeResult
import com.rawlab.android.engine.TestModelArchive
import com.rawlab.android.engine.TestModelReply
import com.rawlab.android.engine.TestModelServer
import com.rawlab.android.settings.*
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.ByteBuffer
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import kotlin.coroutines.CoroutineContext
import kotlin.random.Random

/** 用真实的编辑会话、草稿和模型仓库，只替换本机识别和出图。 */
class EditorSubjectMaskStateHolderTest {
    /** 一次本机识别。[finish] 之前不返回；[level] 是要求的档位，[used] 是内存够用的档位，[stopped] 是收到了取消。 */
    private class Detection(val level: SubjectLevel, val used: SubjectLevel, val box: SubjectBox?, private val cancelled: ByteBuffer) {
        private val finished = CountDownLatch(1)
        @Volatile private var result: SubjectMaskNativeResult? = null
        val stopped get() = cancelled.get(0) == 1.toByte()
        fun finish(result: SubjectMaskNativeResult = found(used)) { this.result = result; finished.countDown() }
        fun await(): SubjectMaskNativeResult {
            finished.await(20, TimeUnit.SECONDS)
            return result ?: outcome(5)
        }
    }

    private inner class Scene(
        installed: Set<SubjectLevel> = SubjectLevel.entries.toSet(),
        private val servers: Map<SubjectLevel, TestModelServer> = emptyMap(),
        supported: Boolean = true,
        claimedBytes: Long = 0,
        engineFactory: ((SubjectMaskEngine) -> SubjectMaskEngine)? = null,
    ) : AutoCloseable {
        val harness = EditorViewModelTestHarness()
        val detections = CopyOnWriteArrayList<Detection>()
        val pictures = CopyOnWriteArrayList<EditSettings>()
        val engineThreads = CopyOnWriteArrayList<String>()
        @Volatile var metered = false
        @Volatile var fits = FINE
        /** 不为 null 时识别立刻返回它，否则等 [Detection.finish]。 */
        @Volatile var answer: ((Detection) -> SubjectMaskNativeResult)? = null

        private val main = harness.onMain { Thread.currentThread() }
        // 应用里用的是 Main.immediate：已经在主线程上时不排队，当场执行。
        val scope = CoroutineScope(SupervisorJob() + object : CoroutineDispatcher() {
            override fun isDispatchNeeded(context: CoroutineContext) = Thread.currentThread() !== main
            override fun dispatch(context: CoroutineContext, block: Runnable) {
                runCatching { harness.mainExecutor.execute(block) }
            }
        })
        private val calls = object : SubjectMaskCalls {
            override fun available() = supported
            override fun detect(
                bitmap: Bitmap, width: Int, height: Int, level: Int, box: FloatArray?,
                modelDirectories: Array<String?>, cancelled: ByteBuffer,
            ): SubjectMaskNativeResult {
                // 和核心一样：先看内存够用哪一档，再看那一档有没有模型。
                val used = SubjectLevel.entries[minOf(level, fits.ordinal)]
                val detection = Detection(SubjectLevel.entries[level], used, box?.let { SubjectBox(it[0], it[1], it[2], it[3]) }, cancelled)
                detections += detection
                return if (modelDirectories[used.ordinal] == null) outcome(3, used) else answer?.invoke(detection) ?: detection.await()
            }
        }
        val stores = SubjectLevel.entries.map { level ->
            if (level in installed) TestModelServer(archives.getValue(level).bytes).use { runBlocking { store(level, it.url, 0).download() } }
            store(level, servers[level]?.url ?: "http://127.0.0.1:1/model.tar.gz", claimedBytes)
        }
        val model = harness.onMain { createModel(engineFactory) }
        val holder get() = model.subjectMask
        val subject get() = harness.onMain { holder.state.value }
        val editor get() = harness.onMain { model.state.value }
        val draft get() = editor.draft!!
        val layers get() = draft.value.localMasks.layers

        init {
            openPhoto("first.raw")
            harness.onMain { holder.setWindowReady(true) }
        }

        fun createModel(engineFactory: ((SubjectMaskEngine) -> SubjectMaskEngine)? = null) = EditorViewModel(harness.app, harness.createDependencies(
            editorScope = scope,
            subjectEngineFactory = {
                engineThreads += Thread.currentThread().name
                SubjectMaskEngine(calls, stores).let { engineFactory?.invoke(it) ?: it }
            },
            subjectPictureRenderer = { _, edits -> pictures += edits; TestBitmaps.stub() },
            networkMetered = { metered },
        ))

        private fun root(level: SubjectLevel) = File(harness.root, "AiModels/$level")
        private fun store(level: SubjectLevel, url: String, claimedBytes: Long) = AiModelStore(root(level),
            archives.getValue(level).catalog(url, claimedBytes), TestModelArchive.KEY, allowLoopbackHttp = true, reconnectPausesMs = listOf(50, 50))

        /** 升级后没来得及删掉的旧模型。 */
        fun oldModel(level: SubjectLevel) = File(root(level), "0".repeat(64)).apply { mkdirs() }

        fun resume(level: SubjectLevel) = servers.getValue(level).resume()

        fun openPhoto(name: String) {
            harness.onMain { model.importPhoto(harness.createTempPhoto(name).second) }
            harness.awaitState(model) { it.canBeginDraft && it.photo?.name == name }
        }

        /** 按顺序执行，每一步之间界面都来得及反应。 */
        fun ui(vararg steps: () -> Unit) = steps.forEach { harness.onMain(it) }

        fun openTool() {
            harness.awaitState(model) { it.canBeginDraft }
            ui({ model.beginDraft(AdjustmentGroup.LOCAL_MASKS) })
            harness.awaitState(model) { it.draft?.group == AdjustmentGroup.LOCAL_MASKS }
        }

        fun await(what: String, condition: () -> Boolean) {
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
            while (!condition()) {
                if (System.nanoTime() > deadline) fail("$what; state=$subject, detections=${detections.size}, pictures=${pictures.size}")
                Thread.sleep(5)
            }
        }

        fun awaitReady() = await("the tool never became available") { subject.available }

        fun select(): Detection {
            val before = detections.size
            ui({ holder.select() })
            await("no detection started") { detections.size > before }
            return detections.last()
        }

        /** 等到能发生的都发生完，再确认什么也没变。 */
        fun settle() = repeat(10) { Thread.sleep(45); harness.drainMain() }

        fun edit(interactive: Boolean = false, change: (List<LocalMaskLayer>) -> List<LocalMaskLayer>) = ui({
            val draft = model.state.value.draft!!
            model.updateWorkspaceDraft(draft.update(draft.value.copy(
                localMasks = LocalMaskStackSettings(change(draft.value.localMasks.layers))), interactive), interactive)
        })

        override fun close() {
            detections.forEach { it.finish() }
            scope.cancel()
            servers.values.forEach { it.close() }
            harness.close()
        }
    }

    private fun scene(
        installed: Set<SubjectLevel> = SubjectLevel.entries.toSet(),
        servers: Map<SubjectLevel, TestModelServer> = emptyMap(),
        supported: Boolean = true,
        claimedBytes: Long = 0,
        engineFactory: ((SubjectMaskEngine) -> SubjectMaskEngine)? = null,
        body: Scene.() -> Unit,
    ) = Scene(installed, servers, supported, claimedBytes, engineFactory).use { it.body() }

    private fun server(level: SubjectLevel, status: Int = 200, limit: Int? = null, stall: Boolean = false, damaged: Boolean = false): TestModelServer {
        val bytes = archives.getValue(level).bytes.let { if (damaged) it.clone().also { copy -> copy[copy.size / 2]++ } else it }
        return TestModelServer(bytes, status, limit ?: bytes.size, stall)
    }

    /** 放上这些画笔图层，选中第一个。 */
    private fun Scene.startWithBrushes(vararg ids: String) {
        edit { ids.map(::brushLayer) }
        ui({ model.updateWorkspaceDraft(model.state.value.draft!!.withMaskSelection(ids.first(), "${ids.first()}-brush", "brush")) })
    }

    private fun brushLayer(id: String) = LocalMaskLayer(id = id, components = listOf(LocalMaskComponent(id = "$id-brush", kind = MaskComponentKind.BRUSH)))
    private val box = SubjectBox(0.2f, 0.3f, 0.6f, 0.7f)

    // 新建图层

    @Test fun addsASelectedLayerAsOneUndoStep() = scene {
        openTool()
        awaitReady()
        assertEquals("each new user starts here", BALANCED, subject.level)
        startWithBrushes("mine")
        val before = draft
        val detection = select()
        assertEquals(SubjectMaskPhase.Detecting, subject.phase)
        assertEquals("what the photo looks like now, masks included", listOf(before.value), pictures.toList())
        detection.finish()
        await("no layer was added") { layers.size == 2 }

        val layer = layers.last()
        assertEquals(harness.onMain { model.session.strings.text(com.rawlab.android.R.string.subject_layer_name) }, layer.name)
        val component = layer.components.single()
        assertEquals("the lens settings are recorded", RasterMask(8, 4, "AAAA", "birefnet-lite-768/subject/1;lens=off"), component.raster)
        assertEquals(listOf(layer.id, component.id, "raster"), listOf(draft.activeMaskLayerId, draft.activeMaskComponentId, draft.maskToolMode))
        assertTrue("the new layer itself changes nothing", layer.adjustments.isDefault)
        assertEquals(SubjectMaskPhase.Idle, subject.phase)
        assertNull("nothing left to explain", subject.notice)
        assertEquals(before.undoSteps.size + 1, draft.undoSteps.size)
        ui({ model.undoDraft() })
        assertEquals(before.value, draft.value)
        assertEquals("mine", draft.activeMaskLayerId)
    }

    @Test fun selectingAgainAddsAnotherLayer() = scene {
        answer = { found(it.level) }
        openTool()
        awaitReady()
        for (count in 1..2) {
            select()
            await("layer $count is missing") { layers.size == count && subject.phase == SubjectMaskPhase.Idle }
        }
        assertEquals(2, layers.map { it.id }.toSet().size)
    }

    @Test fun onlyTheSelectButtonStartsADetection() = scene {
        openTool()
        awaitReady()
        ui({ holder.setLevel(FINE) }, { holder.setBoxMode(true) })
        ui({ holder.select() })
        settle()
        assertEquals("a box was asked for but not drawn", 0, detections.size)
        ui({ holder.setBox(box) }, { holder.setBoxMode(false) }, { holder.setBoxMode(true) }, { holder.setBox(box) })
        settle()
        assertEquals(0, detections.size + pictures.size)
        ui({ model.session.mutable.value = model.state.value.copy(committingAdjustments = true) }, { holder.select() },
            { model.session.mutable.value = model.state.value.copy(committingAdjustments = false) })
        settle()
        assertEquals("the edits are being saved", 0, detections.size)
        val detection = select()
        assertEquals(FINE to box, detection.level to detection.box)
    }

    @Test fun theLevelIsRemembered() = scene {
        openTool()
        awaitReady()
        ui({ holder.setLevel(FAST) })
        val next = harness.onMain { createModel() }
        harness.onMain { next.importPhoto(harness.createTempPhoto("other.raw").second) }
        harness.awaitState(next) { it.canBeginDraft }
        harness.onMain { next.beginDraft(AdjustmentGroup.LOCAL_MASKS) }
        await("the next start is not ready") { harness.onMain { next.subjectMask.state.value.available } }
        assertEquals(FAST, harness.onMain { next.subjectMask.state.value.level })
    }

    // 什么时候可以写入

    @Test fun aStrokeThatWasAlreadyDownKeepsBothTheStrokeAndTheNewLayer() = scene {
        openTool()
        awaitReady()
        startWithBrushes("mine")
        val detection = select()
        lateinit var stroke: MaskCanvasGestureSession
        ui({
            holder.setTouching(true)
            stroke = MaskCanvasGestureSession(MaskCanvasState(model.state.value.draft!!, onUpdateDraft = model::updateWorkspaceDraft),
                PhotoImageRect(0f, 0f, 800f, 600f), TestBitmaps.pair(), hitRadiusPx = 24f)
            assertTrue(stroke.tryBegin(Offset(100f, 100f)))
        })
        assertFalse("the finger is down but nothing has changed yet", draft.interacting)
        detection.finish()
        settle()
        assertEquals("wait for the finger", listOf("mine"), layers.map { it.id })
        assertEquals(SubjectMaskPhase.Detecting, subject.phase)
        // 最不利的顺序：先知道手指抬起，画布才写入这一笔。
        ui({
            holder.setTouching(false)
            stroke.onUp(Offset(100f, 100f), dragged = false)
        })
        await("the new layer is missing") { layers.size == 2 }
        assertEquals("the stroke is kept", 1, layers.first().components.single().brush.strokes.size)
        assertEquals("the next stroke still goes to the brush", "mine", draft.activeMaskLayerId)
    }

    @Test fun aStrokeStartedBeforeTheScreenShowsTheNewLayerKeepsBoth() {
        for (dragged in listOf(false, true)) scene {
            openTool()
            awaitReady()
            startWithBrushes("mine")
            val shown = draft
            select().finish()
            await("the layer is missing") { layers.size == 2 }
            // 图层已经写入，画布手里还是上一次刷新时的草稿。
            ui({
                val canvas = MaskCanvasState(shown, onUpdateDraft = model::updateWorkspaceDraft,
                    subject = SubjectMaskActions(latestDraft = { model.state.value.draft }))
                canvas.gesture(PhotoImageRect(0f, 0f, 800f, 600f), TestBitmaps.pair(), hitRadiusPx = 24f).run {
                    assertTrue(tryBegin(Offset(100f, 100f)))
                    if (dragged) onMove(Offset(300f, 300f), pastSlop = true)
                    onUp(Offset(300f, 300f), dragged)
                }
            })
            fun strokes() = layers.sumOf { layer -> layer.components.sumOf { it.brush.strokes.size } }
            assertEquals("dragged: $dragged", 2 to 1, layers.size to strokes())
            ui({ model.undoDraft() })
            assertEquals("the stroke is one step", 2 to 0, layers.size to strokes())
            ui({ model.undoDraft() })
            assertEquals("the layer is another", shown.value, draft.value)
        }
    }

    @Test fun aSliderDragAndTheNewLayerAreTwoUndoSteps() = scene {
        openTool()
        awaitReady()
        edit { listOf(brushLayer("mine")) }
        val steps = draft.undoSteps.size
        val detection = select()
        edit(interactive = true) { list -> list.map { it.copy(amount = 80f) } }
        detection.finish()
        settle()
        assertEquals("wait for the end of the drag", 1, layers.size)
        edit(interactive = true) { list -> list.map { it.copy(amount = 60f) } }
        edit { list -> list.map { it.copy(amount = 40f) } }
        await("the new layer is missing") { layers.size == 2 }
        assertEquals(steps + 2, draft.undoSteps.size)
        ui({ model.undoDraft() })
        assertEquals(listOf(40f), layers.map { it.amount })
        ui({ model.undoDraft() })
        assertEquals(listOf(100f), layers.map { it.amount })
    }

    @Test fun nothingIsAddedBehindAMenuOrWhileTheEditorIsBusy() {
        val blockers = mapOf<String, Pair<Scene.() -> Unit, Scene.() -> Unit>>(
            "a menu, a number field or the leave dialog is open" to Pair({ holder.setWindowReady(false) }, { holder.setWindowReady(true) }),
            "edits are being saved" to Pair(
                { model.session.mutable.value = model.state.value.copy(committingAdjustments = true) },
                { model.session.mutable.value = model.state.value.copy(committingAdjustments = false) },
            ),
        )
        for ((name, blocker) in blockers) scene {
            openTool()
            awaitReady()
            val detection = select()
            ui({ blocker.first(this) })
            detection.finish()
            settle()
            assertEquals(name, 0, layers.size)
            assertEquals(name, SubjectMaskPhase.Detecting, subject.phase)
            ui({ blocker.second(this) })
            await("$name: the layer never arrived") { layers.size == 1 }
        }
    }

    @Test fun aButtonThatOpensAMenuStillBelongsToTheUser() = scene {
        openTool()
        awaitReady()
        val detection = select()
        ui({ holder.setTouching(true) })
        detection.finish()
        settle()
        // 抬手后菜单过几帧才打开，中间这一刻看起来没有人在操作。
        ui({ holder.setTouching(false) })
        Thread.sleep(100)
        ui({ holder.setWindowReady(false) })
        settle()
        assertEquals(0, layers.size)
        assertEquals(SubjectMaskPhase.Detecting, subject.phase)
        ui({ holder.setWindowReady(true) })
        await("the layer never arrived") { layers.size == 1 }
    }

    @Test fun rotatingTheScreenChangesNothing() = scene {
        openTool()
        awaitReady()
        ui({ holder.setBoxMode(true) }, { holder.setBox(box) })
        val detection = select()
        // 界面重建：窗口消失又出现，按着的手指也不会再有抬起的通知。
        ui({ holder.setTouching(true) }, { holder.setWindowReady(false) }, { holder.setTouching(false) }, { holder.setWindowReady(true) })
        assertEquals(SubjectMaskPhase.Detecting to box, subject.phase to subject.box)
        assertFalse(detection.stopped)
        detection.finish()
        await("the layer is missing") { layers.size == 1 }
        assertEquals(1, detections.size)
    }

    // 自动选中

    @Test fun theSelectionStaysWhenTheUserHasMovedOn() {
        val changes = mapOf<String, Scene.() -> Unit>(
            "painted" to { edit { list -> list.map { it.copy(amount = 50f) } } },
            "chose another layer" to { ui({ model.updateWorkspaceDraft(model.state.value.draft!!.withMaskSelection("two", "two-brush")) }) },
            "is picking a colour" to { ui({ model.setMaskColorEyedropperEnabled(true) }) },
        )
        for ((name, change) in changes) scene {
            openTool()
            awaitReady()
            startWithBrushes("one", "two")
            val detection = select()
            change()
            val selected = draft.activeMaskLayerId to draft.activeMaskComponentId
            detection.finish()
            await("$name: the layer is missing") { layers.size == 3 }
            assertEquals(name, selected, draft.activeMaskLayerId to draft.activeMaskComponentId)
            assertEquals(name, SubjectMaskNotice.Added(selected = false, overlayHidden = false, BALANCED, BALANCED), subject.notice)
        }
    }

    @Test fun aHiddenOverlayStaysHiddenAndIsExplained() = scene {
        answer = { found(it.level) }
        openTool()
        awaitReady()
        ui({ model.updateWorkspaceDraft(model.state.value.draft!!.withMaskSelection(overlayVisible = false)) })
        select()
        await("the layer is missing") { layers.size == 1 }
        assertFalse(draft.maskOverlayVisible)
        assertEquals(SubjectMaskNotice.Added(selected = true, overlayHidden = true, BALANCED, BALANCED), subject.notice)
    }

    @Test fun theMessageAboutTheNewLayerGoesOnceItIsNoLongerTrue() {
        val changes = mapOf<String, Scene.() -> Unit>(
            "the overlay was turned on" to { ui({ model.updateWorkspaceDraft(model.state.value.draft!!.withMaskSelection(overlayVisible = true)) }) },
            "the layer was undone" to { ui({ model.undoDraft() }) },
            "the layer was deleted" to { edit { emptyList() } },
        )
        for ((name, change) in changes) scene {
            answer = { found(it.level) }
            openTool()
            awaitReady()
            ui({ model.updateWorkspaceDraft(model.state.value.draft!!.withMaskSelection(overlayVisible = false)) })
            select()
            await("the layer is missing") { layers.size == 1 }
            assertTrue(subject.notice is SubjectMaskNotice.Added)
            change()
            assertNull(name, subject.notice)
        }
    }

    // 框选

    @Test fun successClearsTheBoxAndFailureKeepsIt() = scene {
        openTool()
        awaitReady()
        ui({ holder.setBoxMode(true) }, { holder.setBox(box) }, { holder.setBox(null) })
        assertEquals("a first box can be taken back while drawing it", true to null, subject.boxMode to subject.box)
        ui({ holder.setBox(box) })
        val failed = select()
        assertTrue("the outline stays", subject.boxMode && subject.box == box)
        ui({ holder.setBox(SubjectBox(0f, 0f, 1f, 1f)) })
        assertEquals("the gesture belongs to the brush now", box, subject.box)
        failed.finish(outcome(1))
        await("no result") { subject.phase == SubjectMaskPhase.Idle }
        assertEquals(true to box, subject.boxMode to subject.box)
        assertEquals(SubjectMaskNotice.NoSubject(inBox = true, finest = false), subject.notice)
        ui({ holder.setBox(box.copy(x1 = 0.9f)) })
        assertNull("the next action replaces the message", subject.notice)
        select().finish()
        await("the layer is missing") { layers.size == 1 }
        assertEquals(false to null, subject.boxMode to subject.box)
    }

    @Test fun theBoxAndTheColorPickerExcludeEachOther() = scene {
        openTool()
        awaitReady()
        ui({ model.setMaskColorEyedropperEnabled(true) }, { holder.setBoxMode(true) })
        assertTrue(subject.boxMode)
        assertFalse(harness.onMain { model.maskColorEyedropperEnabled.value })
        ui({ holder.setBox(box) }, { model.setMaskColorEyedropperEnabled(true) })
        assertTrue(harness.onMain { model.maskColorEyedropperEnabled.value })
        assertEquals(false to null, subject.boxMode to subject.box)
    }

    // 中断

    @Test fun leavingTheToolStopsAndClearsEverything() {
        val ways = mapOf<String, Scene.() -> Unit>(
            "discard" to { ui({ model.discardDraft() }) },
            "apply" to {
                harness.awaitState(model) { it.draftReady }
                ui({ model.applyDraft() })
                harness.awaitState(model) { it.draft == null }
            },
            "another photo" to { ui({ model.discardDraft() }); openPhoto("second.raw") },
        )
        for ((name, leave) in ways) {
            scene {
                openTool()
                awaitReady()
                edit { listOf(brushLayer("mine")) }
                ui({ holder.setBoxMode(true) }, { holder.setBox(box) })
                val detection = select()
                leave()
                await("$name: still detecting") { detection.stopped }
                fun assertClean(moment: String) = subject.run {
                    assertEquals("$name, $moment", listOf(SubjectMaskPhase.Idle, false, null, null), listOf(phase, boxMode, box, notice))
                }
                assertClean("left")
                detection.finish()
                openTool()
                settle()
                assertClean("opened again")
                assertFalse("$name: a late result was added", layers.any { it.components.any { component -> component.raster != null } })
            }
            for (result in listOf(1, 3)) scene {  // 没找到主体；要先下载
                answer = { outcome(result, FAST) }
                openTool()
                awaitReady()
                edit { listOf(brushLayer("mine")) }
                select()
                await("$name: no result") { subject.phase is SubjectMaskPhase.NeedsModel || subject.notice != null }
                leave()
                assertEquals("$name, outcome $result", SubjectMaskPhase.Idle to null, subject.phase to subject.notice)
            }
        }
    }

    @Test fun goingToTheBackgroundStopsTheDetectionOnly() = scene(setOf(FAST), mapOf(BALANCED to server(BALANCED, limit = 1000, stall = true))) {
        openTool()
        awaitReady()
        select()
        await("no question") { subject.phase is SubjectMaskPhase.NeedsModel }
        ui({ holder.download() }, { holder.setLevel(FAST) }, { holder.setBoxMode(true) }, { holder.setBox(box) })
        val detection = select()
        ui({ model.onBackground() })
        await("still detecting") { detection.stopped }
        assertEquals(SubjectMaskPhase.Idle to null, subject.phase to subject.notice)
        assertEquals("the box is still there when the user comes back", box, subject.box)
        assertEquals("the download goes on", BALANCED, subject.download?.level)
        detection.finish()
        settle()
        assertEquals(0, layers.size)
    }

    @Test fun cancellingIsSilentAndTheNextOneWaitsForIt() = scene {
        openTool()
        awaitReady()
        val first = select()
        ui({ holder.cancel() })
        assertEquals("at once, although the engine is still busy", SubjectMaskPhase.Idle to null, subject.phase to subject.notice)
        ui({ holder.select() }, { holder.cancel() }, { holder.select() })
        settle()
        assertEquals("two of them would not fit into memory", 1 to 1, pictures.size to detections.size)
        first.finish()
        await("the last one never started") { detections.size == 2 }
        detections.last().finish()
        await("the layer is missing") { layers.size == 1 }
        settle()
        assertEquals(1, layers.size)
        assertEquals(2, detections.size)
    }

    @Test fun backStopsADetectionThenLeavesTheBox() = scene {
        openTool()
        awaitReady()
        assertFalse(subject.handlesBack)
        fun detectAndGoBack() {
            val detection = select()
            assertTrue(subject.handlesBack)
            ui({ holder.back() })
            await("still detecting") { detection.stopped }
            detection.finish()
            assertEquals(SubjectMaskPhase.Idle, subject.phase)
        }
        detectAndGoBack()
        assertFalse("nothing is left to stop", subject.handlesBack)
        ui({ holder.setBoxMode(true) }, { holder.setBox(box) })
        detectAndGoBack()
        assertEquals("the box stays for another try", box, subject.box)
        assertTrue(subject.handlesBack)
        ui({ holder.back() })
        assertFalse(subject.boxMode || subject.handlesBack)
    }

    // 结果

    @Test fun everyOutcomeHasItsOwnMessage() = scene {
        openTool()
        awaitReady()
        val expected = mapOf(
            1 to SubjectMaskNotice.NoSubject(inBox = false, finest = false), 4 to SubjectMaskNotice.OutOfMemory,
            6 to SubjectMaskNotice.TooComplex, 7 to SubjectMaskNotice.Failed,
        )
        for ((code, notice) in expected) {
            select().finish(outcome(code))
            await("outcome $code") { subject.phase == SubjectMaskPhase.Idle }
            assertEquals(notice, subject.notice)
        }
        ui({ holder.setLevel(FINE) })
        assertNull(subject.notice)
        select().finish(outcome(1, FINE))
        await("no result") { subject.phase == SubjectMaskPhase.Idle }
        assertEquals("there is no finer level to suggest", SubjectMaskNotice.NoSubject(inBox = false, finest = true), subject.notice)
        select().finish(found(BALANCED))
        await("the layer is missing") { layers.size == 1 }
        assertEquals(SubjectMaskNotice.Added(selected = true, overlayHidden = false, chosen = FINE, used = BALANCED), subject.notice)
        answer = { throw OutOfMemoryError() }
        select()
        await("no result") { subject.phase == SubjectMaskPhase.Idle }
        assertEquals(SubjectMaskNotice.OutOfMemory, subject.notice)
        answer = { throw java.io.IOException() }
        select()
        await("no result") { subject.phase == SubjectMaskPhase.Idle }
        assertEquals(SubjectMaskNotice.Failed, subject.notice)
    }

    @Test fun aFullStackIsReportedAndLeftAlone() = scene {
        openTool()
        awaitReady()
        fun full(id: String) = LocalMaskLayer(id = id, components = listOf(LocalMaskComponent(
            kind = MaskComponentKind.RASTER, raster = RasterMask(8, 4, "A".repeat(RasterMask.MAX_DATA_CHARS)))))
        edit { listOf(full("one"), full("two")) }
        val before = draft
        select().finish(SubjectMaskNativeResult(0, 1, 8, 4, "A".repeat(RasterMask.MAX_DATA_CHARS), "test", null))
        await("no result") { subject.phase == SubjectMaskPhase.Idle }
        assertEquals(SubjectMaskNotice.StackFull, subject.notice)
        assertEquals(before, draft)

        edit { List(LocalMaskConstants.MAX_LAYERS - 1) { brushLayer("layer$it") } }
        val detection = select()
        edit { it + brushLayer("last") }
        detection.finish()
        await("no result") { subject.phase == SubjectMaskPhase.Idle }
        assertEquals(SubjectMaskNotice.StackFull, subject.notice)
        val count = detections.size
        ui({ holder.select() })
        settle()
        assertEquals("no room to start with", count, detections.size)
        edit { it.dropLast(1) }
        assertNull("the user did what the message asked for", subject.notice)
    }

    @Test fun masksMadeWithOtherLensSettingsAreReported() = scene {
        openTool()
        awaitReady()
        fun detected(source: String) = LocalMaskLayer(id = source, components = listOf(LocalMaskComponent(
            kind = MaskComponentKind.RASTER, raster = RasterMask(8, 4, "AAAA", source))))
        edit { listOf(detected("test;lens=off")) }
        assertFalse(subject.lensChanged)
        edit { listOf(detected("test;lens=ed07aff9")) }
        assertTrue(subject.lensChanged)
        select().finish()
        await("the layer is missing") { layers.size == 2 }
        assertFalse("a new mask answers the message", subject.lensChanged)
        ui({ model.undoDraft() })
        assertTrue(subject.lensChanged)
        ui({ model.discardDraft() })
        assertFalse(subject.lensChanged)
    }

    // 不支持的设备和后台工作

    @Test fun unsupportedDevicesSeeNothing() {
        for (factory in listOf<((SubjectMaskEngine) -> SubjectMaskEngine)?>(null, { throw UnsatisfiedLinkError() })) {
            scene(emptySet(), supported = false, engineFactory = factory) {
                openTool()
                await("the engine was never tried") { engineThreads.isNotEmpty() }
                settle()
                ui({ holder.select() }, { holder.download() })
                settle()
                assertFalse(subject.available)
                assertEquals(0, pictures.size + detections.size)
                assertEquals(0L, runBlocking { holder.modelBytes() })
            }
        }
    }

    @Test fun aGraphicsProblemFoundLaterTurnsTheButtonOff() = scene {
        openTool()
        awaitReady()
        select().finish(outcome(2))
        await("no result") { subject.phase == SubjectMaskPhase.Idle }
        assertTrue(subject.unsupported)
        ui({ model.discardDraft() })
        openTool()
        ui({ holder.select() })
        settle()
        assertEquals("for the rest of this run", 1, detections.size)
    }

    @Test fun theEngineAndTheModelsAreReadInTheBackground() = scene(setOf(BALANCED)) {
        assertEquals("not before the tool is opened", emptyList<String>(), engineThreads.toList())
        fun holdBackground() = CountDownLatch(1).also { latch -> harness.ioExecutor.execute { latch.await(20, TimeUnit.SECONDS) } }
        var held = holdBackground()
        openTool()
        assertFalse("the editor does not wait", subject.available)
        held.countDown()
        awaitReady()
        assertEquals(1, engineThreads.count { it.startsWith("test-vm-io") })
        assertEquals(setOf(BALANCED), subject.installed)
        assertEquals(mapOf(FAST to 2, BALANCED to 3, FINE to 4), subject.megabytes)

        ui({ model.discardDraft() })
        runBlocking { stores[BALANCED.ordinal].remove() }
        held = holdBackground()
        openTool()
        settle()
        assertEquals("still the old list", setOf(BALANCED), subject.installed)
        held.countDown()
        await("the list was not read again") { subject.installed.isEmpty() }
        assertEquals("one engine for the whole run", 1, engineThreads.size)
    }

    @Test fun anInterruptedUpgradeIsFinishedOncePerStart() = scene(setOf(BALANCED)) {
        val old = oldModel(BALANCED)
        val waiting = oldModel(FINE)
        openTool()
        awaitReady()
        await("the old model still takes space") { !old.exists() }
        assertTrue("its successor is not installed", waiting.exists())
        assertNull(subject.notice)
        ui({ model.discardDraft() })
        oldModel(BALANCED)
        openTool()
        settle()
        assertTrue("only once", old.exists())
    }

    // 下载

    /** 点「选择主体」，直到问要不要下载。 */
    private fun Scene.selectWithoutModel(): SubjectMaskPhase.NeedsModel {
        ui({ holder.select() })
        await("no question") { subject.phase is SubjectMaskPhase.NeedsModel }
        return subject.phase as SubjectMaskPhase.NeedsModel
    }

    @Test fun downloadsTheLevelThatFitsAndThenUsesExactlyThatOne() {
        val server = server(FAST, limit = 1_600_000, stall = true)
        scene(emptySet(), mapOf(FAST to server)) {
            openTool()
            awaitReady()
            metered = true
            fits = FAST
            ui({ holder.setBoxMode(true) }, { holder.setBox(box) })
            assertEquals(SubjectMaskPhase.NeedsModel(FAST, insteadOf = BALANCED, megabytes = 2, metered = true), selectWithoutModel())
            settle()
            assertEquals("nothing is downloaded without asking", 1L, server.started.count)

            ui({ holder.download() })
            await("no progress") { subject.download == SubjectMaskDownload(FAST, doneMb = 1, totalMb = 2) }
            assertEquals(SubjectMaskPhase.Idle, subject.phase)
            assertFalse("the back key leaves as usual", subject.handlesBack)
            fits = FINE
            server.resume()
            await("the selection did not go on") { detections.size == 2 }
            assertEquals("memory is back, but only the downloaded level is used", FAST to box, detections.last().run { level to this.box })
            assertNull(subject.download)
            detections.last().finish()
            await("the layer is missing") { layers.size == 1 }
            assertNull("the user agreed to this level", subject.notice)
            assertEquals("the preference stays", BALANCED, subject.level)
            assertEquals(setOf(FAST), subject.installed)
        }
    }

    @Test fun aFailedLevelMayLeadToAnotherDownload() = scene(setOf(BALANCED)) {
        openTool()
        awaitReady()
        val detection = select()
        assertEquals(SubjectMaskPhase.Detecting, subject.phase)
        detection.finish(outcome(3, FAST))
        await("no question") { subject.phase != SubjectMaskPhase.Detecting }
        assertEquals(SubjectMaskPhase.NeedsModel(FAST, insteadOf = BALANCED, megabytes = 2, metered = false), subject.phase)
        ui({ holder.cancel() })
        assertEquals(SubjectMaskPhase.Idle to null, subject.phase to subject.download)
    }

    @Test fun leavingWhileDownloadingInstallsWithoutSelecting() {
        for (opensAgain in listOf(false, true)) {
            val server = server(BALANCED, limit = 1000, stall = true)
            scene(emptySet(), mapOf(BALANCED to server)) {
                openTool()
                awaitReady()
                assertNull(selectWithoutModel().insteadOf)
                ui({ holder.download() }, { model.discardDraft() })
                assertEquals(BALANCED, subject.download?.level)
                if (opensAgain) openTool()
                server.resume()
                await("not installed") { subject.installed == setOf(BALANCED) && subject.download == null }
                settle()
                if (!opensAgain) openTool()
                settle()
                assertEquals("opened again: $opensAgain", 1, detections.size)
                assertEquals(SubjectMaskPhase.Idle to null, subject.phase to subject.notice)
            }
        }
    }

    @Test fun theSelectionGoesOnOnlyWithTheBoxOfThatMoment() {
        val server = server(BALANCED, limit = 1000, stall = true)
        scene(emptySet(), mapOf(BALANCED to server)) {
            openTool()
            awaitReady()
            ui({ holder.setBoxMode(true) }, { holder.setBox(box) })
            selectWithoutModel()
            ui({ holder.download() }, { holder.setBox(box.copy(x0 = 0f)) })
            server.resume()
            await("not installed") { subject.download == null }
            settle()
            assertEquals(1, detections.size)
            assertEquals("the new box is kept for the next time", box.copy(x0 = 0f), subject.box)
        }
    }

    @Test fun nothingIsDetectedInTheBackground() {
        val server = server(BALANCED, limit = 1000, stall = true)
        scene(emptySet(), mapOf(BALANCED to server)) {
            openTool()
            awaitReady()
            selectWithoutModel()
            ui({ holder.download() }, { holder.setWindowReady(false) }, { model.onBackground() })
            server.resume()
            await("the download stopped") { subject.installed == setOf(BALANCED) }
            settle()
            assertEquals("1.3 to 3.7 GB of memory", 1, detections.size)
            ui({ holder.setWindowReady(true) })
            await("the selection did not go on") { detections.size == 2 }
        }
    }

    @Test fun otherLevelsStayUsableWhileOneIsDownloading() {
        val server = server(FINE, limit = 1000, stall = true)
        scene(setOf(FAST), mapOf(FINE to server)) {
            openTool()
            awaitReady()
            ui({ holder.setLevel(FINE) })
            selectWithoutModel()
            ui({ holder.download() }, { holder.setLevel(FAST) })
            select().finish()
            await("the layer is missing") { layers.size == 1 }

            ui({ holder.setLevel(BALANCED) })
            selectWithoutModel()
            ui({ holder.download() })
            assertEquals("one at a time", FINE, subject.download?.level)

            ui({ holder.setLevel(FINE) }, { holder.select() })
            await("no result") { detections.size == 4 && subject.phase != SubjectMaskPhase.Detecting }
            assertEquals("already on its way, no need to ask", SubjectMaskPhase.Idle, subject.phase)
            server.resume()
            await("the selection did not go on") { detections.size == 5 }
            assertEquals(FINE, detections.last().level)
        }
    }

    @Test fun selectingBySomethingElseCancelsTheWaitingSelection() {
        val server = server(FINE, limit = 1000, stall = true)
        scene(setOf(FAST), mapOf(FINE to server)) {
            openTool()
            awaitReady()
            ui({ holder.setLevel(FINE) })
            selectWithoutModel()
            ui({ holder.download() }, { holder.setLevel(FAST) })
            select().finish()
            await("the layer is missing") { layers.size == 1 }
            server.resume()
            await("not installed") { subject.download == null && FINE in subject.installed }
            settle()
            assertEquals("one tap, one layer", 1, layers.size)
            assertEquals(2, detections.size)
        }
    }

    @Test fun onlyTheCancelButtonStopsADownload() {
        val bytes = archives.getValue(BALANCED).bytes
        val server = TestModelServer { from ->
            if (from == null) TestModelReply(bytes.copyOf(1000), length = bytes.size, keepOpen = true)
            else TestModelReply(bytes.copyOfRange(from, bytes.size), 206, range = "bytes $from-")
        }
        scene(emptySet(), mapOf(BALANCED to server)) {
            openTool()
            awaitReady()
            selectWithoutModel()
            ui({ holder.download() })
            await("nothing arrived") { stores.sumOf { it.usedBytes() } == 1000L }
            ui({ holder.cancelDownload() })
            assertEquals(listOf(null, null, SubjectMaskPhase.Idle), subject.run { listOf(download, notice, phase) })
            // 断开发生在别的线程上，机器忙时会晚一点：等到真的断开再看留下了什么。
            assertTrue("the connection stays open", server.hungUp.await(10, TimeUnit.SECONDS))
            settle()
            assertEquals("kept for the next time", 1000L, stores.sumOf { it.usedBytes() })
            assertEquals(1, detections.size)
            assertEquals(emptySet<SubjectLevel>(), subject.installed)

            selectWithoutModel()
            ui({ holder.download() })
            await("it cannot be downloaded again") { detections.size == 3 }
            assertEquals("only the rest is asked for", listOf(null, 1000), server.requests.toList())
        }
    }

    /** 第一次连接断开之前发生的事，决定要不要自己接着下。 */
    @Test fun aBrokenDownloadGoesOnOnlyWhereTheUserWantsIt() {
        val bytes = archives.getValue(BALANCED).bytes
        val half = bytes.size / 2
        for ((name, goesOn, event) in listOf<Triple<String, Boolean, Scene.() -> Unit>>(
            Triple("nothing", true) {},
            Triple("left the tool", false) { ui({ model.discardDraft() }) },
            Triple("Wi-Fi was replaced by mobile data", false) { metered = true },
        )) {
            val server = TestModelServer { from ->
                if (from == null) TestModelReply(bytes.copyOf(half), length = bytes.size, stall = true)
                else TestModelReply(bytes.copyOfRange(from, bytes.size), 206, range = "bytes $from-")
            }
            scene(emptySet(), mapOf(BALANCED to server)) {
                openTool()
                awaitReady()
                val prompt = selectWithoutModel()
                ui({ holder.download() })
                await("$name: nothing arrived") { stores.sumOf { it.usedBytes() } == half.toLong() }
                event()
                server.resume()
                await("$name: still downloading") { subject.download == null }
                settle()
                assertEquals(name, if (goesOn) setOf(BALANCED) else emptySet<SubjectLevel>(), subject.installed)
                if (!goesOn) {
                    assertEquals("$name: no other request", listOf<Int?>(null), server.requests.toList())
                    if (metered) assertEquals(prompt.copy(metered = true), subject.phase) else { openTool(); selectWithoutModel() }
                    ui({ holder.download() })
                    await("$name: the next try did not finish") { subject.installed == setOf(BALANCED) }
                }
                assertEquals("$name: the rest is asked for once", listOf(null, half), server.requests.toList())
            }
        }
    }

    @Test fun everyDownloadProblemHasItsOwnMessageAndMayBeTriedAgain() {
        val huge = 100_000_000_000_000L
        for ((failure, problem) in mapOf(
            AiModelFailure.SERVER to server(BALANCED, status = 404),
            AiModelFailure.NETWORK to server(BALANCED, limit = 1000),
            AiModelFailure.DAMAGED to server(BALANCED, damaged = true),
            AiModelFailure.DISK_SPACE to server(BALANCED),
            AiModelFailure.FILE_SYSTEM to server(BALANCED),
        )) scene(emptySet(), mapOf(BALANCED to problem), claimedBytes = if (failure == AiModelFailure.DISK_SPACE) huge else 0) {
            openTool()
            awaitReady()
            metered = true
            val prompt = selectWithoutModel()
            val root = File(harness.root, "AiModels")
            if (failure == AiModelFailure.FILE_SYSTEM) root.apply { deleteRecursively() }.writeText("not a folder")
            metered = false
            ui({ holder.download() })
            await("$failure was not reported") { subject.notice != null }
            val notice = subject.notice as SubjectMaskNotice.DownloadFailed
            assertEquals(failure, notice.failure)
            assertTrue("$failure: ${notice.requiredMb} MB", if (failure == AiModelFailure.DISK_SPACE) notice.requiredMb > 100_000_000 else notice.requiredMb == 0)
            assertEquals(prompt.copy(metered = false) to null, subject.phase to subject.download)
            assertEquals(1, detections.size)
        }
    }

    /** 说明显示出来以后才换成移动网络，不能一点就用流量下载几十 MB。 */
    @Test fun aTapNeverStartsADownloadOverMobileDataWithoutSayingSo() {
        val bytes = archives.getValue(BALANCED).bytes
        for (offlineFirst in listOf(true, false)) {
            val online = AtomicBoolean(!offlineFirst)
            val server = TestModelServer { if (online.get()) TestModelReply(bytes) else null }
            scene(emptySet(), mapOf(BALANCED to server)) {
                openTool()
                awaitReady()
                val prompt = selectWithoutModel()
                if (offlineFirst) {
                    ui({ holder.download() })
                    await("the failure was not reported") { subject.notice == SubjectMaskNotice.DownloadFailed(AiModelFailure.NETWORK, 0) }
                }
                assertEquals("no network is not a metered one", prompt.copy(metered = false), subject.phase)
                val before = server.requests.size
                metered = true
                online.set(true)
                ui({ holder.download() })
                settle()
                assertEquals("offline first: $offlineFirst", listOf(prompt.copy(metered = true), null, null), subject.run { listOf(phase, download, notice) })
                assertEquals("nothing is sent yet", before, server.requests.size)
                ui({ holder.download() })
                await("the user agreed") { subject.installed == setOf(BALANCED) }
                assertEquals(before + 1, server.requests.size)
            }
        }
    }

    @Test fun aDownloadThatFailsAfterLeavingSaysNothing() = scene(emptySet(), mapOf(BALANCED to server(BALANCED, limit = 1000, stall = true, damaged = true))) {
        openTool()
        awaitReady()
        selectWithoutModel()
        ui({ holder.download() }, { model.discardDraft() })
        resume(BALANCED)
        await("still downloading") { subject.download == null }
        settle()
        assertEquals("nobody is looking", SubjectMaskPhase.Idle to null, subject.phase to subject.notice)
        openTool()
        settle()
        assertEquals("nobody asked on this visit", SubjectMaskPhase.Idle to null, subject.phase to subject.notice)
    }

    @Test fun modelsAreRemovedOnceNothingReadsThem() = scene {
        openTool()
        awaitReady()
        val size = runBlocking { holder.modelBytes() }
        assertTrue("$size", size > 9_000_000)
        val detection = select()
        fun remove() = scope.launch { holder.removeModels() }
        runBlocking { harness.onMain(::remove).join() }
        assertEquals("not while selecting", size, runBlocking { holder.modelBytes() })
        ui({ holder.cancel() })
        val removal = harness.onMain(::remove)
        settle()
        assertEquals("the engine has not stopped yet", size, runBlocking { holder.modelBytes() })
        detection.finish()
        runBlocking { removal.join() }
        assertEquals(0L, runBlocking { holder.modelBytes() })
        assertEquals(emptySet<SubjectLevel>(), subject.installed)
        selectWithoutModel()
    }

    private companion object {
        val archives = SubjectLevel.entries.associateWith { level ->
            TestModelArchive(linkedMapOf(
                "manifest.json" to """{"level":"$level"}""".toByteArray(),
                "model.onnx" to Random(level.ordinal).nextBytes(2_000_000 + level.ordinal * 1_000_000),
            ))
        }

        /** 编号与 sony2fuji_subject_outcome 相同。 */
        fun outcome(code: Int, level: SubjectLevel = BALANCED) = SubjectMaskNativeResult(code, level.ordinal, 0, 0, null, null, null)
        fun found(level: SubjectLevel) = SubjectMaskNativeResult(0, level.ordinal, 8, 4, "AAAA",
            "birefnet-lite-${512 + level.ordinal * 256}/subject/1", null)
    }
}
