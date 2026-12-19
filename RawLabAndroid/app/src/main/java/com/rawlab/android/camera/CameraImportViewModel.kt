package com.rawlab.android.camera

import android.app.Application
import android.graphics.Bitmap
import android.net.Network
import android.net.Uri
import android.os.Handler
import android.os.Looper
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.rawlab.android.R
import com.rawlab.android.camera.protocol.CameraMediaSession
import com.rawlab.android.camera.protocol.SonyLegacyImportSession
import com.rawlab.android.camera.protocol.SonyMobileSession
import com.rawlab.android.camera.protocol.SonyTetherSession
import com.rawlab.android.photo.MediaPhotoLibrary
import com.rawlab.android.photo.SettingsCacheCleaner
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import java.io.File
import java.io.IOException
import java.net.InetAddress
import java.util.UUID
import javax.net.SocketFactory

internal class CameraImportViewModel(application: Application) : AndroidViewModel(application), SonyCameraConnection.Listener {
    private val mutable = MutableStateFlow(CameraImportState(preparing = true))
    val state = mutable.asStateFlow()
    private val importsDirectory = File(application.filesDir, "camera-media-imports")
    private val tetherRunsDirectory = File(application.filesDir, "camera-tether-runs")
    private val store = CameraImportStore(
        importsDirectory,
        File(application.cacheDir, "camera-media-partials"),
        MediaPhotoLibrary(application),
        CameraCaptureDateReader::read,
        processJpeg = { source, destination, options -> CameraJPEGProcessing.process(application, source, destination, options) },
        verifyJpeg = CameraJPEGProcessing::ensureAdjustmentSupported,
    )
    private val authStore = CameraAccessAuthStore(application)
    private val connection = SonyCameraConnection(application, this)
    private val sessionLock = Mutex()
    private val storeLock = Mutex()
    private val tetherJournal = CameraTetherJournal(tetherRunsDirectory)
    val tether = CameraTetherController(viewModelScope, store, tetherJournal, storeLock, ::updateJob)
    @Volatile private var session: CameraMediaSession? = null
    @Volatile private var sshTunnel: SonySshTunnel? = null
    private var device: SonyMobileSession.Device? = null
    @Volatile private var assets: Map<String, SonyMobileSession.Asset> = emptyMap()
    private var cameraId = ""
    @Volatile private var generation = 0
    private var permit: CameraTransferPermit? = null
    private var transfer: Job? = null
    private var importPreparation: Job? = null
    private var connectionWork: Job? = null
    private var listingWork: Job? = null
    @Volatile private var completedLegacyListingOwner: String? = null
    private var heartbeat: Job? = null
    private var closingWork: Job? = null
    private var pendingConnected: PendingConnection? = null
    private var pendingAuthTarget: PendingConnection? = null
    private var resumeTether = false
    private var foreground = false
    private var opening: String? = null

    private data class PendingConnection(val network: Network, val address: InetAddress, val cameraId: String)

    private val previewCaches = CameraPreviewCaches(application, viewModelScope)
    private val preferences = application.getSharedPreferences("camera-import", 0)
    private val clientId = preferences.getString("client-id", null)?.let(UUID::fromString)
        ?: UUID.randomUUID().also { preferences.edit().putString("client-id", it.toString()).apply() }

    private fun preferenceKey(name: String, forCamera: String? = cameraId.takeIf { it.isNotBlank() }): String =
        cameraPreferenceKey(name, forCamera)

    init {
        previewCaches.register(application)
        mutable.update { it.copy(destination = readCameraDestination(preferences)) }
        viewModelScope.launch {
            loadInitialCameraJobsLocked(storeLock, store, tetherJournal).onSuccess { (jobs, runs) ->
                tether.restore(runs, jobs)
                val pending = jobs.firstOrNull { it.status != CameraJobStatus.COMPLETE }
                mutable.update {
                    it.withLoadedJobs(jobs, store.unreadableJobIds.sorted(), preserveCurrentJob = false).copy(
                        preparing = false,
                        cameraId = pending?.cameraId,
                        selected = pending?.items?.map { item -> item.photo.key }?.toSet().orEmpty(),
                    )
                }
            }.onFailure { mutable.update { it.copy(preparing = false, message = R.string.camera_storage_failed) } }
        }
        viewModelScope.launch {
            tether.state.collect { value ->
                if (value.phase == CameraTetherPhase.PAUSED && mutable.value.mode == CameraMode.TETHER && mutable.value.connected) disconnect()
            }
        }
    }

    fun scan() {
        if (mutable.value.transferring || mutable.value.preparing || mutable.value.closing) return
        mutable.update { it.copy(failure = null, message = null, candidates = emptyList()) }
        connectAfterStop { connection.scan() }
    }

    fun connect(id: String) {
        if (mutable.value.transferring || mutable.value.preparing || mutable.value.closing) return
        val model = mutable.value.candidates.find { it.id == id }?.name?.let(SonyCameraModel::fromAdvertisement) ?: return
        mutable.update { it.copy(model = model) }
        connectAfterStop { connection.connect(id) }
    }

