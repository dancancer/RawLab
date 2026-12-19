package com.rawlab.android.raster

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.Base64
import com.rawlab.android.batch.BatchJob
import com.rawlab.android.batch.journal.BatchJournal
import com.rawlab.android.batch.BatchSourceSnapshot
import com.rawlab.android.batch.BatchTarget
import com.rawlab.android.diagnostics.DiagnosticRedactor
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoFiles
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.PhotoIdentity

class RasterInputTest {
    @Test
    fun mediumFormatDimensionsAreAcceptedWithinThePixelBudget() {
        for ((width, height) in listOf(10000 to 10000, 11808 to 8754, 11904 to 8842, 16000 to 8000)) {
            assertTrue("PNG $width x $height", RasterContainerValidator.inspect(pngHeader(width, height, 8, 2, true)).isValid)
            assertTrue("JPEG $width x $height", RasterContainerValidator.inspect(jpegDimensions(width, height)).isValid)
        }
        for ((width, height) in listOf(16001 to 8000, 65535 to 65535)) {
            assertFalse(RasterContainerValidator.inspect(pngHeader(width, height, 8, 2, true)).isValid)
            assertFalse(RasterContainerValidator.inspect(jpegDimensions(width, height)).isValid)
        }
    }

    private fun jpegDimensions(width: Int, height: Int): ByteArray {
        val bytes = Base64.getDecoder().decode(PROGRESSIVE_JPEG_BASE64)
        val sof = (0 until bytes.size - 9).first { bytes[it] == 0xFF.toByte() && bytes[it + 1] == 0xC2.toByte() }
        bytes[sof + 5] = (height ushr 8).toByte(); bytes[sof + 6] = height.toByte()
        bytes[sof + 7] = (width ushr 8).toByte(); bytes[sof + 8] = width.toByte()
        return bytes
    }

    @Test
    fun photoFilesAcceptsRawAndValidatedRasterContainers() {
        assertEquals(PhotoInputKind.RAW, PhotoFiles.kind("capture.ARW", "image/x-sony-arw"))
        assertEquals(PhotoInputKind.RASTER, PhotoFiles.kind("capture.jpg", "image/jpeg"))
        assertEquals(PhotoInputKind.RASTER, PhotoFiles.kind("capture.PNG", "image/png"))
        assertEquals(PhotoInputKind.RASTER, PhotoFiles.kind("capture.tif", "image/tiff"))
        assertEquals(PhotoInputKind.RASTER, PhotoFiles.kind("capture.TIFF", "image/x-tiff"))
        assertEquals(PhotoInputKind.RASTER, PhotoFiles.kind("capture.HIF", "image/heif"))
        assertEquals(PhotoInputKind.RASTER, PhotoFiles.kind("capture.hif", null))
        assertTrue(PhotoFiles.acceptsForAlbum("000122090009.tif", "image/tiff"))
        assertTrue(PhotoFiles.acceptsForAlbum("DSC00001.HIF", "image/heif"))
        assertTrue(HDRSourceInfo.mayContainGainMap("DSC00001.HIF", null))
        assertEquals("hif", DiagnosticRedactor.cleanContext(mapOf("extension" to ".HIF"))["extension"])
        assertEquals(ExportFormat.TIFF, PhotoFiles.exportFormatFor("out.bin", "image/x-tiff"))
    }

    @Test
    fun photoFilesRejectsExplicitRawRasterConflicts() {
        assertEquals(null, PhotoFiles.kind("capture.arw", "image/jpeg"))
        assertEquals(null, PhotoFiles.kind("capture.jpg", "image/x-sony-arw"))
        assertEquals(PhotoInputKind.RAW, PhotoFiles.kind("capture.bin", "image/x-sony-arw"))
        assertEquals(PhotoInputKind.RASTER, PhotoFiles.kind("capture.bin", "image/png"))
    }

