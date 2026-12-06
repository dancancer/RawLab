package com.rawlab.android.camera

import com.rawlab.android.camera.protocol.SonyMobileSession
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.util.Collections
import java.util.concurrent.atomic.AtomicInteger

class CameraPreviewPipelineTest {
    @get:Rule
    val tempFolder = TemporaryFolder()

    @Test
    fun mobileRawAndJpegPairSharePreviewGroupKeyWhileDistinctShotsDoNot() {
        val owner = Any()
        val raw = SonyMobileSession.Asset(owner, 42, 1, "DSC04165.ARW", 44_000_000L, 1_700_000_001_000L)
        val jpg = SonyMobileSession.Asset(owner, 42, 2, "DSC04165.JPG", 22_000_000L, 1_700_000_001_000L)
        val nextShot = SonyMobileSession.Asset(owner, 43, 1, "DSC04166.ARW", 40_000_000L, 1_700_000_002_000L)

        assertNotEquals(raw.key(), jpg.key())
        assertEquals(raw.previewGroupKey(), jpg.previewGroupKey())
        assertNotEquals(raw.previewGroupKey(), nextShot.previewGroupKey())
    }

    @Test
    fun diskCachePersistsHitsAndEvictsOldestOverBudget() {
        val dir = tempFolder.newFolder("preview-disk-cache")
        val cache = CameraPreviewDiskCache(dir, maxBytes = 250L, maxEntryBytes = 200)
        val first = ByteArray(100) { 1 }
        val second = ByteArray(100) { 2 }
        val third = ByteArray(100) { 3 }

        cache.put("k1", first)
        Thread.sleep(15)
        cache.put("k2", second)
        Thread.sleep(15)
        // 触发 k1 命中以刷新其 LRU 时间戳，使 k2 成为最旧项。
        assertArrayEquals(first, cache.get("k1"))
        Thread.sleep(15)
        cache.put("k3", third)

        // 新建实例验证磁盘持久化与 LRU 淘汰结果。
        val reopened = CameraPreviewDiskCache(dir, maxBytes = 250L, maxEntryBytes = 200)
        assertArrayEquals(first, reopened.get("k1"))
        assertNull(reopened.get("k2"))
        assertArrayEquals(third, reopened.get("k3"))

        // 超过单条上限的字节不落盘。
        reopened.put("oversized", ByteArray(201) { 9 })
        assertNull(reopened.get("oversized"))
    }

    @Test
    fun schedulerPrioritizesLargeAndDispatchesThumbnailsLifo() = runBlocking {
        val scheduler = CameraPreviewScheduler(this, coroutineContext[kotlinx.coroutines.CoroutineDispatcher] ?: kotlinx.coroutines.Dispatchers.Default)
        val gate = CompletableDeferred<Unit>()
        val startedFirst = CompletableDeferred<Unit>()
        val order = Collections.synchronizedList(mutableListOf<String>())

        val first = async {
            scheduler.fetch("t1", highPriority = false) {
                order.add("t1")
                startedFirst.complete(Unit)
                gate.await()
                byteArrayOf(1)
            }
        }
        startedFirst.await()

        val second = async { scheduler.fetch("t2", highPriority = false) { order.add("t2"); byteArrayOf(2) } }
        val third = async { scheduler.fetch("t3", highPriority = false) { order.add("t3"); byteArrayOf(3) } }
        val large = async { scheduler.fetch("big", highPriority = true) { order.add("big"); byteArrayOf(9) } }
        // 确保排队全部入栈后再放行。
        delay(30)
        gate.complete(Unit)

        assertArrayEquals(byteArrayOf(1), first.await())
        assertArrayEquals(byteArrayOf(2), second.await())
        assertArrayEquals(byteArrayOf(3), third.await())
        assertArrayEquals(byteArrayOf(9), large.await())

        assertEquals(listOf("t1", "big", "t3", "t2"), order)
    }

