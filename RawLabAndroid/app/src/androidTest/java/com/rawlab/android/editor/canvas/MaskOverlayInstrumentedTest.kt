package com.rawlab.android.editor.canvas

import android.app.Application
import android.content.ComponentCallbacks2
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Gainmap
import android.graphics.Paint
import android.net.Uri
import android.os.Build
import android.os.SystemClock
import androidx.compose.ui.geometry.Offset
import androidx.lifecycle.ViewModelStore
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.EditorViewModel
import com.rawlab.android.engine.FilmEmulsionSettings
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.OpticalDiffusionSettings
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.io.File
import java.nio.ByteBuffer

/** 照片上的蒙版区域：颜色只落在选区里，并且跟着手指更新。 */
class MaskOverlayInstrumentedTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val context = instrumentation.targetContext

    @Test fun unselectedPlacesStayUntouched() {
        val photo = photo(600, 400)
        try {
            val overlay = NativeProcessor(NativeProcessor.CPU).use { processor ->
                requireNotNull(processor.renderMaskOverlay(photo, null, circle(0.25f), 600, inputKind = PhotoInputKind.RASTER))
            }
            assertTrue(overlay.isPremultiplied)
            val bytes = ByteBuffer.allocate(overlay.byteCount).also(overlay::copyPixelsToBuffer).array()
            fun pixel(x: Int, y: Int) = List(4) { bytes[y * overlay.rowBytes + x * 4 + it].toInt() and 0xFF }
            assertEquals(listOf(0, 0, 0, 0), pixel(550, 350))
            val (red, green, _, alpha) = pixel(150, 200)
            assertTrue("The selected centre is tinted, alpha $alpha", alpha in 120..160 && red == alpha && green < alpha / 2)
        } finally { photo.delete() }
    }

    @Test fun strokesAtThePointLimitStillRenderAndSave() {
        val photo = photo(300, 200)
        val directory = File(context.cacheDir, "mask-limit-${System.nanoTime()}")
        try {
            val strokes = List(64) { stroke -> BrushStroke(radius = 0.02f, points = List(512) { MaskPoint((stroke * 512 + it) / 32771f, 0.2f) }) }
            val layer = circle(0.25f).localMasks.layers.single()
            val brush = LocalMaskComponent(id = "brush", kind = MaskComponentKind.BRUSH, brush = BrushMask(strokes))
            val settings = EditSettings(localMasks = LocalMaskStackSettings(listOf(
                layer.copy(components = layer.components + brush, adjustments = LocalMaskAdjustments(exposureEv = 1f)),
            )))
            NativeProcessor(NativeProcessor.CPU).use { processor ->
                processor.preview(photo, null, settings, 300, interactive = false, inputKind = PhotoInputKind.RASTER)
                val overlay = requireNotNull(processor.renderMaskOverlay(photo, null, settings, 300, inputKind = PhotoInputKind.RASTER))
                assertTrue(Color.alpha(overlay.getPixel(200, 40)) > 120)
                assertEquals(0, Color.alpha(overlay.getPixel(200, 150)))
            }
            val identity = PhotoIdentity("content://photos/limit")
            EditStore(directory).save(identity, settings)
            assertEquals(settings.localMasks, EditStore(directory).load(identity)!!.localMasks)
        } finally { photo.delete(); directory.deleteRecursively() }
    }

    @Test fun aFullBrushKeepsTheAnalogLook() {
        val photo = photo(600, 400) { it.drawRect(250f, 150f, 350f, 250f, Paint().apply { color = Color.WHITE }) }
        try {
            NativeProcessor(NativeProcessor.CPU).use { processor ->
                val masked = circle(0.25f, LocalMaskAdjustments(exposureEv = 1f))
                val plain = processor.pixels(photo, masked)
                for (look in listOf(
                    masked.copy(opticalDiffusionJson = OpticalDiffusionSettings(enabled = true).toJson()),
                    masked.copy(filmEmulsionJson = FilmEmulsionSettings(enabled = true).toJson()),
                )) {
                    val few = processor.pixels(photo, look)
                    assertFalse("The look shows", few.contentEquals(plain))
                    assertFalse("The mask shows", few.contentEquals(processor.pixels(photo, look.copy(localMasks = LocalMaskStackSettings()))))
                    assertArrayEquals(few, processor.pixels(photo, look.withFullBrush()))
                }
            }
        } finally { photo.delete() }
    }

    @Test fun aFullBrushLeavesAutomaticAdjustmentsUnchanged() {
        val jpeg = photo(600, 400) { it.drawColor(Color.rgb(190, 120, 60)) }
        val dng = File(context.cacheDir, "mask-overlay-${System.nanoTime()}.dng")
        try {
            instrumentation.context.assets.open("bayer-demosaic.dng").use { input -> dng.outputStream().use(input::copyTo) }
            for ((file, kind) in listOf(jpeg to PhotoInputKind.RASTER, dng to PhotoInputKind.RAW)) {
                val few = circle(0.25f, LocalMaskAdjustments(exposureEv = 1f)).copy(customWb = kind == PhotoInputKind.RAW, temperature = 3200f)
                /** 每次都用新的处理器，前一次留下的参数不会混进来。 */
                fun <T> measure(settings: EditSettings, read: NativeProcessor.(EditSettings) -> T): T =
                    NativeProcessor(NativeProcessor.CPU).use { it.read(settings) }
                fun NativeProcessor.exposure(settings: EditSettings) = autoExposure(file, settings, kind)
                fun NativeProcessor.whiteBalance(settings: EditSettings) = sampleWhiteBalance(file, null, settings, 300, kind, 0.5f, 0.8f)
                fun NativeProcessor.migration(settings: EditSettings) =
                    migrateProcessing(file, null, settings.copy(processing = ProcessingIdentity.C5), kind, -1L).quality
                assertNotEquals("$kind: the settings count", measure(EditSettings()) { exposure(it) }, measure(few) { exposure(it) })
                assertEquals("$kind", measure(few) { exposure(it) }, measure(few.withFullBrush()) { exposure(it) })
                assertEquals("$kind", NativeProcessor.WbProbeAvailability.AVAILABLE, measure(few) { whiteBalance(it) }.availability)
                assertEquals("$kind", measure(few) { whiteBalance(it) }, measure(few.withFullBrush()) { whiteBalance(it) })
                assertEquals("$kind", measure(few) { migration(it) }, measure(few.withFullBrush()) { migration(it) })
            }
        } finally { jpeg.delete(); dng.delete() }
    }

    @Test fun maskAreaFollowsTheFingerAndStaysHiddenWhenSwitchedOff() = withPhoto(photo(4000, 3000)) { model ->
        assertTrue("The mask area must change before the finger lifts", drag(model, steps = 300) >= 2)
        val settled = awaitOverlay(model)
        assertEquals("The last position is drawn", 255 * 0.55f, Color.alpha(settled.getPixel(settled.width * 3 / 4, settled.height / 2)).toFloat(), 3f)
        instrumentation.runOnMainSync {
            model.updateWorkspaceDraft(model.state.value.draft!!.withMaskSelection(overlayVisible = false))
        }
        assertEquals("A hidden mask area stays hidden", 0, drag(model, steps = 60))
        assertNull(model.localMaskOverlay.value)
    }

    @Test fun maskAreaComesBackAfterMemoryIsReclaimed() = withPhoto(photo(1200, 800)) { model ->
        drag(model, steps = 5)
        val before = awaitOverlay(model)
        val application = context.applicationContext as Application
        fun reclaim(level: Int) = instrumentation.runOnMainSync {
            application.onTrimMemory(level)
            assertNull(model.localMaskOverlay.value)
        }
        instrumentation.runOnMainSync { model.setEditorActive(false) }
        reclaim(ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN)
        SystemClock.sleep(500)
        assertNull("Nothing is drawn in the background", model.localMaskOverlay.value)
        instrumentation.runOnMainSync { model.setEditorActive(true) }
        assertTrue("Back in the editor", before.sameAs(awaitOverlay(model)))
        @Suppress("DEPRECATION") reclaim(ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW)
        assertTrue("Memory reclaimed while editing", before.sameAs(awaitOverlay(model)))
    }

    @Test fun aStrokeTakenBackLeavesNoMaskArea() = withPhoto(photo(4000, 3000)) { model ->
        fun areaAtTheStroke() = awaitOverlay(model).let { Color.alpha(it.getPixel(it.width * 3 / 4, it.height / 4)) }
        val finger = Offset(600f, 150f)
        fun touch(gesture: MaskCanvasGestureSession.() -> Unit) = instrumentation.runOnMainSync {
            val state = MaskCanvasState(model.state.value.draft!!, onUpdateDraft = model::updateWorkspaceDraft)
            MaskCanvasGestureSession(state, PhotoImageRect(0f, 0f, 800f, 600f), model.state.value.preview!!, 24f).run {
                assertTrue(tryBegin(finger))
                gesture()
            }
        }
        instrumentation.runOnMainSync {
            val layer = circle(0.25f).localMasks.layers.single()
            val brush = LocalMaskComponent(id = "brush", kind = MaskComponentKind.BRUSH)
            val draft = model.state.value.draft!!
            model.updateWorkspaceDraft(
                draft.update(draft.value.copy(localMasks = LocalMaskStackSettings(listOf(layer.copy(components = layer.components + brush)))))
                    .withMaskSelection(layerId = "layer", componentId = "brush").withMaskBrushWorkspace(radius = 0.05f, feather = 0f),
            )
        }
        assertEquals(0, areaAtTheStroke())
        for (delay in listOf(0L, 100L)) {
            touch { onUp(finger, false) }
            SystemClock.sleep(delay)
            instrumentation.runOnMainSync { model.undoDraft() }
            assertEquals("A tap undone after $delay ms", 0, areaAtTheStroke())
        }
        touch { onMove(finger + Offset(20f, 0f), true); cancelOnMultiTouchOrAbort() }
        assertEquals("A stroke cancelled by a second finger", 0, areaAtTheStroke())
        touch { onUp(finger, false) }
        assertTrue("A stroke that stays", areaAtTheStroke() > 120)
    }

    @Test fun maskAreaShowsOnAnHdrPhotoEditedInSdr() {
        assumeTrue(Build.VERSION.SDK_INT >= 34)
        withPhoto(photo(1600, 1200, hdr = true)) { model ->
            assertTrue("The photo opens as HDR", model.state.value.photo!!.isHDRSource && model.state.value.edits.isHDREditing)
            instrumentation.runOnMainSync { model.setHDRMode(false) }
            assertNull(awaitState(model) { it.error != null || (it.canExport && !it.edits.isHDREditing) }.error)
            instrumentation.runOnMainSync {
                model.beginDraft(AdjustmentGroup.LOCAL_MASKS)
                model.updateWorkspaceDraft(model.state.value.draft!!.let { it.update(it.value.copy(localMasks = circle(0.25f).localMasks)) })
            }
            val overlay = awaitOverlay(model)
            assertTrue(Color.alpha(overlay.getPixel(overlay.width / 4, overlay.height / 2)) > 120)
            assertEquals(0, Color.alpha(overlay.getPixel(overlay.width - 5, overlay.height - 5)))
        }
    }

    /** 画在照片外的笔画不改变照片，但数量写满后，参数的 JSON 会超过 1 MiB。 */
    private fun EditSettings.withFullBrush(): EditSettings {
        val stroke = BrushStroke(radius = 0.001f, points = List(512) { MaskPoint(-0.9f + it / 1e6f, -0.9f) })
        val brush = LocalMaskComponent(id = "outside", kind = MaskComponentKind.BRUSH, brush = BrushMask(List(64) { stroke }))
        return copy(localMasks = LocalMaskStackSettings(localMasks.layers.map { it.copy(components = it.components + brush) }))
    }

    private fun NativeProcessor.pixels(photo: File, settings: EditSettings): IntArray {
        val bitmap = preview(photo, null, settings, 300, interactive = false, inputKind = PhotoInputKind.RASTER).bitmap()
        return IntArray(bitmap.width * bitmap.height).also { bitmap.getPixels(it, 0, bitmap.width, 0, 0, bitmap.width, bitmap.height) }
    }

    private fun circle(x: Float, adjustments: LocalMaskAdjustments = LocalMaskAdjustments()) = EditSettings(
        localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", adjustments = adjustments, components = listOf(
            LocalMaskComponent(
                id = "circle", kind = MaskComponentKind.RADIAL_GRADIENT,
                radial = RadialGradientMask(center = MaskPoint(x, 0.5f), radiusX = 0.1f, radiusY = 0.1f, feather = 0f),
            ),
        )))),
    )

    /** 每 16 毫秒移动一次，返回拖动中蒙版区域换了几次；换过两次就不再等。 */
    private fun drag(model: EditorViewModel, steps: Int): Int {
        var shown = 0
        var last = model.localMaskOverlay.value
        fun move(step: Int, interactive: Boolean) = instrumentation.runOnMainSync {
            val draft = model.state.value.draft!!
            model.updateWorkspaceDraft(draft.update(draft.value.copy(localMasks = circle(0.25f + step / 2f / steps).localMasks), interactive), interactive)
        }
        for (step in 0 until steps) {
            if (shown == 2) break
            move(step, interactive = true)
            SystemClock.sleep(16)
            model.localMaskOverlay.value.let { if (it !== last) { last = it; shown++ } }
        }
        move(steps, interactive = false)
        return shown
    }

    private fun awaitOverlay(model: EditorViewModel): Bitmap {
        // 停手后还会补画一张清楚的，等它不再变化。
        var last: Bitmap? = null
        var since = SystemClock.uptimeMillis()
        val deadline = since + 30_000
        while (SystemClock.uptimeMillis() < deadline) {
            val now = model.localMaskOverlay.value
            if (now !== last) { last = now; since = SystemClock.uptimeMillis() }
            if (now != null && SystemClock.uptimeMillis() - since > 1500) return now
            SystemClock.sleep(20)
        }
        throw AssertionError("The mask area never appeared")
    }

    private fun awaitState(model: EditorViewModel, condition: (EditorState) -> Boolean): EditorState {
        val deadline = SystemClock.uptimeMillis() + 60_000
        while (!condition(model.state.value) && SystemClock.uptimeMillis() < deadline) SystemClock.sleep(20)
        return model.state.value
    }

    private fun photo(width: Int, height: Int, hdr: Boolean = false, draw: (Canvas) -> Unit = {}): File {
        val bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888).apply { eraseColor(Color.GRAY) }
        draw(Canvas(bitmap))
        if (hdr && Build.VERSION.SDK_INT >= 34) {
            val gain = Bitmap.createBitmap(width / 4, height / 4, Bitmap.Config.ARGB_8888).apply { eraseColor(Color.WHITE) }
            bitmap.gainmap = Gainmap(gain).apply { setRatioMax(4f, 4f, 4f); setDisplayRatioForFullHdr(4f) }
        }
        return File(context.cacheDir, "mask-overlay-${System.nanoTime()}.jpg").also { file ->
            file.outputStream().use { bitmap.compress(Bitmap.CompressFormat.JPEG, 90, it) }
        }
    }

    private fun withPhoto(file: File, body: (EditorViewModel) -> Unit) {
        val owner = ViewModelStore()
        lateinit var model: EditorViewModel
        instrumentation.runOnMainSync {
            model = EditorViewModel(context.applicationContext as android.app.Application)
            owner.put("editor", model)
        }
        try {
            instrumentation.runOnMainSync { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(file)) }
            assertNull(awaitState(model) { it.error != null || it.canExport }.error)
            if (!model.state.value.edits.isHDREditing) {
                instrumentation.runOnMainSync { model.beginDraft(AdjustmentGroup.LOCAL_MASKS) }
                assertNotNull(awaitState(model) { it.draft != null }.draft)
            }
            body(model)
        } finally {
            instrumentation.runOnMainSync { model.discardDraft(); owner.clear() }
            EditStore(File(context.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(file).toString()))
            file.delete()
        }
    }
}
