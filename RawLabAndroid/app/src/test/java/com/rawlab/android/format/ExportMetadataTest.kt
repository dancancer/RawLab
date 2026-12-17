package com.rawlab.android.format

import androidx.exifinterface.media.ExifInterface
import org.junit.Assert.*
import org.junit.Test
import java.util.Locale

class ExportMetadataTest {
    private class InMemorySharedPreferences : android.content.SharedPreferences {
        private val data = linkedMapOf<String, Any?>()
        override fun getAll(): MutableMap<String, *> = data.toMutableMap()
        override fun getString(key: String?, defValue: String?): String? = data[key] as? String ?: defValue
        override fun getStringSet(key: String?, defValues: MutableSet<String>?): MutableSet<String>? = defValues
        override fun getInt(key: String?, defValue: Int): Int = data[key] as? Int ?: defValue
        override fun getLong(key: String?, defValue: Long): Long = data[key] as? Long ?: defValue
        override fun getFloat(key: String?, defValue: Float): Float = data[key] as? Float ?: defValue
        override fun getBoolean(key: String?, defValue: Boolean): Boolean = data[key] as? Boolean ?: defValue
        override fun contains(key: String?): Boolean = data.containsKey(key)
        override fun edit(): android.content.SharedPreferences.Editor = object : android.content.SharedPreferences.Editor {
            private val pending = linkedMapOf<String, Any?>()
            private var cleared = false
            override fun putString(key: String?, value: String?) = apply { if (key != null) pending[key] = value }
            override fun putStringSet(key: String?, values: MutableSet<String>?) = apply { if (key != null) pending[key] = values }
            override fun putInt(key: String?, value: Int) = apply { if (key != null) pending[key] = value }
            override fun putLong(key: String?, value: Long) = apply { if (key != null) pending[key] = value }
            override fun putFloat(key: String?, value: Float) = apply { if (key != null) pending[key] = value }
            override fun putBoolean(key: String?, value: Boolean) = apply { if (key != null) pending[key] = value }
            override fun remove(key: String?) = apply { if (key != null) pending[key] = null }
            override fun clear() = apply { cleared = true }
            override fun commit(): Boolean { apply(); return true }
            override fun apply() {
                if (cleared) data.clear()
                for ((k, v) in pending) {
                    if (v == null) data.remove(k) else data[k] = v
                }
            }
        }
        override fun registerOnSharedPreferenceChangeListener(listener: android.content.SharedPreferences.OnSharedPreferenceChangeListener?) = Unit
        override fun unregisterOnSharedPreferenceChangeListener(listener: android.content.SharedPreferences.OnSharedPreferenceChangeListener?) = Unit
    }

    @Test fun exportPrivacyDefaultsOffAndPreferenceStorePersists() {
        val defaultTags = ExportMetadata.tagsForExport()
        assertTrue(ExifInterface.TAG_MAKE in defaultTags)
        assertTrue(ExifInterface.TAG_LENS_MODEL in defaultTags)
        assertFalse(ExifInterface.TAG_GPS_LATITUDE in defaultTags)
        assertFalse(ExifInterface.TAG_GPS_LONGITUDE in defaultTags)
        assertFalse(ExifInterface.TAG_BODY_SERIAL_NUMBER in defaultTags)
        assertFalse(ExifInterface.TAG_LENS_SERIAL_NUMBER in defaultTags)
        assertFalse(ExifInterface.TAG_CAMERA_OWNER_NAME in defaultTags)

        val gpsOnly = ExportMetadata.tagsForExport(includeLocation = true, includeSerialNumbers = false)
        assertTrue(ExifInterface.TAG_GPS_LATITUDE in gpsOnly)
        assertFalse(ExifInterface.TAG_BODY_SERIAL_NUMBER in gpsOnly)
        assertFalse(ExifInterface.TAG_CAMERA_OWNER_NAME in gpsOnly)

        val serialsOnly = ExportMetadata.tagsForExport(includeLocation = false, includeSerialNumbers = true)
        assertFalse(ExifInterface.TAG_GPS_LATITUDE in serialsOnly)
        assertTrue(ExifInterface.TAG_BODY_SERIAL_NUMBER in serialsOnly)
        assertTrue(ExifInterface.TAG_LENS_SERIAL_NUMBER in serialsOnly)
        assertTrue(ExifInterface.TAG_CAMERA_OWNER_NAME in serialsOnly)

        val prefs = InMemorySharedPreferences()
        val store = ExportPrivacyPreferenceStore(prefs)
        assertEquals(ExportPrivacyPreferences(includeLocation = false, includeSerialNumbers = false), store.read())
        store.write(ExportPrivacyPreferences(includeLocation = true, includeSerialNumbers = false))
        assertEquals(ExportPrivacyPreferences(includeLocation = true, includeSerialNumbers = false), store.read())
        store.write(ExportPrivacyPreferences(includeLocation = false, includeSerialNumbers = true))
        assertEquals(ExportPrivacyPreferences(includeLocation = false, includeSerialNumbers = true), store.read())
    }
    @Test fun apertureUsesOneDecimalRegardlessOfLocale() {
        val previous = Locale.getDefault()
        try {
            Locale.setDefault(Locale.GERMANY)
            assertEquals("5.6", ExportMetadata.aperture(5.63))
            assertEquals("8.0", ExportMetadata.aperture(8.0))
        } finally { Locale.setDefault(previous) }
    }

