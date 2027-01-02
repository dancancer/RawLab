package com.rawlab.android.editor

import android.graphics.Bitmap
import com.rawlab.android.R
import com.rawlab.android.editor.canvas.NormalizedRect
import com.rawlab.android.editor.canvas.ViewportRoiRequest
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.engine.AiModelStore
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectMaskCalls
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.engine.SubjectMaskNativeResult
import com.rawlab.android.engine.TestModelArchive
import com.rawlab.android.engine.TestModelServer
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.photo.ImportedPhoto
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
import kotlin.coroutines.CoroutineContext

/** 选择背景、复制/复制并反转图层与「只看这一层」的编辑器行为、缓存、防外泄与自动退出测试。 */
class MaskLayerActionsAndIsolationTest {
    private val expPlus = LocalMaskAdjustments(exposureEv = 1.5f)
    private val expMinus = LocalMaskAdjustments(exposureEv = -1.2f)

    private fun brushLayer(
        id: String,
        name: String = id,
        enabled: Boolean = true,
        inverted: Boolean = false,
        amount: Float = 100f,
        adjustments: LocalMaskAdjustments = LocalMaskAdjustments(),
        strokes: List<BrushStroke> = emptyList(),
    ) = LocalMaskLayer(
        id = id,
        name = name,
        enabled = enabled,
        inverted = inverted,
        amount = amount,
        components = listOf(LocalMaskComponent(id = "$id-brush", kind = MaskComponentKind.BRUSH, brush = BrushMask(strokes))),
        adjustments = adjustments,
    )

    private inner class Scene(
        installed: Set<SubjectLevel> = SubjectLevel.entries.toSet(),
        private val servers: Map<SubjectLevel, TestModelServer> = emptyMap(),
        supported: Boolean = true,
    ) : AutoCloseable {
        val harness = EditorViewModelTestHarness()
        val previewWorks = CopyOnWriteArrayList<Work.Preview>()
        val detailWorks = CopyOnWriteArrayList<Work.DetailPreview>()
        @Volatile var holdDetail: CountDownLatch? = null
        @Volatile var answer: ((SubjectLevel) -> SubjectMaskNativeResult)? = null

        private val main = harness.onMain { Thread.currentThread() }
        val scope = CoroutineScope(SupervisorJob() + object : CoroutineDispatcher() {
            override fun isDispatchNeeded(context: CoroutineContext) = Thread.currentThread() !== main
            override fun dispatch(context: CoroutineContext, block: Runnable) {
                runCatching { harness.mainExecutor.execute(block) }
            }
        })
        private val calls = object : SubjectMaskCalls {
            override fun available() = supported
            override fun detect(
                bitmap: Bitmap, width: Int, height: Int, level: Int,
                modelDirectories: Array<String?>, cancelled: ByteBuffer,
            ): SubjectMaskNativeResult {
                val chosen = SubjectLevel.entries[level]
                if (modelDirectories[chosen.ordinal] == null) {
                    return SubjectMaskNativeResult(3, chosen.ordinal, 0, 0, null, null, null)
                }
                return answer?.invoke(chosen)
                    ?: SubjectMaskNativeResult(0, chosen.ordinal, 8, 4, "AAAA", "birefnet-lite-768/subject/1", null)
            }
        }
        private val stores = SubjectLevel.entries.map { level ->
            if (level in installed) {
                TestModelServer(archives.getValue(level).bytes).use {
                    runBlocking { store(level, it.url).download() }
                }
            }
            store(level, servers[level]?.url ?: "http://127.0.0.1:1/model.tar.gz")
        }
        val model = harness.onMain {
            EditorViewModel(
                harness.app,
                harness.createDependencies(
                    editorScope = scope,
                    detailDebounceDelayMs = 0L,
                    subjectEngineFactory = { SubjectMaskEngine(calls, stores) },
                    subjectPictureRenderer = { _, _ -> TestBitmaps.stub() },
                    renderHandler = { work, _ ->
                        when (work) {
                            is Work.Preview -> {
                                previewWorks += work
                                WorkResult.Preview(work, TestBitmaps.pair(4000, 3000))
                            }
                            is Work.DetailPreview -> {
                                detailWorks += work
                                holdDetail?.await(5, TimeUnit.SECONDS)
                                harness.defaultRender(work)
                            }
                            else -> harness.defaultRender(work)
                        }
                    },
                ),
            )
        }
        val state get() = harness.onMain { model.state.value }
        val draft get() = state.draft!!
        val layers get() = draft.value.localMasks.layers

        private fun store(level: SubjectLevel, url: String) = AiModelStore(
            File(harness.root, "AiModels/$level"),
            archives.getValue(level).catalog(url, 0),
            TestModelArchive.KEY,
            allowLoopbackHttp = true,
            reconnectPausesMs = listOf(20),
        )

        init {
            openPhoto("first.raw")
            harness.onMain { model.subjectMask.setWindowReady(true) }
        }

        fun openPhoto(name: String) {
            harness.onMain { model.importPhoto(harness.createTempPhoto(name).second) }
            harness.awaitState(model) { it.canBeginDraft && it.photo?.name == name }
        }

        fun openMaskTool(vararg initial: LocalMaskLayer) {
            harness.onMain { model.beginDraft(AdjustmentGroup.LOCAL_MASKS) }
            harness.awaitState(model) { it.draft?.group == AdjustmentGroup.LOCAL_MASKS }
            if (initial.isNotEmpty()) {
                harness.onMain {
                    val d = model.state.value.draft!!
                    val stack = LocalMaskStackSettings(initial.toList())
                    val first = stack.layers.first()
                    model.updateWorkspaceDraft(
                        d.update(d.value.copy(localMasks = stack)).withMaskSelection(first.id, first.components.firstOrNull()?.id),
                        false,
                    )
                }
            }
            awaitRenderIdle(requireDraftReady = true)
            previewWorks.clear()
            detailWorks.clear()
            harness.previewCache.accepted.clear()
        }

        fun awaitRenderIdle(requireDraftReady: Boolean = true) {
            if (requireDraftReady) {
                harness.awaitState(model) { it.draftReady }
            } else {
                harness.awaitState(model) { it.canBeginDraft }
            }
            val idle = CountDownLatch(1)
            harness.onMain { model.session.actions.performAfterPendingRender { idle.countDown() } }
            assertTrue("render queue did not become idle", idle.await(10, TimeUnit.SECONDS))
            harness.drainMain()
        }

        fun clearPreviewWorksWhenIdle(requireDraftReady: Boolean = true) {
            awaitRenderIdle(requireDraftReady)
            previewWorks.clear()
        }

        fun await(what: String, condition: () -> Boolean) {
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
            while (!condition()) {
                if (System.nanoTime() > deadline) fail("$what; state=${state.isolatedMaskLayerId}, subject=${model.subjectMask.state.value}")
                Thread.sleep(5)
            }
        }

        override fun close() {
            holdDetail?.countDown()
            scope.cancel()
            servers.values.forEach { it.close() }
            harness.close()
        }
    }

