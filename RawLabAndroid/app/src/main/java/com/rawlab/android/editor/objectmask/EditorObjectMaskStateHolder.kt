package com.rawlab.android.editor.objectmask

import android.content.Context
import android.util.Log
import com.rawlab.android.R
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorDocumentSession
import com.rawlab.android.editor.EditorSessionEvent
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.SubjectMaskNotice
import com.rawlab.android.engine.AiModelException
import com.rawlab.android.engine.AiModelFailure
import com.rawlab.android.engine.ObjectMaskEngine
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.RasterMask
import com.rawlab.android.settings.SubjectMaskLensMark
import com.rawlab.android.settings.freeRasterBudget
import com.rawlab.android.settings.hasRoomForObjectMask
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Job
import kotlinx.coroutines.async
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

private const val OBJECT_HOLDER_TAG = "RawLabObjectMask"
private const val SLOW_HINT_DELAY_MS = 200L
private const val PAN_TIP_HIDDEN_KEY = "rawlab.objectPanTipHidden"

private val EditorState.maskToolOpen: Boolean
    get() = draft?.group == AdjustmentGroup.LOCAL_MASKS && !edits.isHDREditing

private fun megabytes(bytes: Long): Int = ((bytes + 500_000) / 1_000_000).toInt()

/**
 * 「选择物体」编辑器状态持有者。除模型下载进度与后台识别回调外，状态读写都在主线程进行。
 * 与 [ObjectSelectState] 与 [ObjectMaskRunner] 协作，满足跨端规则 C1–C14。
 */
