package com.rawlab.android.format

import android.content.SharedPreferences
import android.graphics.BitmapFactory
import android.util.Log
import androidx.exifinterface.media.ExifInterface
import androidx.exifinterface.media.ExifInterface.*
import com.rawlab.android.diagnostics.DiagnosticRegistry
import java.io.File
import java.io.FileInputStream
import java.util.Locale
import kotlin.math.abs
import kotlin.math.round

internal data class ExportPrivacyPreferences(
    val includeLocation: Boolean = false,
    val includeSerialNumbers: Boolean = false,
    val jpegQuality: Int = ExportJpegQuality.DEFAULT,
)

internal class ExportPrivacyPreferenceStore(
    private val preferences: SharedPreferences,
) {
    fun read(): ExportPrivacyPreferences = ExportPrivacyPreferences(
        includeLocation = preferences.getBoolean(KEY_INCLUDE_LOCATION, false),
        includeSerialNumbers = preferences.getBoolean(KEY_INCLUDE_SERIAL_NUMBERS, false),
        jpegQuality = ExportJpegQuality.clamped(preferences.getInt(KEY_JPEG_QUALITY, ExportJpegQuality.DEFAULT)),
    )

    fun write(value: ExportPrivacyPreferences) {
        preferences.edit()
            .putBoolean(KEY_INCLUDE_LOCATION, value.includeLocation)
            .putBoolean(KEY_INCLUDE_SERIAL_NUMBERS, value.includeSerialNumbers)
            .putInt(KEY_JPEG_QUALITY, ExportJpegQuality.clamped(value.jpegQuality))
            .apply()
    }

    companion object {
        const val PREFS_NAME = "export_preferences"
        const val KEY_INCLUDE_LOCATION = "include_location"
        const val KEY_INCLUDE_SERIAL_NUMBERS = "include_serial_numbers"
        const val KEY_JPEG_QUALITY = "export_jpeg_quality"
    }
}

internal object ExportMetadata {
    // Only capture metadata belongs on rendered pixels, not RAW layout or preview thumbnails.
    private val captureTags = listOf(
        TAG_MAKE, TAG_MODEL, TAG_ARTIST, TAG_COPYRIGHT, TAG_IMAGE_DESCRIPTION,
        TAG_DATETIME, TAG_DATETIME_ORIGINAL, TAG_DATETIME_DIGITIZED,
        TAG_SUBSEC_TIME, TAG_SUBSEC_TIME_ORIGINAL, TAG_SUBSEC_TIME_DIGITIZED,
        TAG_OFFSET_TIME, TAG_OFFSET_TIME_ORIGINAL, TAG_OFFSET_TIME_DIGITIZED,
        TAG_LENS_MAKE, TAG_LENS_MODEL, TAG_LENS_SPECIFICATION,
        TAG_EXPOSURE_TIME, TAG_F_NUMBER, TAG_EXPOSURE_PROGRAM,
        TAG_PHOTOGRAPHIC_SENSITIVITY, TAG_SENSITIVITY_TYPE,
        TAG_STANDARD_OUTPUT_SENSITIVITY, TAG_RECOMMENDED_EXPOSURE_INDEX, TAG_ISO_SPEED,
        TAG_SHUTTER_SPEED_VALUE, TAG_APERTURE_VALUE, TAG_BRIGHTNESS_VALUE,
        TAG_EXPOSURE_BIAS_VALUE, TAG_MAX_APERTURE_VALUE, TAG_SUBJECT_DISTANCE,
        TAG_METERING_MODE, TAG_LIGHT_SOURCE, TAG_FLASH, TAG_FOCAL_LENGTH,
        TAG_FOCAL_LENGTH_IN_35MM_FILM, TAG_EXPOSURE_MODE, TAG_WHITE_BALANCE,
        TAG_DIGITAL_ZOOM_RATIO, TAG_SCENE_CAPTURE_TYPE, TAG_GAIN_CONTROL,
        TAG_CONTRAST, TAG_SATURATION, TAG_SHARPNESS, TAG_SUBJECT_DISTANCE_RANGE,
        TAG_USER_COMMENT, TAG_IMAGE_UNIQUE_ID,
    )

