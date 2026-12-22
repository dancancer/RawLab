package com.rawlab.android.settings

import android.content.Context
import android.content.SharedPreferences
import org.json.JSONObject
import kotlin.math.abs

enum class CaptureSharpeningRadiusMode(val wireValue: String) {
    V4_LEGACY("v4_legacy"),
    AUTO("auto"),
    MANUAL("manual");

    companion object {
        fun fromWire(value: String): CaptureSharpeningRadiusMode = when (value) {
            "v4_legacy" -> V4_LEGACY
            "auto" -> AUTO
            "manual" -> MANUAL
            else -> throw IllegalArgumentException("Unsupported capture sharpening radius mode: $value")
        }
    }
}

enum class CaptureSharpeningThresholdMode(val wireValue: String) {
    AUTO("auto"),
    MANUAL("manual");

    companion object {
        fun fromWire(value: String): CaptureSharpeningThresholdMode = when (value) {
            "auto" -> AUTO
            "manual" -> MANUAL
            else -> throw IllegalArgumentException("Unsupported capture sharpening threshold mode: $value")
        }
    }
}

enum class CaptureSharpeningAutoSource(val nativeCode: Int) {
    NONE(0),
    EXIF_AND_IMAGE(1),
    EXIF_ONLY(2),
    IMAGE_ONLY(3),
    FALLBACK(4);

    companion object {
        fun fromNativeCode(code: Int): CaptureSharpeningAutoSource =
            entries.firstOrNull { it.nativeCode == code } ?: NONE
    }
}

data class CaptureSharpeningSettings(
    val enabled: Boolean = true,
    val radiusMode: CaptureSharpeningRadiusMode = CaptureSharpeningRadiusMode.V4_LEGACY,
    val radius: Float = DEFAULT_RADIUS,
    val thresholdMode: CaptureSharpeningThresholdMode = CaptureSharpeningThresholdMode.AUTO,
    val threshold: Float = DEFAULT_THRESHOLD,
    val iterations: Int = DEFAULT_ITERATIONS,
    val antiRinging: Boolean = true,
    val cornerBoost: Float = DEFAULT_CORNER_BOOST,
) {
    fun isValid(): Boolean =
        radius.isFinite() && radius in MIN_RADIUS..MAX_RADIUS &&
            threshold.isFinite() && threshold in MIN_THRESHOLD..MAX_THRESHOLD &&
            iterations in MIN_ITERATIONS..MAX_ITERATIONS &&
            cornerBoost.isFinite() && cornerBoost in MIN_CORNER_BOOST..MAX_CORNER_BOOST

    fun isLegacyV4Default(): Boolean =
        enabled &&
            radiusMode == CaptureSharpeningRadiusMode.V4_LEGACY &&
            abs(radius - DEFAULT_RADIUS) <= 1e-5f &&
            thresholdMode == CaptureSharpeningThresholdMode.AUTO &&
            abs(threshold - DEFAULT_THRESHOLD) <= 1e-5f &&
            iterations == DEFAULT_ITERATIONS &&
            antiRinging &&
            abs(cornerBoost - DEFAULT_CORNER_BOOST) <= 1e-6f

    fun isLegacyV4SimpleOff(): Boolean =
        !enabled &&
            radiusMode == CaptureSharpeningRadiusMode.V4_LEGACY &&
            abs(radius - DEFAULT_RADIUS) <= 1e-5f &&
            thresholdMode == CaptureSharpeningThresholdMode.AUTO &&
            abs(threshold - DEFAULT_THRESHOLD) <= 1e-5f &&
            iterations == DEFAULT_ITERATIONS &&
            antiRinging &&
            abs(cornerBoost - DEFAULT_CORNER_BOOST) <= 1e-6f

    val requiresSchemaV27: Boolean
        get() = !isLegacyV4Default() && !isLegacyV4SimpleOff()

    fun canonicalZeros(): CaptureSharpeningSettings = copy(
        radius = radius.canonicalZero(),
        threshold = threshold.canonicalZero(),
        cornerBoost = cornerBoost.canonicalZero(),
    )

    fun clamped(): CaptureSharpeningSettings = copy(
        radius = (if (radius.isFinite()) radius else DEFAULT_RADIUS)
            .coerceIn(MIN_RADIUS, MAX_RADIUS).canonicalZero(),
        threshold = (if (threshold.isFinite()) threshold else DEFAULT_THRESHOLD)
            .coerceIn(MIN_THRESHOLD, MAX_THRESHOLD).canonicalZero(),
        iterations = iterations.coerceIn(MIN_ITERATIONS, MAX_ITERATIONS),
        cornerBoost = (if (cornerBoost.isFinite()) cornerBoost else DEFAULT_CORNER_BOOST)
            .coerceIn(MIN_CORNER_BOOST, MAX_CORNER_BOOST).canonicalZero(),
    )

    companion object {
        const val MIN_RADIUS = 0.40f
        const val MAX_RADIUS = 1.50f
        const val DEFAULT_RADIUS = 0.80f
        const val MIN_THRESHOLD = 0f
        const val MAX_THRESHOLD = 100f
        const val DEFAULT_THRESHOLD = 50f
        const val MIN_ITERATIONS = 1
        const val MAX_ITERATIONS = 10
        const val DEFAULT_ITERATIONS = 3
        const val MIN_CORNER_BOOST = 0f
        const val MAX_CORNER_BOOST = 0.50f
        const val DEFAULT_CORNER_BOOST = 0f
    }
}

