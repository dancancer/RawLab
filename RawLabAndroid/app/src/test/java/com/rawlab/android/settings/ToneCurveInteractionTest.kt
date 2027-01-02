package com.rawlab.android.settings

import com.rawlab.android.editor.controls.resolveToneCurveGraphSideDp
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.Locale
import kotlin.math.abs

/** 覆盖 240-curve-rules.md 第 8 节全部数值向量及点曲线/参数曲线无界面交互边界的单元测试。 */
class ToneCurveInteractionTest {

    @Test
    fun pointCurvePresetsMatchLightroomVectorsAndTolerance() {
        val medium = ToneCurvePointPreset.mediumContrastShape.points
        val expectedMedium = listOf(
            0.0 to 0.0,
            0.12549020 to 0.08627451,
            0.25098039 to 0.21960784,
            0.50196078 to 0.50196078,
            0.75294118 to 0.76862745,
            1.0 to 1.0,
        )
        assertEquals(expectedMedium.size, medium.size)
        expectedMedium.indices.forEach { i ->
            assertEquals(expectedMedium[i].first, medium[i].x, 5e-8)
            assertEquals(expectedMedium[i].second, medium[i].y, 5e-8)
        }
        assertEquals(ToneCurvePointPreset.MEDIUM_CONTRAST, ToneCurvePointPreset.detect(ToneCurvePointPreset.mediumContrastShape))

        // 第 3 点（index = 2）y 改为 0.219609（差 1.16e-6 > 1e-6）-> 必须判为自定义。
        val nudgedPastTolerance = ToneCurvePointPreset.mediumContrastShape.moving(2, medium[2].x, 0.219609)
        assertEquals(ToneCurvePointPreset.CUSTOM, ToneCurvePointPreset.detect(nudgedPastTolerance))

        // 误差在 1e-6 以内仍识别为中对比度。
        val withinTolerance = ToneCurvePointPreset.mediumContrastShape.moving(2, medium[2].x, medium[2].y + 5e-7)
        assertEquals(ToneCurvePointPreset.MEDIUM_CONTRAST, ToneCurvePointPreset.detect(withinTolerance))

        val strong = ToneCurvePointPreset.strongContrastShape.points
        val expectedStrong = listOf(
            0.0 to 0.0,
            0.12549020 to 0.06274510,
            0.25098039 to 0.19607843,
            0.50196078 to 0.50196078,
            0.75294118 to 0.79215686,
            1.0 to 1.0,
        )
        assertEquals(expectedStrong.size, strong.size)
        expectedStrong.indices.forEach { i ->
            assertEquals(expectedStrong[i].first, strong[i].x, 5e-8)
            assertEquals(expectedStrong[i].second, strong[i].y, 5e-8)
        }
        assertEquals(ToneCurvePointPreset.STRONG_CONTRAST, ToneCurvePointPreset.detect(ToneCurvePointPreset.strongContrastShape))

        assertEquals(ToneCurvePointPreset.LINEAR, ToneCurvePointPreset.detect(ToneCurveShape(), legacyPercent = 0.0))
        assertEquals(ToneCurvePointPreset.LINEAR, ToneCurvePointPreset.detect(ToneCurveShape.identity, legacyPercent = 0.0))
        assertEquals(ToneCurvePointPreset.CUSTOM, ToneCurvePointPreset.detect(ToneCurveShape(), legacyPercent = 12.0))
    }

    @Test
    fun legacySCurveFivePointConversionMatchesSdrAndHdrVectors() {
        val xs = listOf(0.0, 0.25, 0.5, 0.75, 1.0)
        fun assertConversion(percent: Double, isHdr: Boolean, expectedY: List<Double>) {
            val shape = ToneCurveShape.fromLegacySCurve(percent, isHdr = isHdr)
            assertEquals(ToneCurveMode.CUSTOM, shape.mode)
            assertEquals(5, shape.points.size)
            for (i in 0 until 5) {
                assertEquals("x[$i] for pct=$percent hdr=$isHdr", xs[i], shape.points[i].x, 1e-12)
                assertEquals("y[$i] for pct=$percent hdr=$isHdr", expectedY[i], shape.points[i].y, 5e-8)
            }
        }

        // 8.2 SDR 旧 S 曲线 5 点换算
        assertConversion(+25.0, false, listOf(0.0, 0.21210709, 0.50947323, 0.78789291, 1.0))
        assertConversion(+50.0, false, listOf(0.0, 0.16294494, 0.52176376, 0.83705506, 1.0))
        assertConversion(-40.0, false, listOf(0.0, 0.31660426, 0.48334894, 0.68339574, 1.0))
        assertConversion(+100.0, false, listOf(0.0, 0.05000000, 0.55000000, 0.95000000, 1.0))

        // 8.3 HDR 旧 S 曲线 5 点换算
        assertConversion(+14.0, true, listOf(0.0, 0.24125000, 0.5, 0.75875000, 1.0))
        assertConversion(-80.0, true, listOf(0.0, 0.30000000, 0.5, 0.70000000, 1.0))
    }