    @Test
    fun schedulerCoalescesPairRequestsAndPrunesCancelledOffscreenItems() = runBlocking {
        val scheduler = CameraPreviewScheduler(this, kotlinx.coroutines.Dispatchers.Default)
        val gate = CompletableDeferred<Unit>()
        val startedFirst = CompletableDeferred<Unit>()
        val pairCalls = AtomicInteger(0)
        val cancelledCalls = AtomicInteger(0)

        val blocker = async {
            scheduler.fetch("blocker", highPriority = false) {
                startedFirst.complete(Unit)
                gate.await()
                byteArrayOf(0)
            }
        }
        startedFirst.await()

        val offscreenJob = launch {
            scheduler.fetch("offscreen", highPriority = false) {
                cancelledCalls.incrementAndGet()
                byteArrayOf(7)
            }
        }
        val pairRaw = async {
            scheduler.fetch("pair:42", highPriority = false) {
                pairCalls.incrementAndGet()
                byteArrayOf(42)
            }
        }
        val pairJpg = async {
            scheduler.fetch("pair:42", highPriority = false) {
                pairCalls.incrementAndGet()
                byteArrayOf(42)
            }
        }
        delay(30)
        offscreenJob.cancel()
        offscreenJob.join()
        gate.complete(Unit)

        blocker.await()
        assertArrayEquals(byteArrayOf(42), pairRaw.await())
        assertArrayEquals(byteArrayOf(42), pairJpg.await())
        assertEquals(1, pairCalls.get())
        assertEquals(0, cancelledCalls.get())
        assertTrue(offscreenJob.isCancelled)
    }

    @Test
    fun receiveCameraJobOverlapsSecondDownloadWithFirstPublishAndCleansAllPartSlots() {
        val jobsDir = tempFolder.newFolder("jobs")
        val tempDir = tempFolder.newFolder("partial")
        val mediaDir = tempFolder.newFolder("media")
        val secondDownloadStarted = java.util.concurrent.CountDownLatch(1)
        val firstWriteEntered = java.util.concurrent.CountDownLatch(1)
        val raw1 = byteArrayOf(0x49, 0x49, 0x2a, 0x00, 1, 2, 3, 4)
        val raw2 = byteArrayOf(0x49, 0x49, 0x2a, 0x00, 5, 6, 7, 8)
        val media = object : com.rawlab.android.photo.MediaPhotoAccess {
            private var seq = 0
            private val files = java.util.concurrent.ConcurrentHashMap<String, java.io.File>()
            private val rows = java.util.concurrent.ConcurrentHashMap<String, com.rawlab.android.photo.MediaPhoto>()
            override fun createPending(name: String, relativePath: String, mime: String, token: String): com.rawlab.android.photo.MediaPhoto {
                val id = ++seq
                val uri = "content://test/$id"
                val photo = com.rawlab.android.photo.MediaPhoto(uri, name, relativePath, pending = true)
                rows[uri] = photo
                files[uri] = java.io.File(mediaDir, "$id-$name")
                return photo
            }
            override fun write(uri: String, source: java.io.File) {
                if (uri == "content://test/1") {
                    firstWriteEntered.countDown()
                    // 撤掉流水线发布时，第 2 张不会在第 1 张 write 期间开始下载，此处必定超时失败。
                    assertTrue("Expected second download to overlap with first MediaStore write",
                        secondDownloadStarted.await(5, java.util.concurrent.TimeUnit.SECONDS))
                }
                source.copyTo(files.getValue(uri), overwrite = true)
            }
            override fun publish(uri: String): com.rawlab.android.photo.MediaPhoto {
                val published = rows.getValue(uri).copy(pending = false)
                rows[uri] = published
                return published
            }
            override fun inspect(uri: String) = rows[uri]
            override fun stat(uri: String): com.rawlab.android.photo.MediaPhotoStat? {
                val f = files[uri]?.takeIf { it.isFile } ?: return null
                return com.rawlab.android.photo.MediaPhotoStat(f.length(), f.lastModified())
            }
            override fun open(uri: String) = files.getValue(uri).inputStream()
            override fun deletePending(uri: String) { rows.remove(uri); files.remove(uri)?.delete() }
            override fun remember(uri: String, size: Long, digest: String) {}
            override fun cleanupOrphans(referenced: Set<String>) {}
        }
        val store = CameraImportStore(jobsDir, tempDir, media, { CameraCaptureDate(java.time.LocalDateTime.of(2026, 12, 1, 15, 0), null) })
        val p1 = CameraPhoto("1:1:DSC00001.ARW:${raw1.size}:1000", "DSC00001.ARW", raw1.size.toLong(), 1000L)
        val p2 = CameraPhoto("2:1:DSC00002.ARW:${raw2.size}:2000", "DSC00002.ARW", raw2.size.toLong(), 2000L)
        val job = store.create("BLE:a7c2", listOf(p1, p2), CameraImportDestination())

        fun sha256(bytes: ByteArray): String =
            java.security.MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

        val completed = receiveCameraJob(store, job, CameraTransferPermit(), { photo, out ->
            val payload = if (photo.key == p1.key) {
                raw1
            } else {
                assertTrue("Expected first publish write to be in flight",
                    firstWriteEntered.await(5, java.util.concurrent.TimeUnit.SECONDS))
                secondDownloadStarted.countDown()
                raw2
            }
            out.write(payload)
            sha256(payload)
        })

        assertEquals(CameraJobStatus.COMPLETE, completed.status)
        assertEquals(2, completed.savedCount)
        assertTrue("Expected all .part files cleaned up", tempDir.listFiles().orEmpty().isEmpty())

        // 模拟崩溃残留 slot 1 临时文件，验证 recover/load 均会清理。
        val orphanSlot = store.partial(job.id, 1)
        orphanSlot.writeBytes(raw1)
        assertTrue(orphanSlot.isFile)
        store.recover(job.id)
        assertTrue("Expected slot-1 .part removed on recover", !orphanSlot.exists())
    }

