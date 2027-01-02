package com.rawlab.android.editor.controls

import com.rawlab.android.settings.canonicalZero
import kotlin.math.abs
import kotlin.math.floor
import kotlin.math.round
import java.math.BigDecimal
import java.math.RoundingMode
import java.text.DecimalFormatSymbols
import java.text.NumberFormat
import java.text.ParsePosition
import java.util.Locale

internal class AdjustmentHapticGate {
    private var next = 0L
    fun accept(now: Long): Boolean {
        if (now < next) return false
        next = now + 125L
        return true
    }
}

internal data class AdjustmentScale(
    val range: ClosedFloatingPointRange<Float>,
    val step: Float,
    val default: Float,
    val reciprocal: Boolean = false,
    val compactPercent: Boolean = false,
) {
    fun quantize(value: Float): Float = (round(value / step) * step).coerceIn(range).canonicalZero()

    fun parse(text: String, locale: Locale = Locale.ROOT, current: Float? = null): Float? {
        val parsed = parseAdjustmentNumber(text, locale)
        if (current != null && current.isFinite() && current in range && parsed != null) {
            val displayed = if (compactPercent) formatCropPercent(current, locale) else formatAdjustmentNumber(current.toString().toDouble(), locale)
            if (parsed == parseAdjustmentNumber(displayed, locale)) return current.canonicalZero()
        }
        return parsed?.takeIf { it.isFinite() && it in range.start.toDouble()..range.endInclusive.toDouble() }
            ?.takeIf { it == current?.toString()?.toDouble() || BigDecimal(it.toString()).remainder(BigDecimal(step.toString())).signum() == 0 }
            ?.toFloat()?.canonicalZero()
    }

    fun fraction(value: Float): Float {
        val width = position(range.endInclusive) - position(range.start)
        return if (width <= 0f) 0f else ((position(value) - position(range.start)) / width).coerceIn(0f, 1f)
    }

    fun position(value: Float): Float = if (reciprocal) -1f / value else value
    fun fromPosition(value: Float): Float = if (reciprocal) {
        if (value >= -1f / range.endInclusive) range.endInclusive
        else (-1f / value).coerceIn(range)
    } else value.coerceIn(range)

    val rulerStep: Float get() = if (reciprocal) 1f / 240000f else step
    fun drag(start: Float, pixels: Float, fine: Boolean): Float = quantize(fromPosition(
        position(start) + pixels / 8f * rulerStep * if (fine) .25f else 1f))

    fun sweep(value: Float): Float {
        val distance = value - default
        val available = if (distance > 0f) range.endInclusive - default else default - range.start
        return if (abs(distance) < .000001f || available <= 0f) 0f
        else (distance / available).coerceIn(-1f, 1f) * 270f
    }
}

internal fun formatAdjustmentNumber(value: Double, locale: Locale = Locale.ROOT): String =
    BigDecimal.valueOf(value).setScale(2, RoundingMode.HALF_UP).stripTrailingZeros().toPlainString()
        .replace('.', DecimalFormatSymbols.getInstance(locale).decimalSeparator)

internal fun formatAdjustmentStep(step: Float, locale: Locale = Locale.ROOT): String =
    if (step == .001f) "1/1000" else formatAdjustmentNumber(step.toString().toDouble(), locale)

internal fun formatCropPercent(value: Float, locale: Locale = Locale.ROOT): String =
    NumberFormat.getNumberInstance(locale).apply {
        isGroupingUsed = false; minimumFractionDigits = 0; maximumFractionDigits = 2
    }.format(value)

internal const val EDITOR_SIDE_DOCK_WIDTH = 336f
internal const val EDITOR_SIDE_DOCK_VERTICAL_INSET = 4f
internal const val EDITOR_BOTTOM_DOCK_VERTICAL_INSET = 5f

internal fun editorUsesSideDock(width: Float, height: Float, fontScale: Float = 1f): Boolean =
    width >= 600f && width > height && fontScale < 1.3f

internal fun editorHomeDockHeight(fontScale: Float): Float =
    if (fontScale > 1.3f) 196f else 164f

internal fun editorGridHeight(fontScale: Float): Float =
    if (fontScale > 1.3f) 148f else 116f

internal fun editorGridColumns(fontScale: Float): Int =
    if (fontScale > 1.3f) 3 else 4

internal fun editorGridVisibleRows(itemCount: Int, fontScale: Float): Int {
    val columns = editorGridColumns(fontScale)
    val totalRows = ((itemCount + columns - 1) / columns).coerceAtLeast(1)
    val maxRows = if (fontScale > 1.3f) 2 else 3
    return totalRows.coerceAtMost(maxRows)
}

