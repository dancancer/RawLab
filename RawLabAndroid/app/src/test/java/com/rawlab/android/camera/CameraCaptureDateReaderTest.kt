package com.rawlab.android.camera

import com.rawlab.android.format.SourceExif
import com.rawlab.android.format.SparseTiff
import kotlinx.coroutines.CancellationException
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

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

    @Test fun cancelledQueuedCaptureDatePropagatesCancellationInsteadOfReturningNull() {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-capture-date-cancel").toFile()
        val seconds = TimeUnit.SECONDS
        val firstInside = CountDownLatch(1)
        val releaseFirst = CountDownLatch(1)
        var holder: Thread? = null
        var queued: Thread? = null
        try {
            val first = File(dir, "first.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val second = File(dir, "second.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            holder = Thread {
                SourceExif.read(first, "test") {
                    firstInside.countDown()
                    releaseFirst.await(30, seconds)
                }
            }.apply { start() }
            assertTrue(firstInside.await(30, seconds))

            val started = CountDownLatch(1)
            val failure = AtomicReference<Throwable?>(null)
            queued = Thread {
                started.countDown()
                try {
                    CameraCaptureDateReader.read(second)
                } catch (error: Throwable) {
                    failure.set(error)
                } finally {
                    Thread.interrupted()
                }
            }.apply { start() }
            assertTrue(started.await(30, seconds))
            val deadline = System.nanoTime() + seconds.toNanos(5)
            while (queued.state != Thread.State.WAITING && System.nanoTime() < deadline) {
                Thread.sleep(5)
            }
            assertEquals(Thread.State.WAITING, queued.state)

            queued.interrupt()
            queued.join(5_000)
            assertFalse(queued.isAlive)
            assertTrue("expected CancellationException, got ${failure.get()}", failure.get() is CancellationException)
        } finally {
            releaseFirst.countDown()
            queued?.interrupt()
            holder?.join(30_000)
            queued?.join(30_000)
            dir.deleteRecursively()
        }
    }
}
