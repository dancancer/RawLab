package com.rawlab.android.editor.controls

import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Paint
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.drawIntoCanvas
import androidx.compose.ui.unit.dp
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.engine.ToneCurveSampling
import com.rawlab.android.settings.ToneCurveChannel
import com.rawlab.android.settings.ToneCurveInputSession
import com.rawlab.android.settings.ToneCurveMode
import com.rawlab.android.settings.ToneCurveParametricBand
import com.rawlab.android.settings.ToneCurveParametricSplit
import com.rawlab.android.settings.ToneCurvePoint
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.ToneCurveShape
import kotlin.math.abs
import kotlin.math.hypot

internal val TONE_CURVE_PLOT_INSET = 14.dp
internal val TONE_CURVE_TOUCH_HIT_RADIUS = 20.dp
internal val TONE_CURVE_MOUSE_HIT_RADIUS = 12.dp
internal val TONE_CURVE_ACCENT_YELLOW = Color(0xFFFFD60A)
internal val TONE_CURVE_SHAPE = RoundedCornerShape(6.dp)

private val BackdropRed = Color(204, 78, 70)
private val BackdropGreen = Color(84, 166, 92)
private val BackdropBlue = Color(70, 122, 204)
private val BackdropSoftGray = Color(170, 170, 176, 115)
private val BackdropCoreGray = Color(196, 196, 202, 115)

internal class ToneCurvePointMenuActions(
    val canResetChannel: () -> Boolean = { false },
    val onResetChannel: (() -> Unit)? = null,
    val canResetAll: () -> Boolean = { false },
    val onResetAll: (() -> Unit)? = null,
)

internal class ToneCurveParametricMenuActions(
    val canResetBands: () -> Boolean = { false },
    val onResetBands: (() -> Unit)? = null,
    val canResetSplits: () -> Boolean = { false },
    val onResetSplits: (() -> Unit)? = null,
    val canResetAll: () -> Boolean = { false },
    val onResetAll: (() -> Unit)? = null,
)

internal class CurveHistogramBackdropData(
    val curves: RgbHistogram.SolidCurves,
    val rgbEnvelope: List<RgbHistogram.CurvePoint>,
)

/** 缓存曲线图直方图衬底路径：直方图数据、通道与画布尺寸未变时绝不重建路径。 */
internal class CurveHistogramBackdropPathCache {
    private var lastData: CurveHistogramBackdropData? = null
    private var lastChannel: ToneCurveChannel? = null
    private var lastPlotRect: Rect = Rect.Zero
    val red = Path()
    val green = Path()
    val blue = Path()
    val rgb = Path()

    fun ensure(data: CurveHistogramBackdropData, channel: ToneCurveChannel, plotRect: Rect) {
        if (lastData === data && lastChannel == channel && lastPlotRect == plotRect) return
        lastData = data
        lastChannel = channel
        lastPlotRect = plotRect
        when (channel) {
            ToneCurveChannel.RED -> fillChannelPath(red, data.curves.red, plotRect)
            ToneCurveChannel.GREEN -> fillChannelPath(green, data.curves.green, plotRect)
            ToneCurveChannel.BLUE -> fillChannelPath(blue, data.curves.blue, plotRect)
            ToneCurveChannel.RGB -> {
                fillChannelPath(red, data.curves.red, plotRect)
                fillChannelPath(green, data.curves.green, plotRect)
                fillChannelPath(blue, data.curves.blue, plotRect)
                fillEnvelopePath(rgb, data.rgbEnvelope, plotRect)
            }
        }
    }

    private fun fillChannelPath(path: Path, heights: DoubleArray, rect: Rect) {
        path.reset()
        if (heights.none { it > 0.0 }) return
        path.moveTo(rect.left, rect.bottom)
        val xStep = rect.width / 255f
        for (i in 0..255) {
            path.lineTo(rect.left + i * xStep, rect.top + ((1.0 - heights[i]) * rect.height).toFloat())
        }
        path.lineTo(rect.right, rect.bottom)
        path.close()
    }