    @Test
    fun batchTransferProgressRemainsMonotonicAcrossSyncAndAsyncPublishBoundaries() {
        val p1 = CameraPhoto("mobile:s1:c1:f1", "DSC00001.ARW", 40_000_000L, 1_000L)
        val p2 = CameraPhoto("mobile:s1:c2:f2", "DSC00002.ARW", 40_000_000L, 2_000L)
        val p3 = CameraPhoto("mobile:s1:c3:f3", "DSC00003.ARW", 20_000_000L, 3_000L)
        val initialJob = CameraImportJob(
            id = "job-progress",
            cameraId = "cam",
            createdAt = 1L,
            destination = CameraImportDestination(),
            items = listOf(CameraImportItem(p1), CameraImportItem(p2), CameraImportItem(p3)),
        )

        // 1) 同步落盘边界：p1 下载完后立即保存，再开始 p2，总字节绝不重复累加，也不会回跳。
        var syncState = CameraImportState(transferring = true, job = initialJob, jobs = listOf(initialJob))
        val syncSamples = mutableListOf<Long>()
        fun recordSync() { syncSamples += syncState.transferredBytes(syncState.job!!) }

        syncState = syncState.withTransferProgress(p1.key, 16_000_000L); recordSync()
        syncState = syncState.withTransferProgress(p1.key, 40_000_000L); recordSync()
        val p1SavedJob = initialJob.copy(items = listOf(
            CameraImportItem(p1, saved = com.rawlab.android.photo.MediaPhoto("content://1", "DSC00001.ARW", "Pictures/RawLab/", pending = false)),
            CameraImportItem(p2),
            CameraImportItem(p3),
        ))
        syncState = syncState.withUpdatedJob(p1SavedJob); recordSync()
        syncState = syncState.withTransferProgress(p2.key, 0L); recordSync()
        syncState = syncState.withTransferProgress(p2.key, 5_000_000L); recordSync()

        assertEquals(listOf(16_000_000L, 40_000_000L, 40_000_000L, 40_000_000L, 45_000_000L), syncSamples)

        // 2) 异步落盘流水线边界：p1 还在后台 publish 时 p2 已开始从 0 下载，总进度保持单调不回跳。
        var asyncState = CameraImportState(transferring = true, job = initialJob, jobs = listOf(initialJob))
        val asyncSamples = mutableListOf<Long>()
        fun recordAsync() { asyncSamples += asyncState.transferredBytes(asyncState.job!!) }

        asyncState = asyncState.withTransferProgress(p1.key, 40_000_000L); recordAsync()
        asyncState = asyncState.withTransferProgress(p2.key, 0L); recordAsync()
        asyncState = asyncState.withTransferProgress(p2.key, 8_000_000L); recordAsync()
        // p1 后台落盘完成
        asyncState = asyncState.withUpdatedJob(p1SavedJob); recordAsync()
        asyncState = asyncState.withTransferProgress(p2.key, 40_000_000L); recordAsync()
        asyncState = asyncState.withTransferProgress(p3.key, 0L); recordAsync()
        val p2SavedJob = p1SavedJob.copy(items = listOf(
            p1SavedJob.items[0],
            CameraImportItem(p2, saved = com.rawlab.android.photo.MediaPhoto("content://2", "DSC00002.ARW", "Pictures/RawLab/", pending = false)),
            CameraImportItem(p3),
        ))
        asyncState = asyncState.withUpdatedJob(p2SavedJob); recordAsync()
        asyncState = asyncState.withTransferProgress(p3.key, 20_000_000L); recordAsync()

        assertEquals(
            listOf(40_000_000L, 40_000_000L, 48_000_000L, 48_000_000L, 80_000_000L, 80_000_000L, 80_000_000L, 100_000_000L),
            asyncSamples,
        )
    }

