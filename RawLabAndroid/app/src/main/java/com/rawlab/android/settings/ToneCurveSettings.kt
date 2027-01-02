package com.rawlab.android.settings

import com.rawlab.android.adjustments.AdjustmentFieldSpec
import org.json.JSONArray
import org.json.JSONObject
import java.math.BigDecimal
import java.math.RoundingMode
import java.text.DecimalFormatSymbols
import java.util.Locale
import kotlin.math.abs
import kotlin.math.floor
import kotlin.math.pow

enum class ToneCurveMode(val id: String, val nativeValue: Int) { LEGACY("legacy", 0), CUSTOM("custom", 1) }
data class ToneCurvePoint(val x: Double, val y: Double)

class ToneCurveShape(val mode: ToneCurveMode = ToneCurveMode.LEGACY, points: List<ToneCurvePoint> = emptyList()) {
    val points: List<ToneCurvePoint> = java.util.Collections.unmodifiableList(points.map { ToneCurvePoint(it.x.canonicalZero(), it.y.canonicalZero()) })
    init {
        val sub = AdjustmentFieldSpec.SubFields.LightCurve
        val validX = sub.endpointsXUnpinned || (this.points.size >= 2 && this.points.first().x == 0.0 && this.points.last().x == 1.0)
        val validY = sub.endpointsYUnpinned || (this.points.size >= 2 && this.points.first().y == 0.0 && this.points.last().y == 1.0)
        require(if (mode == ToneCurveMode.LEGACY) this.points.isEmpty() else
            this.points.size in 2..33 && validX && validY &&
                this.points.all { it.x.isFinite() && it.y.isFinite() && it.x in 0.0..1.0 && it.y in 0.0..1.0 } &&
                this.points.zipWithNext().all { (a, b) -> a.x < b.x && a.y <= b.y })
    }
    val isDefault get() = mode == ToneCurveMode.LEGACY
    val hasUnpinnedEndpoints get() = mode == ToneCurveMode.CUSTOM && points.size >= 2 &&
        (points.first().x != 0.0 || points.first().y != 0.0 || points.last().x != 1.0 || points.last().y != 1.0)
    val hasFreeEndpointX get() = mode == ToneCurveMode.CUSTOM && points.size >= 2 &&
        (points.first().x != 0.0 || points.last().x != 1.0)
    val isIdentity get() = isDefault || (!hasUnpinnedEndpoints && points.all { it.x == it.y })
    val progress get() = if (mode != ToneCurveMode.CUSTOM || points.isEmpty()) 0.0 else
        maxOf(points.maxOf { kotlin.math.abs(it.y - it.x) }, points.first().y, 1.0 - points.last().y)
    fun scaled(strength: Float): ToneCurveShape = scaled(strength.toDouble())
    fun scaled(strength: Double): ToneCurveShape {
        if (mode != ToneCurveMode.CUSTOM || strength == 1.0) return this
        if (strength == 0.0) return identity
        val scaledPoints = points.toMutableList()
        val last = scaledPoints.lastIndex
        if (scaledPoints.size == 2) {
            val rawX0 = (points[0].x * strength).coerceIn(0.0, 1.0)
            val rawX1 = (1.0 + (points[1].x - 1.0) * strength).coerceIn(0.0, 1.0)
            if (rawX0 < rawX1) {
                scaledPoints[0] = ToneCurvePoint(rawX0, points[0].y)
                scaledPoints[1] = ToneCurvePoint(rawX1, points[1].y)
            } else if (rawX1 <= 0.0) {
                scaledPoints[0] = ToneCurvePoint(0.0, points[0].y)
                scaledPoints[1] = ToneCurvePoint(Math.nextUp(0.0), points[1].y)
            } else if (rawX0 >= 1.0) {
                scaledPoints[0] = ToneCurvePoint(Math.nextDown(1.0), points[0].y)
                scaledPoints[1] = ToneCurvePoint(1.0, points[1].y)
            } else {
                val mid = points[0].x / (points[0].x + (1.0 - points[1].x))
                scaledPoints[0] = ToneCurvePoint(Math.nextDown(mid), points[0].y)
                scaledPoints[1] = ToneCurvePoint(Math.nextUp(mid), points[1].y)
            }
        } else {
            val x0 = (points[0].x * strength).coerceIn(0.0, Math.nextDown(points[1].x))
            val x1 = (1.0 + (points[last].x - 1.0) * strength).coerceIn(Math.nextUp(points[last - 1].x), 1.0)
            scaledPoints[0] = ToneCurvePoint(x0, points[0].y)
            scaledPoints[last] = ToneCurvePoint(x1, points[last].y)
        }
        var previous = 0.0
        for (i in scaledPoints.indices) {
            val point = points[i]
            val rawY = when (i) {
                0 -> point.y * strength
                last -> 1.0 + (point.y - 1.0) * strength
                else -> point.x + (point.y - point.x) * strength
            }
            val y = rawY.coerceIn(previous, 1.0)
            previous = y
            scaledPoints[i] = ToneCurvePoint(scaledPoints[i].x, y)
        }
        return ToneCurveShape(mode, scaledPoints)
    }
    fun packed() = points.flatMap { listOf(it.x, it.y) }.toDoubleArray()
    fun isInterior(index: Int) = mode == ToneCurveMode.CUSTOM && index > 0 && index + 1 < points.size
    fun isEndpoint(index: Int) = mode == ToneCurveMode.CUSTOM && points.size >= 2 && (index == 0 || index == points.lastIndex)
    fun canMoveX(index: Int) = mode == ToneCurveMode.CUSTOM && index in points.indices &&
        (AdjustmentFieldSpec.SubFields.LightCurve.endpointsXUnpinned || isInterior(index))
    fun canMoveY(index: Int) = mode == ToneCurveMode.CUSTOM && index in points.indices
    fun inserting(x: Double, y: Double): ToneCurveShape {
        if (mode != ToneCurveMode.CUSTOM || points.size >= 33 || !x.isFinite() || !y.isFinite() ||
            x < 0.0 || x > 1.0 || points.any { it.x == x }) return this
        val next = points.indexOfFirst { it.x > x }.let { if (it < 0) points.size else it }
        val minY = if (next > 0) points[next - 1].y else 0.0
        val maxY = if (next < points.size) points[next].y else 1.0
        return ToneCurveShape(mode, points.toMutableList().also {
            it.add(next, ToneCurvePoint(x, y.coerceIn(minY, maxY)))
        })
    }
    fun moving(index: Int, x: Double, y: Double): ToneCurveShape {
        if (!canMoveY(index) || !x.isFinite() || !y.isFinite()) return this
        val allowX = AdjustmentFieldSpec.SubFields.LightCurve.endpointsXUnpinned
        if (index == 0) {
            val highX = if (points.size > 1) Math.nextDown(points[1].x) else 1.0
            val maxY = if (points.size > 1) points[1].y else 1.0
            return ToneCurveShape(mode, points.toMutableList().also {
                it[0] = ToneCurvePoint(if (allowX) x.coerceIn(0.0, highX) else 0.0, y.coerceIn(0.0, maxY))
            })
        }
        if (index == points.lastIndex) {
            val lowX = if (points.size > 1) Math.nextUp(points[index - 1].x) else 0.0
            val minY = if (points.size > 1) points[index - 1].y else 0.0
            return ToneCurveShape(mode, points.toMutableList().also {
                it[index] = ToneCurvePoint(if (allowX) x.coerceIn(lowX, 1.0) else 1.0, y.coerceIn(minY, 1.0))
            })
        }
        val low = Math.nextUp(points[index - 1].x); val high = Math.nextDown(points[index + 1].x)
        if (low > high) return this
        return ToneCurveShape(mode, points.toMutableList().also {
            it[index] = ToneCurvePoint(x.coerceIn(low, high), y.coerceIn(points[index - 1].y, points[index + 1].y))
        })
    }
    fun removing(index: Int) = if (!isInterior(index)) this else
        ToneCurveShape(mode, points.toMutableList().also { it.removeAt(index) })
    fun json(): JSONObject = JSONObject().put("mode", mode.id).put("points", JSONArray().also { array ->
        points.forEach { array.put(JSONArray(listOf(it.x, it.y))) }
    })
    override fun equals(other: Any?) = other is ToneCurveShape && mode == other.mode && points == other.points
    override fun hashCode() = 31 * mode.hashCode() + points.hashCode()
    companion object {
        val identity = ToneCurveShape(ToneCurveMode.CUSTOM, listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(1.0, 1.0)))

