package com.rawlab.android.camera

import com.rawlab.android.camera.protocol.CameraMediaSession
import com.rawlab.android.camera.protocol.SonyLegacyImportSession
import com.rawlab.android.camera.protocol.SonyMobileSession
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.util.concurrent.Callable
import java.util.concurrent.ExecutionException
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.Future

internal data class CameraPhotoListing(
    val assets: List<SonyMobileSession.Asset>,
    val limitExceeded: Boolean = false,
)

internal fun sortedCameraPhotos(found: Collection<SonyMobileSession.Asset>): List<CameraPhoto> =
    found.map { it.photo() }
        .sortedWith(compareByDescending<CameraPhoto> { it.created }.thenByDescending { it.name })

internal fun listCameraPhotosBounded(
    session: CameraMediaSession,
    info: SonyMobileSession.Device,
): CameraPhotoListing {
    val (rawAssets, exceeded) = try {
        val listed = session.listPhotos(info)
        listed to (listed.size > CameraMediaSession.MAX_LISTED_PHOTOS)
    } catch (limit: CameraMediaSession.PhotoLimitExceededException) {
        limit.recentAssets to true
    }
    if (!exceeded || rawAssets.size <= CameraMediaSession.MAX_LISTED_PHOTOS) {
        return CameraPhotoListing(rawAssets, exceeded)
    }
    val bounded = rawAssets.sortedWith(
        compareByDescending<SonyMobileSession.Asset> { it.created }.thenByDescending { it.name }
    ).take(CameraMediaSession.MAX_LISTED_PHOTOS)
    return CameraPhotoListing(bounded, limitExceeded = true)
}

internal data class ConnectedCameraImport(
    val session: CameraMediaSession,
    val device: SonyMobileSession.Device,
    val listing: CameraPhotoListing,
    val pendingLegacyHandles: List<Int> = emptyList(),
)

internal suspend fun openCameraImportSession(
    createMobile: () -> CameraMediaSession,
    createLegacy: () -> CameraMediaSession,
    initializeRemote: Boolean = false,
    deferLegacyListing: Boolean = false,
    onOpened: suspend (CameraMediaSession) -> Unit = {},
): ConnectedCameraImport {
    var opened = createMobile()
    try {
        onOpened(opened)
        var info = opened.deviceInfo()
        val isMobile = info.operations.containsAll(listOf(0x923c, 0x923d))
        if (!isMobile) {
            if (!info.operations.containsAll(listOf(0x1002, 0x9201, 0x9202, 0x9209, 0x9212, 0x1004, 0x1007, 0x1008, 0x1009)))
                throw CameraMediaSession.UnsupportedCameraException("Photo import is unavailable in this camera mode")
            opened.close()
            opened = createLegacy()
            onOpened(opened)
            info = opened.deviceInfo()
        }
        CameraDiagnostics.breadcrumb(
            stage = "ptpDeviceIdentified",
            message = "Camera PTP identity verified",
            context = mapOf(
                "knownModel" to SonyCameraModel.fromIdentity(info.model, info.firmware).name,
                "family" to if (isMobile) "mobile" else "legacy",
            ),
        )
        var remoteInitialized = false
        if (opened is SonyMobileSession && initializeRemote && info.operations.containsAll(listOf(0x9201, 0x9202))) {
            opened.openSession(info, true)
            remoteInitialized = true
        } else {
            opened.openSession()
        }
        if (deferLegacyListing && opened is SonyLegacyImportSession) {
            return try {
                val handles = opened.listHandles()
                CameraDiagnostics.breadcrumb(
                    stage = "legacyHandlesListed",
                    message = "Listed legacy camera card handles",
                    context = mapOf("handleCount" to handles.size.toString()),
                )
                // 最新拍摄的文件句柄在末尾，倒序批次读取优先呈现近期照片。
                ConnectedCameraImport(
                    session = opened,
                    device = info,
                    listing = CameraPhotoListing(emptyList(), limitExceeded = false),
                    pendingLegacyHandles = handles.reversed(),
                )
            } catch (limit: CameraMediaSession.PhotoLimitExceededException) {
                CameraDiagnostics.breadcrumb(
                    stage = "legacyHandlesLimitExceeded",
                    message = "Legacy camera card handle count exceeded limit",
                    level = "warn",
                )
                ConnectedCameraImport(
                    session = opened,
                    device = info,
                    listing = CameraPhotoListing(limit.recentAssets, limitExceeded = true),
                )
            }
        }
        val listing = try {
            listCameraPhotosBounded(opened, info)
        } catch (error: SonyMobileSession.ResponseException) {
            val canRetryWithRemoteInit =
                !remoteInitialized &&
                    opened is SonyMobileSession &&
                    error.operation in REMOTE_INIT_RETRY_OPS &&
                    error.code in REMOTE_INIT_RETRY_CODES &&
                    info.operations.containsAll(listOf(0x9201, 0x9202))
            if (!canRetryWithRemoteInit) throw error
            opened.initializeRemoteContents()
            listCameraPhotosBounded(opened, info)
        }
        return ConnectedCameraImport(opened, info, listing)
    } catch (error: Exception) {
        opened.close()
        throw error
    }
}

