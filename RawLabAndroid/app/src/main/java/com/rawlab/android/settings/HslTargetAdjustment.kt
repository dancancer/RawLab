package com.rawlab.android.settings

import kotlin.math.abs
import kotlin.math.log2

data class HslTargetRevision(val source: Long, val request: Long)
enum class HslTargetAvailability { AVAILABLE, NEAR_GRAY, OUTSIDE, STALE, NONFINITE, FAILED }

class HslTargetSample(val revision: HslTargetRevision, val availability: HslTargetAvailability,
    rgb: List<Float>, weights: List<Float>, val preview: Boolean) {
    val rgb = rgb.toList()
    val weights = weights.toList()
    val usable get() = availability == HslTargetAvailability.AVAILABLE && rgb.size == 3 && rgb.all(Float::isFinite) &&
        weights.size == 8 && weights.all { it.isFinite() && it in 0f..1f } && abs(weights.sum()-1) < .00001f
    val channels get() = if (usable) weights.indices.filter { weights[it] > 0 } else emptyList()
    companion object {
        fun unavailable(revision: HslTargetRevision, reason: HslTargetAvailability) = HslTargetSample(revision, reason, emptyList(), emptyList(), true)
    }
}

class HslTargetDrag(val before: HslSettings, val axis: Int, val sample: HslTargetSample) {
    init { require(axis in 0..2 && sample.usable) }
    fun value(delta: Float): HslSettings {
        if (!delta.isFinite()) return before
        return sample.channels.fold(before) { next, channel ->
            next.withValue(axis, channel, (before.value(axis, channel)+delta*sample.weights[channel]).coerceIn(-100f, 100f))
        }
    }
}

class HslTargetInteraction {
    private data class Pending(val token: Long, val before: HslSettings, val axis: Int, val revision: HslTargetRevision,
        var delta: Float = 0f, var released: Boolean = false, var drag: HslTargetDrag? = null)
    private var generation = 0L
    private var pending: Pending? = null
    var selection: HslTargetSample? = null
        private set
    val dragging get() = pending?.released == false
    val waiting get() = pending != null && pending?.drag == null
    fun matches(token: Long) = pending?.token == token
    fun begin(before: HslSettings, axis: Int, revision: HslTargetRevision): Long {
        require(axis in 0..2)
        generation++; selection = null; pending = Pending(generation, before, axis, revision)
        return generation
    }
    fun move(delta: Float): HslSettings? {
        val active = pending ?: return null
        if (!delta.isFinite() || active.released) return null
        active.delta = delta
        return active.drag?.value(delta)
    }
    fun accumulateReleased(delta: Float) {
        val active = pending ?: return
        if (active.released && active.drag == null && delta.isFinite() && (active.delta+delta).isFinite()) active.delta += delta
    }
    fun accept(sample: HslTargetSample, token: Long, current: HslTargetRevision?): HslSettings? {
        val active = pending?.takeIf { it.token == token } ?: return null
        if (active.revision != current || sample.revision != active.revision) { pending = null; selection = null; return null }
        selection = sample
        if (!sample.usable) { pending = null; return null }
        val drag = HslTargetDrag(active.before, active.axis, sample)
        active.drag = drag
        if (active.released) pending = null
        return drag.value(active.delta)
    }
    fun end() { if (pending?.drag != null) pending = null else pending?.released = true }
    fun cancel(): HslSettings? {
        val before = pending?.takeIf { it.drag != null }?.before
        pending = null; selection = null; return before
    }
}

data class HslTargetState(
    val enabled: Boolean = false,
    val axis: Int = 0,
    val x: Float? = null,
    val y: Float? = null,
    val sample: HslTargetSample? = null,
    val waiting: Boolean = false,
    val notice: HslTargetAvailability? = null,
    val curveMode: Boolean = false,
    val curveChannel: ToneCurveChannel = ToneCurveChannel.RGB,
    val curveParametric: Boolean = false,
    val curveSelectedPoint: Int? = null,
    val curveParametricBand: ToneCurveParametricBand? = null,
)

