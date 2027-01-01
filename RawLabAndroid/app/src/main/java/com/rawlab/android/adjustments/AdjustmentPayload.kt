package com.rawlab.android.adjustments

import org.json.JSONObject
import org.json.JSONArray
import com.rawlab.android.settings.BwMixerWeights
import com.rawlab.android.settings.CaptureSharpeningJson
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.ColorGradingWheel
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRLookSettings
import com.rawlab.android.settings.LocalMaskSpotHealJson
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.PointColorSettings
import com.rawlab.android.settings.PointColorSwatch
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.RecipeOverlay
import com.rawlab.android.settings.SelectiveColorBand
import com.rawlab.android.settings.SelectiveColorBands
import com.rawlab.android.settings.SelectiveColorMethod
import com.rawlab.android.settings.SelectiveColorSettings
import com.rawlab.android.settings.SpotHealSettings
import com.rawlab.android.settings.ToneCurveParametric
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.canonicalZero
import com.rawlab.android.json.validateStrictJSON

enum class AdjustmentFailure { INVALID_PAYLOAD, UNSUPPORTED_VERSION, EMPTY_SCOPE, DRAFT, INCOMPATIBLE, MISSING_LOOK, UNREPRESENTABLE }
class AdjustmentTransferException(val reason: AdjustmentFailure, val field: String = "") : Exception("$reason: $field")

sealed interface AdjustmentValue {
    data class Number(val value: Double) : AdjustmentValue
    data class Text(val value: String) : AdjustmentValue
    data class Boolean(val value: kotlin.Boolean) : AdjustmentValue
    data class Object(val value: Map<String, AdjustmentValue>) : AdjustmentValue
    data class Array(val value: List<AdjustmentValue>) : AdjustmentValue
    data object Null : AdjustmentValue
    val number get() = (this as? Number)?.value
    val text get() = (this as? Text)?.value
    val boolean get() = (this as? Boolean)?.value
    val objectValue get() = (this as? Object)?.value
    fun frozen(): AdjustmentValue = when (this) {
        is Object -> Object(value.mapValues { it.value.frozen() })
        is Array -> Array(value.map { it.frozen() })
        else -> this
    }
}

data class AdjustmentRecipeContext(
    val id: String,
    val strength: Double,
    val settingsVersion: Int = 3,
    val overlay: RecipeOverlay? = null,
) {
    val refinementScale get() = if (settingsVersion >= 4) strength else 1.0
    val v5RefinementScale get() = if (settingsVersion >= 5) strength else 1.0
    val stacksBase get() = settingsVersion >= 6 && overlay != null && overlay.id == id
    fun toJson(): JSONObject = JSONObject()
        .put("id", id)
        .put("strength", strength)
        .put("settings_version", settingsVersion)
        .apply { overlay?.let { put("recipe_overlay", it.toJson()) } }
}
data class AdjustmentSource(val identifier: String, val isRaw: Boolean, val processingVersion: Int,
    val recipe: AdjustmentRecipeContext? = null, val hdrProcessingVersion: Int? = null) {
    val isHDR get() = hdrProcessingVersion != null
}

