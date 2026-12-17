package com.rawlab.android.format

import androidx.exifinterface.media.ExifInterface
import org.junit.Assert.*
import org.junit.Test

class SourceExifTest {
    @Test fun nextIfdBeyondTheHeapExhaustsADirectReadButNotTheBoundedOne() {
        val file = java.io.File.createTempFile("rawlab-source-exif", ".tif")
        try {
            SparseTiff.writeWithNextIfdBeyondHeap(file)
            // 夹具本身要能复现 #923：直接整读会耗尽堆。下面各调用点的测试靠它区分新旧读法。
            assertThrows(OutOfMemoryError::class.java) { ExifInterface(file) }
            val exif = SourceExif.open(file, "test")
            assertEquals("TestMake", exif.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals(SparseTiff.CAPTURE_TIME, exif.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL))
        } finally { file.delete() }
    }

    @Test fun openOrNullTreatsAnUnreadableSourceAsNoMetadata() {
        val missing = java.io.File(System.getProperty("java.io.tmpdir"), "rawlab-missing-${System.nanoTime()}.pef")
        assertThrows(java.io.IOException::class.java) { SourceExif.open(missing, "test") }
        assertNull(SourceExif.openOrNull(missing, "test"))
    }

    @Test fun readLimitIsAnEighthOfTheHeapWithAFloor() {
        assertEquals(32L shl 20, SourceExif.readLimit(256L shl 20))
        assertEquals(64L shl 20, SourceExif.readLimit(512L shl 20))
        assertEquals(16L shl 20, SourceExif.readLimit(64L shl 20))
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
}
