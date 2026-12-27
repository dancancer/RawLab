package com.rawlab.android.editor

import androidx.compose.ui.geometry.Offset
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentScope
import com.rawlab.android.adjustments.AdjustmentTransfer
import com.rawlab.android.adjustments.AdjustmentTransferContext
import com.rawlab.android.editor.canvas.MaskCanvasGestureSession
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.PhotoViewport
import com.rawlab.android.editor.canvas.PhotoZoom
import com.rawlab.android.editor.canvas.touchedPhotoRect
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.editor.objectmask.ObjectBox
import com.rawlab.android.editor.objectmask.ObjectDrag
import com.rawlab.android.editor.objectmask.ObjectSelectActions
import com.rawlab.android.editor.objectmask.ObjectSelectUiState
import com.rawlab.android.editor.objectmask.gesture
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test
import kotlin.math.PI
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.sin

/** 放大、移动、裁剪之后，手指放在照片的哪里就存在哪里。 */
class MaskZoomTest {
    private val a = Offset(300f, 600f)
    private val b = Offset(800f, 640f)
    private val c = Offset(700f, 900f)

    /** 竖着拿的手机上，一张 [width] x [height] 的照片放大到 [scale]，再移动 [x]、[y]。 */
    private class View(val geometry: GeometrySettings, scale: Float, x: Float = 0f, y: Float = 0f, val width: Int = 4000, val height: Int = 3000) {
        val canvas = PhotoViewport(width.toFloat(), height.toFloat(), 1080f, 1400f)
        val zoom = PhotoZoom(scale, x, y).constrained(canvas)
        private val source = InspectionGeometryMapper.inferSourceSize(width, height, geometry)

        /** 手指在裁剪后的照片上的位置。 */
        fun onPhoto(finger: Offset) = Offset(
            .5f + (finger.x - canvas.width / 2 - zoom.x) / (width * zoom.scale),
            .5f + (finger.y - canvas.height / 2 - zoom.y) / (height * zoom.scale),
        )

        /** 手指在原图上的位置，蒙版和污点都这样保存。 */
        fun place(finger: Offset): MaskPoint = onPhoto(finger).let { InspectionGeometryMapper.outputNormToSourceNorm(it.x, it.y, source.first, source.second, geometry) }!!
            .let { MaskPoint(it.first, it.second) }

        /** 两个位置在屏幕上大约差多少像素。 */
        fun apart(one: MaskPoint, other: MaskPoint) =
            hypot((one.x - other.x) * source.first, (one.y - other.y) * source.second) * zoom.scale

        /** 手指依次经过 [fingers]。没有画上时返回 null。 */
        fun touch(draft: AdjustmentDraft, fingers: List<Offset>): AdjustmentDraft? {
            val photo = touchedPhotoRect(canvas, zoom, fingers[0].x, fingers[0].y) ?: return null
            var next: AdjustmentDraft? = null
            val state = MaskCanvasState(draft, onUpdateDraft = { value, _ -> next = value })
            val session = MaskCanvasGestureSession(state, photo, TestBitmaps.pair(width, height, renderedGeometry = geometry), hitRadiusPx = 63f)
            if (!session.tryBegin(fingers[0])) return null
            fingers.drop(1).forEach { session.onMove(it, pastSlop = true) }
            session.onUp(fingers.last(), dragged = fingers.size > 1)
            return next
        }

        override fun toString() = "$zoom, $geometry"
    }

    private val geometries = listOf(
        GeometrySettings(),
        GeometrySettings(cropX = .1f, cropY = .2f, cropWidth = .6f, cropHeight = .5f, quarterTurns = 1),
        GeometrySettings(cropX = .2f, cropY = .2f, cropWidth = .6f, cropHeight = .6f, flipHorizontal = true, straightenDegrees = 7f, perspectiveVertical = .1f),
    )

    private fun eachView(check: View.() -> Unit) {
        for (geometry in geometries) {
            View(geometry, scale = .27f).check()
            View(geometry, scale = .97f, x = 900f, y = -500f).check()
            View(geometry, scale = 2.16f, x = -3000f, y = 1500f).check()
        }
    }

    private fun View.assertPlaces(what: String, saved: List<MaskPoint>, fingers: List<Offset>) {
        assertEquals("$what, $this", fingers.size, saved.size)
        for ((point, finger) in saved.zip(fingers)) assertEquals("$what at $finger, $this: $point, not ${place(finger)}", 0f, apart(point, place(finger)), 1f)
    }

