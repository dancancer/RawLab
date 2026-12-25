package com.rawlab.android.editor

import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.MaskProjection
import com.rawlab.android.editor.canvas.PhotoImageRect
import com.rawlab.android.editor.canvas.PhotoViewport
import com.rawlab.android.editor.canvas.edgesKeptFromBack
import com.rawlab.android.editor.canvas.gesture
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.engine.SubjectBox
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test

/** 从手指按下到抬起，检查框选范围变成什么。照片在屏幕上占 (100, 50) 到 (900, 650)。 */
class SubjectBoxGestureTest {
    private val photo = PhotoImageRect(100f, 50f, 900f, 650f)
    private val brush = LocalMaskLayer(id = "layer", components = listOf(LocalMaskComponent(kind = MaskComponentKind.BRUSH)))
    private val draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings(localMasks = LocalMaskStackSettings(listOf(brush))))
    private var geometry = GeometrySettings()
    private var state = SubjectMaskUiState(available = true, boxMode = true)
    private val seen = mutableListOf<SubjectBox?>()
    private var strokes = 0

    private fun gesture() = MaskCanvasState(draft, onUpdateDraft = { _, _ -> strokes++ },
        subject = SubjectMaskActions(state, setBox = { seen += it; state = state.copy(box = it) }),
    ).gesture(photo, TestBitmaps.pair(renderedGeometry = geometry), hitRadiusPx = 24f)

    private fun drag(from: Offset, to: Offset, through: Offset = to) = gesture().run {
        assertTrue(tryBegin(from))
        assertTrue("one finger never pans the photo here", blocksDefaultPanOnDrag)
        onMove(through, pastSlop = true)
        onMove(to, pastSlop = true)
        onUp(to, dragged = true)
    }

    private fun assertBox(x0: Float, y0: Float, x1: Float, y1: Float) = state.box!!.let {
        assertArrayEquals("$it", floatArrayOf(x0, y0, x1, y1), floatArrayOf(it.x0, it.y0, it.x1, it.y1), 1e-3f)
    }

    @Test fun aDragDrawsABoxInAnyDirection() {
        drag(Offset(500f, 350f), Offset(300f, 200f), through = Offset(400f, 300f))
        assertBox(.25f, .25f, .5f, .5f)
        assertEquals("the box follows the finger", 3, seen.size)
        state = state.copy(box = null)
        drag(Offset(700f, 500f), Offset(2000f, 2000f))
        assertBox(.75f, .75f, 1f, 1f)
        state = state.copy(box = null)
        drag(Offset(20f, 20f), Offset(500f, 350f))
        assertBox(0f, 0f, .5f, .5f)
    }

    @Test fun tapsAndTinyBoxesLeaveEverythingAsItWas() {
        for (before in listOf(null, SubjectBox(.25f, .25f, .5f, .5f))) {
            state = state.copy(box = before)
            seen.clear()
            gesture().run { tryBegin(Offset(700f, 500f)); onMove(Offset(703f, 503f), pastSlop = false); onUp(Offset(703f, 503f), dragged = false) }
            gesture().run { tryBegin(Offset(350f, 260f)); onMove(Offset(353f, 263f), pastSlop = false); onUp(Offset(353f, 263f), dragged = false) }
            assertEquals("a tap", emptyList<SubjectBox?>(), seen)
            drag(Offset(700f, 500f), Offset(790f, 523f))
            assertEquals("shorter than a fingertip", before, state.box)
        }
        drag(Offset(300f, 200f), Offset(480f, 340f))
        assertEquals("a corner dragged too far keeps the old size", SubjectBox(.25f, .25f, .5f, .5f), state.box)
        drag(Offset(700f, 500f), Offset(724f, 524f))
        assertBox(.75f, .75f, .78f, .79f)
    }

    @Test fun cornersResizeTheInsideMovesAndTheOutsideStartsOver() {
        val before = SubjectBox(.25f, .25f, .75f, .75f)
        fun drag(from: Offset, to: Offset) { state = state.copy(box = before); this.drag(from, to) }
        // 从角的旁边抓住，角不会跳到手指下面。
        drag(Offset(310f, 215f), Offset(230f, 95f))
        assertBox(.15f, .05f, .75f, .75f)
        drag(Offset(690f, 210f), Offset(770f, 150f))
        assertBox(.25f, .15f, .85f, .75f)
        drag(Offset(700f, 500f), Offset(780f, 560f))
        assertBox(.25f, .25f, .85f, .85f)
        drag(Offset(300f, 500f), Offset(220f, 560f))
        assertBox(.15f, .25f, .75f, .85f)

        drag(Offset(500f, 350f), Offset(580f, 320f))
        assertBox(.35f, .2f, .85f, .7f)
        drag(Offset(500f, 350f), Offset(-500f, 5000f))
        assertBox(0f, .5f, .5f, 1f)

        drag(Offset(140f, 80f), Offset(260f, 170f))
        assertBox(.05f, .05f, .2f, .2f)
    }

    @Test fun aSmallBoxCanStillBeMovedAndResized() {
        val small = SubjectBox(.5f, .5f, .55f, .55f)
        state = state.copy(box = small)
        drag(Offset(505f, 355f), Offset(585f, 415f))
        assertBox(.6f, .6f, .65f, .65f)
        state = state.copy(box = small)
        drag(Offset(545f, 385f), Offset(625f, 445f))
        assertBox(.5f, .5f, .65f, .65f)
        drag(Offset(560f, 400f), Offset(640f, 400f))
        assertBox(.6f, .5f, .75f, .65f)
    }

    @Test fun aSecondFingerBringsTheOldBoxBack() {
        for (before in listOf(null, SubjectBox(.25f, .25f, .5f, .5f))) {
            state = state.copy(box = before)
            gesture().run {
                tryBegin(Offset(700f, 500f))
                onMove(Offset(800f, 600f), pastSlop = true)
                assertNotEquals(before, state.box)
                cancelOnMultiTouchOrAbort()
            }
            assertEquals(before, state.box)
            seen.clear()
            gesture().run { tryBegin(Offset(700f, 500f)); cancelOnMultiTouchOrAbort() }
            assertEquals("zooming with two fingers changes nothing", emptyList<SubjectBox?>(), seen)
        }
    }

    @Test fun theBoxIsRecordedOnTheWholeUprightPhoto() {
        // 顺时针转 90 度，再只留右下四分之一。
        geometry = GeometrySettings(cropX = .5f, cropY = .5f, cropWidth = .5f, cropHeight = .5f, quarterTurns = 1)
        drag(Offset(300f, 200f), Offset(500f, 350f))
        assertBox(.625f, .25f, .75f, .375f)
    }

    @Test fun aStraightenedPhotoKeepsTheFingersOnTwoOppositeCorners() {
        geometry = GeometrySettings(straightenDegrees = 12f, perspectiveHorizontal = .2f)
        val from = Offset(300f, 200f)
        val to = Offset(600f, 480f)
        drag(from, to)
        val (width, height) = InspectionGeometryMapper.inferSourceSize(800, 600, geometry)
        fun corner(x: Float, y: Float) = MaskProjection.sourceToCanvas(MaskPoint(x, y), photo, width, height, geometry)!!
        val corners = state.box!!.run { listOf(corner(x0, y0), corner(x1, y0), corner(x1, y1), corner(x0, y1)) }
        assertEquals(0f, corners.minOf { (it - from).getDistance() }, 1f)
        assertEquals(0f, corners.minOf { (it - to).getDistance() }, 1f)
        assertTrue("the outline is tilted: $corners", corners.any { kotlin.math.abs(it.x - corners[0].x) in 5f..150f })
        val shown = corners.map { it + Offset(80f, 0f) }
        val inside = corners.reduce(Offset::plus) / 4f
        drag(inside, inside + Offset(80f, 0f))
        val moved = state.box!!.run { listOf(corner(x0, y0), corner(x1, y0), corner(x1, y1), corner(x0, y1)) }
        for ((expected, actual) in shown.zip(moved)) assertEquals("$expected, $actual", 0f, (expected - actual).getDistance(), 25f)
    }

    /** 手机竖着拿：画布宽 400dp、高 500dp，照片横着占满宽度。单位都是 dp。 */
    @Test fun theBackGestureLeavesTheHandlesAndTheEdgesOfThePhotoAlone() {
        val wide = PhotoImageRect(0f, 110f, 400f, 390f)
        fun kept(image: PhotoImageRect, corners: List<Offset> = emptyList()) =
            edgesKeptFromBack(PhotoViewport(1500f, 1000f, 400f, 500f), image, corners, hitRadiusPx = 24f, dp = 1f).also { edges ->
                for (side in listOf(0f, 360f)) assertTrue("the system ignores what is above 200 dp: $edges",
                    edges.filter { it.left == side }.map { it.height }.sum() <= 200.01f)
            }
        fun List<Rect>.keeps(x: Float, y: Float) = any { it.contains(Offset(x, y)) }

        val empty = kept(wide)
        for (x in listOf(1f, 399f)) for (y in listOf(111f, 200f, 300f)) assertTrue("a new box from $x, $y", empty.keeps(x, y))

        val drawn = kept(wide, listOf(Offset(0f, 330f), Offset(200f, 330f), Offset(200f, 385f), Offset(0f, 385f)))
        for (y in listOf(310f, 330f, 350f, 365f, 385f, 405f)) assertTrue("the handles, at $y", drawn.keeps(5f, y))
        assertTrue("there is room left for a new box", drawn.keeps(1f, 111f) && drawn.keeps(399f, 300f))
        assertFalse("anywhere else is still the way back", drawn.keeps(1f, 450f) || drawn.keeps(200f, 200f))

        // 放大、拉直以后，四个角可能都在同一边，有的还在屏幕外面。
        val tilted = kept(PhotoImageRect(0f, 0f, 400f, 500f), listOf(Offset(-10f, -5f), Offset(30f, 100f), Offset(20f, 300f), Offset(-15f, 490f)))
        for ((x, y) in listOf(1f to 1f, 30f to 100f, 20f to 300f, 1f to 499f)) assertTrue("$x, $y in $tilted", tilted.keeps(x, y))
        assertEquals("a photo away from the edges needs nothing", emptyList<Rect>(), kept(PhotoImageRect(100f, 0f, 300f, 500f)))
        // 照片放大后上下都伸到画布外，让出的地方要从看得见的地方算起。
        val zoomed = kept(PhotoImageRect(-300f, -900f, 900f, 1300f))
        for (x in listOf(1f, 399f)) for (y in listOf(1f, 100f, 199f)) assertTrue("a new box from $x, $y in $zoomed", zoomed.keeps(x, y))
    }

    @Test fun theBrushGetsTheFingerBackWhileSelecting() {
        val box = SubjectBox(.25f, .25f, .5f, .5f)
        drag(Offset(700f, 500f), Offset(800f, 600f))
        assertEquals("no stroke is painted while drawing the box", 0, strokes)
        state = state.copy(box = box, phase = SubjectMaskPhase.Detecting)
        drag(Offset(700f, 500f), Offset(800f, 600f))
        assertEquals(box, state.box)
        assertTrue(strokes > 0)
        strokes = 0
        state = SubjectMaskUiState(available = true)
        drag(Offset(700f, 500f), Offset(800f, 600f))
        assertTrue(strokes > 0)
    }
}
