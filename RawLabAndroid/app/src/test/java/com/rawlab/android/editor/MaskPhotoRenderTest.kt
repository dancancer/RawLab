package com.rawlab.android.editor

import com.rawlab.android.editor.canvas.NormalizedRect
import com.rawlab.android.editor.canvas.ViewportRoiRequest
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** 改蒙版时照片要不要重画：不影响照片的图层怎么改都不画，影响的要边画边更新，停手后补一张清楚的。 */
class MaskPhotoRenderTest {
    private val exposure = LocalMaskAdjustments(exposureEv = 1f)

    private fun layer(id: String = "layer", adjustments: LocalMaskAdjustments = LocalMaskAdjustments()) =
        LocalMaskLayer(id = id, adjustments = adjustments, components = listOf(
            LocalMaskComponent(id = "$id-brush", kind = MaskComponentKind.BRUSH),
        ))

    /** 照片已经打开，蒙版工具里是 [layers]；[photos] 记下之后每一次画照片，[hold] 不为空时画清楚的照片要等它放行。 */
    private inner class Scene(private val harness: EditorViewModelTestHarness, vararg layers: LocalMaskLayer) {
        val photos = CopyOnWriteArrayList<Work.Preview>()
        val tiles = CopyOnWriteArrayList<Work.DetailPreview>()
        @Volatile var hold: CountDownLatch? = null
        @Volatile var holdTile: CountDownLatch? = null
        val model = harness.createViewModel(detailDebounceDelayMs = 0L, renderHandler = { work, _ ->
            if (work is Work.Preview) {
                photos += work
                if (!work.interactive) hold?.await(5, TimeUnit.SECONDS)
                WorkResult.Preview(work, TestBitmaps.pair(4000, 3000))
            } else {
                if (work is Work.DetailPreview) { tiles += work; holdTile?.await(5, TimeUnit.SECONDS) }
                harness.defaultRender(work)
            }
        })
        val state get() = harness.onMain { model.state.value }

        init {
            harness.onMain { model.importPhoto(harness.createTempPhoto("masks.raw").second) }
            harness.awaitState(model) { it.canBeginDraft }
            harness.onMain {
                model.beginDraft(AdjustmentGroup.LOCAL_MASKS)
                update(interactive = false) { LocalMaskStackSettings(layers.toList()) }
            }
            harness.awaitState(model) { it.draftReady }
            photos.clear()
        }

        private fun update(interactive: Boolean, change: (LocalMaskStackSettings) -> LocalMaskStackSettings) {
            val draft = model.state.value.draft!!
            model.updateWorkspaceDraft(draft.update(draft.value.copy(localMasks = change(draft.value.localMasks)), interactive), interactive)
        }

        fun changeLayer(id: String = "layer", interactive: Boolean = false, change: (LocalMaskLayer) -> LocalMaskLayer) = harness.onMain {
            update(interactive) { stack -> LocalMaskStackSettings(stack.layers.map { if (it.id == id) change(it) else it }) }
        }

        fun paint(id: String = "layer", moves: Int = 20, eachMove: () -> Unit = {}) {
            val start = state.draft!!.value.localMasks.layers.single { it.id == id }.components.single()
            for (step in 1..moves) {
                val points = List(step + 1) { MaskPoint(0.1f + it * 0.01f, 0.5f) }
                val brush = start.copy(brush = BrushMask(start.brush.strokes + BrushStroke(points = points)))
                changeLayer(id, interactive = true) { it.copy(components = listOf(brush)) }
                eachMove()
            }
            changeLayer(id) { it }
        }
    }

    private fun scene(vararg layers: LocalMaskLayer, body: Scene.(EditorViewModelTestHarness) -> Unit) =
        EditorViewModelTestHarness().use { harness -> Scene(harness, *layers).body(harness) }

    @Test fun layersThatCannotChangeThePhotoNeverRenderIt() {
        for (layer in listOf(layer(), layer(adjustments = exposure).copy(enabled = false), layer(adjustments = exposure).copy(amount = 0f))) {
            scene(layer) { harness ->
                paint { assertTrue(state.exact && !state.rendering) }
                harness.drainMain()
                assertTrue(state.draftReady)
                assertEquals(21, state.draft!!.value.localMasks.layers.single().components.single().brush.strokes.single().points.size)
                harness.onMain { model.undoDraft() }
                assertEquals(0, state.draft!!.value.localMasks.layers.single().components.single().brush.strokes.size)
                assertEquals(0, photos.size)

                changeLayer { it.copy(enabled = true, amount = 100f, adjustments = exposure) }
                harness.awaitState(model) { it.draftReady }
                assertEquals("Now the layer counts", 1, photos.size)
            }
        }
    }

    @Test fun anAdjustedLayerUpdatesThePhotoWhilePaintingAndEndsExact() = scene(layer(adjustments = exposure)) { harness ->
        var shown = 0
        var last = state.preview
        paint {
            Thread.sleep(5)
            state.preview.let { if (it !== last) { last = it; shown++ } }
        }
        harness.awaitState(model) { it.draftReady }
        assertTrue("The photo changed $shown times during the stroke", shown > 0)
        assertEquals("One exact photo after the stroke", listOf(false), photos.dropWhile { it.interactive }.map { it.interactive })
        assertEquals(state.visibleEdits, photos.last().edits)
    }

    @Test fun paintingAnUnadjustedLayerDoesNotRestartARunningExactRender() =
        scene(layer("photo", exposure), layer("empty")) { harness ->
            val gate = CountDownLatch(1)
            hold = gate
            changeLayer("photo") { it.copy(amount = 50f) }
            repeat(3) { paint("empty") }
            gate.countDown()
            harness.awaitState(model) { it.draftReady }
            assertEquals(1, photos.size)
        }

    @Test fun sharpTilesKeepLoadingWhilePaintingAnUnadjustedLayer() = scene(layer()) { harness ->
        val gate = CountDownLatch(1)
        holdTile = gate
        harness.onMain {
            model.updateDetailRequest(ViewportRoiRequest(
                visibleRect = NormalizedRect(0.05f, 0.05f, 0.20f, 0.25f), overscanRect = NormalizedRect(0.03f, 0.03f, 0.22f, 0.27f),
                zoomScale = 1f, baseScale = 1600f / 4000f, maxOutputLongEdge = 2048,
            ))
        }
        paint()
        gate.countDown()
        harness.awaitState(model) { it.detailTiles.isNotEmpty() }
        assertEquals(1, tiles.size)
    }
}
