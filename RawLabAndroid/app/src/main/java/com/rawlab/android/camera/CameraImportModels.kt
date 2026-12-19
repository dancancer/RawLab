package com.rawlab.android.camera

import android.app.Application
import android.content.ComponentCallbacks2
import android.content.SharedPreferences
import android.content.res.Configuration
import android.graphics.Bitmap
import android.util.LruCache
import com.rawlab.android.R
import com.rawlab.android.camera.protocol.CameraMediaSession
import com.rawlab.android.camera.protocol.SonyLegacyImportSession
import com.rawlab.android.camera.protocol.SonyMobileSession
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import java.io.File

internal enum class CameraImportFailure {
    PHOTO_LIMIT_EXCEEDED,
}

internal data class CameraAccessAuthPrompt(
    val cameraId: String,
    val fingerprint: String,
    val keyType: String,
    val initialUser: String = "",
    val hasSavedCredentials: Boolean = false,
    val fingerprintChanged: Boolean = false,
    val submitting: Boolean = false,
    val errorMessage: Int? = null,
)

internal data class CameraImportState(
    val stage: SonyCameraConnection.Stage? = null,
    val candidates: List<CameraCandidate> = emptyList(),
    val photos: List<CameraPhoto> = emptyList(),
    val selected: Set<String> = emptySet(),
    val connected: Boolean = false,
    val cameraId: String? = null,
    val hardwareIdentity: CameraHardwareIdentity? = null,
    val failure: CameraImportFailure? = null,
    val message: Int? = null,
    val jobs: List<CameraImportJob> = emptyList(),
    val job: CameraImportJob? = null,
    val transferring: Boolean = false,
    val preparing: Boolean = false,
    val currentKey: String? = null,
    val currentBytes: Long = 0,
    // 按照片 key 追踪“已下载但尚未完成落盘保存”的在途字节，避免保存瞬间重复计数或异步流水线切换时进度条回跳。
    val inFlightBytes: Map<String, Long> = emptyMap(),
    val destination: CameraImportDestination = CameraImportDestination(),
    val model: SonyCameraModel = SonyCameraModel.UNKNOWN,
    val mode: CameraMode = CameraMode.IMPORT,
    val importMode: CameraImportMode = CameraImportMode.MANUAL,
    val incrementalFormat: CameraImportFormat = CameraImportFormat.RAW_AND_JPEG,
    val incrementalJpeg: CameraJPEGOptions = CameraJPEGOptions(),
    val incrementalOptionsValid: Boolean = true,
    val incrementalCutoffMillis: Long? = null,
    val incrementalIncludeUndated: Boolean = false,
    val incrementalScan: CameraIncrementalScan? = null,
    val incrementalOwner: String = "",
    val verifiedImports: Map<String, CameraVerifiedImport> = emptyMap(),
    val legacyCameraTime: Boolean = false,
    val listingInProgress: Boolean = false,
    val listingScannedCount: Int = 0,
    val listingTotalCount: Int = 0,
    val closing: Boolean = false,
    val cardSavingConfirmed: Boolean = false,
    val accessAuth: CameraAccessAuthPrompt? = null,
    // 读不出的导入记录（隔离日志的 id）：界面可查看详情或确认放弃。
    val unreadableLogs: List<String> = emptyList(),
) {
    fun transferredBytes(job: CameraImportJob): Long {
        var total = 0L
        for (item in job.items) {
            total += when {
                item.saved != null -> item.photo.size
                item.skipped || item.error != null -> 0L
                else -> (inFlightBytes[item.photo.key] ?: 0L).coerceIn(0L, item.photo.size)
            }
        }
        return total.coerceAtMost(job.totalBytes)
    }

    fun withTransferProgress(key: String, bytes: Long): CameraImportState {
        val currentItem = job?.items?.find { it.photo.key == key }
        if (currentItem != null && (currentItem.saved != null || currentItem.skipped || currentItem.error != null)) {
            return copy(currentKey = key, currentBytes = 0L, inFlightBytes = inFlightBytes - key)
        }
        val clamped = bytes.coerceAtLeast(0L)
        return copy(currentKey = key, currentBytes = clamped, inFlightBytes = inFlightBytes + (key to clamped))
    }

    fun withUpdatedJob(updated: CameraImportJob): CameraImportState {
        val settled = updated.items
            .filter { it.saved != null || it.skipped || it.error != null }
            .mapTo(HashSet()) { it.photo.key }
        val remaining = if (settled.isEmpty() || inFlightBytes.isEmpty()) inFlightBytes
        else inFlightBytes.filterKeys { it !in settled }
        val clearedCurrent = currentKey != null && currentKey in settled
        return copy(
            job = updated,
            jobs = (jobs.filterNot { previous -> previous.id == updated.id } + updated).sortedByDescending { item -> item.createdAt },
            inFlightBytes = remaining,
            currentKey = if (clearedCurrent) null else currentKey,
            currentBytes = if (clearedCurrent) 0L else currentBytes,
        )
    }

    val resumableIncrementalJob: CameraImportJob?
        get() {
            if (!connected || listingInProgress || importMode != CameraImportMode.INCREMENTAL) return null
            return jobs.firstOrNull { job ->
                job.matchesCamera(cameraId, hardwareIdentity) && job.incremental != null && !job.committed &&
                    job.items.any { it.saved == null && !it.skipped } &&
                    job.items.none { it.problem?.needsOriginalJpeg == true } &&
                    (incrementalCutoffMillis == null || incrementalCutoffMillis == job.incremental.customCutoffMillis) &&
                    resumeLocatorMap(job, photos, incrementalOwner).let { matches ->
                        job.items.all { it.saved != null || it.skipped || it.photo.key in matches }
                    }
            }
        }

    fun withQueueListing(current: Map<String, SonyMobileSession.Asset>, limitExceeded: Boolean): CameraImportState {
        val next = copy(
            photos = sortedCameraPhotos(current.values),
            selected = selected.intersect(current.keys),
            failure = CameraImportFailure.PHOTO_LIMIT_EXCEEDED.takeIf { limitExceeded } ?: failure,
            message = R.string.camera_incremental_oversized.takeIf { limitExceeded } ?: message,
        )
        return if (next.connected && next.importMode == CameraImportMode.INCREMENTAL && next.cameraId != null)
            next.copy(incrementalScan = computeCameraIncrementalScan(next, next.cameraId)) else next
    }

    fun withLoadedJobs(jobs: List<CameraImportJob>, unreadableLogs: List<String>, preserveCurrentJob: Boolean = true): CameraImportState {
        val pending = jobs.firstOrNull { it.status != CameraJobStatus.COMPLETE }
        val current = if (preserveCurrentJob) {
            job?.takeIf { j -> jobs.any { it.id == j.id } } ?: pending ?: jobs.firstOrNull()
        } else {
            pending ?: jobs.firstOrNull()
        }
        return copy(jobs = jobs, job = current, unreadableLogs = unreadableLogs)
    }

    fun withDirectRefreshListing(listing: CameraPhotoListing): CameraImportState {
        val next = copy(
            stage = null,
            photos = sortedCameraPhotos(listing.assets),
            failure = CameraImportFailure.PHOTO_LIMIT_EXCEEDED.takeIf { listing.limitExceeded },
            message = R.string.camera_incremental_oversized.takeIf { listing.limitExceeded },
        )
        return if (next.importMode == CameraImportMode.INCREMENTAL && next.cameraId != null) {
            next.copy(incrementalScan = computeCameraIncrementalScan(next, next.cameraId))
        } else next
    }

    fun withLegacyRefreshCleared(totalHandles: Int): CameraImportState {
        val cleared = copy(
            photos = emptyList(),
            listingInProgress = totalHandles > 0,
            listingScannedCount = 0,
            listingTotalCount = totalHandles,
            incrementalScan = null,
        )
        return if (totalHandles == 0 && cleared.cameraId != null) {
            cleared.copy(incrementalScan = computeCameraIncrementalScan(cleared, cleared.cameraId))
        } else cleared
    }

    fun withLegacyBatchDiscovered(
        owner: String,
        snapshotMap: Map<String, SonyMobileSession.Asset>,
        sorted: List<CameraPhoto>,
        scannedCount: Int,
        totalHandles: Int,
        done: Boolean,
    ): CameraImportState {
        if (!connected || incrementalOwner != owner) return this
        val next = copy(
            photos = sorted,
            selected = if (done) selected.intersect(snapshotMap.keys) else selected,
            listingInProgress = !done,
            listingScannedCount = scannedCount,
            listingTotalCount = totalHandles,
        )
        return if (done && next.importMode == CameraImportMode.INCREMENTAL && next.cameraId != null) {
            next.copy(incrementalScan = computeCameraIncrementalScan(next, next.cameraId))
        } else next
    }

    fun withQueueResult(result: CameraSessionQueueResult, owner: String): CameraImportState {
        val sameConnection = connected && incrementalOwner == owner
        val latest = result.job
        var next = copy(
            job = latest,
            jobs = (jobs.filterNot { it.id == latest.id } + latest).sortedByDescending { it.createdAt },
            verifiedImports = if (sameConnection) verifiedImports + result.verifiedImports else verifiedImports,
        )
        if (!result.shouldDisconnect && sameConnection) {
            if (result.failure == null && latest.incremental != null && latest.status == CameraJobStatus.COMPLETE) {
                next = next.copy(incrementalCutoffMillis = null, incrementalIncludeUndated = false)
            }
            if (next.importMode == CameraImportMode.INCREMENTAL && next.cameraId != null) {
                next = next.copy(incrementalScan = computeCameraIncrementalScan(next, next.cameraId))
            }
        }
        return next
    }

    fun withConnectedListing(
        cameraId: String,
        opened: CameraMediaSession,
        info: SonyMobileSession.Device,
        listing: CameraPhotoListing,
        owner: String,
        mode: CameraImportMode = importMode,
        format: CameraImportFormat = incrementalFormat,
        jpeg: CameraJPEGOptions = incrementalJpeg,
        pendingLegacyTotal: Int = 0,
    ): CameraImportState {
        val photos = sortedCameraPhotos(listing.assets)
        val hardwareIdentity = CameraHardwareIdentity.read(info)
        val next = copy(
            stage = null,
            connected = true,
            cameraId = cameraId,
            photos = photos,
            hardwareIdentity = hardwareIdentity,
            model = SonyCameraModel.fromIdentity(info.model, info.firmware),
            importMode = mode,
            incrementalFormat = format,
            incrementalJpeg = jpeg,
            incrementalOptionsValid = true,
            legacyCameraTime = opened is SonyLegacyImportSession,
            listingInProgress = pendingLegacyTotal > 0,
            listingScannedCount = 0,
            listingTotalCount = pendingLegacyTotal.coerceAtLeast(0),
            incrementalCutoffMillis = null,
            incrementalIncludeUndated = false,
            incrementalScan = null,
            incrementalOwner = owner,
            verifiedImports = emptyMap(),
            selected = emptySet(),
            failure = CameraImportFailure.PHOTO_LIMIT_EXCEEDED.takeIf { listing.limitExceeded },
            message = R.string.camera_incremental_oversized.takeIf { listing.limitExceeded },
        )
        return if (mode == CameraImportMode.INCREMENTAL && pendingLegacyTotal <= 0) {
            next.copy(incrementalScan = computeCameraIncrementalScan(next, cameraId))
        } else next
    }
}

