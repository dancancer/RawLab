package com.rawlab.android.settings

import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.text.Normalizer

enum class EditSnapshotRendition(val wireValue: String) {
    SDR("sdr"),
    HDR("hdr");

    companion object {
        fun fromWire(value: String?): EditSnapshotRendition? = when (value) {
            "sdr" -> SDR
            "hdr" -> HDR
            else -> null
        }

        fun forEdits(edits: EditSettings): EditSnapshotRendition =
            if (edits.isHDREditing) HDR else SDR
    }
}

enum class EditSnapshotFailure {
    EMPTY_NAME,
    DUPLICATE_NAME,
    NOT_FOUND,
    CORRUPT_OR_QUARANTINED,
    INVALID_PAYLOAD,
    RENDITION_MISMATCH,
    UNSUPPORTED,
    STORE_IO,
}

class EditSnapshotException(
    val reason: EditSnapshotFailure,
    override val message: String? = reason.name,
    cause: Throwable? = null,
) : IOException(message, cause)

data class EditSnapshot(
    val snapshotId: String,
    val photoKey: String,
    val rendition: EditSnapshotRendition,
    val name: String,
    val schemaVersion: Int,
    val payloadJson: String,
    val createdAt: Long,
    val updatedAt: Long,
) {
    fun decodeSettings(tolerateTier1Unknowns: Boolean = true): EditSettings {
        val obj = try {
            JSONObject(payloadJson)
        } catch (err: Throwable) {
            throw EditSnapshotException(
                EditSnapshotFailure.INVALID_PAYLOAD,
                "Invalid snapshot JSON payload",
                err,
            )
        }
        return try {
            CanonicalStateCodec.decodeStateJson(obj, tolerateTier1Unknowns = tolerateTier1Unknowns)
        } catch (err: EditSnapshotException) {
            throw err
        } catch (err: Throwable) {
            throw EditSnapshotException(
                EditSnapshotFailure.INVALID_PAYLOAD,
                err.message ?: "Invalid snapshot settings payload",
                err,
            )
        }
    }

    /**
     * Produces the target [EditSettings] when applying this snapshot onto [currentEdits].
     * - Enforces rendition parity ([EditSnapshotFailure.RENDITION_MISMATCH]).
     * - Applying an SDR snapshot preserves any dormant HDR record (`hdr.mode == SDR`) and decode version.
     * - Applying an HDR snapshot preserves dormant `sdrSnapshot` and aligns top-level mirrored fields.
     */
    fun applyOnto(currentEdits: EditSettings): EditSettings {
        val currentRendition = EditSnapshotRendition.forEdits(currentEdits)
        if (currentRendition != rendition) {
            throw EditSnapshotException(
                EditSnapshotFailure.RENDITION_MISMATCH,
                "Snapshot rendition '${rendition.wireValue}' does not match active mode '${currentRendition.wireValue}'",
            )
        }
        val decoded = decodeSettings(tolerateTier1Unknowns = true)
        return when (rendition) {
            EditSnapshotRendition.SDR -> {
                if (decoded.isHDREditing) {
                    throw EditSnapshotException(
                        EditSnapshotFailure.INVALID_PAYLOAD,
                        "SDR snapshot unexpectedly contains active HDR mode",
                    )
                }
                val dormantHdr = currentEdits.hdr?.copy(mode = HDRMode.SDR)
                decoded.copy(
                    hdr = dormantHdr,
                    sdrSnapshot = null,
                    proRAWDecodeVersion = decoded.proRAWDecodeVersion ?: currentEdits.proRAWDecodeVersion,
                ).canonicalZeros()
            }
            EditSnapshotRendition.HDR -> {
                val hdrSettings = decoded.hdr?.copy(mode = HDRMode.HDR)
                    ?: throw EditSnapshotException(
                        EditSnapshotFailure.INVALID_PAYLOAD,
                        "HDR snapshot is missing HDR settings block",
                    )
                decoded.copy(
                    exposure = hdrSettings.exposure,
                    temperature = hdrSettings.temperature,
                    tint = hdrSettings.tint,
                    contrast = 1f + hdrSettings.contrast / 100f,
                    highlights = (-hdrSettings.highlights / 100f).canonicalZero(),
                    shadows = hdrSettings.shadows / 100f,
                    saturation = 1f + hdrSettings.saturation / 100f,
                    geometry = hdrSettings.geometry,
                    hdr = hdrSettings,
                    sdrSnapshot = currentEdits.sdrSnapshot,
                    proRAWDecodeVersion = decoded.proRAWDecodeVersion ?: currentEdits.proRAWDecodeVersion,
                ).canonicalZeros()
            }
        }
    }

    companion object {
        const val CANONICAL_SCHEMA_VERSION = 23

        fun normalizedName(rawName: String): String =
            Normalizer.normalize(rawName.trim { ch ->
                val c = ch.code
                c in 0x0009..0x000D || c == 0x0020 || c == 0x0085 || c == 0x00A0 ||
                    c == 0x1680 || c in 0x2000..0x200B || c == 0x2028 || c == 0x2029 ||
                    c == 0x202F || c == 0x205F || c == 0x3000
            }, Normalizer.Form.NFC)

        internal fun encodeSnapshotPayloadJson(edits: EditSettings, rendition: EditSnapshotRendition): String {
            val sanitized = when (rendition) {
                EditSnapshotRendition.SDR -> edits.copy(hdr = null, sdrSnapshot = null).canonicalZeros()
                EditSnapshotRendition.HDR -> {
                    require(edits.isHDREditing) { "HDR snapshot requires active HDR editing mode" }
                    edits.copy(sdrSnapshot = null).synchronizeHDR().canonicalZeros()
                }
            }
            val recordJson = CanonicalStateCodec.encodeRecordJson(sanitized, existingUnknownSlices = null)
            return JSONObject(recordJson).getJSONObject("state").toString()
        }

        internal fun fromJson(obj: JSONObject): EditSnapshot {
            val renditionWire = obj.getString("rendition")
            val rendition = EditSnapshotRendition.fromWire(renditionWire)
                ?: throw EditSnapshotException(
                    EditSnapshotFailure.INVALID_PAYLOAD,
                    "Unknown snapshot rendition: $renditionWire",
                )
            return EditSnapshot(
                snapshotId = obj.getString("snapshot_id"),
                photoKey = obj.getString("photo_key"),
                rendition = rendition,
                name = obj.getString("name"),
                schemaVersion = obj.getInt("schema_version"),
                payloadJson = obj.getJSONObject("payload").toString(),
                createdAt = obj.getLong("created_at"),
                updatedAt = obj.getLong("updated_at"),
            )
        }
    }
}

