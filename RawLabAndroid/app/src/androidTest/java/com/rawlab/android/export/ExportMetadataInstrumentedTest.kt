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
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportMetadata
import com.rawlab.android.format.SourceExif
import java.util.zip.CRC32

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
        // androidx.exifinterface 1.4.2 omits tag 0xA435 from IFD_EXIF_TAGS and drops it on saveAttributes();
        // write a real EXIF 0xA435 entry directly into the JPEG source fixture so the test verifies actual round-trip.
        injectJpegExifLensSerial(input, "LENS-SN-456")
        assertEquals("LENS-SN-456", readRawExifLensSerial(input))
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
                    assertNull(readRawExifLensSerial(output))
                    assertNull(SourceExif.readTags(output, "test").getAttribute(TAG_LENS_SERIAL_NUMBER))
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
                // Verify default privacy mode strips a pre-existing stale 0xA435 from the output file too.
                if (extension == "jpg") {
                    val stale = File(directory, "metadata-stale.$extension")
                    try {
                        writeImage(stale, format, 32, 24)
                        ExifInterface(stale).apply {
                            setAttribute(TAG_MAKE, "OLD")
                            setAttribute(TAG_PIXEL_X_DIMENSION, "32")
                            saveAttributes()
                        }
                        injectJpegExifLensSerial(stale, "STALE-LENS-SN")
                        assertEquals("STALE-LENS-SN", readRawExifLensSerial(stale))
                        ExportMetadata.preserve(input, stale, includeSerialNumbers = false)
                        assertNull(readRawExifLensSerial(stale))
                        assertNull(SourceExif.readTags(stale, "test").getAttribute(TAG_LENS_SERIAL_NUMBER))
                    } finally { stale.delete() }
                }
            }
            for ((extension, format) in listOf("jpg" to Bitmap.CompressFormat.JPEG, "png" to Bitmap.CompressFormat.PNG)) {
                for ((incLoc, incSer) in listOf(true to false, false to true, true to true)) {
                    val output = File(directory, "metadata-privacy-$incLoc-$incSer.$extension")
                    try {
                        writeImage(output, format, 32, 24)
                        val pixels = BitmapFactory.decodeFile(output.path)
                        val pngData = if (extension == "png") pngImageData(output) else null
                        ExportMetadata.preserve(input, output, includeLocation = incLoc, includeSerialNumbers = incSer)
                        val result = ExifInterface(output)
                        expected.forEach { (tag, value) -> assertEquals("$extension $tag", value, result.getAttribute(tag)) }
                        assertEquals("RawLab", result.getAttribute(TAG_SOFTWARE))
                        if (incLoc) {
                            assertArrayEquals(doubleArrayOf(7.88, 98.39), result.latLong, .000001)
                            assertEquals(12.5, result.getAltitude(0.0), .000001)
                        } else {
                            assertNull(result.latLong)
                        }
                        if (incSer) {
                            assertEquals("BODY-SN-123", result.getAttribute(TAG_BODY_SERIAL_NUMBER))
                            assertEquals("LENS-SN-456", readRawExifLensSerial(output))
                            assertEquals("LENS-SN-456", SourceExif.readTags(output, "test").getAttribute(TAG_LENS_SERIAL_NUMBER))
                            assertEquals("Fixture Owner", result.getAttribute(TAG_CAMERA_OWNER_NAME))
                        } else {
                            assertNull(result.getAttribute(TAG_BODY_SERIAL_NUMBER))
                            assertNull(readRawExifLensSerial(output))
                            assertNull(SourceExif.readTags(output, "test").getAttribute(TAG_LENS_SERIAL_NUMBER))
                            assertNull(result.getAttribute(TAG_CAMERA_OWNER_NAME))
                        }
                        val after = BitmapFactory.decodeFile(output.path)
                        assertTrue("$extension pixels must not change (loc=$incLoc, ser=$incSer)", pixels.sameAs(after))
                        pixels.recycle()
                        after.recycle()
                        if (pngData != null) assertArrayEquals(pngData, pngImageData(output))
                        assertArrayEquals(original, input.readBytes())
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

    @Test fun sourceWithCaptureTagsBeyondTheJavaHeapPreservesFullCaptureTagsPrivacyAndLensSerial() {
        // #925：真实 IFD0 + ExifIFD + GPS IFD 放在 Java 堆上限之外的稀疏文件。
        // 导出 JPEG/PNG 须经原生寻址保留完整拍摄标签，并严格遵守位置与序列号隐私开关（含 0xA435）。
        val directory = InstrumentationRegistry.getInstrumentation().targetContext.cacheDir
        val input = File(directory, "metadata-tail-full.iiq")
        val ifdOffset = Runtime.getRuntime().maxMemory() + (16L shl 20)
        assumeTrue("heap too large for a 32-bit TIFF offset", ifdOffset < Int.MAX_VALUE - 4096)
        writeSparseTailTiffWithFullMetadata(input, ifdOffset.toInt())
        try {
            for ((extension, format) in listOf("jpg" to Bitmap.CompressFormat.JPEG, "png" to Bitmap.CompressFormat.PNG)) {
                val defaultOut = File(directory, "tail-default.$extension")
                val fullOut = File(directory, "tail-full.$extension")
                try {
                    writeImage(defaultOut, format, 32, 24)
                    ExportMetadata.preserve(input, defaultOut, includeLocation = false, includeSerialNumbers = false)
                    val def = ExifInterface(defaultOut)
                    assertEquals("Phase One", def.getAttribute(TAG_MAKE))
                    assertEquals("IQ4 150MP", def.getAttribute(TAG_MODEL))
                    assertEquals("2020:03:31 17:26:12", def.getAttribute(TAG_DATETIME))
                    assertEquals("2020:03:31 17:26:12", def.getAttribute(TAG_DATETIME_ORIGINAL))
                    assertEquals("2020:03:31 17:26:12", def.getAttribute(TAG_DATETIME_DIGITIZED))
                    assertEquals("+08:00", def.getAttribute(TAG_OFFSET_TIME_ORIGINAL))
                    assertEquals("123", def.getAttribute(TAG_SUBSEC_TIME_ORIGINAL))
                    assertEquals(5.6, def.getAttributeDouble(TAG_F_NUMBER, 0.0), 1e-6)
                    assertEquals(1.0 / 125, def.getAttributeDouble(TAG_EXPOSURE_TIME, 0.0), 1e-6)
                    assertEquals("2", def.getAttribute(TAG_EXPOSURE_PROGRAM))
                    assertEquals("100", def.getAttribute(TAG_PHOTOGRAPHIC_SENSITIVITY))
                    assertEquals("1", def.getAttribute(TAG_SENSITIVITY_TYPE))
                    assertEquals("100", def.getAttribute(TAG_STANDARD_OUTPUT_SENSITIVITY))
                    assertEquals("1", def.getAttribute(TAG_LIGHT_SOURCE))
                    assertEquals("450/10", def.getAttribute(TAG_FOCAL_LENGTH))
                    assertEquals("1", def.getAttribute(TAG_WHITE_BALANCE))
                    assertEquals("0", def.getAttribute(TAG_SCENE_CAPTURE_TYPE))
                    assertEquals("1", def.getAttribute(TAG_CONTRAST))
                    assertEquals("2", def.getAttribute(TAG_SATURATION))
                    assertEquals("1", def.getAttribute(TAG_SHARPNESS))
                    assertEquals("3", def.getAttribute(TAG_SUBJECT_DISTANCE_RANGE))
                    assertEquals("000000004A4430313031383800009C81", def.getAttribute(TAG_IMAGE_UNIQUE_ID))
                    assertEquals("Tail frame note", def.getAttribute(TAG_USER_COMMENT))
                    assertEquals("RawLab", def.getAttribute(TAG_SOFTWARE))
                    assertNull("$extension default must strip GPS", def.latLong)
                    assertNull("$extension default must strip BodySerialNumber", def.getAttribute(TAG_BODY_SERIAL_NUMBER))
                    assertNull("$extension default must strip CameraOwnerName", def.getAttribute(TAG_CAMERA_OWNER_NAME))
                    assertNull("$extension default must strip 0xA435", readRawExifLensSerial(defaultOut))

                    writeImage(fullOut, format, 32, 24)
                    ExportMetadata.preserve(input, fullOut, includeLocation = true, includeSerialNumbers = true)
                    val full = ExifInterface(fullOut)
                    assertEquals("Phase One", full.getAttribute(TAG_MAKE))
                    assertEquals("1", full.getAttribute(TAG_LIGHT_SOURCE))
                    assertEquals("TAIL-OWNER", full.getAttribute(TAG_CAMERA_OWNER_NAME))
                    assertEquals("TAIL-BODY-SN", full.getAttribute(TAG_BODY_SERIAL_NUMBER))
                    assertEquals("TAIL-LENS-SN", readRawExifLensSerial(fullOut))
                    val latLong = checkNotNull(full.latLong) { "$extension includeLocation=true must preserve GPS" }
                    assertEquals(35.65, latLong[0], 0.01)
                    assertEquals(139.74, latLong[1], 0.01)
                } finally {
                    defaultOut.delete()
                    fullOut.delete()
                }
            }
        } finally {
            input.delete()
        }
    }

    private fun writeSparseTailTiffWithFullMetadata(file: File, ifd0Offset: Int) {
        data class Entry(val tag: Int, val type: Int, val count: Int, val payload: ByteArray)
        fun le16(v: Int) = byteArrayOf((v and 0xFF).toByte(), ((v ushr 8) and 0xFF).toByte())
        fun le32(v: Int) = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(v).array()
        fun ascii(tag: Int, s: String): Entry {
            val b = (s + "\u0000").toByteArray(Charsets.US_ASCII)
            return Entry(tag, 2, b.size, b)
        }
        fun shortE(tag: Int, v: Int) = Entry(tag, 3, 1, le16(v))
        fun longE(tag: Int, v: Int) = Entry(tag, 4, 1, le32(v))
        fun rational(tag: Int, vararg pairs: Pair<Int, Int>): Entry {
            val buf = ByteBuffer.allocate(pairs.size * 8).order(ByteOrder.LITTLE_ENDIAN)
            for ((n, d) in pairs) { buf.putInt(n); buf.putInt(d) }
            return Entry(tag, 5, pairs.size, buf.array())
        }
        fun buildIfd(base: Int, entries: List<Entry>): ByteArray {
            val sorted = entries.sortedBy { it.tag }
            val tableSize = 2 + sorted.size * 12 + 4
            var dataOff = base + tableSize
            val out = ByteArrayOutputStream()
            val extra = ByteArrayOutputStream()
            out.write(le16(sorted.size))
            for (e in sorted) {
                out.write(le16(e.tag))
                out.write(le16(e.type))
                out.write(le32(e.count))
                if (e.payload.size <= 4) {
                    val inline = ByteArray(4)
                    System.arraycopy(e.payload, 0, inline, 0, e.payload.size)
                    out.write(inline)
                } else {
                    out.write(le32(dataOff))
                    extra.write(e.payload)
                    dataOff += e.payload.size
                    if ((dataOff and 1) != 0) { extra.write(0); dataOff++ }
                }
            }
            out.write(le32(0))
            out.write(extra.toByteArray())
            return out.toByteArray()
        }
        val userComment = "ASCII\u0000\u0000\u0000Tail frame note".toByteArray(Charsets.US_ASCII)
        val exifEntries = listOf(
            rational(0x829A, 8000 to 1000000),
            rational(0x829D, 560 to 100),
            shortE(0x8822, 2),
            shortE(0x8827, 100),
            shortE(0x8830, 1),
            longE(0x8831, 100),
            ascii(0x9003, "2020:03:31 17:26:12"),
            ascii(0x9004, "2020:03:31 17:26:12"),
            ascii(0x9011, "+08:00"),
            shortE(0x9208, 1),
            rational(0x920A, 450 to 10),
            Entry(0x9286, 7, userComment.size, userComment),
            ascii(0x9291, "123"),
            shortE(0xA403, 1),
            shortE(0xA406, 0),
            shortE(0xA408, 1),
            shortE(0xA409, 2),
            shortE(0xA40A, 1),
            shortE(0xA40C, 3),
            ascii(0xA420, "000000004A4430313031383800009C81"),
            ascii(0xA430, "TAIL-OWNER"),
            ascii(0xA431, "TAIL-BODY-SN"),
            ascii(0xA435, "TAIL-LENS-SN"),
        )
        val gpsEntries = listOf(
            Entry(0x0000, 1, 4, byteArrayOf(2, 3, 0, 0)),
            ascii(0x0001, "N"),
            rational(0x0002, 35 to 1, 39 to 1, 0 to 1),
            ascii(0x0003, "E"),
            rational(0x0004, 139 to 1, 44 to 1, 24 to 1),
            Entry(0x0005, 1, 1, byteArrayOf(0)),
            rational(0x0006, 250 to 10),
            rational(0x0007, 12 to 1, 30 to 1, 45 to 1),
            ascii(0x001D, "2020:03:31"),
        )
        fun makeIfd0(exifOff: Int, gpsOff: Int) = listOf(
            ascii(0x010F, "Phase One"),
            ascii(0x0110, "IQ4 150MP"),
            longE(0x8769, exifOff),
            longE(0x8825, gpsOff),
        )
        val probeIfd0 = buildIfd(ifd0Offset, makeIfd0(0, 0))
        val exifOff = ifd0Offset + probeIfd0.size
        val exifBlock = buildIfd(exifOff, exifEntries)
        val gpsOff = exifOff + exifBlock.size
        val gpsBlock = buildIfd(gpsOff, gpsEntries)
        val ifd0Block = buildIfd(ifd0Offset, makeIfd0(exifOff, gpsOff))

        RandomAccessFile(file, "rw").use { raf ->
            raf.setLength(gpsOff.toLong() + gpsBlock.size + 64L)
            raf.write(ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN)
                .put('I'.code.toByte()).put('I'.code.toByte()).putShort(42).putInt(ifd0Offset).array())
            raf.seek(ifd0Offset.toLong())
            raf.write(ifd0Block)
            raf.write(exifBlock)
            raf.write(gpsBlock)
        }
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

    /** Independent raw EXIF 0xA435 (LensSerialNumber) reader for JPEG APP1 / PNG eXIf test verification. */
    private fun readRawExifLensSerial(file: File): String? {
        val bytes = file.readBytes()
        val tiff = extractExifTiffBytes(bytes) ?: return null
        if (tiff.size < 8) return null
        val order = when {
            tiff[0] == 'I'.code.toByte() && tiff[1] == 'I'.code.toByte() -> ByteOrder.LITTLE_ENDIAN
            tiff[0] == 'M'.code.toByte() && tiff[1] == 'M'.code.toByte() -> ByteOrder.BIG_ENDIAN
            else -> return null
        }
        val buf = ByteBuffer.wrap(tiff).order(order)
        if ((buf.getShort(2).toInt() and 0xFFFF) != 42) return null
        val ifd0 = buf.getInt(4)
        val ifd0Count = buf.getShort(ifd0).toInt() and 0xFFFF
        var exifIfd = -1
        for (i in 0 until ifd0Count) {
            val e = ifd0 + 2 + i * 12
            if ((buf.getShort(e).toInt() and 0xFFFF) == 0x8769) {
                exifIfd = buf.getInt(e + 8)
                break
            }
        }
        if (exifIfd < 8) return null
        val exifCount = buf.getShort(exifIfd).toInt() and 0xFFFF
        var prevTag = -1
        var sorted = true
        var found: String? = null
        for (i in 0 until exifCount) {
            val e = exifIfd + 2 + i * 12
            val tag = buf.getShort(e).toInt() and 0xFFFF
            if (tag <= prevTag) sorted = false
            prevTag = tag
            if (tag == 0xA435) {
                assertEquals("LensSerialNumber must be ASCII (type 2)", 2, buf.getShort(e + 2).toInt() and 0xFFFF)
                val count = buf.getInt(e + 4)
                val raw = if (count <= 4) tiff.copyOfRange(e + 8, e + 8 + count)
                else {
                    val off = buf.getInt(e + 8)
                    tiff.copyOfRange(off, off + count)
                }
                val end = raw.indexOf(0).let { if (it < 0) raw.size else it }
                found = String(raw, 0, end, Charsets.UTF_8)
            }
        }
        if (found != null) {
            assertTrue("Patched Exif IFD tags must be in ascending order", sorted)
        }
        return found
    }

    private fun extractExifTiffBytes(bytes: ByteArray): ByteArray? {
        if (bytes.size >= 2 && bytes[0] == 0xFF.toByte() && bytes[1] == 0xD8.toByte()) {
            var pos = 2
            while (pos + 4 <= bytes.size && bytes[pos] == 0xFF.toByte()) {
                pos++
                while (pos < bytes.size && bytes[pos] == 0xFF.toByte()) pos++
                if (pos >= bytes.size) break
                val marker = bytes[pos++].toInt() and 0xFF
                if (marker == 0xDA || marker == 0xD9) break
                if (marker == 0x01 || marker in 0xD0..0xD8) continue
                val segLen = ((bytes[pos].toInt() and 0xFF) shl 8) or (bytes[pos + 1].toInt() and 0xFF)
                val payloadStart = pos + 2
                val segEnd = pos + segLen
                if (marker == 0xE1 && segLen > 8 &&
                    String(bytes, payloadStart, 6, Charsets.US_ASCII) == "Exif\u0000\u0000") {
                    return bytes.copyOfRange(payloadStart + 6, segEnd)
                }
                pos = segEnd
            }
            return null
        }
        if (bytes.size >= 8 && bytes[0] == 0x89.toByte() && String(bytes, 1, 3, Charsets.US_ASCII) == "PNG") {
            var pos = 8
            while (pos + 12 <= bytes.size) {
                val len = ByteBuffer.wrap(bytes, pos, 4).order(ByteOrder.BIG_ENDIAN).int
                val type = String(bytes, pos + 4, 4, Charsets.US_ASCII)
                val dataStart = pos + 8
                val crcStart = dataStart + len
                if (type == "eXIf") {
                    val expectedCrc = ByteBuffer.wrap(bytes, crcStart, 4).order(ByteOrder.BIG_ENDIAN).int.toLong() and 0xFFFFFFFFL
                    val actualCrc = CRC32().apply { update(bytes, pos + 4, 4 + len) }.value
                    assertEquals("PNG eXIf chunk CRC32 must match", expectedCrc, actualCrc)
                    return bytes.copyOfRange(dataStart, crcStart)
                }
                if (type == "IEND") break
                pos = crcStart + 4
            }
        }
        return null
    }

    /** Independent fixture injector: appends tag 0xA435 to the JPEG source's Exif IFD. */
    private fun injectJpegExifLensSerial(jpegFile: File, serial: String) {
        val bytes = jpegFile.readBytes()
        var pos = 2
        while (pos + 4 <= bytes.size && bytes[pos] == 0xFF.toByte()) {
            pos++
            while (pos < bytes.size && bytes[pos] == 0xFF.toByte()) pos++
            val marker = bytes[pos++].toInt() and 0xFF
            if (marker == 0xDA || marker == 0xD9) break
            val lenPos = pos
            val segLen = ((bytes[pos].toInt() and 0xFF) shl 8) or (bytes[pos + 1].toInt() and 0xFF)
            val payloadStart = pos + 2
            val segEnd = pos + segLen
            if (marker == 0xE1 && segLen > 8 &&
                String(bytes, payloadStart, 6, Charsets.US_ASCII) == "Exif\u0000\u0000") {
                val tiff = bytes.copyOfRange(payloadStart + 6, segEnd)
                val order = if (tiff[0] == 'I'.code.toByte()) ByteOrder.LITTLE_ENDIAN else ByteOrder.BIG_ENDIAN
                val buf = ByteBuffer.wrap(tiff).order(order)
                val ifd0 = buf.getInt(4)
                val ifd0Count = buf.getShort(ifd0).toInt() and 0xFFFF
                var exifPtrPos = -1
                var oldExif = -1
                for (i in 0 until ifd0Count) {
                    val e = ifd0 + 2 + i * 12
                    if ((buf.getShort(e).toInt() and 0xFFFF) == 0x8769) {
                        exifPtrPos = e + 8
                        oldExif = buf.getInt(e + 8)
                        break
                    }
                }
                assertTrue("Source JPEG fixture must have an Exif IFD", exifPtrPos >= 0 && oldExif >= 8)
                val oldCount = buf.getShort(oldExif).toInt() and 0xFFFF
                val entries = mutableListOf<Pair<Int, ByteArray>>()
                for (i in 0 until oldCount) {
                    val e = oldExif + 2 + i * 12
                    val tag = buf.getShort(e).toInt() and 0xFFFF
                    if (tag != 0xA435) entries += tag to tiff.copyOfRange(e, e + 12)
                }
                val newExif = (tiff.size + 1) and 1.inv()
                val newIfdLen = 2 + (entries.size + 1) * 12 + 4
                val payload = (serial + "\u0000").toByteArray(Charsets.US_ASCII)
                val entry = ByteBuffer.allocate(12).order(order)
                    .putShort(0xA435.toShort())
                    .putShort(2)
                    .putInt(payload.size)
                    .putInt(newExif + newIfdLen)
                    .array()
                entries += 0xA435 to entry
                entries.sortBy { it.first }
                val newTiff = ByteArray(newExif + newIfdLen + payload.size)
                System.arraycopy(tiff, 0, newTiff, 0, tiff.size)
                val outBuf = ByteBuffer.wrap(newTiff).order(order)
                outBuf.putInt(exifPtrPos, newExif)
                outBuf.putShort(newExif, entries.size.toShort())
                entries.forEachIndexed { idx, (_, raw) ->
                    System.arraycopy(raw, 0, newTiff, newExif + 2 + idx * 12, 12)
                }
                outBuf.putInt(newExif + 2 + entries.size * 12, 0)
                System.arraycopy(payload, 0, newTiff, newExif + newIfdLen, payload.size)

                val newSegLen = newTiff.size + 8
                val rebuilt = ByteArrayOutputStream()
                rebuilt.write(bytes, 0, lenPos)
                rebuilt.write((newSegLen ushr 8) and 0xFF)
                rebuilt.write(newSegLen and 0xFF)
                rebuilt.write("Exif\u0000\u0000".toByteArray(Charsets.US_ASCII))
                rebuilt.write(newTiff)
                rebuilt.write(bytes, segEnd, bytes.size - segEnd)
                jpegFile.writeBytes(rebuilt.toByteArray())
                return
            }
            pos = segEnd
        }
        fail("Source JPEG fixture had no Exif APP1 segment")
    }
}
