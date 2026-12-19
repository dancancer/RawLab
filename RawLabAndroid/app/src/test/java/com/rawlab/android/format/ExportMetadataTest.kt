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
            assertThrows(kotlinx.coroutines.CancellationException::class.java) {
                ExportMetadata.readSource(file) { throw kotlinx.coroutines.CancellationException("cancelled") }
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

    @Test fun pointerBeyondTheLimitBeforeTheExifIfdRecoversAllCaptureTagsNatively() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-bounded-meta").toFile()
        try {
            // K-1 像素位移 PEF 的布局：IFD0 里 SubIFD 指针（第二帧，远在上限之后）排在 Exif IFD 指针前面。
            // 截断读取在 SubIFD 处中止，但原生核心按随机寻址补齐 Exif 段全部拍摄标签（#925）。
            val file = java.io.File(dir, "subifd.tif").also {
                SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 0, subIfdOffset = 64L shl 20)
            }
            val bounded = checkNotNull(ExportMetadata.readSource(file))
            assertTrue(bounded.truncated)
            assertEquals("TestMake", bounded.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals("Test Model", bounded.getAttribute(ExifInterface.TAG_MODEL))
            assertEquals(SparseTiff.CAPTURE_TIME, bounded.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL))
            assertEquals(SparseTiff.CAPTURE_OFFSET, bounded.getAttribute(ExifInterface.TAG_OFFSET_TIME_ORIGINAL))
            assertEquals(5.6, bounded.getAttributeDouble(ExifInterface.TAG_F_NUMBER, 0.0), 1e-9)
            assertEquals(1.0 / 250, bounded.getAttributeDouble(ExifInterface.TAG_EXPOSURE_TIME, 0.0), 1e-9)
            assertEquals(100, bounded.getAttributeInt(ExifInterface.TAG_PHOTOGRAPHIC_SENSITIVITY, 0))
            BoundedFileInputStream(file, 16L shl 20).use { ExifInterface(it); assertTrue(it.reachedLimit) }
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun sourceWhoseMetadataLiesBeyondTheReadLimitRecoversAllCaptureTagsNatively() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-bounded-meta").toFile()
        try {
            // 像 IIQ 那样第一个 IFD 在文件末尾：ExifInterface 截断读取拿不到标签，
            // 原生核心按随机寻址无整文件缓冲地补齐全部拍摄标签（#925）。
            val file = java.io.File(dir, "tail.tif").also {
                SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 64L shl 20, nextIfdOffset = 0)
            }
            val bounded = checkNotNull(ExportMetadata.readSource(file))
            assertTrue(bounded.truncated)
            assertEquals("TestMake", bounded.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals("Test Model", bounded.getAttribute(ExifInterface.TAG_MODEL))
            assertEquals(SparseTiff.CAPTURE_TIME, bounded.getAttribute(ExifInterface.TAG_DATETIME))
            assertEquals(SparseTiff.CAPTURE_TIME, bounded.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL))
            assertEquals(SparseTiff.CAPTURE_OFFSET, bounded.getAttribute(ExifInterface.TAG_OFFSET_TIME_ORIGINAL))
            assertEquals(5.6, bounded.getAttributeDouble(ExifInterface.TAG_F_NUMBER, 0.0), 1e-9)
            assertEquals(1.0 / 250, bounded.getAttributeDouble(ExifInterface.TAG_EXPOSURE_TIME, 0.0), 1e-9)
            assertEquals(100, bounded.getAttributeInt(ExifInterface.TAG_PHOTOGRAPHIC_SENSITIVITY, 0))
            assertEquals("5.6", ExportMetadata.aperture(bounded.getAttributeDouble(ExifInterface.TAG_F_NUMBER, Double.NaN)))
            assertEquals("1/250", ExportMetadata.shutter(bounded.getAttributeDouble(ExifInterface.TAG_EXPOSURE_TIME, Double.NaN)))
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun nativeFallbackLightSourceOverridesTruncatedDefaultAndHandlesErrorsAndJson() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-native-fallback").toFile()
        try {
            val tail = java.io.File(dir, "tail-light.tif").also {
                SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 64L shl 20, nextIfdOffset = 0)
            }
            // Truncated ExifInterface synthesizes LightSource="0"; native LightSource="1" must win.
            val merged = SourceExif.readTags(tail, "export") {
                mapOf(
                    ExifInterface.TAG_MAKE to "Phase One",
                    ExifInterface.TAG_LIGHT_SOURCE to "1",
                    ExifInterface.TAG_F_NUMBER to "560/100",
                    ExifInterface.TAG_EXPOSURE_TIME to "8000/1000000",
                    ExifInterface.TAG_LENS_SERIAL_NUMBER to "TAIL-LENS-925",
                )
            }
            assertEquals("Phase One", merged.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals("1", merged.getAttribute(ExifInterface.TAG_LIGHT_SOURCE))
            assertEquals(1, merged.getAttributeInt(ExifInterface.TAG_LIGHT_SOURCE, 0))
            assertEquals(5.6, merged.getAttributeDouble(ExifInterface.TAG_F_NUMBER, Double.NaN), 1e-9)
            assertEquals(0.008, merged.getAttributeDouble(ExifInterface.TAG_EXPOSURE_TIME, Double.NaN), 1e-9)
            assertEquals("TAIL-LENS-925", merged.getAttribute(ExifInterface.TAG_LENS_SERIAL_NUMBER))

            // Native fallback errors degrade cleanly instead of failing export.
            val oomDegraded = SourceExif.readTags(tail, "export") { throw OutOfMemoryError("native oom") }
            assertNull(oomDegraded.getAttribute(ExifInterface.TAG_MAKE))

            // Ordinary <=16 MiB files never invoke native fallback and keep byte-identical tags.
            val small = java.io.File(dir, "small.tif").also {
                SparseTiff.write(it, length = 4096, ifd0Offset = 8, nextIfdOffset = 0)
            }
            val expected = ExifInterface(small)
            val ordinary = SourceExif.readTags(small, "export") { error("ordinary file must not call native fallback") }
            assertFalse(ordinary.truncated)
            for (tag in ExportMetadata.tagsForExport(includeLocation = true, includeSerialNumbers = true)) {
                assertEquals(tag, expected.getAttribute(tag), ordinary.getAttribute(tag))
            }

            // JSON parser handles escaped NUL bytes (GPSVersionID) and malformed input safely.
            val parsed = com.rawlab.android.engine.NativeProcessor.parseCaptureMetadataJson(
                """{"Make":"Phase One","GPSVersionID":"\u0002\u0003\u0000\u0000","Bad":123}"""
            )
            assertEquals("Phase One", parsed[ExifInterface.TAG_MAKE])
            assertEquals("\u0002\u0003\u0000\u0000", parsed[ExifInterface.TAG_GPS_VERSION_ID])
            assertFalse("Bad" in parsed)
            assertTrue(com.rawlab.android.engine.NativeProcessor.parseCaptureMetadataJson("not-json").isEmpty())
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

    @Test fun readSourceCarriesLensSerialNumberAcrossTiffRawAndRasterContainers() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-lens-sn-read").toFile()
        try {
            val leTiff = buildTiffWithLensSerial(littleEndian = true, magic = 42, serial = "LENS-SN-456")
            val beTiff = buildTiffWithLensSerial(littleEndian = false, magic = 42, serial = "BE-LENS-789")
            val shortInlineTiff = buildTiffWithLensSerial(littleEndian = true, magic = 42, serial = "S12")
            val orfTiff = buildTiffWithLensSerial(littleEndian = true, magic = 0x4F52, serial = "ORF-SN-11")
            val rw2Tiff = buildTiffWithLensSerial(littleEndian = true, magic = 0x0055, serial = "RW2-SN-22")
            val bigTiff = buildBigTiffWithLensSerial("BIG-LENS-99")

            val cases = listOf(
                ("le.dng" to leTiff) to "LENS-SN-456",
                ("be.tif" to beTiff) to "BE-LENS-789",
                ("short.dng" to shortInlineTiff) to "S12",
                ("sample.orf" to orfTiff) to "ORF-SN-11",
                ("sample.rw2" to rw2Tiff) to "RW2-SN-22",
                ("sample.btf" to bigTiff) to "BIG-LENS-99",
                ("sample.jpg" to buildMinimalJpeg(leTiff, includeLeadingXmp = true)) to "LENS-SN-456",
                ("sample.png" to buildMinimalPng(beTiff)) to "BE-LENS-789",
                ("sample.webp" to buildMinimalWebP(leTiff)) to "LENS-SN-456",
                ("sample.raf" to buildMinimalRaf(buildMinimalJpeg(leTiff))) to "LENS-SN-456",
                ("sample.heic" to buildMinimalHeic(leTiff)) to "LENS-SN-456",
                ("sample.cr3" to buildMinimalCr3("CR3-LENS-55")) to "CR3-LENS-55",
            )
            for ((fileAndBytes, expectedSerial) in cases) {
                val (name, bytes) = fileAndBytes
                val file = java.io.File(dir, name).apply { writeBytes(bytes) }
                val source = checkNotNull(ExportMetadata.readSource(file)) { name }
                assertEquals(name, expectedSerial, source.getAttribute(ExifInterface.TAG_LENS_SERIAL_NUMBER))
            }

            // Oversized >16 MiB sparse TIFF with lens serial in early Exif IFD stays within heap budget.
            val oversized = java.io.File(dir, "oversized.arw").apply {
                java.io.RandomAccessFile(this, "rw").use { raf ->
                    raf.setLength(20L shl 20)
                    raf.write(leTiff)
                }
            }
            val oversizedSource = checkNotNull(ExportMetadata.readSource(oversized))
            assertEquals("LENS-SN-456", oversizedSource.getAttribute(ExifInterface.TAG_LENS_SERIAL_NUMBER))
            assertEquals("SONY", oversizedSource.getAttribute(ExifInterface.TAG_MAKE))
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun exifLensSerialWritesIntoJpegAndPngWithoutAlteringImageDataOrOtherExifTags() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-lens-sn-write").toFile()
        try {
            for (littleEndian in listOf(true, false)) {
                val baseTiff = buildTiffWithoutLensSerial(littleEndian = littleEndian)
                val ifd0OnlyTiff = buildIfd0OnlyTiff(littleEndian = littleEndian)
                for (ext in listOf("jpg", "png")) {
                    fun wrap(tiff: ByteArray) = if (ext == "jpg") buildMinimalJpeg(tiff) else buildMinimalPng(tiff)
                    val outFile = java.io.File(dir, "out-$littleEndian.$ext").apply { writeBytes(wrap(baseTiff)) }
                    val expectedPayload = if (ext == "jpg") jpegScanBytes(outFile.readBytes()) else pngImageChunks(outFile.readBytes())

                    assertTrue("$ext le=$littleEndian write", ExifLensSerial.write(outFile, "LENS-SN-456"))
                    assertEquals("$ext le=$littleEndian independent read", "LENS-SN-456", readIndependentLensSerial(outFile))
                    assertEquals(
                        "$ext le=$littleEndian SourceExif read",
                        "LENS-SN-456",
                        checkNotNull(ExportMetadata.readSource(outFile)).getAttribute(ExifInterface.TAG_LENS_SERIAL_NUMBER),
                    )
                    // Existing EXIF tags must remain intact and readable by androidx ExifInterface.
                    val exif = ExifInterface(outFile)
                    assertEquals("SONY", exif.getAttribute(ExifInterface.TAG_MAKE))
                    assertEquals("BODY-SN-123", exif.getAttribute(ExifInterface.TAG_BODY_SERIAL_NUMBER))
                    assertEquals("Fixture Owner", exif.getAttribute(ExifInterface.TAG_CAMERA_OWNER_NAME))
                    val actualPayload = if (ext == "jpg") jpegScanBytes(outFile.readBytes()) else pngImageChunks(outFile.readBytes())
                    assertArrayEquals("$ext le=$littleEndian image payload untouched", expectedPayload, actualPayload)

                    // Second write with same serial is an idempotent no-op.
                    val snapshot = outFile.readBytes()
                    assertTrue(ExifLensSerial.write(outFile, "LENS-SN-456"))
                    assertArrayEquals("$ext le=$littleEndian idempotent rewrite", snapshot, outFile.readBytes())

                    // Replacing with a short <=3-char inline ASCII serial works cleanly.
                    assertTrue(ExifLensSerial.write(outFile, "S12"))
                    assertEquals("$ext le=$littleEndian short inline serial", "S12", readIndependentLensSerial(outFile))
                    assertEquals("BODY-SN-123", ExifInterface(outFile).getAttribute(ExifInterface.TAG_BODY_SERIAL_NUMBER))

                    // TIFF whose IFD0 initially lacks an Exif IFD pointer (0x8769) also receives 0xA435 cleanly.
                    val noExifIfd = java.io.File(dir, "ifd0-only-$littleEndian.$ext").apply { writeBytes(wrap(ifd0OnlyTiff)) }
                    assertTrue(ExifLensSerial.write(noExifIfd, "LENS-SN-456"))
                    assertEquals("LENS-SN-456", readIndependentLensSerial(noExifIfd))
                    assertEquals("SONY", ExifInterface(noExifIfd).getAttribute(ExifInterface.TAG_MAKE))
                }
            }
        } finally {
            dir.deleteRecursively()
        }
    }

    private fun buildTiffWithoutLensSerial(littleEndian: Boolean): ByteArray {
        val order = if (littleEndian) java.nio.ByteOrder.LITTLE_ENDIAN else java.nio.ByteOrder.BIG_ENDIAN
        val make = "SONY\u0000".toByteArray(Charsets.US_ASCII)
        val owner = "Fixture Owner\u0000".toByteArray(Charsets.US_ASCII)
        val body = "BODY-SN-123\u0000".toByteArray(Charsets.US_ASCII)
        val ifd0Offset = 8
        val ifd0Count = 2
        val exifIfdOffset = ifd0Offset + 2 + ifd0Count * 12 + 4
        val exifCount = 2
        val dataStart = exifIfdOffset + 2 + exifCount * 12 + 4
        val makeAt = dataStart
        val ownerAt = makeAt + make.size
        val bodyAt = ownerAt + owner.size
        val buf = java.nio.ByteBuffer.allocate(bodyAt + body.size).order(order)
        buf.put(if (littleEndian) 'I'.code.toByte() else 'M'.code.toByte())
        buf.put(if (littleEndian) 'I'.code.toByte() else 'M'.code.toByte())
        buf.putShort(42).putInt(ifd0Offset)
        buf.putShort(ifd0Count.toShort())
        buf.putShort(0x010F.toShort()).putShort(2).putInt(make.size).putInt(makeAt)
        buf.putShort(0x8769.toShort()).putShort(4).putInt(1).putInt(exifIfdOffset)
        buf.putInt(0)
        buf.putShort(exifCount.toShort())
        buf.putShort(0xA430.toShort()).putShort(2).putInt(owner.size).putInt(ownerAt)
        buf.putShort(0xA431.toShort()).putShort(2).putInt(body.size).putInt(bodyAt)
        buf.putInt(0)
        buf.put(make).put(owner).put(body)
        return buf.array()
    }

    private fun buildIfd0OnlyTiff(littleEndian: Boolean): ByteArray {
        val order = if (littleEndian) java.nio.ByteOrder.LITTLE_ENDIAN else java.nio.ByteOrder.BIG_ENDIAN
        val make = "SONY\u0000".toByteArray(Charsets.US_ASCII)
        val dataStart = 8 + 2 + 12 + 4
        val buf = java.nio.ByteBuffer.allocate(dataStart + make.size).order(order)
        buf.put(if (littleEndian) 'I'.code.toByte() else 'M'.code.toByte())
        buf.put(if (littleEndian) 'I'.code.toByte() else 'M'.code.toByte())
        buf.putShort(42).putInt(8)
        buf.putShort(1)
        buf.putShort(0x010F.toShort()).putShort(2).putInt(make.size).putInt(dataStart)
        buf.putInt(0)
        buf.put(make)
        return buf.array()
    }

    private fun buildTiffWithLensSerial(littleEndian: Boolean, magic: Int, serial: String): ByteArray {
        val order = if (littleEndian) java.nio.ByteOrder.LITTLE_ENDIAN else java.nio.ByteOrder.BIG_ENDIAN
        val make = "SONY\u0000".toByteArray(Charsets.US_ASCII)
        val owner = "Fixture Owner\u0000".toByteArray(Charsets.US_ASCII)
        val body = "BODY-SN-123\u0000".toByteArray(Charsets.US_ASCII)
        val lens = "$serial\u0000".toByteArray(Charsets.US_ASCII)
        val ifd0Offset = 8
        val ifd0Count = 2 // Make + ExifIFD
        val exifIfdOffset = ifd0Offset + 2 + ifd0Count * 12 + 4
        val exifCount = 3 // CameraOwnerName + BodySerialNumber + LensSerialNumber
        val dataStart = exifIfdOffset + 2 + exifCount * 12 + 4
        val makeAt = dataStart
        val ownerAt = makeAt + make.size
        val bodyAt = ownerAt + owner.size
        val lensAt = bodyAt + body.size
        val total = lensAt + if (lens.size > 4) lens.size else 0
        val buf = java.nio.ByteBuffer.allocate(total).order(order)
        buf.put(if (littleEndian) 'I'.code.toByte() else 'M'.code.toByte())
        buf.put(if (littleEndian) 'I'.code.toByte() else 'M'.code.toByte())
        buf.putShort(magic.toShort())
        buf.putInt(ifd0Offset)

        fun entry(tag: Int, type: Int, count: Int, value: Int) {
            buf.putShort(tag.toShort()).putShort(type.toShort()).putInt(count).putInt(value)
        }
        buf.putShort(ifd0Count.toShort())
        entry(0x010F, 2, make.size, makeAt)
        entry(0x8769, 4, 1, exifIfdOffset)
        buf.putInt(0)

        buf.putShort(exifCount.toShort())
        entry(0xA430, 2, owner.size, ownerAt)
        entry(0xA431, 2, body.size, bodyAt)
        if (lens.size <= 4) {
            buf.putShort(0xA435.toShort()).putShort(2).putInt(lens.size)
            val padded = ByteArray(4)
            System.arraycopy(lens, 0, padded, 0, lens.size)
            buf.put(padded)
        } else {
            entry(0xA435, 2, lens.size, lensAt)
        }
        buf.putInt(0)

        buf.put(make).put(owner).put(body)
        if (lens.size > 4) buf.put(lens)
        return buf.array()
    }

    private fun buildBigTiffWithLensSerial(serial: String): ByteArray {
        val order = java.nio.ByteOrder.LITTLE_ENDIAN
        val lens = "$serial\u0000".toByteArray(Charsets.US_ASCII)
        val ifd0 = 16L
        val exifIfd = ifd0 + 8 + 20 + 8
        val dataAt = exifIfd + 8 + 20 + 8
        val total = dataAt.toInt() + if (lens.size > 8) lens.size else 0
        val buf = java.nio.ByteBuffer.allocate(total).order(order)
        buf.put('I'.code.toByte()).put('I'.code.toByte()).putShort(43).putShort(8).putShort(0).putLong(ifd0)
        buf.putLong(1L)
        buf.putShort(0x8769.toShort()).putShort(16).putLong(1L).putLong(exifIfd)
        buf.putLong(0L)
        buf.putLong(1L)
        buf.putShort(0xA435.toShort()).putShort(2).putLong(lens.size.toLong())
        if (lens.size <= 8) {
            val inline = ByteArray(8)
            System.arraycopy(lens, 0, inline, 0, lens.size)
            buf.put(inline)
        } else {
            buf.putLong(dataAt)
        }
        buf.putLong(0L)
        if (lens.size > 8) buf.put(lens)
        return buf.array()
    }

    private fun buildMinimalJpeg(exifTiff: ByteArray?, includeLeadingXmp: Boolean = false): ByteArray {
        // Minimal valid 1x1 baseline grayscale JPEG (SOF0 + DQT + DHT + SOS + 1x1 scan + EOI).
        val body = byteArrayOf(
            0xFF.toByte(), 0xDB.toByte(), 0x00, 0x43, 0x00,
            *ByteArray(64) { 1 },
            0xFF.toByte(), 0xC0.toByte(), 0x00, 0x0B, 0x08, 0x00, 0x01, 0x00, 0x01, 0x01, 0x01, 0x11, 0x00,
            0xFF.toByte(), 0xC4.toByte(), 0x00, 0x14, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0xFF.toByte(), 0xC4.toByte(), 0x00, 0x14, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0xFF.toByte(), 0xDA.toByte(), 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3F, 0x00, 0x3F,
            0xFF.toByte(), 0xD9.toByte(),
        )
        val out = java.io.ByteArrayOutputStream()
        out.write(byteArrayOf(0xFF.toByte(), 0xD8.toByte()))
        if (includeLeadingXmp) {
            val xmp = "http://ns.adobe.com/xap/1.0/\u0000<x:xmpmeta/>".toByteArray(Charsets.US_ASCII)
            val len = xmp.size + 2
            out.write(byteArrayOf(0xFF.toByte(), 0xFF.toByte(), 0xE1.toByte(), (len ushr 8).toByte(), len.toByte()))
            out.write(xmp)
        }
        if (exifTiff != null) {
            val len = exifTiff.size + 8
            out.write(byteArrayOf(0xFF.toByte(), 0xE1.toByte(), (len ushr 8).toByte(), len.toByte()))
            out.write("Exif\u0000\u0000".toByteArray(Charsets.US_ASCII))
            out.write(exifTiff)
        }
        out.write(body)
        return out.toByteArray()
    }

    private fun buildMinimalPng(exifTiff: ByteArray?): ByteArray {
        fun chunk(type: String, data: ByteArray): ByteArray {
            val typeBytes = type.toByteArray(Charsets.US_ASCII)
            val crc = java.util.zip.CRC32().apply { update(typeBytes); update(data) }.value
            return java.nio.ByteBuffer.allocate(12 + data.size).order(java.nio.ByteOrder.BIG_ENDIAN)
                .putInt(data.size).put(typeBytes).put(data).putInt(crc.toInt()).array()
        }
        val ihdr = byteArrayOf(0, 0, 0, 1, 0, 0, 0, 1, 8, 2, 0, 0, 0)
        val deflater = java.util.zip.Deflater().apply { setInput(byteArrayOf(0, 24, 130.toByte(), 215.toByte())); finish() }
        val tmp = ByteArray(64)
        val idatLen = deflater.deflate(tmp)
        deflater.end()
        val out = java.io.ByteArrayOutputStream()
        out.write(byteArrayOf(0x89.toByte(), 'P'.code.toByte(), 'N'.code.toByte(), 'G'.code.toByte(), 0x0D, 0x0A, 0x1A, 0x0A))
        out.write(chunk("IHDR", ihdr))
        if (exifTiff != null) out.write(chunk("eXIf", exifTiff))
        out.write(chunk("IDAT", tmp.copyOf(idatLen)))
        out.write(chunk("IEND", ByteArray(0)))
        return out.toByteArray()
    }

    private fun buildMinimalWebP(exifTiff: ByteArray): ByteArray {
        val vp8x = ByteArray(10).apply { this[0] = 0x08 } // EXIF flag
        val exifChunkSize = 8 + exifTiff.size + (exifTiff.size and 1)
        val riffSize = 4 + (8 + vp8x.size) + exifChunkSize
        val buf = java.nio.ByteBuffer.allocate(8 + riffSize).order(java.nio.ByteOrder.LITTLE_ENDIAN)
        buf.put("RIFF".toByteArray(Charsets.US_ASCII)).putInt(riffSize).put("WEBP".toByteArray(Charsets.US_ASCII))
        buf.put("VP8X".toByteArray(Charsets.US_ASCII)).putInt(vp8x.size).put(vp8x)
        buf.put("EXIF".toByteArray(Charsets.US_ASCII)).putInt(exifTiff.size).put(exifTiff)
        if ((exifTiff.size and 1) != 0) buf.put(0)
        return buf.array()
    }

    private fun buildMinimalRaf(jpeg: ByteArray): ByteArray {
        val header = ByteArray(96)
        "FUJIFILMCCD-RAW ".toByteArray(Charsets.US_ASCII).copyInto(header, 0)
        java.nio.ByteBuffer.wrap(header).order(java.nio.ByteOrder.BIG_ENDIAN).apply {
            putInt(84, header.size)
            putInt(88, jpeg.size)
        }
        return header + jpeg
    }

    private fun buildMinimalHeic(exifTiff: ByteArray): ByteArray {
        fun box(type: String, payload: ByteArray): ByteArray =
            java.nio.ByteBuffer.allocate(8 + payload.size).order(java.nio.ByteOrder.BIG_ENDIAN)
                .putInt(8 + payload.size).put(type.toByteArray(Charsets.US_ASCII)).put(payload).array()

        val ftyp = box("ftyp", "heic\u0000\u0000\u0000\u0000mif1heic".toByteArray(Charsets.US_ASCII))
        val infe = box("infe", byteArrayOf(2, 0, 0, 0, 0, 1, 0, 0) + "Exif\u0000".toByteArray(Charsets.US_ASCII))
        val iinf = box("iinf", byteArrayOf(0, 0, 0, 0, 0, 1) + infe)
        val exifPayload = byteArrayOf(0, 0, 0, 0) + exifTiff
        // Build placeholder iloc to measure exact meta box size, then patch absolute offset of mdat payload.
        fun makeMeta(exifOffset: Int): ByteArray {
            val ilocPayload = java.nio.ByteBuffer.allocate(4 + 2 + 2 + 2 + 2 + 2 + 8).order(java.nio.ByteOrder.BIG_ENDIAN)
                .putInt(0) // version=0 flags=0
                .put(0x44) // offSize=4, lenSize=4
                .put(0x00) // baseOffSize=0
                .putShort(1) // itemCount=1
                .putShort(1) // itemId=1
                .putShort(0) // dataRef=0
                .putShort(1) // extentCount=1
                .putInt(exifOffset)
                .putInt(exifPayload.size)
                .array()
            val iloc = box("iloc", ilocPayload)
            return box("meta", byteArrayOf(0, 0, 0, 0) + iinf + iloc)
        }
        val metaPlaceholder = makeMeta(0)
        val mdatDataOffset = ftyp.size + metaPlaceholder.size + 8
        val meta = makeMeta(mdatDataOffset)
        val mdat = box("mdat", exifPayload)
        return ftyp + meta + mdat
    }

    private fun buildMinimalCr3(serial: String): ByteArray {
        fun box(type: String, payload: ByteArray): ByteArray =
            java.nio.ByteBuffer.allocate(8 + payload.size).order(java.nio.ByteOrder.BIG_ENDIAN)
                .putInt(8 + payload.size).put(type.toByteArray(Charsets.US_ASCII)).put(payload).array()

        // In CR3, CMT2 is a TIFF header whose IFD0 directly holds Exif IFD tags.
        val lens = "$serial\u0000".toByteArray(Charsets.US_ASCII)
        val cmt2Tiff = java.nio.ByteBuffer.allocate(8 + 2 + 12 + 4 + lens.size).order(java.nio.ByteOrder.LITTLE_ENDIAN)
            .put('I'.code.toByte()).put('I'.code.toByte()).putShort(42).putInt(8)
            .putShort(1)
            .putShort(0xA435.toShort()).putShort(2).putInt(lens.size).putInt(8 + 2 + 12 + 4)
            .putInt(0)
            .put(lens)
            .array()
        val canonUuid = byteArrayOf(
            0x85.toByte(), 0xC0.toByte(), 0xB6.toByte(), 0x87.toByte(),
            0x82.toByte(), 0x0F, 0x11, 0xE0.toByte(),
            0x81.toByte(), 0x11, 0xF4.toByte(), 0xCE.toByte(),
            0x46, 0x2B, 0x6A, 0x48,
        )
        val ftyp = box("ftyp", "crx \u0000\u0000\u0000\u0000crx ".toByteArray(Charsets.US_ASCII))
        val uuid = box("uuid", canonUuid + box("CMT2", cmt2Tiff))
        val moov = box("moov", uuid)
        return ftyp + moov
    }

    private fun readIndependentLensSerial(file: java.io.File): String? {
        val bytes = file.readBytes()
        val tiff = when {
            bytes.size >= 2 && bytes[0] == 0xFF.toByte() && bytes[1] == 0xD8.toByte() -> {
                var pos = 2
                var found: ByteArray? = null
                while (pos + 4 <= bytes.size && bytes[pos] == 0xFF.toByte()) {
                    pos++
                    while (pos < bytes.size && bytes[pos] == 0xFF.toByte()) pos++
                    val marker = bytes[pos++].toInt() and 0xFF
                    if (marker == 0xDA || marker == 0xD9) break
                    if (marker == 0x01 || marker in 0xD0..0xD8) continue
                    val segLen = ((bytes[pos].toInt() and 0xFF) shl 8) or (bytes[pos + 1].toInt() and 0xFF)
                    if (marker == 0xE1 && segLen > 8 &&
                        String(bytes, pos + 2, 6, Charsets.US_ASCII) == "Exif\u0000\u0000") {
                        found = bytes.copyOfRange(pos + 8, pos + segLen)
                        break
                    }
                    pos += segLen
                }
                found
            }
            bytes.size >= 8 && bytes[0] == 0x89.toByte() && String(bytes, 1, 3, Charsets.US_ASCII) == "PNG" -> {
                var pos = 8
                var found: ByteArray? = null
                while (pos + 12 <= bytes.size) {
                    val len = java.nio.ByteBuffer.wrap(bytes, pos, 4).order(java.nio.ByteOrder.BIG_ENDIAN).int
                    val type = String(bytes, pos + 4, 4, Charsets.US_ASCII)
                    if (type == "eXIf") {
                        val expectedCrc = java.nio.ByteBuffer.wrap(bytes, pos + 8 + len, 4)
                            .order(java.nio.ByteOrder.BIG_ENDIAN).int.toLong() and 0xFFFFFFFFL
                        val actualCrc = java.util.zip.CRC32().apply { update(bytes, pos + 4, 4 + len) }.value
                        assertEquals("PNG eXIf CRC32 must be valid", expectedCrc, actualCrc)
                        found = bytes.copyOfRange(pos + 8, pos + 8 + len)
                        break
                    }
                    if (type == "IEND") break
                    pos += 12 + len
                }
                found
            }
            else -> null
        } ?: return null
        val order = if (tiff[0] == 'I'.code.toByte()) java.nio.ByteOrder.LITTLE_ENDIAN else java.nio.ByteOrder.BIG_ENDIAN
        val buf = java.nio.ByteBuffer.wrap(tiff).order(order)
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
        for (i in 0 until exifCount) {
            val e = exifIfd + 2 + i * 12
            val tag = buf.getShort(e).toInt() and 0xFFFF
            assertTrue("Exif IFD tags must stay sorted ($prevTag -> $tag)", tag > prevTag)
            prevTag = tag
            if (tag == 0xA435) {
                assertEquals(2, buf.getShort(e + 2).toInt() and 0xFFFF)
                val count = buf.getInt(e + 4)
                val raw = if (count <= 4) tiff.copyOfRange(e + 8, e + 8 + count)
                else {
                    val off = buf.getInt(e + 8)
                    tiff.copyOfRange(off, off + count)
                }
                val end = raw.indexOf(0).let { if (it < 0) raw.size else it }
                return String(raw, 0, end, Charsets.UTF_8)
            }
        }
        return null
    }

    private fun jpegScanBytes(bytes: ByteArray): ByteArray {
        var pos = 2
        while (pos + 4 <= bytes.size && bytes[pos] == 0xFF.toByte()) {
            pos++
            while (pos < bytes.size && bytes[pos] == 0xFF.toByte()) pos++
            val marker = bytes[pos++].toInt() and 0xFF
            if (marker == 0xDA) return bytes.copyOfRange(pos - 2, bytes.size)
            if (marker == 0x01 || marker in 0xD0..0xD8) continue
            val segLen = ((bytes[pos].toInt() and 0xFF) shl 8) or (bytes[pos + 1].toInt() and 0xFF)
            pos += segLen
        }
        fail("No SOS marker found in JPEG")
        return ByteArray(0)
    }

    private fun pngImageChunks(bytes: ByteArray): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        var pos = 8
        while (pos + 12 <= bytes.size) {
            val len = java.nio.ByteBuffer.wrap(bytes, pos, 4).order(java.nio.ByteOrder.BIG_ENDIAN).int
            val type = String(bytes, pos + 4, 4, Charsets.US_ASCII)
            if (type == "IHDR" || type == "IDAT") out.write(bytes, pos + 8, len)
            if (type == "IEND") break
            pos += 12 + len
        }
        return out.toByteArray()
    }
}