    fun prepareLegacyWifi() {
        if (mutable.value.transferring || mutable.value.preparing || mutable.value.closing) return
        mutable.update { it.copy(model = SonyCameraModel.UNKNOWN, failure = null, message = null) }
        connectAfterStop { connection.prepareLegacyWifi() }
    }

    fun useLegacyWifi() {
        if (mutable.value.transferring || mutable.value.preparing || mutable.value.closing) return
        mutable.update { it.copy(model = SonyCameraModel.UNKNOWN, failure = null, message = null) }
        connectAfterStop { connection.useLegacyWifi() }
    }

    fun connectWithWifiQr(credentials: CameraWifiQrCredentials) {
        if (mutable.value.transferring || mutable.value.preparing || mutable.value.closing) return
        val model = credentials.model?.let(SonyCameraModel::fromAdvertisement) ?: SonyCameraModel.UNKNOWN
        mutable.update { it.copy(model = model, failure = null, message = null) }
        connectAfterStop { connection.connectWithWifiCredentials(credentials.ssid, credentials.password, credentials.model) }
    }

    private fun connectAfterStop(connect: () -> Unit) {
        disconnect()
        val current = generation
        val closing = closingWork
        viewModelScope.launch {
            closing?.join()
            if (current == generation && foreground) connect()
        }
    }

    fun setMode(mode: CameraMode) {
        if (mutable.value.preparing || mutable.value.closing || mutable.value.mode == mode) return
        disconnect()
        resumeTether = false
        mutable.update { it.copy(mode = mode, failure = null, message = null) }
    }

    fun setImportMode(mode: CameraImportMode) {
        if (mutable.value.preparing || mutable.value.closing || mutable.value.transferring || mutable.value.importMode == mode) return
        preferences.edit().putString(preferenceKey("import-mode"), mode.name).apply()
        mutable.update {
            it.copy(importMode = mode, message = if (it.failure == CameraImportFailure.PHOTO_LIMIT_EXCEEDED) it.message else null)
        }
        recomputeIncrementalIfConnected()
    }

    fun setIncrementalFormat(format: CameraImportFormat) {
        if (mutable.value.transferring || mutable.value.preparing) return
        preferences.edit().putString(preferenceKey("incremental-format"), format.name).apply()
        mutable.update {
            it.copy(incrementalFormat = format, incrementalOptionsValid = if (format == CameraImportFormat.RAW) true else it.incrementalOptionsValid)
        }
        recomputeIncrementalIfConnected()
    }

    fun setIncrementalJpeg(options: CameraJPEGOptions, optionsValid: Boolean = options.isValid) {
        if (!options.isValid || mutable.value.transferring || mutable.value.preparing) return
        preferences.edit().putBoolean(preferenceKey("incremental-jpeg-adjust"), options.adjust)
            .putString(preferenceKey("incremental-jpeg-edge"), options.longEdge?.toString())
            .putInt(preferenceKey("incremental-jpeg-quality"), options.quality).apply()
        mutable.update { it.copy(incrementalJpeg = options, incrementalOptionsValid = optionsValid) }
        recomputeIncrementalScan()
    }

    fun setIncrementalOptionsValid(valid: Boolean) {
        if (!mutable.value.transferring && !mutable.value.preparing) mutable.update { it.copy(incrementalOptionsValid = valid) }
    }

    fun setIncrementalCutoff(cutoffMillis: Long?) {
        if (mutable.value.transferring || mutable.value.preparing) return
        mutable.update { it.copy(incrementalCutoffMillis = cutoffMillis) }
        recomputeIncrementalIfConnected()
    }

    fun setIncrementalIncludeUndated(include: Boolean) {
        if (mutable.value.transferring || mutable.value.preparing) return
        mutable.update { it.copy(incrementalIncludeUndated = include) }
        recomputeIncrementalIfConnected()
    }

    private fun recomputeIncrementalIfConnected() {
        if (mutable.value.importMode == CameraImportMode.INCREMENTAL && mutable.value.connected) recomputeIncrementalScan()
    }

    private fun recomputeIncrementalScan() {
        val snapshot = mutable.value
        if (snapshot.importMode != CameraImportMode.INCREMENTAL || !snapshot.connected || snapshot.listingInProgress || snapshot.cameraId == null) return
        val scan = computeCameraIncrementalScan(snapshot, snapshot.cameraId)
        mutable.update { it.copy(incrementalScan = scan) }
    }