    @Test
    fun midDragFineSpeedSwitchingNeverCancelsOrJumps() {
        // 8.4 中途切慢速：初值 (0.40, 0.40) -> 常速拖到 (0.50, 0.60) -> 按 Option 不动 -> 慢速拖到 (0.50, 0.80) 得 (0.50, 0.65) -> 松开拖到 (0.50, 0.75) 得 (0.50, 0.60)
        var curve = ToneCurveSettings.identity.inserting(0.40, 0.40)
        var selected: Int? = 1
        val session = ToneCurveInputSession()
        session.configure(
            ToneCurveInputConfiguration(
                read = { curve },
                selected = selected,
                scope = "fine-test",
                fine = false,
                enabled = true,
                select = { selected = it },
                change = { curve = it },
            ),
        )

        assertTrue(session.begin(0.40, 0.40, toleranceX = 0.05, toleranceY = 0.05, fine = false))
        session.move(0.50, 0.60, fine = false)
        assertEquals(0.50, curve.points[1].x, 1e-12)
        assertEquals(0.60, curve.points[1].y, 1e-12)

        session.setFine(true)
        assertTrue("Drag must remain active when fine modifier pressed", session.isActive)
        assertEquals(0.50, curve.points[1].x, 1e-12)
        assertEquals(0.60, curve.points[1].y, 1e-12)

        session.move(0.50, 0.80, fine = true)
        assertEquals(0.50, curve.points[1].x, 1e-12)
        assertEquals(0.65, curve.points[1].y, 1e-12)

        session.move(0.50, 0.75, fine = false)
        assertEquals(0.50, curve.points[1].x, 1e-12)
        assertEquals(0.60, curve.points[1].y, 1e-12)

        session.end()
        assertFalse(session.isActive)
    }

    @Test
    fun arrowKeySteppingAndDeleteBehaviorMatchSpec() {
        // 8.5 点 (0.5, 0.5) 按 Up 2 次再按 Shift+Up 1 次 -> y = 0.5 + 12/255 = 0.5470588235294118，显示 140
        var curve = ToneCurveSettings.identity.inserting(0.5, 0.5)
        var selected: Int? = 1
        val session = ToneCurveInputSession()
        fun rebind() {
            session.configure(
                ToneCurveInputConfiguration(
                    read = { curve },
                    selected = selected,
                    scope = "key-test",
                    fine = false,
                    enabled = true,
                    select = { selected = it },
                    change = { curve = it },
                ),
            )
        }
        rebind()
        assertTrue(session.key(vertical = 1.0, coarse = false))
        rebind()
        assertTrue(session.key(vertical = 1.0, coarse = false))
        rebind()
        assertTrue(session.key(vertical = 1.0, coarse = true))

        val expectedY = 0.5 + 12.0 / 255.0
        assertEquals(0.5470588235294118, expectedY, 1e-15)
        assertEquals(expectedY, curve.points[1].y, 1e-12)
        assertEquals(140, ToneCurveCoordinates.sdrByteFromNorm(expectedY))
        assertEquals(139, ToneCurveCoordinates.sdrByteFromNorm(0.5 + 11.0 / 255.0))

        // 未选中任何点时方向键与 Delete 无动作
        selected = null
        rebind()
        val snapshot = curve
        assertFalse(session.key(vertical = 1.0))
        assertFalse(session.key(remove = true))
        assertEquals(snapshot, curve)

        // 选中端点时 Delete 无动作，方向键可移动端点 x / y
        selected = 0
        rebind()
        assertFalse(session.key(remove = true))
        assertTrue(session.key(horizontal = 1.0, vertical = 1.0))
        assertEquals(1.0 / 255.0, curve.points[0].x, 1e-15)
        assertEquals(1.0 / 255.0, curve.points[0].y, 1e-15)

        // 恢复首点后删除唯一中间点 -> 剩直线 (0,0)-(1,1)，选中项清空为 null
        curve = ToneCurveSettings.identity.inserting(0.5, 0.6)
        selected = 1
        rebind()
        assertTrue(session.key(remove = true))
        assertEquals(2, curve.points.size)
        assertNull(selected)
    }