class CurveTargetDrag private constructor(
    val before: ToneCurveSettings,
    val channel: ToneCurveChannel,
    val isParametric: Boolean,
    val convertedFromLegacy: Boolean,
    val insertedNewPoint: Boolean,
    val initial: ToneCurveSettings,
    val pointIndex: Int,
    val parametricBand: ToneCurveParametricBand?,
    val sample: HslTargetSample,
) {
    fun clearsLegacy(delta: Float): Boolean =
        convertedFromLegacy && (insertedNewPoint || (delta.isFinite() && abs(delta.toDouble()) > 1e-12))

    fun value(delta: Float, keepConvertedLegacy: Boolean = false): ToneCurveSettings {
        if (!delta.isFinite()) return if (keepConvertedLegacy && convertedFromLegacy) initial else before
        if (isParametric && parametricBand != null) {
            val base = initial.parametric.valueFor(parametricBand)
            val nextParam = initial.parametric.settingBand(parametricBand, base + delta.toDouble() * 0.5)
            return ToneCurveSettings(
                initial.mode,
                initial.points,
                initial.channels,
                initial.applyToLuminosity,
                nextParam,
            )
        }
        if (convertedFromLegacy && !insertedNewPoint && !keepConvertedLegacy && abs(delta.toDouble()) <= 1e-12) {
            return before
        }
        val shape = initial.shape(channel)
        if (pointIndex !in shape.points.indices) return before
        val p = shape.points[pointIndex]
        return initial.replacing(channel, shape.moving(pointIndex, p.x, p.y + delta / 200.0))
    }

    companion object {
        fun targetValue(sample: HslTargetSample, channel: ToneCurveChannel, isHdr: Boolean = false): Double? {
            if ((sample.availability != HslTargetAvailability.AVAILABLE && sample.availability != HslTargetAvailability.NEAR_GRAY) ||
                sample.rgb.size != 3 || !sample.rgb.all(Float::isFinite)) {
                return null
            }
            val raw = when (channel) {
                ToneCurveChannel.RGB -> 0.2126 * sample.rgb[0] + 0.7152 * sample.rgb[1] + 0.0722 * sample.rgb[2]
                ToneCurveChannel.RED -> sample.rgb[0].toDouble()
                ToneCurveChannel.GREEN -> sample.rgb[1].toDouble()
                ToneCurveChannel.BLUE -> sample.rgb[2].toDouble()
            }
            if (isHdr) {
                if (raw <= 0.0) return 0.0
                return ((log2(raw) + 8.0) / 16.0).coerceIn(0.0, 1.0)
            }
            return raw.coerceIn(0.0, 1.0)
        }

        fun invertSampledCurve(yOut: Double, samples: List<ToneCurvePoint>): Double {
            if (samples.size < 2) return yOut.coerceIn(0.0, 1.0)
            if (yOut <= samples.first().y) return samples.first().x
            if (yOut >= samples.last().y) return samples.last().x
            for (i in 0 until samples.lastIndex) {
                val a = samples[i]
                val b = samples[i + 1]
                if (yOut >= a.y && yOut <= b.y) {
                    val spanY = b.y - a.y
                    return if (spanY <= 1e-12) (a.x + b.x) * 0.5 else a.x + (b.x - a.x) * ((yOut - a.y) / spanY)
                }
            }
            return yOut.coerceIn(0.0, 1.0)
        }

        fun create(
            before: ToneCurveSettings,
            channel: ToneCurveChannel,
            sample: HslTargetSample,
            sampledCurve: List<ToneCurvePoint>,
            isHdr: Boolean = false,
            isParametric: Boolean = false,
            legacyPercent: Double = 0.0,
            parametricEvaluator: ((Double) -> Double)? = null,
            pointCurveEvaluator: ((ToneCurveShape, Double) -> Double)? = null,
            toleranceX: Double = 0.04,
        ): CurveTargetDrag? {
            val effectiveChannel = if (isParametric) ToneCurveChannel.RGB else channel
            val yOut = targetValue(sample, effectiveChannel, isHdr) ?: return null
            val xIn = invertSampledCurve(yOut, sampledCurve)
            if (isParametric) {
                val band = before.parametric.bandAt(xIn)
                return CurveTargetDrag(
                    before = before,
                    channel = effectiveChannel,
                    isParametric = true,
                    convertedFromLegacy = false,
                    insertedNewPoint = false,
                    initial = before,
                    pointIndex = 0,
                    parametricBand = band,
                    sample = sample,
                )
            }

            val existingShape = before.shape(effectiveChannel)
            val didConvertLegacy = effectiveChannel == ToneCurveChannel.RGB &&
                existingShape.mode == ToneCurveMode.LEGACY && abs(legacyPercent) > 1e-6
            val workingShape = if (existingShape.mode == ToneCurveMode.LEGACY) {
                if (didConvertLegacy) {
                    ToneCurveShape.fromLegacySCurve(legacyPercent, isHdr = isHdr)
                } else {
                    ToneCurveShape.identity
                }
            } else {
                existingShape
            }
            val targetX = if (effectiveChannel == ToneCurveChannel.RGB && !before.parametric.isIdentity && parametricEvaluator != null) {
                parametricEvaluator(xIn).coerceIn(0.0, 1.0)
            } else {
                xIn
            }
            val nearestIdx = workingShape.points.indices.minBy { abs(workingShape.points[it].x - targetX) }
            if (abs(workingShape.points[nearestIdx].x - targetX) <= toleranceX) {
                return CurveTargetDrag(
                    before = before,
                    channel = effectiveChannel,
                    isParametric = false,
                    convertedFromLegacy = didConvertLegacy,
                    insertedNewPoint = false,
                    initial = before.replacing(effectiveChannel, workingShape),
                    pointIndex = nearestIdx,
                    parametricBand = null,
                    sample = sample,
                )
            }
            if (targetX > 0.0 && targetX < 1.0 && workingShape.points.size < 33) {
                val yAtX = when {
                    pointCurveEvaluator != null -> pointCurveEvaluator(workingShape, targetX)
                    existingShape.mode == ToneCurveMode.LEGACY && !didConvertLegacy -> targetX
                    else -> ToneCurveInputSession.fallbackEvaluateY(
                        before.replacing(ToneCurveChannel.RGB, workingShape),
                        targetX,
                    )
                }
                val inserted = workingShape.inserting(targetX, yAtX)
                val idx = inserted.points.indexOfFirst { it.x == targetX }
                if (idx >= 0) {
                    return CurveTargetDrag(
                        before = before,
                        channel = effectiveChannel,
                        isParametric = false,
                        convertedFromLegacy = didConvertLegacy,
                        insertedNewPoint = true,
                        initial = before.replacing(effectiveChannel, inserted),
                        pointIndex = idx,
                        parametricBand = null,
                        sample = sample,
                    )
                }
            }
            return CurveTargetDrag(
                before = before,
                channel = effectiveChannel,
                isParametric = false,
                convertedFromLegacy = didConvertLegacy,
                insertedNewPoint = false,
                initial = before.replacing(effectiveChannel, workingShape),
                pointIndex = nearestIdx,
                parametricBand = null,
                sample = sample,
            )
        }
    }
}