@ConsistentCopyVisibility
data class AdjustmentPayload private constructor(
    val source: AdjustmentSource,
    val values: Map<AdjustmentField, AdjustmentValue>,
    val payloadVersion: Int,
    val scopeVersion: Int,
    val localMasks: LocalMaskStackSettings? = null,
    val spotHeal: SpotHealSettings? = null,
    val captureSharpening: CaptureSharpeningSettings? = null,
) {
    @JvmOverloads
    constructor(
        source: AdjustmentSource,
        values: Map<AdjustmentField, AdjustmentValue>,
        localMasks: LocalMaskStackSettings? = null,
        spotHeal: SpotHealSettings? = null,
        captureSharpening: CaptureSharpeningSettings? = null,
    ) : this(
        source,
        values.mapValues { it.value.frozen() },
        if (source.isHDR) 2 else 1,
        if (source.isHDR) 2 else 1,
        localMasks?.canonicalZeros(),
        spotHeal?.canonicalZeros(),
        captureSharpening?.canonicalZeros(),
    )
    val fields get() = values.keys
    operator fun get(field: AdjustmentField) = values[field]
    init {
        if (skipNativeValidation.get() != true) validate() else validateLocally()
    }

    fun validate() {
        validateLocally()
        if (values.isNotEmpty() || localMasks != null || spotHeal != null) {
            DomainTransferNative.validatePayloadJson(encodeWithoutCaptureSharpening())
        }
    }

    private fun validateLocally() {
        if (!((payloadVersion == 1 && scopeVersion == 1 && !source.isHDR) ||
                (payloadVersion == 2 && scopeVersion == 2 && source.isHDR)))
            throw AdjustmentTransferException(AdjustmentFailure.UNSUPPORTED_VERSION)
        if (source.isHDR) {
            val version = source.hdrProcessingVersion?.takeIf { it in 1..10 }
                ?: throw AdjustmentTransferException(AdjustmentFailure.UNSUPPORTED_VERSION)
            val supported = AdjustmentField.hdrSupported(version) + AdjustmentField.HDR_CAMERA_DEVELOPMENT
            valid(!source.isRaw && source.recipe == null && supported.containsAll(fields), "hdr context")
            if (localMasks != null || spotHeal != null) {
                throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, if (localMasks != null) "local_masks" else "spot_heal")
            }
        } else {
            valid(fields.none { it.isHDROnly }, "hdr context")
        }
        captureSharpening?.let {
            valid(!source.isHDR && source.isRaw && ProcessingIdentity.supportsRawFrontEndV4(source.processingVersion) && it.isValid(), "capture_sharpening")
        }
        if (values.isEmpty() && localMasks == null && spotHeal == null && captureSharpening == null) {
            throw AdjustmentTransferException(AdjustmentFailure.EMPTY_SCOPE)
        }
        valid(source.identifier.isNotEmpty() && ProcessingIdentity.isSupportedVersion(source.processingVersion), "source")
        source.recipe?.let {
            valid(it.id.isNotEmpty() && it.strength.isFinite() && it.strength in 0.0..2.0 && it.settingsVersion in 2..6, "recipe")
            if (it.settingsVersion >= 6) valid(it.overlay != null && it.overlay.id == it.id, "recipe.recipe_overlay")
            else valid(it.overlay == null, "recipe.recipe_overlay")
            valid(this[AdjustmentField.STRENGTH]?.number?.let { strength -> strength == it.strength } != false, "recipe.strength")
        }
        values.forEach { (field, value) -> valid(validValue(field, value), field.id) }
        val look = this[AdjustmentField.LOOK]?.objectValue
        if (look?.get("kind")?.text == "recipe") valid(look["id"]?.text == source.recipe?.id, "recipe.look")
        val mode = this[AdjustmentField.WHITE_BALANCE_MODE]?.text
        val temperature = this[AdjustmentField.TEMPERATURE]
        val tint = this[AdjustmentField.TINT]
        val legacyRecipe = source.recipe != null && !source.recipe.stacksBase
        if (mode != null) valid(if (source.isRaw) mode in setOf("camera", "temperature") else mode in setOf("none", "relative"), "white_balance.mode")
        if (!source.isRaw) {
            if (mode == "relative") {
                valid(temperature != AdjustmentValue.Null && tint != AdjustmentValue.Null, "white_balance values conflict with mode")
            } else {
                valid(temperature?.number == null && (legacyRecipe || tint?.number == null), "raster.white_balance")
            }
            valid(this[AdjustmentField.EXPOSURE_MODE].let { it == null || it == AdjustmentValue.Text("sensor") } &&
                this[AdjustmentField.RAW_DENOISE].let { it == null || it == AdjustmentValue.Number(0.0) } &&
                (source.isHDR || this[AdjustmentField.POST_RGB_DENOISE].let { it == null || it == AdjustmentValue.Number(0.0) }), "raster request")
        }
        if (legacyRecipe) valid(tint != AdjustmentValue.Null, "recipe.white_balance.tint")
        if (mode == "camera") valid(temperature?.number == null && (legacyRecipe || tint?.number == null), "white_balance values conflict with mode")
        if (mode == "temperature") valid(temperature != AdjustmentValue.Null && tint != AdjustmentValue.Null, "white_balance values conflict with mode")
    }

    internal fun encodeWithoutCaptureSharpening(): String = encodeJsonObject(includeCaptureSharpening = false).toString()

    fun encode(): String = encodeJsonObject(includeCaptureSharpening = true).toString()

    private fun encodeJsonObject(includeCaptureSharpening: Boolean): JSONObject = JSONObject().apply {
        val sourceJSON = JSONObject().put("identifier", source.identifier).put("is_raw", source.isRaw)
            .put("processing_version", source.processingVersion)
        source.recipe?.let { sourceJSON.put("recipe", it.toJson()) }
        if (source.isHDR) sourceJSON.put("hdr_processing_version", source.hdrProcessingVersion)
        put("payload_version", payloadVersion).put("scope_version", scopeVersion)
            .put("source", sourceJSON).put("values", JSONObject().also { objectValue ->
                values.forEach { (field, value) -> objectValue.put(field.id, jsonValue(value)) }
            })
        localMasks?.let { put("local_masks", LocalMaskSpotHealJson.encodeLocalMasksJson(it)) }
        spotHeal?.let { put("spot_heal", LocalMaskSpotHealJson.encodeSpotHealJson(it)) }
        if (includeCaptureSharpening) {
            captureSharpening?.let { put("capture_sharpening", CaptureSharpeningJson.encodeWireJson(it)) }
        }
    }

    companion object {
        private val skipNativeValidation: ThreadLocal<Boolean> = ThreadLocal.withInitial { false }
        private fun valid(condition: Boolean, field: String) {
            if (!condition) throw AdjustmentTransferException(AdjustmentFailure.INVALID_PAYLOAD, field)
        }
        private fun keys(value: JSONObject) = value.keys().asSequence().toSet()
        private fun rejectUnknown(value: JSONObject, allowed: Set<String>) = valid(allowed.containsAll(keys(value)), "unknown field")
        private fun number(value: Any?): Double {
            valid(value is kotlin.Number && value.toDouble().isFinite(), "number")
            return (value as kotlin.Number).toDouble()
        }
        private fun integer(value: Any?): Int {
            val result = number(value)
            valid(result == result.toInt().toDouble(), "integer")
            return result.toInt()
        }
        private fun text(value: Any?): String { valid(value is String, "string"); return value as String }
        private fun bool(value: Any?): Boolean { valid(value is Boolean, "boolean"); return value as Boolean }
        private fun objectValue(value: Any?): JSONObject { valid(value is JSONObject, "object"); return value as JSONObject }
        fun decode(json: String): AdjustmentPayload = try {
            val integerKeys = setOf("payload_version", "scope_version", "processing_version", "settings_version", "iterations")
            validateStrictJSON(json, integerKeys)
            val rawRoot = JSONObject(json)
            rejectUnknown(rawRoot, setOf("payload_version", "scope_version", "source", "values", "local_masks", "spot_heal", "capture_sharpening"))
            val decodedCaptureSharpening = rawRoot.opt("capture_sharpening")?.takeUnless { it == JSONObject.NULL }?.let {
                CaptureSharpeningJson.decodeWireJson(objectValue(it))
            }
            val rawValues = rawRoot.optJSONObject("values")
            val hasNativeContent = (rawValues != null && rawValues.length() > 0) ||
                (rawRoot.has("local_masks") && !rawRoot.isNull("local_masks")) ||
                (rawRoot.has("spot_heal") && !rawRoot.isNull("spot_heal"))
            val root = if (hasNativeContent || decodedCaptureSharpening == null) {
                val strippedJson = if (rawRoot.has("capture_sharpening")) {
                    JSONObject(json).apply { remove("capture_sharpening") }.toString()
                } else json
                val normalizedJson = DomainTransferNative.validatePayloadJson(strippedJson)
                validateStrictJSON(normalizedJson, integerKeys)
                JSONObject(normalizedJson)
            } else {
                rawRoot
            }
            rejectUnknown(root, setOf("payload_version", "scope_version", "source", "values", "local_masks", "spot_heal", "capture_sharpening"))
            val decodedMasks = root.opt("local_masks")?.takeUnless { it == JSONObject.NULL }?.let {
                LocalMaskSpotHealJson.decodeLocalMasksJson(objectValue(it))
            }
            val decodedHeal = root.opt("spot_heal")?.takeUnless { it == JSONObject.NULL }?.let {
                LocalMaskSpotHealJson.decodeSpotHealJson(objectValue(it))
            }
            val source = objectValue(root.get("source"))
            rejectUnknown(source, setOf("identifier", "is_raw", "processing_version", "recipe", "hdr_processing_version"))
            val recipe = source.opt("recipe").takeUnless { it == null || it == JSONObject.NULL }?.let { raw ->
                val value = objectValue(raw)
                rejectUnknown(value, setOf("id", "strength", "settings_version", "recipe_overlay"))
                val overlay = value.opt("recipe_overlay").takeUnless { it == null || it == JSONObject.NULL }?.let {
                    RecipeOverlay.decode(objectValue(it))
                }
                AdjustmentRecipeContext(text(value.get("id")), number(value.get("strength")), integer(value.get("settings_version")), overlay)
            }
            val values = objectValue(root.get("values"))
            skipNativeValidation.set(true)
            try {
                AdjustmentPayload(AdjustmentSource(text(source.get("identifier")), bool(source.get("is_raw")),
                    integer(source.get("processing_version")), recipe,
                    source.opt("hdr_processing_version")?.takeUnless { it == JSONObject.NULL }?.let(::integer)), keys(values).associate { id ->
                    val field = AdjustmentField.fromID(id) ?: throw AdjustmentTransferException(AdjustmentFailure.INVALID_PAYLOAD, id)
                    field to decodeValue(values.get(id))
                }, integer(root.get("payload_version")), integer(root.get("scope_version")), decodedMasks, decodedHeal, decodedCaptureSharpening)
            } finally {
                skipNativeValidation.set(false)
            }
        } catch (error: AdjustmentTransferException) { throw error }
          catch (error: Exception) { throw AdjustmentTransferException(AdjustmentFailure.INVALID_PAYLOAD, error.message.orEmpty()) }

        private fun decodeValue(value: Any?): AdjustmentValue = when (value) {
            JSONObject.NULL, null -> AdjustmentValue.Null
            is Boolean -> AdjustmentValue.Boolean(value)
            is kotlin.Number -> AdjustmentValue.Number(number(value))
            is String -> AdjustmentValue.Text(value)
            is JSONObject -> AdjustmentValue.Object(keys(value).associateWith { decodeValue(value.get(it)) })
            is JSONArray -> AdjustmentValue.Array((0 until value.length()).map { decodeValue(value.get(it)) })
            else -> throw AdjustmentTransferException(AdjustmentFailure.INVALID_PAYLOAD, "value")
        }
        private fun jsonValue(value: AdjustmentValue): Any = when (value) {
            is AdjustmentValue.Number -> value.value
            is AdjustmentValue.Text -> value.value
            is AdjustmentValue.Boolean -> value.value
            is AdjustmentValue.Object -> JSONObject().also { json -> value.value.forEach { (key, nested) -> json.put(key, jsonValue(nested)) } }
            is AdjustmentValue.Array -> JSONArray(value.value.map { jsonValue(it) })
            AdjustmentValue.Null -> JSONObject.NULL
        }

        private fun validValue(field: AdjustmentField, value: AdjustmentValue): Boolean {
            val proto = field.spec.protocol
            if (value == AdjustmentValue.Null) return proto.nullable
            if (field == AdjustmentField.CURVE) return runCatching { curve(value) }.isSuccess
            if (field == AdjustmentField.CURVE_PARAMETRIC) return runCatching { parametricCurve(value) }.isSuccess
            if (field == AdjustmentField.HDR_LOOK) return value.hdrLook() != null
            if (field == AdjustmentField.HDR_CAMERA_DEVELOPMENT) return value.hdrCameraDevelopment() != null
            if (field == AdjustmentField.POINT_COLOR) return value.pointColor() != null
            if (field == AdjustmentField.SELECTIVE_COLOR) return value.selectiveColor() != null
            if (field == AdjustmentField.BW_MIXER) return value.bwMixerWeights() != null
            if (field == AdjustmentField.OPTICAL_DIFFUSION) return value.isValidOpticalDiffusion()
            if (field == AdjustmentField.FILM_EMULSION) return value.isValidFilmEmulsion()
            if (field.gradingZone != null || field == AdjustmentField.GRADING_GLOBAL) {
                val wheel = value.objectValue ?: return false
                val allowed = setOf("hue", "saturation", "luminance")
                if (!wheel.keys.containsAll(setOf("hue", "saturation")) || !allowed.containsAll(wheel.keys)) return false
                val luminance = if ("luminance" in wheel.keys) (wheel["luminance"]?.number ?: return false) else 0.0
                return ColorGradingWheel.valid(wheel["hue"]?.number ?: return false, wheel["saturation"]?.number ?: return false, luminance)
            }
            if (field == AdjustmentField.LOOK) {
                val look = value.objectValue ?: return false
                val sub = AdjustmentFieldSpec.SubFields.LookReference
                if (look.keys != proto.objectKeys.toSet()) return false
                val kind = look["kind"]?.text ?: return false
                if (kind !in sub.allowedKinds) return false
                if (kind == sub.idNullableWhenKind) return look["id"] == AdjustmentValue.Null
                val id = look["id"]?.text ?: return false
                return id.isNotEmpty() && '/' !in id && '\\' !in id && id !in setOf(".", "..")
            }
            if (field == AdjustmentField.WAVELET_DENOISE) {
                val wavelet = value.objectValue ?: return false
                val sub = AdjustmentFieldSpec.SubFields.WaveletDenoise
                return wavelet.keys == proto.objectKeys.toSet() &&
                    wavelet["enabled"]?.boolean != null &&
                    wavelet["preset"]?.text in sub.allowedPresets &&
                    wavelet["luma"]?.number?.let { it.isFinite() && it in sub.lumaMin..sub.lumaMax } == true &&
                    wavelet["chroma"]?.number?.let { it.isFinite() && it in sub.chromaMin..sub.chromaMax } == true &&
                    wavelet["coarse"]?.number?.let { it.isFinite() && it in sub.coarseMin..sub.coarseMax } == true
            }
            return when (proto.valueType) {
                AdjustmentProtocolValueType.BOOLEAN -> value.boolean != null
                AdjustmentProtocolValueType.STRING -> {
                    val text = value.text ?: return false
                    if (proto.nonEmpty && text.isEmpty()) return false
                    proto.allowedStringValues.isEmpty() || text in proto.allowedStringValues
                }
                AdjustmentProtocolValueType.INTEGER -> {
                    val number = value.number ?: return false
                    if (!number.isFinite() || number != number.toInt().toDouble()) return false
                    val rangeOk = proto.doubleRange?.let { number in it } ?: true
                    val allowedOk = proto.allowedIntValues.isEmpty() || number.toInt() in proto.allowedIntValues
                    rangeOk && allowedOk
                }
                AdjustmentProtocolValueType.NUMBER -> {
                    val number = value.number ?: return false
                    if (!number.isFinite()) return false
                    val minOk = proto.min?.let { if (proto.exclusiveMin) number > it else number >= it } ?: true
                    val maxOk = proto.max?.let { number <= it } ?: true
                    minOk && maxOk
                }
                AdjustmentProtocolValueType.OBJECT -> false
            }
        }
        internal fun curve(value: AdjustmentValue): ToneCurveSettings {
            val obj = jsonValue(value) as JSONObject
            val keys = obj.keys().asSequence().toSet()
            require(keys.containsAll(setOf("mode", "points")) && keys.all { it in setOf("mode", "points", "channels") })
            return ToneCurveSettings.decode(obj)
        }
        internal fun curveValue(curve: ToneCurveSettings): AdjustmentValue = decodeValue(
            curve.master.json().also {
                if (curve.hasChannelCurves) it.put("channels", curve.channels.json())
            }
        )
        internal fun parametricCurve(value: AdjustmentValue): ToneCurveParametric = ToneCurveParametric.decode(jsonValue(value) as JSONObject)
        internal fun parametricCurveValue(parametric: ToneCurveParametric): AdjustmentValue = decodeValue(parametric.json())
        internal fun decodeJsonObject(json: String): AdjustmentValue = decodeValue(JSONObject(json))
        internal fun encodeJsonObject(value: AdjustmentValue): String = (jsonValue(value) as JSONObject).toString()
    }
}

