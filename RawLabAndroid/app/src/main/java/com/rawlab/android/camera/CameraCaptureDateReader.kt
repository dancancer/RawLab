package com.rawlab.android.camera

import androidx.exifinterface.media.ExifInterface
import com.rawlab.android.format.SourceExif
import kotlinx.coroutines.CancellationException
import java.io.File

internal object CameraCaptureDateReader {
    // 相机导入的原片可能是很大的 RAW，经有上限的入口读取；读不出日期时返回 null，导入按“未知日期”归档。
    fun read(file: File): CameraCaptureDate? = try {
        val exif = SourceExif.readTags(file, "captureDate")
        // 通用 DateTime 可能是修改时间，不能用来为缺少拍摄时间的原片补日期。
        CameraCaptureDate.parse(exif.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL),
            exif.getAttribute(ExifInterface.TAG_OFFSET_TIME_ORIGINAL))
    } catch (cancelled: CancellationException) {
        throw cancelled
    } catch (_: Throwable) {
        null
    }
}
