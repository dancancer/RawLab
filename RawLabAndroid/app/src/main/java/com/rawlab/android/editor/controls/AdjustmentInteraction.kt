package com.rawlab.android.editor.controls

import com.rawlab.android.settings.canonicalZero
import kotlin.math.abs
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

internal fun parseAdjustmentNumber(text: String, locale: Locale): Double? {
    val input = text.trim()
    val position = ParsePosition(0)
    val localized = NumberFormat.getNumberInstance(locale).apply { isGroupingUsed = false }.parse(input, position)
        ?.takeIf { position.index == input.length }?.toDouble()
    return input.toDoubleOrNull() ?: localized
}