    private fun fillEnvelopePath(path: Path, points: List<RgbHistogram.CurvePoint>, rect: Rect) {
        path.reset()
        if (points.isEmpty() || points.none { it.height > 0f }) return
        path.moveTo(rect.left, rect.bottom)
        for (pt in points) {
            path.lineTo(rect.left + pt.x * rect.width, rect.top + (1f - pt.height) * rect.height)
        }
        path.lineTo(rect.right, rect.bottom)
        path.close()
    }
}

internal fun sampleCurveSafe(
    settings: ToneCurveSettings,
    channel: ToneCurveChannel,
    includeParametric: Boolean,
    legacyPercent: Double,
    isHdr: Boolean,
    count: Int = 257,
): List<ToneCurvePoint> = runCatching {
    ToneCurveSampling.sampledDisplayPoints(
        settings = settings,
        channel = channel,
        includeParametric = includeParametric,
        legacyPercent = legacyPercent,
        isHdr = isHdr,
        count = count,
    )
}.getOrElse {
    val shape = settings.shape(channel)
    if (channel == ToneCurveChannel.RGB && shape.mode == ToneCurveMode.LEGACY && abs(legacyPercent) > 1e-6 && !isHdr) {
        (0 until count).map { i ->
            val x = i.toDouble() / (count - 1)
            ToneCurvePoint(x, ToneCurveShape.evaluateSdrLegacySCurve(x, legacyPercent))
        }
    } else {
        val working = if (shape.mode == ToneCurveMode.LEGACY) {
            if (channel == ToneCurveChannel.RGB && abs(legacyPercent) > 1e-6) {
                ToneCurveShape.fromLegacySCurve(legacyPercent, isHdr = isHdr)
            } else {
                ToneCurveShape.identity
            }
        } else {
            shape
        }
        val base = settings.replacing(ToneCurveChannel.RGB, working)
        (0 until count).map { i ->
            val x = i.toDouble() / (count - 1)
            ToneCurvePoint(x, ToneCurveInputSession.fallbackEvaluateY(base, x))
        }
    }
}

internal fun sampleSinglePointCurveSafe(
    settings: ToneCurveSettings,
    x: Double,
    legacyPercent: Double,
    isHdr: Boolean,
): Double = runCatching {
    ToneCurveSampling.sampledPointCurveValue(
        settings = settings,
        x = x,
        channel = ToneCurveChannel.RGB,
        legacyPercent = legacyPercent,
        isHdr = isHdr,
    )
}.getOrElse {
    val clamped = x.coerceIn(0.0, 1.0)
    if (settings.mode == ToneCurveMode.LEGACY && abs(legacyPercent) > 1e-6) {
        if (isHdr) {
            val hdrShape = ToneCurveShape.fromLegacySCurve(legacyPercent, isHdr = true)
            ToneCurveInputSession.fallbackEvaluateY(settings.replacing(ToneCurveChannel.RGB, hdrShape), clamped)
        } else {
            ToneCurveShape.evaluateSdrLegacySCurve(clamped, legacyPercent)
        }
    } else {
        ToneCurveInputSession.fallbackEvaluateY(settings, clamped)
    }
}

