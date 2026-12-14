package com.rawlab.android.format

import org.junit.Assert.*
import org.junit.Test
import java.util.Locale

class ExportMetadataTest {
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