data class CaptureSharpeningReport(
    val requested: Boolean = false,
    val eligible: Boolean = false,
    val applied: Boolean = false,
    val autoSource: CaptureSharpeningAutoSource = CaptureSharpeningAutoSource.NONE,
    val noiseTiles: Int = 0,
    val iterations: Int = 0,
    val clippedPixels: Long = 0L,
    val appliedSigma: Float = 0f,
    val estimatedAutoSigma: Float = 0f,
    val diffractionSigma: Float = 0f,
    val imageSigma: Float = 0f,
    val pixelPitchUm: Float = 0f,
    val aperture: Float = 0f,
    val cornerBoost: Float = 0f,
    val meanMask: Float = 0f,
)

enum class CaptureSharpeningDefaultRadiusMode(val prefValue: String) {
    AUTO("auto"),
    FIXED("fixed");

    companion object {
        fun fromPrefValue(value: String?): CaptureSharpeningDefaultRadiusMode =
            when (value?.lowercase(java.util.Locale.ROOT)) {
                "fixed" -> FIXED
                else -> AUTO
            }
    }
}

data class CaptureSharpeningDefaults(
    val enabled: Boolean = true,
    val radiusMode: CaptureSharpeningDefaultRadiusMode = CaptureSharpeningDefaultRadiusMode.AUTO,
    val radiusPx: Float = CaptureSharpeningSettings.DEFAULT_RADIUS,
) {
    val clampedRadiusPx: Float
        get() = (if (radiusPx.isFinite()) radiusPx else CaptureSharpeningSettings.DEFAULT_RADIUS)
            .coerceIn(CaptureSharpeningSettings.MIN_RADIUS, CaptureSharpeningSettings.MAX_RADIUS)
            .canonicalZero()

    fun normalized(): CaptureSharpeningDefaults = copy(radiusPx = clampedRadiusPx)

    fun toInitialSettings(): CaptureSharpeningSettings = CaptureSharpeningSettings(
        enabled = enabled,
        radiusMode = when (radiusMode) {
            CaptureSharpeningDefaultRadiusMode.AUTO -> CaptureSharpeningRadiusMode.AUTO
            CaptureSharpeningDefaultRadiusMode.FIXED -> CaptureSharpeningRadiusMode.MANUAL
        },
        radius = clampedRadiusPx,
    )

    companion object {
        const val PREFS_NAME = "editor"
        const val KEY_ENABLED = "rawlab.defaultCaptureSharpeningEnabled"
        const val KEY_RADIUS_MODE = "rawlab.defaultCaptureSharpeningRadiusMode"
        const val KEY_RADIUS_PX = "rawlab.defaultCaptureSharpeningRadiusPx"

        fun load(prefs: SharedPreferences): CaptureSharpeningDefaults {
            val enabled = prefs.getBoolean(KEY_ENABLED, true)
            val mode = CaptureSharpeningDefaultRadiusMode.fromPrefValue(
                prefs.getString(KEY_RADIUS_MODE, CaptureSharpeningDefaultRadiusMode.AUTO.prefValue),
            )
            val rawRadius = prefs.getFloat(KEY_RADIUS_PX, CaptureSharpeningSettings.DEFAULT_RADIUS)
            return CaptureSharpeningDefaults(enabled = enabled, radiusMode = mode, radiusPx = rawRadius).normalized()
        }

        fun load(context: Context): CaptureSharpeningDefaults =
            load(context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE))

        fun save(prefs: SharedPreferences, defaults: CaptureSharpeningDefaults) {
            val clean = defaults.normalized()
            prefs.edit()
                .putBoolean(KEY_ENABLED, clean.enabled)
                .putString(KEY_RADIUS_MODE, clean.radiusMode.prefValue)
                .putFloat(KEY_RADIUS_PX, clean.radiusPx)
                .apply()
        }

        fun save(context: Context, defaults: CaptureSharpeningDefaults) {
            save(context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE), defaults)
        }
    }
}

internal object CaptureSharpeningJson {
    private val storeAllowedKeys = setOf(
        "enabled", "radiusMode", "radius", "thresholdMode",
        "threshold", "iterations", "antiRinging", "cornerBoost",
    )
    private val wireAllowedKeys = setOf(
        "enabled", "radius_mode", "radius", "threshold_mode",
        "threshold", "iterations", "anti_ringing", "corner_boost",
    )