    @Test
    fun parametricVerticalDragAndSplitBoundariesMatchVectors() {
        // 8.6 默认分割 (0.25, 0.50, 0.75)、暗部初值 0；(0.35, 0.40) 按下拖到 (0.35, 0.475) -> darks = +50.0；按 Option 再拖到 (0.35, 0.535) -> darks = +60.0
        var param = ToneCurveParametric()
        var selectedSplit: ToneCurveParametricSplit? = null
        var activeBand: ToneCurveParametricBand? = null
        var clock = 1.0
        val session = ToneCurveParametricSession(nowSeconds = { clock })
        fun rebind() {
            session.configure(
                ToneCurveParametricInputConfiguration(
                    read = { param },
                    selectedSplit = selectedSplit,
                    scope = "param-test",
                    fine = false,
                    enabled = true,
                    selectSplit = { selectedSplit = it },
                    activeBandChanged = { activeBand = it },
                    change = { param = it },
                ),
            )
        }
        rebind()

        assertTrue(session.begin(0.35, 0.40, toleranceX = 0.04, splitHitMaxY = 0.04))
        assertEquals(ToneCurveParametricBand.DARKS, activeBand)
        session.move(0.35, 0.475, fine = false)
        assertEquals(50.0, param.darks, 1e-9)

        session.move(0.35, 0.535, fine = true)
        assertEquals(60.0, param.darks, 1e-9)
        session.end()
        assertNull(activeBand)

        // 8.7 分割点边界：默认下把 split_shadow 往右拖到 0.60 -> 钳位在 0.45；若 split_midtone = 0.30，再拖 split_shadow 到 0.40 -> 钳位在 0.28
        param = ToneCurveParametric()
        rebind()
        assertTrue(session.begin(0.25, 0.01, toleranceX = 0.05, splitHitMaxY = 0.05))
        assertEquals(ToneCurveParametricSplit.SHADOW, selectedSplit)
        session.move(0.60, 0.01)
        assertEquals(0.45, param.splitShadow, 1e-12)
        session.end()

        param = ToneCurveParametric(splitShadow = 0.20, splitMidtone = 0.30, splitHighlight = 0.75)
        rebind()
        clock = 2.0
        assertTrue(session.begin(0.20, 0.01, toleranceX = 0.05, splitHitMaxY = 0.05))
        session.move(0.40, 0.01)
        assertEquals(0.28, param.splitShadow, 1e-12)
        session.end()

        // 双击分割三角复位到默认值（受相邻间距 0.30 - 0.02 = 0.28 与默认 0.25 钳位 -> 0.25）
        rebind()
        clock = 3.0
        assertTrue(session.begin(0.28, 0.01, toleranceX = 0.05, splitHitMaxY = 0.05))
        session.end()
        rebind()
        clock = 3.2
        assertFalse("Second tap within 0.35s resets split without starting drag", session.begin(0.28, 0.01, toleranceX = 0.05, splitHitMaxY = 0.05))
        assertEquals(0.25, param.splitShadow, 1e-12)

        // 方向键调节选中的分割点：普通 1%，Shift 5%
        rebind()
        assertTrue(session.key(horizontal = -1.0, coarse = false))
        assertEquals(0.24, param.splitShadow, 1e-12)
        rebind()
        assertTrue(session.key(horizontal = -1.0, coarse = true))
        assertEquals(0.19, param.splitShadow, 1e-12)
    }

    @Test
    fun coordinateConversionMatchesSdrAndHdrVectors() {
        // 8.8 SDR norm = 186 / 255 -> 186；HDR norm = 0.25 -> -4.00 EV, 0.50 -> 0.00 EV, 0.8125 -> +5.00 EV
        assertEquals(186, ToneCurveCoordinates.sdrByteFromNorm(186.0 / 255.0))
        assertEquals(186.0 / 255.0, ToneCurveCoordinates.normFromSdrByte(186.0), 1e-12)
        assertEquals("-4.00 EV", ToneCurveCoordinates.formatHdrEvWithUnit(0.25, signedPositive = true, locale = Locale.US))
        assertEquals("0.00 EV", ToneCurveCoordinates.formatHdrEvWithUnit(0.50, signedPositive = true, locale = Locale.US))
        assertEquals("+5.00 EV", ToneCurveCoordinates.formatHdrEvWithUnit(0.8125, signedPositive = true, locale = Locale.US))
        assertEquals("0.00 EV", ToneCurveCoordinates.formatHdrEvWithUnit(0.5001, signedPositive = true, locale = Locale.US))

        assertEquals("+28", ToneCurveCoordinates.formatParametricBandValue(28.2))
        assertEquals("-28", ToneCurveCoordinates.formatParametricBandValue(-27.8))
        assertEquals("0", ToneCurveCoordinates.formatParametricBandValue(-0.2))
        assertEquals("25%", ToneCurveCoordinates.formatParametricSplitPercent(0.25))
    }

