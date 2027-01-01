package com.rawlab.android.engine

import android.content.Context
import com.rawlab.android.R
import org.json.JSONArray

enum class CameraInputProfileErrorCode(val code: Int) {
    OK(0),
    MALFORMED(1),
    TOO_LARGE(2),
    TRIPLE_ILLUMINANT(3),
    UNSUPPORTED_ILLUMINANT(4),
    INVALID_CALIBRATION(5),
    INVALID_TABLE(6),
    INVALID_TONE_CURVE(7),
    UNSUPPORTED_STAGES(8),
    CAMERA_MODEL_MISMATCH(9),
    UNSUPPORTED_SOURCE(10),
    UNSUPPORTED_PROCESSING_VERSION(11),
    NON_IDENTITY_DNG_CALIBRATION(12),
    DNG_VERSION_TOO_NEW(13);

    val stringResId: Int
        get() = when (this) {
            OK -> R.string.camera_input_profile_error_validation_failed
            MALFORMED -> R.string.camera_input_profile_error_malformed
            TOO_LARGE -> R.string.camera_input_profile_error_too_large
            TRIPLE_ILLUMINANT -> R.string.camera_input_profile_error_triple_illuminant
            UNSUPPORTED_ILLUMINANT -> R.string.camera_input_profile_error_unsupported_illuminant
            INVALID_CALIBRATION -> R.string.camera_input_profile_error_invalid_calibration
            INVALID_TABLE -> R.string.camera_input_profile_error_invalid_table
            INVALID_TONE_CURVE -> R.string.camera_input_profile_error_invalid_tone_curve
            UNSUPPORTED_STAGES -> R.string.camera_input_profile_error_unsupported_stages
            CAMERA_MODEL_MISMATCH -> R.string.camera_input_profile_error_camera_model_mismatch
            UNSUPPORTED_SOURCE -> R.string.camera_input_profile_error_unsupported_source
            UNSUPPORTED_PROCESSING_VERSION -> R.string.camera_input_profile_error_unsupported_processing_version
            NON_IDENTITY_DNG_CALIBRATION -> R.string.camera_input_profile_error_non_identity_dng_calibration
            DNG_VERSION_TOO_NEW -> R.string.camera_input_profile_error_dng_version_too_new
        }

    val fallbackMessage: String
        get() = when (this) {
            OK -> "相机配置文件校验失败。"
            MALFORMED -> "相机配置文件格式无效或已损坏。"
            TOO_LARGE -> "相机配置文件过大（上限 128 MB）。"
            TRIPLE_ILLUMINANT -> "暂不支持三光源（DNG 1.6）相机配置文件。"
            UNSUPPORTED_ILLUMINANT -> "相机配置文件包含不支持的标准光源。"
            INVALID_CALIBRATION -> "相机配置文件的色彩标定矩阵无效。"
            INVALID_TABLE -> "相机配置文件的色相饱和度表或外观表无效。"
            INVALID_TONE_CURVE -> "相机配置文件的色调曲线无效。"
            UNSUPPORTED_STAGES -> "相机配置文件包含暂不支持的处理阶段。"
            CAMERA_MODEL_MISMATCH -> "该相机配置文件与当前照片的相机型号不匹配。"
            UNSUPPORTED_SOURCE -> "当前照片不支持相机输入配置（仅支持普通三色 RAW）。"
            UNSUPPORTED_PROCESSING_VERSION -> "相机输入配置仅支持处理版本 v4 及以上。"
            NON_IDENTITY_DNG_CALIBRATION -> "当前 DNG 包含非单位相机校准矩阵，暂不支持相机输入配置。"
            DNG_VERSION_TOO_NEW -> "相机配置文件的 DNG 版本过高，暂不支持。"
        }

    fun localizedMessage(context: Context?): String =
        context?.getString(stringResId) ?: fallbackMessage

    companion object {
        fun fromCode(code: Int): CameraInputProfileErrorCode =
            entries.firstOrNull { it.code == code } ?: MALFORMED
    }
}

class CameraInputProfileNativeException(
    val status: Int,
    val errorCode: Int,
    message: String,
) : RuntimeException(message)

data class CameraInputProfileProbeNativeResult(
    val errorCode: Int,
    val calibrationCount: Int,
    val illuminant1: Int,
    val illuminant2: Int,
    val flags: Int,
    val matchesRaw: Boolean,
    val rawErrorCode: Int,
    val defaultBlackRender: Int,
    val baselineExposureOffset: Float,
    val sha256: String,
    val uniqueCameraModel: String,
    val profileName: String,
) {
    val parsedErrorCode: CameraInputProfileErrorCode
        get() = CameraInputProfileErrorCode.fromCode(errorCode)

    val parsedRawErrorCode: CameraInputProfileErrorCode
        get() = CameraInputProfileErrorCode.fromCode(rawErrorCode)
}

data class DngEmbeddedProfileEntry(
    val dngProfileIndex: Int,
    val profileName: String,
    val uniqueCameraModel: String,
    val sha256: String,
    val calibrationCount: Int,
    val illuminant1: Int,
    val illuminant2: Int,
    val hasForwardMatrix: Boolean,
    val hasHueSatMap: Boolean,
    val hasLookTable: Boolean,
    val hasToneCurve: Boolean,
) {
    val displayName: String
        get() {
            val trimmed = profileName.trim()
            return if (trimmed.isNotEmpty()) trimmed else "#${dngProfileIndex + 1}"
        }
}

object NativeCameraInputProfileBridge {
    init {
        System.loadLibrary("rawlab-jni")
    }

    @JvmStatic
    external fun probe(dcpPath: String, rawPath: String?): CameraInputProfileProbeNativeResult

    @JvmStatic
    external fun listDngEmbeddedProfiles(dngPath: String): String
}

interface CameraInputProfileNativeGateway {
    fun probe(dcpPath: String, rawPath: String?): CameraInputProfileProbeNativeResult
    fun listDngEmbeddedProfiles(dngPath: String): List<DngEmbeddedProfileEntry>
}

object DefaultCameraInputProfileNativeGateway : CameraInputProfileNativeGateway {
    override fun probe(dcpPath: String, rawPath: String?): CameraInputProfileProbeNativeResult =
        NativeCameraInputProfileBridge.probe(dcpPath, rawPath)

    override fun listDngEmbeddedProfiles(dngPath: String): List<DngEmbeddedProfileEntry> {
        val raw = NativeCameraInputProfileBridge.listDngEmbeddedProfiles(dngPath)
        val arr = JSONArray(raw)
        val out = ArrayList<DngEmbeddedProfileEntry>(arr.length())
        for (i in 0 until arr.length()) {
            val obj = arr.getJSONObject(i)
            out.add(
                DngEmbeddedProfileEntry(
                    dngProfileIndex = obj.optInt("dng_profile_index", i),
                    profileName = obj.optString("profile_name", ""),
                    uniqueCameraModel = obj.optString("unique_camera_model", ""),
                    sha256 = obj.optString("sha256", ""),
                    calibrationCount = obj.optInt("calibration_count", 0),
                    illuminant1 = obj.optInt("illuminant_1", 0),
                    illuminant2 = obj.optInt("illuminant_2", 0),
                    hasForwardMatrix = obj.optBoolean("has_forward_matrix", false),
                    hasHueSatMap = obj.optBoolean("has_hue_sat_map", false),
                    hasLookTable = obj.optBoolean("has_look_table", false),
                    hasToneCurve = obj.optBoolean("has_tone_curve", false),
                )
            )
        }
        return out
    }
}
