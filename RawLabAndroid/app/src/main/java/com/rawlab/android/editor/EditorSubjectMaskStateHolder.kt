package com.rawlab.android.editor

import android.content.Context
import android.util.Log
import com.rawlab.android.R
import com.rawlab.android.engine.AiModelException
import com.rawlab.android.engine.AiModelFailure
import com.rawlab.android.engine.SubjectBox
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectMaskResult
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.RasterMask
import com.rawlab.android.settings.SubjectMaskLensMark
import com.rawlab.android.settings.hasRaster
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.FlowPreview
import kotlinx.coroutines.Job
import kotlinx.coroutines.async
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.debounce
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext

private const val SUBJECT_TAG = "RawLabSubjectMask"
private const val LEVEL_KEY = "rawlab.subjectLevel"
private const val SETTLE_MS = 300L

/** 局部蒙版工具开着；HDR 编辑没有局部蒙版。 */
private val EditorState.maskToolOpen: Boolean
    get() = draft?.group == AdjustmentGroup.LOCAL_MASKS && !edits.isHDREditing

/** 有哪些图层，蒙版叠加开没开。 */
private val EditorState.maskList: Pair<Boolean, List<String>>?
    get() = draft?.run { maskOverlayVisible to value.localMasks.layers.map { it.id } }

private fun megabytes(bytes: Long): Int = ((bytes + 500_000) / 1_000_000).toInt()