internal enum class CameraMode { IMPORT, TETHER }
internal enum class CameraImportMode { MANUAL, INCREMENTAL }
internal data class CameraVerifiedImport(val photo: CameraPhoto, val digest: String, val jobId: String)

internal fun SonyMobileSession.Asset.photo() = CameraPhoto(
    key(), name, size, created,
    resumeIdentity = resumeIdentity(), storageToken = storageToken, captureTimestamp = captureTimestamp,
)

internal const val CAMERA_IMPORT_HEARTBEAT_MS = 10_000L
internal const val LEGACY_LISTING_BATCH_SIZE = 25

internal fun cameraFailureMessage(reason: SonyCameraConnection.Failure): Int = when (reason) {
    SonyCameraConnection.Failure.UNSUPPORTED -> R.string.camera_supported
    SonyCameraConnection.Failure.PERMISSION -> R.string.camera_permissions
    SonyCameraConnection.Failure.BLUETOOTH_OFF -> R.string.camera_bluetooth_off
    SonyCameraConnection.Failure.LOCATION_OFF -> R.string.camera_location_off
    SonyCameraConnection.Failure.NOT_FOUND -> R.string.camera_not_found
    SonyCameraConnection.Failure.PAIRING -> R.string.camera_pairing_failed
    SonyCameraConnection.Failure.DISCONNECTED -> R.string.camera_disconnected
    else -> R.string.camera_connection_failed
}

