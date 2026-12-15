package com.rawlab.android.settings

enum class CameraInputProfileSource(val wireValue: String) {
    DCP_FILE("dcp_file"),
    DNG_EMBEDDED("dng_embedded");

    companion object {
        fun fromWireValue(value: String): CameraInputProfileSource? =
            entries.firstOrNull { it.wireValue == value }
    }
}

data class CameraInputProfileSettings(
    val source: CameraInputProfileSource,
    val sha256: String? = null,
    val dngProfileIndex: Int? = null,
    val profileName: String? = null,
    val uniqueCameraModel: String? = null,
    val hueSatMap: Boolean = true,
    val lookTable: Boolean = true,
    val toneCurve: Boolean = false,
) {
    val isValid: Boolean
        get() = when (source) {
            CameraInputProfileSource.DCP_FILE ->
                dngProfileIndex == null && sha256 != null && isValidLowerHexSha256(sha256)
            CameraInputProfileSource.DNG_EMBEDDED ->
                dngProfileIndex != null &&
                    dngProfileIndex in 0..MAX_DNG_PROFILE_INDEX &&
                    (sha256.isNullOrEmpty() || isValidLowerHexSha256(sha256))
        }

    val flagBitmask: Long
        get() {
            var flags = 0L
            if (hueSatMap) flags = flags or 1L
            if (lookTable) flags = flags or 2L
            if (toneCurve) flags = flags or 4L
            return flags
        }

    val displayName: String
        get() {
            val trimmed = profileName?.trim().orEmpty()
            if (trimmed.isNotEmpty()) return trimmed
            return when (source) {
                CameraInputProfileSource.DCP_FILE ->
                    sha256?.takeIf { it.isNotEmpty() }?.let { "DCP (${it.take(8)})" } ?: "DCP"
                CameraInputProfileSource.DNG_EMBEDDED ->
                    dngProfileIndex?.let { "#${it + 1}" } ?: "DNG"
            }
        }

    companion object {
        const val MAX_DNG_PROFILE_INDEX = 1024

        fun isValidLowerHexSha256(value: String): Boolean {
            if (value.length != 64) return false
            for (ch in value) {
                if (ch !in '0'..'9' && ch !in 'a'..'f') return false
            }
            return true
        }
    }
}