    @Test fun shutterUsesExactReciprocalWithoutChangingOtherExposures() {
        for (denominator in listOf(25, 60, 200, 8000)) {
            assertEquals("1/$denominator", ExportMetadata.shutter(1.0 / denominator))
        }
        assertEquals("0.3", ExportMetadata.shutter(.3))
        assertEquals("2.5", ExportMetadata.shutter(2.5))
        assertEquals("1.0", ExportMetadata.shutter(1.0))
    }

    @Test fun missingOrInvalidExposureIsNotInvented() {
        for (value in listOf(0.0, -1.0, Double.NaN, Double.POSITIVE_INFINITY)) {
            assertNull(ExportMetadata.aperture(value))
            assertNull(ExportMetadata.shutter(value))
        }
    }

    @Test fun exportFormatTiffAndWideGamutContracts() {
        assertEquals(listOf(ExportFormat.JPEG, ExportFormat.PNG, ExportFormat.TIFF, ExportFormat.DNG), ExportFormat.available(hdrEditing = false))
        assertEquals(listOf(ExportFormat.JPEG, ExportFormat.HDR_JPEG, ExportFormat.PNG, ExportFormat.DNG), ExportFormat.available(hdrEditing = true))
        assertEquals(ExportFormat.TIFF, ExportFormat.fromPersisted("tif"))
        assertEquals(ExportFormat.TIFF, ExportFormat.fromPersisted("TIFF"))
        assertEquals(ExportFormat.TIFF, ExportFormat.fromNativeValue(5))
        assertTrue(ExportFormat.TIFF.supportsTiffCompression)
        assertTrue(ExportFormat.TIFF.supportsExportColorSpace)
        assertTrue(ExportFormat.JPEG.supportsExportColorSpace)
        assertTrue(ExportFormat.PNG.supportsExportColorSpace)
        assertFalse(ExportFormat.DNG.supportsExportColorSpace)

        assertEquals(TiffCompression.DEFLATE, TiffCompression.fromWireValue("zip"))
        assertEquals(TiffCompression.LZW, TiffCompression.fromWireValue("lzw"))
        assertEquals(ExportColorSpace.DISPLAY_P3, ExportColorSpace.fromWireValue("display_p3"))
        assertEquals(ExportColorSpace.ADOBE_RGB, ExportColorSpace.fromWireValue("adobe_rgb"))
        assertEquals(ExportColorSpace.PROPHOTO_RGB, ExportColorSpace.fromWireValue("prophoto_rgb"))
        assertEquals("1", ExportColorSpace.SRGB.exifColorSpaceTag)
        assertEquals("65535", ExportColorSpace.DISPLAY_P3.exifColorSpaceTag)
        assertEquals("65535", ExportColorSpace.ADOBE_RGB.exifColorSpaceTag)
        assertEquals("65535", ExportColorSpace.PROPHOTO_RGB.exifColorSpaceTag)

        assertTrue(PhotoFiles.isTiffOutput("export.tif"))
        assertTrue(PhotoFiles.isTiffOutput("export.TIFF"))
        assertFalse(PhotoFiles.isTiffOutput("export.jpg"))
        assertEquals(ExportFormat.TIFF, PhotoFiles.exportFormatFor("photo.tif", null))
        assertEquals(ExportFormat.TIFF, PhotoFiles.exportFormatFor("photo", "image/tiff"))
        assertEquals("image/tiff", PhotoFiles.mimeTypeForExtension("tif"))
        assertEquals("image/tiff", PhotoFiles.mimeTypeForExtension("tiff"))
    }

