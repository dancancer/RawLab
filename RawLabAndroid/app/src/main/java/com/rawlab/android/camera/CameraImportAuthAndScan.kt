package com.rawlab.android.camera

import android.app.Application
import android.graphics.Bitmap
import android.graphics.ColorSpace
import android.graphics.ImageDecoder
import android.net.Network
import android.net.Uri
import android.net.wifi.WifiManager
import android.os.Build
import com.rawlab.android.BuildConfig
import com.rawlab.android.R
import com.rawlab.android.camera.protocol.CameraMediaSession
import com.rawlab.android.camera.protocol.SonyLegacyImportSession
import com.rawlab.android.camera.protocol.SonyMobileSession
import com.rawlab.android.camera.protocol.SonyTetherSession
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.coroutines.yield
import java.io.IOException
import java.net.InetAddress
import java.nio.ByteBuffer
import java.nio.charset.StandardCharsets
import java.security.MessageDigest
import java.util.UUID
import javax.net.SocketFactory
import kotlin.math.roundToInt

internal fun debugCameraLog(message: String) {
    if (BuildConfig.DEBUG) {
        runCatching { android.util.Log.d("RawLabCamera", message) }
    }
}

/** 相机能完整应答（含错误响应码）即视为会话仍在；只有已关闭或传输层异常才算断开。 */
internal fun pingCameraSession(opened: CameraMediaSession?): Boolean {
    if (opened == null) return true
    if (!opened.isOpen) return false
    return try {
        opened.deviceInfo()
        true
    } catch (error: CameraMediaSession.PhotoTransferException) {
        !error.isSessionFailure
    } catch (_: IOException) {
        false
    }
}

internal fun shouldStopCameraOnBackground(
    state: CameraImportState,
    hasActiveImportPreparation: Boolean,
    hasActiveConnectionWork: Boolean,
    tetherActive: Boolean,
): Boolean {
    if (state.transferring || hasActiveImportPreparation || hasActiveConnectionWork || tetherActive) {
        return true
    }
    state.accessAuth?.let { prompt ->
        return prompt.submitting
    }
    return when (state.stage) {
        null,
        SonyCameraConnection.Stage.MANUAL_WIFI,
        SonyCameraConnection.Stage.PAIRING,
        SonyCameraConnection.Stage.WIFI_CONFIRMATION -> false
        SonyCameraConnection.Stage.SCANNING,
        SonyCameraConnection.Stage.BLUETOOTH,
        SonyCameraConnection.Stage.WIFI_STARTING,
        SonyCameraConnection.Stage.NETWORK -> true
    }
}