internal sealed interface CameraAuthResolution {
    data class Direct(val importSession: ConnectedCameraImport? = null) : CameraAuthResolution
    data class SshConnected(val tunnel: SonySshTunnel) : CameraAuthResolution
    data class PromptAuth(val prompt: CameraAccessAuthPrompt) : CameraAuthResolution
    data class Failed(val failure: SonyCameraConnection.Failure) : CameraAuthResolution
}

internal sealed interface CameraPreviewLoadState {
    data object Loading : CameraPreviewLoadState
    data class Loaded(val bitmap: Bitmap) : CameraPreviewLoadState
    data object Unavailable : CameraPreviewLoadState
}

internal fun previewLoadState(bitmap: Bitmap?): CameraPreviewLoadState =
    if (bitmap != null) CameraPreviewLoadState.Loaded(bitmap) else CameraPreviewLoadState.Unavailable

internal fun cameraGridColumns(maxWidthDp: Float): Int = when {
    maxWidthDp >= 900f -> 5
    maxWidthDp >= 600f -> 4
    else -> 3
}

internal fun allVisibleSelected(selected: Set<String>, visibleKeys: Collection<String>): Boolean =
    visibleKeys.isNotEmpty() && visibleKeys.all { it in selected }

internal fun toggleVisibleSelection(selected: Set<String>, visibleKeys: Collection<String>): Set<String> {
    if (visibleKeys.isEmpty()) return selected
    return if (allVisibleSelected(selected, visibleKeys)) selected - visibleKeys.toSet() else selected + visibleKeys
}