    @Test
    fun onCurveZeroJumpInsertRelativeDragDragOutRestoreDoubleTapAndCancelWork() {
        var curve = ToneCurveSettings(
            ToneCurveMode.CUSTOM,
            listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(0.5, 0.7), ToneCurvePoint(1.0, 1.0)),
        )
        var selected: Int? = null
        var cancelled = false
        var clock = 10.0
        val session = ToneCurveInputSession(nowSeconds = { clock })
        // 模拟样条求值器在 x = 0.25 处返回 0.38
        val fakeSpline: (ToneCurveSettings, Double) -> Double = { _, x ->
            if (abs(x - 0.25) < 1e-9) 0.38 else ToneCurveInputSession.fallbackEvaluateY(curve, x)
        }
        fun rebind() {
            session.configure(
                ToneCurveInputConfiguration(
                    read = { curve },
                    selected = selected,
                    scope = "point-ops",
                    fine = false,
                    enabled = true,
                    evaluateY = fakeSpline,
                    select = { selected = it },
                    change = { curve = it },
                    cancel = { cancelled = true },
                ),
            )
        }
        rebind()

        // 1) 点击空白处 (x = 0.25, 手指偏下 y = 0.10)：点精确落在曲线 y = 0.38 处零跳变，且后续按手指相对位移走
        assertTrue(session.begin(0.25, 0.10, toleranceX = 0.05, toleranceY = 0.05))
        assertEquals(1, selected)
        assertEquals(ToneCurvePoint(0.25, 0.38), curve.points[1])

        // 手指往上移动 +0.12（从 0.10 到 0.22）-> 点 y 从 0.38 变为 0.50（不是跳到 0.22！）
        session.move(0.25, 0.22)
        assertEquals(0.25, curve.points[1].x, 1e-12)
        assertEquals(0.50, curve.points[1].y, 1e-12)

        // 2) 拖出画布边界 (> 1.12) 临时移除，未松手拖回立即恢复
        session.move(0.25, 1.15)
        assertEquals(3, curve.points.size)
        session.move(0.25, 0.20)
        assertEquals(4, curve.points.size)
        assertEquals(1, selected)
        assertEquals(0.48, curve.points[1].y, 1e-12)
        session.end()

        // 3) 双击中间点删除
        rebind()
        clock = 20.0
        assertTrue(session.begin(0.25, 0.48, toleranceX = 0.06, toleranceY = 0.06))
        session.end()
        rebind()
        clock = 20.25
        assertFalse(session.begin(0.25, 0.48, toleranceX = 0.06, toleranceY = 0.06))
        assertEquals(3, curve.points.size)