    @Test
    fun photoFilesAcceptsOemRawMimesAlbumConflictsAndHeaderSniffing() {
        assertEquals(PhotoInputKind.RAW, PhotoFiles.kind("photo.bin", "image/dng"))
        assertEquals(PhotoInputKind.RAW, PhotoFiles.kind("photo.bin", "image/x-panasonic-raw"))
        assertEquals(PhotoInputKind.RAW, PhotoFiles.kind("photo.bin", "image/x-pentax-raw"))
        assertEquals(PhotoInputKind.RAW, PhotoFiles.kind("photo.bin", "image/x-dcraw"))

        assertTrue(PhotoFiles.acceptsForAlbum("IMGP0236.DNG", "image/jpeg"))
        assertTrue(PhotoFiles.acceptsForAlbum("IMGP8550.PEF", "image/jpeg"))
        assertTrue(PhotoFiles.acceptsForAlbum("P1000951.RW2", "image/jpeg"))

        val tiffLe = byteArrayOf(73, 73, 42, 0, 8, 0, 0, 0, 0, 0)
        assertEquals(null, PhotoFiles.sniffNonTiffPrefixKind(tiffLe))

        val rw2Magic = byteArrayOf(73, 73, 85, 0, 1, 2, 3, 4)
        assertEquals(PhotoInputKind.RAW, PhotoFiles.sniffNonTiffPrefixKind(rw2Magic))

        val dngHeader = byteArrayOf(
            73, 73, 42, 0, 8, 0, 0, 0,
            1, 0,
            0x12, 0xC6.toByte(), 1, 0,
            4, 0, 0, 0,
            1, 4, 0, 0,
            0, 0, 0, 0,
        )
        assertEquals(null, PhotoFiles.sniffNonTiffPrefixKind(dngHeader))

        val overflowBigTiff = byteArrayOf(
            73, 73, 43, 0,
            8, 0, 0, 0,
            0xFB.toByte(), 0xFF.toByte(), 0xFF.toByte(), 0xFF.toByte(),
            0xFF.toByte(), 0xFF.toByte(), 0xFF.toByte(), 0x7F.toByte(),
        )

        val root = java.nio.file.Files.createTempDirectory("rawlab-inline-tiff").toFile()
        try {
            val tiffFile = java.io.File(root, "plain.bin").apply { writeBytes(tiffLe) }
            val dngFile = java.io.File(root, "inline.bin").apply { writeBytes(dngHeader) }
            val overflowFile = java.io.File(root, "overflow.bin").apply { writeBytes(overflowBigTiff) }

            assertTrue(PhotoFiles.hasDngVersionTag(dngFile))
            assertFalse(PhotoFiles.hasDngVersionTag(tiffFile))
            assertFalse(PhotoFiles.hasDngVersionTag(overflowFile))

            assertEquals(PhotoInputKind.RAW, PhotoFiles.classifyFile(tiffFile, "IMGP0236.DNG", "image/jpeg"))
            assertEquals(PhotoInputKind.RAW, PhotoFiles.classifyFile(tiffFile, "IMGP8550.PEF", "image/jpeg"))
            assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(tiffFile, "scan.tiff", "image/tiff"))
            assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(tiffFile, "10001234", "image/x-tiff"))
            assertEquals(null, PhotoFiles.classifyFile(tiffFile, "10001234", "application/octet-stream"))
            assertEquals(PhotoInputKind.RAW, PhotoFiles.classifyFile(dngFile, "10001234", "application/octet-stream"))
            assertEquals(PhotoInputKind.RAW, PhotoFiles.classifyFile(dngFile, "scan.tiff", "image/tiff"))
        } finally {
            root.deleteRecursively()
        }

        val jpegMagic = byteArrayOf(-1, -40, -1, -32, 0, 16)
        assertEquals(PhotoInputKind.RASTER, PhotoFiles.sniffNonTiffPrefixKind(jpegMagic))
    }

    @Test
    fun rasterSettingsDropCameraOnlyStateWithoutChangingStoredEdits() {
        val stored = EditSettings(customWb = true, temperature = 4200f, tint = 18f,
            exposureMode = 0, lens = LensSettings(distortion = true, tca = true),
            denoise = DenoiseSettings(enabled = true), recipeID = "recipe")
        val effective = stored.effectiveFor(PhotoInputKind.RASTER)
        assertEquals(2, effective.exposureMode)
        assertFalse(effective.customWb)
        assertEquals(6500f, effective.temperature)
        assertEquals(0f, effective.tint)
        assertEquals(stored.lens, effective.lens)
        assertTrue(effective.denoise.enabled)
        assertEquals("recipe", effective.recipeID)
        assertTrue(stored.customWb)
        assertEquals(4200f, stored.temperature)
    }

    @Test
    fun mixedBatchPersistsKindsAndKeepsRawSourceSettings() {
        val root = java.nio.file.Files.createTempDirectory("rawlab-raster-batch").toFile()
        val stored = EditSettings(customWb = true, temperature = 4100f, tint = 15f,
            exposureMode = 0, lens = LensSettings(distortion = true))
        val source = BatchSourceSnapshot(PhotoIdentity("source"), java.io.File(root, "source.arw"), stored,
            inputKind = PhotoInputKind.RAW)
        val raster = BatchTarget(PhotoIdentity("raster"), java.io.File(root, "target.png"), "target.png",
            inputKind = PhotoInputKind.RASTER)
        val job = BatchJob(source, listOf(raster), id = "mixed")
        val journal = BatchJournal(root)
        journal.save(job)
        val restored = checkNotNull(journal.load("mixed"))
        assertEquals(PhotoInputKind.RASTER, restored.rows.single().target.inputKind)
        assertEquals(stored, restored.source.settings)
        assertEquals(stored.lens, restored.rows.single().target.inputKind.let { stored.effectiveFor(it).lens })
        root.deleteRecursively()
    }

    @Test
    fun rasterContainerValidationAcceptsEightAndSixteenBitRgbPng() {
        assertTrue(RasterContainerValidator.inspect(pngHeader(2, 2, 8, 2, true)).isValid)
        assertTrue(RasterContainerValidator.inspect(pngHeader(2, 2, 8, 6, true)).isValid)
        assertFalse(RasterContainerValidator.inspect(pngHeader(2, 2, 8, 6, false)).isValid)
        assertTrue(RasterContainerValidator.inspect(pngHeader(2, 2, 16, 2, true)).isValid)
        assertTrue(RasterContainerValidator.inspect(pngHeader(2, 2, 16, 6, true)).isValid)
        assertFalse(RasterContainerValidator.inspect(pngHeader(2, 2, 16, 2, false)).isValid)
        assertFalse(RasterContainerValidator.inspect(pngHeader(2, 2, 16, 0, true)).isValid)
    }

    @Test
    fun rasterContainerValidationAcceptsLegacyPngGammaAndChrmChunks() {
        assertTrue(RasterContainerValidator.inspect(pngWithChunk("gAMA", ByteArray(4))).isValid)
        assertTrue(RasterContainerValidator.inspect(pngWithChunk("cHRM", ByteArray(32))).isValid)
        assertFalse(RasterContainerValidator.inspect(pngWithChunk("cICP")).isValid)
        assertFalse(RasterContainerValidator.inspect(pngWithChunk("mDCv", ByteArray(24))).isValid)
        assertFalse(RasterContainerValidator.inspect(pngWithChunk("cLLi", ByteArray(8))).isValid)
        assertFalse(RasterContainerValidator.inspect(pngWithChunk("cLLI", ByteArray(8))).isValid)
    }

    @Test
    fun pngColorMarkersRejectStandaloneNonSrgbAndHdrCicp() {
        assertTrue(RasterContainerValidator.inspect(pngWithChunk("cICP", byteArrayOf(1, 13, 0, 1))).isValid)
        for (payload in listOf(
            byteArrayOf(9, 16, 0, 1),
            byteArrayOf(9, 18, 0, 1),
            byteArrayOf(12, 13, 0, 1), // Display P3 cICP without iCCP
            byteArrayOf(1, 1, 0, 1),   // BT.709 cICP without iCCP
            byteArrayOf(1, 13, 1, 1),
            byteArrayOf(1, 13, 0),
        )) {
            assertFalse(RasterContainerValidator.inspect(pngWithChunk("cICP", payload)).isValid)
        }
    }

    @Test
    fun pngSrgbChunkRequiresOneValidRenderingIntent() {
        for (intent in 0..3) {
            assertTrue(RasterContainerValidator.inspect(pngWithChunk("sRGB", byteArrayOf(intent.toByte()))).isValid)
        }
        for (payload in listOf(byteArrayOf(), byteArrayOf(4), byteArrayOf(0, 0))) {
            assertFalse(RasterContainerValidator.inspect(pngWithChunk("sRGB", payload)).isValid)
        }
    }

    @Test
    fun pngEndMustBeEmptyWhileTrailingBytesAreIgnored() {
        val prefix = pngHeader(2, 2, 8, 2, false)
        val complete = pngHeader(2, 2, 8, 2, true)
        assertFalse(RasterContainerValidator.inspect(prefix + pngChunk("IEND", byteArrayOf(1))).isValid)
        assertTrue(RasterContainerValidator.inspect(complete + byteArrayOf(0)).isValid)
    }

    @Test
    fun rasterContainerValidationAcceptsRealProgressiveJpegWithMultipleScans() {
        val jpeg = Base64.getDecoder().decode(PROGRESSIVE_JPEG_BASE64)
        val result = RasterContainerValidator.inspect(jpeg)
        assertTrue("progressive JPEG should be valid: ${result.error}", result.isValid)
        assertEquals("JPEG", result.info?.format)
        assertEquals(2, result.info?.width)
        assertEquals(2, result.info?.height)
    }

    @Test
    fun rasterContainerValidationIgnoresTrailingBytesAfterJpegEoi() {
        val jpeg = Base64.getDecoder().decode(PROGRESSIVE_JPEG_BASE64)
        assertTrue(RasterContainerValidator.inspect(jpeg + jpeg).isValid)
    }

    @Test
    fun classifyFileAndFileDngDetectionHandleEofIfd0Past64KiB() {
        val root = java.nio.file.Files.createTempDirectory("rawlab-eof-ifd").toFile()
        try {
            val eofOffset = 140_000L
            for (littleEndian in listOf(true, false)) {
                val dngClassic = java.io.File(root, "classic-${if (littleEndian) "le" else "be"}.bin")
                writeSparseTiffWithIfd0(dngClassic, eofOffset, bigTiff = false, littleEndian = littleEndian, includeDngTag = true)
                assertTrue(PhotoFiles.hasDngVersionTag(dngClassic))
                assertEquals(PhotoInputKind.RAW, PhotoFiles.classifyFile(dngClassic, "10009876", "application/octet-stream"))
                assertEquals(PhotoInputKind.RAW, PhotoFiles.classifyFile(dngClassic, "disguised.tif", "image/tiff"))

                val tiffClassic = java.io.File(root, "scanner-${if (littleEndian) "le" else "be"}.tif")
                writeSparseTiffWithIfd0(tiffClassic, eofOffset, bigTiff = false, littleEndian = littleEndian, includeDngTag = false)
                assertFalse(PhotoFiles.hasDngVersionTag(tiffClassic))
                assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(tiffClassic, "000122090009.tif", "image/tiff"))
                assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(tiffClassic, "000122090009.tif", "application/octet-stream"))
                assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(tiffClassic, "10009876", "image/x-tiff"))
                assertEquals(null, PhotoFiles.classifyFile(tiffClassic, "10009876", "application/octet-stream"))
                assertEquals(PhotoInputKind.RAW, PhotoFiles.classifyFile(tiffClassic, "DSC00001.ARW", "image/tiff"))

                val dngBig = java.io.File(root, "bigtiff-${if (littleEndian) "le" else "be"}.bin")
                writeSparseTiffWithIfd0(dngBig, eofOffset, bigTiff = true, littleEndian = littleEndian, includeDngTag = true)
                assertTrue(PhotoFiles.hasDngVersionTag(dngBig))
                assertEquals(PhotoInputKind.RAW, PhotoFiles.classifyFile(dngBig, "10009876", "application/octet-stream"))
            }

            val msf1Heif = java.io.File(root, "shot.hif").apply {
                writeBytes(byteArrayOf(0, 0, 0, 20) + "ftypmsf1".toByteArray() + ByteArray(12))
            }
            assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(msf1Heif, "shot.hif", "application/octet-stream"))
            assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(msf1Heif, "10009999", "application/octet-stream"))

            val jpegNamedDng = java.io.File(root, "transcoded.DNG").apply {
                writeBytes(byteArrayOf(-1, -40, -1, -32, 0, 16, 'J'.code.toByte(), 'F'.code.toByte(), 'I'.code.toByte(), 'F'.code.toByte()))
            }
            assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(jpegNamedDng, "transcoded.DNG", "image/x-adobe-dng"))

            // Verify PhotoFiles delegates through NativeFileDetect when native bridge is active.
            var nativeFileCalls = 0
            var nativeBytesCalls = 0
            var nativeFdCalls = 0
            try {
                com.rawlab.android.format.NativeFileDetect.fileDetectorOverride = { _, _, _ ->
                    nativeFileCalls++
                    com.rawlab.android.format.NativeFileDetection(
                        com.rawlab.android.format.NativeFileDetect.KIND_RASTER,
                        com.rawlab.android.format.NativeFileDetect.CONTAINER_JPEG,
                    )
                }
                com.rawlab.android.format.NativeFileDetect.bytesDetectorOverride = { _, _, _ ->
                    nativeBytesCalls++
                    com.rawlab.android.format.NativeFileDetection(
                        com.rawlab.android.format.NativeFileDetect.KIND_RAW,
                        com.rawlab.android.format.NativeFileDetect.CONTAINER_X3F,
                    )
                }
                com.rawlab.android.format.NativeFileDetect.fdDetectorOverride = { _, _, _ ->
                    nativeFdCalls++
                    com.rawlab.android.format.NativeFileDetection(
                        com.rawlab.android.format.NativeFileDetect.KIND_RAW,
                        com.rawlab.android.format.NativeFileDetect.CONTAINER_DNG,
                    )
                }
                assertEquals(PhotoInputKind.RASTER, PhotoFiles.classifyFile(jpegNamedDng, "transcoded.DNG", null))
                assertEquals(1, nativeFileCalls)
                assertEquals(PhotoInputKind.RAW, PhotoFiles.sniffNonTiffPrefixKind("FOVb".toByteArray()))
                assertEquals(1, nativeBytesCalls)
                assertEquals(
                    PhotoInputKind.RAW,
                    com.rawlab.android.format.NativeFileDetect.detectFd(42, "10009876", null)?.toPhotoInputKind(),
                )
                assertEquals(1, nativeFdCalls)
            } finally {
                com.rawlab.android.format.NativeFileDetect.fileDetectorOverride = null
                com.rawlab.android.format.NativeFileDetect.bytesDetectorOverride = null
                com.rawlab.android.format.NativeFileDetect.fdDetectorOverride = null
            }
        } finally {
            root.deleteRecursively()
        }
    }

    private fun writeSparseTiffWithIfd0(
        file: java.io.File,
        ifdOffset: Long,
        bigTiff: Boolean,
        littleEndian: Boolean,
        includeDngTag: Boolean,
    ) {
        val order = if (littleEndian) java.nio.ByteOrder.LITTLE_ENDIAN else java.nio.ByteOrder.BIG_ENDIAN
        java.io.RandomAccessFile(file, "rw").use { raf ->
            val header = java.nio.ByteBuffer.allocate(if (bigTiff) 16 else 8).order(order)
            val byteOrderChar = (if (littleEndian) 'I' else 'M').code.toByte()
            header.put(byteOrderChar).put(byteOrderChar)
            if (bigTiff) {
                header.putShort(43).putShort(8).putShort(0).putLong(ifdOffset)
            } else {
                header.putShort(42).putInt(ifdOffset.toInt())
            }
            val tag = (if (includeDngTag) 0xC612 else 0x0100).toShort()
            val dir = java.nio.ByteBuffer.allocate(if (bigTiff) (8 + 20 + 8) else (2 + 12 + 4)).order(order)
            if (bigTiff) {
                dir.putLong(1L).putShort(tag).putShort(1).putLong(4L).put(byteArrayOf(1, 4, 0, 0, 0, 0, 0, 0)).putLong(0L)
            } else {
                dir.putShort(1).putShort(tag).putShort(1).putInt(4).put(byteArrayOf(1, 4, 0, 0)).putInt(0)
            }
            raf.setLength(ifdOffset + dir.capacity())
            raf.seek(0L)
            raf.write(header.array())
            raf.seek(ifdOffset)
            raf.write(dir.array())
        }
    }

    private fun pngHeader(width: Int, height: Int, depth: Int, colorType: Int, includeIend: Boolean): ByteArray {
        val signature = byteArrayOf(137.toByte(), 80, 78, 71, 13, 10, 26, 10)
        val chunk = ByteArray(25)
        chunk[3] = 13
        chunk[4] = 'I'.code.toByte(); chunk[5] = 'H'.code.toByte(); chunk[6] = 'D'.code.toByte(); chunk[7] = 'R'.code.toByte()
        chunk[8] = (width ushr 24).toByte(); chunk[9] = (width ushr 16).toByte(); chunk[10] = (width ushr 8).toByte(); chunk[11] = width.toByte()
        chunk[12] = (height ushr 24).toByte(); chunk[13] = (height ushr 16).toByte(); chunk[14] = (height ushr 8).toByte(); chunk[15] = height.toByte()
        chunk[16] = depth.toByte(); chunk[17] = colorType.toByte()
        val iend = byteArrayOf(0, 0, 0, 0, 'I'.code.toByte(), 'E'.code.toByte(), 'N'.code.toByte(), 'D'.code.toByte(), 0, 0, 0, 0)
        return signature + chunk + if (includeIend) iend else ByteArray(0)
    }

    private fun pngWithChunk(type: String, data: ByteArray = byteArrayOf()): ByteArray =
        pngHeader(2, 2, 8, 2, false) + pngChunk(type, data) + pngChunk("IEND", byteArrayOf())

    private fun pngChunk(type: String, data: ByteArray): ByteArray =
        byteArrayOf((data.size ushr 24).toByte(), (data.size ushr 16).toByte(),
            (data.size ushr 8).toByte(), data.size.toByte()) + type.toByteArray(Charsets.US_ASCII) + data + ByteArray(4)

    private companion object {
        // Generated by libjpeg cjpeg -progressive from a 2x2 RGB PPM fixture.
        const val PROGRESSIVE_JPEG_BASE64 = "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgMCAgMDAwMEAwMEBQgFBQQEBQoHBwYIDAoMDAsKCwsNDhIQDQ4RDgsLEBYQERMU" +
            "FRUVDA8XGBYUGBIUFRT/2wBDAQMEBAUEBQkFBQkUDQsNFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQU" +
            "FBQUFBQUFBT/wgARCAACAAIDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAf/xAAUAQEAAAAAAAAAAAAAAAAAAAAG/9oA" +
            "DAMBAAIQAxAAAAG6gcA//8QAFhABAQEAAAAAAAAAAAAAAAAABAYD/9oACAEBAAEFApsBtJ7/xAAZEQABBQAAAAAAAAAAAAAAAAAA" +
            "AQIEM3H/2gAIAQMBAT8Bk3v1T//EABkRAAEFAAAAAAAAAAAAAAAAAAABAgMzcf/aAAgBAgEBPwGe1+qf/8QAGxAAAgIDAQAAAAAA" +
            "AAAAAAAAAQIDBAAFESL/2gAIAQEABj8C1bNXiZmqxEkoOnyM/8QAFhABAQEAAAAAAAAAAAAAAAAAAREA/9oACAEBAAE/IUb8PI2V" +
            "m//aAAwDAQACAAMAAAAQ9//EABcRAAMBAAAAAAAAAAAAAAAAAAABUfD/2gAIAQMBAT8Q1qz/xAAXEQADAQAAAAAAAAAAAAAAAAAA" +
            "AVHw/9oACAECAQE/ENis/8QAFxABAQEBAAAAAAAAAAAAAAAAAREAMf/aAAgBAQABPxBLxVstClVVXt3/2Q=="
    }
}