    fun refreshIncrementalScan() {
        val snapshot = mutable.value
        if (snapshot.stage != null || snapshot.listingInProgress || snapshot.transferring || snapshot.preparing) return
        val opened = session; val info = device
        if (snapshot.importMode != CameraImportMode.INCREMENTAL || !snapshot.connected || opened == null || info == null) {
            recomputeIncrementalScan(); return
        }
        val current = generation
        if (opened is SonyLegacyImportSession) { refreshLegacyIncrementalScan(current, opened, snapshot.incrementalOwner); return }
        mutable.update { it.copy(stage = SonyCameraConnection.Stage.NETWORK, failure = null, message = null) }
        viewModelScope.launch {
            val result = listCameraPhotosLocked(sessionLock, opened, info)
            if (current != generation || !foreground) return@launch
            result.onSuccess { listing ->
                assets = listing.assets.associateBy { it.key() }
                mutable.update { it.withDirectRefreshListing(listing) }
            }.onFailure { onFailure(SonyCameraConnection.Failure.DISCONNECTED) }
        }
    }

    private fun refreshLegacyIncrementalScan(current: Int, opened: SonyLegacyImportSession, owner: String) {
        completedLegacyListingOwner = null
        mutable.update { it.copy(failure = null, message = null, listingInProgress = true, listingScannedCount = 0, listingTotalCount = 0) }
        listingWork?.cancel()
        listingWork = viewModelScope.launch {
            val handlesResult = listLegacyHandlesLocked(sessionLock, opened) {
                current == generation && !mutable.value.closing && session === opened
            } ?: return@launch
            if (current != generation || mutable.value.closing) return@launch
            handlesResult.onSuccess { handles ->
                val reversed = handles.reversed()
                assets = emptyMap(); previewCaches.cancelAndEvict()
                mutable.update { it.withLegacyRefreshCleared(reversed.size) }
                if (reversed.isNotEmpty()) runLegacyListingLoop(current, opened, reversed, owner)
            }.onFailure { error ->
                if (error is CameraMediaSession.PhotoLimitExceededException) {
                    assets = emptyMap()
                    mutable.update {
                        it.copy(
                            photos = emptyList(), listingInProgress = false, listingScannedCount = 0, listingTotalCount = 0,
                            failure = CameraImportFailure.PHOTO_LIMIT_EXCEEDED, message = R.string.camera_incremental_oversized,
                        )
                    }
                    recomputeIncrementalScan()
                } else onFailure(SonyCameraConnection.Failure.DISCONNECTED)
            }
        }
    }

    fun setTetherResume(resume: Boolean) { if (!tether.state.value.active) resumeTether = resume }
    fun confirmCardSaving(confirmed: Boolean) { if (!tether.state.value.active) mutable.update { it.copy(cardSavingConfirmed = confirmed) } }
    fun permissionDenied() { mutable.update { it.copy(message = R.string.camera_permissions) } }
    fun qrCameraPermissionDenied() {
        CameraDiagnostics.breadcrumb(stage = "qrCameraPermissionDenied", message = "Camera permission denied for QR scanner", level = "warn")
        mutable.update { it.copy(message = R.string.camera_qr_permission) }
    }
    fun qrScannerUnavailable() {
        CameraDiagnostics.breadcrumb(stage = "qrScannerUnavailable", message = "Camera QR scanner unavailable", level = "warn")
        mutable.update { it.copy(message = R.string.camera_qr_unavailable) }
    }
    fun dismissMessage() { mutable.update { it.copy(failure = null, message = null) } }

    /** 放弃全部读不出的导入记录：删除隔离日志，其待发布媒体由随后的孤儿清理回收。 */
    fun discardUnreadableLogs() {
        if (mutable.value.transferring || mutable.value.preparing || mutable.value.closing || tether.state.value.active) return
        viewModelScope.launch {
            val refreshed = discardUnreadableCameraJobsLocked(storeLock, store)
            mutable.update { state ->
                refreshed?.let { jobs -> state.withLoadedJobs(jobs, store.unreadableJobIds.sorted()) }
                    ?: state.copy(unreadableLogs = store.unreadableJobIds.sorted(), message = R.string.camera_storage_failed)
            }
            refreshed?.let { tether.refreshJobs(it) }
        }
    }

    fun setDestination(destination: CameraImportDestination) {
        if (mutable.value.transferring || mutable.value.preparing || tether.state.value.active) return
        preferences.edit().putString("destination-directory", destination.directory)
            .putString("destination-grouping", destination.grouping.name).apply()
        mutable.update { it.copy(destination = destination) }
    }

    fun toggle(photo: CameraPhoto) {
        if (mutable.value.transferring) return
        mutable.update { it.copy(selected = if (photo.key in it.selected) it.selected - photo.key else it.selected + photo.key) }
    }
    fun clearSelection() { if (!mutable.value.transferring) mutable.update { it.copy(selected = emptySet()) } }
    fun toggleSelectAll(visibleKeys: Collection<String>) {
        if (mutable.value.transferring) return
        mutable.update { it.copy(selected = toggleVisibleSelection(it.selected, visibleKeys)) }
    }
    fun selectJob(job: CameraImportJob) { if (!mutable.value.transferring && !mutable.value.preparing) mutable.update { it.copy(job = job) } }

