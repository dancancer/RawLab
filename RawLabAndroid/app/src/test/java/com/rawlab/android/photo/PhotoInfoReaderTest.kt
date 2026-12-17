package com.rawlab.android.photo

import com.rawlab.android.format.SparseTiff
import org.junit.Assert.assertEquals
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

    @Test fun unreadableSourceShowsOnlyTheFileName() {
        val missing = File(System.getProperty("java.io.tmpdir"), "rawlab-missing-${System.nanoTime()}.pef")
        assertEquals(PhotoInfo(fileName = "shown.pef"), PhotoInfoReader.read(missing, "shown.pef"))
        assertEquals(PhotoInfo(fileName = missing.name), PhotoInfoReader.read(missing, ""))
    }
}