internal fun editorAdaptiveGridHeight(itemCount: Int, fontScale: Float): Float =
    when (editorGridVisibleRows(itemCount, fontScale)) {
        1 -> if (fontScale > 1.3f) 76f else 60f
        2 -> editorGridHeight(fontScale)
        else -> if (fontScale > 1.3f) 148f else 172f
    }

internal fun editorAdaptiveHomeDockHeight(
    itemCount: Int,
    fontScale: Float,
    availableHeight: Float = Float.POSITIVE_INFINITY,
): Float {
    val ideal = editorAdaptiveGridHeight(itemCount, fontScale) + 48f
    if (!availableHeight.isFinite()) return ideal
    val minCanvasBound = (availableHeight - 96f).coerceAtLeast(0f)
    val comfortableBound = (availableHeight * 0.58f).coerceAtLeast(108f.coerceAtMost(minCanvasBound))
    return ideal.coerceAtMost(minOf(minCanvasBound, comfortableBound))
}

internal data class EditorDockLayout(val height: Float, val compactNavigation: Boolean)

internal fun editorDockLayout(availableHeight: Float, fontScale: Float, sideDock: Boolean, expanded: Boolean): EditorDockLayout {
    val regular = 332f + 96f * (fontScale - 1f).coerceAtLeast(0f)
    val maximum = if (sideDock) availableHeight else (availableHeight - 96f).coerceAtLeast(0f)
    val compact = maximum < regular
    return EditorDockLayout(if (sideDock) availableHeight else if (!expanded) {
        48f * fontScale.coerceAtLeast(1f)
    } else regular.coerceAtMost(maximum), compact)
}

internal const val TONE_CURVE_TOOL_ID = 6
internal const val TONE_CURVE_SINGLE_ROW_MIN_WIDTH = 308f
internal const val TONE_CURVE_MIN_GRAPH_SIDE = 168f
internal const val TONE_CURVE_IDEAL_PORTRAIT_GRAPH_SIDE = 300f
internal const val TONE_CURVE_MAX_GRAPH_SIDE = 340f
internal const val EDITOR_DOCK_ACTION_BAR_HEIGHT = 49f

internal fun toneCurveHeaderRows(availableWidth: Float): Int =
    if (availableWidth.isFinite() && availableWidth > 0f && availableWidth < TONE_CURVE_SINGLE_ROW_MIN_WIDTH) 2 else 1

internal fun toneCurveHeaderButtonWidth(availableWidth: Float): Float =
    if (toneCurveHeaderRows(availableWidth) == 1 && availableWidth.isFinite() && availableWidth > 0f && availableWidth < 336f) {
        (availableWidth / 7f).coerceIn(44f, 48f)
    } else {
        48f
    }

internal data class EditorToneCurvePortraitMetrics(
    val dockHeight: Float,
    val headerRows: Int,
    val headerHeight: Float,
    val graphSide: Float,
    val verticalSpacing: Float,
    val photoHeight: Float,
)

/**
 * 竖屏曲线工具高度与画布尺寸的唯一规则来源（输入为不含系统栏与顶栏的编辑区宽高）：
 * - 理想高度 = 顶栏实际高度 + 图 300 dp + 输入/输出 48 dp + 间距 18 dp + 下一行露出 14 dp + 底部操作栏 49 dp + 字号增量；
 * - 上限保留至少四成编辑区高度给照片；放不下时先缩图（最小 168 dp），保证整张正方形曲线图无需滚动完整可见。
 */
