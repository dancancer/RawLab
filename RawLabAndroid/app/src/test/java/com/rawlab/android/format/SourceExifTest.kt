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
            val exif = SourceExif.readTags(file, "test")
            assertEquals("TestMake", exif.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals(SparseTiff.CAPTURE_TIME, exif.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL))
        } finally { file.delete() }
    }

    @Test fun readTagsOrNullTreatsAnUnreadableSourceAsNoMetadata() {
        val missing = java.io.File(System.getProperty("java.io.tmpdir"), "rawlab-missing-${System.nanoTime()}.pef")
        assertThrows(java.io.IOException::class.java) { SourceExif.readTags(missing, "test") }
        assertNull(SourceExif.readTagsOrNull(missing, "test"))
    }

    @Test fun tagsWithinTheFirst16MiBAreKeptButAReadNeverReaches32MiB() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-source-limit").toFile()
        try {
            // 约定的是可观察的行为，不是内部常量：前 16 MiB 内的标签直接由 ExifInterface 读出且不触发原生回退；
            // 32 MiB 处的 IFD 不会进入 ExifInterface 的 Java 堆缓冲，但 readTags 会经原生寻址补齐拍摄标签（#925）。
            val near = java.io.File(dir, "near.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = (16L shl 20) - 4096, nextIfdOffset = 0) }
            val far = java.io.File(dir, "far.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 32L shl 20, nextIfdOffset = 0) }
            val kept = SourceExif.readTags(near, "test") { error("non-truncated read must not invoke native fallback") }
            assertFalse(kept.truncated)
            assertEquals("TestMake", kept.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals(SparseTiff.CAPTURE_TIME, kept.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL))
            assertNull(SourceExif.read(far, "test") { it.getAttribute(ExifInterface.TAG_MAKE) })
            val cut = SourceExif.readTags(far, "test")
            assertTrue(cut.truncated)
            assertEquals("TestMake", cut.getAttribute(ExifInterface.TAG_MAKE))
            assertEquals(SparseTiff.CAPTURE_TIME, cut.getAttribute(ExifInterface.TAG_DATETIME_ORIGINAL))
            assertEquals(5.6, cut.getAttributeDouble(ExifInterface.TAG_F_NUMBER, 0.0), 1e-9)
            assertEquals(1.0 / 250, cut.getAttributeDouble(ExifInterface.TAG_EXPOSURE_TIME, 0.0), 1e-9)
            assertEquals(100, cut.getAttributeInt(ExifInterface.TAG_PHOTOGRAPHIC_SENSITIVITY, 0))
            val degraded = SourceExif.readTags(far, "test") { throw OutOfMemoryError("injected") }
            assertTrue(degraded.truncated)
            assertNull(degraded.getAttribute(ExifInterface.TAG_MAKE))
        } finally { dir.deleteRecursively() }
    }

    @Test fun oversizedReadsTakeTurnsWhileSmallOnesDoNotWait() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-source-queue").toFile()
        val seconds = java.util.concurrent.TimeUnit.SECONDS
        try {
            val first = java.io.File(dir, "first.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val second = java.io.File(dir, "second.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val small = java.io.File(dir, "small.tif").also { SparseTiff.write(it, length = 4096, ifd0Offset = 8, nextIfdOffset = 0) }
            val firstInside = java.util.concurrent.CountDownLatch(1)
            val releaseFirst = java.util.concurrent.CountDownLatch(1)
            val secondStarted = java.util.concurrent.CountDownLatch(1)
            val secondInside = java.util.concurrent.atomic.AtomicBoolean(false)
            val failures = java.util.concurrent.ConcurrentLinkedQueue<Throwable>()
            fun worker(body: () -> Unit) = Thread { try { body() } catch (error: Throwable) { failures += error } }.apply { start() }
            val a = worker { SourceExif.read(first, "test") { firstInside.countDown(); releaseFirst.await(30, seconds) } }
            assertTrue(firstInside.await(30, seconds))
            val b = worker { secondStarted.countDown(); SourceExif.read(second, "test") { secondInside.set(true) } }
            assertTrue(secondStarted.await(30, seconds))
            // 小文件不排队：第一个大文件还没读完，小文件照样读完。
            assertEquals("TestMake", SourceExif.read(small, "test") { it.getAttribute(ExifInterface.TAG_MAKE) })
            // 第二个大文件要等第一个读完；截断读取在 JVM 上十几毫秒，1 秒内没进回调说明它在排队。
            b.join(1000)
            assertFalse("second oversized read ran while the first was still open", secondInside.get())
            releaseFirst.countDown()
            a.join(30_000); b.join(30_000)
            assertTrue(failures.toString(), failures.isEmpty())
            assertTrue(secondInside.get())
        } finally {
            dir.deleteRecursively()
        }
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