        /** 将旧 S 曲线百分比（-100..100）换算成 5 个控制点（首次编辑时延迟落盘，不加额外拟合点）。 */
        fun fromLegacySCurve(percent: Double, isHdr: Boolean = false): ToneCurveShape {
            if (!percent.isFinite() || abs(percent) <= 1e-6) return identity
            if (isHdr) {
                val clamped = percent.coerceIn(-100.0, 100.0)
                val offset = clamped / 1600.0
                return ToneCurveShape(
                    ToneCurveMode.CUSTOM,
                    listOf(
                        ToneCurvePoint(0.0, 0.0),
                        ToneCurvePoint(0.25, (0.25 - offset).coerceIn(0.0, 1.0)),
                        ToneCurvePoint(0.5, 0.5),
                        ToneCurvePoint(0.75, (0.75 + offset).coerceIn(0.0, 1.0)),
                        ToneCurvePoint(1.0, 1.0),
                    ),
                )
            }
            val t = (percent / 100.0).coerceIn(-1.0, 1.0)
            val cs = (if (t >= 0.0) 1.0 else -1.0) * abs(t).pow(1.2)
            val lift = cs * 0.2
            val mid = cs * 0.05
            val p1 = (0.25 - lift).coerceIn(0.0, 1.0)
            val p2 = (0.5 + mid).coerceIn(0.0, 1.0).coerceIn(p1, 1.0)
            val p3 = (0.75 + lift).coerceIn(0.0, 1.0).coerceIn(p2, 1.0)
            return ToneCurveShape(
                ToneCurveMode.CUSTOM,
                listOf(
                    ToneCurvePoint(0.0, 0.0),
                    ToneCurvePoint(0.25, p1),
                    ToneCurvePoint(0.5, p2),
                    ToneCurvePoint(0.75, p3),
                    ToneCurvePoint(1.0, 1.0),
                ),
            )
        }