/** 「选择主体」：识别、按需下载模型，把结果加成新的蒙版图层。除下载进度外，都在主线程上读写状态。 */
internal class EditorSubjectMaskStateHolder(
    private val session: EditorDocumentSession,
    private val colorEyedropper: MutableStateFlow<Boolean>,
    private val updateDraft: (AdjustmentDraft, Boolean) -> Unit,
) {
    private val scope get() = session.scope
    private val dependencies get() = session.dependencies
    private val preferences get() = session.storage.appContext.getSharedPreferences("editor", Context.MODE_PRIVATE)

    private val mutableState = MutableStateFlow(SubjectMaskUiState())
    val state: StateFlow<SubjectMaskUiState> = mutableState.asStateFlow()

    /** [before] 是点下按钮时的草稿，[limit] 是最多用到的档位，[tool] 是第几次打开蒙版工具。 */
    private class Request(val tool: Int, val before: AdjustmentDraft, val limit: SubjectLevel, val box: SubjectBox?)
    private data class Hands(val touching: Boolean = false, val windowReady: Boolean = false)

    private val hands = MutableStateFlow(Hands())
    private var tool = 0
    private var detection: Job? = null
    private var downloading: Job? = null
    private var afterDownload: Request? = null

    // 取消后识别还要一会儿才真正停下，这时占着 1 GB 以上内存，也还在读模型文件。
    private val detecting = Mutex()

    private val engineTask = scope.async(dependencies.ioDispatcher, CoroutineStart.LAZY) {
        runCatching {
            dependencies.subjectEngineFactory().also { engine ->
                val sizes = SubjectLevel.entries.associateWith { megabytes(engine.model(it).downloadBytes) }
                mutableState.update { it.copy(megabytes = sizes) }
                scope.launch { engine.finishUpgrades() }
            }
        }.onFailure { Log.w(SUBJECT_TAG, "The subject engine is unavailable", it) }.getOrNull()
    }

    init {
        scope.launch {
            session.state.map { state -> state.photo.takeIf { state.maskToolOpen } }.distinctUntilChanged().collect { photo ->
                leaveTool()
                if (photo != null) scope.launch { refreshModels() }
            }
        }
        scope.launch {
            session.events.collect { event ->
                when (event) {
                    is EditorSessionEvent.SourceChanged -> leaveTool()
                    is EditorSessionEvent.BackgroundRequested -> stopDetecting()
                    else -> Unit
                }
            }
        }
        scope.launch {
            session.state.map(::lensChanged).distinctUntilChanged().collect { changed ->
                mutableState.update { it.copy(lensChanged = changed) }
            }
        }
        scope.launch { colorEyedropper.collect { if (it && mutableState.value.boxMode) setBoxMode(false) } }
    }

    fun select() {
        val state = mutableState.value
        val current = session.state.value
        val draft = current.draft ?: return
        if (!current.maskToolOpen || !current.controlsEnabled || !state.canSelect(draft)) return
        detect(Request(tool, draft, state.level, state.box))
    }

    /** 停下识别，或收起下载说明。 */
    fun cancel() {
        stopDetecting()
        mutableState.update { it.copy(phase = SubjectMaskPhase.Idle, notice = null) }
    }

    /** 下载刚才问到的那一档，装好后接着识别。同时只下载一档。 */
    fun download() {
        val state = mutableState.value
        val prompt = state.phase as? SubjectMaskPhase.NeedsModel ?: return
        val draft = session.state.value.draft ?: return
        if (state.download != null) return
        // 问的时候可能还没有网络，或连着无线网。现在按流量计费就先说清楚，再点一次才下载。
        if (!prompt.metered && dependencies.networkMetered()) {
            mutableState.update { it.copy(phase = prompt.copy(metered = true), notice = null) }
            return
        }
        // 只用刚下载的这一档：下载期间内存可能又够用原来那一档，那样会马上要求再下载一次。
        afterDownload = Request(tool, draft, prompt.level, state.box)
        mutableState.update {
            it.copy(phase = SubjectMaskPhase.Idle, notice = null, download = SubjectMaskDownload(prompt.level, 0, prompt.megabytes))
        }
        downloading = scope.launch {
            val failure = fetch(prompt)
            refreshModels()
            mutableState.update { it.copy(download = null) }
            if (failure == null) detectAfterDownload() else showDownloadFailure(prompt, failure)
        }
    }

    fun cancelDownload() {
        if (mutableState.value.download == null) return
        downloading?.cancel()
        afterDownload = null
        mutableState.update { it.copy(download = null) }
    }

    fun setLevel(level: SubjectLevel) {
        preferences.edit().putString(LEVEL_KEY, level.name).apply()
        mutableState.update {
            it.copy(level = level, notice = null,
                phase = if (it.phase is SubjectMaskPhase.NeedsModel) SubjectMaskPhase.Idle else it.phase)
        }
    }

    fun setBoxMode(enabled: Boolean) {
        if (enabled) {
            if (!session.state.value.maskToolOpen || mutableState.value.phase == SubjectMaskPhase.Detecting) return
            colorEyedropper.value = false
        }
        mutableState.update { it.copy(boxMode = enabled, box = null, notice = null) }
    }

    /** 传 null 收回正在画、还没画成的第一个框。 */
    fun setBox(box: SubjectBox?) {
        mutableState.update {
            if (it.boxMode && it.phase != SubjectMaskPhase.Detecting) it.copy(box = box, notice = null) else it
        }
    }

    /** [SubjectMaskUiState.handlesBack] 时按下返回键。 */
    fun back() = if (mutableState.value.phase == SubjectMaskPhase.Detecting) cancel() else setBoxMode(false)

    /** 屏幕上有没有按着的手指。画布在按下时就记住整份草稿，抬手前加上的图层会被这一笔盖掉。 */
    fun setTouching(touching: Boolean) = hands.update { it.copy(touching = touching) }

    /** 编辑窗口在最前面，也没有待确认的离开。菜单和输入框是另外的窗口，开着时用户的操作还没有做完。 */
    fun setWindowReady(ready: Boolean) = hands.update { it.copy(windowReady = ready) }

    /** 模型占用的空间，没有时为 0。 */
    suspend fun modelBytes(): Long = engineTask.await()?.modelBytes() ?: 0

    suspend fun removeModels() {
        if (mutableState.value.busy) return
        try {
            detecting.withLock { engineTask.await()?.removeModels() }
        } finally {
            refreshModels()
        }
    }

    private fun leaveTool() {
        tool += 1
        stopDetecting()
        mutableState.update { it.copy(phase = SubjectMaskPhase.Idle, boxMode = false, box = null, notice = null) }
    }

    private fun stopDetecting() {
        detection?.cancel()
        mutableState.update { if (it.phase == SubjectMaskPhase.Detecting) it.copy(phase = SubjectMaskPhase.Idle) else it }
    }

    private suspend fun refreshModels() {
        val engine = engineTask.await() ?: return
        if (!engine.isSupported()) return
        val (level, installed) = withContext(dependencies.ioDispatcher) {
            val saved = preferences.getString(LEVEL_KEY, null)
            (SubjectLevel.entries.firstOrNull { it.name == saved } ?: SubjectLevel.BALANCED) to
                SubjectLevel.entries.filterTo(mutableSetOf()) { engine.model(it).installedDirectory() != null }
        }
        mutableState.update { it.copy(available = true, level = level, installed = installed) }
    }

    private fun lensChanged(state: EditorState): Boolean {
        val photo = state.photo ?: return false
        val edits = state.draft?.value ?: return false
        return state.maskToolOpen && edits.localMasks.hasRaster && SubjectMaskLensMark(edits, photo.isX3f).isMisaligned(edits.localMasks)
    }

    private fun detect(request: Request) {
        val current = session.state.value
        val photo = current.photo ?: return
        val edits = current.visibleEdits
        val source = session.sourceRevision
        afterDownload = null
        mutableState.update { it.copy(phase = SubjectMaskPhase.Detecting, notice = null) }
        detection = scope.launch {
            val result = try {
                detecting.withLock {
                    val engine = checkNotNull(engineTask.await())
                    engine.detect(dependencies.subjectPictureRenderer(photo, edits), request.limit, request.box)
                }
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Throwable) {
                ensureActive()
                Log.w(SUBJECT_TAG, "Unable to find the subject", error)
                if (error is OutOfMemoryError) SubjectMaskResult.OutOfMemory else SubjectMaskResult.Failed(error.message)
            }
            when (result) {
                is SubjectMaskResult.Found -> addLayer(request, result, SubjectMaskLensMark(edits, photo.isX3f), source)
                is SubjectMaskResult.ModelMissing -> askForModel(request, result.level)
                SubjectMaskResult.NoSubject ->
                    finish(SubjectMaskNotice.NoSubject(inBox = request.box != null, finest = request.limit == SubjectLevel.FINE))
                SubjectMaskResult.Unsupported -> {
                    mutableState.update { it.copy(unsupported = true) }
                    finish(null)
                }
                SubjectMaskResult.OutOfMemory -> finish(SubjectMaskNotice.OutOfMemory)
                SubjectMaskResult.TooComplex -> finish(SubjectMaskNotice.TooComplex)
                is SubjectMaskResult.Failed -> finish(SubjectMaskNotice.Failed)
            }
        }
    }

    private fun finish(notice: SubjectMaskNotice?) =
        mutableState.update { it.copy(phase = SubjectMaskPhase.Idle, notice = notice) }

    /** [notice] 说的是现在的图层和蒙版叠加，用户改了就不再成立，要收起来。 */
    private fun dropOnceMasksChange(notice: SubjectMaskNotice) {
        val described = session.state.value.maskList
        scope.launch {
            session.state.first { it.maskList != described }
            mutableState.update { if (it.notice === notice) it.copy(notice = null) else it }
        }
    }

    private fun askForModel(request: Request, level: SubjectLevel) {
        if (mutableState.value.download?.level == level) {
            afterDownload = Request(request.tool, request.before, level, request.box)
            return finish(null)
        }
        val prompt = SubjectMaskPhase.NeedsModel(level, request.limit.takeIf { it != level },
            mutableState.value.megabytes.getValue(level), dependencies.networkMetered())
        mutableState.update { it.copy(phase = prompt) }
    }

    @OptIn(FlowPreview::class)
    private suspend fun addLayer(request: Request, found: SubjectMaskResult.Found, mark: SubjectMaskLensMark, source: Long) {
        do {
            // 抬手之后画布才写入这一笔，按钮打开的菜单也要过几帧才成为最前面的窗口，所以要空闲一小会儿才算做完。
            combine(session.state, hands) { _, _ -> canAddLayer() }.distinctUntilChanged().debounce(SETTLE_MS).first { it }
        } while (!canAddLayer())
        val draft = session.state.value.draft
        if (draft == null || session.sourceRevision != source) return finish(null)
        val before = request.before
        val component = LocalMaskComponent(
            kind = MaskComponentKind.RASTER,
            raster = mark.addTo(RasterMask(found.width, found.height, found.data, found.source)),
        )
        val layer = LocalMaskLayer(name = session.strings.text(R.string.subject_layer_name), components = listOf(component))
        val stack = try {
            LocalMaskStackSettings(draft.value.localMasks.layers + layer)
        } catch (_: IllegalArgumentException) {
            dropOnceMasksChange(SubjectMaskNotice.StackFull)
            return finish(SubjectMaskNotice.StackFull)
        }
        // 用户已经在做别的事时不能换掉选中的图层，否则下一笔会画到新图层上。
        val select = !colorEyedropper.value && draft.value.localMasks == before.value.localMasks &&
            draft.activeMaskLayerId == before.activeMaskLayerId && draft.activeMaskComponentId == before.activeMaskComponentId
        val next = draft.update(draft.value.copy(localMasks = stack))
        updateDraft(if (select) next.withMaskSelection(layer.id, component.id, component.kind.wireValue) else next, false)
        val added = SubjectMaskNotice.Added(select, !draft.maskOverlayVisible, request.limit, found.level)
        dropOnceMasksChange(added)
        mutableState.update {
            it.copy(phase = SubjectMaskPhase.Idle, boxMode = false, box = null,
                notice = added.takeUnless { select && draft.maskOverlayVisible && found.level == request.limit })
        }
    }

    private fun canAddLayer(): Boolean {
        val state = session.state.value
        return hands.value == Hands(touching = false, windowReady = true) &&
            state.maskToolOpen && state.controlsEnabled && state.draft?.interacting == false
    }

    /** 成功时返回 null。 */
    private suspend fun fetch(prompt: SubjectMaskPhase.NeedsModel): SubjectMaskNotice.DownloadFailed? = try {
        val store = checkNotNull(engineTask.await()).model(prompt.level)
        // 离开了工具就不再自己重接。换成按流量计费的网络时要先问过用户。
        store.download({ session.state.value.maskToolOpen && (prompt.metered || !dependencies.networkMetered()) }) { bytes ->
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
        Log.w(SUBJECT_TAG, "Unable to download the ${prompt.level} model", error)
        val known = error as? AiModelException
        SubjectMaskNotice.DownloadFailed(known?.failure ?: AiModelFailure.FILE_SYSTEM, megabytes(known?.requiredBytes ?: 0))
    }

    /** 换过照片、离开过工具或改过框，都不再是用户当时要识别的内容。 */
    private suspend fun detectAfterDownload() {
        val request = afterDownload ?: return
        // 退到后台时不能识别，会占 1.3 到 3.7 GB 内存。
        hands.first { it.windowReady }
        val state = mutableState.value
        val draft = session.state.value.draft
        if (afterDownload !== request) return
        afterDownload = null
        if (request.tool == tool && request.box == state.box && draft != null && state.canSelect(draft)) detect(request)
    }

    /** 蒙版工具开着才说，并留在询问下载那一步。 */
    private fun showDownloadFailure(prompt: SubjectMaskPhase.NeedsModel, failure: SubjectMaskNotice.DownloadFailed) {
        afterDownload = null
        if (!session.state.value.maskToolOpen) return
        mutableState.update {
            it.copy(notice = failure, phase = if (it.phase == SubjectMaskPhase.Detecting) it.phase
                else prompt.copy(metered = dependencies.networkMetered()))
        }
    }
}
