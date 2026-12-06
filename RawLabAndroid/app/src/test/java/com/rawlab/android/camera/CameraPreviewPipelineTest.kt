package com.rawlab.android.camera

import com.rawlab.android.camera.protocol.SonyMobileSession
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.async
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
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
}