class CurveTargetInteraction {
    private data class Pending(
        val token: Long,
        val before: ToneCurveSettings,
        val channel: ToneCurveChannel,
        val isParametric: Boolean,
        val legacyPercent: Double,
        val revision: HslTargetRevision,
        val sampledCurve: List<ToneCurvePoint>,
        val isHdr: Boolean,
        val parametricEvaluator: ((Double) -> Double)?,
        val pointCurveEvaluator: ((ToneCurveShape, Double) -> Double)?,
        var delta: Float = 0f,
        var movedFromOrigin: Boolean = false,
        var released: Boolean = false,
        var drag: CurveTargetDrag? = null,
    )
    private var generation = 0L
    private var pending: Pending? = null
    var selection: HslTargetSample? = null
        private set
    var activeConvertedLegacy: Boolean = false
        private set
    val dragging get() = pending?.released == false
    val waiting get() = pending != null && pending?.drag == null
    val selectedPointIndex: Int?
        get() = pending?.drag?.takeIf { !it.isParametric }?.pointIndex
    val selectedParametricBand: ToneCurveParametricBand?
        get() = pending?.drag?.parametricBand
    fun matches(token: Long) = pending?.token == token

    fun begin(
        before: ToneCurveSettings,
        channel: ToneCurveChannel,
        revision: HslTargetRevision,
        sampledCurve: List<ToneCurvePoint>,
        isHdr: Boolean = false,
        isParametric: Boolean = false,
        legacyPercent: Double = 0.0,
        parametricEvaluator: ((Double) -> Double)? = null,
        pointCurveEvaluator: ((ToneCurveShape, Double) -> Double)? = null,
    ): Long {
        generation++
        selection = null
        activeConvertedLegacy = false
        pending = Pending(
            token = generation,
            before = before,
            channel = channel,
            isParametric = isParametric,
            legacyPercent = legacyPercent,
            revision = revision,
            sampledCurve = sampledCurve,
            isHdr = isHdr,
            parametricEvaluator = parametricEvaluator,
            pointCurveEvaluator = pointCurveEvaluator,
        )
        return generation
    }