        /** 未换算前在画布上显示 SDR 旧 S 曲线形状（与核心 4 段折线一致，不改写编辑数据）。 */
        fun evaluateSdrLegacySCurve(x: Double, percent: Double): Double {
            val v = x.coerceIn(0.0, 1.0)
            if (!percent.isFinite() || abs(percent) <= 1e-6) return v
            val t = (percent / 100.0).coerceIn(-1.0, 1.0).toFloat()
            val sign = if (t >= 0f) 1f else -1f
            val cs = sign * abs(t).toDouble().pow(1.2).toFloat()
            val p1 = (0.25f - cs * 0.2f).coerceIn(0f, 1f).toDouble()
            val p2 = (0.50f + cs * 0.05f).coerceIn(0f, 1f).toDouble()
            val p3 = (0.75f + cs * 0.2f).coerceIn(0f, 1f).toDouble()
            return when {
                v <= 0.25 -> p1 * (v / 0.25)
                v <= 0.50 -> p1 + (p2 - p1) * ((v - 0.25) / 0.25)
                v <= 0.75 -> p2 + (p3 - p2) * ((v - 0.50) / 0.25)
                else -> p3 + (1.0 - p3) * ((v - 0.75) / 0.25)
            }
        }

        fun decode(json: JSONObject): ToneCurveShape {
            require(json.keys().asSequence().toSet() == setOf("mode", "points"))
            val mode = ToneCurveMode.entries.single { it.id == json.get("mode") }
            val points = json.getJSONArray("points")
            require(points.length() <= 33)
            return ToneCurveShape(mode, (0 until points.length()).map { index ->
                val point = points.getJSONArray(index)
                require(point.length() == 2 && point.get(0) is Number && point.get(1) is Number)
                ToneCurvePoint((point.get(0) as Number).toDouble(), (point.get(1) as Number).toDouble())
            })
        }
    }
}