internal data class CameraIncrementalSettings(
    val mode: CameraImportMode,
    val format: CameraImportFormat,
    val jpeg: CameraJPEGOptions,
)

internal fun cameraPreferenceKey(name: String, forCamera: String?): String =
    forCamera?.let { "camera:$it:$name" } ?: name

internal fun readCameraIncrementalSettings(preferences: SharedPreferences, camera: String): CameraIncrementalSettings {
    val mode = runCatching {
        CameraImportMode.valueOf(preferences.getString(cameraPreferenceKey("import-mode", camera), CameraImportMode.MANUAL.name)!!)
    }.getOrDefault(CameraImportMode.MANUAL)
    val format = runCatching {
        CameraImportFormat.valueOf(
            preferences.getString(cameraPreferenceKey("incremental-format", camera), CameraImportFormat.RAW_AND_JPEG.name)!!,
        )
    }.getOrDefault(CameraImportFormat.RAW_AND_JPEG)
    val jpeg = CameraJPEGOptions(
        preferences.getBoolean(cameraPreferenceKey("incremental-jpeg-adjust", camera), false),
        preferences.getString(cameraPreferenceKey("incremental-jpeg-edge", camera), null)?.toIntOrNull(),
        preferences.getInt(cameraPreferenceKey("incremental-jpeg-quality", camera), 90),
    ).takeIf { it.isValid } ?: CameraJPEGOptions()
    return CameraIncrementalSettings(mode, format, jpeg)
}

