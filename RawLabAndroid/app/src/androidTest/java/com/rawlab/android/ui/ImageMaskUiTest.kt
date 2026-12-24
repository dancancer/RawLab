package com.rawlab.android.ui

import android.graphics.Bitmap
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
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsSelected
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performSemanticsAction
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.dp
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.PhotoCanvas
import com.rawlab.android.editor.canvas.PhotoCanvasState
import com.rawlab.android.editor.controls.LocalMasksControls
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.settings.*
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain

class ImageMaskUiTest {
    private val compose = createComposeRule()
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
        compose.setContent {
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

    @Test fun theEyeOnlyHidesTheAreaAndTheCheckMarkSwitchesTheLayer() {
        compose.setContent {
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
}