    override fun onCandidates(items: List<CameraCandidate>) { mutable.update { it.copy(candidates = items) } }
    override fun onStage(stage: SonyCameraConnection.Stage) { mutable.update { it.copy(stage = stage, failure = null, message = null) } }
    override fun onManualWifiFallback() { mutable.update { it.copy(message = R.string.camera_ble_manual_wifi) } }
    override fun onConnected(network: Network, address: InetAddress, cameraId: String) {
        debugCameraLog("onConnected mode=${mutable.value.mode} closing=${mutable.value.closing} foreground=$foreground")
        CameraDiagnostics.breadcrumb(
            stage = "networkConnected", message = "Camera Wi-Fi network ready",
            context = mapOf("mode" to mutable.value.mode.name, "closing" to mutable.value.closing.toString(), "foreground" to foreground.toString()),
        )
        if (mutable.value.closing) return
        if (!foreground) { pendingConnected = PendingConnection(network, address, cameraId); return }
        pendingConnected = null
        startConnectedSession(network, address, cameraId)
    }

    private fun startConnectedSession(network: Network, address: InetAddress, cameraId: String) {
        if (mutable.value.closing || !foreground) return
        val current = generation
        val targetMode = mutable.value.mode
        mutable.update { it.copy(stage = SonyCameraConnection.Stage.NETWORK, accessAuth = null, message = null) }
        connectionWork = viewModelScope.launch {
            var pendingDirectTether: SonyTetherSession? = null
            val resolution = resolveConnectedCameraSession(
                network = network, address = address, cameraId = cameraId, clientId = clientId,
                targetMode = targetMode, authStore = authStore,
                isCancelled = { current != generation || !foreground || mutable.value.closing },
                onImportSessionOpened = { opened ->
                    withContext(Dispatchers.Main.immediate) {
                        if (current != generation || !foreground) throw IOException("Stale camera connection")
                        session = opened
                    }
                },
                onDirectTetherOpened = { remote -> pendingDirectTether = remote },
            )
            if (current != generation || !foreground || mutable.value.closing) {
                (resolution as? CameraAuthResolution.Direct)?.importSession?.session?.close()
                (resolution as? CameraAuthResolution.SshConnected)?.tunnel?.close()
                pendingDirectTether?.close()
                return@launch
            }
            applyConnectedResolution(resolution, current, network, address, cameraId, targetMode, pendingDirectTether)
        }
    }

    private suspend fun applyConnectedResolution(
        resolution: CameraAuthResolution,
        current: Int,
        network: Network,
        address: InetAddress,
        cameraId: String,
        targetMode: CameraMode,
        pendingDirectTether: SonyTetherSession?,
    ) {
        recordSessionResolutionBreadcrumb(resolution, targetMode)
        when (resolution) {
            is CameraAuthResolution.Direct -> {
                if (targetMode == CameraMode.IMPORT) {
                    val connected = resolution.importSession ?: return onFailure(SonyCameraConnection.Failure.DISCONNECTED)
                    finishImportConnect(connected, cameraId)
                } else startDirectTether(network, address, cameraId, pendingDirectTether)
            }
            is CameraAuthResolution.SshConnected -> {
                val tunnel = resolution.tunnel
                sshTunnel?.close(); sshTunnel = tunnel
                if (targetMode == CameraMode.IMPORT) openImportAndPublish(current, tunnel.socketFactory(), address, cameraId, initializeRemote = true)
                else startSshTether(tunnel, address, cameraId)
            }
            is CameraAuthResolution.PromptAuth -> {
                pendingAuthTarget = PendingConnection(network, address, cameraId)
                mutable.update { it.copy(stage = null, accessAuth = resolution.prompt, message = null) }
            }
            is CameraAuthResolution.Failed -> {
                pendingDirectTether?.close()
                onFailure(resolution.failure)
            }
        }
    }

    private fun startDirectTether(network: Network, address: InetAddress, cameraId: String, initialRemote: SonyTetherSession?) {
        this@CameraImportViewModel.cameraId = cameraId
        mutable.update { it.copy(stage = null, connected = true, cameraId = cameraId, accessAuth = null) }
        tether.start(
            socketFactory = network.socketFactory, address = address, clientId = clientId, model = mutable.value.model,
            cameraId = cameraId, destination = mutable.value.destination, resume = resumeTether,
            cardSavingConfirmed = mutable.value.cardSavingConfirmed,
            openLiveConnection = { url -> network.openConnection(url) as java.net.HttpURLConnection },
            initialRemote = initialRemote,
        )
    }

    private fun startSshTether(tunnel: SonySshTunnel, address: InetAddress, cameraId: String) {
        this@CameraImportViewModel.cameraId = cameraId
        mutable.update { it.copy(stage = null, connected = true, cameraId = cameraId, accessAuth = null) }
        tether.start(
            socketFactory = tunnel.socketFactory(), address = address, clientId = clientId, model = mutable.value.model,
            cameraId = cameraId, destination = mutable.value.destination, resume = resumeTether,
            cardSavingConfirmed = mutable.value.cardSavingConfirmed, openLiveStream = { url -> tunnel.openLiveViewStream(url) },
        )
    }

