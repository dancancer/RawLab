package com.rawlab.android.raster

import android.graphics.Bitmap
import com.rawlab.android.R
import com.rawlab.android.format.PhotoReadException
import com.rawlab.android.i18n.AppStrings
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder

internal object NativeTiff {
    const val TIFF16_TOO_LARGE = "16-bit TIFF exceeds the 32 MP decode limit"

    init {
        System.loadLibrary("rawlab-jni")
    }

    fun validate(file: File) {
        try {
            nativeValidate(file.path)
        } catch (error: IOException) {
            throw translateLimitError(error)
        }
    }

    fun decode(file: File): DecodedRaster {
        val meta = IntArray(3)
        val result = try {
            nativeDecode(file.path, meta)
        } catch (error: IOException) {
            throw translateLimitError(error)
        }
        return when (result) {
            is Bitmap -> DecodedRaster(result)
            is ByteBuffer -> {
                val ordered = result.order(ByteOrder.LITTLE_ENDIAN)
                try {
                    DecodedRaster(ordered, meta[0], meta[1])
                } catch (error: Throwable) {
                    NativePng16.release(ordered)
                    throw error
                }
            }
            else -> throw IOException("Unable to decode TIFF")
        }
    }

    fun decodeThumbnail(file: File, maxEdge: Int): Bitmap? {
        if (maxEdge <= 0 || !file.isFile) return null
        return try {
            nativeDecodeThumbnail(file.path, maxEdge)
        } catch (_: Exception) {
            null
        }
    }

    private fun translateLimitError(error: IOException): IOException =
        if (error.message == TIFF16_TOO_LARGE) PhotoReadException(AppStrings.text(R.string.message_tiff16_decode_limit), error)
        else error

    private external fun nativeValidate(path: String)
    private external fun nativeDecode(path: String, outMeta: IntArray): Any
    private external fun nativeDecodeThumbnail(path: String, maxEdge: Int): Bitmap?
}
