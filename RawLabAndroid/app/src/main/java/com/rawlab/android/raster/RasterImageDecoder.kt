package com.rawlab.android.raster

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.ColorSpace
import android.graphics.Matrix
import android.graphics.ImageDecoder
import android.os.Build
import androidx.exifinterface.media.ExifInterface
import com.rawlab.android.R
import com.rawlab.android.format.PhotoFiles
import com.rawlab.android.format.PhotoReadException
import com.rawlab.android.i18n.AppStrings
import java.io.File
import java.io.IOException
import java.io.InterruptedIOException
import java.nio.ByteBuffer
import kotlin.math.min

internal class DecodedRaster private constructor(private val data: Any, val width: Int, val height: Int,
    val pixelFormat: Int) : AutoCloseable {
    constructor(bitmap: Bitmap) : this(bitmap, bitmap.width, bitmap.height, 1)
    constructor(pixels: ByteBuffer, width: Int, height: Int) : this(pixels, width, height, 2)
    private var closed = false
    val pixels: Any get() { check(!closed); return data }
    val bitmap: Bitmap get() = data as Bitmap
    override fun close() {
        if (closed) return
        closed = true
        if (data is Bitmap) data.recycle() else NativePng16.release(data as ByteBuffer)
    }
}

internal object RasterImageDecoder {
    private fun isHeif(header: ByteArray): Boolean =
        header.size == 12 && header.copyOfRange(4, 8).contentEquals("ftyp".toByteArray(Charsets.US_ASCII))

    private fun readHeader(file: File): ByteArray = file.inputStream().use { input -> PhotoFiles.readPrefix(input, 12) }

    fun validateMetadata(file: File) {
        val header = readHeader(file)
        if (isHeif(header)) {
            if (com.rawlab.android.engine.NativeHDRBridge.probe(file) != null)
                throw IOException("HDR sources require the HDR decoder")
            return
        }
        if (PhotoFiles.isTiffHeader(header)) {
            NativeTiff.validate(file)
            return
        }
        val validation = RasterContainerValidator.inspect(file)
        val info = validation.info ?: throw if (validation.error == RasterContainerValidator.PNG16_TOO_LARGE)
            PhotoReadException(AppStrings.text(R.string.message_png16_decode_limit))
        else IOException(validation.error ?: "Unsupported raster image")
        if (info.bitDepth == 16) return
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(file.path, bounds)
        if (bounds.outWidth <= 0 || bounds.outHeight <= 0)
            throw IOException("Unable to decode image")
        if (bounds.outWidth != info.width || bounds.outHeight != info.height)
            throw IOException("Image dimensions changed during decode")
        if (bounds.outWidth.toLong() * bounds.outHeight > RasterContainerValidator.MAX_PIXELS) throw IOException("Image is too large")
        if (info.hasColorProfile && bounds.outColorSpace == null)
            throw IOException("Image color space is not supported")
        if (Build.VERSION.SDK_INT >= 26 && !isSupportedSdrColorSpace(bounds.outColorSpace))
            throw IOException("Image color space is not supported")
    }

    /** 只读文件头，返回应用方向后的宽高；读不出时返回 null。 */
    fun orientedSize(file: File): Pair<Int, Int>? {
        // HEIF 的方向记在容器里，EXIF 里的方向只是副本，不能再转一次。
        if (runCatching { isHeif(readHeader(file)) }.getOrDefault(false)) return runCatching { NativeHeif.size(file) }.getOrNull()
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(file.path, bounds)
        if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return null
        val rotation = runCatching { ExifInterface(file).rotationDegrees }.getOrDefault(0)
        return if (rotation == 90 || rotation == 270) bounds.outHeight to bounds.outWidth else bounds.outWidth to bounds.outHeight
    }