internal suspend fun resolveCameraAccessAuth(
    cameraId: String,
    loadSaved: (String) -> CameraAccessAuthRecord?,
    probeSsh: () -> SshHostProbe,
    connectSsh: (user: String, password: String, expectedFingerprint: String) -> SonySshTunnel,
    tryDirect: suspend () -> ConnectedCameraImport?,
    isCancelled: () -> Boolean = { false },
    onDiagnostic: (String) -> Unit = {},
): CameraAuthResolution {
    val saved = cameraId.takeIf { it.isNotBlank() }?.let(loadSaved)
    if (saved != null) {
        val probe = try {
            probeSsh()
        } catch (error: Throwable) {
            onDiagnostic("probeSsh failed: ${error.javaClass.simpleName}: ${error.message}")
            null
        }
        if (probe != null) {
            val savedFingerprint = normalizeSha256Fingerprint(saved.fingerprint)
            if (savedFingerprint == null || !MessageDigest.isEqual(
                    savedFingerprint.toByteArray(StandardCharsets.UTF_8),
                    probe.fingerprint.toByteArray(StandardCharsets.UTF_8),
                )
            ) {
                return CameraAuthResolution.PromptAuth(
                    CameraAccessAuthPrompt(
                        cameraId = cameraId,
                        fingerprint = probe.fingerprint,
                        keyType = probe.keyType,
                        initialUser = saved.user,
                        hasSavedCredentials = true,
                        fingerprintChanged = true,
                        errorMessage = R.string.camera_auth_fingerprint_changed,
                    ),
                )
            }
            return try {
                CameraAuthResolution.SshConnected(
                    connectSsh(saved.user, saved.password, probe.fingerprint),
                )
            } catch (_: SshFingerprintMismatchException) {
                CameraAuthResolution.PromptAuth(
                    CameraAccessAuthPrompt(
                        cameraId = cameraId,
                        fingerprint = probe.fingerprint,
                        keyType = probe.keyType,
                        initialUser = saved.user,
                        hasSavedCredentials = true,
                        fingerprintChanged = true,
                        errorMessage = R.string.camera_auth_fingerprint_changed,
                    ),
                )
            } catch (_: SshAuthenticationException) {
                CameraAuthResolution.PromptAuth(
                    CameraAccessAuthPrompt(
                        cameraId = cameraId,
                        fingerprint = probe.fingerprint,
                        keyType = probe.keyType,
                        initialUser = saved.user,
                        hasSavedCredentials = true,
                        errorMessage = R.string.camera_auth_failed,
                    ),
                )
            } catch (error: Throwable) {
                onDiagnostic("connectSsh failed: ${error.javaClass.simpleName}: ${error.message}")
                CameraAuthResolution.Failed(SonyCameraConnection.Failure.DISCONNECTED)
            }
        }
    }

    return try {
        CameraAuthResolution.Direct(tryDirect())
    } catch (_: CameraMediaSession.UnsupportedCameraException) {
        CameraAuthResolution.Failed(SonyCameraConnection.Failure.UNSUPPORTED)
    } catch (error: IOException) {
        if (isCancelled()) {
            return CameraAuthResolution.Failed(SonyCameraConnection.Failure.DISCONNECTED)
        }
        onDiagnostic("tryDirect failed: ${error.javaClass.simpleName}")
        val probe = try {
            probeSsh()
        } catch (probeError: Throwable) {
            onDiagnostic("probeSsh failed: ${probeError.javaClass.simpleName}: ${probeError.message}")
            null
        }
        if (probe != null) {
            CameraAuthResolution.PromptAuth(
                CameraAccessAuthPrompt(
                    cameraId = cameraId,
                    fingerprint = probe.fingerprint,
                    keyType = probe.keyType,
                    initialUser = saved?.user.orEmpty(),
                    hasSavedCredentials = saved != null,
                ),
            )
        } else {
            CameraAuthResolution.Failed(SonyCameraConnection.Failure.DISCONNECTED)
        }
    } catch (error: Throwable) {
        onDiagnostic("tryDirect failed: ${error.javaClass.simpleName}: ${error.message}")
        CameraAuthResolution.Failed(SonyCameraConnection.Failure.DISCONNECTED)
    }
}

internal suspend fun resolveConnectedCameraSession(
    network: Network,
    address: InetAddress,
    cameraId: String,
    clientId: UUID,
    targetMode: CameraMode,
    authStore: CameraAccessAuthStore,
    isCancelled: () -> Boolean,
    onImportSessionOpened: suspend (CameraMediaSession) -> Unit,
    onDirectTetherOpened: (SonyTetherSession) -> Unit,
): CameraAuthResolution = withContext(Dispatchers.IO) {
    resolveCameraAccessAuth(
        cameraId = cameraId,
        loadSaved = authStore::load,
        probeSsh = { probeSshHostKey(address, rawSocketFactory = network.socketFactory) },
        connectSsh = { user, pass, fingerprint ->
            SonySshTunnel.connect(
                address = address,
                username = user,
                password = pass,
                expectedFingerprint = fingerprint,
                rawSocketFactory = network.socketFactory,
            )
        },
        tryDirect = {
            if (targetMode == CameraMode.IMPORT) {
                openCameraImportSession(
                    createMobile = { SonyMobileSession(network.socketFactory, address, clientId) { debugCameraLog("mobile: $it") } },
                    createLegacy = { SonyLegacyImportSession(network.socketFactory, address, clientId) { debugCameraLog("legacy: $it") } },
                    initializeRemote = false,
                    deferLegacyListing = true,
                    onOpened = onImportSessionOpened,
                )
            } else {
                val remote = SonyTetherSession(network.socketFactory, address, clientId) { debugCameraLog("remote: $it") }
                try {
                    remote.inspectDevice()
                } catch (error: Throwable) {
                    remote.close()
                    throw error
                }
                onDirectTetherOpened(remote)
                null
            }
        },
        isCancelled = isCancelled,
        onDiagnostic = { message ->
            val redacted = SonySshTunnel.redactIps(message)
            debugCameraLog(redacted)
            CameraDiagnostics.breadcrumb(
                stage = "sessionAuthProbe",
                message = redacted,
                level = "warn",
                context = mapOf("mode" to targetMode.name),
            )
        },
    )
}