data class QuarantinedSnapshot(
    val snapshotId: String,
    val photoKey: String,
    val rendition: EditSnapshotRendition?,
    val name: String?,
    val reason: String,
    val rawUnusableBlob: String,
) {
    companion object {
        internal fun fromJson(obj: JSONObject): QuarantinedSnapshot = QuarantinedSnapshot(
            snapshotId = obj.optString("snapshot_id", ""),
            photoKey = obj.optString("photo_key", ""),
            rendition = EditSnapshotRendition.fromWire(obj.optString("rendition", "")),
            name = obj.opt("name")?.let { it as? String }?.takeIf { it.isNotEmpty() },
            reason = obj.optString("reason", "corrupt"),
            rawUnusableBlob = obj.optString("raw_unusable_blob", ""),
        )
    }
}

data class EditSnapshotListResult(
    val photoKey: String,
    val renditionFilter: EditSnapshotRendition?,
    val snapshots: List<EditSnapshot> = emptyList(),
    val quarantined: List<QuarantinedSnapshot> = emptyList(),
    val notifySequence: Long = 0L,
) {
    companion object {
        internal fun fromJson(json: String, notifySequence: Long): EditSnapshotListResult {
            val root = JSONObject(json)
            val photoKey = root.getString("photo_key")
            val filter = root.opt("rendition")?.let { it as? String }?.let { EditSnapshotRendition.fromWire(it) }
            val healthyArr: JSONArray? = root.optJSONArray("snapshots")
            val quarantinedArr: JSONArray? = root.optJSONArray("quarantined")
            val snapshots = ArrayList<EditSnapshot>(healthyArr?.length() ?: 0)
            if (healthyArr != null) {
                for (i in 0 until healthyArr.length()) {
                    snapshots += EditSnapshot.fromJson(healthyArr.getJSONObject(i))
                }
            }
            val quarantined = ArrayList<QuarantinedSnapshot>(quarantinedArr?.length() ?: 0)
            if (quarantinedArr != null) {
                for (i in 0 until quarantinedArr.length()) {
                    quarantined += QuarantinedSnapshot.fromJson(quarantinedArr.getJSONObject(i))
                }
            }
            return EditSnapshotListResult(
                photoKey = photoKey,
                renditionFilter = filter,
                snapshots = snapshots,
                quarantined = quarantined,
                notifySequence = notifySequence,
            )
        }
    }
}
