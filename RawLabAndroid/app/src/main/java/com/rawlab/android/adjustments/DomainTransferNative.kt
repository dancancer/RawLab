package com.rawlab.android.adjustments

import com.rawlab.android.engine.DomainNative
import com.rawlab.android.engine.DomainNativeException
import org.json.JSONArray
import org.json.JSONObject

internal object DomainTransferNative {
    fun parseErrorBlob(raw: String?, fallback: String = "Native operation failed."): Pair<String, String> {
        if (raw.isNullOrBlank()) return "" to fallback
        return runCatching {
            val doc = JSONObject(raw)
            val reason = if (doc.has("reason") && !doc.isNull("reason")) doc.optString("reason", "") else ""
            val msg = if (doc.has("message") && !doc.isNull("message")) doc.optString("message", fallback) else raw
            reason to msg
        }.getOrElse { "" to raw }
    }

    fun mapTransferException(error: DomainNativeException): AdjustmentTransferException {
        val (reason, message) = parseErrorBlob(error.message)
        val failure = when (reason) {
            "unsupported_version" -> AdjustmentFailure.UNSUPPORTED_VERSION
            "empty_scope" -> AdjustmentFailure.EMPTY_SCOPE
            "draft_requires_preflight" -> AdjustmentFailure.DRAFT
            "incompatible" -> AdjustmentFailure.INCOMPATIBLE
            "missing_look" -> AdjustmentFailure.MISSING_LOOK
            "unrepresentable" -> AdjustmentFailure.UNREPRESENTABLE
            else -> AdjustmentFailure.INVALID_PAYLOAD
        }
        return AdjustmentTransferException(failure, message)
    }

    fun validatePayloadJson(json: String): String = try {
        DomainNative.nativeTransferValidateJson(json)
    } catch (e: DomainNativeException) {
        throw mapTransferException(e)
    }

    fun captureTransferJson(requestJson: String): String = try {
        DomainNative.nativeTransferCaptureJson(requestJson)
    } catch (e: DomainNativeException) {
        throw mapTransferException(e)
    }

    fun captureHdrBatchJson(requestJson: String): String = try {
        DomainNative.nativeTransferHdrCaptureJson(requestJson)
    } catch (e: DomainNativeException) {
        throw mapTransferException(e)
    }

    fun prepareTransferJson(payloadJson: String, targetJson: String): String = try {
        DomainNative.nativeTransferPrepareJson(payloadJson, targetJson)
    } catch (e: DomainNativeException) {
        throw mapTransferException(e)
    }

    fun prepareHdrTransferJson(payloadJson: String, targetJson: String, cameraRaw: Boolean): String = try {
        DomainNative.nativeTransferHdrPrepareJson(payloadJson, targetJson, cameraRaw)
    } catch (e: DomainNativeException) {
        throw mapTransferException(e)
    }

    fun hdrLegacyPayloadJson(payloadJson: String): String = try {
        DomainNative.nativeTransferHdrLegacyPayloadJson(payloadJson)
    } catch (e: DomainNativeException) {
        throw mapTransferException(e)
    }

    fun summarizePayloadJson(payloadJson: String): String = try {
        DomainNative.nativeTransferSummarizeJson(payloadJson)
    } catch (e: DomainNativeException) {
        throw mapTransferException(e)
    }

    fun scaleRefinementJson(fieldId: String, valueJson: String, strength: Double): String = try {
        DomainNative.nativeTransferRefinementScaleJson(fieldId, valueJson, strength)
    } catch (e: DomainNativeException) {
        throw mapTransferException(e)
    }

    fun jsonFromValue(value: AdjustmentValue): Any = when (value) {
        is AdjustmentValue.Number -> value.value
        is AdjustmentValue.Text -> value.value
        is AdjustmentValue.Boolean -> value.value
        is AdjustmentValue.Object -> JSONObject().also { obj ->
            value.value.forEach { (k, v) -> obj.put(k, jsonFromValue(v)) }
        }
        is AdjustmentValue.Array -> JSONArray(value.value.map { jsonFromValue(it) })
        AdjustmentValue.Null -> JSONObject.NULL
    }

    fun valuesJsonObject(values: Map<AdjustmentField, AdjustmentValue>): JSONObject =
        JSONObject().also { obj ->
            values.forEach { (field, value) -> obj.put(field.id, jsonFromValue(value)) }
        }
}
