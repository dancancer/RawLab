package com.rawlab.android.raster

import android.graphics.Bitmap
import com.rawlab.android.engine.MemoryHintBridge
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** 系统解码器读不了的 SDR HEIF（容器品牌如 heix 或像素格式/位深如 10 位、4:2:2、4:4:4）由核心解码，已应用容器方向并转成 sRGB。 */
internal object NativeHeif {
    init {
        System.loadLibrary("rawlab-jni")
    }

    /** 只读文件头；返回应用方向后的宽和高。 */
    fun size(file: File): Pair<Int, Int> = nativeSize(file.path).let { it[0] to it[1] }

    fun decode(file: File): DecodedRaster {
        MemoryHintBridge.refreshBeforeWork(force = true)
        val size = IntArray(2)
        return when (val result = nativeDecode(file.path, size)) {
            is Bitmap -> DecodedRaster(result)
            is ByteBuffer -> DecodedRaster(result.order(ByteOrder.LITTLE_ENDIAN), size[0], size[1])
            else -> throw IOException("Unable to decode HEIF")
        }
    }

    /** 用自带的缩略图，没有够大的才解码整张照片；长边不超过 [maxEdge]。 */
    fun decodeThumbnail(file: File, maxEdge: Int): Bitmap? {
        MemoryHintBridge.refreshBeforeWork()
        return try {
            nativeDecodeThumbnail(file.path, maxEdge)
        } catch (_: IOException) {
            null
        } catch (_: OutOfMemoryError) {
            null
        }
    }

    private external fun nativeSize(path: String): IntArray
    private external fun nativeDecode(path: String, outSize: IntArray): Any
    private external fun nativeDecodeThumbnail(path: String, maxEdge: Int): Bitmap?
}