    fun submitAccessAuth(user: String, password: String) {
        val snapshot = mutable.value
        val prompt = snapshot.accessAuth ?: return
        val target = pendingAuthTarget ?: return
        if (snapshot.closing || !foreground || prompt.submitting) return
        val trimmedUser = user.trim()
        if (trimmedUser.isEmpty() || password.isEmpty()) {
            mutable.update { it.copy(accessAuth = prompt.copy(submitting = false, errorMessage = R.string.camera_auth_failed)) }
            return
        }
        val current = generation
        val targetMode = snapshot.mode
        mutable.update { it.copy(stage = null, message = null, accessAuth = prompt.copy(submitting = true, errorMessage = null)) }
        connectionWork = viewModelScope.launch {
            val authResult = executeSshAuthSubmit(
                address = target.address, rawSocketFactory = target.network.socketFactory, cameraId = target.cameraId,
                username = trimmedUser, password = password, expectedFingerprint = prompt.fingerprint,
                authStore = authStore, isCancelled = { current != generation || !foreground || mutable.value.closing },
            )
            if (current != generation || !foreground || mutable.value.closing) {
                authResult.getOrNull()?.close()
                return@launch
            }
            authResult.onSuccess { tunnel ->
                sshTunnel?.close(); sshTunnel = tunnel; pendingAuthTarget = null
                mutable.update { it.copy(accessAuth = null) }
                if (targetMode == CameraMode.IMPORT) {
                    mutable.update { it.copy(stage = SonyCameraConnection.Stage.NETWORK) }
                    openImportAndPublish(current, tunnel.socketFactory(), target.address, target.cameraId, initializeRemote = true)
                } else startSshTether(tunnel, target.address, target.cameraId)
            }.onFailure { error ->
                val updatedPrompt = updatePromptForAuthFailure(error, mutable.value.accessAuth, prompt, trimmedUser)
                if (updatedPrompt != null) mutable.update { it.copy(accessAuth = updatedPrompt) }
                else onFailure(SonyCameraConnection.Failure.DISCONNECTED)
            }
        }
    }

    fun forgetAccessAuth() {
        val activePrompt = mutable.value.accessAuth ?: return
        if (activePrompt.submitting) return
        val targetId = pendingAuthTarget?.cameraId ?: activePrompt.cameraId
        mutable.update { state ->
            state.copy(accessAuth = state.accessAuth?.copy(initialUser = "", hasSavedCredentials = false, errorMessage = null))
        }
        viewModelScope.launch(Dispatchers.IO) { authStore.delete(targetId) }
    }

    fun cancelAccessAuth() {
        if (mutable.value.accessAuth?.submitting == true) return
        disconnect()
        mutable.update { it.copy(accessAuth = null, message = null) }
    }

    fun connectImport(factory: SocketFactory, address: InetAddress, cameraId: String, initializeRemote: Boolean = false) {
        if (mutable.value.closing || !foreground) return
        debugCameraLog("connectImport start")
        val current = generation
        mutable.update { it.copy(stage = SonyCameraConnection.Stage.NETWORK) }
        connectionWork = viewModelScope.launch { openImportAndPublish(current, factory, address, cameraId, initializeRemote) }
    }

    private suspend fun openImportAndPublish(
        current: Int,
        factory: SocketFactory,
        address: InetAddress,
        cameraId: String,
        initializeRemote: Boolean,
    ) {
        val result = openImportSessionResult(factory, address, clientId, initializeRemote) { opened ->
            withContext(Dispatchers.Main.immediate) {
                if (current != generation || !foreground) throw IOException("Stale camera connection")
                session = opened
            }
        }
        if (current != generation || !foreground || mutable.value.closing) {
            result.getOrNull()?.session?.close()
            return
        }
        result.onSuccess { connected -> finishImportConnect(connected, cameraId) }
            .onFailure { error -> onFailure(mapOpenImportFailure(error, initializeRemote)) }
    }

    private fun finishImportConnect(connected: ConnectedCameraImport, cameraId: String) {
        val pendingHandles = connected.pendingLegacyHandles
        recordImportConnectedBreadcrumb(connected)
        device = connected.device
        this@CameraImportViewModel.cameraId = cameraId
        assets = connected.listing.assets.associateBy { it.key() }
        completedLegacyListingOwner = null
        val owner = UUID.randomUUID().toString()
        val settings = readCameraIncrementalSettings(preferences, cameraId)
        val current = generation
        mutable.update {
            it.copy(accessAuth = null).withConnectedListing(
                cameraId = cameraId, opened = connected.session, info = connected.device, listing = connected.listing,
                owner = owner, mode = settings.mode, format = settings.format, jpeg = settings.jpeg,
                pendingLegacyTotal = pendingHandles.size,
            )
        }
        startImportHeartbeat(current)
        if (pendingHandles.isNotEmpty() && connected.session is SonyLegacyImportSession) {
            listingWork?.cancel()
            listingWork = viewModelScope.launch { runLegacyListingLoop(current, connected.session, pendingHandles, owner) }
        }
    }

