package com.rawlab.android.export

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Color
import androidx.exifinterface.media.ExifInterface
import androidx.exifinterface.media.ExifInterface.*
import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.*
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.DataInputStream
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder
import com.rawlab.android.format.ExifLensSerialSupport
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportMetadata

class ExportMetadataInstrumentedTest {
    @Test fun jpegAndPngKeepCaptureMetadataWithoutChangingPixelsOrSource() {
        val directory = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        val input = File(directory, "metadata-source.input")
        writeImage(input, Bitmap.CompressFormat.JPEG, 80, 40)
        val source = ExifInterface(input)
        val expected = mapOf(
            TAG_MAKE to "SONY", TAG_MODEL to "ILCE-7CM2", TAG_LENS_MODEL to "Test lens",
            TAG_DATETIME_ORIGINAL to "2025:06:02 11:53:00", TAG_OFFSET_TIME_ORIGINAL to "+08:00",
            TAG_PHOTOGRAPHIC_SENSITIVITY to "100", TAG_RECOMMENDED_EXPOSURE_INDEX to "100",
        )
        expected.forEach { (tag, value) -> source.setAttribute(tag, value) }
        source.setAttribute(TAG_F_NUMBER, "5.63")
        source.setAttribute(TAG_EXPOSURE_TIME, "1/200")
        source.setAttribute(TAG_ORIENTATION, ORIENTATION_ROTATE_90.toString())
        source.setAttribute(TAG_PIXEL_X_DIMENSION, "80")
        source.setAttribute(TAG_PIXEL_Y_DIMENSION, "40")
        source.setAttribute(TAG_MAKER_NOTE, "Do not copy RAW vendor offsets")
        source.setAttribute(TAG_BODY_SERIAL_NUMBER, "BODY-SN-123")
        source.setAttribute(TAG_LENS_SERIAL_NUMBER, "LENS-SN-456")
        source.setAttribute(TAG_CAMERA_OWNER_NAME, "Fixture Owner")
        source.setLatLong(7.88, 98.39)
        source.setAltitude(12.5)
        source.saveAttributes()
        ExifLensSerialSupport.writeToImage(input, "LENS-SN-456")
        assertEquals("LENS-SN-456", ExifLensSerialSupport.readFromFile(input))
        val original = input.readBytes()
        try {
            for ((extension, format) in listOf("jpg" to Bitmap.CompressFormat.JPEG, "png" to Bitmap.CompressFormat.PNG)) {
                val output = File(directory, "metadata-output.$extension")
                try {
                    writeImage(output, format, 32, 24)
                    val pixels = BitmapFactory.decodeFile(output.path)
                    val pngData = if (extension == "png") pngImageData(output) else null
                    ExportMetadata.preserve(input, output)
                    val result = ExifInterface(output)
                    expected.forEach { (tag, value) -> assertEquals(tag, value, result.getAttribute(tag)) }
                    assertEquals(5.6, result.getAttributeDouble(TAG_F_NUMBER, 0.0), .000001)
                    assertEquals(1.0 / 200, result.getAttributeDouble(TAG_EXPOSURE_TIME, 0.0), .000001)
                    assertNull(result.latLong)
                    assertNull(result.getAttribute(TAG_BODY_SERIAL_NUMBER))
                    assertNull(result.getAttribute(TAG_LENS_SERIAL_NUMBER))
                    assertNull(ExifLensSerialSupport.readFromFile(output))
                    assertNull(result.getAttribute(TAG_CAMERA_OWNER_NAME))
                    assertEquals(ORIENTATION_NORMAL, result.getAttributeInt(TAG_ORIENTATION, 0))
                    assertEquals(32, result.getAttributeInt(TAG_PIXEL_X_DIMENSION, 0))
                    assertEquals(24, result.getAttributeInt(TAG_PIXEL_Y_DIMENSION, 0))
                    assertEquals(1, result.getAttributeInt(TAG_COLOR_SPACE, 0))
                    assertNull(result.getAttribute(TAG_MAKER_NOTE))
                    assertFalse(result.hasThumbnail())
                    val after = BitmapFactory.decodeFile(output.path)
                    assertTrue("$extension pixels must not change", pixels.sameAs(after))
                    pixels.recycle()
                    after.recycle()
                    if (pngData != null) assertArrayEquals(pngData, pngImageData(output))
                    assertArrayEquals(original, input.readBytes())
                } finally { output.delete() }
            }
            for ((extension, format) in listOf("jpg" to Bitmap.CompressFormat.JPEG, "png" to Bitmap.CompressFormat.PNG)) {
                for ((incLoc, incSer) in listOf(true to false, false to true, true to true)) {
                    val output = File(directory, "metadata-privacy-$incLoc-$incSer.$extension")
                    try {
                        writeImage(output, format, 32, 24)
                        val pngData = if (extension == "png") pngImageData(output) else null
                        ExportMetadata.preserve(input, output, includeLocation = incLoc, includeSerialNumbers = incSer)
                        val result = ExifInterface(output)
                        if (incLoc) {
                            assertArrayEquals(doubleArrayOf(7.88, 98.39), result.latLong, .000001)
                            assertEquals(12.5, result.getAltitude(0.0), .000001)
                        } else {
                            assertNull(result.latLong)
                        }
                        if (incSer) {
                            assertEquals("BODY-SN-123", result.getAttribute(TAG_BODY_SERIAL_NUMBER))
                            assertEquals("LENS-SN-456", ExifLensSerialSupport.readFromFile(output))
                            assertEquals("Fixture Owner", result.getAttribute(TAG_CAMERA_OWNER_NAME))
                        } else {
                            assertNull(result.getAttribute(TAG_BODY_SERIAL_NUMBER))
                            assertNull(result.getAttribute(TAG_LENS_SERIAL_NUMBER))
                            assertNull(ExifLensSerialSupport.readFromFile(output))
                            assertNull(result.getAttribute(TAG_CAMERA_OWNER_NAME))
                            assertFalse(output.readBytes().decodeToString().contains("LENS-SN-456"))
                        }
                        if (pngData != null) assertArrayEquals(pngData, pngImageData(output))
                    } finally { output.delete() }
                }
            }
        } finally { input.delete() }
    }

