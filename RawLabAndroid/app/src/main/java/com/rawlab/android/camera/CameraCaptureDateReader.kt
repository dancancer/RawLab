package com.rawlab.android.camera

import androidx.exifinterface.media.ExifInterface
import com.rawlab.android.format.SourceExif
import kotlinx.coroutines.CancellationException
import java.io.File

internal object CameraCaptureDateReader {
    fun read(file: File): CameraCaptureDate? = try {
        val exif = SourceExif.readTags(file, "captureDate")
        CameraCaptureDate.parse(exif.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL),
            exif.getAttribute(ExifInterface.TAG_OFFSET_TIME_ORIGINAL))
    } catch (cancelled: CancellationException) {
        throw cancelled
    } catch (_: Throwable) {
        null
    }
}
