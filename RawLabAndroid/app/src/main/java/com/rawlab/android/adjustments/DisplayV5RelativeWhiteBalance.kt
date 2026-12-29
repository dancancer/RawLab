package com.rawlab.android.adjustments

import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.canonicalZero
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Single Kotlin source of truth for BasicV5 display-input (-100..100) relative white balance UI scale.
 * Storage, recipes, TLV, and transfer protocols keep Kelvin; only UI display/input uses this scale when active.
 */
object DisplayV5RelativeWhiteBalance {
    val zeroKelvin: Double get() = AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.zeroKelvin
    val zeroKelvinFloat: Float get() = zeroKelvin.toFloat()
    val miredPerUnit: Double get() = AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.miredPerUnit
    val sliderMin: Double get() = AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.sliderMin
    val sliderMax: Double get() = AdjustmentFieldSpec.SubFields.DisplayV5RelativeWb.sliderMax
    val sliderFloatRange: ClosedFloatingPointRange<Float>
        get() = sliderMin.toFloat()..sliderMax.toFloat()
    val tintFloatRange: ClosedFloatingPointRange<Float>
        get() = sliderFloatRange
    val minProcessingVersion: Int get() = ProcessingIdentity.V5.version

    fun usesRelativeSlider(isRaw: Boolean, isHDREditing: Boolean, processingVersion: Int): Boolean =
        !isRaw && !isHDREditing && processingVersion >= minProcessingVersion

    fun usesRelativeSlider(settings: EditSettings, isRaw: Boolean): Boolean =
        usesRelativeSlider(isRaw = isRaw, isHDREditing = settings.isHDREditing, processingVersion = settings.processing.version)

    fun sliderFromKelvin(kelvin: Double): Float {
        if (!kelvin.isFinite() || kelvin <= 0.0) return 0f
        if (kelvin == zeroKelvin) return 0f
        val u = (1_000_000.0 / zeroKelvin - 1_000_000.0 / kelvin) / miredPerUnit
        val clamped = u.coerceIn(sliderMin, sliderMax)
        return if (abs(clamped) < 1e-6) 0f else clamped.toFloat().canonicalZero()
    }

    fun sliderFromKelvin(kelvin: Float): Float = sliderFromKelvin(kelvin.toDouble())

    fun kelvinFromSlider(slider: Double): Float {
        if (!slider.isFinite() || slider == 0.0) return zeroKelvinFloat
        val u = slider.coerceIn(sliderMin, sliderMax)
        if (u == 0.0) return zeroKelvinFloat
        return (1_000_000.0 / (1_000_000.0 / zeroKelvin - miredPerUnit * u)).toFloat()
    }

    fun kelvinFromSlider(slider: Float): Float = kelvinFromSlider(slider.toDouble())

    fun clampedTint(tint: Float): Float {
        if (!tint.isFinite()) return 0f
        return tint.coerceIn(sliderMin.toFloat(), sliderMax.toFloat()).canonicalZero()
    }

    fun formattedSlider(slider: Float, locale: Locale = Locale.ROOT): String {
        val clamped = if (slider.isFinite()) slider.coerceIn(sliderMin.toFloat(), sliderMax.toFloat()) else 0f
        val rounded = clamped.roundToInt()
        return when {
            rounded > 0 -> String.format(locale, "+%d", rounded)
            rounded < 0 -> String.format(locale, "%d", rounded)
            else -> "0"
        }
    }
}