    fun decode(file: File): DecodedRaster {
        val header = readHeader(file)
        if (isHeif(header)) return decodeHEIF(file)
        if (PhotoFiles.isTiffHeader(header)) return NativeTiff.decode(file)
        val validation = RasterContainerValidator.inspect(file)
        val info = validation.info ?: throw if (validation.error == RasterContainerValidator.PNG16_TOO_LARGE)
            PhotoReadException(AppStrings.text(R.string.message_png16_decode_limit))
        else IOException(validation.error ?: "Unsupported raster image")
        if (info.bitDepth == 16) return NativePng16.decode(file, info)
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        // decodeFile returns null for a bounds-only request on some API levels; out* is the contract.
        BitmapFactory.decodeFile(file.path, bounds)
        if (bounds.outWidth <= 0 || bounds.outHeight <= 0)
            throw IOException("Unable to decode image")
        if (bounds.outWidth != info.width || bounds.outHeight != info.height)
            throw IOException("Image dimensions changed during decode")
        if (bounds.outWidth.toLong() * bounds.outHeight > RasterContainerValidator.MAX_PIXELS) throw IOException("Image is too large")
        if (info.hasColorProfile && bounds.outColorSpace == null)
            throw IOException("Image color space is not supported")
        if (Build.VERSION.SDK_INT >= 26 && !isSupportedSdrColorSpace(bounds.outColorSpace))
            throw IOException("Image color space is not supported")
        val options = BitmapFactory.Options().apply {
            inPreferredConfig = Bitmap.Config.ARGB_8888
            inScaled = false
            if (Build.VERSION.SDK_INT >= 26) inPreferredColorSpace = ColorSpace.get(ColorSpace.Named.SRGB)
        }
        val bitmap = BitmapFactory.decodeFile(file.path, options) ?: throw IOException("Unable to decode image")
        var oriented: Bitmap? = null
        try {
            if (bitmap.config != Bitmap.Config.ARGB_8888 || bitmap.width != info.width || bitmap.height != info.height)
                throw IOException("Image is not an 8-bit RGB image")
            if (Build.VERSION.SDK_INT >= 26 && bitmap.colorSpace?.isSrgb != true)
                throw IOException("Image color space is not supported")
            if (Build.VERSION.SDK_INT >= 34 && bitmap.hasGainmap())
                throw IOException("HDR gain maps are not supported")
            if (info.mayContainAlpha && !isOpaque(bitmap)) throw IOException("Transparent PNG is not supported")
            oriented = orient(bitmap, file)
            return DecodedRaster(oriented)
        } catch (error: Throwable) {
            oriented?.recycle()
            throw error
        } finally { if (oriented !== bitmap) bitmap.recycle() }
    }

    private class RefusedHeifException(message: String) : IOException(message)

    private fun decodeHEIF(file: File): DecodedRaster {
        if (com.rawlab.android.engine.NativeHDRBridge.probe(file) != null)
            throw IOException("HDR sources require the HDR decoder")
        if (Build.VERSION.SDK_INT < 28) return NativeHeif.decode(file)
        val bitmap = try {
            ImageDecoder.decodeBitmap(ImageDecoder.createSource(file)) { decoder, info, _ ->
                if (info.size.width.toLong() * info.size.height > RasterContainerValidator.MAX_PIXELS)
                    throw RefusedHeifException("Image is too large")
                if (!isSupportedSdrColorSpace(info.colorSpace))
                    throw RefusedHeifException("Image color space is not supported")
                decoder.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
                decoder.setTargetColorSpace(ColorSpace.get(ColorSpace.Named.SRGB))
                decoder.setOnPartialImageListener { false }
            }
        } catch (error: RefusedHeifException) {
            throw error
        } catch (error: IOException) {
            if (error is InterruptedIOException || Thread.currentThread().isInterrupted) throw error
            // 容器品牌（如 heix）会在读文件头时触发 DecodeException，像素格式/位深（如 4:2:2、4:4:4、10 位）
            // 会在取像素时抛普通 IOException；系统解码失败统一交给核心解码器尝试一次，损坏或超限仍由核心拒绝。
            return try {
                NativeHeif.decode(file)
            } catch (failure: Throwable) {
                failure.addSuppressed(error)
                throw failure
            }
        }
        try {
            if (bitmap.config != Bitmap.Config.ARGB_8888 || bitmap.colorSpace?.isSrgb != true ||
                (Build.VERSION.SDK_INT >= 34 && bitmap.hasGainmap()) || !isOpaque(bitmap))
                throw IOException("Unsupported HEIF pixels")
            // ImageDecoder 已应用容器方向，不能再次应用 EXIF。
            return DecodedRaster(bitmap)
        } catch (error: Throwable) { bitmap.recycle(); throw error }
    }

    private fun isOpaque(bitmap: Bitmap): Boolean {
        val row = IntArray(min(bitmap.width, 4096))
        var y = 0
        while (y < bitmap.height) {
            var x = 0
            while (x < bitmap.width) {
                val count = min(row.size, bitmap.width - x)
                bitmap.getPixels(row, 0, count, x, y, count, 1)
                for (i in 0 until count) if (row[i] ushr 24 != 0xFF) return false
                x += count
            }
            y++
        }
        return true
    }

    private fun orient(bitmap: Bitmap, file: File): Bitmap {
        val exif = runCatching { ExifInterface(file) }.getOrNull() ?: return bitmap
        val rotation = exif.rotationDegrees
        val flipped = exif.isFlipped
        if (!flipped && rotation == 0) return bitmap
        val matrix = Matrix().apply {
            if (flipped) postScale(-1f, 1f)
            if (rotation != 0) postRotate(rotation.toFloat())
        }
        return Bitmap.createBitmap(bitmap, 0, 0, bitmap.width, bitmap.height, matrix, true)
            ?: throw IOException("Unable to apply image orientation")
    }

    private fun isSupportedSdrColorSpace(space: ColorSpace?): Boolean {
        if (space == null || space.isSrgb) return true
        if (space.model != ColorSpace.Model.RGB) return false
        val name = space.name.lowercase()
        if (name.contains("pq") || name.contains("hlg") || name.contains("extended") ||
            name.contains("scrgb") || name.contains("bt2020") ||
            name.contains("bt.2020") || name.contains("rec.2020")) return false
        return space.getMinValue(0) >= 0f && space.getMaxValue(0) <= 1f
    }
}