internal fun readCameraDestination(preferences: SharedPreferences): CameraImportDestination = runCatching {
    CameraImportDestination(
        preferences.getString("destination-directory", "RawLab/Camera")!!,
        CameraDirectoryGrouping.valueOf(preferences.getString("destination-grouping", CameraDirectoryGrouping.CAPTURE_DAY.name)!!),
    )
}.getOrDefault(CameraImportDestination())

internal class CameraPreviewCaches(application: Application, scope: CoroutineScope) {
    private val smallBudgetBytes = previewMemoryBudgetBytes(
        maxHeapBytes = Runtime.getRuntime().maxMemory(),
        divisor = 8,
        minBytes = 12 * 1024 * 1024,
        maxBytes = 64 * 1024 * 1024,
    )
    private val largeBudgetBytes = previewMemoryBudgetBytes(
        maxHeapBytes = Runtime.getRuntime().maxMemory(),
        divisor = 16,
        minBytes = 6 * 1024 * 1024,
        maxBytes = 24 * 1024 * 1024,
    )
    val small = object : LruCache<String, Bitmap>(smallBudgetBytes) {
        override fun sizeOf(key: String, value: Bitmap) = value.allocationByteCount
    }
    val large = object : LruCache<String, Bitmap>(largeBudgetBytes) {
        override fun sizeOf(key: String, value: Bitmap) = value.allocationByteCount
    }
    val disk = CameraPreviewDiskCache(File(application.cacheDir, "camera-previews"))
    val scheduler = CameraPreviewScheduler(scope, Dispatchers.IO)

    private val memoryCallbacks = object : ComponentCallbacks2 {
        override fun onConfigurationChanged(newConfig: Configuration) {}
        @Deprecated("Deprecated in Java")
        override fun onLowMemory() = evictMemory()
        @Suppress("DEPRECATION")
        override fun onTrimMemory(level: Int) {
            when {
                level >= ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN ||
                    level >= ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW -> evictMemory()
                level >= ComponentCallbacks2.TRIM_MEMORY_RUNNING_MODERATE -> {
                    large.evictAll()
                    small.trimToSize(smallBudgetBytes / 2)
                }
            }
        }
    }

    fun register(application: Application) = application.registerComponentCallbacks(memoryCallbacks)
    fun unregister(application: Application) {
        runCatching { application.unregisterComponentCallbacks(memoryCallbacks) }
    }
    fun evictMemory() {
        small.evictAll()
        large.evictAll()
    }
    fun cancelAndEvict() {
        scheduler.cancelAll()
        evictMemory()
    }
    fun cacheFor(isLarge: Boolean): LruCache<String, Bitmap> = if (isLarge) large else small
}

internal fun clearTransferCacheLocked(cacheDir: File, previewCaches: CameraPreviewCaches): Long {
    val before = com.rawlab.android.photo.SettingsCacheCleaner.inspectCameraTransferCacheBytes(cacheDir)
    previewCaches.disk.clear()
    com.rawlab.android.photo.SettingsCacheCleaner.clearCameraTransferCache(cacheDir)
    previewCaches.evictMemory()
    return (before - com.rawlab.android.photo.SettingsCacheCleaner.inspectCameraTransferCacheBytes(cacheDir)).coerceAtLeast(0L)
}

internal fun pruneOriginalsAndReloadJobs(
    importsDirectory: File,
    tetherRunsDirectory: File,
    store: CameraImportStore,
    tether: CameraTetherController,
): Pair<CameraOriginalsSummary, List<CameraImportJob>> {
    val freed = CameraOriginalsRetention.pruneExported(importsDirectory, tetherRunsDirectory)
    val jobs = store.load()
    tether.refreshJobs(jobs)
    return freed to jobs
}