internal fun AdjustmentValue.hdrCameraDevelopment(): HDRCameraDevelopmentSettings? {
    val camera = objectValue ?: return null
    val sub = AdjustmentFieldSpec.SubFields.HDRCameraDevelopment
    val expectedKeys = AdjustmentFieldSpec.Fields.HDR_CAMERA_DEVELOPMENT.protocol.objectKeys.toSet()
    val version = camera["version"]?.number
    if (camera.keys != expectedKeys || version == null || version != version.toInt().toDouble() ||
        version.toInt() !in sub.allowedVersions) return null
    val mode = camera["white_balance_mode"]?.text
    val exposure = camera["exposure_reference"]?.text
    val temperature = camera["temperature"]?.number ?: return null
    val tint = camera["tint"]?.number ?: return null
    val fbdd = camera["fbdd_level"]?.number ?: return null
    if (mode !in sub.allowedWhiteBalanceModes || exposure !in sub.allowedExposureReferences ||
        fbdd != fbdd.toInt().toDouble() || fbdd.toInt() !in sub.allowedFbddLevels) return null
    if (mode == "as_shot" && (temperature != sub.asShotTemperature || tint != sub.asShotTint) ||
        mode == "temperature" && (temperature !in sub.temperatureMin..sub.temperatureMax || tint !in sub.tintMin..sub.tintMax)) return null
    return HDRCameraDevelopmentSettings(mode == "temperature", temperature.toFloat().canonicalZero(), tint.toFloat().canonicalZero(),
        exposure == "sensor", fbdd.toInt())
}