    @Test fun selectBackgroundProducesInvertedLayerWithSameRasterAndSingleUndo() = Scene().use { scene ->
        scene.openMaskTool()
        scene.await("subject available") { scene.harness.onMain { scene.model.subjectMask.state.value.available } }

        scene.harness.onMain { scene.model.subjectMask.select() }
        scene.await("subject layer") { scene.layers.size == 1 }
        val subjectLayer = scene.layers.single()

        val beforeBg = scene.draft
        scene.harness.onMain { scene.model.subjectMask.selectBackground() }
        scene.await("background layer") { scene.layers.size == 2 }
        val bgLayer = scene.layers.last()

        assertEquals(scene.harness.onMain { scene.model.session.strings.text(R.string.subject_background_layer_name) }, bgLayer.name)
        assertFalse("subject is not inverted", subjectLayer.inverted)
        assertTrue("background is inverted", bgLayer.inverted)
        assertEquals("same raster payload & lens mark", subjectLayer.components.single().raster, bgLayer.components.single().raster)
        assertTrue(bgLayer.adjustments.isDefault)
        assertEquals(100f, bgLayer.amount, 0f)
        assertEquals(bgLayer.id, scene.draft.activeMaskLayerId)
        assertEquals(beforeBg.undoSteps.size + 1, scene.draft.undoSteps.size)

        // 一步撤销回到选择背景之前。
        scene.harness.onMain { scene.model.undoDraft() }
        assertEquals(1, scene.layers.size)
        assertEquals(subjectLayer.id, scene.draft.activeMaskLayerId)

        // 镜头校正设置变化时，仅含反转背景图像蒙版同样触发“已过时”提醒。
        scene.harness.onMain { scene.model.redoDraft() }
        assertEquals(2, scene.layers.size)
        scene.harness.onMain {
            val d = scene.model.state.value.draft!!
            scene.model.updateWorkspaceDraft(d.update(d.value.copy(localMasks = LocalMaskStackSettings(listOf(bgLayer)))), false)
        }
        val applied = CountDownLatch(1)
        scene.harness.onMain { scene.model.applyDraft { applied.countDown() } }
        assertTrue(applied.await(5, TimeUnit.SECONDS))
        scene.harness.awaitState(scene.model) { it.canBeginDraft }
        scene.harness.onMain { scene.model.edit(scene.model.state.value.edits.copy(lens = LensSettings(distortion = true))) }
        scene.harness.awaitState(scene.model) { it.canBeginDraft && it.edits.lens.distortion }
        scene.openMaskTool()
        scene.await("lens changed notice on inverted background layer") {
            scene.harness.onMain { scene.model.subjectMask.state.value.lensChanged }
        }
    }