internal class EditorObjectMaskStateHolder(
    private val session: EditorDocumentSession,
    private val maskWriter: DetectedMaskWriter,
    private val colorEyedropper: MutableStateFlow<Boolean>,
    private val onOverlayChanged: () -> Unit,
    private val dismissSubjectNotice: () -> Unit,
    private val isSubjectDetecting: () -> Boolean,
    private val subjectEngineProvider: suspend () -> SubjectMaskEngine? = { null },
    private val subjectLevelProvider: () -> SubjectLevel = { SubjectLevel.BALANCED },
) {
    private val scope get() = session.scope
    private val dependencies get() = session.dependencies
    private val preferences get() = session.storage.appContext.getSharedPreferences("editor", Context.MODE_PRIVATE)

    private val ruleState = ObjectSelectState()
    private val mutableState = MutableStateFlow(ObjectSelectUiState())
    val state: StateFlow<ObjectSelectUiState> = mutableState.asStateFlow()

    /** 当前要盖在照片上的临时物体选区，工具关闭或尚未出选区时为 null。 */
    @Volatile var activeSelectionRaster: RasterMask? = null
        private set

    /** 工具打开着，照片上别的图层的区域都不画。 */
    var ownsOverlay = false
        private set

    val canStepBack: Boolean get() = ruleState.canStepBack

    private var runner: ObjectMaskRunner? = null
    private var openedRevision: Long? = null
    private var slow = false
    private var slowJob: Job? = null
    private var writeJob: Job? = null
    private var downloadJob: Job? = null
    private var lastOverlayGeometry: GeometrySettings? = null

    private val engineTask = scope.async(dependencies.ioDispatcher, CoroutineStart.LAZY) {
        runCatching {
            val subjectEngine = subjectEngineProvider()
            dependencies.objectEngineFactory(subjectEngine, subjectLevelProvider).also { engine ->
                val sizeMb = megabytes(engine.downloadBytes)
                mutableState.update { it.copy(megabytes = sizeMb) }
                scope.launch { engine.finishUpgrade() }
            }
        }.onFailure { Log.w(OBJECT_HOLDER_TAG, "The object mask engine is unavailable", it) }.getOrNull()
    }

    init {
        scope.launch {
            session.state.map { state -> state.photo.takeIf { state.maskToolOpen } }.distinctUntilChanged().collect { photo ->
                if (photo == null) {
                    leave()
                } else {
                    refreshAvailability()
                }
            }
        }
        scope.launch {
            session.events.collect { event ->
                when (event) {
                    is EditorSessionEvent.SourceChanged -> leave()
                    is EditorSessionEvent.BackgroundRequested -> onBackground()
                    else -> Unit
                }
            }
        }
        scope.launch {
            session.state.collect { current ->
                if (!ruleState.isOpen) return@collect
                if (!current.maskToolOpen) {
                    leave()
                    return@collect
                }
                val photo = currentPhoto(current) ?: return@collect
                // 换照片时直接 leave，仅同一照片内镜头或 X3F 模式变化才走 photoChanged（C3）。
                if (openedRevision != null && photo.revision != openedRevision) {
                    leave()
                    return@collect
                }
                changeState { it.photoChanged(photo) }
                if (lastOverlayGeometry != current.visibleEdits.geometry) {
                    lastOverlayGeometry = current.visibleEdits.geometry
                    if (activeSelectionRaster != null) onOverlayChanged()
                }
            }
        }
        scope.launch {
            colorEyedropper.collect { enabled ->
                // 打开其他画布工具视为取消本次选择，但不断开后台模型下载（C3 / C9）。
                if (enabled && ruleState.isOpen) closeWithoutStoppingDownload()
            }
        }
    }

    fun open() {
        val current = session.state.value
        val draft = current.draft ?: return
        if (!current.maskToolOpen || !current.controlsEnabled || isSubjectDetecting()) return
        if (!mutableState.value.available || ruleState.isOpen) return
        val photo = currentPhoto(current) ?: return
        colorEyedropper.value = false
        dismissSubjectNotice()
        session.actions.clearMaskLayerIsolation()
        val hasRoom = draft.value.localMasks.hasRoomForObjectMask
        mutableState.update { it.copy(panTipOpen = !preferences.getBoolean(PAN_TIP_HIDDEN_KEY, false)) }
        changeState { it.open(photo, hasRoom = hasRoom) }
    }

    /** 关掉「怎样移动照片」的提示，下次打开工具时再出现；[forever] 时记在这台设备上，以后都不出现。 */
    fun closePanTip(forever: Boolean) {
        if (forever) preferences.edit().putBoolean(PAN_TIP_HIDDEN_KEY, true).apply()
        mutableState.update { it.copy(panTipOpen = false) }
    }

    fun draw(box: ObjectBox) {
        if (!ruleState.isOpen) return
        changeState { it.draw(box) }
    }

    fun click(x: Double, y: Double, hit: Int? = null) {
        if (!ruleState.isOpen) return
        changeState { it.click(x, y, hit) }
    }

    fun setDrag(drag: ObjectDrag?) {
        mutableState.update { if (it.isOpen) it.copy(drag = drag) else it.copy(drag = null) }
    }

    fun stepBack() {
        if (!ruleState.canStepBack) return
        changeState { it.stepBack() }
    }

    fun finish() {
        if (!ruleState.canFinish) return
        changeState { it.finish() }
    }

    /** 「取消」按钮。下载中点击取消同时停止下载（C9）。 */
    fun cancel() {
        if (!ruleState.isOpen) return
        if (mutableState.value.download != null) cancelDownload()
        mutableState.update { it.copy(drag = null, meteredPrompt = false, downloadFailure = null) }
        changeState { it.cancel() }
    }

    /** 返回键：先取消正在进行的拖动，否则取消工具。 */
    fun back() {
        if (mutableState.value.drag != null) {
            setDrag(null)
            return
        }
        cancel()
    }

    /** 切换其他画布工具时关闭工具，但保留进行中的模型下载。 */
    fun closeWithoutStoppingDownload() {
        if (!ruleState.isOpen) return
        mutableState.update { it.copy(drag = null) }
        changeState { it.cancel() }
    }

    fun leave() {
        writeJob?.cancel()
        writeJob = null
        mutableState.update { it.copy(drag = null, meteredPrompt = false, downloadFailure = null) }
        changeState { it.leave() }
    }

    fun onBackground() {
        writeJob?.cancel()
        writeJob = null
        changeState { it.suspend() }
    }

    fun onForeground() {
        changeState { it.resume() }
    }

    fun onMemoryPressure(inForeground: Boolean) {
        if (!ruleState.isOpen) {
            changeState { it.releaseClosedSession() }
            return
        }
        // 每次退到后台都会收到这个信号。[onBackground] 已经停下并放掉模型，关掉工具只会丢掉步骤和按下的「完成」（C12）。
        if (!inForeground) return
        writeJob?.cancel()
        writeJob = null
        changeState { it.suspend() + it.resume() }
    }

    fun download() {
        val ui = mutableState.value
        if (!ui.isOpen || ui.hint != ObjectSelectState.Hint.ModelMissing || ui.download != null) return
        if (!ui.meteredPrompt && dependencies.networkMetered()) {
            mutableState.update { it.copy(meteredPrompt = true, downloadFailure = null) }
            return
        }
        val meteredAccepted = ui.meteredPrompt
        mutableState.update {
            it.copy(
                download = ObjectModelDownload(0, it.megabytes.coerceAtLeast(1)),
                downloadFailure = null,
                damagedModel = false,
            )
        }
        downloadJob = scope.launch {
            val failure = fetchModel(meteredAccepted)
            mutableState.update { it.copy(download = null) }
            if (failure == null) {
                mutableState.update { it.copy(meteredPrompt = false, damagedModel = false, downloadFailure = null) }
                engineTask.await()?.clearDamagedFlag()
                changeState { it.modelInstalled() }
            } else {
                mutableState.update {
                    it.copy(
                        downloadFailure = failure,
                        meteredPrompt = dependencies.networkMetered(),
                    )
                }
            }
        }
    }

    fun cancelDownload() {
        if (mutableState.value.download == null) return
        downloadJob?.cancel()
        downloadJob = null
        mutableState.update { it.copy(download = null) }
    }

    suspend fun modelBytes(): Long = engineTask.await()?.modelBytes() ?: 0L

    /** 设置页删除全部模型前等待物体后台线程彻底关闭会话与退出精修。 */
    suspend fun awaitBackendIdle() {
        val wasOpen = ruleState.isOpen
        if (wasOpen) changeState { it.leave() }
        else if (runner != null) changeState { it.leave() }
        runner?.awaitQueueIdle()
    }

    suspend fun removeModel() {
        if (mutableState.value.busy) return
        awaitBackendIdle()
        engineTask.await()?.removeModel()
    }

    fun onCleared() {
        slowJob?.cancel()
        writeJob?.cancel()
        downloadJob?.cancel()
        activeSelectionRaster = null
        runner?.shutdown()
        runner = null
    }

    private suspend fun refreshAvailability() {
        val engine = engineTask.await() ?: return
        val supported = engine.isSupported()
        if (supported) {
            mutableState.update { it.copy(available = true, megabytes = megabytes(engine.downloadBytes)) }
        }
    }

    private fun currentPhoto(state: EditorState = session.state.value): ObjectMaskPhoto? {
        val photo = state.photo ?: return null
        val edits = state.visibleEdits
        return ObjectMaskPhoto(
            revision = session.sourceRevision,
            lens = SubjectMaskLensMark(edits, photo.isX3f),
            x3fMode = edits.x3fMode,
        )
    }

    private fun completedEngine(): ObjectMaskEngine? =
        if (engineTask.isCompleted && !engineTask.isCancelled) runCatching { engineTask.getCompleted() }.getOrNull() else null

    private fun changeState(change: (ObjectSelectState) -> List<ObjectSelectState.Effect>) {
        val wasOpen = ruleState.isOpen
        val prevSelection = ruleState.selection?.raster
        val effects = change(ruleState)
        if (wasOpen && !ruleState.isOpen) completedEngine()?.clearDamagedFlag()
        openedRevision = if (ruleState.isOpen) session.sourceRevision else null
        val nextSelection = if (ruleState.isOpen) ruleState.selection?.raster else null
        activeSelectionRaster = nextSelection
        val ownedOverlay = ownsOverlay
        ownsOverlay = ruleState.isOpen
        updateSlowTimer()
        syncUiState()
        if (prevSelection != nextSelection || ownedOverlay != ownsOverlay) {
            lastOverlayGeometry = if (nextSelection != null) session.state.value.visibleEdits.geometry else null
            onOverlayChanged()
        }
        for (effect in effects) perform(effect)
    }

    private fun syncUiState() {
        val damaged = completedEngine()?.damagedOnVerify == true
        mutableState.update { current ->
            val hint = ruleState.hint(slow)
            current.copy(
                isOpen = ruleState.isOpen,
                isFinishing = ruleState.isFinishing,
                canStepBack = ruleState.canStepBack,
                canFinish = ruleState.canFinish,
                hint = hint,
                closedNotice = if (ruleState.isOpen) null else ruleState.notice,
                prompt = ruleState.prompt,
                drag = if (ruleState.isOpen) current.drag else null,
                damagedModel = if (hint == ObjectSelectState.Hint.ModelMissing) damaged else false,
                meteredPrompt = if (hint == ObjectSelectState.Hint.ModelMissing) current.meteredPrompt else false,
                downloadFailure = if (hint == ObjectSelectState.Hint.ModelMissing) current.downloadFailure else null,
            )
        }
    }

    private fun updateSlowTimer() {
        if (!ruleState.isFinding) {
            slowJob?.cancel()
            slowJob = null
            if (slow) slow = false
            return
        }
        // C8：继续点击时不重启 0.2 s 计时器。
        if (slowJob != null) return
        slowJob = scope.launch {
            delay(SLOW_HINT_DELAY_MS)
            slow = true
            syncUiState()
        }
    }

    private fun perform(effect: ObjectSelectState.Effect) {
        if (effect is ObjectSelectState.Effect.Write) {
            writeObject(effect.ticket, effect.selection)
            return
        }
        val activeRunner = runner
        if (activeRunner != null) {
            runEffect(activeRunner, effect)
            return
        }
        scope.launch {
            val engine = engineTask.await() ?: return@launch
            val ensured = runner ?: ObjectMaskRunner(
                core = engine,
                mainDelivery = dependencies.mainDelivery,
                settleDelayMs = dependencies.objectSettleDelayMs,
            ) { change -> changeState(change) }.also { runner = it }
            runEffect(ensured, effect)
        }
    }

    private fun runEffect(activeRunner: ObjectMaskRunner, effect: ObjectSelectState.Effect) {
        val free = session.state.value.draft?.value?.localMasks?.freeRasterBudget
            ?: com.rawlab.android.settings.RasterMaskBudget(RasterMask.MAX_STACK_PIXELS, RasterMask.MAX_STACK_DATA_CHARS)
        activeRunner.perform(effect, picture = pictureProvider, free = free)
    }

    private val pictureProvider = ObjectMaskRunner.PictureProvider { request, deliver ->
        val current = session.state.value
        val photo = current.photo
        if (photo == null) {
            deliver(Result.failure(ObjectMaskException(ObjectMaskFailure.FAILED, "No active photo")))
            return@PictureProvider
        }
        val edits = current.visibleEdits
        val job = scope.launch(dependencies.ioDispatcher) {
            val result = try {
                request.checkCancelled()
                Result.success(dependencies.subjectPictureRenderer(photo, edits))
            } catch (cancelled: CancellationException) {
                Result.failure(ObjectMaskException(ObjectMaskFailure.CANCELLED, cause = cancelled))
            } catch (error: Throwable) {
                Result.failure(error)
            }
            deliver(result)
        }
        request.attachCancel { job.cancel() }
    }

    private fun writeObject(ticket: ObjectSelectState.Ticket, selection: ObjectSelection) {
        writeJob?.cancel()
        writeJob = scope.launch {
            while (true) {
                val photo = currentPhoto() ?: return@launch
                if (!ruleState.mayWrite(ticket, photo)) return@launch
                if (!maskWriter.canAddLayer()) {
                    maskWriter.awaitReadyToAddLayer()
                    continue
                }
                val expectedPhoto = currentPhoto() ?: return@launch
                if (!ruleState.mayWrite(ticket, expectedPhoto)) return@launch
                val result = maskWriter.addLayer(
                    layerName = session.strings.text(R.string.object_layer_name),
                    raster = selection.raster,
                    source = session.sourceRevision,
                    beforeWrite = {
                        // 写入草稿前撤掉临时选区，确保紧接着的刷新直接显示新图层。
                        activeSelectionRaster = null
                        ownsOverlay = false
                    },
                    selectLayer = { true },
                )
                when (result) {
                    is DetectedMaskWriter.AddResult.Added -> {
                        changeState { it.written(ticket) }
                        return@launch
                    }
                    DetectedMaskWriter.AddResult.StackFull -> {
                        activeSelectionRaster = ruleState.selection?.raster
                        changeState { it.notWritten(ticket) }
                        return@launch
                    }
                    DetectedMaskWriter.AddResult.Discarded -> {
                        activeSelectionRaster = ruleState.selection?.raster
                        if (session.sourceRevision != ticket.photo.revision) return@launch
                        maskWriter.awaitReadyToAddLayer()
                    }
                }
            }
        }
    }

    private suspend fun fetchModel(meteredAccepted: Boolean): SubjectMaskNotice.DownloadFailed? = try {
        val store = engineTask.await()?.store
            ?: return SubjectMaskNotice.DownloadFailed(AiModelFailure.INVALID_CATALOG, 0)
        store.download({ session.state.value.maskToolOpen && (meteredAccepted || !dependencies.networkMetered()) }) { bytes ->
            mutableState.update { state ->
                val download = state.download ?: return@update state
                val done = if (bytes >= store.downloadBytes) download.totalMb else minOf(megabytes(bytes), download.totalMb - 1)
                state.copy(download = download.copy(doneMb = done))
            }
        }
        null
    } catch (cancelled: CancellationException) {
        throw cancelled
    } catch (error: Exception) {
        Log.w(OBJECT_HOLDER_TAG, "Unable to download the object model", error)
        val known = error as? AiModelException
        SubjectMaskNotice.DownloadFailed(known?.failure ?: AiModelFailure.FILE_SYSTEM, megabytes(known?.requiredBytes ?: 0))
    }
}