    private val gpsTags = listOf(
        TAG_GPS_VERSION_ID, TAG_GPS_LATITUDE_REF, TAG_GPS_LATITUDE,
        TAG_GPS_LONGITUDE_REF, TAG_GPS_LONGITUDE, TAG_GPS_ALTITUDE_REF, TAG_GPS_ALTITUDE,
        TAG_GPS_TIMESTAMP, TAG_GPS_DATESTAMP, TAG_GPS_SATELLITES, TAG_GPS_STATUS,
        TAG_GPS_MEASURE_MODE, TAG_GPS_DOP, TAG_GPS_SPEED_REF, TAG_GPS_SPEED,
        TAG_GPS_TRACK_REF, TAG_GPS_TRACK, TAG_GPS_IMG_DIRECTION_REF, TAG_GPS_IMG_DIRECTION,
        TAG_GPS_MAP_DATUM, TAG_GPS_PROCESSING_METHOD, TAG_GPS_AREA_INFORMATION,
        TAG_GPS_DIFFERENTIAL, TAG_GPS_H_POSITIONING_ERROR,
    )

    private val serialAndOwnerTags = listOf(
        TAG_CAMERA_OWNER_NAME, TAG_BODY_SERIAL_NUMBER, TAG_LENS_SERIAL_NUMBER,
    )

    internal fun tagsForExport(
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false,
    ): List<String> = buildList(captureTags.size + gpsTags.size + serialAndOwnerTags.size) {
        addAll(captureTags)
        if (includeLocation) addAll(gpsTags)
        if (includeSerialNumbers) addAll(serialAndOwnerTags)
    }

    fun preserve(
        input: File,
        output: File,
        exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false,
    ) {
        require(input.canonicalPath != output.canonicalPath)
        if (PhotoFiles.isTiffOutput(output.name)) {
            return
        }
        val source = readSource(input)
        val destination = ExifInterface(output)
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(output.path, bounds)
        check(bounds.outWidth > 0 && bounds.outHeight > 0) { "Cannot read exported image dimensions" }
        for (tag in tagsForExport(includeLocation, includeSerialNumbers)) {
            source?.getAttribute(tag)?.let { destination.setAttribute(tag, it) }
        }
        if (!includeLocation) {
            for (tag in gpsTags) destination.setAttribute(tag, null)
        }
        if (!includeSerialNumbers) {
            for (tag in serialAndOwnerTags) destination.setAttribute(tag, null)
        }
        aperture(source?.getAttributeDouble(TAG_F_NUMBER, Double.NaN) ?: Double.NaN)?.let {
            destination.setAttribute(TAG_F_NUMBER, it)
        }
        shutter(source?.getAttributeDouble(TAG_EXPOSURE_TIME, Double.NaN) ?: Double.NaN)?.let {
            destination.setAttribute(TAG_EXPOSURE_TIME, it)
        }
        destination.setAttribute(TAG_ORIENTATION, ORIENTATION_NORMAL.toString())
        destination.setAttribute(TAG_IMAGE_WIDTH, bounds.outWidth.toString())
        destination.setAttribute(TAG_IMAGE_LENGTH, bounds.outHeight.toString())
        destination.setAttribute(TAG_PIXEL_X_DIMENSION, bounds.outWidth.toString())
        destination.setAttribute(TAG_PIXEL_Y_DIMENSION, bounds.outHeight.toString())
        destination.setAttribute(TAG_COLOR_SPACE, exportColorSpace.exifColorSpaceTag)
        destination.setAttribute(TAG_SOFTWARE, "RawLab")
        destination.saveAttributes()
    }

    // 调用时像素已经渲染完成，源文件的拍摄信息只是附加内容：读取失败（包括 OutOfMemoryError）
    // 一律按“没有源元数据”导出，并记进诊断日志，不能让已经成功的导出失败（#923）。
    internal fun readSource(input: File, read: (File) -> ExifInterface = { readBoundedSource(it) }): ExifInterface? =
        try {
            read(input)
        } catch (error: Throwable) {
            Log.w(TAG, "Exporting without source capture metadata: ${error.javaClass.simpleName}")
            DiagnosticRegistry.peek()?.recordError(
                operation = "export",
                stage = "sourceMetadataUnavailable",
                error = error,
            )
            null
        }

