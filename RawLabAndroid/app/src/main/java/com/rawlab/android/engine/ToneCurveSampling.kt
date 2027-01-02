package com.rawlab.android.engine

import com.rawlab.android.settings.ToneCurveChannel
import com.rawlab.android.settings.ToneCurveMode
import com.rawlab.android.settings.ToneCurveParametric
import com.rawlab.android.settings.ToneCurvePoint
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.ToneCurveShape
import kotlin.math.abs

internal object ToneCurveSampling {
    private val nativeLoaded: Boolean by lazy {
        runCatching {
            System.loadLibrary("rawlab-jni")
            true
        }.getOrDefault(false)
    }

    private fun ensureNative() {
        check(nativeLoaded) { "rawlab-jni native library is not available" }
    }

    fun samples(settings: ToneCurveSettings, count: Int = 257): List<ToneCurvePoint> =
        samples(settings, ToneCurveChannel.RGB, count = count, includeParametric = true)

    fun samples(
        settings: ToneCurveSettings,
        channel: ToneCurveChannel = ToneCurveChannel.RGB,
        count: Int = 257,
        includeParametric: Boolean = true,
    ): List<ToneCurvePoint> {
        val shape = settings.shape(channel)
        require(shape.mode == ToneCurveMode.CUSTOM && count in 2..4097)
        ensureNative()
        val parametricArray = if (includeParametric && channel == ToneCurveChannel.RGB && !settings.parametric.isDefault) {
            settings.parametric.packed()
        } else {
            null
        }
        val values = nativeSamples(shape.packed(), parametricArray, count)
        require(values.size == count)
        return values.mapIndexed { index, y -> ToneCurvePoint(index.toDouble() / (count - 1), y) }
    }

    /** 画布显示采样（统一调核心 `sony2fuji_sample_tone_curve_v2`，支持未换算的旧 S 曲线与参数曲线叠加）。 */
    fun sampledDisplayPoints(
        settings: ToneCurveSettings,
        channel: ToneCurveChannel = ToneCurveChannel.RGB,
        includeParametric: Boolean,
        legacyPercent: Double = 0.0,
        isHdr: Boolean = false,
        count: Int = 257,
    ): List<ToneCurvePoint> {
        require(count in 2..4097)
        val targetShape = settings.shape(channel)
        val hasLegacyS = channel == ToneCurveChannel.RGB && targetShape.mode == ToneCurveMode.LEGACY && abs(legacyPercent) > 1e-6
        if (!hasLegacyS) {
            val working = if (targetShape.mode == ToneCurveMode.LEGACY) {
                settings.replacing(channel, ToneCurveShape.identity)
            } else {
                settings
            }
            return samples(working, channel = channel, count = count, includeParametric = includeParametric)
        }
        if (isHdr) {
            val hdrShape = ToneCurveShape.fromLegacySCurve(legacyPercent, isHdr = true)
            return samples(
                settings.replacing(ToneCurveChannel.RGB, hdrShape),
                channel = ToneCurveChannel.RGB,
                count = count,
                includeParametric = includeParametric,
            )
        }
        if (includeParametric && !settings.parametric.isIdentity) {
            val paramSamples = samples(
                settings.replacing(ToneCurveChannel.RGB, ToneCurveShape.identity),
                channel = ToneCurveChannel.RGB,
                count = count,
                includeParametric = true,
            )
            return paramSamples.map { sample ->
                ToneCurvePoint(sample.x, ToneCurveShape.evaluateSdrLegacySCurve(sample.y, legacyPercent))
            }
        }
        return (0 until count).map { idx ->
            val x = idx.toDouble() / (count - 1)
            ToneCurvePoint(x, ToneCurveShape.evaluateSdrLegacySCurve(x, legacyPercent))
        }
    }

    /** 求单条点曲线在 x 处的纵坐标（不含参数曲线，供点击曲线空白处精准插点零跳变）。 */
    fun sampledPointCurveValue(
        settings: ToneCurveSettings,
        x: Double,
        channel: ToneCurveChannel = ToneCurveChannel.RGB,
        legacyPercent: Double = 0.0,
        isHdr: Boolean = false,
    ): Double {
        val clamped = x.coerceIn(0.0, 1.0)
        if (!x.isFinite()) return clamped
        val targetShape = settings.shape(channel)
        if (targetShape.mode == ToneCurveMode.LEGACY) {
            if (channel != ToneCurveChannel.RGB || abs(legacyPercent) <= 1e-6) return clamped
            if (isHdr) {
                val hdrShape = ToneCurveShape.fromLegacySCurve(legacyPercent, isHdr = true)
                ensureNative()
                return nativeSamplePointValue(hdrShape.packed(), clamped)
            }
            return ToneCurveShape.evaluateSdrLegacySCurve(clamped, legacyPercent)
        }
        ensureNative()
        return nativeSamplePointValue(targetShape.packed(), clamped)
    }

    fun sampleParametricValue(settings: ToneCurveSettings, x: Double): Double {
        if (!x.isFinite() || settings.parametric.isIdentity) return x
        ensureNative()
        return nativeSampleParametricValue(settings.parametric.packed(), x)
    }

    fun interpolateSampledY(samples: List<ToneCurvePoint>, x: Double): Double {
        val clamped = x.coerceIn(0.0, 1.0)
        if (samples.size < 2) return clamped
        val scaled = clamped * (samples.size - 1).toDouble()
        val lo = scaled.toInt().coerceIn(0, samples.size - 2)
        val frac = scaled - lo.toDouble()
        return samples[lo].y + (samples[lo + 1].y - samples[lo].y) * frac
    }

    private fun ToneCurveParametric.packed(): DoubleArray = doubleArrayOf(
        highlights, lights, darks, shadows, splitShadow, splitMidtone, splitHighlight,
    )

    @JvmStatic private external fun nativeSamples(points: DoubleArray, parametric: DoubleArray?, count: Int): DoubleArray
    @JvmStatic private external fun nativeSamplePointValue(points: DoubleArray, x: Double): Double
    @JvmStatic private external fun nativeSampleParametricValue(parametric: DoubleArray, x: Double): Double
}