internal fun AdjustmentValue.hdrLook(): HDRLookSettings? {
    if (this == AdjustmentValue.Null) return HDRLookSettings()
    val look = objectValue ?: return null
    val sub = AdjustmentFieldSpec.SubFields.HDRLook
    if (look.keys != AdjustmentFieldSpec.Fields.HDR_LOOK.protocol.objectKeys.toSet()) return null
    val name = look["name"]?.text ?: return null
    val sha256 = look["sha256"]?.text ?: return null
    val strength = look["strength"]?.number?.takeIf { it in sub.strengthMin..sub.strengthMax } ?: return null
    return runCatching { HDRLookSettings(sha256, name, strength.toFloat()) }.getOrNull()
}

private val POINT_COLOR_SWATCH_KEYS = setOf(
    "src_hue", "src_saturation", "src_luminance",
    "hue_shift", "saturation_shift", "luminance_shift",
    "range", "hue_range", "sat_range", "lum_range", "variance", "enabled",
)

internal fun AdjustmentValue.pointColor(): PointColorSettings? {
    val obj = objectValue ?: return null
    val sf = AdjustmentFieldSpec.SubFields.PointColor
    if (obj.keys != AdjustmentFieldSpec.Fields.COLOR_POINT_COLOR.protocol.objectKeys.toSet()) return null
    val rawList = (obj["swatches"] as? AdjustmentValue.Array)?.value ?: return null
    if (rawList.size > sf.maxSwatches) return null
    val parsed = rawList.map { item ->
        val sw = item.objectValue ?: return null
        if (sw.keys != POINT_COLOR_SWATCH_KEYS) return null
        val srcHue = sw["src_hue"]?.number ?: return null
        val srcSat = sw["src_saturation"]?.number ?: return null
        val srcLum = sw["src_luminance"]?.number ?: return null
        val hueShift = sw["hue_shift"]?.number ?: return null
        val satShift = sw["saturation_shift"]?.number ?: return null
        val lumShift = sw["luminance_shift"]?.number ?: return null
        val range = sw["range"]?.number ?: return null
        val hueRange = sw["hue_range"]?.number ?: return null
        val satRange = sw["sat_range"]?.number ?: return null
        val lumRange = sw["lum_range"]?.number ?: return null
        val variance = sw["variance"]?.number ?: return null
        val enabled = sw["enabled"]?.boolean ?: return null
        runCatching {
            PointColorSwatch(
                srcHue.toFloat(), srcSat.toFloat(), srcLum.toFloat(),
                hueShift.toFloat(), satShift.toFloat(), lumShift.toFloat(),
                range.toFloat(), hueRange.toFloat(), satRange.toFloat(), lumRange.toFloat(),
                variance.toFloat(), enabled,
            )
        }.getOrNull() ?: return null
    }
    return runCatching { PointColorSettings(parsed) }.getOrNull()
}