internal fun DrawScope.drawChannelCornerTint(channel: ToneCurveChannel, rect: Rect) {
    val pair = when (channel) {
        ToneCurveChannel.RGB -> return
        ToneCurveChannel.RED -> Color(0.92f, 0.28f, 0.26f, 0.16f) to Color(0.20f, 0.78f, 0.84f, 0.16f)
        ToneCurveChannel.GREEN -> Color(0.26f, 0.82f, 0.36f, 0.16f) to Color(0.86f, 0.28f, 0.78f, 0.16f)
        ToneCurveChannel.BLUE -> Color(0.28f, 0.52f, 0.96f, 0.16f) to Color(0.92f, 0.80f, 0.22f, 0.16f)
    }
    val upperTri = Path().apply {
        moveTo(rect.left, rect.top)
        lineTo(rect.right, rect.top)
        lineTo(rect.left, rect.bottom)
        close()
    }
    drawPath(
        path = upperTri,
        brush = Brush.linearGradient(
            colors = listOf(pair.first, Color.Transparent),
            start = Offset(rect.left, rect.top),
            end = rect.center,
        ),
    )
    val lowerTri = Path().apply {
        moveTo(rect.right, rect.bottom)
        lineTo(rect.left, rect.bottom)
        lineTo(rect.right, rect.top)
        close()
    }
    drawPath(
        path = lowerTri,
        brush = Brush.linearGradient(
            colors = listOf(pair.second, Color.Transparent),
            start = Offset(rect.right, rect.bottom),
            end = rect.center,
        ),
    )
}

internal fun DrawScope.drawHistogramBackdrop(
    cache: CurveHistogramBackdropPathCache,
    channel: ToneCurveChannel,
    plotRect: Rect,
    defaultLayerPaint: Paint,
) {
    when (channel) {
        ToneCurveChannel.RED -> drawPath(cache.red, BackdropRed.copy(alpha = 0.20f))
        ToneCurveChannel.GREEN -> drawPath(cache.green, BackdropGreen.copy(alpha = 0.20f))
        ToneCurveChannel.BLUE -> drawPath(cache.blue, BackdropBlue.copy(alpha = 0.22f))
        ToneCurveChannel.RGB -> {
            drawIntoCanvas { canvas ->
                canvas.saveLayer(plotRect, defaultLayerPaint)
                try {
                    drawPath(cache.red, BackdropSoftGray)
                    drawPath(cache.green, BackdropSoftGray)
                    drawPath(cache.blue, BackdropSoftGray)
                    drawPath(cache.rgb, BackdropCoreGray)
                } finally {
                    canvas.restore()
                }
            }
        }
    }
}