enum class ToneCurveChannel { RGB, RED, GREEN, BLUE }

/** 白色点曲线预设（对齐 Lightroom 的线性 / 中对比度 / 强对比度 / 自定义）。 */
enum class ToneCurvePointPreset {
    LINEAR,
    MEDIUM_CONTRAST,
    STRONG_CONTRAST,
    CUSTOM;

    val shape: ToneCurveShape?
        get() = when (this) {
            LINEAR -> ToneCurveShape()
            MEDIUM_CONTRAST -> mediumContrastShape
            STRONG_CONTRAST -> strongContrastShape
            CUSTOM -> null
        }

    companion object {
        val selectableEntries = listOf(LINEAR, MEDIUM_CONTRAST, STRONG_CONTRAST)

        val mediumContrastShape = ToneCurveShape(
            ToneCurveMode.CUSTOM,
            listOf(
                ToneCurvePoint(0.0 / 255.0, 0.0 / 255.0),
                ToneCurvePoint(32.0 / 255.0, 22.0 / 255.0),
                ToneCurvePoint(64.0 / 255.0, 56.0 / 255.0),
                ToneCurvePoint(128.0 / 255.0, 128.0 / 255.0),
                ToneCurvePoint(192.0 / 255.0, 196.0 / 255.0),
                ToneCurvePoint(255.0 / 255.0, 255.0 / 255.0),
            ),
        )

        val strongContrastShape = ToneCurveShape(
            ToneCurveMode.CUSTOM,
            listOf(
                ToneCurvePoint(0.0 / 255.0, 0.0 / 255.0),
                ToneCurvePoint(32.0 / 255.0, 16.0 / 255.0),
                ToneCurvePoint(64.0 / 255.0, 50.0 / 255.0),
                ToneCurvePoint(128.0 / 255.0, 128.0 / 255.0),
                ToneCurvePoint(192.0 / 255.0, 202.0 / 255.0),
                ToneCurvePoint(255.0 / 255.0, 255.0 / 255.0),
            ),
        )

        fun detect(shape: ToneCurveShape, legacyPercent: Double = 0.0): ToneCurvePointPreset {
            if (shape.mode == ToneCurveMode.LEGACY) {
                return if (abs(legacyPercent) <= 1e-6) LINEAR else CUSTOM
            }
            if (shape.points.size == 2 && shape.isIdentity) return LINEAR
            if (pointsMatch(shape.points, mediumContrastShape.points)) return MEDIUM_CONTRAST
            if (pointsMatch(shape.points, strongContrastShape.points)) return STRONG_CONTRAST
            return CUSTOM
        }

        private fun pointsMatch(a: List<ToneCurvePoint>, b: List<ToneCurvePoint>, tolerance: Double = 1e-6): Boolean =
            a.size == b.size && a.indices.all { i ->
                abs(a[i].x - b[i].x) <= tolerance && abs(a[i].y - b[i].y) <= tolerance
            }
    }
}

enum class ToneCurveParametricBand(val nominalAmplitude: Double) {
    SHADOWS(0.12),
    DARKS(0.15),
    LIGHTS(0.15),
    HIGHLIGHTS(0.12),
}

enum class ToneCurveParametricSplit {
    SHADOW,
    MIDTONE,
    HIGHLIGHT;