internal suspend fun openImportSessionResult(
    factory: SocketFactory,
    address: InetAddress,
    clientId: UUID,
    initializeRemote: Boolean,
    onSessionOpened: suspend (CameraMediaSession) -> Unit,
): Result<ConnectedCameraImport> = withContext(Dispatchers.IO) {
    runCatching {
        openCameraImportSession(
            createMobile = { SonyMobileSession(factory, address, clientId) { debugCameraLog("mobile: $it") } },
            createLegacy = { SonyLegacyImportSession(factory, address, clientId) { debugCameraLog("legacy: $it") } },
            initializeRemote = initializeRemote,
            deferLegacyListing = true,
            onOpened = onSessionOpened,
        )
    }
}

internal fun mapOpenImportFailure(error: Throwable, initializeRemote: Boolean): SonyCameraConnection.Failure {
    val redactedMessage = error.message?.replace(Regex("""\b\d{1,3}(?:\.\d{1,3}){3}\b"""), "<ip>")
    debugCameraLog("connectImport failed ${error.javaClass.simpleName} at ${error.stackTrace.firstOrNull()} msg=$redactedMessage")
    CameraDiagnostics.error(
        stage = "openImportSession",
        error = error,
        context = mapOf("initializeRemote" to initializeRemote.toString()),
    )
    return if (error is CameraMediaSession.UnsupportedCameraException) {
        SonyCameraConnection.Failure.UNSUPPORTED
    } else {
        SonyCameraConnection.Failure.DISCONNECTED
    }
}

internal fun updatePromptForAuthFailure(
    error: Throwable,
    currentPrompt: CameraAccessAuthPrompt?,
    fallbackPrompt: CameraAccessAuthPrompt,
    trimmedUser: String,
): CameraAccessAuthPrompt? {
    val activePrompt = currentPrompt ?: fallbackPrompt
    return when (error) {
        is SshFingerprintMismatchException -> activePrompt.copy(
            fingerprint = error.actualFingerprint.ifBlank { activePrompt.fingerprint },
            keyType = error.keyType.takeIf { it != "unknown" } ?: activePrompt.keyType,
            fingerprintChanged = true,
            submitting = false,
            errorMessage = R.string.camera_auth_fingerprint_changed,
        )
        is SshAuthenticationException -> activePrompt.copy(
            initialUser = trimmedUser,
            submitting = false,
            errorMessage = R.string.camera_auth_failed,
        )
        else -> {
            debugCameraLog("submitAccessAuth failed: ${error.javaClass.simpleName}: ${SonySshTunnel.redactIps(error.message)}")
            CameraDiagnostics.error(stage = "sshAuthSubmit", error = error)
            null
        }
    }
}

internal suspend fun runCameraLegacyListingBatches(
    opened: SonyLegacyImportSession,
    handles: List<Int>,
    owner: String,
    sessionLock: Mutex,
    isActive: () -> Boolean,
    isPausedForTransfer: () -> Boolean,
    onBatchDiscovered: (Map<String, SonyMobileSession.Asset>, List<CameraPhoto>, Int, Boolean) -> Unit,
    onFailure: (SonyCameraConnection.Failure) -> Unit,
) {
    val accumulated = LinkedHashMap<String, SonyMobileSession.Asset>()
    var offset = 0
    while (offset < handles.size) {
        if (!isActive()) return
        if (isPausedForTransfer()) {
            delay(150)
            continue
        }
        val end = minOf(offset + LEGACY_LISTING_BATCH_SIZE, handles.size)
        val batch = handles.subList(offset, end)
        val batchResult = withContext(Dispatchers.IO) {
            sessionLock.withLock {
                if (!isActive()) return@withLock null
                runCatching { opened.inspectHandlesBatch(batch) }
            }
        } ?: return
        if (!isActive()) return
        batchResult.onFailure { error ->
            CameraDiagnostics.error(
                stage = "legacyListingBatch",
                error = error,
                context = mapOf("scanned" to offset.toString(), "total" to handles.size.toString()),
            )
            onFailure(SonyCameraConnection.Failure.DISCONNECTED)
            return
        }
        offset = end
        val done = offset >= handles.size
        for (asset in batchResult.getOrThrow()) accumulated[asset.key()] = asset
        val snapshotMap = LinkedHashMap(accumulated)
        onBatchDiscovered(snapshotMap, sortedCameraPhotos(snapshotMap.values), offset, done)
        if (done) {
            CameraDiagnostics.breadcrumb(
                stage = "legacyListingComplete",
                message = "Completed legacy camera card scan",
                context = mapOf("totalHandles" to handles.size.toString(), "photoCount" to accumulated.size.toString(), "owner" to owner),
            )
        } else {
            // 让出执行切片，使首屏缩略图与手动导入能立即插队获取 sessionLock。
            yield()
        }
    }
}

