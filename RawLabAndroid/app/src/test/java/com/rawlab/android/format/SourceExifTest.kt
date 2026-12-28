package com.rawlab.android.format

import androidx.exifinterface.media.ExifInterface
import kotlinx.coroutines.CancellationException
import org.junit.Assert.*
import org.junit.Test
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

class SourceExifTest {
    @Test fun nextIfdBeyondTheHeapExhaustsADirectReadButNotTheBoundedOne() {
        val file = java.io.File.createTempFile("rawlab-source-exif", ".tif")
        try {
            SparseTiff.writeWithNextIfdBeyondHeap(file)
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

    // JVM 上 ExifInterface 一律读不了 HEIF，和 Android 遇到 10 位、4:2:2 HEIF 时一样拿不到任何标签。
    @Test fun heifThatTheSystemCannotReadKeepsItsCaptureData() {
        val chart = java.io.File("../../lutools/tests/fixtures/heif/chart-422-10bit.heic")
        assertNull(ExifInterface(chart).getAttribute(ExifInterface.TAG_MAKE))
        val large = java.io.File.createTempFile("rawlab-large", ".heic")
        try {
            java.io.RandomAccessFile(large, "rw").use { it.write(chart.readBytes()); it.setLength(20L shl 20) }
            for (file in listOf(chart, large)) {
                val tags = SourceExif.readTags(file, "test") { error("the container has every tag") }
                assertFalse(tags.truncated)
                assertEquals("RawLab", tags.getAttribute(ExifInterface.TAG_MAKE))
                assertEquals("Chart", tags.getAttribute(ExifInterface.TAG_MODEL))
                assertEquals("2026:01:02 03:04:05", tags.getAttribute(ExifInterface.TAG_DATETIME))
                assertEquals(270, tags.rotationDegrees)
            }
            val lens = com.rawlab.android.engine.DisplayLensMetadata.read(chart)
            assertEquals("Chart" to 8, lens.cameraModel to lens.sourceOrientation)
        } finally { large.delete() }
    }

    @Test fun oversizedReadsTakeTurnsWhileSmallOnesDoNotWait() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-source-queue").toFile()
        val seconds = TimeUnit.SECONDS
        val releaseFirst = CountDownLatch(1)
        var a: Thread? = null
        var b: Thread? = null
        try {
            val first = java.io.File(dir, "first.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val second = java.io.File(dir, "second.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val small = java.io.File(dir, "small.tif").also { SparseTiff.write(it, length = 4096, ifd0Offset = 8, nextIfdOffset = 0) }
            val firstInside = CountDownLatch(1)
            val secondStarted = CountDownLatch(1)
            val secondInside = AtomicBoolean(false)
            val failures = java.util.concurrent.ConcurrentLinkedQueue<Throwable>()
            fun worker(body: () -> Unit) = Thread { try { body() } catch (error: Throwable) { failures += error } }.apply { start() }
            a = worker { SourceExif.read(first, "test") { firstInside.countDown(); releaseFirst.await(30, seconds) } }
            assertTrue(firstInside.await(30, seconds))
            b = worker { secondStarted.countDown(); SourceExif.read(second, "test") { secondInside.set(true) } }
            assertTrue(secondStarted.await(30, seconds))
            assertEquals("TestMake", SourceExif.read(small, "test") { it.getAttribute(ExifInterface.TAG_MAKE) })
            b.join(1000)
            assertFalse("second oversized read ran while the first was still open", secondInside.get())
            releaseFirst.countDown()
            a.join(30_000)
            b.join(30_000)
            assertFalse("first worker did not finish", a.isAlive)
            assertFalse("second worker did not finish", b.isAlive)
            assertTrue(failures.toString(), failures.isEmpty())
            assertTrue(secondInside.get())
        } finally {
            releaseFirst.countDown()
            a?.join(30_000)
            b?.join(30_000)
            dir.deleteRecursively()
        }
    }

    @Test fun queuedOversizedReadAbortsOnCancellationWithoutRunningBlockOrLeakingPermit() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-source-cancel").toFile()
        val seconds = TimeUnit.SECONDS
        val releaseFirst = CountDownLatch(1)
        val releaseVerify = CountDownLatch(1)
        var holder: Thread? = null
        var queuedRead: Thread? = null
        var queuedTags: Thread? = null
        var verifyHolder: Thread? = null
        var verifyQueued: Thread? = null
        try {
            val first = java.io.File(dir, "first.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val second = java.io.File(dir, "second.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val third = java.io.File(dir, "third.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val firstInside = CountDownLatch(1)
            val holderFailure = AtomicReference<Throwable?>(null)
            holder = Thread {
                try {
                    SourceExif.read(first, "test") {
                        firstInside.countDown()
                        releaseFirst.await(30, seconds)
                    }
                } catch (error: Throwable) {
                    holderFailure.set(error)
                }
            }.apply { start() }
            assertTrue(firstInside.await(30, seconds))

            val readStarted = CountDownLatch(1)
            val readBlockRan = AtomicBoolean(false)
            val readFailure = AtomicReference<Throwable?>(null)
            val readInterruptPreserved = AtomicBoolean(false)
            queuedRead = Thread {
                readStarted.countDown()
                try {
                    SourceExif.read(second, "test") { readBlockRan.set(true) }
                } catch (error: Throwable) {
                    readFailure.set(error)
                    readInterruptPreserved.set(Thread.currentThread().isInterrupted)
                } finally {
                    Thread.interrupted()
                }
            }.apply { start() }
            assertTrue(readStarted.await(30, seconds))
            awaitWaiting(queuedRead)

            queuedRead.interrupt()
            queuedRead.join(5_000)
            assertFalse("queued oversized read did not abort promptly on interrupt", queuedRead.isAlive)
            assertTrue("expected CancellationException, got ${readFailure.get()}", readFailure.get() is CancellationException)
            assertTrue("interrupt status should be preserved", readInterruptPreserved.get())
            assertFalse("cancelled queued read must not execute block", readBlockRan.get())

            val tagsStarted = CountDownLatch(1)
            val tagsFailure = AtomicReference<Throwable?>(null)
            queuedTags = Thread {
                tagsStarted.countDown()
                try {
                    SourceExif.readTagsOrNull(second, "test")
                } catch (error: Throwable) {
                    tagsFailure.set(error)
                } finally {
                    Thread.interrupted()
                }
            }.apply { start() }
            assertTrue(tagsStarted.await(30, seconds))
            awaitWaiting(queuedTags)

            queuedTags.interrupt()
            queuedTags.join(5_000)
            assertFalse("queued readTagsOrNull did not abort promptly on interrupt", queuedTags.isAlive)
            assertTrue("expected CancellationException from readTagsOrNull, got ${tagsFailure.get()}", tagsFailure.get() is CancellationException)

            releaseFirst.countDown()
            holder.join(30_000)
            assertFalse(holder.isAlive)
            assertNull(holderFailure.get()?.toString(), holderFailure.get())

            val verifyInside = CountDownLatch(1)
            val verifyHolderFailure = AtomicReference<Throwable?>(null)
            verifyHolder = Thread {
                try {
                    SourceExif.read(first, "test") {
                        verifyInside.countDown()
                        releaseVerify.await(30, seconds)
                    }
                } catch (error: Throwable) {
                    verifyHolderFailure.set(error)
                }
            }.apply { start() }
            assertTrue("permit leaked after cancelled queued reads", verifyInside.await(10, seconds))

            val verifyQueuedStarted = CountDownLatch(1)
            val thirdMake = AtomicReference<String?>(null)
            val verifyQueuedFailure = AtomicReference<Throwable?>(null)
            verifyQueued = Thread {
                verifyQueuedStarted.countDown()
                try {
                    thirdMake.set(SourceExif.read(third, "test") { it.getAttribute(ExifInterface.TAG_MAKE) })
                } catch (error: Throwable) {
                    verifyQueuedFailure.set(error)
                }
            }.apply { start() }
            assertTrue(verifyQueuedStarted.await(10, seconds))
            awaitWaiting(verifyQueued)
            assertNull("permit must stay exclusive (count == 1) after cancellation", thirdMake.get())

            releaseVerify.countDown()
            verifyHolder.join(30_000)
            verifyQueued.join(30_000)
            assertFalse(verifyHolder.isAlive)
            assertFalse(verifyQueued.isAlive)
            assertNull(verifyHolderFailure.get()?.toString(), verifyHolderFailure.get())
            assertNull(verifyQueuedFailure.get()?.toString(), verifyQueuedFailure.get())
            assertEquals("TestMake", thirdMake.get())
        } finally {
            releaseFirst.countDown()
            releaseVerify.countDown()
            queuedRead?.interrupt()
            queuedTags?.interrupt()
            holder?.join(30_000)
            queuedRead?.join(30_000)
            queuedTags?.join(30_000)
            verifyHolder?.join(30_000)
            verifyQueued?.join(30_000)
            dir.deleteRecursively()
        }
    }

    private fun awaitWaiting(thread: Thread) {
        val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5)
        while (thread.state != Thread.State.WAITING && System.nanoTime() < deadline) {
            Thread.sleep(5)
        }
        assertEquals("expected thread to be queued in WAITING state", Thread.State.WAITING, thread.state)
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