    // androidx ExifInterface 读 TIFF 类 RAW 时，用 mark(Integer.MAX_VALUE) 的 BufferedInputStream 模拟 seek：
    // 读到的最远位置之前的字节全部留在 Java 堆里，缓冲区从 5000 字节起按两倍扩容。IFD 在文件末尾的 IQ4 IIQ、
    // 第二帧 SubIFD 在 46 MB 处的 K-1 像素位移 PEF 因此一次申请 330 / 160 MB（#923）。超过上限的文件只交给它
    // 前 limit 字节，读到上限处得到 EOF，ExifInterface 吞掉这个 IOException 并保留已经解析的标签。多数 RAW 的
    // IFD0、Exif、GPS 都在开头，结果与整读一致；存放在上限之后、或排在越界指针之后的标签会丢失，上面两种
    // 文件就只剩少数 IFD0 标签，这时记一条诊断。
    internal fun readBoundedSource(input: File, maxHeapBytes: Long = Runtime.getRuntime().maxMemory()): ExifInterface {
        val limit = sourceReadLimit(maxHeapBytes)
        val length = input.length()
        if (length <= limit) return ExifInterface(input)
        val stream = BoundedFileInputStream(input, limit)
        val exif = stream.use { ExifInterface(it) }
        if (stream.reachedLimit) {
            val message = "Source metadata read stopped at the ${limit shr 20} MiB limit of a ${length shr 20} MiB file; " +
                "tags stored after it are not copied"
            Log.w(TAG, message)
            DiagnosticRegistry.peek()?.recordBreadcrumb(
                level = "warn",
                category = "export",
                stage = "sourceMetadataTruncated",
                message = message,
            )
        }
        return exif
    }

    // 上限取堆上限的 1/8。缓冲区扩容时新旧数组并存，峰值不超过上限的 3 倍；256 MiB 堆（上限 32 MiB）时约 61 MB。
    internal fun sourceReadLimit(maxHeapBytes: Long): Long = maxOf(MIN_SOURCE_READ_LIMIT, maxHeapBytes / 8)

    private const val MIN_SOURCE_READ_LIMIT = 16L shl 20
    private const val TAG = "ExportMetadata"

    internal fun aperture(value: Double): String? =
        if (value.isFinite() && value > 0) String.format(Locale.ROOT, "%.1f", value) else null

    internal fun shutter(seconds: Double): String? {
        if (!seconds.isFinite() || seconds <= 0) return null
        if (seconds < 1) {
            val denominator = round(1 / seconds)
            if (denominator <= Int.MAX_VALUE && abs(seconds * denominator - 1) < 1e-6) {
                return "1/${denominator.toInt()}"
            }
        }
        return seconds.toString()
    }
}

// 只暴露文件前 limit 字节，之后返回 EOF。继承 FileInputStream，ExifInterface 才会像直接读文件那样
// 只记缩略图位置、不把它读进内存。Android 的 FileInputStream.read() / read(ByteArray) 内部会再调
// read(ByteArray, Int, Int)，所以这两个方法不调 super，计数只在三参数版本里做一次。
internal class BoundedFileInputStream(file: File, private val limit: Long) : FileInputStream(file) {
    private var position = 0L

    // BufferedInputStream 按缓冲区容量预读，请求越过上限不代表真的需要那些字节；
    // 只有在上限处还要读、因而拿到截断造成的 EOF 时才算读不全。
    var reachedLimit = false
        private set

    override fun read(): Int {
        val one = ByteArray(1)
        return if (read(one, 0, 1) == 1) one[0].toInt() and 0xff else -1
    }

    override fun read(b: ByteArray): Int = read(b, 0, b.size)

    override fun read(b: ByteArray, off: Int, len: Int): Int {
        if (len == 0) return 0
        val remaining = limit - position
        if (remaining <= 0) {
            reachedLimit = true
            return -1
        }
        val count = super.read(b, off, minOf(len.toLong(), remaining).toInt())
        if (count > 0) position += count
        return count
    }

    override fun skip(n: Long): Long {
        if (n <= 0) return 0
        if (position >= limit) {
            reachedLimit = true
            return 0
        }
        val skipped = super.skip(minOf(n, limit - position))
        position += skipped
        return skipped
    }

    override fun available(): Int = minOf(super.available().toLong(), (limit - position).coerceAtLeast(0)).toInt()
}