    private suspend fun runLegacyListingLoop(current: Int, opened: SonyLegacyImportSession, handles: List<Int>, owner: String) {
        runCameraLegacyListingBatches(
            opened = opened, handles = handles, owner = owner, sessionLock = sessionLock,
            isActive = { current == generation && !mutable.value.closing && session === opened },
            isPausedForTransfer = { !foreground || mutable.value.transferring },
            onBatchDiscovered = { snapshotMap, sorted, offset, done ->
                assets = snapshotMap
                if (done) completedLegacyListingOwner = owner
                mutable.update { it.withLegacyBatchDiscovered(owner, snapshotMap, sorted, offset, handles.size, done) }
            },
            onFailure = ::onFailure,
        )
    }

    private fun startImportHeartbeat(current: Int) {
        heartbeat?.cancel()
        heartbeat = viewModelScope.launch {
            while (true) {
                delay(CAMERA_IMPORT_HEARTBEAT_MS)
                if (current != generation || !mutable.value.connected || mutable.value.mode != CameraMode.IMPORT) return@launch
                val alive = withContext(Dispatchers.IO) {
                    if (!sessionLock.tryLock()) return@withContext true
                    try { current != generation || pingCameraSession(session) } finally { sessionLock.unlock() }
                }
                if (!alive && current == generation) {
                    debugCameraLog("import heartbeat failed")
                    CameraDiagnostics.failure(stage = "importHeartbeat", reason = "DISCONNECTED")
                    onFailure(SonyCameraConnection.Failure.DISCONNECTED)
                    return@launch
                }
            }
        }
    }

    override fun onFailure(reason: SonyCameraConnection.Failure) {
        CameraDiagnostics.breadcrumb(stage = "cameraFailureUi", message = "Presenting camera connection failure", level = "warn", context = mapOf("reason" to reason.name))
        val message = cameraFailureMessage(reason)
        disconnect()
        mutable.update { it.copy(message = message) }
    }

    fun disconnect() {
        generation++; heartbeat?.cancel(); heartbeat = null
        val oldListing = listingWork; listingWork?.cancel(); listingWork = null
        completedLegacyListingOwner = null; pendingConnected = null; pendingAuthTarget = null
        permit?.cancel(); tether.stop(); session?.close(); session = null; device = null; assets = emptyMap()
        previewCaches.cancelAndEvict()
        val oldTunnel = sshTunnel; sshTunnel = null
        val prior = closingWork; val oldTransfer = transfer; val oldPreparation = importPreparation; val oldConnection = connectionWork
        mutable.update {
            it.copy(
                stage = null, connected = false, listingInProgress = false, listingScannedCount = 0,
                listingTotalCount = 0, closing = true, hardwareIdentity = null, failure = null, accessAuth = null,
            )
        }
        closingWork = viewModelScope.launch {
            prior?.join(); oldListing?.join(); oldTransfer?.join(); oldPreparation?.join(); oldConnection?.join()
            tether.join()
            withContext(Dispatchers.IO) { runCatching { oldTunnel?.close() } }
            connection.close()
            mutable.update { it.copy(closing = false) }
        }
    }

    fun onForeground() {
        foreground = true
        debugCameraLog("onForeground stage=${mutable.value.stage} hasPending=${pendingConnected != null}")
        val deferred = pendingConnected
        val snapshot = mutable.value
        if (deferred != null && !snapshot.closing && !snapshot.connected && snapshot.accessAuth == null) {
            pendingConnected = null
            startConnectedSession(deferred.network, deferred.address, deferred.cameraId)
        }
    }

    fun onBackground() {
        debugCameraLog("onBackground stage=${mutable.value.stage} connected=${mutable.value.connected}")
        foreground = false
        if (shouldStopCameraOnBackground(
                state = mutable.value, hasActiveImportPreparation = importPreparation?.isActive == true,
                hasActiveConnectionWork = connectionWork?.isActive == true, tetherActive = tether.state.value.active,
            )
        ) stop()
    }

    fun stop() { disconnect(); mutable.update { it.copy(message = R.string.camera_paused) } }

