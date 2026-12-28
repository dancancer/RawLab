package com.rawlab.android.ui

import android.graphics.Bitmap
import android.os.SystemClock
import android.view.InputDevice
import android.view.MotionEvent
import androidx.activity.ComponentActivity
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInWindow
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsSelected
import androidx.compose.ui.test.assertTextEquals
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performSemanticsAction
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.PhotoCanvas
import com.rawlab.android.editor.canvas.PhotoCanvasState
import com.rawlab.android.editor.canvas.PhotoViewTransform
import com.rawlab.android.editor.controls.LocalMasksControls
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.ui.EditorCanvas
import com.rawlab.android.settings.*
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.setChineseContent
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain

class ImageMaskUiTest {
    private val compose = createAndroidComposeRule<ComponentActivity>()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("de")).around(ForegroundTestRule()).around(compose)

    private var draft by mutableStateOf(
        AdjustmentDraft.begin(
            AdjustmentGroup.LOCAL_MASKS,
            EditSettings(localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", components = listOf(
                LocalMaskComponent(id = "image", kind = MaskComponentKind.RASTER, raster = RasterMask(4, 4, "AQ+/Zg==")),
            ))))),
        ),
    )
    private val layer get() = draft.value.localMasks.layers.single()

    @Test fun aFingerPaintsAndASecondFingerTakesTheStrokeBack() {
        fun pair() = Bitmap.createBitmap(600, 600, Bitmap.Config.ARGB_8888).let { PreviewPair(it, it, 5500f, 0f) }
        var pair by mutableStateOf(pair())
        compose.setChineseContent {
            val canvas = remember { PhotoCanvasState() }
            RawLabTheme {
                Box(Modifier.size(with(LocalDensity.current) { 600.toDp() })) {
                    PhotoCanvas(
                        pair = pair, compare = false, filename = "test.jpg", state = canvas, showOverlays = false,
                        maskCanvas = MaskCanvasState(draft, onUpdateDraft = { next, _ -> draft = next }),
                    )
                }
            }
        }
        val canvas = compose.onNodeWithTag("photo-canvas")
        canvas.performTouchInput { down(0, Offset(100f, 300f)) }
        repeat(10) { step ->
            // 拖动中预览会一直换新图，这一笔不能因此断开。
            compose.runOnIdle { pair = pair() }
            canvas.performTouchInput { moveTo(0, Offset(150f + step * 30f, 300f)) }
        }
        compose.runOnIdle { assertEquals(11, layer.components.last().brush.strokes.single().points.size) }
        canvas.performTouchInput { up(0) }
        val painted = compose.runOnIdle { draft }
        assertEquals(1, painted.undoSteps.size)
        assertFalse(painted.interacting)

        canvas.performTouchInput { down(0, Offset(100f, 200f)); moveTo(0, Offset(200f, 200f)) }
        compose.runOnIdle { assertEquals(2, layer.components.last().brush.strokes.size) }
        canvas.performTouchInput { down(1, Offset(400f, 400f)); moveTo(1, Offset(450f, 450f)); up(1); up(0) }
        compose.runOnIdle { assertEquals(painted, draft) }
    }

    @Test fun aCancelledBrushStrokeLeavesNoStrokeAndNoUndoStep() {
        val pair = Bitmap.createBitmap(600, 600, Bitmap.Config.ARGB_8888).let { PreviewPair(it, it, 5500f, 0f) }
        val brushOnly = AdjustmentDraft.begin(
            AdjustmentGroup.LOCAL_MASKS,
            EditSettings(localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", components = listOf(
                LocalMaskComponent(id = "brush", kind = MaskComponentKind.BRUSH),
            ))))),
        )
        draft = brushOnly
        compose.setChineseContent {
            val canvas = remember { PhotoCanvasState() }
            RawLabTheme {
                Box(Modifier.size(with(LocalDensity.current) { 600.toDp() })) {
                    PhotoCanvas(
                        pair = pair, compare = false, filename = "test.jpg", state = canvas, showOverlays = false,
                        maskCanvas = MaskCanvasState(draft, onUpdateDraft = { next, _ -> draft = next }),
                    )
                }
            }
        }
        val canvas = compose.onNodeWithTag("photo-canvas")

        // 系统取消（来电、切换应用、手掌误触）：轻点取消与拖动中途取消都不留笔画，也不留撤销步。
        canvas.performTouchInput { down(0, Offset(150f, 300f)); advanceEventTime(80); cancel() }
        compose.runOnIdle {
            assertEquals("tap cancelled by system leaves nothing", brushOnly, draft)
            assertTrue(layer.components.single().brush.strokes.isEmpty())
            assertTrue(draft.undoSteps.isEmpty())
        }
        canvas.performTouchInput { down(0, Offset(150f, 300f)); moveTo(0, Offset(250f, 300f)); moveTo(0, Offset(350f, 300f)); cancel() }
        compose.runOnIdle {
            assertEquals("drag cancelled by system leaves nothing", brushOnly, draft)
            assertTrue(layer.components.single().brush.strokes.isEmpty())
            assertTrue(draft.undoSteps.isEmpty())
            assertFalse(draft.interacting)
        }
        // 第二根手指按下取消当前笔画：同样不留笔画与撤销步。
        canvas.performTouchInput { down(0, Offset(150f, 300f)); moveTo(0, Offset(250f, 300f)) }
        compose.runOnIdle { assertEquals(1, layer.components.single().brush.strokes.size) }
        canvas.performTouchInput { down(1, Offset(450f, 400f)); moveTo(1, Offset(480f, 430f)); up(1); up(0) }
        compose.runOnIdle {
            assertEquals("second finger cancels brush stroke", brushOnly, draft)
            assertTrue(layer.components.single().brush.strokes.isEmpty())
            assertTrue(draft.undoSteps.isEmpty())
            assertFalse(draft.interacting)
        }
        // 正常抬手后笔画仍能落下去并记一步撤销。
        canvas.performTouchInput { down(0, Offset(150f, 300f)); moveTo(0, Offset(300f, 300f)); up(0) }
        compose.runOnIdle {
            assertEquals(1, layer.components.single().brush.strokes.size)
            assertEquals(1, draft.undoSteps.size)
            assertFalse(draft.interacting)
        }

        // 图像蒙版上的手动笔画同样在系统取消时不留笔画、不留撤销步。
        val rasterOnly = AdjustmentDraft.begin(
            AdjustmentGroup.LOCAL_MASKS,
            EditSettings(localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", components = listOf(
                LocalMaskComponent(id = "image", kind = MaskComponentKind.RASTER, raster = RasterMask(4, 4, "AQ+/Zg==")),
            ))))),
        )
        compose.runOnIdle { draft = rasterOnly }
        canvas.performTouchInput { down(0, Offset(150f, 200f)); advanceEventTime(80); cancel() }
        compose.runOnIdle { assertEquals("raster tap cancelled leaves nothing", rasterOnly, draft) }
        canvas.performTouchInput { down(0, Offset(150f, 200f)); moveTo(0, Offset(300f, 200f)); cancel() }
        compose.runOnIdle { assertEquals("raster drag cancelled leaves nothing", rasterOnly, draft) }
    }

    @Test fun aCancelledGradientHealSpotOrEyedropperGestureLeavesNothingAndNoUndoStep() {
        val pair = Bitmap.createBitmap(600, 600, Bitmap.Config.ARGB_8888).let { PreviewPair(it, it, 5500f, 0f) }
        var eyedropper by mutableStateOf(false)
        val picks = mutableListOf<Pair<Float, Float>>()
        var origin = Offset.Zero
        val tools = mapOf(
            "finger" to MotionEvent.TOOL_TYPE_FINGER,
            "stylus" to MotionEvent.TOOL_TYPE_STYLUS,
            "mouse" to MotionEvent.TOOL_TYPE_MOUSE,
        )
        compose.setChineseContent {
            val canvas = remember { PhotoCanvasState() }
            RawLabTheme {
                // 外层挂可滚动与可点击容器，确保真正通过窗口分发系统取消事件。
                Box(Modifier.verticalScroll(rememberScrollState()).clickable { }) {
                    Box(Modifier.size(with(LocalDensity.current) { 600.toDp() }).onGloballyPositioned { origin = it.positionInWindow() }) {
                        PhotoCanvas(
                            pair = pair, compare = false, filename = "test.jpg", state = canvas, showOverlays = false,
                            maskCanvas = MaskCanvasState(
                                draft,
                                colorEyedropperActive = eyedropper,
                                onUpdateDraft = { next, _ -> draft = next },
                                onPickColorRange = { x, y -> picks += x to y },
                            ),
                        )
                    }
                }
            }
        }
        compose.waitForIdle()

        fun dispatch(tool: Int, endAction: Int, path: List<Offset>, during: () -> Unit = {}) {
            val started = SystemClock.uptimeMillis()
            val source = when (tool) {
                MotionEvent.TOOL_TYPE_MOUSE -> InputDevice.SOURCE_MOUSE
                MotionEvent.TOOL_TYPE_STYLUS -> InputDevice.SOURCE_STYLUS or InputDevice.SOURCE_TOUCHSCREEN
                else -> InputDevice.SOURCE_TOUCHSCREEN
            }
            fun send(action: Int, at: Offset, step: Int) {
                val props = arrayOf(MotionEvent.PointerProperties().apply { id = 0; toolType = tool })
                val coords = arrayOf(MotionEvent.PointerCoords().apply { x = origin.x + at.x; y = origin.y + at.y; pressure = 1f; size = 1f })
                val buttons = if (tool == MotionEvent.TOOL_TYPE_MOUSE && action != MotionEvent.ACTION_UP) MotionEvent.BUTTON_PRIMARY else 0
                compose.runOnUiThread {
                    val event = MotionEvent.obtain(started, started + step * 20L, action, 1, props, coords, 0, buttons, 1f, 1f, 0, 0, source, 0)
                    compose.activity.window.decorView.dispatchTouchEvent(event)
                    event.recycle()
                }
                compose.waitForIdle()
            }
            send(MotionEvent.ACTION_DOWN, path.first(), 0)
            path.drop(1).forEachIndexed { index, at -> send(MotionEvent.ACTION_MOVE, at, index + 1) }
            during()
            send(endAction, path.last(), path.size)
        }

        fun checkCancelledAndLifted(what: String, start: AdjustmentDraft, path: List<Offset>, movesBeforeEnd: Boolean = path.size > 1) {
            for ((name, tool) in tools) {
                compose.runOnIdle { draft = start }
                compose.waitForIdle()
                var middle = start
                dispatch(tool, MotionEvent.ACTION_CANCEL, path) { middle = compose.runOnIdle { draft } }
                if (movesBeforeEnd) assertNotEquals("$what $name: moves before cancel", start.value, middle.value)
                compose.runOnIdle { assertEquals("$what $name: cancelled leaves nothing", start, draft) }

                dispatch(tool, MotionEvent.ACTION_UP, path)
                compose.runOnIdle {
                    assertNotEquals("$what $name: lifted keeps change", start.value, draft.value)
                    assertEquals("$what $name: one undo step", start.undoSteps.size + 1, draft.undoSteps.size)
                    assertFalse("$what $name: lifted leaves draft at rest", draft.interacting)
                    assertEquals("$what $name: undo restores start", start.value, draft.undo().value)
                }
            }
        }

        fun masks(component: LocalMaskComponent) = EditSettings(
            localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "layer", components = listOf(component)))),
        )
        fun AdjustmentDraft.withHistory(): AdjustmentDraft {
            val changed = update(value.copy(localMasks = value.localMasks.copy(layers = value.localMasks.layers.map { it.copy(amount = 60f) })))
                .let { it.update(it.value.copy(localMasks = it.value.localMasks.copy(layers = it.value.localMasks.layers.map { l -> l.copy(amount = 30f) }))) }
            return changed.undo().also { assertTrue(it.canUndo && it.canRedo) }
        }

        // 1) 线性渐变与径向渐变控制点
        val linear = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, masks(LocalMaskComponent(id = "g", kind = MaskComponentKind.LINEAR_GRADIENT))).withHistory()
        checkCancelledAndLifted("linear start", linear, listOf(Offset(150f, 150f), Offset(200f, 180f), Offset(260f, 220f)))
        checkCancelledAndLifted("linear end", linear, listOf(Offset(450f, 450f), Offset(420f, 400f), Offset(380f, 330f)))
        val radial = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, masks(LocalMaskComponent(id = "g", kind = MaskComponentKind.RADIAL_GRADIENT))).withHistory()
        checkCancelledAndLifted("radial center", radial, listOf(Offset(300f, 300f), Offset(330f, 320f), Offset(380f, 360f)))
        checkCancelledAndLifted("radial width", radial, listOf(Offset(450f, 300f), Offset(480f, 310f), Offset(520f, 340f)))
        checkCancelledAndLifted("radial height", radial, listOf(Offset(300f, 450f), Offset(305f, 480f), Offset(310f, 520f)))

        // 2) 修复点：点按圆点、涂抹笔画、目标控制点拖动、源控制点拖动
        val spotEmpty = AdjustmentDraft.begin(AdjustmentGroup.SPOT_HEAL, EditSettings())
        checkCancelledAndLifted("heal tap", spotEmpty, listOf(Offset(200f, 200f)), movesBeforeEnd = false)
        val spotStroke = spotEmpty.withSpotHealWorkspace(shape = SpotHealShape.STROKE.wireValue)
        checkCancelledAndLifted("heal stroke", spotStroke, listOf(Offset(200f, 200f), Offset(240f, 210f), Offset(300f, 230f), Offset(330f, 240f)))
        val spotOne = AdjustmentDraft.begin(
            AdjustmentGroup.SPOT_HEAL,
            EditSettings(
                spotHeal = SpotHealSettings(
                    listOf(SpotHealItem(id = "a", sourceMode = SpotHealSourceMode.MANUAL, target = MaskPoint(0.5f, 0.5f), source = MaskPoint(0.75f, 0.25f))),
                ),
            ),
        )
        checkCancelledAndLifted("heal target drag", spotOne, listOf(Offset(300f, 300f), Offset(330f, 320f), Offset(380f, 360f)))
        checkCancelledAndLifted("heal source drag", spotOne, listOf(Offset(450f, 150f), Offset(420f, 170f), Offset(380f, 200f)))

        // 3) 颜色范围吸管
        val eyedropperStart = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, masks(LocalMaskComponent(id = "b", kind = MaskComponentKind.BRUSH)))
        compose.runOnIdle {
            draft = eyedropperStart
            eyedropper = true
        }
        compose.waitForIdle()
        for ((name, tool) in tools) {
            picks.clear()
            dispatch(tool, MotionEvent.ACTION_CANCEL, listOf(Offset(200f, 200f)))
            assertEquals("eyedropper $name cancelled picks nothing", 0, picks.size)
            assertEquals("eyedropper $name cancelled keeps draft", eyedropperStart, draft)
            dispatch(tool, MotionEvent.ACTION_UP, listOf(Offset(200f, 200f)))
            assertEquals("eyedropper $name lifted picks once", 1, picks.size)
            assertEquals("eyedropper $name lifted keeps draft", eyedropperStart, draft)
        }
    }

    @Test fun besideAnotherPhotoOnlyTheEditedOneIsPainted() {
        val pair = Bitmap.createBitmap(600, 600, Bitmap.Config.ARGB_8888).let { PreviewPair(it, it, 5500f, 0f) }
        var gap = 0
        compose.setChineseContent {
            gap = with(LocalDensity.current) { 1.dp.roundToPx() }
            val canvas = remember { PhotoCanvasState().apply { view = PhotoViewTransform(3f, .4f, .5f) } }
            RawLabTheme {
                Box(Modifier.size(with(LocalDensity.current) { (600 + gap).toDp() }, with(LocalDensity.current) { 300.toDp() })) {
                    PhotoCanvas(
                        pair = pair, compare = true, filename = "test.jpg", state = canvas, showOverlays = false,
                        maskCanvas = MaskCanvasState(draft, onUpdateDraft = { next, _ -> draft = next }),
                    )
                }
            }
        }
        val before = draft
        val canvas = compose.onNodeWithTag("photo-canvas")
        canvas.performTouchInput { down(Offset(280f, 150f)); up() }
        compose.runOnIdle { assertEquals("放大后两边的照片都比自己那一半宽", before, draft) }
        canvas.performTouchInput { down(Offset(300f + gap + 60f, 150f)); up() }
        compose.runOnIdle {
            val point = layer.components.last().brush.strokes.single().points.single()
            // 一半宽 300，照片放大到 900，中间是照片的 0.4 处。
            assertEquals(.4f + (60f - 150f) / 900f, point.x, 1e-3f)
            assertEquals(.5f, point.y, 1e-3f)
        }
    }

    @Test fun theProgressLineStaysAwayWhilePaintingAndForShortRenders() {
        val pair = Bitmap.createBitmap(600, 600, Bitmap.Config.ARGB_8888).let { PreviewPair(it, it, 5500f, 0f) }
        var state by mutableStateOf(EditorState(preview = pair, exact = true, draft = draft))
        var renderingText = ""
        compose.mainClock.autoAdvance = false
        compose.setChineseContent {
            renderingText = stringResource(R.string.rendering)
            RawLabTheme {
                EditorCanvas(state, compare = false, remember { PhotoCanvasState() }, photoInfo = null, infoMode = 0, onInfoClick = {},
                    modifier = Modifier.size(300.dp), onAlbum = {}, onFile = {}, onLicenses = {}, onPreviewSizeChange = {},
                    onDraftEdit = { _, _ -> }, onSaveRetry = {})
            }
        }
        /** [millis] 之内有没有出现过进度条。 */
        fun shows(millis: Int): Boolean = (0..millis / 50).any {
            compose.mainClock.advanceTimeBy(50)
            compose.onNodeWithTag("preview-progress").fetchSemanticsNode().config[SemanticsProperties.StateDescription] == renderingText
        }
        assertFalse(shows(100))
        repeat(12) { step ->
            // 有调整的图层：手指每动一下照片都重画一次。
            compose.runOnUiThread { state = state.copy(draft = draft.copy(interacting = true), rendering = step % 2 == 0, exact = false) }
            assertFalse("Painting, step $step", shows(if (step == 4) 1000 else 100))
        }
        compose.runOnUiThread { state = state.copy(draft = draft, rendering = true) }
        assertFalse("A short render after the stroke", shows(200))
        compose.runOnUiThread { state = state.copy(rendering = false, exact = true) }
        assertFalse(shows(1000))
        compose.runOnUiThread { state = state.copy(rendering = true, exact = false) }
        assertTrue("A long render", shows(1000))
        compose.runOnUiThread { state = state.copy(rendering = false, exact = true) }
        compose.mainClock.advanceTimeBy(100)
        assertFalse(shows(100))
    }

    @Test fun theEyeOnlyHidesTheAreaAndTheCheckMarkSwitchesTheLayer() {
        compose.setChineseContent {
            val density = LocalDensity.current
            // 小屏手机、最大字号，加上较长的德语文案。
            CompositionLocalProvider(LocalDensity provides Density(density.density, fontScale = 2f)) {
                RawLabTheme {
                    Box(Modifier.size(320.dp, 640.dp).verticalScroll(rememberScrollState())) {
                        LocalMasksControls(draft, enabled = true, colorEyedropperEnabled = false, onToggleColorEyedropper = {}) { next, _ -> draft = next }
                    }
                }
            }
        }
        for (tag in listOf("mask.overlayToggle", "mask.layerEnabled.0", "mask.layerChip.0", "mask.addLayer", "mask.deleteLayer",
            "mask.componentEnabled", "mask.compChip.0", "mask.brush.paint", "mask.brush.erase")) {
            val target = compose.onNodeWithTag(tag).performScrollTo().assertIsDisplayed().fetchSemanticsNode().touchBoundsInRoot
            val least = with(compose.density) { 47.5.dp.toPx() }
            assertTrue("$tag is ${target.width} x ${target.height}, not $least", target.width >= least && target.height >= least)
        }

        compose.onNodeWithTag("mask.overlayToggle").performScrollTo().performClick()
        compose.runOnIdle { assertTrue(!draft.maskOverlayVisible && layer.enabled) }
        compose.onNodeWithTag("mask.layerDisabledNotice").assertDoesNotExist()

        compose.onNodeWithContentDescription("Anpassungen dieser Ebene deaktivieren").performScrollTo().performClick()
        compose.runOnIdle { assertTrue(!draft.maskOverlayVisible && !layer.enabled) }
        compose.onNodeWithTag("mask.layerDisabledNotice").performScrollTo().assertIsDisplayed()
        compose.onNodeWithTag("mask.layerDisabledEnable").performClick()
        compose.runOnIdle { assertTrue(layer.enabled) }
        compose.onNodeWithTag("mask.layerDisabledNotice").assertDoesNotExist()

        compose.onNodeWithTag("mask.componentEnabled").performScrollTo().performClick()
        compose.runOnIdle { assertTrue(layer.enabled && !layer.components.single().enabled) }

        compose.onNodeWithTag("mask.brush.erase").performScrollTo().performClick().assertIsSelected()
        compose.runOnIdle { assertTrue(draft.brushErase) }
        compose.onNodeWithContentDescription("Kantenweichheit").performScrollTo()
            .performSemanticsAction(SemanticsActions.SetProgress) { it(60f) }
        compose.runOnIdle { assertEquals(60f, layer.components.single().raster!!.feather, 0.5f) }
    }
    @Test fun erasingWithABrushSaysItCannotReachTheImageMask() {
        val brush = LocalMaskComponent(id = "brush", kind = MaskComponentKind.BRUSH)
        val withImage = LocalMaskStackSettings(listOf(layer.copy(components = layer.components + brush)))
        val withoutImage = LocalMaskStackSettings(listOf(layer.copy(components = listOf(brush))))
        fun show(masks: LocalMaskStackSettings, component: String, erase: Boolean) = compose.runOnIdle {
            draft = draft.update(draft.value.copy(localMasks = masks))
                .withMaskSelection(layerId = "layer", componentId = component).withMaskBrushWorkspace(erase = erase)
        }
        compose.setChineseContent {
            RawLabTheme {
                Box(Modifier.size(320.dp, 640.dp).verticalScroll(rememberScrollState())) {
                    LocalMasksControls(draft, enabled = true, colorEyedropperEnabled = false, onToggleColorEyedropper = {}) { next, _ -> draft = next }
                }
            }
        }
        val hint = compose.onNodeWithTag("mask.brush.eraseHint")
        show(withImage, "brush", erase = false)
        hint.assertDoesNotExist()
        compose.onNodeWithTag("mask.brush.erase").performScrollTo().performClick()
        hint.performScrollTo().assertIsDisplayed().assertTextEquals(
            "Hier wird nur entfernt, was mit diesem Pinsel gemalt wurde. Wähle zum Radieren der automatischen Auswahl zuerst die Bildmaske.",
        )
        show(withImage, "image", erase = true)
        hint.assertDoesNotExist()
        show(withoutImage, "brush", erase = true)
        hint.assertDoesNotExist()
    }
}
