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

    @Test fun defaultSourceReadKeepsTagsOfAFileWhoseNextIfdLiesBeyondTheHeap() {
        val file = java.io.File.createTempFile("rawlab-source", ".pef")
        try {
            SparseTiff.writeWithNextIfdBeyondHeap(file)
            val source = checkNotNull(ExportMetadata.readSource(file))
            assertEquals("TestMake", source.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals(SparseTiff.CAPTURE_TIME, source.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL))
        } finally { file.delete() }
    }

    @Test fun oversizedSourceKeepsCaptureTagsThatPrecedeTheReadLimit() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-bounded-meta").toFile()
        try {
            // 读取上限是 16 MiB。下一个 IFD（预览图链）在 64 MiB 处，
            // ExifInterface 读完所有标签后才跳过去，拍摄标签都在文件开头。
            val small = java.io.File(dir, "small.tif").also { SparseTiff.write(it, length = 4096, ifd0Offset = 8, nextIfdOffset = 0) }
            val large = java.io.File(dir, "large.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val expected = ExifInterface(small)
            val bounded = checkNotNull(ExportMetadata.readSource(large))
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
                SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 0, subIfdOffset = 64L shl 20)
            }
            val bounded = checkNotNull(ExportMetadata.readSource(file))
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
                SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 64L shl 20, nextIfdOffset = 0)
            }
            val bounded = checkNotNull(ExportMetadata.readSource(file))
            assertNull(bounded.getAttribute(ExifInterface.TAG_MAKE))
            assertNull(bounded.getAttribute(ExifInterface.TAG_F_NUMBER))
        } finally {
            dir.deleteRecursively()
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

    @Test fun lensSerialNumber0xA435ReadsWritesAndStripsInTiffJpegAndPng() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-lens-serial").toFile()
        try {
            val minimalTiffLe = byteArrayOf(
                0x49, 0x49, 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00,
                0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            )
            val minimalJpeg = byteArrayOf(
                0xFF.toByte(), 0xD8.toByte(),
                0xFF.toByte(), 0xE1.toByte(), 0x00, 0x16,
                0x45, 0x78, 0x69, 0x66, 0x00, 0x00,
            ) + minimalTiffLe + byteArrayOf(0xFF.toByte(), 0xD9.toByte())
            val exifChunkType = "eXIf".toByteArray(Charsets.US_ASCII)
            val exifCrc = java.util.zip.CRC32().apply { update(exifChunkType); update(minimalTiffLe) }.value.toInt()
            val ihdrData = ByteArray(13).apply { this[3] = 1; this[7] = 1; this[8] = 8; this[9] = 2 }
            val ihdrCrc = java.util.zip.CRC32().apply { update("IHDR".toByteArray()); update(ihdrData) }.value.toInt()
            val iendCrc = java.util.zip.CRC32().apply { update("IEND".toByteArray()) }.value.toInt()
            fun be32(v: Int) = java.nio.ByteBuffer.allocate(4).order(java.nio.ByteOrder.BIG_ENDIAN).putInt(v).array()
            val minimalPng = byteArrayOf(0x89.toByte(), 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A) +
                be32(13) + "IHDR".toByteArray() + ihdrData + be32(ihdrCrc) +
                be32(minimalTiffLe.size) + exifChunkType + minimalTiffLe + be32(exifCrc) +
                be32(0) + "IEND".toByteArray() + be32(iendCrc)

            for ((ext, initial) in listOf("jpg" to minimalJpeg, "png" to minimalPng)) {
                val file = java.io.File(dir, "sample.$ext").apply { writeBytes(initial) }
                assertNull(ExifLensSerialSupport.readFromFile(file))

                ExifLensSerialSupport.writeToImage(file, "LENS-SN-456")
                assertEquals("LENS-SN-456", ExifLensSerialSupport.readFromFile(file))

                ExifLensSerialSupport.writeToImage(file, "SN1")
                assertEquals("SN1", ExifLensSerialSupport.readFromFile(file))

                ExifLensSerialSupport.stripFromImage(file)
                assertNull(ExifLensSerialSupport.readFromFile(file))
                assertFalse(file.readBytes().decodeToString().contains("LENS-SN-456"))
                assertFalse(file.readBytes().decodeToString().contains("SN1"))
            }
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun lensSerialNumber0xA435Respects16MiBBoundedSourceExifBudget() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-lens-serial-bounded").toFile()
        try {
            fun writeSparseTiffWithLensSerial(
                file: java.io.File,
                length: Long,
                ifd0Offset: Long,
                serialValueOffset: Long,
            ) {
                val serial = "LENS-SN-80M\u0000".toByteArray(Charsets.US_ASCII)
                val base = ifd0Offset.toInt()
                val exifIfd = base + 2 + 12 + 4
                val buf = java.nio.ByteBuffer.allocate(64).order(java.nio.ByteOrder.LITTLE_ENDIAN)
                buf.putShort(1)
                buf.putShort(0x8769.toShort()).putShort(4).putInt(1).putInt(exifIfd)
                buf.putInt(0)
                buf.putShort(1)
                buf.putShort(0xA435.toShort()).putShort(2).putInt(serial.size).putInt(serialValueOffset.toInt())
                buf.putInt(0)
                java.io.RandomAccessFile(file, "rw").use { out ->
                    out.setLength(length)
                    out.write(java.nio.ByteBuffer.allocate(8).order(java.nio.ByteOrder.LITTLE_ENDIAN)
                        .put('I'.code.toByte()).put('I'.code.toByte()).putShort(42).putInt(base).array())
                    out.seek(ifd0Offset)
                    out.write(buf.array(), 0, buf.position())
                    out.seek(serialValueOffset)
                    out.write(serial)
                }
            }

            val near = java.io.File(dir, "near-80m.tif").also {
                writeSparseTiffWithLensSerial(it, length = 80L shl 20, ifd0Offset = 8L, serialValueOffset = 128L)
            }
            val farIfd = java.io.File(dir, "far-ifd-80m.tif").also {
                writeSparseTiffWithLensSerial(it, length = 80L shl 20, ifd0Offset = 32L shl 20, serialValueOffset = (32L shl 20) + 128L)
            }
            val farVal = java.io.File(dir, "far-val-80m.tif").also {
                writeSparseTiffWithLensSerial(it, length = 80L shl 20, ifd0Offset = 8L, serialValueOffset = 32L shl 20)
            }

            assertEquals("LENS-SN-80M", checkNotNull(ExportMetadata.readSource(near)).getAttribute(ExifInterface.TAG_LENS_SERIAL_NUMBER))
            assertNull(checkNotNull(ExportMetadata.readSource(farIfd)).getAttribute(ExifInterface.TAG_LENS_SERIAL_NUMBER))
            assertNull(checkNotNull(ExportMetadata.readSource(farVal)).getAttribute(ExifInterface.TAG_LENS_SERIAL_NUMBER))
        } finally {
            dir.deleteRecursively()
        }
    }
}