internal fun editorToneCurvePortraitMetrics(
    editorWidth: Float,
    editorHeight: Float,
    fontScale: Float,
    usesExposureStops: Boolean = false,
): EditorToneCurvePortraitMetrics {
    val safeW = if (editorWidth.isFinite() && editorWidth > 0f) editorWidth else 360f
    val safeH = if (editorHeight.isFinite() && editorHeight > 0f) editorHeight else 640f
    val headerRows = toneCurveHeaderRows(safeW)
    val headerHeight = 48f * headerRows
    val maxGraphByWidth = (safeW - 24f).coerceIn(TONE_CURVE_MIN_GRAPH_SIDE, TONE_CURVE_MAX_GRAPH_SIDE)
    val targetGraph = minOf(TONE_CURVE_IDEAL_PORTRAIT_GRAPH_SIDE, maxGraphByWidth)
    val hdrAxisExtra = if (usesExposureStops) 34f else 0f
    val fontExtra = 96f * (fontScale - 1f).coerceAtLeast(0f)
    val idealDock = headerHeight + targetGraph + hdrAxisExtra + 48f + 18f + 14f + EDITOR_DOCK_ACTION_BAR_HEIGHT + fontExtra
    val regularDock = editorDockLayout((safeH - EDITOR_BOTTOM_DOCK_VERTICAL_INSET).coerceAtLeast(0f), fontScale, false, true).height
    val photoBudgetCap = floor((safeH * 0.60f - 1f).toDouble()).toFloat().coerceAtLeast(0f)
    val dockHeight = minOf(maxOf(idealDock, regularDock), photoBudgetCap)
    val viewportHeight = (dockHeight - EDITOR_DOCK_ACTION_BAR_HEIGHT).coerceAtLeast(0f)
    val verticalSpacing = if (viewportHeight >= headerHeight + TONE_CURVE_MIN_GRAPH_SIDE + 12f) {
        6f
    } else {
        ((viewportHeight - headerHeight - TONE_CURVE_MIN_GRAPH_SIDE) / 2f).coerceIn(0f, 6f)
    }
    val hdrChrome = if (usesExposureStops) (28f + verticalSpacing) else 0f
    val maxGraphByHeight = floor((viewportHeight - headerHeight - verticalSpacing * 2f - hdrChrome).toDouble())
        .toFloat()
        .coerceAtLeast(TONE_CURVE_MIN_GRAPH_SIDE)
    val graphSide = minOf(targetGraph, maxGraphByHeight)
    val photoHeight = (safeH - 1f - dockHeight).coerceAtLeast(0f)
    return EditorToneCurvePortraitMetrics(
        dockHeight = dockHeight,
        headerRows = headerRows,
        headerHeight = headerHeight,
        graphSide = graphSide,
        verticalSpacing = verticalSpacing,
        photoHeight = photoHeight,
    )
}

internal fun editorResolvedDockLayout(
    editorWidth: Float,
    editorHeight: Float,
    fontScale: Float,
    sideDock: Boolean,
    expanded: Boolean,
    toolOpen: Boolean = true,
    quickPresetsVisible: Boolean = false,
    tool: Int = -1,
    usesExposureStops: Boolean = false,
): EditorDockLayout {
    val availableDockHeight = editorHeight - if (sideDock) EDITOR_SIDE_DOCK_VERTICAL_INSET else EDITOR_BOTTOM_DOCK_VERTICAL_INSET
    val base = editorDockLayout(availableDockHeight, fontScale, sideDock, expanded)
    if (sideDock || !expanded || !toolOpen || quickPresetsVisible || tool != TONE_CURVE_TOOL_ID) return base
    val curve = editorToneCurvePortraitMetrics(editorWidth, editorHeight, fontScale, usesExposureStops)
    return EditorDockLayout(curve.dockHeight, base.compactNavigation)
}

/** 局部蒙版底栏高度保持不变（332 dp），竖屏时按可见参数区高度自适应缩小正方形曲线图（最小 168 dp），保证整图不裁切。 */
internal fun editorLocalMaskCurveGraphSide(
    availableWidth: Float,
    editorHeight: Float,
    fontScale: Float,
    sideDock: Boolean,
): Float {
    val maxByWidth = (availableWidth - 8f).coerceIn(TONE_CURVE_MIN_GRAPH_SIDE, TONE_CURVE_MAX_GRAPH_SIDE)
    if (sideDock || !editorHeight.isFinite() || editorHeight <= 0f) return maxByWidth
    val maskDock = editorDockLayout((editorHeight - EDITOR_BOTTOM_DOCK_VERTICAL_INSET).coerceAtLeast(0f), fontScale, false, true).height
    val maskViewport = (maskDock - EDITOR_DOCK_ACTION_BAR_HEIGHT).coerceAtLeast(0f)
    val maxByHeight = floor((maskViewport - 56f).toDouble()).toFloat().coerceAtLeast(TONE_CURVE_MIN_GRAPH_SIDE)
    return minOf(maxByWidth, maxByHeight)
}

internal fun parseAdjustmentNumber(text: String, locale: Locale): Double? {
    val input = text.trim()
    val position = ParsePosition(0)
    val localized = NumberFormat.getNumberInstance(locale).apply { isGroupingUsed = false }.parse(input, position)
        ?.takeIf { position.index == input.length }?.toDouble()
    return input.toDoubleOrNull() ?: localized
}