    fun move(delta: Float): ToneCurveSettings? {
        val active = pending ?: return null
        if (!delta.isFinite() || active.released) return null
        active.delta = delta
        if (abs(delta.toDouble()) > 1e-12) {
            active.movedFromOrigin = true
        }
        val drag = active.drag ?: return null
        if (drag.clearsLegacy(delta) || (drag.convertedFromLegacy && active.movedFromOrigin)) {
            activeConvertedLegacy = true
        }
        return drag.value(delta, keepConvertedLegacy = activeConvertedLegacy)
    }

    fun accumulateReleased(delta: Float) {
        val active = pending ?: return
        if (active.released && active.drag == null && delta.isFinite() && (active.delta + delta).isFinite()) {
            val combined = active.delta + delta
            active.delta = combined
            if (abs(delta.toDouble()) > 1e-12 || abs(combined.toDouble()) > 1e-12) {
                active.movedFromOrigin = true
            }
        }
    }

    fun accept(sample: HslTargetSample, token: Long, current: HslTargetRevision?): ToneCurveSettings? {
        val active = pending?.takeIf { it.token == token } ?: return null
        if (active.revision != current || sample.revision != active.revision) {
            pending = null; selection = null; activeConvertedLegacy = false; return null
        }
        selection = sample
        val drag = CurveTargetDrag.create(
            before = active.before,
            channel = active.channel,
            sample = sample,
            sampledCurve = active.sampledCurve,
            isHdr = active.isHdr,
            isParametric = active.isParametric,
            legacyPercent = active.legacyPercent,
            parametricEvaluator = active.parametricEvaluator,
            pointCurveEvaluator = active.pointCurveEvaluator,
        )
        if (drag == null) {
            pending = null; activeConvertedLegacy = false; return null
        }
        if (abs(active.delta.toDouble()) > 1e-12) {
            active.movedFromOrigin = true
        }
        if (drag.clearsLegacy(active.delta) || (drag.convertedFromLegacy && active.movedFromOrigin)) {
            activeConvertedLegacy = true
        }
        active.drag = drag
        if (active.released) pending = null
        return drag.value(active.delta, keepConvertedLegacy = activeConvertedLegacy)
    }

    fun end() {
        if (pending?.drag != null) pending = null else pending?.released = true
    }

    fun cancel(): ToneCurveSettings? {
        val before = pending?.takeIf { it.drag != null }?.before
        pending = null
        selection = null
        activeConvertedLegacy = false
        return before
    }
}