    val defaultValue: Double
        get() {
            val sub = AdjustmentFieldSpec.SubFields.LightCurveParametric
            return when (this) {
                SHADOW -> sub.splitShadowDefault
                MIDTONE -> sub.splitMidtoneDefault
                HIGHLIGHT -> sub.splitHighlightDefault
            }
        }
}
data class ToneCurveChannels(
    val red: ToneCurveShape = ToneCurveShape(),
    val green: ToneCurveShape = ToneCurveShape(),
    val blue: ToneCurveShape = ToneCurveShape()
) {
    val isDefault get() = red.isDefault && green.isDefault && blue.isDefault
    val isIdentity get() = red.isIdentity && green.isIdentity && blue.isIdentity
    val hasUnpinnedEndpoints get() = red.hasUnpinnedEndpoints || green.hasUnpinnedEndpoints || blue.hasUnpinnedEndpoints
    val hasFreeEndpointX get() = red.hasFreeEndpointX || green.hasFreeEndpointX || blue.hasFreeEndpointX
    val progress get() = maxOf(red.progress, green.progress, blue.progress)
    fun scaled(strength: Double) = ToneCurveChannels(red.scaled(strength), green.scaled(strength), blue.scaled(strength))
    fun json() = JSONObject().put("red", red.json()).put("green", green.json()).put("blue", blue.json())
    companion object {
        fun decode(json: JSONObject): ToneCurveChannels {
            require(json.keys().asSequence().all { it in setOf("red", "green", "blue") })
            fun shape(key: String) = if (json.has(key)) ToneCurveShape.decode(json.getJSONObject(key)) else ToneCurveShape()
            return ToneCurveChannels(shape("red"), shape("green"), shape("blue"))
        }
    }
}

