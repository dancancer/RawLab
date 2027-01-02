package com.rawlab.android.ui

import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.click
import androidx.compose.ui.test.doubleClick
import androidx.compose.ui.test.junit4.createComposeRule
import androidx.compose.ui.test.longClick
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performSemanticsAction
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.controls.EditorViewportMetrics
import com.rawlab.android.editor.controls.LocalEditorViewportMetrics
import com.rawlab.android.editor.controls.LocalMaskToneCurveEditor
import com.rawlab.android.editor.controls.ToneCurveControls
import com.rawlab.android.settings.LocalMaskToneCurve
import com.rawlab.android.settings.ToneCurveChannel
import com.rawlab.android.settings.ToneCurveMode
import com.rawlab.android.settings.ToneCurveParametric
import com.rawlab.android.settings.ToneCurvePointPreset
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.ToneCurveShape
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class ToneCurveControlsInstrumentedTest {
    @get:Rule
    val compose = createComposeRule()

    @Test
    fun headerTouchTargetsLongPressWithoutPointInsertAndScopedParametricResetWork() {
        var settings by mutableStateOf(
            ToneCurveSettings(
                mode = ToneCurveMode.CUSTOM,
                points = ToneCurvePointPreset.mediumContrastShape.points,
                channels = com.rawlab.android.settings.ToneCurveChannels(
                    red = ToneCurveShape.identity.inserting(0.5, 0.65),
                ),
                parametric = ToneCurveParametric(darks = -24.0, splitShadow = 0.30),
            ),
        )
        var legacy by mutableFloatStateOf(0f)

        compose.setContent {
            RawLabTheme {
                Box(Modifier.width(360.dp)) {
                    ToneCurveControls(
                        settings = settings,
                        legacy = legacy,
                        enabled = true,
                        onAtomicEdit = { next, nextLeg, _ ->
                            settings = next
                            legacy = nextLeg
                        },
                        sideDock = true,
                    )
                }
            }
        }

        // 顶栏 7 个图标可点范围均至少 48 dp
        val density = compose.density
        for (tag in listOf(
            "curve-target",
            "curve-mode-parametric",
            "curve-channel-rgb",
            "curve-channel-red",
            "curve-channel-green",
            "curve-channel-blue",
            "curve-reset",
        )) {
            val bounds = compose.onNodeWithTag(tag).assertIsDisplayed().fetchSemanticsNode().boundsInRoot
            val wDp = with(density) { bounds.width.toDp().value }
            val hDp = with(density) { bounds.height.toDp().value }
            assertTrue("$tag width ${wDp}dp < 48dp", wDp >= 47.5f)
            assertTrue("$tag height ${hDp}dp < 48dp", hDp >= 47.5f)
        }

        // 正方形曲线图 1:1 且不超 340 dp
        val canvasBounds = compose.onNodeWithTag("curve-canvas").assertIsDisplayed().fetchSemanticsNode().boundsInRoot
        assertEquals(canvasBounds.width, canvasBounds.height, 1.5f)
        assertTrue(with(density) { canvasBounds.width.toDp().value } <= 340.5f)

        // 在空白处长按弹菜单：不能先把点加上！
        val countBeforeLongPress = settings.points.size
        compose.onNodeWithTag("curve-canvas").performTouchInput {
            longClick(Offset(width * 0.38f, height * 0.55f))
        }
        compose.waitForIdle()
        assertEquals("Long-press must never insert a control point before opening menu", countBeforeLongPress, settings.points.size)
        compose.onNodeWithTag("curve-menu-delete-point").assertIsNotEnabled()
        compose.onNodeWithTag("curve-menu-reset-channel").assertIsEnabled()

        // 切到参数曲线页，验证分割点无障碍进度调节，再通过画布长按菜单点击“全部重置”：只重置参数曲线四段与分割点，不动白点曲线与红色曲线！
        compose.onNodeWithTag("curve-mode-parametric").performClick()
        compose.waitForIdle()
        compose.onNodeWithTag("curve-split-shadow")
            .performSemanticsAction(SemanticsActions.SetProgress) { it(0.35f) }
        compose.waitForIdle()
        assertEquals(0.35, settings.parametric.splitShadow, 1e-6)
        compose.onNodeWithTag("curve-canvas").performTouchInput {
            longClick(center)
        }
        compose.onNodeWithTag("curve-menu-reset-parametric-all").assertIsEnabled().performClick()
        compose.waitForIdle()
        assertTrue("Parametric must reset to default", settings.parametric.isDefault)
        assertEquals("White RGB point curve must stay untouched", ToneCurvePointPreset.mediumContrastShape, settings.shape(ToneCurveChannel.RGB))
        assertFalse("Red channel curve must stay untouched", settings.shape(ToneCurveChannel.RED).isIdentity)

        // 顶栏重置按钮长按菜单“重置全部曲线”清空全部通道
        compose.onNodeWithTag("curve-reset").performTouchInput { longClick(center) }
        compose.onNodeWithTag("curve-reset-menu-all").assertIsEnabled().performClick()
        compose.waitForIdle()
        assertTrue(settings.isDefault)
        assertEquals(0f, legacy, 0f)
    }

    @Test
    fun narrow320DpLargeFontTapDoubleTapTalkBackAndLocalMaskCurveWork() {
        var settings by mutableStateOf(ToneCurveSettings())
        var legacy by mutableFloatStateOf(0f)
        var maskCurve by mutableStateOf(LocalMaskToneCurve())
        var fontScaleState by mutableFloatStateOf(2.0f)
        var viewportState by mutableStateOf(EditorViewportMetrics())

        compose.setContent {
            val baseDensity = LocalDensity.current
            CompositionLocalProvider(
                LocalDensity provides Density(baseDensity.density, fontScale = fontScaleState),
                LocalEditorViewportMetrics provides viewportState,
            ) {
                RawLabTheme {
                    androidx.compose.foundation.layout.Column(
                        Modifier.width(320.dp).verticalScroll(rememberScrollState()),
                    ) {
                        ToneCurveControls(
                            settings = settings,
                            legacy = legacy,
                            enabled = true,
                            onAtomicEdit = { next, nextLeg, _ ->
                                settings = next
                                legacy = nextLeg
                            },
                            sideDock = true,
                        )
                        LocalMaskToneCurveEditor(
                            layerId = "mask-1",
                            curve = maskCurve,
                            enabled = true,
                            onChange = { next, _ -> maskCurve = next },
                        )
                    }
                }
            }
        }

        // 320 dp + 200% 字号下顶栏 7 个按钮仍保持单行（每个宽 >= 44 dp、高 >= 48 dp），预设下拉与仅作用于明度均正常显示且可点
        val density = compose.density
        val headerTags = listOf(
            "curve-target",
            "curve-mode-parametric",
            "curve-channel-rgb",
            "curve-channel-red",
            "curve-channel-green",
            "curve-channel-blue",
            "curve-reset",
        )
        val headerBounds = headerTags.map { tag ->
            compose.onNodeWithTag(tag).assertIsDisplayed().fetchSemanticsNode().boundsInRoot
        }
        val firstTop = headerBounds.first().top
        headerBounds.forEachIndexed { idx, rect ->
            assertEquals("320dp header button ${headerTags[idx]} must stay on single row", firstTop, rect.top, 2f)
            assertTrue("320dp header button ${headerTags[idx]} width < 44dp", with(density) { rect.width.toDp().value } >= 43.5f)
            assertTrue("320dp header button ${headerTags[idx]} height < 48dp", with(density) { rect.height.toDp().value } >= 47.5f)
        }
        compose.onNodeWithTag("curve-preset").assertIsDisplayed()
        compose.onNodeWithTag("curve-luminosity-only").assertIsDisplayed()

        // TalkBack 自定义动作：在最大空当处添加控制点
        val globalCanvas = compose.onAllNodes(androidx.compose.ui.test.hasTestTag("curve-canvas"))[0]
        val customActions = globalCanvas.fetchSemanticsNode().config[SemanticsActions.CustomActions]
        assertTrue("Expected TalkBack custom actions on point curve canvas", customActions.size >= 3)
        val addAction = customActions.first { act ->
            compose.runOnUiThread { act.action.invoke() }
            compose.waitForIdle()
            settings.points.size == 3
        }
        assertEquals(3, settings.points.size)
        assertEquals(0.5, settings.points[1].x, 1e-6)
        assertTrue(addAction.label.isNotBlank())

        // 局部蒙版曲线：无旧开关按钮，正方形画布点击插点、双击删点回到默认无曲线状态
        val maskCanvas = compose.onAllNodes(androidx.compose.ui.test.hasTestTag("curve-canvas"))[1]
        maskCanvas.performScrollTo()
        val maskSize = maskCanvas.fetchSemanticsNode().size
        assertEquals(maskSize.width.toFloat(), maskSize.height.toFloat(), 1.5f)
        maskCanvas.performTouchInput { click(center) }
        compose.waitForIdle()
        assertEquals(ToneCurveMode.CUSTOM, maskCurve.mode)
        assertEquals(3, maskCurve.points.size)

        maskCanvas.performTouchInput { doubleClick(center) }
        compose.waitForIdle()
        assertTrue("Deleting sole interior point on mask curve collapses back to default", maskCurve.isDefault)

        // 大字号（2.0 >= 1.45）下蒙版输入/输出仍上下排列
        val largeMaskX = compose.onAllNodes(androidx.compose.ui.test.hasTestTag("curve-x"))[1]
        val largeMaskY = compose.onAllNodes(androidx.compose.ui.test.hasTestTag("curve-y"))[1]
        largeMaskY.performScrollTo()
        val largeXTop = largeMaskX.fetchSemanticsNode().positionInRoot.y
        val largeYTop = largeMaskY.fetchSemanticsNode().positionInRoot.y
        assertTrue("Large font >= 1.45 must stack curve-x and curve-y vertically", largeYTop > largeXTop + 4f)

        // 手机竖屏（1.0x 字号，图缩至 227 dp）下，蒙版输入/输出按面板可用宽度并排显示（顶边相同）
        compose.runOnUiThread {
            fontScaleState = 1.0f
            viewportState = EditorViewportMetrics(widthDp = 320f, heightDp = 702f, sideDock = false)
        }
        compose.waitForIdle()
        val phoneMaskX = compose.onAllNodes(androidx.compose.ui.test.hasTestTag("curve-x"))[1]
        val phoneMaskY = compose.onAllNodes(androidx.compose.ui.test.hasTestTag("curve-y"))[1]
        phoneMaskX.performScrollTo()
        val xBounds = phoneMaskX.fetchSemanticsNode().boundsInRoot
        val yBounds = phoneMaskY.fetchSemanticsNode().boundsInRoot
        assertEquals("Phone portrait mask curve-x and curve-y must be side-by-side (same top)", xBounds.top, yBounds.top, 2f)
    }
}
