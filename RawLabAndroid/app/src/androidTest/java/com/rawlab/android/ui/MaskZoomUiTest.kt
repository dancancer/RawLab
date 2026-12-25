package com.rawlab.android.ui

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.net.Uri
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.MainActivity
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.*
import com.rawlab.android.testing.*
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain
import org.junit.runner.RunWith
import org.junit.runners.Parameterized
import java.io.File
import java.util.UUID
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.sin

/**
 * 真实的编辑页面，手指由系统注入。照片上有三个位置已知的色块：在截图里找到它们，手指按上去，
 * 保存的位置就该是色块的位置，画出来的东西也该在手指下面。这里不用应用自己的换算，错了才看得出来。
 */
@RunWith(Parameterized::class)
class MaskZoomUiTest(@Suppress("unused") private val name: String, private val geometry: GeometrySettings) {
    private val compose = createAndroidComposeRule<MainActivity>()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("zh-Hans")).around(ForegroundTestRule()).around(compose)

    private val automation get() = InstrumentationRegistry.getInstrumentation().uiAutomation
    private val model get() = compose.activity.model
    private val draft get() = model.state.value.draft!!
    private val mask get() = draft.value.localMasks.layers.single().components.single()
    private val spot get() = draft.value.spotHeal.items.single()

    private val red = MaskPoint(.665f, .25f)
    private val green = MaskPoint(.735f, .25f)
    private val blue = MaskPoint(.70f, .34f)
    private val photoWidth = 3000
    private val photoHeight = 2000

    /** 三个色块的中心在屏幕上的位置，以及当时的画布。 */
    private lateinit var seen: Map<MaskPoint, Offset>
    private lateinit var seenOn: Rect
    /** 照片的一个像素在屏幕上有多大。 */
    private var scale = 0f
    private var view = ""

    @Test fun strokesLieUnderTheFinger() = atEveryZoom(AdjustmentGroup.LOCAL_MASKS, { it.withBrush() }) {
        touch(line(red, green))
        assertSaved("a stroke", mask.brush.strokes.single().points, red, green)
        assertPaintedWidth()

        change { it.withBrush().withMaskBrushWorkspace(erase = true) }
        touch(line(green, blue))
        assertTrue(mask.brush.strokes.single().erase)
        assertSaved("an erasing stroke", mask.brush.strokes.single().points, green, blue)
    }

    @Test fun gradientsFollowTheFinger() = atEveryZoom(AdjustmentGroup.LOCAL_MASKS, { it.withBrush() }) {
        change { it.withMask(LocalMaskComponent(id = "mask", kind = MaskComponentKind.LINEAR_GRADIENT, linear = LinearGradientMask(red, green))) }
        touch(line(green, blue))
        assertSaved("the end of a linear gradient", listOf(mask.linear.start, mask.linear.end), red, blue)
        assertCircleShown("the end of a linear gradient", blue) { r, g, b -> minOf(g, b) - r > 100 }
        touch(line(red, green))
        assertSaved("the start of a linear gradient", listOf(mask.linear.start, mask.linear.end), green, blue)

        val radial = LocalMaskComponent(id = "mask", kind = MaskComponentKind.RADIAL_GRADIENT,
            radial = RadialGradientMask(center = red, radiusX = green.x - red.x, radiusY = .3f))
        change { it.withMask(radial) }
        touch(line(green, blue))
        val turned = mask.radial.rotationDeg * (Math.PI / 180).toFloat()
        val handle = mask.radial.run { MaskPoint(center.x + radiusX * cos(turned), center.y + radiusX * sin(turned)) }
        assertSaved("the radius of a radial gradient", listOf(mask.radial.center, handle), red, blue)
        change { it.withMask(radial) }
        touch(line(red, blue))
        assertSaved("the centre of a radial gradient", listOf(mask.radial.center), blue)
    }

    @Test fun spotsAndTheirSourceFollowTheFinger() = atEveryZoom(AdjustmentGroup.SPOT_HEAL, { it.withSpots() }) {
        touch(listOf(seen.getValue(red)))
        assertSaved("a spot", listOf(spot.target), red)
        assertCircleShown("a spot", red) { r, g, b -> b - r > 100 && g - r > 60 }
        touch(line(red, blue))
        assertSaved("a moved spot", listOf(spot.target), blue)

        change { it.withSpots(SpotHealItem(id = "spot", sourceMode = SpotHealSourceMode.MANUAL, radius = .003f, target = red, source = blue)) }
        touch(line(blue, green))
        assertSaved("the source of a spot", listOf(spot.target, spot.source!!), red, green)
        assertCircleShown("the source of a spot", green) { r, g, b -> minOf(r, g) - b > 100 }

        change { it.withSpots().withSpotHealWorkspace(shape = SpotHealShape.STROKE.wireValue) }
        touch(line(red, green))
        assertSaved("a healing stroke", spot.points, red, green)
    }

    /** 整张照片、放大并移动、再放大到约 7 倍并移动，每次都从 [prepare] 的样子开始。最后保存，再从磁盘读回来。 */
    private fun atEveryZoom(group: AdjustmentGroup, prepare: (AdjustmentDraft) -> AdjustmentDraft, check: () -> Unit) {
        val file = File(compose.activity.cacheDir, "mask-zoom-${UUID.randomUUID()}.png")
        file.outputStream().use { photo().compress(Bitmap.CompressFormat.PNG, 100, it) }
        val identity = PhotoIdentity(Uri.fromFile(file).toString())
        val store = EditStore(File(compose.activity.filesDir, "edits"))
        try {
            store.save(identity, EditSettings(geometry = geometry))
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(file)) }
            compose.waitUntilEditorReady(model)
            compose.openWorkbenchTool(group.tool)
            compose.waitUntilDraftReady(model)

            var fit = 0f
            // 放大后色块仍离屏幕两边远一点，从边上往里拖会被系统当成返回。
            for ((factor, move) in listOf(1f to Offset.Zero, 3.6f to Offset(-60f, 40f), 2f to Offset(110f, -90f))) {
                // 先放好再找色块：面板随图层展开，画布会变矮。
                change(prepare)
                look()
                if (factor > 1f) pinch(factor, move) else fit = scale
                view = "zoomed ${"%.1f".format(scale / fit)} times"
                check()
            }
            assertTrue(view, scale / fit > 6f)

            val placed = draft.value
            compose.applyWorkbenchDraft(model)
            val saved = store.load(identity)!!
            assertEquals(geometry, saved.geometry)
            assertEquals(placed.localMasks, saved.localMasks)
            assertEquals(placed.spotHeal, saved.spotHeal)
        } finally {
            compose.runOnUiThread { model.discardDraft() }
            store.reset(identity)
            file.delete()
        }
    }

    /** 从红色块画到绿色块之后，屏幕上的宽度就是画笔的直径。 */
    private fun assertPaintedWidth() {
        val from = seen.getValue(red)
        val along = seen.getValue(green) - from
        val middle = from + along / 2f
        val across = Offset(-along.y, along.x) / along.getDistance()
        change { it.withMaskSelection(overlayVisible = true) }
        compose.waitUntil(10_000) { screenshot().isPainted(middle) }
        SystemClock.sleep(1500) // 停手后还会补画一张清楚的。
        val shot = screenshot()
        val width = 1 + listOf(1, -1).sumOf { side ->
            generateSequence(1) { it + 1 }.takeWhile { shot.isPainted(middle + across * (it * side).toFloat()) }.count()
        }
        // 蒙版区域由整张照片的小图放大而来，边上会差一两个小图像素。
        assertEquals("$view: the stroke on the screen", 2 * BRUSH_RADIUS * photoWidth * scale, width.toFloat(), TOLERANCE_PX + 4f * photoWidth / 1600 * scale)
    }

    /** 第一个点和最后一个点应该是 [places] 的位置，中间的点都在它们的连线上。 */
    private fun assertSaved(what: String, saved: List<MaskPoint>, vararg places: MaskPoint) {
        fun onScreen(one: MaskPoint, other: MaskPoint) = hypot((one.x - other.x) * photoWidth, (one.y - other.y) * photoHeight) * scale
        for ((actual, expected) in listOf(saved.first() to places.first(), saved.last() to places.last()))
            assertEquals("$view: $what is saved at $actual, the finger was at $expected. Pixels on the screen", 0f, onScreen(actual, expected), TOLERANCE_PX)
        for (point in saved) {
            val detour = onScreen(point, saved.first()) + onScreen(point, saved.last()) - onScreen(saved.first(), saved.last())
            assertEquals("$view: $what bends at $point", 0f, detour, TOLERANCE_PX)
        }
    }

    /** 屏幕上画的圈，圆心应该在 [place]。 */
    private fun assertCircleShown(what: String, place: MaskPoint, colour: (Int, Int, Int) -> Boolean) {
        val finger = seen.getValue(place)
        val centre = screenshot().centre(Rect(finger, 60f), colour) ?: throw AssertionError("$view: there is no circle for $what")
        assertEquals("$view: the circle of $what is at $centre, the finger at $finger", 0f, (centre - finger).getDistance(), TOLERANCE_PX)
    }

    /** 蒙版显示会把整张照片都染上颜色，认不出色块，所以平时关着。 */
    private fun AdjustmentDraft.withMask(component: LocalMaskComponent) =
        update(value.copy(localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", components = listOf(component))))))
            .withMaskSelection(layerId = "layer", componentId = "mask", overlayVisible = false)

    private fun AdjustmentDraft.withBrush() = withMask(LocalMaskComponent(id = "mask", kind = MaskComponentKind.BRUSH))
        .withMaskBrushWorkspace(radius = BRUSH_RADIUS, feather = 0f, erase = false)

    private fun AdjustmentDraft.withSpots(vararg items: SpotHealItem) = update(value.copy(spotHeal = SpotHealSettings(items.toList())))
        .withSpotHealWorkspace(activeId = items.firstOrNull()?.id, shape = SpotHealShape.CIRCLE.wireValue, radius = .003f)

    private fun change(transform: (AdjustmentDraft) -> AdjustmentDraft) {
        compose.runOnUiThread { model.updateWorkspaceDraft(transform(draft)) }
        settle()
    }

    private fun settle() {
        compose.waitForIdle()
        SystemClock.sleep(300)
    }

    /** 找到三个色块。照片换了大小以后会重画，等它们不再动。 */
    private fun look() {
        var last = emptyMap<MaskPoint, Offset>()
        val deadline = SystemClock.uptimeMillis() + 20_000
        while (SystemClock.uptimeMillis() < deadline) {
            val shot = screenshot()
            val now = listOf(
                red to shot.centre { r, g, b -> r - maxOf(g, b) > 90 },
                green to shot.centre { r, g, b -> g - maxOf(r, b) > 90 },
                blue to shot.centre { r, g, b -> b - maxOf(r, g) > 90 },
            ).mapNotNull { (place, centre) -> centre?.let { place to it } }.toMap()
            if (now.size == 3 && last.size == 3 && now.all { (place, centre) -> (centre - last.getValue(place)).getDistance() < .3f }) {
                seen = now
                seenOn = canvas()
                scale = (now.getValue(green) - now.getValue(red)).getDistance() / ((green.x - red.x) * photoWidth)
                return
            }
            last = now
            SystemClock.sleep(300)
        }
        throw AssertionError("The marks are not on the screen: $last")
    }

    private fun canvas() = compose.onNodeWithTag("photo-canvas").fetchSemanticsNode().let { node ->
        Rect(node.positionOnScreen, Size(node.size.width.toFloat(), node.size.height.toFloat()))
    }

    private fun screenshot(): Bitmap = automation.takeScreenshot().let { shot ->
        shot.copy(Bitmap.Config.ARGB_8888, false).also { shot.recycle() }
    }

    /** [area] 里符合 [colour] 的像素的中心。 */
    private fun Bitmap.centre(area: Rect = canvas(), colour: (Int, Int, Int) -> Boolean): Offset? {
        val left = area.left.toInt(); val top = area.top.toInt()
        val across = area.width.toInt(); val down = area.height.toInt()
        val pixels = IntArray(across * down).also { getPixels(it, 0, across, left, top, across, down) }
        var x = 0.0; var y = 0.0; var count = 0
        for (index in pixels.indices) {
            val pixel = pixels[index]
            if (colour(Color.red(pixel), Color.green(pixel), Color.blue(pixel))) {
                x += index % across + .5; y += index / across + .5; count++
            }
        }
        return if (count < 20) null else Offset(left + (x / count).toFloat(), top + (y / count).toFloat())
    }

    private fun Bitmap.isPainted(point: Offset): Boolean {
        if (point.x < 0f || point.y < 0f || point.x >= width || point.y >= height) return false
        // 照片的灰是 128，没画到的地方不会更暗。
        return Color.green(getPixel(point.x.toInt(), point.y.toInt())) < 110
    }

    private fun line(from: MaskPoint, to: MaskPoint): List<Offset> = line(seen.getValue(from), seen.getValue(to))
    private fun line(from: Offset, to: Offset) = List(25) { from + (to - from) * (it / 24f) }

    /** 两根手指放在色块周围，放大到 [factor] 倍，同时把色块带到画布中间再偏 [move]。 */
    private fun pinch(factor: Float, move: Offset) {
        val from = seen.values.reduce(Offset::plus) / 3f
        val to = canvas().center + move
        val spread = Offset(90f, 0f)
        touch(line(from - spread, to - spread * factor), line(from + spread, to + spread * factor))
        look()
    }

    /** 每根手指走一条路，步数相同。 */
    private fun touch(vararg fingers: List<Offset>) {
        assertEquals("The canvas has changed since the marks were found", seenOn, canvas())
        val started = SystemClock.uptimeMillis()
        fun send(action: Int, count: Int, step: Int) {
            val properties = Array(count) { MotionEvent.PointerProperties().apply { id = it; toolType = MotionEvent.TOOL_TYPE_FINGER } }
            val places = Array(count) { finger ->
                MotionEvent.PointerCoords().apply { x = fingers[finger][step].x; y = fingers[finger][step].y; pressure = 1f; size = 1f }
            }
            val event = MotionEvent.obtain(started, SystemClock.uptimeMillis(), action, count, properties, places, 0, 0, 1f, 1f, 0, 0,
                InputDevice.SOURCE_TOUCHSCREEN, 0)
            assertTrue(automation.injectInputEvent(event, true))
            event.recycle()
        }
        val last = fingers.first().lastIndex
        send(MotionEvent.ACTION_DOWN, 1, 0)
        for (finger in 1 until fingers.size) {
            send(MotionEvent.ACTION_POINTER_DOWN or (finger shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), finger + 1, 0)
        }
        for (step in 1..last) {
            SystemClock.sleep(20)
            send(MotionEvent.ACTION_MOVE, fingers.size, step)
        }
        SystemClock.sleep(50)
        for (finger in fingers.lastIndex downTo 1) {
            send(MotionEvent.ACTION_POINTER_UP or (finger shl MotionEvent.ACTION_POINTER_INDEX_SHIFT), finger + 1, last)
        }
        send(MotionEvent.ACTION_UP, 1, last)
        settle()
    }

    private fun photo(): Bitmap = Bitmap.createBitmap(photoWidth, photoHeight, Bitmap.Config.ARGB_8888).also { bitmap ->
        bitmap.eraseColor(Color.GRAY)
        val canvas = Canvas(bitmap)
        for ((place, colour) in listOf(red to Color.RED, green to Color.GREEN, blue to Color.BLUE)) {
            val x = place.x * photoWidth; val y = place.y * photoHeight
            canvas.drawRect(x - 12, y - 12, x + 12, y + 12, Paint().apply { color = colour })
        }
    }

    companion object {
        private const val BRUSH_RADIUS = .01f
        /** 约 1.5dp。色块在截图里的中心也会差不到一个像素。 */
        private const val TOLERANCE_PX = 4f

        @JvmStatic @Parameterized.Parameters(name = "{0}") fun photos() = listOf(
            arrayOf("whole", GeometrySettings()),
            arrayOf("turned", GeometrySettings(cropX = .15f, cropY = .1f, cropWidth = .8f, cropHeight = .8f, quarterTurns = 1, straightenDegrees = 4f)),
        )
    }
}