internal suspend fun fetchAndDecodeCameraPreview(
    asset: SonyMobileSession.Asset,
    cameraId: String,
    large: Boolean,
    generation: Int,
    currentGeneration: () -> Int,
    isTransferring: () -> Boolean,
    caches: CameraPreviewCaches,
    sessionLock: Mutex,
    scope: CoroutineScope,
    fetchPreviewBytes: () -> ByteArray?,
    onDisconnected: () -> Unit,
): Bitmap? {
    val cacheKey = if (large) "$cameraId:${asset.key()}:large" else "$cameraId:${asset.previewGroupKey()}:thumb"
    val memoryCache = caches.cacheFor(large)
    memoryCache.get(cacheKey)?.let { return it }
    val allowDiskCache = !large && asset.created > 0L
    if (allowDiskCache) {
        val cachedBytes = withContext(Dispatchers.IO) { caches.disk.get(cacheKey) }
        if (cachedBytes != null) {
            if (generation != currentGeneration()) return null
            memoryCache.get(cacheKey)?.let { return it }
            val decoded = withContext(Dispatchers.Default) { decodeCameraPreview(cachedBytes, false) }
            if (generation == currentGeneration() && decoded != null) {
                memoryCache.put(cacheKey, decoded)
                return decoded
            }
        }
    }
    if (isTransferring()) return null
    val bytes = caches.scheduler.fetch(key = "g$generation:$cacheKey", highPriority = large) {
        val raw = sessionLock.withLock {
            if (generation != currentGeneration() || isTransferring()) return@withLock null
            try {
                fetchPreviewBytes()
            } catch (_: SonyMobileSession.ResponseException) {
                null
            } catch (_: IOException) {
                // 缩略图离屏会取消调用方，但致命错误后的连接状态仍必须同步到主线程。
                withContext(NonCancellable + Dispatchers.Main.immediate) {
                    if (generation == currentGeneration()) onDisconnected()
                }
                null
            }
        }
        if (raw != null && allowDiskCache && generation == currentGeneration()) {
            scope.launch(Dispatchers.IO) { caches.disk.put(cacheKey, raw) }
        }
        raw
    } ?: return null
    if (generation != currentGeneration()) return null
    memoryCache.get(cacheKey)?.let { return it }
    // 解码与缩放移出 sessionLock：让下一张 0x923e 立即发起，不让 Wi-Fi 等待 CPU 解码。
    val bitmap = withContext(Dispatchers.Default) { decodeCameraPreview(bytes, large) }
    return if (generation == currentGeneration() && bitmap != null) {
        memoryCache.put(cacheKey, bitmap)
        bitmap
    } else null
}

internal suspend fun runCameraImportQueueLocked(
    application: Application,
    storeLock: Mutex,
    sessionLock: Mutex,
    store: CameraImportStore,
    opened: CameraMediaSession,
    info: SonyMobileSession.Device,
    job: CameraImportJob,
    listed: Map<String, SonyMobileSession.Asset>,
    owner: String,
    allowed: CameraTransferPermit,
    resuming: Boolean,
    reuseListedOnResume: Boolean,
    keepJpegOriginals: Boolean,
    onListed: suspend (Map<String, SonyMobileSession.Asset>, Boolean) -> Unit,
    onProgress: (String, Long) -> Unit,
    onJob: (CameraImportJob) -> Unit,
): CameraSessionQueueResult = withContext(Dispatchers.IO) {
    val wifiLock = acquireCameraTransferWifiLock(application)
    try {
        storeLock.withLock {
            sessionLock.withLock {
                executeCameraSessionQueue(
                    store = store,
                    opened = opened,
                    info = info,
                    initialJob = job,
                    listedAssets = listed,
                    incrementalOwner = owner,
                    allowed = allowed,
                    resuming = resuming,
                    reuseListedAssetsOnResume = reuseListedOnResume,
                    keepJpegOriginals = keepJpegOriginals,
                    onListed = onListed,
                    onProgress = onProgress,
                    onJob = onJob,
                )
            }
        }
    } finally {
        releaseCameraTransferWifiLock(wifiLock)
    }
}