    @Test fun missingCaptureTagsRemainMissingAndSourceCannotBeOverwritten() {
        val directory = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        val input = File(directory, "metadata-empty.input")
        val output = File(directory, "metadata-empty.jpg")
        try {
            writeImage(input, Bitmap.CompressFormat.JPEG, 32, 24)
            writeImage(output, Bitmap.CompressFormat.JPEG, 32, 24)
            ExportMetadata.preserve(input, output)
            val result = ExifInterface(output)
            assertNull(result.getAttribute(TAG_F_NUMBER))
            assertNull(result.getAttribute(TAG_EXPOSURE_TIME))
            assertNull(result.latLong)
            assertThrows(IllegalArgumentException::class.java) { ExportMetadata.preserve(input, input) }
        } finally { input.delete(); output.delete() }
    }

    @Test fun sourceWhoseMetadataLiesBeyondTheJavaHeapStillExports() {
        // #923：像 IQ4 IIQ 那样第一个 IFD 在文件末尾。旧实现让 ExifInterface 把 IFD 之前的整个文件缓存进
        // Java 堆而 OutOfMemoryError，渲染好的导出随之失败。稀疏文件把 IFD 放到堆上限之外，不占真实磁盘空间。
        val directory = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        val input = File(directory, "metadata-tail-ifd.iiq")
        val output = File(directory, "metadata-tail-ifd.jpg")
        val ifdOffset = Runtime.getRuntime().maxMemory() + (16L shl 20)
        assumeTrue("heap too large for a 32-bit TIFF offset", ifdOffset < Int.MAX_VALUE)
        try {
            RandomAccessFile(input, "rw").use { file ->
                file.setLength(ifdOffset + 64)
                file.write(ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
                    .put(0x49).put(0x49).putShort(42).putInt(ifdOffset.toInt()).array())
            }
            writeImage(output, Bitmap.CompressFormat.JPEG, 32, 24)
            ExportMetadata.preserve(input, output)
            val result = ExifInterface(output)
            assertEquals("RawLab", result.getAttribute(TAG_SOFTWARE))
            assertEquals(32, result.getAttributeInt(TAG_PIXEL_X_DIMENSION, 0))
            assertEquals(24, result.getAttributeInt(TAG_PIXEL_Y_DIMENSION, 0))
            assertNull(result.getAttribute(TAG_MAKE))
        } finally { input.delete(); output.delete() }
    }

    @Test fun wideGamutExportsSetUncalibratedExifColorSpaceAndTiffIsSkipped() {
        val directory = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        val input = File(directory, "wide-gamut-source.jpg")
        val jpgOut = File(directory, "wide-gamut-out.jpg")
        val pngOut = File(directory, "wide-gamut-out.png")
        val tifOut = File(directory, "wide-gamut-out.tif")
        try {
            writeImage(input, Bitmap.CompressFormat.JPEG, 40, 30)
            ExifInterface(input).apply {
                setAttribute(TAG_MAKE, "SONY")
                saveAttributes()
            }
            writeImage(jpgOut, Bitmap.CompressFormat.JPEG, 40, 30)
            writeImage(pngOut, Bitmap.CompressFormat.PNG, 40, 30)
            val sentinel = byteArrayOf(0x49, 0x49, 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00, 77, 88)
            tifOut.writeBytes(sentinel)

            ExportMetadata.preserve(input, jpgOut, exportColorSpace = ExportColorSpace.DISPLAY_P3)
            assertEquals("65535", ExifInterface(jpgOut).getAttribute(TAG_COLOR_SPACE))

            ExportMetadata.preserve(input, pngOut, exportColorSpace = ExportColorSpace.PROPHOTO_RGB)
            assertEquals("65535", ExifInterface(pngOut).getAttribute(TAG_COLOR_SPACE))

            ExportMetadata.preserve(input, jpgOut, exportColorSpace = ExportColorSpace.SRGB)
            assertEquals("1", ExifInterface(jpgOut).getAttribute(TAG_COLOR_SPACE))

            ExportMetadata.preserve(input, tifOut, exportColorSpace = ExportColorSpace.ADOBE_RGB)
            assertArrayEquals(sentinel, tifOut.readBytes())
        } finally {
            input.delete()
            jpgOut.delete()
            pngOut.delete()
            tifOut.delete()
        }
    }

    private fun writeImage(file: File, format: Bitmap.CompressFormat, width: Int, height: Int) {
        val bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        bitmap.eraseColor(Color.rgb(24, 130, 215))
        try { file.outputStream().use { assertTrue(bitmap.compress(format, 95, it)) } }
        finally { bitmap.recycle() }
    }

    private fun pngImageData(file: File): ByteArray {
        val result = ByteArrayOutputStream()
        DataInputStream(file.inputStream()).use { input ->
            input.readLong()
            while (true) {
                val size = input.readInt()
                val type = ByteArray(4).also(input::readFully).toString(Charsets.US_ASCII)
                val data = ByteArray(size).also(input::readFully)
                input.readInt()
                if (type == "IHDR" || type == "IDAT") result.write(data)
                if (type == "IEND") break
            }
        }
        return result.toByteArray()
    }
}