private val REMOTE_INIT_RETRY_OPS = setOf(0x923b, 0x923c)
private val REMOTE_INIT_RETRY_CODES = setOf(0x2002, 0x2005, 0x201e)

internal data class CameraSessionQueueResult(
    val job: CameraImportJob,
    val listedAssets: Map<String, SonyMobileSession.Asset>,
    val photoLimitExceeded: Boolean,
    val verifiedImports: Map<String, CameraVerifiedImport>,
    val failure: Throwable? = null,
) {
    val sourceChanged: Boolean get() = failure is CameraImportSourceChanged ||
        failure is CameraMediaSession.PhotoTransferException && failure.kind == CameraMediaSession.FailureKind.SOURCE_CHANGED
    val shouldDisconnect: Boolean get() = failure != null && !sourceChanged
}

internal suspend fun executeCameraSessionQueue(
    store: CameraImportStore,
    opened: CameraMediaSession,
    info: SonyMobileSession.Device,
    initialJob: CameraImportJob,
    listedAssets: Map<String, SonyMobileSession.Asset>,
    incrementalOwner: String,
    allowed: CameraTransferPermit,
    resuming: Boolean = false,
    reuseListedAssetsOnResume: Boolean = false,
    keepJpegOriginals: Boolean = false,
    onListed: suspend (Map<String, SonyMobileSession.Asset>, Boolean) -> Unit = { _, _ -> },
    onProgress: (String, Long) -> Unit = { _, _ -> },
    onJob: (CameraImportJob) -> Unit = {},
): CameraSessionQueueResult {
    var latest = initialJob
    var currentAssets = listedAssets
    var limitExceeded = false
    var verified = emptyMap<String, CameraVerifiedImport>()
    val outcome = runCatching {
        allowed.check()
        if (resuming) {
            val skippedKeys = initialJob.items.filter { it.skipped }.map { it.photo.key }.toSet()
            val recovered = store.recover(initialJob.id) ?: throw IOException("Camera import task is missing")
            latest = if (skippedKeys.isEmpty()) recovered else recovered.copy(items = recovered.items.map { item ->
                if (item.saved == null && item.photo.key in skippedKeys) item.copy(skipped = true) else item
            })
            onJob(latest)
        }
        if (latest.status == CameraJobStatus.COMPLETE) return@runCatching
        if (latest.items.any { it.problem?.needsOriginalJpeg == true }) {
            if (!keepJpegOriginals) return@runCatching
            latest = latest.keepingPendingJpegOriginals()
            store.save(latest)
            onJob(latest)
        }
        val fresh = if (resuming && !reuseListedAssetsOnResume) {
            val listing = listCameraPhotosBounded(opened, info)
            limitExceeded = listing.limitExceeded
            val current = listing.assets.associateBy { it.key() }
            onListed(current, limitExceeded)
            currentAssets = current
            current
        } else listedAssets
        val observed = fresh.mapValues { it.value.photo() }
        val matches = resumeLocatorMap(latest, observed.values.toList(), incrementalOwner)
        val sameListing = latest.originalListingOwner == incrementalOwner
        if ((!sameListing || latest.incremental == null) &&
            latest.items.any { it.saved == null && !it.skipped && it.photo.key !in matches }) throw CameraImportSourceChanged()
        val pendingKeys = latest.items.filter { it.saved == null && !it.skipped }.map { it.photo.key }.toSet()
        val reconciled = latest.items.map { item ->
            when {
                item.saved != null || item.skipped -> item
                item.photo.key !in matches -> item.copy(problem = CameraMediaProblem.REMOTE_MISSING)
                item.problem == CameraMediaProblem.REMOTE_MISSING -> item.copy(problem = null)
                else -> item
            }
        }
        if (reconciled != latest.items) {
            latest = latest.copy(items = reconciled, status = CameraJobStatus.PAUSED)
            store.save(latest)
            onJob(latest)
        }
        latest = receiveCameraJob(store, latest, allowed, { photo, output ->
            val asset = fresh.getValue(matches.getValue(photo.key).key)
            onProgress(photo.key, 0)
            val reused = try {
                store.copySampledOriginal(latest, photo, output, allowed) { offset, length ->
                    opened.readRange(info, asset, offset, length)
                }
            } catch (error: IOException) {
                allowed.check()
                if (!opened.isOpen || error is CameraMediaSession.PhotoTransferException &&
                    error.kind in setOf(CameraMediaSession.FailureKind.SESSION, CameraMediaSession.FailureKind.SOURCE_CHANGED)) throw error
                null
            }
            reused ?: run {
                // 本地候选读取中途失败也可回落，不能把候选的半份内容混到相机原件前面。
                output.channel.truncate(0); output.channel.position(0)
                opened.download(info, asset, output) { bytes, _ ->
                    allowed.check(); onProgress(photo.key, bytes)
                }
            }
        }, onJob, isSessionAlive = opened::isOpen)
        verified = latest.items.filter { it.saved != null && it.photo.key in pendingKeys }
            .map { CameraVerifiedImport(matches.getValue(it.photo.key), checkNotNull(it.digest), latest.id) }
            .associateBy { it.photo.key }
    }
    if (outcome.isFailure) {
        val inMemoryByKey = latest.items.associateBy { it.photo.key }
        latest = latest.copy(status = CameraJobStatus.PAUSED)
        // 发布中失败可能已经写入 prepared；从持久清单恢复，不能用旧快照覆盖它。
        runCatching { store.load().firstOrNull { it.id == initialJob.id } }.getOrNull()?.let { reloaded ->
            latest = reloaded.copy(items = reloaded.items.map { item ->
                val previous = inMemoryByKey[item.photo.key]
                if (item.saved == null && previous != null) item.copy(error = previous.error, skipped = previous.skipped) else item
            })
        }
    }
    return CameraSessionQueueResult(latest, currentAssets, limitExceeded, verified, outcome.exceptionOrNull())
}