    fun encodeStoreJson(cs: CaptureSharpeningSettings): JSONObject {
        val clean = cs.canonicalZeros()
        return JSONObject()
            .put("enabled", clean.enabled)
            .put("radiusMode", clean.radiusMode.wireValue)
            .put("radius", clean.radius.toDouble())
            .put("thresholdMode", clean.thresholdMode.wireValue)
            .put("threshold", clean.threshold.toDouble())
            .put("iterations", clean.iterations)
            .put("antiRinging", clean.antiRinging)
            .put("cornerBoost", clean.cornerBoost.toDouble())
    }

    fun encodeWireJson(cs: CaptureSharpeningSettings): JSONObject {
        val clean = cs.canonicalZeros()
        return JSONObject()
            .put("enabled", clean.enabled)
            .put("radius_mode", clean.radiusMode.wireValue)
            .put("radius", clean.radius.toDouble())
            .put("threshold_mode", clean.thresholdMode.wireValue)
            .put("threshold", clean.threshold.toDouble())
            .put("iterations", clean.iterations)
            .put("anti_ringing", clean.antiRinging)
            .put("corner_boost", clean.cornerBoost.toDouble())
    }

    fun decodeStoreJson(obj: JSONObject): CaptureSharpeningSettings = decodeObject(
        obj = obj,
        allowedKeys = storeAllowedKeys,
        radiusModeKey = "radiusMode",
        thresholdModeKey = "thresholdMode",
        antiRingingKey = "antiRinging",
        cornerBoostKey = "cornerBoost",
    )

    fun decodeWireJson(obj: JSONObject): CaptureSharpeningSettings = decodeObject(
        obj = obj,
        allowedKeys = wireAllowedKeys,
        radiusModeKey = "radius_mode",
        thresholdModeKey = "threshold_mode",
        antiRingingKey = "anti_ringing",
        cornerBoostKey = "corner_boost",
    )

    private fun decodeObject(
        obj: JSONObject,
        allowedKeys: Set<String>,
        radiusModeKey: String,
        thresholdModeKey: String,
        antiRingingKey: String,
        cornerBoostKey: String,
    ): CaptureSharpeningSettings {
        val actual = obj.keys().asSequence().toSet()
        require(allowedKeys.containsAll(actual)) { "Unknown capture sharpening field" }
        val enabled = readBool(obj, "enabled", true)
        val radiusMode = if (obj.has(radiusModeKey)) {
            CaptureSharpeningRadiusMode.fromWire(readString(obj, radiusModeKey))
        } else CaptureSharpeningRadiusMode.V4_LEGACY
        val radius = readBoundedFloat(obj, "radius", CaptureSharpeningSettings.DEFAULT_RADIUS, 0.40..1.50)
        val thresholdMode = if (obj.has(thresholdModeKey)) {
            CaptureSharpeningThresholdMode.fromWire(readString(obj, thresholdModeKey))
        } else CaptureSharpeningThresholdMode.AUTO
        val threshold = readBoundedFloat(obj, "threshold", CaptureSharpeningSettings.DEFAULT_THRESHOLD, 0.0..100.0)
        val iterations = readBoundedInt(obj, "iterations", CaptureSharpeningSettings.DEFAULT_ITERATIONS, 1..10)
        val antiRinging = readBool(obj, antiRingingKey, true)
        val cornerBoost = readBoundedFloat(obj, cornerBoostKey, CaptureSharpeningSettings.DEFAULT_CORNER_BOOST, 0.0..0.50)
        val decoded = CaptureSharpeningSettings(
            enabled = enabled,
            radiusMode = radiusMode,
            radius = radius,
            thresholdMode = thresholdMode,
            threshold = threshold,
            iterations = iterations,
            antiRinging = antiRinging,
            cornerBoost = cornerBoost,
        )
        require(decoded.isValid()) { "Invalid capture sharpening settings" }
        return decoded
    }

    private fun readBool(obj: JSONObject, key: String, fallback: Boolean): Boolean {
        if (!obj.has(key)) return fallback
        val v = obj.get(key)
        require(v is Boolean) { "$key must be a boolean" }
        return v
    }

    private fun readString(obj: JSONObject, key: String): String {
        val v = obj.get(key)
        require(v is String) { "$key must be a string" }
        return v
    }

    private fun readBoundedFloat(
        obj: JSONObject,
        key: String,
        fallback: Float,
        range: ClosedFloatingPointRange<Double>,
    ): Float {
        if (!obj.has(key)) return fallback
        val v = obj.get(key)
        require(v is Number) { "$key must be a number" }
        val d = v.toDouble()
        require(d.isFinite() && d in range) { "$key out of range" }
        return d.toFloat().canonicalZero().also { require(it.isFinite()) }
    }

    private fun readBoundedInt(
        obj: JSONObject,
        key: String,
        fallback: Int,
        range: IntRange,
    ): Int {
        if (!obj.has(key)) return fallback
        val v = obj.get(key)
        require(v is Number) { "$key must be an integer" }
        val d = v.toDouble()
        require(d.isFinite() && d == d.toInt().toDouble() && d.toInt() in range) { "$key out of range" }
        return d.toInt()
    }
}