    @Test
    fun pipelinedPublishFatalErrorIsNotSwallowedWhenNextPhotoDownloadFails() {
        val journalDir = tempFolder.newFolder("journals-fatal")
        val partialDir = tempFolder.newFolder("partials-fatal")
        val raw1 = byteArrayOf(0x49, 0x49, 0x2a, 0x00, 1, 2, 3, 4)
        val raw2 = byteArrayOf(0x49, 0x49, 0x2a, 0x00, 5, 6, 7, 8)
        val raw3 = byteArrayOf(0x49, 0x49, 0x2a, 0x00, 9, 10, 11, 12)
        val p1WriteEntered = java.util.concurrent.CountDownLatch(1)
        val p2Failed = java.util.concurrent.CountDownLatch(1)
        val p3Downloaded = java.util.concurrent.atomic.AtomicBoolean(false)
        val preparedUris = java.util.concurrent.CopyOnWriteArrayList<String>()

        fun sha256(bytes: ByteArray): String =
            java.security.MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

        val media = object : com.rawlab.android.photo.MediaPhotoAccess {
            private var seq = 0
            override fun createPending(name: String, relativePath: String, mime: String, token: String): com.rawlab.android.photo.MediaPhoto {
                val uri = "content://fatal/${++seq}"
                preparedUris += uri
                return com.rawlab.android.photo.MediaPhoto(uri, name, relativePath, pending = true)
            }
            override fun write(uri: String, source: File) {
                p1WriteEntered.countDown()
                p2Failed.await(5, java.util.concurrent.TimeUnit.SECONDS)
                throw java.io.IOException("ENOSPC: No space left on device")
            }
            override fun publish(uri: String): com.rawlab.android.photo.MediaPhoto =
                com.rawlab.android.photo.MediaPhoto(uri, "x", "Pictures/RawLab/", pending = false)
            override fun deletePending(uri: String) {}
            override fun inspect(uri: String): com.rawlab.android.photo.MediaPhoto? = null
            override fun stat(uri: String): com.rawlab.android.photo.MediaPhotoStat? = null
            override fun open(uri: String): java.io.InputStream = throw java.io.FileNotFoundException()
            override fun remember(uri: String, size: Long, digest: String) {}
            override fun cleanupOrphans(referenced: Set<String>) {}
        }

        val store = CameraImportStore(journalDir, partialDir, media) {
            CameraCaptureDate(java.time.LocalDateTime.of(2026, 12, 1, 12, 0), java.time.ZoneOffset.UTC)
        }
        val photos = listOf(
            CameraPhoto("mobile:s1:c1:f1", "DSC00001.ARW", raw1.size.toLong(), 1_000L),
            CameraPhoto("mobile:s1:c2:f2", "DSC00002.ARW", raw2.size.toLong(), 2_000L),
            CameraPhoto("mobile:s1:c3:f3", "DSC00003.ARW", raw3.size.toLong(), 3_000L),
        )
        val job = store.create("cam-fatal", photos, CameraImportDestination())
        val permit = CameraTransferPermit()

        val thrown = try {
            receiveCameraJob(store, job, permit, continueOnPhotoError = true, download = { photo, out ->
                when (photo.key) {
                    "mobile:s1:c1:f1" -> {
                        out.write(raw1)
                        sha256(raw1)
                    }
                    "mobile:s1:c2:f2" -> {
                        assertTrue("Expected p1 publish to enter media.write",
                            p1WriteEntered.await(5, java.util.concurrent.TimeUnit.SECONDS))
                        p2Failed.countDown()
                        throw CameraPhotoImportException("PTP 0x2009 missing object")
                    }
                    else -> {
                        p3Downloaded.set(true)
                        out.write(raw3)
                        sha256(raw3)
                    }
                }
            })
            null
        } catch (err: java.io.IOException) {
            err
        }

        assertNotNull("Fatal ENOSPC from p1 publish must not be swallowed", thrown)
        assertTrue("Expected ENOSPC fatal error, got: ${thrown?.message}", thrown?.message?.contains("ENOSPC") == true)
        assertFalse("Must not continue to photo 3 after fatal publish error", p3Downloaded.get())
        // 验证 p1 写入的 WAL prepared 锚没有被旧 latest 覆盖截断。
        val walFile = File(journalDir, "${job.id}.wal")
        assertTrue("Expected p1 WAL anchor preserved on fatal publish error", walFile.isFile && walFile.length() > 0L)
        val merged = store.mergedView(job.id)
        assertEquals(preparedUris.first(), merged?.items?.first()?.prepared?.uri)
    }