internal fun skipFailedCameraItems(store: CameraImportStore, job: CameraImportJob): CameraImportJob {
    if (job.status == CameraJobStatus.COMPLETE || job.items.none { it.canSkip }) return job
    val skippedItems = job.items.map { item -> if (item.canSkip) item.copy(skipped = true) else item }
    val allSettled = skippedItems.all { it.saved != null || it.skipped }
    val base = job.copy(items = skippedItems, status = CameraJobStatus.PAUSED)
    val updated = if (allSettled) base.withSafeIncrementalCheckpoints().copy(committed = true) else base
    store.save(updated)
    return updated
}

internal fun isPerPhotoImportFailure(error: IOException, isSessionAlive: () -> Boolean): Boolean = when (error) {
    is CameraMediaSession.PhotoTransferException -> when (error.kind) {
        CameraMediaSession.FailureKind.ITEM, CameraMediaSession.FailureKind.TRANSIENT_READ -> isSessionAlive()
        else -> false
    }
    is CameraPhotoImportException -> isSessionAlive()
    else -> false
}

private sealed interface PipelinedPublishOutcome {
    data class Published(val job: CameraImportJob) : PipelinedPublishOutcome
    data class Paused(val job: CameraImportJob) : PipelinedPublishOutcome
    data class ItemFailure(val index: Int, val error: IOException) : PipelinedPublishOutcome
    data class Fatal(val error: IOException) : PipelinedPublishOutcome
}

