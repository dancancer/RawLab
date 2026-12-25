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