data class ToneCurveParametric(
    val highlights: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault,
    val lights: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault,
    val darks: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault,
    val shadows: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault,
    val splitShadow: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitShadowDefault,
    val splitMidtone: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitMidtoneDefault,
    val splitHighlight: Double = AdjustmentFieldSpec.SubFields.LightCurveParametric.splitHighlightDefault,
) {
    init {
        val sub = AdjustmentFieldSpec.SubFields.LightCurveParametric
        require(listOf(highlights, lights, darks, shadows).all { it.isFinite() && it in sub.bandMin..sub.bandMax })
        require(splitShadow.isFinite() && splitShadow in sub.splitShadowMin..sub.splitShadowMax)
        require(splitMidtone.isFinite() && splitMidtone in sub.splitMidtoneMin..sub.splitMidtoneMax)
        require(splitHighlight.isFinite() && splitHighlight in sub.splitHighlightMin..sub.splitHighlightMax)
        require(splitShadow + sub.splitMinGap <= splitMidtone + 1e-12 && splitMidtone + sub.splitMinGap <= splitHighlight + 1e-12)
    }

    val isDefault get() =
        highlights == AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault &&
        lights == AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault &&
        darks == AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault &&
        shadows == AdjustmentFieldSpec.SubFields.LightCurveParametric.bandDefault &&
        splitShadow == AdjustmentFieldSpec.SubFields.LightCurveParametric.splitShadowDefault &&
        splitMidtone == AdjustmentFieldSpec.SubFields.LightCurveParametric.splitMidtoneDefault &&
        splitHighlight == AdjustmentFieldSpec.SubFields.LightCurveParametric.splitHighlightDefault

    val isIdentity get() = highlights == 0.0 && lights == 0.0 && darks == 0.0 && shadows == 0.0
    val areSplitsDefault: Boolean
        get() {
            val sub = AdjustmentFieldSpec.SubFields.LightCurveParametric
            return splitShadow == sub.splitShadowDefault &&
                splitMidtone == sub.splitMidtoneDefault &&
                splitHighlight == sub.splitHighlightDefault
        }
    val progress get() = maxOf(abs(highlights), abs(lights), abs(darks), abs(shadows)) / 100.0

    fun bandAt(x: Double): ToneCurveParametricBand = when {
        x < splitShadow -> ToneCurveParametricBand.SHADOWS
        x < splitMidtone -> ToneCurveParametricBand.DARKS
        x < splitHighlight -> ToneCurveParametricBand.LIGHTS
        else -> ToneCurveParametricBand.HIGHLIGHTS
    }

    fun bandInterval(band: ToneCurveParametricBand): ClosedFloatingPointRange<Double> = when (band) {
        ToneCurveParametricBand.SHADOWS -> 0.0..splitShadow
        ToneCurveParametricBand.DARKS -> splitShadow..splitMidtone
        ToneCurveParametricBand.LIGHTS -> splitMidtone..splitHighlight
        ToneCurveParametricBand.HIGHLIGHTS -> splitHighlight..1.0
    }

    fun valueFor(band: ToneCurveParametricBand): Double = when (band) {
        ToneCurveParametricBand.SHADOWS -> shadows
        ToneCurveParametricBand.DARKS -> darks
        ToneCurveParametricBand.LIGHTS -> lights
        ToneCurveParametricBand.HIGHLIGHTS -> highlights
    }

    fun settingBand(band: ToneCurveParametricBand, value: Double): ToneCurveParametric {
        if (!value.isFinite()) return this
        val sub = AdjustmentFieldSpec.SubFields.LightCurveParametric
        val clamped = value.coerceIn(sub.bandMin, sub.bandMax).canonicalZero()
        return when (band) {
            ToneCurveParametricBand.SHADOWS -> copy(shadows = clamped)
            ToneCurveParametricBand.DARKS -> copy(darks = clamped)
            ToneCurveParametricBand.LIGHTS -> copy(lights = clamped)
            ToneCurveParametricBand.HIGHLIGHTS -> copy(highlights = clamped)
        }
    }

    fun valueFor(split: ToneCurveParametricSplit): Double = when (split) {
        ToneCurveParametricSplit.SHADOW -> splitShadow
        ToneCurveParametricSplit.MIDTONE -> splitMidtone
        ToneCurveParametricSplit.HIGHLIGHT -> splitHighlight
    }

    fun allowedRange(split: ToneCurveParametricSplit): ClosedFloatingPointRange<Double> {
        val sub = AdjustmentFieldSpec.SubFields.LightCurveParametric
        val gap = sub.splitMinGap
        return when (split) {
            ToneCurveParametricSplit.SHADOW -> {
                val high = maxOf(sub.splitShadowMin, minOf(sub.splitShadowMax, splitMidtone - gap))
                sub.splitShadowMin..high
            }
            ToneCurveParametricSplit.MIDTONE -> {
                val low = minOf(sub.splitMidtoneMax, maxOf(sub.splitMidtoneMin, splitShadow + gap))
                val high = maxOf(low, minOf(sub.splitMidtoneMax, splitHighlight - gap))
                low..high
            }
            ToneCurveParametricSplit.HIGHLIGHT -> {
                val low = minOf(sub.splitHighlightMax, maxOf(sub.splitHighlightMin, splitMidtone + gap))
                low..sub.splitHighlightMax
            }
        }
    }

    fun settingSplit(split: ToneCurveParametricSplit, value: Double): ToneCurveParametric {
        if (!value.isFinite()) return this
        val range = allowedRange(split)
        val clamped = value.coerceIn(range.start, range.endInclusive).canonicalZero()
        return runCatching {
            when (split) {
                ToneCurveParametricSplit.SHADOW -> copy(splitShadow = clamped)
                ToneCurveParametricSplit.MIDTONE -> copy(splitMidtone = clamped)
                ToneCurveParametricSplit.HIGHLIGHT -> copy(splitHighlight = clamped)
            }
        }.getOrDefault(this)
    }

    fun resettingSplit(split: ToneCurveParametricSplit): ToneCurveParametric =
        settingSplit(split, split.defaultValue)

    fun resettingBands(): ToneCurveParametric = copy(
        highlights = 0.0,
        lights = 0.0,
        darks = 0.0,
        shadows = 0.0,
    )

    fun resettingSplits(): ToneCurveParametric = ToneCurveParametric(
        highlights = highlights,
        lights = lights,
        darks = darks,
        shadows = shadows,
    )

    fun scaled(strength: Double): ToneCurveParametric {
        if (strength == 1.0) return this
        val sub = AdjustmentFieldSpec.SubFields.LightCurveParametric
        return copy(
            highlights = (highlights * strength).coerceIn(sub.bandMin, sub.bandMax).canonicalZero(),
            lights = (lights * strength).coerceIn(sub.bandMin, sub.bandMax).canonicalZero(),
            darks = (darks * strength).coerceIn(sub.bandMin, sub.bandMax).canonicalZero(),
            shadows = (shadows * strength).coerceIn(sub.bandMin, sub.bandMax).canonicalZero(),
        )
    }

    fun json(): JSONObject = JSONObject()
        .put("highlights", highlights.canonicalZero())
        .put("lights", lights.canonicalZero())
        .put("darks", darks.canonicalZero())
        .put("shadows", shadows.canonicalZero())
        .put("split_shadow", splitShadow)
        .put("split_midtone", splitMidtone)
        .put("split_highlight", splitHighlight)

    companion object {
        private val allowedKeys = setOf(
            "highlights", "lights", "darks", "shadows",
            "split_shadow", "split_midtone", "split_highlight",
        )

        fun decode(json: JSONObject): ToneCurveParametric {
            val keys = json.keys().asSequence().toSet()
            require(keys == allowedKeys) { "Invalid parametric curve fields" }
            fun number(key: String): Double {
                val value = json.get(key)
                require(value is Number)
                return value.toDouble().canonicalZero()
            }
            return ToneCurveParametric(
                highlights = number("highlights"),
                lights = number("lights"),
                darks = number("darks"),
                shadows = number("shadows"),
                splitShadow = number("split_shadow"),
                splitMidtone = number("split_midtone"),
                splitHighlight = number("split_highlight"),
            )
        }
    }
}