    fun startImport() {
        val snapshot = mutable.value
        if (snapshot.mode != CameraMode.IMPORT || snapshot.closing || !foreground || !snapshot.connected || snapshot.transferring ||
            snapshot.preparing || snapshot.stage != null) return
        snapshot.resumableIncrementalJob?.let { runQueue(it, resuming = true); return }
        val scan = snapshot.incrementalScan.takeIf { snapshot.importMode == CameraImportMode.INCREMENTAL }
        if (snapshot.importMode == CameraImportMode.INCREMENTAL &&
            (snapshot.listingInProgress || scan == null || scan.needsCutoffConfirmation || !snapshot.incrementalOptionsValid)) return
        val photos = scan?.assets ?: snapshot.photos.filter { it.key in snapshot.selected }
        if (photos.isEmpty()) return
        if (snapshot.importMode == CameraImportMode.MANUAL && snapshot.incrementalJpeg.adjust &&
            !snapshot.incrementalOptionsValid && photos.any { !it.raw }) return
        val incremental = scan?.let {
            CameraIncrementalPlan(
                snapshot.incrementalFormat, snapshot.incrementalJpeg, customCutoffMillis = snapshot.incrementalCutoffMillis,
                includeUndated = snapshot.incrementalIncludeUndated, sessionOwner = snapshot.incrementalOwner, checkpoints = it.nextCheckpoints,
            )
        }
        val manualJpeg = if (incremental == null) snapshot.incrementalJpeg.takeIf { it.adjust } else null
        val selectedCamera = cameraId; val hardwareIdentity = device?.let(CameraHardwareIdentity::read); val current = generation
        mutable.update { it.copy(preparing = true, message = null) }
        importPreparation = viewModelScope.launch {
            try {
                val result = createCameraImportJobLocked(
                    storeLock, store, selectedCamera, photos, snapshot.destination,
                    incremental, hardwareIdentity, snapshot.incrementalOwner, manualJpeg,
                )
                result.onSuccess { job ->
                    if (!foreground || current != generation) {
                        val (paused, saveFailed) = savePausedCameraJobLocked(storeLock, store, job)
                        updateJob(paused)
                        mutable.update { it.copy(message = if (saveFailed) R.string.camera_storage_failed else it.message ?: R.string.camera_paused) }
                    } else { updateJob(job); runQueue(job) }
                }.onFailure { mutable.update { it.copy(message = R.string.camera_storage_failed) } }
            } finally { importPreparation = null; mutable.update { it.copy(preparing = false) } }
        }
    }

    fun resume(keepJpegOriginals: Boolean = false) {
        val snapshot = mutable.value
        if (!snapshot.preparing && !snapshot.listingInProgress) snapshot.job?.let { runQueue(it, resuming = true, keepJpegOriginals = keepJpegOriginals) }
    }

    fun skipFailed() {
        val snapshot = mutable.value; val job = snapshot.job ?: return
        if (snapshot.preparing || snapshot.transferring || snapshot.closing || job.items.none { it.canSkip }) return
        mutable.update { it.copy(preparing = true, message = null) }
        viewModelScope.launch {
            try {
                skipFailedCameraItemsLocked(storeLock, store, job).onSuccess { updated ->
                    updateJob(updated)
                    if (updated.committed && updated.incremental != null &&
                        mutable.value.connected && mutable.value.incrementalOwner == snapshot.incrementalOwner) {
                        recomputeIncrementalScan()
                    }
                }.onFailure { mutable.update { it.copy(message = R.string.camera_storage_failed) } }
            } finally { mutable.update { it.copy(preparing = false) } }
        }
    }

    private fun runQueue(job: CameraImportJob, resuming: Boolean = false, keepJpegOriginals: Boolean = false) {
        val snapshot = mutable.value
        if (snapshot.mode != CameraMode.IMPORT || snapshot.closing || !foreground || snapshot.transferring ||
            snapshot.stage != null || job.status == CameraJobStatus.COMPLETE) return
        val opened = session; val info = device
        if (opened == null || info == null) {
            updateJob(job.copy(status = CameraJobStatus.PAUSED)); mutable.update { it.copy(message = R.string.camera_disconnected) }; return
        }
        if (!job.matchesCamera(cameraId, CameraHardwareIdentity.read(info))) {
            mutable.update { it.copy(message = R.string.camera_source_changed) }; return
        }
        val listed = assets
        val reuseListedOnResume = resuming && opened is SonyLegacyImportSession && !snapshot.listingInProgress &&
            completedLegacyListingOwner == snapshot.incrementalOwner && listed.isNotEmpty()
        if (reuseListedOnResume) completedLegacyListingOwner = null
        val allowed = CameraTransferPermit(); permit = allowed
        mutable.update { it.copy(transferring = true, job = job, message = null, currentKey = null, currentBytes = 0, inFlightBytes = emptyMap()) }
        transfer = viewModelScope.launch {
            val result = runCameraImportQueueLocked(
                application = getApplication(), storeLock = storeLock, sessionLock = sessionLock, store = store,
                opened = opened, info = info, job = job, listed = listed, owner = snapshot.incrementalOwner,
                allowed = allowed, resuming = resuming, reuseListedOnResume = reuseListedOnResume, keepJpegOriginals = keepJpegOriginals,
                onListed = { current, limitExceeded ->
                    withContext(Dispatchers.Main.immediate) {
                        allowed.check(); assets = current; previewCaches.large.evictAll()
                        mutable.update { it.withQueueListing(current, limitExceeded) }
                    }
                },
                onProgress = { key, bytes -> mutable.update { it.withTransferProgress(key, bytes) } },
                onJob = ::updateJob,
            )
            mutable.update { it.withQueueResult(result, snapshot.incrementalOwner) }
            permit = null
            mutable.update {
                it.copy(
                    transferring = false, currentKey = null, currentBytes = 0, inFlightBytes = emptyMap(),
                    message = if (result.sourceChanged) R.string.camera_source_changed
                    else if (result.failure != null) it.message ?: R.string.camera_transfer_failed else it.message,
                )
            }
            if (result.shouldDisconnect) disconnect()
        }
    }

