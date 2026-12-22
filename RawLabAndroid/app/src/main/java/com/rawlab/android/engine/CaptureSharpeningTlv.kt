package com.rawlab.android.engine

import com.rawlab.android.settings.CaptureSharpeningRadiusMode
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.CaptureSharpeningThresholdMode
import com.rawlab.android.settings.canonicalZero

internal object CaptureSharpeningTlv {
    const val FLAG_PRESENT: Long = 1L shl 0
    const val FLAG_ENABLED: Long = 1L shl 1
    const val FLAG_RADIUS_AUTO: Long = 1L shl 2
    const val FLAG_RADIUS_MANUAL: Long = 1L shl 3
    const val FLAG_THRESHOLD_MANUAL: Long = 1L shl 4
    const val FLAG_ANTI_RINGING: Long = 1L shl 5

    fun encodeFlags(cs: CaptureSharpeningSettings): Long {
        var flags = FLAG_PRESENT
        if (cs.enabled) flags = flags or FLAG_ENABLED
        when (cs.radiusMode) {
            CaptureSharpeningRadiusMode.AUTO -> flags = flags or FLAG_RADIUS_AUTO
            CaptureSharpeningRadiusMode.MANUAL -> flags = flags or FLAG_RADIUS_MANUAL
            CaptureSharpeningRadiusMode.V4_LEGACY -> Unit
        }
        if (cs.thresholdMode == CaptureSharpeningThresholdMode.MANUAL) {
            flags = flags or FLAG_THRESHOLD_MANUAL
        }
        if (cs.antiRinging) flags = flags or FLAG_ANTI_RINGING
        return flags
    }

    fun appendFull(fb: TlvFrameBuilder, cs: CaptureSharpeningSettings, hdrCamDev: Boolean) {
        val clean = cs.canonicalZeros()
        if (clean.isLegacyV4Default()) return
        if (clean.isLegacyV4SimpleOff()) {
            fb.addU32(if (hdrCamDev) TlvTag.HDR_CAMDEV_RAW_DETAIL else TlvTag.RAW_DETAIL, 0L)
            return
        }
        val baseFlags = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_FLAGS else TlvTag.CAPTURE_SHARPENING_FLAGS
        val baseRadius = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_RADIUS else TlvTag.CAPTURE_SHARPENING_RADIUS
        val baseThreshold = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_THRESHOLD else TlvTag.CAPTURE_SHARPENING_THRESHOLD
        val baseIter = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_ITERATIONS else TlvTag.CAPTURE_SHARPENING_ITERATIONS
        val baseBoost = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_CORNER_BOOST else TlvTag.CAPTURE_SHARPENING_CORNER_BOOST
        fb.addU32(baseFlags, encodeFlags(clean))
        fb.addF32(baseRadius, clean.radius)
        fb.addF32(baseThreshold, clean.threshold)
        fb.addU32(baseIter, clean.iterations.toLong())
        fb.addF32(baseBoost, clean.cornerBoost)
    }

    fun appendPatch(
        fb: TlvFrameBuilder,
        previous: CaptureSharpeningSettings,
        next: CaptureSharpeningSettings,
        hdrCamDev: Boolean,
    ) {
        val prev = previous.canonicalZeros()
        val cur = next.canonicalZeros()
        if (prev == cur) return

        val prevLegacy = prev.isLegacyV4Default() || prev.isLegacyV4SimpleOff()
        val curLegacy = cur.isLegacyV4Default() || cur.isLegacyV4SimpleOff()
        if (prevLegacy && curLegacy) {
            fb.addU32(
                if (hdrCamDev) TlvTag.HDR_CAMDEV_RAW_DETAIL else TlvTag.RAW_DETAIL,
                if (cur.enabled) 1L else 0L,
            )
            return
        }

        val baseFlags = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_FLAGS else TlvTag.CAPTURE_SHARPENING_FLAGS
        val baseRadius = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_RADIUS else TlvTag.CAPTURE_SHARPENING_RADIUS
        val baseThreshold = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_THRESHOLD else TlvTag.CAPTURE_SHARPENING_THRESHOLD
        val baseIter = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_ITERATIONS else TlvTag.CAPTURE_SHARPENING_ITERATIONS
        val baseBoost = if (hdrCamDev) TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_CORNER_BOOST else TlvTag.CAPTURE_SHARPENING_CORNER_BOOST

        if (encodeFlags(prev) != encodeFlags(cur)) {
            fb.addU32(baseFlags, encodeFlags(cur))
        }
        if (floatBits(prev.radius) != floatBits(cur.radius)) {
            fb.addF32(baseRadius, cur.radius)
        }
        if (floatBits(prev.threshold) != floatBits(cur.threshold)) {
            fb.addF32(baseThreshold, cur.threshold)
        }
        if (prev.iterations != cur.iterations) {
            fb.addU32(baseIter, cur.iterations.toLong())
        }
        if (floatBits(prev.cornerBoost) != floatBits(cur.cornerBoost)) {
            fb.addF32(baseBoost, cur.cornerBoost)
        }
    }

    private fun floatBits(value: Float): Int =
        java.lang.Float.floatToRawIntBits(value.canonicalZero())
}