internal fun computeCameraIncrementalScan(snapshot: CameraImportState, cameraId: String): CameraIncrementalScan {
    val jobs = snapshot.jobs.filter { it.matchesCamera(cameraId, snapshot.hardwareIdentity) && it.incremental != null }
    val checkpoints = committedIncrementalCheckpoints(jobs)
    val jpeg = snapshot.incrementalJpeg.takeIf { it.adjust }
    val verifiedJobs = snapshot.verifiedImports.values.map { it.jobId }.toSet()
    val savedKeys = if (snapshot.incrementalCutoffMillis != null) emptySet() else jobs.asSequence()
        .filter { it.originalListingOwner == snapshot.incrementalOwner || it.id in verifiedJobs }
        .flatMap { job ->
            val plannedJpeg = job.effectiveJpeg
            val saved = job.items.asSequence().filter {
                it.saved != null && (it.photo.raw || jpeg == plannedJpeg || jpeg == job.jpegOptions(it))
            }
            val matches = resumeLocatorMap(job, snapshot.photos, snapshot.incrementalOwner)
            saved.mapNotNull { item ->
                val photo = matches[item.photo.key] ?: return@mapNotNull null
                if (job.originalListingOwner == snapshot.incrementalOwner) photo.key
                else photo.key.takeIf {
                    snapshot.verifiedImports[it]?.let { evidence ->
                        evidence.digest == item.digest && evidence.photo.matchesSnapshot(photo)
                    } == true
                }
            }
        }.toSet()
    val zone = java.time.ZoneId.systemDefault()
    val wallClockZone = if (snapshot.legacyCameraTime) java.time.ZoneOffset.UTC else zone
    return CameraIncrementalScan(
        snapshot.photos, checkpoints,
        CameraIncrementalScan.defaultCutoffMillis(zone = zone, wallClockZone = wallClockZone), snapshot.incrementalCutoffMillis,
        snapshot.incrementalFormat, snapshot.incrementalIncludeUndated, savedKeys, snapshot.incrementalOwner,
    )
}

/** 相机预览按容器方向解码；不下载或显影原件来生成浏览图。 */
internal fun decodeCameraPreview(bytes: ByteArray, large: Boolean, pixelBudget: Long = 100_000_000): Bitmap? {
    if (Build.VERSION.SDK_INT < 28) return null
    return runCatching {
        ImageDecoder.decodeBitmap(ImageDecoder.createSource(ByteBuffer.wrap(bytes))) { decoder, info, _ ->
            val width = info.size.width
            val height = info.size.height
            if (width <= 0 || height <= 0 || width.toLong() * height > pixelBudget) {
                throw IOException("Camera preview exceeds pixel budget")
            }
            val scale = minOf(1f, (if (large) 1600f else 400f) / maxOf(width, height))
            decoder.setTargetSize((width * scale).roundToInt().coerceAtLeast(1), (height * scale).roundToInt().coerceAtLeast(1))
            decoder.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
            decoder.setTargetColorSpace(ColorSpace.get(ColorSpace.Named.SRGB))
            decoder.setOnPartialImageListener { false }
        }
    }.getOrNull()
}

internal fun acquireCameraTransferWifiLock(application: Application): WifiManager.WifiLock? = runCatching {
    val manager = application.applicationContext.getSystemService(WifiManager::class.java)
        ?: return@runCatching null
    val mode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
        WifiManager.WIFI_MODE_FULL_LOW_LATENCY
    } else {
        @Suppress("DEPRECATION")
        WifiManager.WIFI_MODE_FULL_HIGH_PERF
    }
    manager.createWifiLock(mode, "RawLab:CameraTransfer").apply {
        setReferenceCounted(false)
        acquire()
    }
}.getOrNull()

internal fun releaseCameraTransferWifiLock(lock: WifiManager.WifiLock?) {
    if (lock != null) runCatching { if (lock.isHeld) lock.release() }
}

