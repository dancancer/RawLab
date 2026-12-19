package com.rawlab.android.photo

import androidx.exifinterface.media.ExifInterface.*
import java.io.File
import java.util.Locale
import java.math.BigDecimal
import java.math.RoundingMode
import com.rawlab.android.R
import com.rawlab.android.format.ExportMetadata
import com.rawlab.android.format.SourceExif
import com.rawlab.android.format.SourceTags
import com.rawlab.android.i18n.AppStrings

/** Metadata shown by the editor without decoding the RAW image. */
internal data class PhotoInfo(
    val fileName: String,
    val captureTime: String? = null,
    val orientationCorrection: String? = null,
    val originalWidth: Int? = null,
    val originalHeight: Int? = null,
    val camera: String? = null,
    val lens: String? = null,
    val shutter: String? = null,
    val aperture: String? = null,
    val iso: String? = null,
    val focalLength: String? = null,
)

internal object PhotoInfoReader {
    // 编辑器打开的 RAW 可能有一两百 MB，经有上限的入口读取；读不出来时照片信息只显示文件名，其余字段显示为缺失。
    fun read(
        file: File,
        fileName: String = file.name,
        text: (Int) -> String = AppStrings::text,
        format: (Int, String) -> String = { id, argument -> AppStrings.format(id, argument) },
    ): PhotoInfo {
        val exif = SourceExif.readTagsOrNull(file, "photoInfo") ?: return PhotoInfo(fileName = fileName.ifBlank { file.name })
        val capture = first(exif, TAG_DATETIME_ORIGINAL, TAG_DATETIME, TAG_DATETIME_DIGITIZED)
        val offset = first(exif, TAG_OFFSET_TIME_ORIGINAL, TAG_OFFSET_TIME, TAG_OFFSET_TIME_DIGITIZED)
        val captureTime = capture?.let { value ->
            if (offset.isNullOrBlank()) value else "${value} ${offset}"
        }
        // 读到上限就停时，ExifInterface 没做按尺寸挑主图那一步，尺寸和方向可能是小预览图的，按缺失显示。
        val trusted = !exif.truncated
        val storedWidth = if (trusted) positiveInt(exif, TAG_PIXEL_X_DIMENSION, TAG_IMAGE_WIDTH) else null
        val storedHeight = if (trusted) positiveInt(exif, TAG_PIXEL_Y_DIMENSION, TAG_IMAGE_LENGTH) else null
        val rotated = exif.rotationDegrees == 90 || exif.rotationDegrees == 270
        val width = if (rotated) storedHeight else storedWidth
        val height = if (rotated) storedWidth else storedHeight
        val make = first(exif, TAG_MAKE)
        val model = first(exif, TAG_MODEL)
        val lensMake = first(exif, TAG_LENS_MAKE)
        val lensModel = first(exif, TAG_LENS_MODEL)
        val exposure = exif.getAttributeDouble(TAG_EXPOSURE_TIME, Double.NaN)
        val fNumber = exif.getAttributeDouble(TAG_F_NUMBER, Double.NaN)
        val focal = exif.getAttributeDouble(TAG_FOCAL_LENGTH, Double.NaN)
        return PhotoInfo(
            fileName = fileName.ifBlank { file.name },
            captureTime = captureTime,
            orientationCorrection = if (trusted) orientation(exif, text, format) else null,
            originalWidth = width,
            originalHeight = height,
            camera = joinDistinct(make, model),
            lens = joinDistinct(lensMake, lensModel),
            shutter = if (exposure.isFinite() && exposure > 0) {
                if (exposure <= .5) String.format(Locale.ROOT, "1/%.0f", 1 / exposure) else displayNumber(exposure)
            } else null,
            aperture = ExportMetadata.aperture(fNumber),
            iso = iso(exif),
            focalLength = if (focal.isFinite() && focal > 0) {
                String.format(Locale.ROOT, "%.1f mm", focal)
            } else null,
        )
    }

    private fun displayNumber(value: Double): String =
        BigDecimal.valueOf(value).setScale(2, RoundingMode.HALF_UP).stripTrailingZeros().toPlainString()

    private fun first(exif: SourceTags, vararg tags: String): String? = tags.asSequence()
        .mapNotNull { exif.getAttribute(it)?.trim()?.takeIf(String::isNotEmpty) }
        .firstOrNull()

    private fun positiveInt(exif: SourceTags, vararg tags: String): Int? = tags.asSequence()
        .mapNotNull { tag -> exif.getAttributeInt(tag, 0).takeIf { it > 0 } }
        .firstOrNull()

    private fun iso(exif: SourceTags): String? {
        for (tag in arrayOf(TAG_PHOTOGRAPHIC_SENSITIVITY, TAG_ISO_SPEED)) {
            val value = first(exif, tag) ?: continue
            val number = exif.getAttributeDouble(tag, Double.NaN)
            if (number.isFinite() && number > 0) {
                return displayNumber(number)
            }
        }
        return null
    }

    private fun joinDistinct(first: String?, second: String?): String? {
        val values = listOfNotNull(first, second).filter { it.isNotBlank() }
        if (values.isEmpty()) return null
        return values.distinctBy { it.lowercase(Locale.ROOT) }.joinToString(" ")
    }

    private fun orientation(
        exif: SourceTags,
        text: (Int) -> String,
        format: (Int, String) -> String,
    ): String? {
        val value = exif.getAttributeInt(TAG_ORIENTATION, ORIENTATION_UNDEFINED)
        if (value == ORIENTATION_UNDEFINED) return null
        val degrees = exif.rotationDegrees
        val flipped = exif.isFlipped
        return when {
            flipped && degrees != 0 -> format(R.string.message_flipped_horizontally_rotated, degrees.toString())
            flipped -> text(R.string.message_flipped_horizontally)
            degrees != 0 -> format(R.string.message_rotated, degrees.toString())
            value == ORIENTATION_NORMAL -> text(R.string.message_no_correction_needed)
            else -> null
        }
    }
}