    @Test fun selectBackgroundContinuesAsBackgroundAfterModelDownload() {
        val server = TestModelServer(archives.getValue(SubjectLevel.BALANCED).bytes)
        Scene(installed = emptySet(), servers = mapOf(SubjectLevel.BALANCED to server)).use { scene ->
            scene.openMaskTool()
            scene.await("subject available") { scene.harness.onMain { scene.model.subjectMask.state.value.available } }
            scene.harness.onMain { scene.model.subjectMask.selectBackground() }
            scene.await("model prompt") { scene.harness.onMain { scene.model.subjectMask.state.value.phase is SubjectMaskPhase.NeedsModel } }
            scene.harness.onMain { scene.model.subjectMask.download() }
            scene.await("background added after download") { scene.layers.size == 1 }
            val layer = scene.layers.single()
            assertTrue("must remain background after download", layer.inverted)
            assertEquals(scene.harness.onMain { scene.model.session.strings.text(R.string.subject_background_layer_name) }, layer.name)
        }
    }

    @Test fun duplicateAndDuplicateInvertUndoRedoAndBlockWhileInteractingOrOverBudget() = Scene().use { scene ->
        val l1 = brushLayer("l1", name = "主体", enabled = true, inverted = false, amount = 75f, adjustments = expPlus)
        val l2 = brushLayer("l2", name = "天空", enabled = true, inverted = false, amount = 100f, adjustments = expMinus)
        scene.openMaskTool(l1, l2)

        // 正在拖滑块时不响应。
        scene.harness.onMain {
            val d = scene.model.state.value.draft!!
            scene.model.updateWorkspaceDraft(d.update(d.value, interactive = true), interactive = true)
            assertFalse(scene.model.duplicateMaskLayer("l1", invert = false))
            scene.model.updateWorkspaceDraft(d.update(d.value, interactive = false), interactive = false)
        }
        assertEquals(2, scene.layers.size)

        // 复制图层：紧跟原层、成为选中项、一步撤销/重做。
        val beforeDup = scene.draft
        assertTrue(scene.harness.onMain { scene.model.duplicateMaskLayer("l1", invert = false) })
        scene.harness.awaitState(scene.model) { it.draftReady }
        assertEquals(3, scene.layers.size)
        val dup = scene.layers[1]
        assertEquals("l1", scene.layers[0].id)
        assertEquals("l2", scene.layers[2].id)
        assertEquals(dup.id, scene.draft.activeMaskLayerId)
        val copySuffix = scene.harness.onMain { scene.model.session.strings.text(R.string.mask_layer_copy_suffix) }
        assertEquals("主体 $copySuffix", dup.name)
        assertEquals(expPlus, dup.adjustments)
        assertEquals(75f, dup.amount, 0f)
        assertEquals(beforeDup.undoSteps.size + 1, scene.draft.undoSteps.size)

        scene.harness.onMain { scene.model.undoDraft() }
        scene.harness.awaitState(scene.model) { it.draftReady }
        assertEquals(listOf("l1", "l2"), scene.layers.map { it.id })
        assertEquals("l1", scene.draft.activeMaskLayerId)

        scene.harness.onMain { scene.model.redoDraft() }
        scene.clearPreviewWorksWhenIdle()
        assertEquals(3, scene.layers.size)
        assertEquals(dup.id, scene.draft.activeMaskLayerId)

        // 复制并反转：画面不变，不触发无意义重渲染。
        assertTrue(scene.harness.onMain { scene.model.duplicateMaskLayer("l1", invert = true) })
        scene.awaitRenderIdle()
        assertEquals(4, scene.layers.size)
        val inv = scene.layers[1]
        assertTrue(inv.inverted)
        assertTrue(inv.adjustments.isDefault)
        assertEquals(100f, inv.amount, 0f)
        assertEquals(inv.id, scene.draft.activeMaskLayerId)
        assertEquals("duplicate & invert does not change rendered pixels", 0, scene.previewWorks.size)

        // 超过画笔总点数上限时不写入并给出容量说明。
        val stroke = BrushStroke(points = List(LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE) { i ->
            MaskPoint(0.1f + (i % 10) * 0.01f, 0.5f)
        })
        val heavy = brushLayer("heavy", strokes = List(33) { stroke })
        scene.harness.onMain {
            val d = scene.model.state.value.draft!!
            scene.model.updateWorkspaceDraft(d.update(d.value.copy(localMasks = LocalMaskStackSettings(listOf(heavy)))), false)
        }
        assertFalse(scene.harness.onMain { scene.model.duplicateMaskLayer("heavy", invert = false) })
        assertEquals(1, scene.layers.size)
        assertEquals(
            scene.harness.onMain { scene.model.session.strings.text(R.string.subject_stack_full) },
            scene.state.message,
        )
        assertEquals(SubjectMaskNotice.StackFull, scene.harness.onMain { scene.model.subjectMask.state.value.notice })
    }

