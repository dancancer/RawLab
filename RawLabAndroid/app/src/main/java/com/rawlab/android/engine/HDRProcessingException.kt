package com.rawlab.android.engine

import com.rawlab.android.R
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.settings.HDRCameraProfile
import java.io.File
import java.io.IOException

class HDRProcessingException(
    val status: Int,
    val reason: Int,
    val field: Int,
    val neededBytes: Long?,
    val availableBytes: Long?,
    val neededLabel: String?,
    val availableLabel: String?,
) : IOException(describe(status, reason, neededLabel, availableLabel)
    ?: AppStrings.format(R.string.hdr_processing_failed, reason)) {
    /** 说得清原因时的文案；为 null 表示 [message] 里只有一个编号。 */
    val description: String? = describe(status, reason, neededLabel, availableLabel)

    constructor(status: Int, reason: Int, field: Int) : this(status, reason, field, null, null, null, null)

    constructor(
        status: Int,
        reason: Int,
        field: Int,
        hasMemoryShortfall: Boolean,
        neededBytes: Long,
        availableBytes: Long,
        neededLabel: String?,
        availableLabel: String?,
    ) : this(
        status = status,
        reason = reason,
        field = field,
        neededBytes = if (hasMemoryShortfall) neededBytes else null,
        availableBytes = if (hasMemoryShortfall) availableBytes else null,
        neededLabel = neededLabel?.takeIf { it.isNotEmpty() },
        availableLabel = availableLabel?.takeIf { it.isNotEmpty() },
    )

    companion object {
        const val STATUS_OUT_OF_MEMORY = 5
        const val REASON_OUT_OF_MEMORY = 10

        fun isOutOfMemory(error: Throwable): Boolean =
            error is OutOfMemoryError ||
                (error is HDRProcessingException &&
                    (error.status == STATUS_OUT_OF_MEMORY || error.reason == REASON_OUT_OF_MEMORY))

        private fun describe(
            status: Int,
            reason: Int,
            neededLabel: String?,
            availableLabel: String?,
        ): String? = when (reason) {
            2, 3, 4 -> AppStrings.text(R.string.hdr_unsupported)
            10 -> if (!neededLabel.isNullOrEmpty() && !availableLabel.isNullOrEmpty()) {
                AppStrings.format(R.string.hdr_memory_shortfall, neededLabel, availableLabel)
            } else {
                AppStrings.text(R.string.hdr_memory)
            }
            11 -> AppStrings.text(R.string.hdr_output_failed)
            13 -> AppStrings.text(R.string.hdr_processing_cpu)
            16 -> AppStrings.text(R.string.hdr_not_hdr)
            18 -> AppStrings.text(R.string.collection_look_unavailable)
            19 -> AppStrings.text(R.string.hdr_camera_development_unavailable)
            21 -> AppStrings.text(if (status == 3) R.string.hdr_camera_profile_missing else R.string.hdr_camera_profile_invalid)
            else -> null
        }
    }
}

internal fun HDRCameraProfile.requireAsset(directory: File?): File =
    directory?.let { asset(it) }?.takeIf { it.isFile } ?: throw HDRProcessingException(3, 21, 11)