internal fun PointColorSettings.toAdjustmentValue(): AdjustmentValue = AdjustmentValue.Object(
    mapOf("swatches" to AdjustmentValue.Array(swatches.map { s ->
        AdjustmentValue.Object(mapOf(
            "src_hue" to AdjustmentValue.Number(s.srcHue.toDouble()),
            "src_saturation" to AdjustmentValue.Number(s.srcSaturation.toDouble()),
            "src_luminance" to AdjustmentValue.Number(s.srcLuminance.toDouble()),
            "hue_shift" to AdjustmentValue.Number(s.hueShift.toDouble()),
            "saturation_shift" to AdjustmentValue.Number(s.saturationShift.toDouble()),
            "luminance_shift" to AdjustmentValue.Number(s.luminanceShift.toDouble()),
            "range" to AdjustmentValue.Number(s.range.toDouble()),
            "hue_range" to AdjustmentValue.Number(s.hueRange.toDouble()),
            "sat_range" to AdjustmentValue.Number(s.satRange.toDouble()),
            "lum_range" to AdjustmentValue.Number(s.lumRange.toDouble()),
            "variance" to AdjustmentValue.Number(s.variance.toDouble()),
            "enabled" to AdjustmentValue.Boolean(s.enabled),
        ))
    }))
)