    @Test fun soloIsolationRendersOnlyTargetLayerUpdatesDisabledSlidersAndNeverLeaks() = Scene().use { scene ->
        val l1 = brushLayer("l1", name = "主体", enabled = true, adjustments = expPlus)
        val l2 = brushLayer("l2", name = "背景", enabled = false, adjustments = expMinus)
        scene.openMaskTool(l1, l2)
        val draftBefore = scene.draft

        // 开启「只看这一层」（针对停用的 l2）：不改编辑/撤销/草稿，画布按启用态仅渲染 l2。
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l2") }
        scene.harness.awaitState(scene.model) { it.draftReady }
        assertEquals("l2", scene.state.activeIsolatedMaskLayerId)
        assertEquals(draftBefore.value, scene.draft.value)
        assertEquals(draftBefore.undoSteps, scene.draft.undoSteps)
        assertEquals(draftBefore.value, scene.state.visibleEdits)
        assertEquals(1, scene.previewWorks.size)
        val isolatedRender = scene.previewWorks.single()
        assertEquals("l2", isolatedRender.isolatedMaskLayerId)
        assertEquals(listOf(l2.copy(enabled = true)), isolatedRender.edits.localMasks.layers)
        assertTrue("solo preview must never enter photo preview cache", scene.harness.previewCache.accepted.isEmpty())

        // 只看停用图层时，拖动它的滑块必须触发画布重渲染！
        scene.clearPreviewWorksWhenIdle()
        scene.harness.onMain {
            val d = scene.model.state.value.draft!!
            val updated = d.value.localMasks.layers.map {
                if (it.id == "l2") it.copy(adjustments = it.adjustments.copy(exposureEv = -2.0f)) else it
            }
            scene.model.updateWorkspaceDraft(d.update(d.value.copy(localMasks = LocalMaskStackSettings(updated))), false)
        }
        scene.awaitRenderIdle()
        assertEquals("editing disabled isolated layer must rerender canvas", 1, scene.previewWorks.size)
        assertEquals(-2.0f, scene.previewWorks.single().edits.localMasks.layers.single().adjustments.exposureEv, 0f)
        assertFalse("persisted layer enabled flag remains false", scene.layers.last().enabled)

        // 直接切到另一层 l1。
        scene.clearPreviewWorksWhenIdle()
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.awaitRenderIdle()
        assertEquals("l1", scene.state.activeIsolatedMaskLayerId)
        assertEquals(listOf(l1), scene.previewWorks.single().edits.localMasks.layers)

        // 100% 清晰小块使用 canvasPreviewEdits：先对与完整画面不同的隔离层 l2 验证能成功加载小块。
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l2") }
        scene.harness.awaitState(scene.model) { it.draftReady }
        val roi = ViewportRoiRequest(
            visibleRect = NormalizedRect(0.05f, 0.05f, 0.20f, 0.25f),
            overscanRect = NormalizedRect(0.03f, 0.03f, 0.22f, 0.27f),
            zoomScale = 1f,
            baseScale = 1600f / 4000f,
            maxOutputLongEdge = 2048,
        )
        scene.harness.onMain { scene.model.updateDetailRequest(roi) }
        scene.await("isolated l2 detail tile accepted") { scene.state.detailTiles.isNotEmpty() }
        assertEquals("l2", scene.detailWorks.last().isolatedMaskLayerId)
        assertEquals(listOf(scene.layers.last().copy(enabled = true)), scene.detailWorks.last().edits.localMasks.layers)

        // 再切到 l1 并卡住在途 solo 小块：退出 solo 后在途小块必须被丢弃且缓存清空，随后重算完整小块。
        val gate = CountDownLatch(1)
        scene.holdDetail = gate
        scene.detailWorks.clear()
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.await("l1 detail request submitted") { scene.detailWorks.isNotEmpty() }
        assertEquals("l1", scene.detailWorks.first().isolatedMaskLayerId)
        assertEquals(listOf(l1), scene.detailWorks.first().edits.localMasks.layers)

        // 退出只看一层（再次点击 l1），再放行旧的 solo 瓦片：旧瓦片不能进入状态，新的完整瓦片会重算。
        scene.previewWorks.clear()
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        assertNull(scene.state.activeIsolatedMaskLayerId)
        assertTrue(scene.state.detailTiles.isEmpty())
        gate.countDown()
        scene.harness.awaitState(scene.model) { it.draftReady }
        scene.await("full stack tile loaded") { scene.state.detailTiles.isNotEmpty() }
        assertNull(scene.detailWorks.last().isolatedMaskLayerId)
        assertEquals(scene.state.visibleEdits.localMasks, scene.detailWorks.last().edits.localMasks)

        // 草稿保存与恢复绝不保留 solo。
        scene.harness.onMain {
            val cur = scene.model.state.value
            val p = cur.photo!!
            if (p.sourceFingerprint == null) {
                scene.model.session.mutable.value = cur.copy(photo = p.copy(sourceFingerprint = "fp-solo-test"))
            }
            scene.model.toggleIsolateMaskLayer("l1")
        }
        scene.harness.awaitState(scene.model) { it.draftReady }
        scene.harness.onMain { scene.model.draftHolder.preserveEditorDraft() }
        val loadedDraft = scene.harness.onMain {
            val photo = scene.model.state.value.photo!!
            scene.model.session.draftStore.load(photo.identity, photo.sourceFingerprint!!, scene.model.state.value.edits)
        }
        assertNotNull(loadedDraft)
        scene.harness.onMain { scene.model.draftHolder.restoreEditorDraft() }
        assertNull("restored draft must not stay isolated", scene.state.activeIsolatedMaskLayerId)

        // 导出参数来源（prepareExportSubmission）读 edits 而非 canvasPreviewEdits。
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        val exportPrep = prepareExportSubmission(
            current = scene.state.copy(operation = Operation.PICK_EXPORT, exportStep = SingleExportStep.OPTIONS),
            destination = null,
            format = ExportFormat.JPEG,
            longEdge = 1200,
            gpuMode = 0,
            cleanup = scene.model.session.dependencies.exportCleanup,
        ) as ExportSubmission.Ready
        assertEquals(scene.state.edits, exportPrep.work.edits)
    }

