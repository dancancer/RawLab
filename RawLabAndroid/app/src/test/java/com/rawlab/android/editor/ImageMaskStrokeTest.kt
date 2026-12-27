package com.rawlab.android.editor

import androidx.compose.ui.geometry.Offset
import com.rawlab.android.adjustments.resolveSharedFixture
import com.rawlab.android.editor.canvas.MaskCanvasGestureSession
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.PhotoImageRect
import com.rawlab.android.editor.render.Work
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.*
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/** 从手指按下到抬起，检查一笔在图像蒙版上写成什么。 */
class ImageMaskStrokeTest {
    private val raster = RasterMask(4, 4, "AQ+/Zg==", feather = 30f)
    private val canvas = PhotoImageRect(0f, 0f, 800f, 600f)

    private fun draft(brushes: List<LocalMaskComponent> = emptyList(), inverted: Boolean = false): AdjustmentDraft {
        val image = LocalMaskComponent(id = "image", kind = MaskComponentKind.RASTER, raster = raster)
        val layer = LocalMaskLayer(id = "layer", inverted = inverted, components = listOf(image) + brushes)
        return AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings(localMasks = LocalMaskStackSettings(listOf(layer))))
            .withMaskBrushWorkspace(radius = 0.01f, feather = 20f, flow = 70f, density = 90f)
    }

    private fun AdjustmentDraft.components() = value.localMasks.layers.single().components

    /** 手指经过的草稿依次记在 [seen] 里。 */
    private fun session(draft: AdjustmentDraft, seen: MutableList<Pair<AdjustmentDraft, Boolean>>, onFull: () -> Unit = {}) =
        MaskCanvasGestureSession(
            MaskCanvasState(draft, onUpdateDraft = { next, interactive -> seen += next to interactive }, onBrushFull = onFull),
            canvas, TestBitmaps.pair(), hitRadiusPx = 24f,
        )

    private fun paint(draft: AdjustmentDraft, points: List<Offset>, onFull: () -> Unit = {}): AdjustmentDraft {
        val seen = mutableListOf<Pair<AdjustmentDraft, Boolean>>()
        val session = session(draft, seen, onFull)
        assertTrue(session.tryBegin(points.first()))
        points.drop(1).forEach { session.onMove(it, pastSlop = true) }
        session.onUp(points.last(), dragged = points.size > 1)
        return seen.lastOrNull()?.first ?: draft
    }

    @Test fun strokesFollowTheSharedRule() {
        val cases = JSONObject(resolveSharedFixture("image-mask-strokes-v1.json").readText()).getJSONArray("cases")
        for (case in cases.objects()) {
            var draft = draft(brushes(case.optJSONArray("brushes") ?: JSONArray()), case.optBoolean("inverted"))
            case.getJSONArray("steps").objects().forEachIndexed { index, step ->
                val label = "${case.getString("id")}, step $index"
                val points = List(step.getInt("points")) { Offset(if (it % 2 == 0) 160f else 480f, 120f + it * 0.1f) }
                val start = draft.withMaskBrushWorkspace(erase = step.getBoolean("erase"))
                var full = 0
                draft = paint(start, points) { full++ }
                assertEquals("$label: reported full", if (step.optBoolean("full")) 1 else 0, full)
                if (step.optBoolean("full")) {
                    assertEquals("$label: nothing changes", start, draft)
                    return@forEachIndexed
                }
                assertEquals(label, summary(brushes(step.getJSONArray("brushes"))), summary(draft.components().drop(1)))
                assertEquals("$label: the image mask stays", start.components().first(), draft.components().first())
                for (stroke in newStrokes(start, draft)) {
                    assertEquals(label, listOf(0.01f, 20f, 70f, 90f), listOf(stroke.radius, stroke.feather, stroke.flow, stroke.density))
                    for ((kept, drawn) in listOf(stroke.points.first() to points.first(), stroke.points.last() to points.last())) {
                        assertEquals("$label: both ends stay", drawn.x / 800f, kept.x, 1e-4f)
                        assertEquals("$label: both ends stay", drawn.y / 600f, kept.y, 1e-4f)
                    }
                }
            }
        }
    }

    @Test fun whatIsDrawnWhileMovingIsSavedAsOneUndoStep() {
        val start = paint(draft(), listOf(Offset(100f, 100f), Offset(200f, 100f)))
        val seen = mutableListOf<Pair<AdjustmentDraft, Boolean>>()
        val session = session(start.withMaskBrushWorkspace(erase = true), seen)
        assertTrue(session.tryBegin(Offset(400f, 300f)))
        repeat(20) { session.onMove(Offset(400f + it * 10f, 300f), pastSlop = true) }
        val drawn = seen.last().first
        assertTrue(seen.all { it.second })
        session.onUp(Offset(590f, 300f), dragged = true)
        val saved = seen.last()
        assertFalse(saved.second)
        assertEquals(drawn.components().drop(1).map { it.brush }, saved.first.components().drop(1).map { it.brush })
        assertEquals(20, newStrokes(start, saved.first).single().points.size)
        assertEquals(start.undoSteps.size + 1, saved.first.undoSteps.size)
        assertEquals(start.value, saved.first.undo().value)
        assertEquals("image", saved.first.activeMaskComponentId)
    }

    @Test fun aSecondFingerPutsTheDraftBackIncludingRedo() {
        val once = paint(draft(), listOf(Offset(100f, 100f), Offset(200f, 100f)))
        val undone = paint(once, listOf(Offset(300f, 100f), Offset(400f, 100f))).undo()
        assertTrue(undone.undoSteps.isNotEmpty() && undone.redoSteps.isNotEmpty())
        val seen = mutableListOf<Pair<AdjustmentDraft, Boolean>>()
        val session = session(undone, seen)
        assertTrue(session.tryBegin(Offset(400f, 300f)))
        session.onMove(Offset(500f, 300f), pastSlop = true)
        assertNotEquals(undone, seen.last().first)
        session.cancelOnMultiTouchOrAbort()
        assertEquals(undone to false, seen.last())
    }

    @Test fun featherKeepsTheStrokesAndTheDetectedMask() {
        val painted = paint(draft(), listOf(Offset(100f, 100f), Offset(200f, 100f)))
        val image = painted.components().first()
        val softer = painted.update(painted.value.copy(localMasks = LocalMaskStackSettings(painted.value.localMasks.layers.map { layer ->
            layer.copy(components = listOf(image.copy(raster = raster.copy(feather = 80f))) + layer.components.drop(1))
        })))
        val stored = StructuredSettingsCodec.decode(StructuredSettingsCodec.encode(softer.value, "photo_edit"), "photo_edit")
        assertEquals(softer.value.localMasks, stored.localMasks)
        assertEquals(raster.copy(feather = 80f), stored.localMasks.layers.single().components.first().raster)
    }

    @Test fun openingThePhotoAgainKeepsTheStrokesAndShowsTheMaskArea() {
        EditorViewModelTestHarness().use { harness ->
            val (file, uri) = harness.createTempPhoto("painted.raw")
            val photo = ImportedPhoto(uri, file.name, file, sourceFingerprint = "bytes", validateOriginal = {})
            fun open() = harness.createViewModel(renderHandler = { work, _ ->
                harness.defaultRender(if (work is Work.Import) work.copy(retained = photo) else work)
            }).also { model ->
                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) { it.canBeginDraft || it.draft != null }
            }
            val painted = paint(draft(), listOf(Offset(100f, 100f), Offset(200f, 100f)))
            val first = open()
            harness.onMain {
                first.beginDraft(AdjustmentGroup.LOCAL_MASKS)
                first.updateWorkspaceDraft(first.state.value.draft!!.update(painted.value).withMaskSelection(overlayVisible = false))
                first.onBackground()
            }
            val restored = open().state.value.draft!!
            assertEquals(painted.value.localMasks, restored.value.localMasks)
            assertTrue(restored.maskOverlayVisible)
        }
    }

    @Test fun cancellingAStrokeAfterBackgroundSaveStartsDropsItInMemoryAndOnDisk() {
        EditorViewModelTestHarness().use { harness ->
            val (file, uri) = harness.createTempPhoto("screen-off-cancel.raw")
            val holdSave = AtomicBoolean(false)
            val saveEntered = CountDownLatch(1)
            val releaseSave = CountDownLatch(1)
            val photo = ImportedPhoto(uri, file.name, file, sourceFingerprint = "bytes", validateOriginal = {})
            fun open(blockSaves: Boolean) = harness.createViewModel(
                sourceValidator = {
                    {
                        if (blockSaves && holdSave.get()) {
                            saveEntered.countDown()
                            check(releaseSave.await(5, TimeUnit.SECONDS))
                        }
                    }
                },
                renderHandler = { work, _ ->
                    harness.defaultRender(if (work is Work.Import) work.copy(retained = photo) else work)
                },
            ).also { model ->
                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) { it.canBeginDraft || it.draft != null }
            }

            val model = open(blockSaves = true)
            try {
                val baseMasks = draft().value.localMasks
                harness.onMain {
                    model.beginDraft(AdjustmentGroup.LOCAL_MASKS)
                    val initial = model.state.value.draft!!
                    model.updateWorkspaceDraft(initial.update(initial.value.copy(localMasks = baseMasks)).withMaskBrushWorkspace(radius = 0.01f))
                }
                harness.awaitState(model) { it.draftReady }
                val before = model.state.value.draft!!
                val painted = paint(before, listOf(Offset(100f, 100f), Offset(220f, 120f)))

                lateinit var activeSession: MaskCanvasGestureSession
                harness.onMain {
                    val state = MaskCanvasState(model.state.value.draft!!, onUpdateDraft = model::updateWorkspaceDraft)
                    activeSession = MaskCanvasGestureSession(state, canvas, TestBitmaps.pair(), hitRadiusPx = 24f)
                    assertTrue(activeSession.tryBegin(Offset(100f, 100f)))
                    activeSession.onMove(Offset(220f, 120f), pastSlop = true)
                }
                val midStroke = model.state.value.draft!!
                assertTrue(midStroke.interacting)
                assertEquals(before.undoSteps.size + 1, midStroke.undoSteps.size)

                // 模拟锁屏：ON_STOP 先保存草稿再启动后台编辑落盘，系统的 ACTION_CANCEL 随后才到。
                holdSave.set(true)
                harness.onMain { model.onBackground() }
                assertTrue("background save entered", saveEntered.await(5, TimeUnit.SECONDS))
                assertTrue(model.state.value.committingAdjustments)

                // 保存进行中时，仍在交互或未结束手势的修改仍必须被拦截。
                harness.onMain {
                    model.updateWorkspaceDraft(painted.copy(interacting = true), interactive = true)
                    model.updateWorkspaceDraft(painted.copy(interacting = true), interactive = false)
                }
                assertEquals(midStroke, model.state.value.draft)

                // 迟到的系统取消结束手势：应放行恢复，并覆写磁盘上的半笔草稿。
                harness.onMain { activeSession.cancelOnMultiTouchOrAbort() }
                assertEquals(before, model.state.value.draft)
                assertFalse(model.state.value.draft!!.interacting)
                val diskDraft = requireNotNull(
                    EditorDraftStore(File(harness.app.filesDirectory, "editor-draft"))
                        .load(photo.identity, "bytes", model.state.value.edits),
                )
                assertEquals(before.value.localMasks, diskDraft.value.localMasks)
                assertEquals(before.undoSteps.size, diskDraft.undoSteps.size)
                assertFalse(diskDraft.interacting)

                // 手势一旦结束，保存完成前后续修改必须继续被拦截。
                harness.onMain {
                    model.updateWorkspaceDraft(painted, interactive = false)
                    model.updateWorkspaceDraft(painted.copy(interacting = true), interactive = true)
                }
                assertEquals(before, model.state.value.draft)

                releaseSave.countDown()
                harness.awaitState(model) { !it.committingAdjustments }

                // 后台保存已经先结束时，迟到的系统取消同样要覆写磁盘草稿。
                holdSave.set(false)
                lateinit var secondSession: MaskCanvasGestureSession
                harness.onMain {
                    model.setEditorActive(true)
                    val state = MaskCanvasState(model.state.value.draft!!, onUpdateDraft = model::updateWorkspaceDraft)
                    secondSession = MaskCanvasGestureSession(state, canvas, TestBitmaps.pair(), hitRadiusPx = 24f)
                    assertTrue(secondSession.tryBegin(Offset(120f, 120f)))
                    secondSession.onMove(Offset(260f, 140f), pastSlop = true)
                    model.onBackground()
                }
                harness.awaitState(model) { !it.committingAdjustments }
                harness.onMain { secondSession.cancelOnMultiTouchOrAbort() }
                assertEquals(before, model.state.value.draft)

                val reopened = open(blockSaves = false)
                try {
                    val restored = requireNotNull(reopened.state.value.draft)
                    assertEquals(before.value.localMasks, restored.value.localMasks)
                    assertEquals(before.undoSteps.size, restored.undoSteps.size)
                    assertFalse(restored.interacting)
                } finally {
                    harness.onMain { reopened.clearForTest() }
                }
            } finally {
                releaseSave.countDown()
                harness.onMain { model.clearForTest() }
            }
        }
    }

    @Test fun twoFinishedDragsKeepTwoUndoStepsForGradientHandlesHealSpotsAndHealStrokes() {
        fun drag(start: AdjustmentDraft, points: List<Offset>): AdjustmentDraft {
            var current = start
            val gesture = MaskCanvasGestureSession(
                MaskCanvasState(start, onUpdateDraft = { next, _ -> current = next }),
                canvas, TestBitmaps.pair(), hitRadiusPx = 24f,
            )
            assertTrue(gesture.tryBegin(points.first()))
            points.drop(1).forEach { gesture.onMove(it, pastSlop = true) }
            gesture.onUp(points.last(), dragged = true)
            assertFalse("finished drag leaves draft at rest", current.interacting)
            return current
        }

        // 线性渐变控制点拖动两次应产生两步撤销。
        val gradientStart = AdjustmentDraft.begin(
            AdjustmentGroup.LOCAL_MASKS,
            EditSettings(localMasks = LocalMaskStackSettings(listOf(
                LocalMaskLayer(id = "g", components = listOf(LocalMaskComponent(id = "gc", kind = MaskComponentKind.LINEAR_GRADIENT))),
            ))),
        ).withMaskSelection("g", "gc")
        val gradientAfterOne = drag(gradientStart, listOf(Offset(200f, 150f), Offset(280f, 190f)))
        assertEquals(gradientStart.undoSteps.size + 1, gradientAfterOne.undoSteps.size)
        val gradientAfterTwo = drag(gradientAfterOne, listOf(Offset(280f, 190f), Offset(360f, 230f)))
        assertEquals(gradientStart.undoSteps.size + 2, gradientAfterTwo.undoSteps.size)
        assertEquals(gradientAfterOne.value, gradientAfterTwo.undo().value)
        assertEquals(gradientStart.value, gradientAfterTwo.undo().undo().value)

        // 修复点拖动两次应产生两步撤销。
        val spotStart = AdjustmentDraft.begin(
            AdjustmentGroup.SPOT_HEAL,
            EditSettings(spotHeal = SpotHealSettings(listOf(
                SpotHealItem(id = "s", sourceMode = SpotHealSourceMode.MANUAL, target = MaskPoint(0.5f, 0.5f), source = MaskPoint(0.75f, 0.25f)),
            ))),
        )
        val spotAfterOne = drag(spotStart, listOf(Offset(400f, 300f), Offset(440f, 320f)))
        assertEquals(spotStart.undoSteps.size + 1, spotAfterOne.undoSteps.size)
        val spotAfterTwo = drag(spotAfterOne, listOf(Offset(440f, 320f), Offset(480f, 340f)))
        assertEquals(spotStart.undoSteps.size + 2, spotAfterTwo.undoSteps.size)
        assertEquals(spotAfterOne.value, spotAfterTwo.undo().value)
        assertEquals(spotStart.value, spotAfterTwo.undo().undo().value)

        // 修复画笔涂抹两次应产生两步撤销。
        val strokeStart = AdjustmentDraft.begin(AdjustmentGroup.SPOT_HEAL, EditSettings())
            .withSpotHealWorkspace(shape = SpotHealShape.STROKE.wireValue)
        val strokeAfterOne = drag(strokeStart, listOf(Offset(160f, 160f), Offset(240f, 180f), Offset(300f, 200f)))
        assertEquals(strokeStart.undoSteps.size + 1, strokeAfterOne.undoSteps.size)
        val strokeAfterTwo = drag(strokeAfterOne, listOf(Offset(400f, 260f), Offset(480f, 280f), Offset(540f, 300f)))
        assertEquals(strokeStart.undoSteps.size + 2, strokeAfterTwo.undoSteps.size)
        assertEquals(strokeAfterOne.value, strokeAfterTwo.undo().value)
        assertEquals(strokeStart.value, strokeAfterTwo.undo().undo().value)
    }

    private fun newStrokes(before: AdjustmentDraft, after: AdjustmentDraft): List<BrushStroke> = after.components().flatMap { component ->
        component.brush.strokes.drop(before.components().firstOrNull { it.id == component.id }?.brush?.strokes?.size ?: 0)
    }

    private fun summary(brushes: List<LocalMaskComponent>) = brushes.map { brush ->
        listOf(brush.kind, brush.op, brush.enabled, brush.inverted, brush.opacity) to
            brush.brush.strokes.map { if (it.erase) -it.points.size else it.points.size }
    }

    private fun brushes(list: JSONArray) = list.objects().mapIndexed { index, item ->
        val strokes = item.getJSONArray("strokes")
        LocalMaskComponent(
            id = "brush$index",
            kind = MaskComponentKind.BRUSH,
            op = MaskBoolOp.entries.first { it.wireValue == item.getString("op") },
            enabled = item.optBoolean("enabled", true),
            inverted = item.optBoolean("inverted"),
            opacity = item.optDouble("opacity", 100.0).toFloat(),
            brush = BrushMask((0 until strokes.length()).flatMap { entry ->
                val (count, points) = strokes.getJSONArray(entry).let { it.getInt(0) to it.getInt(1) }
                val stroke = BrushStroke(erase = points < 0, points = List(kotlin.math.abs(points)) { MaskPoint(0.5f, 0.5f) })
                List(count) { stroke }
            }),
        )
    }

    private fun JSONArray.objects() = (0 until length()).map(::getJSONObject)
}
