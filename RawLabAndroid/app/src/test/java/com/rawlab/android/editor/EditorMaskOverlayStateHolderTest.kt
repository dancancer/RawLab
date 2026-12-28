package com.rawlab.android.editor

import android.graphics.Bitmap
import com.rawlab.android.editor.render.MaskOverlayRenderKey
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** 自动蒙版刚打开时在后台解码照片，不耽误蒙版区域。用真实的编辑会话，只替换绘制。 */
class EditorMaskOverlayStateHolderTest {
    /** 一次绘制。[finish] 之前不返回，和本机处理器一样占着后台线程。 */
    private class Drawing(edits: EditSettings, val key: MaskOverlayRenderKey) {
        private val finished = CountDownLatch(1)
        val layer = edits.localMasks.layers.single()
        val bitmap: Bitmap = TestBitmaps.stub()
        /** 画的不是用户的图层，只是为了把照片解码出来。 */
        val decodes = key.layerId == null
        val readsPhoto = layer.components.any { component -> component.brush.strokes.any { it.autoMask } }
        fun finish() = finished.countDown()
        fun await() = bitmap.also { finished.await(20, TimeUnit.SECONDS) }
    }

    private class Scene(kind: PhotoInputKind) : AutoCloseable {
        private val harness = EditorViewModelTestHarness()
        val drawings = CopyOnWriteArrayList<Drawing>()
        val decodes get() = drawings.count { it.decodes }
        val model = harness.onMain {
            EditorViewModel(harness.app, harness.createDependencies(
                renderHandler = { work, _ ->
                    val result = harness.defaultRender(work)
                    if (work !is Work.Import || result !is WorkResult.Preview) result
                    else result.copy(request = result.request.copy(photo = result.request.photo.copy(inputKind = kind)))
                },
                maskOverlayRenderer = { edits, key -> Drawing(edits, key).also { drawings += it }.await() },
            ))
        }
        val area get() = harness.onMain { model.localMaskOverlay.value }

        init {
            harness.onMain { model.importPhoto(harness.createTempPhoto().second) }
            harness.awaitState(model) { it.canBeginDraft && it.photo?.inputKind == kind }
            ui { model.beginDraft(AdjustmentGroup.LOCAL_MASKS) }
            harness.awaitState(model) { it.draft?.group == AdjustmentGroup.LOCAL_MASKS }
            draw(brush())
            next(1).finish()
            await("the area never appeared") { area === drawings[0].bitmap }
        }

        fun ui(step: () -> Unit) = harness.onMain(step)
        fun switchAutoMask(on: Boolean) = ui { model.updateWorkspaceDraft(model.state.value.draft!!.withMaskBrushWorkspace(autoMask = on)) }
        fun draw(component: LocalMaskComponent, interactive: Boolean = false) = ui {
            val draft = model.state.value.draft!!
            val masks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", components = listOf(component))))
            model.updateWorkspaceDraft(draft.update(draft.value.copy(localMasks = masks), interactive)
                .withMaskSelection("layer", component.id), interactive)
        }

        /** 第 [count] 次绘制，应该是最近的一次。 */
        fun next(count: Int): Drawing {
            await("drawing $count never started") { drawings.size >= count }
            settle()
            assertEquals("drawings", count, drawings.size)
            return drawings.last()
        }

        /** 等到能发生的都发生完。 */
        fun settle() = repeat(6) { Thread.sleep(15); harness.drainMain() }

        fun await(what: String, condition: () -> Boolean) {
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
            while (!condition()) {
                if (System.nanoTime() > deadline) fail("$what; drawings=${drawings.map { it.key }}")
                Thread.sleep(5)
            }
        }

        override fun close() {
            drawings.forEach(Drawing::finish)
            harness.close()
        }
    }

    private fun scene(kind: PhotoInputKind = PhotoInputKind.RAW, body: Scene.() -> Unit) = Scene(kind).use(body)

    @Test fun switchingAutoMaskOnDecodesARawPhotoOnce() = scene {
        switchAutoMask(true)
        val decode = next(2)
        assertTrue("only a mask that reads the photo makes the core decode it", decode.decodes && decode.readsPhoto && decode.layer.enabled)
        assertEquals("the size the next stroke needs", drawings[0].key.edge to false, decode.key.edge to decode.key.interactive)
        ui { model.updateWorkspaceDraft(model.state.value.draft!!.withMaskBrushWorkspace(radius = 0.2f)) }
        decode.finish()
        next(2)
        assertSame("the user's own area stays", drawings[0].bitmap, area)
        assertEquals("nothing is written into the edit", listOf("layer"), model.state.value.draft!!.value.localMasks.layers.map { it.id })
        draw(brush(autoMask = true))
        next(3).finish()
        next(3)
        assertEquals("the photo is already decoded", 1, decodes)
    }

    @Test fun aStrokeThatReadsThePhotoWaitsForTheDecode() = scene {
        switchAutoMask(true)
        val decode = next(2)
        draw(brush(autoMask = true), interactive = true)
        next(2)
        decode.finish()
        val stroke = next(3)
        assertTrue("the finger is still down", stroke.key.interactive && !stroke.decodes)
        stroke.finish()
        await("the stroke never appeared") { area === stroke.bitmap }
        draw(brush(autoMask = true))
        next(4).finish()
        next(4)
        assertEquals("the first decode was used", 1, decodes)
    }

    @Test fun otherMasksGoFirstAndTheDecodeStartsAgain() = scene {
        switchAutoMask(true)
        val decode = next(2)
        draw(gradient(), interactive = true)
        decode.finish()  // 取消后本机处理器很快返回
        val dragged = next(3)
        assertFalse("the area follows the finger", dragged.decodes)
        dragged.finish()
        await("the area never appeared") { area === dragged.bitmap }
        next(3)
        draw(gradient())
        next(4).finish()
        assertTrue("once the finger is up", next(5).decodes)
    }

    @Test fun reclaimedMemoryIsNotFilledAgain() = scene {
        switchAutoMask(true)
        val decode = next(2)
        ui { model.clearTransientCaches(); model.setEditorActive(true) }
        decode.finish()
        next(3).finish()
        next(3)
        assertEquals("only the area is drawn again", 1, decodes)
    }

    @Test fun switchingAutoMaskOffBeforeTheDecodeStartsNeedsNoPhoto() = scene {
        draw(gradient())
        val area = next(2)
        switchAutoMask(true)
        switchAutoMask(false)
        area.finish()
        next(2)
        assertEquals(0, decodes)
    }

    @Test fun jpegPhotosNeedNoDecode() = scene(PhotoInputKind.RASTER) {
        switchAutoMask(true)
        next(1)
        assertEquals(0, decodes)
    }

    private companion object {
        fun brush(autoMask: Boolean? = null) = LocalMaskComponent(id = "brush", kind = MaskComponentKind.BRUSH, brush = BrushMask(
            listOfNotNull(autoMask?.let { BrushStroke(autoMask = it, points = listOf(MaskPoint(0.3f, 0.3f))) })))
        fun gradient() = LocalMaskComponent(id = "gradient", kind = MaskComponentKind.LINEAR_GRADIENT)
    }
}