    @Test fun soloIsolationAutoExitsOnEveryRequiredTrigger() = Scene().use { scene ->
        val l1 = brushLayer("l1", name = "主体", enabled = true, adjustments = expPlus)
        val l2 = brushLayer("l2", name = "背景", enabled = true, adjustments = expMinus)
        scene.openMaskTool(l1, l2)

        // 1) 删除当前隔离层。
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.clearPreviewWorksWhenIdle()
        scene.harness.onMain {
            val d = scene.model.state.value.draft!!
            scene.model.updateWorkspaceDraft(d.update(d.value.copy(localMasks = LocalMaskStackSettings(listOf(l2)))), false)
        }
        scene.awaitRenderIdle()
        assertNull("deleting isolated layer exits solo", scene.state.activeIsolatedMaskLayerId)
        assertEquals(listOf(l2), scene.previewWorks.last().edits.localMasks.layers)

        // 2) 撤销使新增隔离层消失。
        scene.harness.onMain {
            val d = scene.model.state.value.draft!!
            scene.model.updateWorkspaceDraft(d.update(d.value.copy(localMasks = LocalMaskStackSettings(listOf(l2, l1)))), false)
        }
        scene.harness.awaitState(scene.model) { it.draftReady }
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.harness.awaitState(scene.model) { it.draftReady }
        assertEquals("l1", scene.state.activeIsolatedMaskLayerId)
        scene.harness.onMain { scene.model.undoDraft() }
        scene.harness.awaitState(scene.model) { it.draftReady }
        assertNull("undo removing isolated layer exits solo", scene.state.activeIsolatedMaskLayerId)

        // 3) 清空全部蒙版。
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l2") }
        scene.harness.awaitState(scene.model) { it.draftReady }
        scene.harness.onMain {
            val d = scene.model.state.value.draft!!
            scene.model.updateWorkspaceDraft(d.update(d.value.copy(localMasks = LocalMaskStackSettings())), false)
        }
        scene.harness.awaitState(scene.model) { it.draftReady }
        assertNull("clearing all masks exits solo", scene.state.activeIsolatedMaskLayerId)

        // 4) 切到后台（onBackground）与离开前台（setEditorActive(false)）。
        scene.harness.onMain {
            val d = scene.model.state.value.draft!!
            scene.model.updateWorkspaceDraft(d.update(d.value.copy(localMasks = LocalMaskStackSettings(listOf(l1, l2)))), false)
        }
        scene.harness.awaitState(scene.model) { it.draftReady }
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.clearPreviewWorksWhenIdle()
        scene.harness.onMain { scene.model.onBackground() }
        assertNull("onBackground exits solo", scene.state.activeIsolatedMaskLayerId)
        scene.await("onBackground schedules full-stack restore render") { scene.previewWorks.isNotEmpty() }
        assertNull(scene.previewWorks.last().isolatedMaskLayerId)
        scene.harness.onMain { scene.model.setEditorActive(true) }
        scene.awaitRenderIdle()

        // 5) 工具里点“应用”（applyDraft）退出 solo 并提交完整图层栈。
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.harness.awaitState(scene.model) { it.draftReady }
        val applied = CountDownLatch(1)
        scene.harness.onMain { scene.model.applyDraft { applied.countDown() } }
        assertTrue(applied.await(5, TimeUnit.SECONDS))
        scene.harness.awaitState(scene.model) { it.canBeginDraft }
        assertNull("applyDraft exits solo", scene.state.isolatedMaskLayerId)
        assertEquals(2, scene.state.edits.localMasks.layers.size)

        // 6) 工具里无改动时点“应用”和“取消”（discardDraft）均退出 solo 且重绘完整画面！
        scene.openMaskTool()
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.clearPreviewWorksWhenIdle()
        scene.harness.onMain { scene.model.discardDraft() }
        scene.awaitRenderIdle(requireDraftReady = false)
        assertNull("discardDraft exits solo", scene.state.isolatedMaskLayerId)
        assertEquals("discardDraft from solo must rerender full committed edits", 1, scene.previewWorks.size)
        assertEquals(2, scene.previewWorks.single().edits.localMasks.layers.size)

        // 7) 换照片退出 solo。
        scene.openMaskTool()
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.harness.awaitState(scene.model) { it.draftReady }
        scene.harness.onMain { scene.model.session.incrementSourceRevision() }
        assertNull("photo switch exits solo", scene.state.isolatedMaskLayerId)

        // 8) 进入裁剪（beginDraft(GEOMETRY)）与切到 HDR 均退出 solo。
        scene.harness.onMain { scene.model.discardDraft() }
        scene.harness.awaitState(scene.model) { it.canBeginDraft }
        scene.harness.onMain { scene.model.beginDraft(AdjustmentGroup.GEOMETRY) }
        assertNull(scene.state.isolatedMaskLayerId)
        scene.harness.onMain { scene.model.discardDraft() }
        scene.harness.awaitState(scene.model) { it.canBeginDraft }
        scene.openMaskTool()
        scene.harness.onMain { scene.model.toggleIsolateMaskLayer("l1") }
        scene.harness.awaitState(scene.model) { it.draftReady }
        scene.harness.onMain { scene.model.session.actions.onHdrModeChanged() }
        assertNull("HDR mode change exits solo", scene.state.isolatedMaskLayerId)
    }

    private companion object {
        val archives = SubjectLevel.entries.associateWith { level ->
            TestModelArchive(linkedMapOf(
                "manifest.json" to """{"level":"$level"}""".toByteArray(),
                "model.onnx" to ByteArray(64) { level.ordinal.toByte() },
            ))
        }
    }
}
