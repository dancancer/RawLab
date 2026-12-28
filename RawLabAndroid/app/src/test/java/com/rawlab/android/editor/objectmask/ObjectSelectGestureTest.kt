package com.rawlab.android.editor.objectmask

import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.SubjectMaskPhase
import com.rawlab.android.editor.SubjectMaskUiState
import com.rawlab.android.editor.TestBitmaps
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.PhotoImageRect
import com.rawlab.android.editor.canvas.PhotoViewport
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test

/** 验证「选择物体」画布手势：快速双击两下、双指取消、小框忽略、点中圆点移除、照片外起拖与点击、画笔图层不误画。 */
class ObjectSelectGestureTest {
    private val image = PhotoImageRect(100f, 50f, 900f, 650f)
    private val brushLayer = LocalMaskLayer(
        id = "brush-layer",
        components = listOf(LocalMaskComponent(id = "brush-comp", kind = MaskComponentKind.BRUSH)),
    )
    private val draft = AdjustmentDraft.begin(
        AdjustmentGroup.LOCAL_MASKS,
        EditSettings(localMasks = LocalMaskStackSettings(listOf(brushLayer))),
    ).withMaskSelection("brush-layer", "brush-comp", "brush")

    private var geometry = GeometrySettings()
    private var subjectState = SubjectMaskUiState()
    private var uiState = ObjectSelectUiState(available = true, isOpen = true)
    private val drawnBoxes = mutableListOf<ObjectBox>()
    private val clicks = mutableListOf<Triple<Double, Double, Int?>>()
    private var brushUpdates = 0

    private fun actions() = ObjectSelectActions(
        state = uiState,
        draw = { drawnBoxes += it },
        click = { x, y, hit -> clicks += Triple(x, y, hit) },
        setDrag = { uiState = uiState.copy(drag = it) },
        isDragging = { uiState.drag != null },
    )

    private fun gesture() = MaskCanvasState(
        draft = draft,
        onUpdateDraft = { _, _ -> brushUpdates++ },
        subject = SubjectMaskActions(subjectState, objectSelect = actions()),
    ).gesture(image, TestBitmaps.pair(renderedGeometry = geometry), hitRadiusPx = 24f)

    @Test
    fun twoQuickTapsRecordTwoPointsAndNeverDrawBrushStroke() {
        val first = gesture()
        assertTrue(first.tryBegin(Offset(300f, 200f)))
        first.onUp(Offset(302f, 201f), dragged = false)

        val second = gesture()
        assertTrue(second.tryBegin(Offset(500f, 350f)))
        second.onUp(Offset(500f, 350f), dragged = false)

        assertEquals(2, clicks.size)
        assertEquals(0.25, clicks[0].first, 1e-3)
        assertEquals(0.25, clicks[0].second, 1e-3)
        assertNull(clicks[0].third)
        assertEquals(0.5, clicks[1].first, 1e-3)
        assertEquals(0.5, clicks[1].second, 1e-3)
        assertEquals("brush stroke must not fire while Select Object is open", 0, brushUpdates)
    }

    @Test
    fun secondFingerCancelsDragWithoutLeavingBoxOrPoint() {
        val session = gesture()
        assertTrue(session.tryBegin(Offset(200f, 150f)))
        session.onMove(Offset(500f, 400f), pastSlop = true)
        assertNotNull(uiState.drag)
        session.cancelOnMultiTouchOrAbort()
        assertNull(uiState.drag)
        assertTrue(drawnBoxes.isEmpty())
        assertTrue(clicks.isEmpty())
        assertEquals(0, brushUpdates)
    }

    @Test
    fun backCancellingDragPreventsCommitOnFingerUp() {
        val session = gesture()
        assertTrue(session.tryBegin(Offset(200f, 150f)))
        session.onMove(Offset(500f, 400f), pastSlop = true)
        assertNotNull(uiState.drag)
        // 模拟返回键清空了 drag 状态，随后用户抬手不能再提交框选。
        uiState = uiState.copy(drag = null)
        session.onUp(Offset(500f, 400f), dragged = true)
        assertTrue(drawnBoxes.isEmpty())
        assertTrue(clicks.isEmpty())
    }

