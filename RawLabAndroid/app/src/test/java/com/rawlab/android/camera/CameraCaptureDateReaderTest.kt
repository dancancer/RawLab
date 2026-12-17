package com.rawlab.android.camera

import com.rawlab.android.format.SparseTiff
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import java.io.File

class CameraCaptureDateReaderTest {
    @Test fun largeRawWhoseLaterIfdLiesBeyondTheHeapStillGivesItsCaptureDate() {
        val file = File.createTempFile("rawlab-capture-date", ".pef")
        try {
            SparseTiff.writeWithNextIfdBeyondHeap(file)
            val expected = checkNotNull(CameraCaptureDate.parse(SparseTiff.CAPTURE_TIME, SparseTiff.CAPTURE_OFFSET))
            assertEquals(expected, CameraCaptureDateReader.read(file))
        } finally { file.delete() }
    }

    @Test fun unreadableSourceHasNoCaptureDate() {
        assertNull(CameraCaptureDateReader.read(File(System.getProperty("java.io.tmpdir"), "rawlab-missing-${System.nanoTime()}.pef")))
    }
}