internal fun AdjustmentValue.selectiveColor(): SelectiveColorSettings? {
    val obj = objectValue ?: return null
    val sf = AdjustmentFieldSpec.SubFields.SelectiveColor
    if (obj.keys != AdjustmentFieldSpec.Fields.COLOR_SELECTIVE_COLOR.protocol.objectKeys.toSet()) return null
    val methodStr = obj["method"]?.text ?: return null
    if (methodStr !in sf.allowedMethods) return null
    val method = runCatching { SelectiveColorMethod.fromWire(methodStr) }.getOrNull() ?: return null
    val bandsObj = obj["bands"]?.objectValue ?: return null
    if (bandsObj.keys != sf.allowedBands.toSet()) return null
    val compKeys = sf.allowedComponents.toSet()
    fun band(name: String): SelectiveColorBand? {
        val b = bandsObj[name]?.objectValue ?: return null
        if (b.keys != compKeys) return null
        val c = b["cyan"]?.number ?: return null
        val m = b["magenta"]?.number ?: return null
        val y = b["yellow"]?.number ?: return null
        val k = b["black"]?.number ?: return null
        return runCatching { SelectiveColorBand(c.toFloat(), m.toFloat(), y.toFloat(), k.toFloat()) }.getOrNull()
    }
    val bands = SelectiveColorBands(
        reds = band("reds") ?: return null, yellows = band("yellows") ?: return null,
        greens = band("greens") ?: return null, cyans = band("cyans") ?: return null,
        blues = band("blues") ?: return null, magentas = band("magentas") ?: return null,
        whites = band("whites") ?: return null, neutrals = band("neutrals") ?: return null,
        blacks = band("blacks") ?: return null,
    )
    return SelectiveColorSettings(method, bands)
}