    @Test
    fun smallBoxUnder24DpIsIgnoredAndOutsideStartIsClipped() {
        // 宽度 23 px < 24 px：忽略
        gesture().apply {
            tryBegin(Offset(200f, 200f))
            onMove(Offset(223f, 260f), pastSlop = true)
            onUp(Offset(223f, 260f), dragged = true)
        }
        assertTrue(drawnBoxes.isEmpty())

        // 从照片外起拖到照片内：裁切到照片边缘
        gesture().apply {
            tryBegin(Offset(20f, 10f))
            onMove(Offset(500f, 350f), pastSlop = true)
            onUp(Offset(500f, 350f), dragged = true)
        }
        assertEquals(1, drawnBoxes.size)
        assertEquals(0.0, drawnBoxes[0].x0, 1e-3)
        assertEquals(0.0, drawnBoxes[0].y0, 1e-3)
        assertEquals(0.5, drawnBoxes[0].x1, 1e-3)
        assertEquals(0.5, drawnBoxes[0].y1, 1e-3)

        // 照片外点击：什么都不做
        gesture().apply {
            tryBegin(Offset(20f, 10f))
            onUp(Offset(20f, 10f), dragged = false)
        }
        assertTrue(clicks.isEmpty())
    }

    @Test
    fun tapWithin12DpOfExistingPointRemovesIt() {
        uiState = uiState.copy(
            prompt = ObjectPrompt(
                points = listOf(
                    ObjectPrompt.Point(0.25, 0.25, add = true),  // 屏幕 (300, 200)
                    ObjectPrompt.Point(0.75, 0.75, add = false), // 屏幕 (700, 500)
                ),
            ),
        )
        // 距第 1 个点 10 px <= 12 px：命中 index 1
        gesture().apply {
            tryBegin(Offset(706f, 508f))
            onUp(Offset(706f, 508f), dragged = false)
        }
        assertEquals(1, clicks.size)
        assertEquals(1, clicks[0].third)

        // 距所有点 > 12 px：普通点击 hit = null
        gesture().apply {
            tryBegin(Offset(320f, 200f))
            onUp(Offset(320f, 200f), dragged = false)
        }
        assertEquals(2, clicks.size)
        assertNull(clicks[1].third)
    }

    @Test
    fun boxUnderRotateMirrorStraightenAndCropMapsAllFourCorners() {
        geometry = GeometrySettings(
            cropX = 0.1f,
            cropY = 0.1f,
            cropWidth = 0.8f,
            cropHeight = 0.8f,
            straightenDegrees = 12f,
            quarterTurns = 1,
            flipHorizontal = true,
        )
        gesture().apply {
            tryBegin(Offset(300f, 200f))
            onMove(Offset(700f, 500f), pastSlop = true)
            onUp(Offset(700f, 500f), dragged = true)
        }
        assertEquals(1, drawnBoxes.size)
        val box = drawnBoxes.single()
        assertTrue(box.x0 in 0.0..1.0 && box.x1 in 0.0..1.0 && box.x1 > box.x0)
        assertTrue(box.y0 in 0.0..1.0 && box.y1 in 0.0..1.0 && box.y1 > box.y0)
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

    @Test fun theBrushPaintsWheneverTheToolIsClosedAlsoWhileTheSubjectIsBeingFound() {
        uiState = uiState.copy(isOpen = false)
        for (phase in listOf(SubjectMaskPhase.Idle, SubjectMaskPhase.Detecting)) {
            subjectState = SubjectMaskUiState(available = true, phase = phase)
            brushUpdates = 0
            gesture().run {
                assertTrue(tryBegin(Offset(700f, 500f)))
                onMove(Offset(800f, 600f), pastSlop = true)
                onUp(Offset(800f, 600f), dragged = true)
            }
            assertTrue("$phase", brushUpdates > 0)
        }
        assertTrue(drawnBoxes.isEmpty() && clicks.isEmpty())
    }
}