    @Test
    fun pipelinedPublishWaitsUninterruptiblyBeforeReturningOnInterrupt() {
        val journalDir = tempFolder.newFolder("journals-int")
        val partialDir = tempFolder.newFolder("partials-int")
        val mediaDir = tempFolder.newFolder("media-int")
        val raw1 = byteArrayOf(0x49, 0x49, 0x2a, 0x00, 1, 2, 3, 4)
        val raw2 = byteArrayOf(0x49, 0x49, 0x2a, 0x00, 5, 6, 7, 8)
        val p1WriteEntered = java.util.concurrent.CountDownLatch(1)
        val allowP1Finish = java.util.concurrent.CountDownLatch(1)
        val p1PublishCompleted = java.util.concurrent.atomic.AtomicBoolean(false)

        fun sha256(bytes: ByteArray): String =
            java.security.MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

        val media = object : com.rawlab.android.photo.MediaPhotoAccess {
            private var seq = 0
            private val files = java.util.concurrent.ConcurrentHashMap<String, File>()
            private val rows = java.util.concurrent.ConcurrentHashMap<String, com.rawlab.android.photo.MediaPhoto>()
            override fun createPending(name: String, relativePath: String, mime: String, token: String): com.rawlab.android.photo.MediaPhoto {
                val id = ++seq
                val uri = "content://int/$id"
                val photo = com.rawlab.android.photo.MediaPhoto(uri, name, relativePath, pending = true)
                rows[uri] = photo
                files[uri] = File(mediaDir, "$id-$name")
                return photo
            }
            override fun write(uri: String, source: File) {
                source.copyTo(files.getValue(uri), overwrite = true)
                if (uri.endsWith("/1")) {
                    p1WriteEntered.countDown()
                    allowP1Finish.await(5, java.util.concurrent.TimeUnit.SECONDS)
                    p1PublishCompleted.set(true)
                }
            }
            override fun publish(uri: String): com.rawlab.android.photo.MediaPhoto {
                val published = rows.getValue(uri).copy(pending = false)
                rows[uri] = published
                return published
            }
            override fun deletePending(uri: String) { rows.remove(uri); files.remove(uri)?.delete() }
            override fun inspect(uri: String): com.rawlab.android.photo.MediaPhoto? = rows[uri]
            override fun stat(uri: String): com.rawlab.android.photo.MediaPhotoStat? {
                val f = files[uri]?.takeIf { it.isFile } ?: return null
                return com.rawlab.android.photo.MediaPhotoStat(f.length(), f.lastModified())
            }
            override fun open(uri: String): java.io.InputStream = files.getValue(uri).inputStream()
            override fun remember(uri: String, size: Long, digest: String) {}
            override fun cleanupOrphans(referenced: Set<String>) {}
        }

        val store = CameraImportStore(journalDir, partialDir, media) {
            CameraCaptureDate(java.time.LocalDateTime.of(2026, 12, 1, 12, 0), java.time.ZoneOffset.UTC)
        }
        val photos = listOf(
            CameraPhoto("mobile:s1:c1:f1", "DSC00001.ARW", raw1.size.toLong(), 1_000L),
            CameraPhoto("mobile:s1:c2:f2", "DSC00002.ARW", raw2.size.toLong(), 2_000L),
        )
        val job = store.create("cam-int", photos, CameraImportDestination())
        val permit = CameraTransferPermit()
        val callerReturnedAfterPublishDone = java.util.concurrent.atomic.AtomicBoolean(false)
        val callerInterruptedRestored = java.util.concurrent.atomic.AtomicBoolean(false)

        val caller = Thread {
            try {
                receiveCameraJob(store, job, permit, download = { photo, out ->
                    val payload = if (photo.key == "mobile:s1:c1:f1") raw1 else raw2
                    out.write(payload)
                    sha256(payload)
                })
            } catch (_: java.io.IOException) {
                // expected interruption exception
            } finally {
                callerReturnedAfterPublishDone.set(p1PublishCompleted.get())
                callerInterruptedRestored.set(Thread.interrupted())
            }
        }
        caller.start()
        assertTrue(p1WriteEntered.await(5, java.util.concurrent.TimeUnit.SECONDS))
        Thread.sleep(50)
        caller.interrupt()
        Thread.sleep(80)
        assertTrue("Caller must wait until background publish finishes before returning", caller.isAlive)
        allowP1Finish.countDown()
        caller.join(5_000)
        assertFalse(caller.isAlive)
        assertTrue("Background publish must finish before receiveCameraJob returns", callerReturnedAfterPublishDone.get())
        assertTrue("Interrupt flag must be preserved after uninterruptible drain", callerInterruptedRestored.get())
    }

