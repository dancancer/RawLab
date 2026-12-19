package com.rawlab.android.engine

import com.rawlab.android.R
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.settings.HDRCameraProfile
import java.io.File
import java.io.IOException

class HDRProcessingException internal constructor(
    val status: Int,
    val reason: Int,
    val field: Int,
    detailMessage: String,
) : IOException(detailMessage) {
    constructor(status: Int, reason: Int, field: Int) : this(status, reason, field, message(status, reason))

    companion object {
        const val STATUS_OUT_OF_MEMORY = 5
        const val REASON_OUT_OF_MEMORY = 10

        fun isOutOfMemory(error: Throwable): Boolean =
            error is OutOfMemoryError ||
                (error is HDRProcessingException &&
                    (error.status == STATUS_OUT_OF_MEMORY || error.reason == REASON_OUT_OF_MEMORY))

        private fun message(status: Int, reason: Int): String = when(reason) {
            2,3,4 -> AppStrings.text(R.string.hdr_unsupported)
            10 -> AppStrings.text(R.string.hdr_memory)
            11 -> AppStrings.text(R.string.hdr_output_failed)
            13 -> AppStrings.text(R.string.hdr_processing_cpu)
            16 -> AppStrings.text(R.string.hdr_not_hdr)
            18 -> AppStrings.text(R.string.collection_look_unavailable)
            19 -> AppStrings.text(R.string.hdr_camera_development_unavailable)
            21 -> AppStrings.text(if (status == 3) R.string.hdr_camera_profile_missing else R.string.hdr_camera_profile_invalid)
            else -> AppStrings.format(R.string.hdr_processing_failed,reason)
        }
    }
}

internal fun HDRCameraProfile.requireAsset(directory: File?): File =
    directory?.let { asset(it) }?.takeIf { it.isFile } ?: throw HDRProcessingException(3, 21, 11)