class ToneCurveSettings(
    val mode: ToneCurveMode = ToneCurveMode.LEGACY,
    points: List<ToneCurvePoint> = emptyList(),
    val channels: ToneCurveChannels = ToneCurveChannels(),
    val applyToLuminosity: Boolean = false,
    val parametric: ToneCurveParametric = ToneCurveParametric(),
) {
    val master = ToneCurveShape(mode, points)
    val points get() = master.points
    val isDefault get() = master.isDefault && channels.isDefault && !applyToLuminosity && parametric.isDefault
    val isIdentity get() = master.isIdentity && channels.isIdentity && parametric.isIdentity
    val hasChannelCurves get() = !channels.isDefault
    val hasV2Extensions get() = applyToLuminosity || !parametric.isDefault || master.hasUnpinnedEndpoints || channels.hasUnpinnedEndpoints
    val hasFreeEndpointX get() = master.hasFreeEndpointX || channels.hasFreeEndpointX
    val progress get() = maxOf(master.progress, channels.progress, parametric.progress)
    fun shape(channel: ToneCurveChannel) = when (channel) {
        ToneCurveChannel.RGB -> master; ToneCurveChannel.RED -> channels.red
        ToneCurveChannel.GREEN -> channels.green; ToneCurveChannel.BLUE -> channels.blue
    }
    fun replacing(channel: ToneCurveChannel, shape: ToneCurveShape): ToneCurveSettings = when (channel) {
        ToneCurveChannel.RGB -> ToneCurveSettings(shape.mode, shape.points, channels, applyToLuminosity, parametric)
        ToneCurveChannel.RED -> ToneCurveSettings(mode, points, channels.copy(red = shape), applyToLuminosity, parametric)
        ToneCurveChannel.GREEN -> ToneCurveSettings(mode, points, channels.copy(green = shape), applyToLuminosity, parametric)
        ToneCurveChannel.BLUE -> ToneCurveSettings(mode, points, channels.copy(blue = shape), applyToLuminosity, parametric)
    }
    fun scaled(strength: Float) = scaled(strength.toDouble())
    fun scaled(strength: Double): ToneCurveSettings {
        val next = master.scaled(strength)
        return ToneCurveSettings(next.mode, next.points, channels.scaled(strength), applyToLuminosity, parametric.scaled(strength))
    }
    fun packed() = master.packed()
    fun isInterior(index: Int) = master.isInterior(index)
    fun isEndpoint(index: Int) = master.isEndpoint(index)
    fun canMoveX(index: Int) = master.canMoveX(index)
    fun canMoveY(index: Int) = master.canMoveY(index)
    fun inserting(x: Double, y: Double) = replacing(ToneCurveChannel.RGB, master.inserting(x, y))
    fun moving(index: Int, x: Double, y: Double) = replacing(ToneCurveChannel.RGB, master.moving(index, x, y))
    fun removing(index: Int) = replacing(ToneCurveChannel.RGB, master.removing(index))
    fun json(): JSONObject = master.json().also {
        if (hasChannelCurves) it.put("channels", channels.json())
        if (applyToLuminosity) it.put("apply_to_luminosity", true)
        if (!parametric.isDefault) it.put("parametric", parametric.json())
    }
    override fun equals(other: Any?) = other is ToneCurveSettings &&
        master == other.master && channels == other.channels &&
        applyToLuminosity == other.applyToLuminosity && parametric == other.parametric
    override fun hashCode(): Int {
        var result = master.hashCode()
        result = 31 * result + channels.hashCode()
        result = 31 * result + applyToLuminosity.hashCode()
        result = 31 * result + parametric.hashCode()
        return result
    }
    companion object {
        val identity = ToneCurveSettings(ToneCurveMode.CUSTOM, ToneCurveShape.identity.points)
        const val HDR_MIN_EV = -8.0
        const val HDR_MAX_EV = 8.0
        const val HDR_SPAN_EV = 16.0

        fun decode(json: JSONObject): ToneCurveSettings {
            val keys = json.keys().asSequence().toSet()
            val allowed = setOf("mode", "points", "channels", "apply_to_luminosity", "parametric")
            require(keys.containsAll(setOf("mode", "points")) && keys.all { it in allowed })
            val master = ToneCurveShape.decode(JSONObject().put("mode", json.get("mode")).put("points", json.get("points")))
            val applyToLuminosity = if (json.has("apply_to_luminosity")) {
                val v = json.get("apply_to_luminosity")
                require(v is Boolean)
                v
            } else false
            val parametric = if (json.has("parametric")) {
                ToneCurveParametric.decode(json.getJSONObject("parametric"))
            } else ToneCurveParametric()
            return ToneCurveSettings(
                master.mode, master.points,
                if (json.has("channels")) ToneCurveChannels.decode(json.getJSONObject("channels")) else ToneCurveChannels(),
                applyToLuminosity, parametric,
            )
        }
    }
}