    @Test
    fun schedulerCancelAllDetachesRunningEntryAndRecoversFromLoaderCancellation() = runBlocking {
        val scheduler = CameraPreviewScheduler(this, Dispatchers.Default)
        val gate = kotlinx.coroutines.CompletableDeferred<Unit>()
        val staleStarted = kotlinx.coroutines.CompletableDeferred<Unit>()

        val staleCall = async {
            scheduler.fetch("k-shared", highPriority = false) {
                staleStarted.complete(Unit)
                gate.await()
                null // 模拟旧代次 loader 返回 null
            }
        }
        staleStarted.await()
        scheduler.cancelAll()

        // 即使旧条目仍在阻塞，重连后的新请求不得合并到旧条目，必须触发新 loader。
        val freshBytes = byteArrayOf(7, 8, 9)
        val freshCall = async {
            scheduler.fetch("k-shared", highPriority = false) { freshBytes }
        }
        gate.complete(Unit)
        assertNull(staleCall.await())
        assertArrayEquals(freshBytes, freshCall.await())

        // loader 自身抛出 CancellationException（但 scope 未取消）不得卡死后续队列。
        val afterGate = kotlinx.coroutines.CompletableDeferred<Unit>()
        val firstStarted = kotlinx.coroutines.CompletableDeferred<Unit>()
        val cancellingCall = async {
            scheduler.fetch("k-cancel", highPriority = true) {
                firstStarted.complete(Unit)
                afterGate.await()
                throw kotlinx.coroutines.CancellationException("loader-only cancel")
            }
        }
        firstStarted.await()
        val survivorCall = async {
            scheduler.fetch("k-survivor", highPriority = false) { byteArrayOf(42) }
        }
        afterGate.complete(Unit)
        assertNull(cancellingCall.await())
        assertArrayEquals(byteArrayOf(42), survivorCall.await())
    }

    @Test
    fun diskCacheSweepsOrphanTmpFilesAndMemoryBudgetScalesWithHeap() {
        val dir = tempFolder.newFolder("disk-tmp-sweep")
        val orphanTmp = File(dir, "abandoned.jpg.tmp").apply { writeBytes(byteArrayOf(1, 2, 3)) }
        assertTrue(orphanTmp.isFile)
        val cache = CameraPreviewDiskCache(dir, maxBytes = 1024L)
        assertNull(cache.get("missing"))
        assertFalse("Orphan .tmp should be swept on first initialization", orphanTmp.exists())

        assertEquals(12 * 1024 * 1024, previewMemoryBudgetBytes(64L * 1024 * 1024, 8, 12 * 1024 * 1024, 64 * 1024 * 1024))
        assertEquals(32 * 1024 * 1024, previewMemoryBudgetBytes(256L * 1024 * 1024, 8, 12 * 1024 * 1024, 64 * 1024 * 1024))
        assertEquals(64 * 1024 * 1024, previewMemoryBudgetBytes(1024L * 1024 * 1024, 8, 12 * 1024 * 1024, 64 * 1024 * 1024))
    }
}