    private fun mask(component: LocalMaskComponent, erase: Boolean = false) = AdjustmentDraft.begin(
        AdjustmentGroup.LOCAL_MASKS,
        EditSettings(localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", components = listOf(component))))),
    ).withMaskBrushWorkspace(radius = .001f, erase = erase)

    private fun spots(vararg items: SpotHealItem) =
        AdjustmentDraft.begin(AdjustmentGroup.SPOT_HEAL, EditSettings(spotHeal = SpotHealSettings(items.toList())))

    private fun AdjustmentDraft?.components() = this!!.value.localMasks.layers.single().components
    private fun AdjustmentDraft?.spot() = this!!.value.spotHeal.items.single()

    @Test fun strokesLieUnderTheFinger() = eachView {
        val brush = LocalMaskComponent(kind = MaskComponentKind.BRUSH)
        val image = LocalMaskComponent(kind = MaskComponentKind.RASTER, raster = RasterMask(4, 4, "AQ+/Zg=="))
        for (erase in listOf(false, true)) for (component in listOf(brush, image)) {
            val stroke = touch(mask(component, erase), listOf(a, b, c)).components().last().brush.strokes.single()
            assertPlaces("${component.kind}, erasing: $erase", stroke.points, listOf(a, b, c))
        }
        val healing = touch(spots().withSpotHealWorkspace(shape = SpotHealShape.STROKE.wireValue), listOf(a, b, c)).spot()
        assertPlaces("healing", listOf(healing.target) + healing.points, listOf(a, a, b, c))
    }

    @Test fun gradientsAreGrabbedWhereTheyAreAndFollowTheFinger() = eachView {
        val linear = mask(LocalMaskComponent(kind = MaskComponentKind.LINEAR_GRADIENT, linear = LinearGradientMask(place(a), place(b))))
        touch(linear, listOf(a, c)).components().single().linear.let { assertPlaces("the start", listOf(it.start, it.end), listOf(c, b)) }
        touch(linear, listOf(b, c)).components().single().linear.let { assertPlaces("the end", listOf(it.start, it.end), listOf(a, c)) }

        val radial = radial(place(a), place(b))
        touch(radial, listOf(a, c)).components().single().radial.let { assertPlaces("the centre", listOf(it.center), listOf(c)) }
        touch(radial, listOf(b, c)).components().single().radial.let { assertPlaces("the radius", listOf(it.center, it.handle()), listOf(a, c)) }
    }

    @Test fun spotsAndTheirSourceLieUnderTheFinger() = eachView {
        assertPlaces("a new spot", listOf(touch(spots(), listOf(a)).spot().target), listOf(a))
        val spot = SpotHealItem(id = "spot", sourceMode = SpotHealSourceMode.MANUAL, target = place(a), source = place(b))
        val selected = spots(spot).withSpotHealWorkspace(activeId = "spot")
        touch(selected, listOf(a, c)).spot().let { assertPlaces("a moved spot", listOf(it.target, it.source!!), listOf(c, b)) }
        touch(selected, listOf(b, c)).spot().let { assertPlaces("a moved source", listOf(it.target, it.source!!), listOf(a, c)) }
    }

    @Test fun theBoxForTheObjectLiesUnderTheFinger() = eachView {
        var box: ObjectBox? = null
        var drag: ObjectDrag? = null
        val state = MaskCanvasState(mask(LocalMaskComponent(kind = MaskComponentKind.BRUSH)),
            subject = SubjectMaskActions(objectSelect = ObjectSelectActions(ObjectSelectUiState(available = true, isOpen = true),
                draw = { box = it }, setDrag = { drag = it }, isDragging = { drag != null })))
        state.gesture(touchedPhotoRect(canvas, zoom, a.x, a.y)!!, TestBitmaps.pair(width, height, renderedGeometry = geometry), 63f).run {
            assertTrue(tryBegin(a))
            onMove(c, pastSlop = true)
            onUp(c, dragged = true)
        }
        // 屏幕上的框在原图上可能是斜的，记下的是刚好包住它的那个框。
        val drawn = listOf(a, Offset(c.x, a.y), c, Offset(a.x, c.y)).map(::place)
        val saved = box!!.run { listOf(MaskPoint(x0.toFloat(), y0.toFloat()), MaskPoint(x1.toFloat(), y1.toFloat())) }
        val expected = listOf(MaskPoint(drawn.minOf { it.x }, drawn.minOf { it.y }), MaskPoint(drawn.maxOf { it.x }, drawn.maxOf { it.y }))
        for ((point, wanted) in saved.zip(expected)) assertEquals("$box, not $expected, $this", 0f, apart(point, wanted), 1f)
    }

    @Test fun theColourIsTakenUnderTheFinger() = eachView {
        var picked: Offset? = null
        val state = MaskCanvasState(mask(LocalMaskComponent(kind = MaskComponentKind.COLOR_RANGE)), colorEyedropperActive = true,
            onPickColorRange = { x, y -> picked = Offset(x, y) })
        MaskCanvasGestureSession(state, touchedPhotoRect(canvas, zoom, a.x, a.y)!!, TestBitmaps.pair(width, height, renderedGeometry = geometry), 63f).run {
            assertTrue(tryBegin(a))
            onUp(a, dragged = false)
        }
        assertEquals("$this", 0f, (picked!! - onPhoto(a)).getDistance(), 1e-4f)
    }

    /** 六千万像素的照片放大到 400%，屏幕上的几十个像素不到照片宽度的千分之一。 */
    @Test fun whatIsSmallOnTheScreenIsKeptAtTheHighestZoom() = with(View(GeometrySettings(), scale = 4f, x = 9000f, y = -4000f, width = 9504, height = 6336)) {
        val square = listOf(Offset(40f, 0f), Offset(0f, 40f), Offset(-40f, 0f), Offset(0f, -40f))
            .fold(listOf(a)) { path, side -> path + (1..8).map { path.last() + side * (it / 8f) } }
        assertPlaces("a small square", touch(mask(LocalMaskComponent(kind = MaskComponentKind.BRUSH)), square)
            .components().single().brush.strokes.single().points, square)

        val short = listOf(a, a + Offset(22f, 0f), a + Offset(30f, 0f))
        val healing = touch(spots().withSpotHealWorkspace(shape = SpotHealShape.STROKE.wireValue), short)
        assertPlaces("a short healing stroke", healing.spot().points, short)

        val near = a + Offset(20f, 30f)
        touch(radial(place(a), place(b)), listOf(b, near)).components().single().radial.let { assertPlaces("a small radius", listOf(it.center, it.handle()), listOf(a, near)) }
    }

    /** 0.0001f 换成双精度比核心允许的下限小一点点，写出时要写成下限本身。 */
    @Test fun aGradientShrunkToNothingCanStillBeCopied() = with(View(GeometrySettings(), scale = 4f, x = 9000f, y = -4000f, width = 9504, height = 6336)) {
        val shrunk = touch(radial(place(a), place(b)), listOf(b, a))!!.value
        val copied = AdjustmentTransfer.capture(
            AdjustmentScope.Custom(emptySet(), includeMasks = true, includeHeal = false), shrunk, AdjustmentTransferContext("photo", isRaw = true),
        )
        assertEquals(shrunk.localMasks, AdjustmentPayload.decode(copied.encode()).localMasks)
    }

    @Test fun onlyTheVisiblePhotoTakesTheFinger() {
        // 照片比画布宽、比画布矮：左右伸到画布外，上下露出背景。
        val view = View(GeometrySettings(), scale = .3f)
        val tools = listOf(
            mask(LocalMaskComponent(kind = MaskComponentKind.BRUSH)),
            mask(LocalMaskComponent(kind = MaskComponentKind.RASTER, raster = RasterMask(4, 4, "AQ+/Zg=="))),
            spots(),
        )
        for (tool in tools) {
            assertNotNull(view.touch(tool, listOf(Offset(1f, 700f))))
            assertNull("above the photo", view.touch(tool, listOf(Offset(500f, 200f))))
            assertNull("left of the canvas, over the photo", view.touch(tool, listOf(Offset(-20f, 700f))))
            assertNull("right of the canvas, over the photo", view.touch(tool, listOf(Offset(1090f, 700f))))
        }
        val hidden = Offset(-20f, 700f)
        val linear = mask(LocalMaskComponent(kind = MaskComponentKind.LINEAR_GRADIENT, linear = LinearGradientMask(view.place(hidden), view.place(b))))
        assertNull("a handle outside the canvas", view.touch(linear, listOf(hidden, a)))
    }

    /** 右边的把手在 [handle] 的径向渐变，另一个把手远在画布外。 */
    private fun radial(center: MaskPoint, handle: MaskPoint) = mask(LocalMaskComponent(
        kind = MaskComponentKind.RADIAL_GRADIENT,
        radial = RadialGradientMask(
            center, radiusX = hypot(handle.x - center.x, handle.y - center.y), radiusY = 3f,
            rotationDeg = (atan2(handle.y - center.y, handle.x - center.x) * 180 / PI).toFloat(),
        ),
    ))

    private fun RadialGradientMask.handle(): MaskPoint {
        val turned = (rotationDeg * PI / 180).toFloat()
        return MaskPoint(center.x + radiusX * cos(turned), center.y + radiusX * sin(turned))
    }
}