internal suspend fun executeSshAuthSubmit(
    address: InetAddress,
    rawSocketFactory: SocketFactory,
    cameraId: String,
    username: String,
    password: String,
    expectedFingerprint: String,
    authStore: CameraAccessAuthStore,
    isCancelled: () -> Boolean,
): Result<SonySshTunnel> {
    val connectResult = withContext(Dispatchers.IO) {
        runCatching {
            SonySshTunnel.connect(
                address = address,
                username = username,
                password = password,
                expectedFingerprint = expectedFingerprint,
                rawSocketFactory = rawSocketFactory,
            )
        }
    }
    if (isCancelled()) {
        connectResult.getOrNull()?.close()
        return Result.failure(IOException("Cancelled"))
    }
    val tunnel = connectResult.getOrElse { return Result.failure(it) }
    withContext(Dispatchers.IO) {
        authStore.save(cameraId, CameraAccessAuthRecord(username, password, tunnel.hostProbe.fingerprint))
    }
    if (isCancelled()) {
        tunnel.close()
        return Result.failure(IOException("Cancelled"))
    }
    return Result.success(tunnel)
}

internal suspend fun createCameraImportJobLocked(
    storeLock: Mutex,
    store: CameraImportStore,
    cameraId: String,
    photos: List<CameraPhoto>,
    destination: CameraImportDestination,
    incremental: CameraIncrementalPlan?,
    hardwareIdentity: CameraHardwareIdentity?,
    listingOwner: String,
    manualJpeg: CameraJPEGOptions?,
): Result<CameraImportJob> = withContext(Dispatchers.IO) {
    storeLock.withLock {
        runCatching {
            store.create(
                cameraId,
                photos,
                destination,
                incremental = incremental,
                hardwareIdentity = hardwareIdentity,
                listingOwner = listingOwner,
                jpeg = manualJpeg,
            )
        }
    }
}

internal suspend fun savePausedCameraJobLocked(
    storeLock: Mutex,
    store: CameraImportStore,
    job: CameraImportJob,
): Pair<CameraImportJob, Boolean> {
    val paused = job.copy(status = CameraJobStatus.PAUSED)
    val saved = withContext(Dispatchers.IO) { storeLock.withLock { runCatching { store.save(paused) } } }
    return paused to saved.isFailure
}

internal suspend fun loadSavedCameraJobUris(
    storeLock: Mutex,
    store: CameraImportStore,
    job: CameraImportJob,
): Pair<Result<List<Uri>>, CameraImportJob?> {
    var refreshed: CameraImportJob? = null
    val result = withContext(Dispatchers.IO) {
        storeLock.withLock {
            runCatching { store.savedUris(job).map(Uri::parse) }.onFailure {
                refreshed = runCatching { store.load().firstOrNull { it.id == job.id } }.getOrNull()
            }
        }
    }
    return result to refreshed
}

internal suspend fun loadSavedTetherPhotoUri(
    storeLock: Mutex,
    store: CameraImportStore,
    tether: CameraTetherController,
    photo: CameraTetherSaved,
): Result<List<Uri>> = withContext(Dispatchers.IO) {
    storeLock.withLock {
        runCatching {
            val jobs = store.load()
            tether.refreshJobs(jobs)
            val job = jobs.find { it.id == photo.jobId } ?: throw IOException("Saved camera job missing")
            if (photo.uri !in store.savedUris(job)) throw IOException("Saved camera photo missing")
            listOf(Uri.parse(photo.uri))
        }
    }
}

internal suspend fun listCameraPhotosLocked(
    sessionLock: Mutex,
    opened: CameraMediaSession,
    info: SonyMobileSession.Device,
): Result<CameraPhotoListing> = withContext(Dispatchers.IO) {
    sessionLock.withLock { runCatching { listCameraPhotosBounded(opened, info) } }
}

internal suspend fun listLegacyHandlesLocked(
    sessionLock: Mutex,
    opened: SonyLegacyImportSession,
    isActive: () -> Boolean,
): Result<List<Int>>? = withContext(Dispatchers.IO) {
    sessionLock.withLock {
        if (!isActive()) return@withLock null
        runCatching { opened.listHandles() }
    }
}