        // 4) 拖出画布后松手永久删除；拖动中途取消触发 cancel 回调
        rebind()
        clock = 30.0
        assertTrue(session.begin(0.5, 0.7, toleranceX = 0.06, toleranceY = 0.06))
        session.cancel()
        assertTrue(cancelled)
    }

    @Test
    fun legacySCurveTapWithoutMoveDoesNotConvertWhileDragConvertsInSingleTransaction() {
        var curve = ToneCurveSettings()
        var legacyPct = 40.0
        var transactionsBegun = 0
        var transactionsEnded = 0
        var selected: Int? = null
        val session = ToneCurveInputSession()
        fun rebind() {
            session.configure(
                ToneCurveInputConfiguration(
                    read = { curve },
                    selected = selected,
                    scope = "legacy-s",
                    fine = false,
                    enabled = true,
                    readLegacyPercent = { legacyPct },
                    clearLegacy = { legacyPct = 0.0 },
                    begin = { transactionsBegun += 1; true },
                    select = { selected = it },
                    change = { curve = it },
                    end = { transactionsEnded += 1 },
                ),
            )
        }
        rebind()

        // 点在换算后的节点 (0.5, y2) 上但未移动即松手：不换算、不清零 legacy、不开启撤销事务
        val convertedPreview = ToneCurveShape.fromLegacySCurve(40.0, isHdr = false)
        val node2 = convertedPreview.points[2]
        assertTrue(session.begin(node2.x, node2.y, toleranceX = 0.06, toleranceY = 0.06))
        session.move(node2.x, node2.y)
        session.end()
        assertEquals(ToneCurveMode.LEGACY, curve.mode)
        assertEquals(40.0, legacyPct, 0.0)
        assertEquals(0, transactionsBegun)
        assertEquals(0, transactionsEnded)

        // 点在节点上并拖动：在同一事务内换算为 5 点并清零 legacy
        rebind()
        assertTrue(session.begin(node2.x, node2.y, toleranceX = 0.06, toleranceY = 0.06))
        session.move(node2.x, node2.y + 0.05)
        session.end()
        assertEquals(1, transactionsBegun)
        assertEquals(1, transactionsEnded)
        assertEquals(0.0, legacyPct, 0.0)
        assertEquals(ToneCurveMode.CUSTOM, curve.mode)
        assertEquals(5, curve.points.size)
        assertEquals(node2.y + 0.05, curve.points[2].y, 1e-9)
    }

    @Test
    fun initialTabTalkBackActionsAndGraphSizingRulesHold() {
        // 默认页规则：仅当参数曲线非默认且白点曲线、旧 S 曲线、RGB 通道均未动时进参数曲线
        assertEquals(ToneCurveTab.RGB, ToneCurveTab.preferredInitialTab(ToneCurveSettings(), 0.0))
        assertEquals(
            ToneCurveTab.PARAMETRIC,
            ToneCurveTab.preferredInitialTab(ToneCurveSettings(parametric = ToneCurveParametric(darks = -20.0)), 0.0),
        )
        assertEquals(
            ToneCurveTab.RGB,
            ToneCurveTab.preferredInitialTab(ToneCurveSettings(parametric = ToneCurveParametric(darks = -20.0)), 25.0),
        )
        assertEquals(
            ToneCurveTab.RGB,
            ToneCurveTab.preferredInitialTab(
                ToneCurveSettings(
                    channels = ToneCurveChannels(red = ToneCurveShape.identity.inserting(0.5, 0.6)),
                    parametric = ToneCurveParametric(darks = -20.0),
                ),
                0.0,
            ),
        )

        // TalkBack：在最大空当插点、前后切换点、删除点
        var curve = ToneCurveSettings.identity.inserting(0.2, 0.25)
        var selected: Int? = null
        val session = ToneCurveInputSession()
        fun rebind() {
            session.configure(
                ToneCurveInputConfiguration(
                    read = { curve },
                    selected = selected,
                    scope = "tb",
                    fine = false,
                    enabled = true,
                    select = { selected = it },
                    change = { curve = it },
                ),
            )
        }
        rebind()
        assertTrue(session.insertPointInLargestGap())
        // [0.0, 0.2, 1.0] 的最大空当在 [0.2, 1.0]，中点 x = 0.6
        assertEquals(4, curve.points.size)
        assertEquals(0.6, curve.points[2].x, 1e-12)
        assertEquals(2, selected)

        rebind()
        assertTrue(session.selectAdjacentPoint(1))
        assertEquals(3, selected)
        rebind()
        assertTrue(session.selectAdjacentPoint(1))
        assertEquals(0, selected)
        rebind()
        assertTrue(session.selectAdjacentPoint(-1))
        assertEquals(3, selected)

        // 图尺寸规则：侧栏最宽 340 dp；竖屏 320×568 下底栏上限使照片至少占屏幕高度 40%
        assertEquals(340f, resolveToneCurveGraphSideDp(availableWidthDp = 420f, sideDock = true, maxViewportHeightDp = 700f, usesExposureStops = false), 0f)
        assertEquals(312f, resolveToneCurveGraphSideDp(availableWidthDp = 336f, sideDock = true, maxViewportHeightDp = 700f, usesExposureStops = false), 0f)
        val seScreenH = 568f
        val maxPortraitDock = seScreenH * 0.60f - 53f
        val photoHeight = seScreenH - 53f - maxPortraitDock
        assertTrue("Portrait photo height must be >= 40% of screen height", photoHeight >= seScreenH * 0.40f - 1e-3f)
        val seGraph = resolveToneCurveGraphSideDp(availableWidthDp = 320f, sideDock = false, maxViewportHeightDp = maxPortraitDock - 49f, usesExposureStops = false)
        assertTrue(seGraph in 168f..296f)
    }
}