internal fun SelectiveColorSettings.toAdjustmentValue(): AdjustmentValue = AdjustmentValue.Object(
    mapOf(
        "method" to AdjustmentValue.Text(method.wireValue),
        "bands" to AdjustmentValue.Object(bands.asMap().mapValues { (_, b) ->
            AdjustmentValue.Object(mapOf(
                "cyan" to AdjustmentValue.Number(b.cyan.toDouble()),
                "magenta" to AdjustmentValue.Number(b.magenta.toDouble()),
                "yellow" to AdjustmentValue.Number(b.yellow.toDouble()),
                "black" to AdjustmentValue.Number(b.black.toDouble()),
            ))
        }),
    )
)

internal fun AdjustmentValue.bwMixerWeights(): BwMixerWeights? {
    val obj = objectValue ?: return null
    val sf = AdjustmentFieldSpec.SubFields.BwMixer
    if (obj.keys != sf.allowedChannels.toSet()) return null
    val r = obj["red"]?.number ?: return null
    val o = obj["orange"]?.number ?: return null
    val y = obj["yellow"]?.number ?: return null
    val g = obj["green"]?.number ?: return null
    val a = obj["aqua"]?.number ?: return null
    val b = obj["blue"]?.number ?: return null
    val p = obj["purple"]?.number ?: return null
    val m = obj["magenta"]?.number ?: return null
    return runCatching {
        BwMixerWeights(r.toFloat(), o.toFloat(), y.toFloat(), g.toFloat(), a.toFloat(), b.toFloat(), p.toFloat(), m.toFloat())
    }.getOrNull()
}

internal fun BwMixerWeights.toAdjustmentValue(): AdjustmentValue = AdjustmentValue.Object(
    asMap().mapValues { (_, v) -> AdjustmentValue.Number(v.toDouble()) }
)

private val ANALOG_DIFFUSION_KEYS = setOf(
    "enabled", "family", "preset", "intensity", "focal_mm",
    "edge_mode", "edge_gain", "highlight_boost_ev", "highlight_recovery",
)
private val ANALOG_DIFFUSION_HR_KEYS = setOf("enabled", "radius", "saturation", "clip_start")
private val ANALOG_DIFFUSION_EDGE_MODES = setOf("mirrored", "repeated", "vignette")

private val ANALOG_FILM_KEYS = setOf(
    "enabled", "stock", "print_profile", "format", "strength",
    "exposure_ev", "halation", "grain", "lab", "acutance", "output_mode", "negative_scan",
)
private val ANALOG_FILM_FORMATS = setOf("8mm", "16mm", "35mm", "135", "120", "645", "65mm", "6x7", "4x5")
private val ANALOG_OUTPUT_MODES = setOf("print", "negative_scan")
private val ANALOG_SCAN_AUTOWB_MODES = setOf("off", "smaller_cast")
private val ANALOG_HALATION_KEYS = setOf("enabled", "amount", "threshold_ev", "radius_scale", "amber_ratio")
private val ANALOG_GRAIN_KEYS = setOf("enabled", "amount", "iso", "chroma_coupling", "exposure_coupling", "seed")
private val ANALOG_LAB_KEYS = setOf("vibrance", "density", "separation")
private val ANALOG_ACUTANCE_KEYS = setOf("enabled", "amount", "radius", "ringing")
private val ANALOG_NEG_SCAN_KEYS = setOf(
    "red_nm", "green_nm", "blue_nm", "bandwidth_nm",
    "auto_wb", "exposure_ev", "contrast", "cyan", "magenta", "yellow",
)

private fun Map<String, AdjustmentValue>.validOptNum(key: String, min: Double, max: Double, allowNull: Boolean = false): Boolean {
    val v = this[key] ?: return true
    if (allowNull && v == AdjustmentValue.Null) return true
    val n = v.number ?: return false
    return n.isFinite() && n in min..max
}

private fun Map<String, AdjustmentValue>.validOptBool(key: String): Boolean {
    val v = this[key] ?: return true
    return v.boolean != null
}

private fun Map<String, AdjustmentValue>.validOptNonEmptyStr(key: String): Boolean {
    val v = this[key] ?: return true
    val s = v.text ?: return false
    return s.isNotEmpty()
}

internal fun AdjustmentValue.isValidOpticalDiffusion(): Boolean {
    if (this == AdjustmentValue.Null) return true
    val obj = objectValue ?: return false
    if ("enabled" !in obj || !ANALOG_DIFFUSION_KEYS.containsAll(obj.keys)) return false
    if (obj["enabled"]?.boolean == null) return false
    if (!obj.validOptNonEmptyStr("family") || !obj.validOptNonEmptyStr("preset")) return false
    if (!obj.validOptNum("intensity", 0.0, 3.0)) return false
    if (!obj.validOptNum("focal_mm", 12.0, 300.0, allowNull = true)) return false
    obj["edge_mode"]?.let { if (it.text !in ANALOG_DIFFUSION_EDGE_MODES) return false }
    if (!obj.validOptNum("edge_gain", 0.0, 3.0)) return false
    if (!obj.validOptNum("highlight_boost_ev", 0.0, 4.0)) return false
    obj["highlight_recovery"]?.let { hrVal ->
        val hr = hrVal.objectValue ?: return false
        if (!ANALOG_DIFFUSION_HR_KEYS.containsAll(hr.keys)) return false
        if (!hr.validOptBool("enabled")) return false
        if (!hr.validOptNum("radius", 1.0, 32.0)) return false
        if (!hr.validOptNum("saturation", 0.0, 3.0)) return false
        if (!hr.validOptNum("clip_start", 0.5, 8.0)) return false
    }
    return true
}

