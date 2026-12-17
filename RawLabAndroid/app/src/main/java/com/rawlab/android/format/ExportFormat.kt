package com.rawlab.android.format

enum class ExportFormat(
    val extension: String,
    val mimeType: String,
    val nativeValue: Int,
    val allowsGallery: Boolean,
) {
    JPEG("jpg", "image/jpeg", 0, true),
    HDR_JPEG("jpg", "image/jpeg", -1, true),
    PNG("png", "image/png", 1, true),
    TIFF("tif", "image/tiff", 5, true),
    DNG("dng", "image/x-adobe-dng", 4, false),
    ;

    val suffix: String get() = ".${extension}"
    val supportsTiffCompression: Boolean get() = this == TIFF
    val supportsExportColorSpace: Boolean get() = this != HDR_JPEG && this != DNG
    val supportsJpegQuality: Boolean get() = this == JPEG || this == HDR_JPEG
    val supportsJpegSizeEstimation: Boolean get() = this == JPEG || this == HDR_JPEG
    val usesHdrJpegSizeEstimation: Boolean get() = this == HDR_JPEG

    fun resolveJpegSizeEstimateInput(
        hdrEditing: Boolean,
        selectedColorSpace: ExportColorSpace,
    ): JpegSizeEstimateInput = JpegSizeEstimateInput(
        isHdr = usesHdrJpegSizeEstimation,
        colorSpace = if (!hdrEditing && supportsExportColorSpace) selectedColorSpace else ExportColorSpace.SRGB,
    )

    companion object {
        fun available(hdrEditing: Boolean) = entries.filter {
            (!hdrEditing || it != TIFF) && (it != HDR_JPEG || hdrEditing)
        }

        fun fromNativeValue(value: Int): ExportFormat = entries.firstOrNull { it.nativeValue == value }
            ?: throw IllegalArgumentException("Unsupported export format: $value")

        fun fromPersisted(value: String?): ExportFormat = entries.firstOrNull {
            it.name.equals(value, ignoreCase = true) || it.extension.equals(value, ignoreCase = true)
        } ?: throw IllegalArgumentException("Unsupported export format: $value")
    }
}

enum class TiffCompression(val wireValue: String, val nativeValue: Int) {
    DEFLATE("deflate", 0),
    LZW("lzw", 1),
    ;

    companion object {
        fun fromWireValue(value: String?): TiffCompression = when (value?.lowercase()) {
            null, "", "deflate", "zip" -> DEFLATE
            "lzw" -> LZW
            else -> throw IllegalArgumentException("Unsupported TIFF compression: $value")
        }
    }
}

enum class ExportColorSpace(
    val wireValue: String,
    val nativeValue: Int,
    val exifColorSpaceTag: String,
) {
    SRGB("srgb", 0, "1"),
    DISPLAY_P3("display_p3", 1, "65535"),
    ADOBE_RGB("adobe_rgb", 2, "65535"),
    PROPHOTO_RGB("prophoto_rgb", 3, "65535"),
    ;

    companion object {
        fun available(hdrEditing: Boolean, format: ExportFormat? = null): List<ExportColorSpace> =
            if (hdrEditing || format?.supportsExportColorSpace == false) listOf(SRGB) else entries

        fun fromWireValue(value: String?): ExportColorSpace = when (value?.lowercase()) {
            null, "", "srgb" -> SRGB
            "display_p3" -> DISPLAY_P3
            "adobe_rgb" -> ADOBE_RGB
            "prophoto_rgb" -> PROPHOTO_RGB
            else -> throw IllegalArgumentException("Unsupported export color space: $value")
        }
    }
}

enum class OutputSharpening(val wireValue: String, val nativeValue: Int) {
    OFF("off", 0),
    LOW("low", 1),
    STANDARD("standard", 2),
    HIGH("high", 3),
    ;

    companion object {
        fun fromWireValue(value: String?): OutputSharpening = when (value) {
            null, "off" -> OFF
            "low" -> LOW
            "standard" -> STANDARD
            "high" -> HIGH
            else -> throw IllegalArgumentException("Unsupported output sharpening: $value")
        }
    }
}

internal object ExportJpegQuality {
    const val DEFAULT = 95
    val RANGE = 1..100
    val PRESETS = listOf(80, 90, 95, 100)

    fun clamped(value: Int): Int = value.coerceIn(RANGE.first, RANGE.last)
    fun isValid(value: Int?): Boolean = value == null || value in RANGE
    fun normalized(value: Int?): Int = clamped(value ?: DEFAULT)
}

internal data class JpegSizeEstimate(
    val outputWidth: Int,
    val outputHeight: Int,
    val estimatedBytes: Long,
    val minBytes: Long,
    val maxBytes: Long,
    val usedImageSample: Boolean,
)

data class JpegSizeEstimateInput(
    val isHdr: Boolean,
    val colorSpace: ExportColorSpace,
)

internal sealed interface JpegSizeEstimateState {
    data object Idle : JpegSizeEstimateState
    data object Estimating : JpegSizeEstimateState
    data class Ready(val estimate: JpegSizeEstimate) : JpegSizeEstimateState
    data object Unavailable : JpegSizeEstimateState

    companion object {
        fun formatByteCount(bytes: Long): String {
            if (bytes >= 1024L * 1024L) {
                return String.format(java.util.Locale.US, "%.1f MB", bytes.toDouble() / (1024.0 * 1024.0))
            }
            val kb = maxOf(1, kotlin.math.round(bytes.toDouble() / 1024.0).toInt())
            return "$kb KB"
        }

        fun formatApproximateBytes(bytes: Long): String = "约 ~${formatByteCount(bytes)}"
        fun formatApproximateBatchBytes(bytes: Long): String = "预估总计 ~${formatByteCount(bytes)}"
    }
}