internal fun DrawScope.drawCurveOverlay(
    plotRect: Rect,
    value: ToneCurveSettings,
    isParametricView: Boolean,
    activeBand: ToneCurveParametricBand?,
    bandEnvelope: Pair<List<ToneCurvePoint>, List<ToneCurvePoint>>?,
    samples: List<ToneCurvePoint>,
    displayedPoints: List<ToneCurvePoint>,
    activeSelected: Int?,
    selectedSplit: ToneCurveParametricSplit?,
    hoverX: Double?,
    strokeColor: Color,
) {
    fun pt(p: ToneCurvePoint): Offset = Offset(
        x = plotRect.left + p.x.toFloat() * plotRect.width,
        y = plotRect.bottom - p.y.toFloat() * plotRect.height,
    )

    if (isParametricView && activeBand != null) {
        val interval = value.parametric.bandInterval(activeBand)
        val x0 = plotRect.left + interval.start.toFloat() * plotRect.width
        val x1 = plotRect.left + interval.endInclusive.toFloat() * plotRect.width
        drawRect(
            color = Color.White.copy(alpha = 0.055f),
            topLeft = Offset(x0, plotRect.top),
            size = Size((x1 - x0).coerceAtLeast(0f), plotRect.height),
        )
        if (bandEnvelope != null && bandEnvelope.second.size >= 2 && bandEnvelope.first.size == bandEnvelope.second.size) {
            val envPath = Path().apply {
                val first = pt(bandEnvelope.second.first())
                moveTo(first.x, first.y)
                for (sample in bandEnvelope.second.drop(1)) lineTo(pt(sample).x, pt(sample).y)
                for (sample in bandEnvelope.first.asReversed()) lineTo(pt(sample).x, pt(sample).y)
                close()
            }
            drawPath(envPath, Color.White.copy(alpha = 0.09f))
        }
    }

    val gridColor = Color.White.copy(alpha = 0.14f)
    for (i in 0..4) {
        val t = i / 4.0
        drawLine(gridColor, pt(ToneCurvePoint(t, 0.0)), pt(ToneCurvePoint(t, 1.0)), strokeWidth = 1.dp.toPx())
        drawLine(gridColor, pt(ToneCurvePoint(0.0, t)), pt(ToneCurvePoint(1.0, t)), strokeWidth = 1.dp.toPx())
    }

    if (isParametricView) {
        val dashEffect = PathEffect.dashPathEffect(floatArrayOf(2.dp.toPx(), 3.dp.toPx()))
        val splitLineColor = Color.White.copy(alpha = 0.30f)
        for (splitX in listOf(value.parametric.splitShadow, value.parametric.splitMidtone, value.parametric.splitHighlight)) {
            drawLine(splitLineColor, pt(ToneCurvePoint(splitX, 0.0)), pt(ToneCurvePoint(splitX, 1.0)), 1.dp.toPx(), pathEffect = dashEffect)
        }
    }

    drawLine(Color.White.copy(alpha = 0.30f), pt(ToneCurvePoint(0.0, 0.0)), pt(ToneCurvePoint(1.0, 1.0)), strokeWidth = 1.dp.toPx())

    if (samples.isNotEmpty()) {
        val curvePath = Path().apply {
            samples.forEachIndexed { idx, s ->
                val o = pt(s)
                if (idx == 0) moveTo(o.x, o.y) else lineTo(o.x, o.y)
            }
        }
        drawPath(curvePath, Color.Black.copy(alpha = 0.45f), style = Stroke(width = 3.2.dp.toPx(), join = StrokeJoin.Round))
        drawPath(curvePath, strokeColor, style = Stroke(width = 2.0.dp.toPx(), join = StrokeJoin.Round))
    }

    if (!isParametricView) {
        displayedPoints.forEachIndexed { index, p ->
            val isSelected = activeSelected == index
            val center = pt(p)
            val radius = (if (isSelected) 5.5.dp else 3.8.dp).toPx()
            drawCircle(if (isSelected) TONE_CURVE_ACCENT_YELLOW else strokeColor, radius, center)
            drawCircle(Color.Black.copy(alpha = 0.85f), radius, center, style = Stroke(width = 1.2.dp.toPx()))
        }
        if (hoverX != null && hoverX.isFinite()) {
            val clampedX = hoverX.coerceIn(0.0, 1.0)
            val hy = ToneCurveSampling.interpolateSampledY(samples, clampedX)
            val hoverCenter = pt(ToneCurvePoint(clampedX, hy))
            val overlapLimit = 8.dp.toPx()
            val overlapsExisting = displayedPoints.any { hypot(pt(it).x - hoverCenter.x, pt(it).y - hoverCenter.y) <= overlapLimit }
            if (!overlapsExisting) {
                drawCircle(Color.Black.copy(alpha = 0.85f), 4.dp.toPx(), hoverCenter, style = Stroke(width = 2.6.dp.toPx()))
                drawCircle(strokeColor, 4.dp.toPx(), hoverCenter, style = Stroke(width = 1.5.dp.toPx()))
            }
        }
    } else {
        ToneCurveParametricSplit.entries.forEach { split ->
            val sx = plotRect.left + value.parametric.valueFor(split).toFloat() * plotRect.width
            val isSelected = selectedSplit == split
            val tri = Path().apply {
                moveTo(sx, plotRect.bottom - 3.5.dp.toPx())
                lineTo(sx - 5.2.dp.toPx(), plotRect.bottom + 4.8.dp.toPx())
                lineTo(sx + 5.2.dp.toPx(), plotRect.bottom + 4.8.dp.toPx())
                close()
            }
            drawPath(tri, if (isSelected) TONE_CURVE_ACCENT_YELLOW else Color(0xFFD6D6D6))
            drawPath(tri, Color.Black.copy(alpha = 0.85f), style = Stroke(width = 1.dp.toPx()))
        }
    }
}