    @Test fun failingToReadSourceMetadataIncludingOutOfMemoryMeansNoSourceMetadata() {
        val file = java.io.File.createTempFile("rawlab-source", ".pef")
        try {
            for (failure in listOf(OutOfMemoryError("injected"), StackOverflowError(),
                    java.io.IOException("injected"), IllegalArgumentException("injected"))) {
                assertNull(failure.toString(), ExportMetadata.readSource(file) { throw failure })
            }
        } finally { file.delete() }
    }

    @Test fun oversizedSourceKeepsCaptureTagsThatPrecedeTheReadLimit() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-bounded-meta").toFile()
        try {
            // 堆上限按 64 MiB 算，读取上限是 16 MiB。下一个 IFD（预览图链）在 64 MiB 处，
            // ExifInterface 读完所有标签后才跳过去，拍摄标签都在文件开头。
            val small = java.io.File(dir, "small.tif").also { writeSparseTiff(it, length = 4096, ifd0Offset = 8, nextIfdOffset = 0) }
            val large = java.io.File(dir, "large.tif").also { writeSparseTiff(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val expected = ExifInterface(small)
            val bounded = checkNotNull(ExportMetadata.readSource(large) { ExportMetadata.readBoundedSource(it, 64L shl 20) })
            assertEquals("TestMake", bounded.getAttribute(ExifInterface.TAG_MAKE))
            for (tag in ExportMetadata.tagsForExport(includeLocation = true, includeSerialNumbers = true)) {
                assertEquals(tag, expected.getAttribute(tag), bounded.getAttribute(tag))
            }
            assertEquals(5.6, bounded.getAttributeDouble(ExifInterface.TAG_F_NUMBER, 0.0), 1e-9)
            assertEquals(1.0 / 250, bounded.getAttributeDouble(ExifInterface.TAG_EXPOSURE_TIME, 0.0), 1e-9)
            BoundedFileInputStream(large, 16L shl 20).use { ExifInterface(it); assertTrue(it.reachedLimit) }
            BoundedFileInputStream(small, 16L shl 20).use { ExifInterface(it); assertFalse(it.reachedLimit) }
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun pointerBeyondTheLimitBeforeTheExifIfdKeepsOnlyEarlierTags() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-bounded-meta").toFile()
        try {
            // K-1 像素位移 PEF 的布局：IFD0 里 SubIFD 指针（第二帧，远在上限之后）排在 Exif IFD 指针前面。
            // 截断读取在 SubIFD 处中止，Exif 段的标签拿不到，只剩之前的 IFD0 标签；导出照常进行（#923 已知限制）。
            val file = java.io.File(dir, "subifd.tif").also {
                writeSparseTiff(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 0, subIfdOffset = 64L shl 20)
            }
            val bounded = checkNotNull(ExportMetadata.readSource(file) { ExportMetadata.readBoundedSource(it, 64L shl 20) })
            assertEquals("TestMake", bounded.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals("Test Model", bounded.getAttribute(ExifInterface.TAG_MODEL))
            assertNull(bounded.getAttribute(ExifInterface.TAG_F_NUMBER))
            assertNull(bounded.getAttribute(ExifInterface.TAG_EXPOSURE_TIME))
            BoundedFileInputStream(file, 16L shl 20).use { ExifInterface(it); assertTrue(it.reachedLimit) }
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun sourceWhoseMetadataLiesBeyondTheReadLimitHasNoCaptureTagsButStillReads() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-bounded-meta").toFile()
        try {
            // 像 IIQ 那样第一个 IFD 在文件末尾：超出读取上限，读不到标签，但也不报错、不整文件缓存。
            val file = java.io.File(dir, "tail.tif").also {
                writeSparseTiff(it, length = 80L shl 20, ifd0Offset = 64L shl 20, nextIfdOffset = 0)
            }
            val bounded = checkNotNull(ExportMetadata.readSource(file) { ExportMetadata.readBoundedSource(it, 64L shl 20) })
            assertNull(bounded.getAttribute(ExifInterface.TAG_MAKE))
            assertNull(bounded.getAttribute(ExifInterface.TAG_F_NUMBER))
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun sourceReadLimitIsAnEighthOfTheHeapWithAFloor() {
        assertEquals(32L shl 20, ExportMetadata.sourceReadLimit(256L shl 20))
        assertEquals(64L shl 20, ExportMetadata.sourceReadLimit(512L shl 20))
        assertEquals(16L shl 20, ExportMetadata.sourceReadLimit(64L shl 20))
    }

    @Test fun boundedFileInputStreamEndsAtTheLimit() {
        val file = java.io.File.createTempFile("rawlab-bounded", ".bin")
        try {
            file.writeBytes(ByteArray(100) { it.toByte() })
            BoundedFileInputStream(file, 10).use { stream ->
                assertEquals(10, stream.available())
                assertEquals(0, stream.read())
                val buffer = ByteArray(100)
                assertEquals(9, stream.read(buffer))
                assertArrayEquals(ByteArray(9) { (it + 1).toByte() }, buffer.copyOf(9))
                assertFalse(stream.reachedLimit)
                assertEquals(-1, stream.read())
                assertTrue(stream.reachedLimit)
                assertEquals(-1, stream.read(buffer, 0, buffer.size))
                assertEquals(0, stream.available())
            }
            BoundedFileInputStream(file, 10).use { stream ->
                assertEquals(10L, stream.skip(50))
                assertFalse(stream.reachedLimit)
                assertEquals(0L, stream.skip(1))
                assertTrue(stream.reachedLimit)
                assertEquals(-1, stream.read())
            }
        } finally { file.delete() }
    }

    // 小端 TIFF：IFD0 带 Make、Model、可选的 SubIFD 指针和 Exif IFD 指针，Exif IFD 带曝光时间、光圈和 ISO，
    // 都放在 ifd0Offset 开始的一小段里；其余部分用 setLength 撑出稀疏的零。
    private fun writeSparseTiff(file: java.io.File, length: Long, ifd0Offset: Long, nextIfdOffset: Long, subIfdOffset: Long = 0) {
        val block = java.nio.ByteBuffer.allocate(256).order(java.nio.ByteOrder.LITTLE_ENDIAN)
        val base = ifd0Offset.toInt()
        val make = "TestMake\u0000".toByteArray(Charsets.US_ASCII)
        val model = "Test Model\u0000".toByteArray(Charsets.US_ASCII)
        val ifd0Entries = if (subIfdOffset > 0) 4 else 3
        val exifIfd = base + 2 + ifd0Entries * 12 + 4
        val exifData = exifIfd + 2 + 3 * 12 + 4
        val makeAt = exifData + 16
        val modelAt = makeAt + make.size
        fun entry(tag: Int, type: Int, count: Int, value: Int) {
            block.putShort(tag.toShort()).putShort(type.toShort()).putInt(count).putInt(value)
        }
        block.putShort(ifd0Entries.toShort())
        entry(0x010F, 2, make.size, makeAt)
        entry(0x0110, 2, model.size, modelAt)
        if (subIfdOffset > 0) entry(0x014A, 4, 1, subIfdOffset.toInt())
        entry(0x8769, 4, 1, exifIfd)
        block.putInt(nextIfdOffset.toInt())
        block.putShort(3)
        entry(0x829A, 5, 1, exifData)
        entry(0x829D, 5, 1, exifData + 8)
        entry(0x8827, 3, 1, 100)
        block.putInt(0)
        block.putInt(1).putInt(250).putInt(56).putInt(10)
        block.put(make).put(model)
        java.io.RandomAccessFile(file, "rw").use { out ->
            out.setLength(length)
            out.write(java.nio.ByteBuffer.allocate(8).order(java.nio.ByteOrder.LITTLE_ENDIAN)
                .put('I'.code.toByte()).put('I'.code.toByte()).putShort(42).putInt(base).array())
            out.seek(ifd0Offset)
            out.write(block.array(), 0, block.position())
        }
    }

    @Test fun preserveSkipsTiffFilesWithoutRewritingBytes() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-tiff-meta").toFile()
        try {
            val input = java.io.File(dir, "in.jpg").apply { writeBytes(byteArrayOf(1, 2, 3)) }
            val output = java.io.File(dir, "out.tif").apply { writeBytes(byteArrayOf(0x49, 0x49, 0x2A, 0x00, 99)) }
            ExportMetadata.preserve(input, output, exportColorSpace = ExportColorSpace.DISPLAY_P3)
            assertArrayEquals(byteArrayOf(0x49, 0x49, 0x2A, 0x00, 99), output.readBytes())
        } finally {
            dir.deleteRecursively()
        }
    }
}
