package com.rawlab.android.photo

import androidx.exifinterface.media.ExifInterface
import com.rawlab.android.format.SourceExif
import com.rawlab.android.format.SparseTiff
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File

class PhotoInfoReaderTest {
    @Test fun largeRawWhoseLaterIfdLiesBeyondTheHeapStillShowsItsCaptureInfo() {
        val file = File.createTempFile("rawlab-photo-info", ".pef")
        try {
            SparseTiff.writeWithNextIfdBeyondHeap(file)
            val info = PhotoInfoReader.read(file, "large.pef")
            assertEquals("large.pef", info.fileName)
            assertEquals("TestMake Test Model", info.camera)
            assertEquals("${SparseTiff.CAPTURE_TIME} ${SparseTiff.CAPTURE_OFFSET}", info.captureTime)
            assertEquals("1/250", info.shutter)
            assertEquals("5.6", info.aperture)
            assertEquals("100", info.iso)
        } finally { file.delete() }
    }

    @Test fun truncatedReadShowsSizeAndOrientationAsMissingInsteadOfThePreviews() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-photo-info-dng").toFile()
        try {
            val whole = File(dir, "whole.dng").also { SparseTiff.writeDngLayout(it, length = 64L shl 10, mainImageIfdOffset = 32L shl 10) }
            val cut = File(dir, "cut.dng").also { SparseTiff.writeDngLayout(it, length = 80L shl 20, mainImageIfdOffset = 64L shl 20) }
            // 整读时尺寸是 SubIFD 里主图的。
            val full = PhotoInfoReader.read(whole)
            assertEquals(6000, full.originalWidth)
            assertEquals(4000, full.originalHeight)
            assertNull(full.orientationCorrection)
            // 夹具要能复现问题：主图在读取上限之后，截断读取拿到的是 IFD0 小预览图的尺寸和方向。
            val raw = SourceExif.readTags(cut, "test")
            assertTrue(raw.truncated)
            assertEquals(256, raw.getAttributeInt(ExifInterface.TAG_IMAGE_WIDTH, 0))
            assertEquals(6, raw.getAttributeInt(ExifInterface.TAG_ORIENTATION, 0))
            // 照片信息不显示这些值；读到的相机照常显示。
            val truncated = PhotoInfoReader.read(cut)
            assertEquals("TestMake Test Model", truncated.camera)
            assertNull(truncated.originalWidth)
            assertNull(truncated.originalHeight)
            assertNull(truncated.orientationCorrection)
        } finally { dir.deleteRecursively() }
    }

    @Test fun unreadableSourceShowsOnlyTheFileName() {
        val missing = File(System.getProperty("java.io.tmpdir"), "rawlab-missing-${System.nanoTime()}.pef")
        assertEquals(PhotoInfo(fileName = "shown.pef"), PhotoInfoReader.read(missing, "shown.pef"))
        assertEquals(PhotoInfo(fileName = missing.name), PhotoInfoReader.read(missing, ""))
    }
}