internal suspend fun discardUnreadableCameraJobsLocked(
    storeLock: Mutex,
    store: CameraImportStore,
): List<CameraImportJob>? = withContext(Dispatchers.IO) {
    storeLock.withLock {
        store.unreadableJobIds.sorted().forEach { store.discardUnreadableJob(it) }
        runCatching { store.load() }.getOrNull()
    }
}

internal suspend fun loadInitialCameraJobsLocked(
    storeLock: Mutex,
    store: CameraImportStore,
    tetherJournal: CameraTetherJournal,
): Result<Pair<List<CameraImportJob>, List<CameraTetherRun>>> = withContext(Dispatchers.IO) {
    storeLock.withLock { runCatching { store.load() to tetherJournal.load() } }
}

internal fun recordSessionResolutionBreadcrumb(resolution: CameraAuthResolution, targetMode: CameraMode) {
    when (resolution) {
        is CameraAuthResolution.Direct -> CameraDiagnostics.breadcrumb(
            stage = "sessionResolved", message = "Camera session resolved over direct PTP/IP",
            context = mapOf("transport" to "direct", "mode" to targetMode.name),
        )
        is CameraAuthResolution.SshConnected -> CameraDiagnostics.breadcrumb(
            stage = "sessionResolved", message = "Camera session resolved over SSH tunnel",
            context = mapOf("transport" to "ssh", "mode" to targetMode.name),
        )
        is CameraAuthResolution.PromptAuth -> CameraDiagnostics.breadcrumb(
            stage = "sessionAuthPrompt", message = "Camera requires SSH Access Authentication",
            context = mapOf(
                "fingerprintChanged" to resolution.prompt.fingerprintChanged.toString(),
                "hasSavedCredentials" to resolution.prompt.hasSavedCredentials.toString(),
            ),
        )
        is CameraAuthResolution.Failed -> CameraDiagnostics.failure(
            stage = "sessionAuthFailed", reason = resolution.failure.name, context = mapOf("mode" to targetMode.name),
        )
    }
}

internal fun recordImportConnectedBreadcrumb(connected: ConnectedCameraImport) {
    val pendingCount = connected.pendingLegacyHandles.size
    debugCameraLog(
        "connectImport success assets=${connected.listing.assets.size} pendingHandles=$pendingCount " +
            "model=${connected.device.model} fw=${connected.device.firmware}",
    )
    CameraDiagnostics.breadcrumb(
        stage = "importConnected", message = "Camera import session connected",
        context = mapOf(
            "assetCount" to connected.listing.assets.size.toString(),
            "pendingHandles" to pendingCount.toString(),
            "knownModel" to SonyCameraModel.fromIdentity(connected.device.model, connected.device.firmware).name,
            "legacySession" to (connected.session is SonyLegacyImportSession).toString(),
        ),
    )
}

internal suspend fun skipFailedCameraItemsLocked(
    storeLock: Mutex,
    store: CameraImportStore,
    job: CameraImportJob,
): Result<CameraImportJob> = withContext(Dispatchers.IO) {
    storeLock.withLock { runCatching { skipFailedCameraItems(store, job) } }
}

internal suspend fun executeOpenSaved(
    jobId: String,
    request: String,
    currentOpening: () -> String?,
    currentJobId: () -> String?,
    clearOpening: () -> Unit,
    resetPreparing: () -> Unit,
    loadUris: suspend () -> Pair<Result<List<Uri>>, CameraImportJob?>,
    onRefreshed: (CameraImportJob) -> Unit,
    onReady: (List<Uri>) -> Unit,
    onError: (Throwable) -> Unit,
) {
    try {
        val (result, refreshed) = loadUris()
        if (currentOpening() != request || currentJobId() != jobId) return
        clearOpening()
        refreshed?.let(onRefreshed)
        resetPreparing()
        result.onSuccess { if (it.isNotEmpty()) onReady(it) }
            .onFailure(onError)
    } finally {
        if (currentOpening() == request) {
            clearOpening()
            resetPreparing()
        }
    }
}

internal suspend fun executeOpenTetherSaved(
    resetPreparing: () -> Unit,
    loadUris: suspend () -> Result<List<Uri>>,
    canDeliver: () -> Boolean,
    onReady: (List<Uri>) -> Unit,
    onError: (Throwable) -> Unit,
) {
    try {
        val result = loadUris()
        resetPreparing()
        if (canDeliver()) result.onSuccess(onReady).onFailure(onError)
    } finally {
        resetPreparing()
    }
}