internal fun AdjustmentValue.isValidFilmEmulsion(): Boolean {
    if (this == AdjustmentValue.Null) return true
    val obj = objectValue ?: return false
    if ("enabled" !in obj || !ANALOG_FILM_KEYS.containsAll(obj.keys)) return false
    if (obj["enabled"]?.boolean == null) return false
    if (!obj.validOptNonEmptyStr("stock") || !obj.validOptNonEmptyStr("print_profile")) return false
    obj["format"]?.let { if (it.text !in ANALOG_FILM_FORMATS) return false }
    if (!obj.validOptNum("strength", 0.0, 1.0)) return false
    if (!obj.validOptNum("exposure_ev", -4.0, 4.0)) return false
    obj["halation"]?.let { hVal ->
        val h = hVal.objectValue ?: return false
        if (!ANALOG_HALATION_KEYS.containsAll(h.keys)) return false
        if (!h.validOptBool("enabled")) return false
        if (!h.validOptNum("amount", 0.0, 2.5)) return false
        if (!h.validOptNum("threshold_ev", -1.0, 5.0)) return false
        if (!h.validOptNum("radius_scale", 0.25, 4.0)) return false
        if (!h.validOptNum("amber_ratio", 0.0, 1.0)) return false
    }
    obj["grain"]?.let { gVal ->
        val g = gVal.objectValue ?: return false
        if (!ANALOG_GRAIN_KEYS.containsAll(g.keys)) return false
        if (!g.validOptBool("enabled")) return false
        if (!g.validOptNum("amount", 0.0, 2.5)) return false
        if (!g.validOptNum("iso", 0.0, 6400.0, allowNull = true)) return false
        if (!g.validOptNum("chroma_coupling", 0.0, 1.0, allowNull = true)) return false
        if (!g.validOptNum("exposure_coupling", 0.0, 2.0)) return false
        g["seed"]?.takeUnless { it == AdjustmentValue.Null }?.let { seedVal ->
            val n = seedVal.number ?: return false
            if (!n.isFinite() || n != kotlin.math.floor(n) || n < 0.0 || n > 4294967295.0) return false
        }
    }
    obj["lab"]?.let { lVal ->
        val l = lVal.objectValue ?: return false
        if (!ANALOG_LAB_KEYS.containsAll(l.keys)) return false
        if (!l.validOptNum("vibrance", -1.0, 1.0)) return false
        if (!l.validOptNum("density", -1.0, 1.0)) return false
        if (!l.validOptNum("separation", -1.0, 1.0)) return false
    }
    obj["acutance"]?.let { aVal ->
        val a = aVal.objectValue ?: return false
        if (!ANALOG_ACUTANCE_KEYS.containsAll(a.keys)) return false
        if (!a.validOptBool("enabled")) return false
        if (!a.validOptNum("amount", 0.0, 1.5)) return false
        if (!a.validOptNum("radius", 0.4, 6.0)) return false
        if (!a.validOptNum("ringing", 0.0, 1.0)) return false
    }
    obj["output_mode"]?.let { if (it.text !in ANALOG_OUTPUT_MODES) return false }
    obj["negative_scan"]?.let { nsVal ->
        val ns = nsVal.objectValue ?: return false
        if (!ANALOG_NEG_SCAN_KEYS.containsAll(ns.keys)) return false
        if (!ns.validOptNum("red_nm", 590.0, 700.0)) return false
        if (!ns.validOptNum("green_nm", 500.0, 590.0)) return false
        if (!ns.validOptNum("blue_nm", 410.0, 495.0)) return false
        if (!ns.validOptNum("bandwidth_nm", 10.0, 100.0)) return false
        ns["auto_wb"]?.let { if (it.text !in ANALOG_SCAN_AUTOWB_MODES) return false }
        if (!ns.validOptNum("exposure_ev", -4.0, 4.0)) return false
        if (!ns.validOptNum("contrast", 0.5, 2.0)) return false
        if (!ns.validOptNum("cyan", -1.0, 1.0)) return false
        if (!ns.validOptNum("magenta", -1.0, 1.0)) return false
        if (!ns.validOptNum("yellow", -1.0, 1.0)) return false
    }
    return true
}