    suspend fun preview(photo: CameraPhoto, large: Boolean): Bitmap? {
        val asset = assets[photo.key] ?: return null
        return fetchAndDecodeCameraPreview(
            asset = asset, cameraId = cameraId, large = large, generation = generation,
            currentGeneration = { generation }, isTransferring = { mutable.value.transferring },
            caches = previewCaches, sessionLock = sessionLock, scope = viewModelScope,
            fetchPreviewBytes = { session?.preview(asset, large) },
            onDisconnected = { onFailure(SonyCameraConnection.Failure.DISCONNECTED) },
        )
    }

    fun cancelOpening() { if (opening != null) { opening = null; mutable.update { it.copy(preparing = false) } } }

    fun openSaved(onReady: (List<Uri>) -> Unit) {
        val job = mutable.value.job ?: return
        if (mutable.value.preparing || mutable.value.transferring) return
        val request = UUID.randomUUID().toString(); opening = request
        mutable.update { it.copy(preparing = true, message = null) }
        viewModelScope.launch {
            executeOpenSaved(
                jobId = job.id, request = request, currentOpening = { opening }, currentJobId = { mutable.value.job?.id },
                clearOpening = { opening = null }, resetPreparing = { mutable.update { it.copy(preparing = false) } },
                loadUris = { loadSavedCameraJobUris(storeLock, store, job) },
                onRefreshed = ::updateJob, onReady = onReady,
                onError = { error ->
                    mutable.update {
                        it.copy(message = if (error is CameraLocalSourceChanged) R.string.camera_local_source_changed else R.string.camera_source_missing)
                    }
                },
            )
        }
    }

    private fun updateJob(job: CameraImportJob) { mutable.update { it.withUpdatedJob(job) } }

    fun openTetherSaved(photo: CameraTetherSaved, onReady: (List<Uri>) -> Unit) {
        if (mutable.value.preparing) return
        disconnect()
        val current = generation; val closing = closingWork
        mutable.update { it.copy(preparing = true) }
        viewModelScope.launch {
            executeOpenTetherSaved(
                resetPreparing = { mutable.update { it.copy(preparing = false) } },
                loadUris = { closing?.join(); loadSavedTetherPhotoUri(storeLock, store, tether, photo) },
                canDeliver = { current == generation && foreground }, onReady = onReady,
                onError = { mutable.update { it.copy(message = R.string.camera_source_missing) } },
            )
        }
    }

    suspend fun inspectTransferCacheBytes(): Long = withContext(Dispatchers.IO) {
        SettingsCacheCleaner.inspectCameraTransferCacheBytes(getApplication<Application>().cacheDir)
    }

    suspend fun clearTransferCache(): Long? = withContext(Dispatchers.IO) {
        if (mutable.value.transferring || mutable.value.preparing || mutable.value.closing || tether.state.value.active) return@withContext null
        storeLock.withLock {
            if (mutable.value.transferring || mutable.value.preparing || mutable.value.closing || tether.state.value.active) return@withLock null
            clearTransferCacheLocked(getApplication<Application>().cacheDir, previewCaches)
        }
    }

    suspend fun inspectOriginals(): CameraOriginalsSummary? = withContext(Dispatchers.IO) {
        storeLock.withLock { runCatching { CameraOriginalsRetention.inspect(importsDirectory) }.getOrNull() }
    }

    suspend fun pendingOriginalsCleanup(): CameraOriginalsSummary? = withContext(Dispatchers.IO) {
        storeLock.withLock { runCatching { CameraOriginalsRetention.pendingExported(importsDirectory, tetherRunsDirectory) }.getOrNull() }
    }

    suspend fun pruneOriginals(): CameraOriginalsSummary? = withContext(Dispatchers.IO) {
        storeLock.withLock {
            runCatching {
                val (freed, jobs) = pruneOriginalsAndReloadJobs(importsDirectory, tetherRunsDirectory, store, tether)
                mutable.update { current -> current.withLoadedJobs(jobs, store.unreadableJobIds.sorted()) }
                freed
            }.getOrNull()
        }
    }

    override fun onCleared() {
        previewCaches.unregister(getApplication())
        generation++; pendingConnected = null; pendingAuthTarget = null
        listingWork?.cancel(); listingWork = null
        previewCaches.cancelAndEvict()
        permit?.cancel(); tether.stop(); session?.close()
        val lingeringTunnel = sshTunnel; sshTunnel = null
        Handler(Looper.getMainLooper()).postDelayed({ runCatching { lingeringTunnel?.close() }; connection.close() }, 2_100)
        super.onCleared()
    }
}