/** 曲线面板 0–255 / HDR EV / 参数曲线百分比与带符号整数读数换算（无界面纯函数）。 */
object ToneCurveCoordinates {
    fun sdrByteFromNorm(norm: Double): Int =
        floor(norm.coerceIn(0.0, 1.0) * 255.0 + 0.5).toInt()

    fun normFromSdrByte(byteValue: Double): Double =
        (byteValue / 255.0).coerceIn(0.0, 1.0)

    fun hdrEvFromNorm(norm: Double): Double =
        ToneCurveSettings.HDR_MIN_EV + norm.coerceIn(0.0, 1.0) * ToneCurveSettings.HDR_SPAN_EV

    fun normFromHdrEv(ev: Double): Double =
        ((ev - ToneCurveSettings.HDR_MIN_EV) / ToneCurveSettings.HDR_SPAN_EV).coerceIn(0.0, 1.0)

    fun formatHdrEv(norm: Double, signedPositive: Boolean = false, locale: Locale = Locale.US): String {
        val ev = hdrEvFromNorm(norm)
        val clean = if (abs(ev) < 0.005) 0.0 else ev
        val rounded = BigDecimal.valueOf(clean).setScale(2, RoundingMode.HALF_UP)
        val normalized = if (rounded.compareTo(BigDecimal.ZERO) == 0) BigDecimal.ZERO.setScale(2) else rounded
        val sign = if (signedPositive && normalized.signum() > 0) "+" else ""
        val text = normalized.toPlainString().replace('.', DecimalFormatSymbols.getInstance(locale).decimalSeparator)
        return sign + text
    }

    fun formatHdrEvWithUnit(norm: Double, signedPositive: Boolean = true, locale: Locale = Locale.US): String =
        "${formatHdrEv(norm, signedPositive = signedPositive, locale = locale)} EV"

    fun formatParametricBandValue(value: Double): String {
        if (!value.isFinite()) return "0"
        val rounded = if (value >= 0.0) floor(value + 0.5).toInt() else -floor(-value + 0.5).toInt()
        return if (rounded > 0) "+$rounded" else rounded.toString()
    }

    fun formatParametricSplitPercent(split: Double): String {
        val pct = floor(split.coerceIn(0.0, 1.0) * 100.0 + 0.5).toInt()
        return "$pct%"
    }
}