/** 调用方持有存储锁；两种相机入口共用同一下载、校验和发布顺序。 */
internal fun receiveCameraJob(store: CameraImportStore, job: CameraImportJob, permit: CameraTransferPermit,
    download: (CameraPhoto, FileOutputStream) -> String, onJob: (CameraImportJob) -> Unit = {},
    continueOnPhotoError: Boolean = true, isSessionAlive: () -> Boolean = { true }): CameraImportJob {
    if (job.status == CameraJobStatus.COMPLETE) return job
    permit.check()
    var latest = job.copy(status = CameraJobStatus.ACTIVE)
    store.save(latest)
    val pendingIndices = latest.items.indices.filter { idx ->
        val item = latest.items[idx]
        item.saved == null && !item.skipped && item.problem != CameraMediaProblem.REMOTE_MISSING
    }
    var publishExecutor: ExecutorService? = null
    var pendingPublish: Future<PipelinedPublishOutcome>? = null
    var slot = 0
    val callbackLock = Any()
    fun emitJob(updated: CameraImportJob) {
        synchronized(callbackLock) { onJob(updated) }
    }

    fun awaitFutureUninterruptibly(future: Future<PipelinedPublishOutcome>) {
        var interrupted = false
        try {
            while (true) {
                try {
                    future.get()
                    return
                } catch (_: InterruptedException) {
                    interrupted = true
                } catch (_: Throwable) {
                    return
                }
            }
        } finally {
            if (interrupted) Thread.currentThread().interrupt()
        }
    }

    fun drainPendingPublish(): CameraImportJob? {
        val future = pendingPublish ?: return null
        val outcome = try {
            future.get().also { pendingPublish = null }
        } catch (interrupted: InterruptedException) {
            // 保留 pendingPublish 供外层 finally 不可中断地等待后台 publish 结束，避免提前释放 storeLock。
            Thread.currentThread().interrupt()
            throw IOException("Camera publish interrupted", interrupted)
        } catch (exec: ExecutionException) {
            pendingPublish = null
            val cause = exec.cause
            if (cause is IOException) throw cause
            throw IOException("Camera publish failed", cause)
        }
        when (outcome) {
            is PipelinedPublishOutcome.Published -> {
                latest = outcome.job
                return null
            }
            is PipelinedPublishOutcome.Paused -> {
                latest = outcome.job
                return latest
            }
            is PipelinedPublishOutcome.ItemFailure -> {
                val items = latest.items.toMutableList()
                items[outcome.index] = items[outcome.index].copy(
                    error = outcome.error.message ?: outcome.error.javaClass.simpleName
                )
                latest = latest.copy(items = items)
                store.save(latest)
                emitJob(latest)
                return null
            }
            is PipelinedPublishOutcome.Fatal -> throw outcome.error
        }
    }

    try {
        for (pos in pendingIndices.indices) {
            val index = pendingIndices[pos]
            val item = latest.items[index]
            if (item.saved != null || item.skipped || item.problem == CameraMediaProblem.REMOTE_MISSING) continue
            permit.check()
            val part = store.partial(job.id, slot)
            slot = (slot + 1) and 1
            var handedToPublisher = false
            try {
                var downloadedDigest: String? = null
                var downloadFailure: IOException? = null
                try {
                    // `.part` 不 fsync：拷入 MediaStore 并校验前崩溃本就整张重下，耐久性锚在 WAL/journal 与
                    // media.write 的 sync 上；page cache 中的 .part 被断电丢弃不影响正确性，省一次整张 fsync。
                    downloadedDigest = FileOutputStream(part).use { output ->
                        download(item.photo, output)
                    }
                } catch (error: IOException) {
                    downloadFailure = error
                }
                // 先在当前下载异常块之外排空前一张的后台发布：
                // 1) 前一张若发生 Fatal（如空间不足/MediaStore 失败/源文件变化），立即向上抛出，绝不被当前下载异常吞掉，
                //    也绝不会用旧 latest 覆盖前一张已写入 WAL 的 prepared 锚；
                // 2) 前一张若成功或触发 Paused/ItemFailure，latest 会先收敛到最新状态再继续处理当前照片。
                drainPendingPublish()?.let { pausedJob -> return pausedJob }
                if (downloadFailure != null) {
                    val error = downloadFailure
                    permit.check()
                    if (error is CameraJPEGGainMapAdjustmentException || error is CameraJPEGMemoryException) {
                        val problem = if (error is CameraJPEGGainMapAdjustmentException) CameraMediaProblem.HDR_GAIN_MAP
                        else CameraMediaProblem.JPEG_MEMORY
                        val items = latest.items.toMutableList()
                        items[index] = latest.items[index].copy(digest = downloadedDigest, problem = problem, error = null)
                        return latest.copy(items = items, status = CameraJobStatus.PAUSED).also(store::save)
                    }
                    if (continueOnPhotoError && isPerPhotoImportFailure(error, isSessionAlive)) {
                        val items = latest.items.toMutableList()
                        items[index] = latest.items[index].copy(error = error.message ?: error.javaClass.simpleName)
                        latest = latest.copy(items = items)
                        store.save(latest)
                        emitJob(latest)
                        continue
                    }
                    throw error
                }
                val digest = checkNotNull(downloadedDigest)
                permit.check()
                val hasNextPending = pos + 1 < pendingIndices.size
                val canPipeline = hasNextPending && latest.jpegOptions(item) == null
                if (canPipeline) {
                    val executor = publishExecutor ?: Executors.newSingleThreadExecutor { runnable ->
                        Thread(runnable, "camera-import-publish").apply { isDaemon = true }
                    }.also { publishExecutor = it }
                    val snapshotForPublish = latest
                    handedToPublisher = true
                    pendingPublish = executor.submit(Callable {
                        try {
                            val published = store.publish(snapshotForPublish, index, part, digest, permit)
                            emitJob(published)
                            PipelinedPublishOutcome.Published(published)
                        } catch (error: IOException) {
                            try {
                                permit.check()
                            } catch (stopped: IOException) {
                                return@Callable PipelinedPublishOutcome.Fatal(stopped)
                            }
                            if (error is CameraJPEGGainMapAdjustmentException || error is CameraJPEGMemoryException) {
                                val problem = if (error is CameraJPEGGainMapAdjustmentException) CameraMediaProblem.HDR_GAIN_MAP
                                else CameraMediaProblem.JPEG_MEMORY
                                val items = snapshotForPublish.items.toMutableList()
                                items[index] = items[index].copy(digest = digest, problem = problem, error = null)
                                val paused = snapshotForPublish.copy(items = items, status = CameraJobStatus.PAUSED).also(store::save)
                                emitJob(paused)
                                PipelinedPublishOutcome.Paused(paused)
                            } else if (continueOnPhotoError && isPerPhotoImportFailure(error, isSessionAlive)) {
                                PipelinedPublishOutcome.ItemFailure(index, error)
                            } else {
                                PipelinedPublishOutcome.Fatal(error)
                            }
                        } finally {
                            part.delete()
                        }
                    })
                } else {
                    try {
                        latest = store.publish(latest, index, part, digest, permit)
                        emitJob(latest)
                    } catch (error: IOException) {
                        permit.check()
                        if (error is CameraJPEGGainMapAdjustmentException || error is CameraJPEGMemoryException) {
                            val problem = if (error is CameraJPEGGainMapAdjustmentException) CameraMediaProblem.HDR_GAIN_MAP
                            else CameraMediaProblem.JPEG_MEMORY
                            val items = latest.items.toMutableList()
                            items[index] = latest.items[index].copy(digest = digest, problem = problem, error = null)
                            return latest.copy(items = items, status = CameraJobStatus.PAUSED).also(store::save)
                        }
                        if (continueOnPhotoError && isPerPhotoImportFailure(error, isSessionAlive)) {
                            val items = latest.items.toMutableList()
                            items[index] = latest.items[index].copy(error = error.message ?: error.javaClass.simpleName)
                            latest = latest.copy(items = items)
                            store.save(latest)
                            emitJob(latest)
                            continue
                        }
                        throw error
                    }
                }
            } finally {
                if (!handedToPublisher) part.delete()
            }
        }
        drainPendingPublish()?.let { pausedJob -> return pausedJob }
    } finally {
        // 不可中断地等待在途发布任务彻底退出并清理 .part 文件，确保释放 storeLock 时后台线程不再触碰 store。
        pendingPublish?.let { inFlight ->
            pendingPublish = null
            awaitFutureUninterruptibly(inFlight)
        }
        publishExecutor?.let { executor ->
            executor.shutdown()
            var interrupted = false
            try {
                while (!executor.isTerminated) {
                    try {
                        if (executor.awaitTermination(1, java.util.concurrent.TimeUnit.SECONDS)) break
                    } catch (_: InterruptedException) {
                        interrupted = true
                    }
                }
            } finally {
                if (interrupted) Thread.currentThread().interrupt()
            }
        }
    }
    val finished = latest.items.all { it.saved != null }
    val settledWithSkips = !finished && latest.items.any { it.skipped } && latest.items.all { it.saved != null || it.skipped }
    val base = if (settledWithSkips) latest.withSafeIncrementalCheckpoints() else latest
    val result = base.copy(status = if (finished) CameraJobStatus.COMPLETE else CameraJobStatus.PAUSED,
        committed = base.committed || finished || settledWithSkips)
    if (result != latest) store.save(result)
    return result
}
