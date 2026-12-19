package com.rawlab.android.batch.ui

import androidx.exifinterface.media.ExifInterface
import com.rawlab.android.format.SourceExif
import com.rawlab.android.format.SparseTiff
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.withTimeoutOrNull
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

class BatchThumbnailSourceTest {
    // JVM 上造不出 Bitmap，这里用读到的相机品牌代替缩略图，验证大 RAW 能读、转换在读取入口里执行。
    @Test fun largeRawWhoseLaterIfdLiesBeyondTheHeapIsStillReadForItsThumbnail() = runBlocking {
        val file = File.createTempFile("rawlab-batch-thumbnail", ".pef")
        try {
            SparseTiff.writeWithNextIfdBeyondHeap(file)
            assertEquals("TestMake", readSourceThumbnail(file) { it.getAttribute(ExifInterface.TAG_MAKE) })
        } finally { file.delete() }
    }

    @Test fun unreadableSourceHasNoThumbnail() = runBlocking {
        assertNull(readSourceThumbnail(File(System.getProperty("java.io.tmpdir"), "rawlab-missing-${System.nanoTime()}.pef")) { "converted" })
    }

    @Test fun cancelledQueuedThumbnailAbortsWithoutConvertingOrLeakingPermit() = runBlocking {
        val dir = java.nio.file.Files.createTempDirectory("rawlab-batch-thumb-cancel").toFile()
        val seconds = TimeUnit.SECONDS
        val firstInside = CountDownLatch(1)
        val releaseFirst = CountDownLatch(1)
        val queuedEntered = CountDownLatch(1)
        val queuedConverted = AtomicBoolean(false)
        val holderFailure = AtomicReference<Throwable?>(null)
        var holder: Thread? = null
        var queuedJob: Job? = null
        try {
            val first = File(dir, "first.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val second = File(dir, "second.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
            val third = File(dir, "third.tif").also { SparseTiff.write(it, length = 80L shl 20, ifd0Offset = 8, nextIfdOffset = 64L shl 20) }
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

            val ioThread = AtomicReference<Thread?>(null)
            queuedJob = launch(Dispatchers.IO) {
                ioThread.set(Thread.currentThread())
                queuedEntered.countDown()
                readSourceThumbnail(second) {
                    queuedConverted.set(true)
                    it.getAttribute(ExifInterface.TAG_MAKE)
                }
            }
            assertTrue(queuedEntered.await(30, seconds))
            val deadline = System.nanoTime() + seconds.toNanos(5)
            while (ioThread.get()?.state != Thread.State.WAITING && System.nanoTime() < deadline) {
                Thread.sleep(5)
            }
            assertEquals("expected queued thumbnail IO thread to wait on permit", Thread.State.WAITING, ioThread.get()?.state)

            // 模拟列表项划出屏幕：取消排队中的协程后，应立即退出且不执行 convert。
            queuedJob.cancel()
            withTimeout(5_000) { queuedJob.join() }
            assertTrue(queuedJob.isCancelled)
            assertFalse("cancelled queued thumbnail must not run convert", queuedConverted.get())

            releaseFirst.countDown()
            holder.join(30_000)
            assertFalse(holder.isAlive)
            assertNull(holderFailure.get()?.toString(), holderFailure.get())

            assertEquals("TestMake", withTimeout(10_000) {
                readSourceThumbnail(third) { it.getAttribute(ExifInterface.TAG_MAKE) }
            })
        } finally {
            queuedJob?.cancel()
            releaseFirst.countDown()
            holder?.join(30_000)
            queuedJob?.let { withTimeoutOrNull(5_000) { it.join() } }
            dir.deleteRecursively()
        }
    }
}
