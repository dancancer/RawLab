package com.rawlab.android.editor

import android.app.Application
import android.content.ComponentCallbacks2
import android.content.res.Configuration
import android.graphics.Bitmap
import android.net.Uri
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentFieldSpec
import kotlinx.coroutines.Job
import com.rawlab.android.adjustments.AdjustmentHistoryTransaction
import com.rawlab.android.adjustments.AdjustmentOutcome
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentScope
import com.rawlab.android.adjustments.PreparedAdjustmentTransfer
import com.rawlab.android.batch.BatchJob
import com.rawlab.android.batch.CollectionExportReview
import com.rawlab.android.editor.canvas.ViewportRoiRequest
import com.rawlab.android.editor.inspection.FocusPointInfo
import com.rawlab.android.editor.inspection.FocusPointProjection
import com.rawlab.android.editor.inspection.FocusPointStatus
import com.rawlab.android.editor.inspection.InspectionBitmap
import com.rawlab.android.editor.inspection.InspectionColorMath
import com.rawlab.android.editor.inspection.InspectionColorSample
import com.rawlab.android.editor.inspection.InspectionNative
import com.rawlab.android.editor.render.EditorRenderer
import com.rawlab.android.editor.render.MaskOverlayRenderKey
import com.rawlab.android.editor.render.ViewportRenderEngine
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.geometry.GeometryRatio
import com.rawlab.android.looks.DcpImportChoices
import com.rawlab.android.looks.LUTCompatibility
import com.rawlab.android.looks.UnreadableLook
import com.rawlab.android.presets.AdjustmentPreset
import com.rawlab.android.presets.AdjustmentPresetStore
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HslTargetAvailability
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.PointColorSettings
import com.rawlab.android.settings.PointColorSwatch
import com.rawlab.android.settings.ToneCurveChannel
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.util.UUID
import kotlin.math.roundToInt

class EditorViewModel internal constructor(
    private val appContext: Application,
    private val dependencies: EditorDependencies,
) : AndroidViewModel(appContext) {

    @JvmOverloads
    constructor(
        application: Application,
        editStoreFactory: (File) -> EditStore = { EditStore(it) },
        batchProcessorFactory: ((Int, File?) -> NativeProcessor)? = null,
    ) : this(application, EditorDependencies.production(application, editStoreFactory, batchProcessorFactory))

    private val scope = dependencies.scope ?: viewModelScope
    val storage = dependencies.storage
    private val renderer: EditorRenderer? = dependencies.renderer
    private val previewCache = dependencies.previewCache
    private val photoPreviewOwner = UUID.randomUUID().toString()
    val presetStore: AdjustmentPresetStore by lazy { dependencies.presetStoreFactory() }

    @Volatile private var sourceRevision = 0L
    private var currentRevision = 0L

    private val _sharpenMaskOverlay = MutableStateFlow<Bitmap?>(null)
    val sharpenMaskOverlay: StateFlow<Bitmap?> = _sharpenMaskOverlay.asStateFlow()
    val captureSharpeningMaskPreview: StateFlow<Boolean> get() = captureSharpeningHolder.maskPreviewActive
    private var sharpenMaskActive = false
    private var sharpenMaskRadius = 1.0f
    private var sharpenMaskMasking = 0f
    private var sharpenMaskEpoch = 0L
    private var sharpenMaskJob: Job? = null

    data class FocusPointUiState(
        val projection: FocusPointProjection? = null,
        val unavailableStatus: FocusPointStatus? = null,
        val loading: Boolean = false,
    )

    private val _focusPointState = MutableStateFlow(FocusPointUiState())
    val focusPointState: StateFlow<FocusPointUiState> = _focusPointState.asStateFlow()
    private var focusPointOverlayEnabled = false
    private var cachedFocusPointInfo: FocusPointInfo? = null
    private var cachedFocusPointSourceRevision: Long? = null
    private var focusPointLoading = false
    private var focusPointInspectEpoch = 0L
    private var focusPointProjectEpoch = 0L
    private var focusPointInspectJob: Job? = null
    private var focusPointProjectJob: Job? = null

    private val _localMaskOverlay = MutableStateFlow<Bitmap?>(null)
    val localMaskOverlay: StateFlow<Bitmap?> = _localMaskOverlay.asStateFlow()
    private val maskColorEyedropperState = MutableStateFlow(false)
    val maskColorEyedropperEnabled: StateFlow<Boolean> = maskColorEyedropperState.asStateFlow()
    private var maskOverlayEpoch = 0L
    private var maskOverlayJob: Job? = null
    private var maskOverlayRendered: Pair<MaskOverlayRenderKey, Boolean>? = null
    /** 拖动中的蒙版区域一次只画一张，画的过程中又有变化就记在后一项里，画完再补。 */
    private var maskOverlayDragging = false
    private var maskOverlayStale = false
    @OptIn(ExperimentalCoroutinesApi::class)
    private val maskWorkerDispatcher = Dispatchers.Default.limitedParallelism(1)
    private var maskNativeProcessor: NativeProcessor? = null

    private val masterRecipePreviewController = MasterRecipePreviewController(
        scope = scope,
        workerDispatcher = dependencies.masterRecipePreviewDispatcher,
        debounceMs = dependencies.masterRecipePreviewDebounceMs,
        recipesProvider = dependencies.masterRecipesLoader,
        renderRecipe = dependencies.renderGateway::renderRecipeThumbnail,
    )
    val masterRecipePreviews: StateFlow<Map<String, Bitmap>> = masterRecipePreviewController.previews

    internal val session = EditorDocumentSession(
        dependencies = dependencies,
        scope = scope,
        onSourceRevisionSynced = {
            sourceRevision = it
            pointColorEyedropperState.value = false
            maskColorEyedropperState.value = false
            selectedPointColorSwatchState.value = 0
            focusPointOverlayEnabled = false
            clearFocusPointCache()
            clearSharpenMaskPreviewCache()
            clearLocalMaskOverlayCache(releaseProcessor = true)
            masterRecipePreviewController.onPhotoSwitch()
            referenceHolder.clearReferenceView()
            snapshotHolder.onPhotoChanged()
            cameraInputProfileHolder.onPhotoSwitch()
        },
        onCurrentRevisionSynced = { currentRevision = it },
    )
    private val mutable = session.mutable
    val state = session.state
    internal val storageRelease = session.storageRelease
    private val editStore = session.editStore
    private val adjustmentQueue = session.adjustmentQueue
    private val adjustmentHistory = session.adjustmentHistory

    internal val viewport = ViewportRenderEngine(
        session = session,
        onPreviewAccepted = { result ->
            previewCoordinator.accept(result)
            if (sharpenMaskActive) refreshSharpenMaskPreview()
        },
        onLateExportCompleted = { result -> exportHolder.onLateExportCompleted(result) },
        onRenderSubmittedHook = { work ->
            if (work !is com.rawlab.android.editor.render.Work.HslProbe && hslHolder.isWaiting) hslHolder.clear()
            if (work !is com.rawlab.android.editor.render.Work.WbProbe && wbHolder.isWaiting) wbHolder.clear()
            hdrHolder.onRenderSubmitted(work)
        },
    )
    private val queue = viewport.queue

    private val systemPhotoHolder: EditorSystemPhotoStateHolder = EditorSystemPhotoStateHolder(session)
    private val lookHolder: EditorLookStateHolder = EditorLookStateHolder(session)
    private val hslHolder: EditorHslEyedropperStateHolder = EditorHslEyedropperStateHolder(session)
    private val wbHolder: EditorWbEyedropperStateHolder = EditorWbEyedropperStateHolder(session)
    private val hdrHolder: EditorHdrStateHolder = EditorHdrStateHolder(session)
    private val cameraInputProfileHolder: EditorCameraInputProfileStateHolder =
        EditorCameraInputProfileStateHolder(appContext, session)
    private val exportHolder: EditorExportStateHolder = EditorExportStateHolder(session)
    private val processingMigrationHolder: EditorProcessingMigrationStateHolder = EditorProcessingMigrationStateHolder(session)
    private val adjustmentTransferHolder: EditorAdjustmentTransferStateHolder = EditorAdjustmentTransferStateHolder(appContext, session)
    private val batchHolder: EditorBatchStateHolder = EditorBatchStateHolder(appContext, session)
    private val collectionHolder: EditorCollectionStateHolder = EditorCollectionStateHolder(session, File(appContext.filesDir, "RawLab/BatchJobs"))
    private val importRecoveryHolder: EditorImportRecoveryStateHolder = EditorImportRecoveryStateHolder(session)
    private val draftHolder: EditorDraftStateHolder = EditorDraftStateHolder(session)
    private val previewCoordinator: EditorPreviewCoordinator = EditorPreviewCoordinator(session, viewport)
    private val referenceHolder: EditorReferenceStateHolder = EditorReferenceStateHolder(session)
    private val snapshotHolder: EditorSnapshotStateHolder = EditorSnapshotStateHolder(
        session = session,
        onSnapshotDeleted = { snapshotId -> referenceHolder.onSnapshotDeleted(snapshotId) },
    )
    private val captureSharpeningHolder = EditorCaptureSharpeningStateHolder(session, scope) { _sharpenMaskOverlay.value = it }

    private val memoryCallbacks = object : ComponentCallbacks2 {
        override fun onTrimMemory(level: Int) {
            com.rawlab.android.engine.MemoryHintBridge.onTrimMemory(level)
            viewport.reclaimMemory(level, keepLastRequest = true)
            com.rawlab.android.engine.AnalogBridge.trimMemory()
            clearTransientCaches()
        }
        override fun onConfigurationChanged(newConfig: Configuration) = Unit
        @Suppress("OVERRIDE_DEPRECATION", "DEPRECATION")
        override fun onLowMemory() {
            com.rawlab.android.engine.MemoryHintBridge.onLowMemory()
            viewport.reclaimMemory(ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW, keepLastRequest = true)
            com.rawlab.android.engine.AnalogBridge.trimMemory()
            clearTransientCaches()
        }
    }

    val adjustmentTransactions get() = adjustmentHistory.session?.transactions.orEmpty()
    val canUndoAdjustment get() = mutable.value.photo?.identity?.let { adjustmentHistory.session?.canUndoPhoto(it) } == true
    val canRedoAdjustment get() = mutable.value.photo?.identity?.let { adjustmentHistory.session?.canRedoPhoto(it) } == true
    val adjustmentClipboard get() = adjustmentHistory.session?.clipboard
    val adjustmentClipboardSourceName get() = adjustmentTransferHolder.clipboardSourceName
    val adjustmentTransfer = adjustmentTransferHolder.transfer
    val quickPreset = adjustmentTransferHolder.quickPreset
    val snapshotLibrary: StateFlow<SnapshotLibraryUiState> = snapshotHolder.state
    val referenceView: StateFlow<ReferenceViewState> = referenceHolder.state
    val referenceAlbumCandidates: StateFlow<List<com.rawlab.android.photo.AlbumPhoto>> = referenceHolder.albumCandidates
    val collection = collectionHolder.state
    val systemPhotoRequests = systemPhotoHolder.requests
    val batch = batchHolder.active
    val pendingBatch = batchHolder.pending
    val collectionExport = collectionHolder.export
    private val pointColorEyedropperState = MutableStateFlow(false)
    private val selectedPointColorSwatchState = MutableStateFlow(0)
    private val selectedSelectiveColorBandState = MutableStateFlow(0)

    val hslTarget = hslHolder.state
    val wbProbe = wbHolder.state
    val pointColorEyedropperEnabled: StateFlow<Boolean> = pointColorEyedropperState.asStateFlow()
    val selectedPointColorSwatch: StateFlow<Int> = selectedPointColorSwatchState.asStateFlow()
    val selectedSelectiveColorBand: StateFlow<Int> = selectedSelectiveColorBandState.asStateFlow()

    internal val lookQueue get() = lookHolder.queue
    internal val adjustmentPreparationQueue get() = adjustmentTransferHolder.preparationQueue
    internal val adjustmentOwnedFiles get() = adjustmentTransferHolder.ownedFiles
    internal val collections get() = collectionHolder.collections
    internal val processingMigrationQueue get() = processingMigrationHolder.queue
    internal val pendingResetMigrationClear get() = processingMigrationHolder.pendingResetMigrationClear
    internal var prepareAdjustmentOperation
        get() = adjustmentTransferHolder.prepareAdjustmentOperation
        set(value) { adjustmentTransferHolder.prepareAdjustmentOperation = value }
    internal var releaseEditorRasterOperation
        get() = batchHolder.releaseEditorRasterOperation
        set(value) { batchHolder.releaseEditorRasterOperation = value }

    init {
        wireSessionActions()
        appContext.registerComponentCallbacks(memoryCallbacks)
        scope.launch {
            state.map { it.rendering || it.operation != Operation.NONE || it.committingAdjustments }
                .distinctUntilChanged().collect { previewCache.setForegroundBusy(photoPreviewOwner, it) }
        }
        scope.launch {
            state.collect { current ->
                val readyPhoto = current.photo?.takeIf {
                    current.preview != null && current.operation != Operation.IMPORT
                }
                masterRecipePreviewController.updateContext(
                    photo = readyPhoto,
                    edits = current.visibleEdits,
                    gpuMode = session.gpuMode(),
                    canRender = canRenderMasterRecipePreviews(current),
                )
            }
        }
        scope.launch {
            var lastPhotoKey: String? = null
            var lastIsHdr: Boolean? = null
            state.map { Triple(it.photo?.identity?.value, it.visibleEdits.isHDREditing, it.operation == Operation.IMPORT) }
                .distinctUntilChanged()
                .collect { (photoKey, isHdr, importing) ->
                    if (photoKey == null || importing) return@collect
                    if (lastPhotoKey != photoKey) {
                        lastPhotoKey = photoKey
                        lastIsHdr = isHdr
                        snapshotHolder.onPhotoChanged()
                    } else if (lastIsHdr != isHdr) {
                        lastIsHdr = isHdr
                        referenceHolder.clearReferenceView()
                        snapshotHolder.onHdrModeChanged()
                    }
                }
        }
        scope.launch {
            state.map { Triple(it.photo?.identity?.value, it.preview, it.draft?.group) }
                .distinctUntilChanged()
                .collect {
                    if (focusPointOverlayEnabled) {
                        refreshFocusPointState()
                    }
                }
        }
        session.editStore.initialResult.let {
            mutable.value = mutable.value.copy(saveState = it.state, saveError = it.formatMessage(session.strings))
        }
        dependencies.renderGateway.setExportProgressListener { work, fraction ->
            dependencies.mainDelivery {
                val current = mutable.value
                if (!session.disposed && current.operation == Operation.EXPORT && work === viewport.latestRender) {
                    mutable.value = current.copy(exportProgress = fraction.coerceIn(0f, 1f))
                }
            }
        }
        lookHolder.loadInitial()
        batchHolder.refreshPending()
        systemPhotoHolder.restorePending()
    }

    private fun wireSessionActions() = session.actions.apply {
        submitRender = viewport::submitPreview
        invalidateRender = viewport::invalidate
        performAfterPendingRender = viewport::performAfterPending
        scheduleDetailIfNeeded = viewport::scheduleDetailIfNeeded
        handleDetailAccepted = viewport::handleDetailAccepted
        edit = previewCoordinator::edit
        persist = previewCoordinator::persist
        renderDraft = draftHolder::renderDraft
        renderCommittedForNavigation = draftHolder::renderCommittedForNavigation
        updatePreviewSize = draftHolder::updatePreviewSize
        cancelPreviewResize = draftHolder::cancelResize
        clearDurablePreview = draftHolder::clearDurablePreview
        clearDurableAndNavigationPreview = draftHolder::clearDurableAndNavigationPreview
        fitGeometryDraft = draftHolder::fitGeometryDraft
        consumeDurableMatch = draftHolder::consumeDurableMatch
        consumeNavigationMatch = draftHolder::consumeNavigationMatch
        restoreEditorDraft = {
            draftHolder.restoreEditorDraft()
            refreshLocalMaskOverlayIfNeeded()
        }
        resetDraftForImport = draftHolder::resetForImport
        requestedPreviewLongEdge = draftHolder::requestedPreviewLongEdge
        draftRevision = draftHolder::draftRevision
        incrementDraftRevision = draftHolder::incrementDraftRevision
        hasPreviewResizePending = draftHolder::hasResizePending
        interactiveEdge = draftHolder::interactiveEdge
        changeDraft = draftHolder::changeDraft
        failedDraftSave = draftHolder::failedDraftSave
        applyDraft = draftHolder::applyDraft
        discardDraft = draftHolder::discardDraft
        retrySave = previewCoordinator::retrySave
        preserveEditorDraft = draftHolder::preserveEditorDraft
        includeIndependentRecipeLook = lookHolder::includeIndependentRecipeLook
        updateRecentLooks = lookHolder::updateRecentLooks
        clearPendingResetMigration = processingMigrationHolder::clearPendingReset
        scheduleResetClear = processingMigrationHolder::scheduleResetClear
        shouldClearMigrationOnPersist = processingMigrationHolder::shouldClearOnPersist
        clearDeferredMigrationPreview = processingMigrationHolder::clearDeferredPreview
        startMigrationIfNeeded = processingMigrationHolder::startIfNeeded
        cancelMigration = processingMigrationHolder::cancel
        resumeDeferredMigrationPreviewIfReady = processingMigrationHolder::resumeDeferredPreviewIfReady
        onSourceRevisionChanged = processingMigrationHolder::onSourceRevisionChanged
        onEditRevisionChanged = {
            processingMigrationHolder.onEditRevisionChanged()
            snapshotHolder.onManualEdit()
        }
        onHdrModeChanged = {
            referenceHolder.clearReferenceView()
            snapshotHolder.onHdrModeChanged()
        }
        onImportFailed = {
            referenceHolder.clearReferenceView()
        }
        cancelHslTarget = hslHolder::cancel
        clearHslTarget = hslHolder::clear
        recordHslAcceptedPreview = hslHolder::recordAcceptedPreview
        acceptedHslPreviewRequest = hslHolder::acceptedPreviewRequest
        isHslWaiting = { hslHolder.isWaiting }
        acceptHslProbe = hslHolder::accept
        cancelWbProbe = wbHolder::cancel
        clearWbProbe = wbHolder::clear
        recordWbAcceptedPreview = wbHolder::recordAcceptedPreview
        isWbWaiting = { wbHolder.isWaiting }
        acceptWbProbe = wbHolder::accept
        cancelQuickPreset = adjustmentTransferHolder::cancelQuickPreset
        closeQuickPresets = adjustmentTransferHolder::closeQuickPresets
        closeAdjustmentOperation = adjustmentTransferHolder::closeOperation
        cancelAdjustmentInteraction = adjustmentTransferHolder::cancelInteraction
        finishAdjustmentClose = adjustmentTransferHolder::finishClose
        isQuickPresetPreparing = { quickPreset.value.phase == QuickPresetPhase.PREPARING }
        hasActiveAdjustmentPreparations = adjustmentTransferHolder::hasActivePreparations
        adjustmentTargetIsCurrent = adjustmentTransferHolder::targetIsCurrent
        collectionPhoto = collectionHolder::photo
        collectionTargets = { collectionHolder.state.value.photos }
        validateCollectionTarget = collectionHolder::validate
        onCollectionSynchronized = collectionHolder::synchronized
        collectionOpened = collectionHolder::opened
        collectionOwns = collectionHolder::owns
        releaseDeferredCollections = collectionHolder::releaseDeferred
        cancelCollectionExport = collectionHolder::cancelExport
        ownsFailedImportRecovery = importRecoveryHolder::ownsFailedRecovery
        hasActiveOrPendingBatch = batchHolder::hasActiveOrPending
        retainBatch = batchHolder::retain
        resumeAttachedBatch = batchHolder::resumeAttached
        releaseEditorRasterForBatch = batchHolder::releaseEditorRasterForBatch
        cancelBatchForBackground = batchHolder::cancelForBackground
        importPhoto = importRecoveryHolder::importPhoto
        capturePresetAdjustments = adjustmentTransferHolder::capturePreset
        isCameraHDRPreflightPending = { hdrHolder.cameraHDRPreflightPending }
        onRenderSubmittedForHdr = hdrHolder::onRenderSubmitted
        onRenderResultForHdr = hdrHolder::onRenderResult
        onCameraHDRPreflight = hdrHolder::onCameraHDRPreflight
        handleX3fFailure = importRecoveryHolder::handleX3fFailure
        handleUnusableFailure = importRecoveryHolder::handleUnusableFailure
        handleMissingLook = importRecoveryHolder::handleMissingLook
        completePendingImport = importRecoveryHolder::completePendingImport
        releasePreviousPhoto = importRecoveryHolder::releasePreviousPhoto
        clearPendingImport = importRecoveryHolder::clearPendingImport
        retryX3fIfPresent = importRecoveryHolder::retryX3fIfPresent
        onExportCompleted = exportHolder::onExportCompleted
        onLateExportCompleted = exportHolder::onLateExportCompleted
        fadeSaveNotice = previewCoordinator::fadeSaveNotice
        setEditorActive = ::setEditorActive
    }

    fun setDetailNeedsBefore(needed: Boolean) = viewport.setCompareBefore(needed)
    fun updateDetailRequest(request: ViewportRoiRequest?) = viewport.updateViewport(request)

    internal fun canRenderMasterRecipePreviews(current: EditorState): Boolean =
        !current.rendering &&
            !current.previewResizePending &&
            current.operation == Operation.NONE &&
            !current.committingAdjustments &&
            current.draft?.interacting != true &&
            (current.draft == null || current.draft.group == AdjustmentGroup.RECIPE)

    fun setMasterRecipePickerVisible(visible: Boolean) {
        if (visible) {
            val current = state.value
            val readyPhoto = current.photo?.takeIf {
                current.preview != null && current.operation != Operation.IMPORT
            }
            masterRecipePreviewController.updateContext(
                photo = readyPhoto,
                edits = current.visibleEdits,
                gpuMode = session.gpuMode(),
                canRender = canRenderMasterRecipePreviews(current),
            )
        }
        masterRecipePreviewController.setPickerVisible(visible)
    }

    fun clearMasterRecipePreviewCache() = masterRecipePreviewController.clear()

    fun clearTransientCaches() {
        clearFocusPointCache()
        clearSharpenMaskPreviewCache()
        clearLocalMaskOverlayCache(releaseProcessor = true)
        clearMasterRecipePreviewCache()
        referenceHolder.releaseMemoryCaches()
    }

    fun clearFocusPointCache() {
        focusPointInspectEpoch += 1L
        focusPointProjectEpoch += 1L
        focusPointInspectJob?.cancel()
        focusPointInspectJob = null
        focusPointProjectJob?.cancel()
        focusPointProjectJob = null
        cachedFocusPointInfo = null
        cachedFocusPointSourceRevision = null
        focusPointLoading = false
        _focusPointState.value = FocusPointUiState()
    }

    fun setFocusPointOverlayEnabled(enabled: Boolean) {
        if (focusPointOverlayEnabled == enabled) return
        focusPointOverlayEnabled = enabled
        if (!enabled) {
            focusPointProjectEpoch += 1L
            focusPointProjectJob?.cancel()
            focusPointProjectJob = null
            _focusPointState.value = FocusPointUiState()
            return
        }
        refreshFocusPointState()
    }

    private fun refreshFocusPointState() {
        val current = state.value
        val photo = current.photo
        if (!focusPointOverlayEnabled || photo == null || current.preview == null ||
            current.draft?.group == AdjustmentGroup.GEOMETRY
        ) {
            focusPointProjectEpoch += 1L
            focusPointProjectJob?.cancel()
            focusPointProjectJob = null
            _focusPointState.value = FocusPointUiState()
            return
        }
        val expectedSource = sourceRevision
        val expectedFile = photo.file
        if (cachedFocusPointSourceRevision != expectedSource || cachedFocusPointInfo == null) {
            if (!focusPointLoading || cachedFocusPointSourceRevision != expectedSource) {
                cachedFocusPointSourceRevision = expectedSource
                cachedFocusPointInfo = null
                focusPointLoading = true
                _focusPointState.value = FocusPointUiState(loading = true)
                val epoch = ++focusPointInspectEpoch
                focusPointInspectJob?.cancel()
                focusPointInspectJob = scope.launch {
                    val info = withContext(dependencies.ioDispatcher) {
                        runCatching { dependencies.focusPointInspector(expectedFile) }
                            .getOrElse { FocusPointInfo() }
                    }
                    if (session.disposed || sourceRevision != expectedSource ||
                        focusPointInspectEpoch != epoch || state.value.photo?.file != expectedFile
                    ) {
                        return@launch
                    }
                    cachedFocusPointSourceRevision = expectedSource
                    cachedFocusPointInfo = info
                    focusPointLoading = false
                    refreshFocusPointState()
                }
            } else {
                _focusPointState.value = FocusPointUiState(loading = true)
            }
            return
        }
        val info = cachedFocusPointInfo ?: return
        if (!info.available) {
            val status = if (info.status == FocusPointStatus.AVAILABLE) FocusPointStatus.UNAVAILABLE else info.status
            _focusPointState.value = FocusPointUiState(projection = null, unavailableStatus = status, loading = false)
            return
        }
        val preview = current.preview
        val geometry = preview.renderedGeometry
        val sessionHandle = if (preview.lens?.appliedDistortion == true) {
            dependencies.renderGateway.sessionHandle()
        } else {
            0L
        }
        val projEpoch = ++focusPointProjectEpoch
        focusPointProjectJob?.cancel()
        focusPointProjectJob = scope.launch {
            val projection = withContext(dependencies.ioDispatcher) {
                runCatching {
                    dependencies.focusPointProjector(sessionHandle, expectedFile, info, geometry)
                }.getOrNull()
            }
            if (session.disposed || sourceRevision != expectedSource ||
                focusPointProjectEpoch != projEpoch || !focusPointOverlayEnabled
            ) {
                return@launch
            }
            val latest = state.value
            if (latest.preview == null || latest.draft?.group == AdjustmentGroup.GEOMETRY) {
                _focusPointState.value = FocusPointUiState()
                return@launch
            }
            _focusPointState.value = when {
                projection == null -> FocusPointUiState(unavailableStatus = FocusPointStatus.UNAVAILABLE)
                !projection.visible -> FocusPointUiState(unavailableStatus = FocusPointStatus.OUTSIDE_CROP)
                else -> FocusPointUiState(projection = projection)
            }
        }
    }

    fun clearSharpenMaskPreviewCache() {
        sharpenMaskEpoch += 1L; sharpenMaskActive = false; sharpenMaskJob?.cancel(); sharpenMaskJob = null
        captureSharpeningHolder.clear(); _sharpenMaskOverlay.value = null
    }

    fun clearLocalMaskOverlayCache(releaseProcessor: Boolean = false) {
        maskOverlayEpoch += 1L; maskOverlayJob?.cancel(); maskOverlayJob = null
        maskOverlayRendered = null; maskNativeProcessor?.cancelPreview()
        maskOverlayDragging = false; maskOverlayStale = false
        _localMaskOverlay.value = null
        if (releaseProcessor) {
            val stale = maskNativeProcessor; maskNativeProcessor = null
            if (stale != null) {
                CoroutineScope(SupervisorJob() + maskWorkerDispatcher).launch { runCatching { stale.close() } }
            }
        }
    }

    private fun acquireMaskProcessor(): NativeProcessor {
        maskNativeProcessor?.let { return it }
        return NativeProcessor(NativeProcessor.CPU, storage.lensDatabase(), storage.cameraInputProfileDirectory).also {
            maskNativeProcessor = it
        }
    }

    private fun refreshLocalMaskOverlayIfNeeded() {
        val current = state.value; val draft = current.draft; val photo = current.photo
        if (draft == null || draft.group != AdjustmentGroup.LOCAL_MASKS || !draft.maskOverlayVisible ||
            photo == null || current.visibleEdits.isHDREditing || draft.value.localMasks.layers.isEmpty()
        ) { clearLocalMaskOverlayCache(releaseProcessor = false); return }
        val expectedSource = sourceRevision
        val editsSnapshot = current.visibleEdits
        val layerId = draft.activeMaskLayerId ?: draft.value.localMasks.layers.firstOrNull()?.id
        val layerIdx = layerId?.let { id -> editsSnapshot.localMasks.layers.indexOfFirst { it.id == id } } ?: -1
        val interactive = draft.interacting
        // 拖动时画小图，跟得上手指；停下后补一张清楚的。
        val edge = if (interactive) 512 else
            minOf(1600, maxOf(current.preview?.nativeWidth ?: 1200, current.preview?.nativeHeight ?: 1200)).coerceAtLeast(256)
        val key = MaskOverlayRenderKey.from(expectedSource, photo.file.absolutePath, photo.inputKind, editsSnapshot, edge, layerId, layerIdx)
        if (maskOverlayRendered?.let { it.first == key && (!it.second || interactive) } == true) return
        // 手指移动比画一张蒙版区域快，每次都取消重来的话，停下之前什么也看不到。
        if (interactive && maskOverlayDragging) { maskOverlayStale = true; return }
        val epoch = ++maskOverlayEpoch
        maskOverlayJob?.cancel(); maskNativeProcessor?.cancelPreview()
        maskOverlayDragging = interactive; maskOverlayStale = false
        maskOverlayJob = scope.launch {
            val overlay = withContext(maskWorkerDispatcher) {
                runCatching {
                    val processor = acquireMaskProcessor()
                    processor.renderMaskOverlay(
                        input = photo.file, lut = storage.lookPath(editsSnapshot), settings = editsSnapshot,
                        edge = edge, interactive = interactive, inputKind = photo.inputKind,
                        layerIndex = if (layerIdx >= 0) layerIdx else -1, layerId = layerId,
                        opacity = 0.55f, tintR = 1.0f, tintG = 0.15f, tintB = 0.75f,
                        applyGeometry = true, reusableBitmap = null,
                        cancellationGeneration = processor.cancellationGeneration(),
                    )
                }.getOrNull()
            }
            if (sourceRevision == expectedSource && maskOverlayEpoch == epoch &&
                state.value.draft?.group == AdjustmentGroup.LOCAL_MASKS &&
                state.value.draft?.maskOverlayVisible == true
            ) {
                if (overlay != null) maskOverlayRendered = key to interactive
                _localMaskOverlay.value = overlay
            }
            if (maskOverlayEpoch == epoch) {
                maskOverlayDragging = false
                if (maskOverlayStale) refreshLocalMaskOverlayIfNeeded()
            }
        }
    }

    fun reportMaskBrushFull() { mutable.value = mutable.value.copy(message = session.strings.text(R.string.mask_raster_brush_full)) }
    fun setMaskColorEyedropperEnabled(enabled: Boolean) {
        if (enabled) {
            hslHolder.setEnabled(false)
            wbHolder.setEnabled(false)
            pointColorEyedropperState.value = false
        }
        maskColorEyedropperState.value = enabled && state.value.draft?.group == AdjustmentGroup.LOCAL_MASKS && !state.value.visibleEdits.isHDREditing
    }

    fun sampleMaskColorRange(x: Float, y: Float) {
        val current = mutable.value
        val photo = current.photo ?: return
        val draft = current.draft ?: return
        if (!maskColorEyedropperState.value || !current.controlsEnabled || current.visibleEdits.isHDREditing) return
        if (draft.group != AdjustmentGroup.LOCAL_MASKS || current.preview == null) return
        if (!x.isFinite() || !y.isFinite() || x !in 0f..1f || y !in 0f..1f) {
            maskColorEyedropperState.value = false
            return
        }
        val expectedSource = sourceRevision
        val expectedEdits = draft.project(current.visibleEdits)
        val edge = minOf(1600, maxOf(current.preview.nativeWidth, current.preview.nativeHeight)).coerceAtLeast(256)
        scope.launch {
            val picked = withContext(maskWorkerDispatcher) {
                runCatching {
                    val sample = acquireMaskProcessor().sampleStage4Hsl(
                        input = photo.file,
                        settings = expectedEdits,
                        edge = edge,
                        inputKind = photo.inputKind,
                        revision = HslTargetRevision(expectedSource, currentRevision),
                        x = x,
                        y = y,
                    )
                    if (!isStage4EyedropperAvailabilityAcceptable(sample.availability) || sample.rgb.size < 3) {
                        null
                    } else {
                        val arr = InspectionNative.nativeColorFromRgb(
                            (sample.rgb[0] * 255f).roundToInt().coerceIn(0, 255),
                            (sample.rgb[1] * 255f).roundToInt().coerceIn(0, 255),
                            (sample.rgb[2] * 255f).roundToInt().coerceIn(0, 255),
                        )
                        arr?.let { InspectionColorMath.fromNativeArray(it) }
                    }
                }.getOrNull()
            }
            val latest = mutable.value
            val latestDraft = latest.draft
            if (picked == null || sourceRevision != expectedSource || latest.photo != photo ||
                latestDraft?.group != AdjustmentGroup.LOCAL_MASKS || !maskColorEyedropperState.value
            ) {
                maskColorEyedropperState.value = false
                return@launch
            }
            val targetLayer = latestDraft.value.localMasks.layers.firstOrNull { it.id == latestDraft.activeMaskLayerId }
                ?: latestDraft.value.localMasks.layers.firstOrNull()
            val targetComp = targetLayer?.components?.firstOrNull {
                it.id == latestDraft.activeMaskComponentId &&
                    (it.kind == MaskComponentKind.COLOR_RANGE || it.kind == MaskComponentKind.LUMINANCE_RANGE)
            } ?: targetLayer?.components?.firstOrNull {
                it.kind == MaskComponentKind.COLOR_RANGE || it.kind == MaskComponentKind.LUMINANCE_RANGE
            }
            if (targetLayer != null && targetComp != null) {
                val updatedComp = applyStage4EyedropperSample(targetComp, picked)
                val updatedLayers = latestDraft.value.localMasks.layers.map { layer ->
                    if (layer.id != targetLayer.id) layer else layer.copy(
                        components = layer.components.map { if (it.id == targetComp.id) updatedComp else it },
                    )
                }
                val nextDraft = latestDraft.update(
                    latestDraft.value.copy(localMasks = latestDraft.value.localMasks.copy(layers = updatedLayers)),
                    interactive = false,
                ).withMaskSelection(layerId = targetLayer.id, componentId = targetComp.id)
                updateWorkspaceDraft(nextDraft, interactive = false)
            }
            maskColorEyedropperState.value = false
        }
    }

    fun setSharpenMaskPreview(active: Boolean, radius: Float, masking: Float) {
        sharpenMaskRadius = radius; sharpenMaskMasking = masking
        if (!active) { clearSharpenMaskPreviewCache(); return }
        captureSharpeningHolder.clear(); sharpenMaskActive = true; refreshSharpenMaskPreview()
    }
    fun setCaptureSharpeningMaskPreview(active: Boolean) {
        if (active) { sharpenMaskEpoch += 1L; sharpenMaskActive = false; sharpenMaskJob?.cancel(); sharpenMaskJob = null }
        captureSharpeningHolder.setMaskPreview(active)
    }

    fun updateSharpenMaskSettings(radius: Float, masking: Float) {
        sharpenMaskRadius = radius
        sharpenMaskMasking = masking
        if (sharpenMaskActive) refreshSharpenMaskPreview()
    }

    private fun refreshSharpenMaskPreview() {
        val current = state.value
        val sourceBitmap = current.preview?.result?.takeUnless { it.isRecycled }
        if (!sharpenMaskActive || sourceBitmap == null || current.visibleEdits.isHDREditing || current.draft?.group == AdjustmentGroup.GEOMETRY) {
            _sharpenMaskOverlay.value = null
            return
        }
        val expectedSource = sourceRevision
        val radius = sharpenMaskRadius
        val masking = sharpenMaskMasking
        val epoch = ++sharpenMaskEpoch
        sharpenMaskJob?.cancel()
        sharpenMaskJob = scope.launch {
            val mask = withContext(Dispatchers.Default) {
                runCatching {
                    NativeProcessor.renderSharpenMaskPreview(sourceBitmap, radius, masking, null)
                }.getOrNull()
            }
            if (sourceRevision == expectedSource && sharpenMaskEpoch == epoch && sharpenMaskActive) {
                _sharpenMaskOverlay.value = mask
            }
        }
    }

    fun receiveSystemPhotos(uris: List<Uri>, requestID: String = UUID.randomUUID().toString()) = systemPhotoHolder.receive(uris, requestID)
    fun consumeSystemPhotoRequest(request: SystemPhotoOpenRequest) = systemPhotoHolder.consume(request)
    fun setHslTargetEnabled(enabled: Boolean) {
        if (enabled) {
            wbHolder.setEnabled(false)
            pointColorEyedropperState.value = false
        }
        hslHolder.setEnabled(enabled)
    }
    fun setHslTargetAxis(axis: Int) = hslHolder.setAxis(axis)
    fun setCurveTargetChannel(channel: ToneCurveChannel) = hslHolder.setCurveChannel(channel)
    fun beginHslTarget(x: Float, y: Float, keyDelta: Float? = null) = hslHolder.begin(x, y, keyDelta)
    fun moveHslTarget(delta: Float) = hslHolder.move(delta)
    fun endHslTarget() = hslHolder.end()
    fun cancelHslTarget() = hslHolder.cancel()
    fun rejectHslTarget() = hslHolder.reject()
    fun keyHslTarget(delta: Float) = hslHolder.key(delta)

    fun setWbProbeEnabled(enabled: Boolean) {
        if (enabled) {
            hslHolder.setEnabled(false)
            pointColorEyedropperState.value = false
        }
        wbHolder.setEnabled(enabled)
    }
    fun beginWbProbe(x: Float, y: Float, displayEdge: Int = 0) = wbHolder.begin(x, y, displayEdge)
    fun cancelWbProbe() = wbHolder.cancel()
    fun rejectWbProbe() = wbHolder.reject()

    fun setPointColorEyedropperEnabled(enabled: Boolean) {
        if (enabled) {
            hslHolder.setEnabled(false)
            wbHolder.setEnabled(false)
        }
        pointColorEyedropperState.value = enabled
    }
    fun setSelectedPointColorSwatch(index: Int) {
        selectedPointColorSwatchState.value = index.coerceAtLeast(0)
    }
    fun setSelectedSelectiveColorBand(index: Int) {
        selectedSelectiveColorBandState.value = index.coerceIn(0, 8)
    }
    fun samplePointColor(x: Float, y: Float) {
        val current = mutable.value
        val photo = current.photo ?: return
        if (!pointColorEyedropperState.value || !current.controlsEnabled || current.visibleEdits.isHDREditing) return
        if (current.draft?.group != AdjustmentGroup.POINT_COLOR || current.preview == null) return
        if (!x.isFinite() || !y.isFinite() || x !in 0f..1f || y !in 0f..1f) {
            pointColorEyedropperState.value = false
            return
        }
        val expectedSource = sourceRevision
        val pair = current.preview
        val tiles = current.detailTiles
        val overlay = current.detail
        scope.launch {
            val sample = withContext(Dispatchers.Default) {
                InspectionBitmap.samplePreview(pair.result, tiles, overlay, useNeutral = false, normX = x, normY = y, radiusPx = 1)
            }
            val latest = mutable.value
            if (sample == null || sourceRevision != expectedSource || latest.photo != photo ||
                latest.draft?.group != AdjustmentGroup.POINT_COLOR || !pointColorEyedropperState.value) {
                pointColorEyedropperState.value = false
                return@launch
            }
            val swatch = PointColorSwatch(
                srcHue = sample.hueDeg.toFloat().coerceIn(0f, 359.999f),
                srcSaturation = (sample.saturationPct / 100.0).toFloat().coerceIn(0f, 1f),
                srcLuminance = (sample.brightnessPct / 100.0).toFloat().coerceIn(0f, 1f),
            )
            val maxSwatches = AdjustmentFieldSpec.SubFields.PointColor.maxSwatches
            val currentList = latest.visibleEdits.pointColor.swatches.toMutableList()
            if (currentList.size < maxSwatches) {
                currentList.add(swatch)
                selectedPointColorSwatchState.value = currentList.lastIndex
            } else {
                val targetIndex = selectedPointColorSwatchState.value.coerceIn(0, maxSwatches - 1)
                currentList[targetIndex] = swatch
                selectedPointColorSwatchState.value = targetIndex
            }
            draftHolder.changeDraft(latest.visibleEdits.copy(pointColor = PointColorSettings(currentList)), interactive = false)
            pointColorEyedropperState.value = false
        }
    }
    fun cancelPointColorEyedropper() {
        pointColorEyedropperState.value = false
    }

    fun importPhoto(uri: Uri?) = importRecoveryHolder.importPhoto(uri)
    fun importPhoto(uri: Uri?, completed: (Boolean) -> Unit) = importRecoveryHolder.importPhoto(uri, completed)
    fun dismissUnusableImportRecovery() = importRecoveryHolder.dismissUnusableImportRecovery()
    fun resetUnusableImportRecord() = importRecoveryHolder.resetUnusableImportRecord()

    fun importLook(uri: Uri?) = lookHolder.importLook(uri)
    fun importLooks(uris: List<Uri>) = lookHolder.importLooks(uris)
    fun dismissLookImportReport() = lookHolder.dismissLookImportReport()
    fun resolveLookCompatibility(draft: LUTCompatibility?) = lookHolder.resolveLookCompatibility(draft)
    fun resolveDcpImport(choices: DcpImportChoices?) = lookHolder.resolveDcpImport(choices)
    fun renameLook(id: String, name: String) = lookHolder.renameLook(id, name)
    fun deleteLook(id: String) = lookHolder.deleteLook(id)
    fun deleteUnreadableLook(entry: UnreadableLook) = lookHolder.deleteUnreadableLook(entry)
    fun selectFilm(id: String): Boolean = lookHolder.selectFilm(id)
    fun switchToNeutralLook(): Boolean = lookHolder.switchToNeutralLook()

    fun beginHDRLookImport(): Boolean = hdrHolder.beginHDRLookImport()
    fun finishHDRLookImport(uri: Uri?) = hdrHolder.finishHDRLookImport(uri)
    fun applyHDRSilver(master: Boolean) = hdrHolder.applyHDRSilver(master)
    fun cancelHDRLookImport() = hdrHolder.cancelHDRLookImport()
    fun setHDRMode(enabled: Boolean) {
        if (enabled && state.value.photo?.isHDRSource == true && state.value.controlsEnabled && state.value.draft == null) {
            clearMasterRecipePreviewCache()
        }
        hdrHolder.setHDRMode(enabled)
    }
    fun applyHDRCameraDevelopment(development: HDRCameraDevelopmentSettings) = hdrHolder.applyHDRCameraDevelopment(development)
    fun changeHDRCameraDraft(settings: HDRCameraDevelopmentSettings) = hdrHolder.changeHDRCameraDraft(settings)
    fun beginHDRCameraProfileImport(): Boolean = hdrHolder.beginHDRCameraProfileImport()
    fun finishHDRCameraProfileImport(uri: Uri?) = hdrHolder.finishHDRCameraProfileImport(uri)

    fun refreshCameraInputProfileOptions(force: Boolean = false) =
        cameraInputProfileHolder.refreshOptions(force)
    fun selectEmbeddedMatrixInputProfile() =
        cameraInputProfileHolder.selectEmbeddedMatrix()
    fun selectDngEmbeddedInputProfile(entry: com.rawlab.android.engine.DngEmbeddedProfileEntry) =
        cameraInputProfileHolder.selectDngEmbedded(entry)
    fun selectImportedCameraInputProfile(record: com.rawlab.android.engine.StoredCameraInputProfileRecord) =
        cameraInputProfileHolder.selectImportedProfile(record)
    fun setCameraInputProfileHueSatMap(enabled: Boolean) =
        cameraInputProfileHolder.setHueSatMap(enabled)
    fun setCameraInputProfileLookTable(enabled: Boolean) =
        cameraInputProfileHolder.setLookTable(enabled)
    fun setCameraInputProfileToneCurve(enabled: Boolean) =
        cameraInputProfileHolder.setToneCurve(enabled)
    fun beginCameraInputProfileImport(): Boolean =
        cameraInputProfileHolder.beginImport()
    fun finishCameraInputProfileImport(uri: Uri?) =
        cameraInputProfileHolder.finishImport(uri)

    fun edit(requested: EditSettings, interactive: Boolean = false, clearProcessingMigration: Boolean = false) =
        previewCoordinator.edit(requested, interactive, clearProcessingMigration)
    fun updatePreviewSize(edge: Int) = draftHolder.updatePreviewSize(edge)
    fun beginDraft(group: AdjustmentGroup) {
        pointColorEyedropperState.value = false
        maskColorEyedropperState.value = false
        draftHolder.beginDraft(group)
        if (group == AdjustmentGroup.LOCAL_MASKS) {
            refreshLocalMaskOverlayIfNeeded()
        } else {
            clearLocalMaskOverlayCache(releaseProcessor = false)
        }
    }
    fun changeDraft(edits: EditSettings, interactive: Boolean = false) {
        draftHolder.changeDraft(edits, interactive)
        if (state.value.draft?.group == AdjustmentGroup.LOCAL_MASKS) {
            refreshLocalMaskOverlayIfNeeded()
        }
    }
    fun updateWorkspaceDraft(draft: AdjustmentDraft, interactive: Boolean = false) {
        draftHolder.updateDraftDirect(draft, interactive)
        if (draft.group == AdjustmentGroup.LOCAL_MASKS) {
            refreshLocalMaskOverlayIfNeeded()
        }
    }
    fun undoDraft() {
        draftHolder.undoDraft()
        if (state.value.draft?.group == AdjustmentGroup.LOCAL_MASKS) refreshLocalMaskOverlayIfNeeded()
    }
    fun redoDraft() {
        draftHolder.redoDraft()
        if (state.value.draft?.group == AdjustmentGroup.LOCAL_MASKS) refreshLocalMaskOverlayIfNeeded()
    }
    fun chooseGeometryRatio(ratio: GeometryRatio, portrait: Boolean) = draftHolder.chooseGeometryRatio(ratio, portrait)
    fun toggleGeometryLock() = draftHolder.toggleGeometryLock()
    fun swapGeometryRatio() = draftHolder.swapGeometryRatio()
    fun toggleGeometryGrid() = draftHolder.toggleGeometryGrid()
    fun applyDraft(completed: (Boolean) -> Unit = {}) {
        pointColorEyedropperState.value = false
        maskColorEyedropperState.value = false
        draftHolder.applyDraft { accepted ->
            if (accepted) clearLocalMaskOverlayCache(releaseProcessor = true)
            completed(accepted)
        }
    }
    fun discardDraft() {
        pointColorEyedropperState.value = false
        maskColorEyedropperState.value = false
        clearLocalMaskOverlayCache(releaseProcessor = true)
        draftHolder.discardDraft()
    }
    fun retry() = previewCoordinator.retry()
    fun autoExposure() = previewCoordinator.autoExposure()
    fun retrySave(completed: (Boolean) -> Unit = {}) = previewCoordinator.retrySave(completed)
    fun prepareReset(scope: EditorResetScope): EditorResetPreparation = draftHolder.prepareReset(scope)
    fun commitReset(prepared: PreparedEditorReset): Boolean = draftHolder.commitReset(prepared)
    fun setEditorActive(active: Boolean) {
        if (session.editorActive != active) session.activationRevision += 1
        session.editorActive = active
        masterRecipePreviewController.setEditorActive(active)
        if (!active) processingMigrationHolder.cancel(skipCurrentSource = true)
        else {
            processingMigrationHolder.resumeDeferredPreviewIfReady()
            processingMigrationHolder.startIfNeeded()
            viewport.scheduleDetailIfNeeded()
        }
    }
    fun rollbackProcessingMigration() = processingMigrationHolder.rollback()

    fun cancelAdjustmentInteraction() = adjustmentTransferHolder.cancelInteraction()
    fun undoAdjustment(completed: (List<AdjustmentOutcome>) -> Unit = {}) = adjustmentTransferHolder.undo(completed)
    fun redoAdjustment(completed: (List<AdjustmentOutcome>) -> Unit = {}) = adjustmentTransferHolder.redo(completed)
    fun performAdjustmentHistory(undo: Boolean, transactionID: UUID? = null, wholeTransaction: Boolean = false,
        skipping: Set<String> = emptySet(), completed: (List<AdjustmentOutcome>) -> Unit = {}) =
        adjustmentTransferHolder.performHistory(undo, transactionID, wholeTransaction, skipping, completed)
    fun executeAdjustmentHistory(request: EditorAdjustmentHistoryRequest, skipping: Set<String> = emptySet(),
        completed: (List<AdjustmentOutcome>) -> Unit = {}) =
        adjustmentTransferHolder.executeHistory(request, skipping, completed)
    internal fun acceptAdjustmentOutcomes(results: List<AdjustmentOutcome>, cachedTargets: Set<String> = emptySet(),
        expectedSourceToken: Long? = null): List<AdjustmentOutcome> =
        adjustmentTransferHolder.acceptOutcomes(results, cachedTargets, expectedSourceToken)
    fun copyAdjustments(scope: AdjustmentScope): AdjustmentPayload? = adjustmentTransferHolder.copy(scope)
    fun capturePresetAdjustments(scope: AdjustmentScope, completed: (Result<AdjustmentPayload>) -> Unit) =
        adjustmentTransferHolder.capturePreset(scope, completed)
    fun previewAdjustmentPayload(scope: AdjustmentScope): Result<AdjustmentPayload> = adjustmentTransferHolder.previewPayload(scope)
    fun adjustmentSummaryLookName(kind: String, id: String): String? = adjustmentTransferHolder.summaryLookName(kind, id)
    fun prepareAdjustmentPaste(payload: AdjustmentPayload, uris: List<Uri>,
        action: AdjustmentHistoryTransaction.Action = AdjustmentHistoryTransaction.Action.PASTE) =
        adjustmentTransferHolder.preparePaste(payload, uris, action)
    fun applyAdjustmentPaste(operation: PreparedAdjustmentTransfer, skipping: Set<String> = emptySet(),
        completed: (List<AdjustmentOutcome>) -> Unit = {}) =
        adjustmentTransferHolder.applyPaste(operation, skipping, completed)
    fun closeAdjustmentOperation() = adjustmentTransferHolder.closeOperation()
    fun showQuickPresets() = adjustmentTransferHolder.showQuickPresets()
    fun closeQuickPresets() = adjustmentTransferHolder.closeQuickPresets()
    fun cancelQuickPreset() = adjustmentTransferHolder.cancelQuickPreset()
    fun applyPresetToCurrentPhoto(preset: AdjustmentPreset) = adjustmentTransferHolder.applyPresetToCurrentPhoto(preset)
    fun undoQuickPreset() = adjustmentTransferHolder.undoQuickPreset()

    fun setGpuEnabled(enabled: Boolean) = previewCoordinator.setGpuEnabled(enabled)
    fun beginExport(completed: (Boolean) -> Unit = {}) = exportHolder.beginExport(completed)
    fun beginExportDestinationPick() = exportHolder.beginExportDestinationPick()
    fun returnToExportOptions() = exportHolder.returnToExportOptions()
    fun cancelExport() = exportHolder.cancelExport()
    fun export(destination: Uri?, format: ExportFormat, longEdge: Int? = null,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        tiffCompression: TiffCompression = TiffCompression.DEFLATE,
        exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
        jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT,
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false) =
        exportHolder.export(destination, format, longEdge, outputSharpening, tiffCompression,
            exportColorSpace, jpegQuality, includeLocation, includeSerialNumbers)
    fun dismissMessage() { mutable.value = mutable.value.copy(message = null) }

    fun reloadSnapshots() = snapshotHolder.reload()
    fun createSnapshot(name: String, completed: (Boolean) -> Unit = {}) = snapshotHolder.createSnapshot(name, completed)
    fun renameSnapshot(snapshot: com.rawlab.android.settings.EditSnapshot, newName: String, completed: (Boolean) -> Unit = {}) =
        snapshotHolder.renameSnapshot(snapshot, newName, completed)
    fun deleteSnapshot(snapshotId: String, completed: (Boolean) -> Unit = {}) =
        snapshotHolder.deleteSnapshot(snapshotId, completed)
    fun applySnapshot(snapshot: com.rawlab.android.settings.EditSnapshot, completed: (Boolean) -> Unit = {}) =
        snapshotHolder.applySnapshot(snapshot, completed)
    fun clearSnapshotNotices() = snapshotHolder.clearNotices()

    fun loadReferenceAlbumCandidates() = referenceHolder.loadAlbumCandidates()
    fun selectReferenceAlbumPhoto(albumPhoto: com.rawlab.android.photo.AlbumPhoto) =
        referenceHolder.selectAlbumPhoto(albumPhoto)
    fun selectReferenceExternalUri(uri: Uri) = referenceHolder.selectExternalUri(uri)
    fun selectReferenceSavedSnapshot(snapshot: com.rawlab.android.settings.EditSnapshot) =
        referenceHolder.selectSavedSnapshot(snapshot)
    fun clearReferenceView() = referenceHolder.clearReferenceView()

    fun addCollectionPhotos(uris: List<Uri>) = collectionHolder.addPhotos(uris)
    fun retainCurrentInCollection() = collectionHolder.retainCurrent()
    fun selectCollectionPhoto(id: String, selected: Boolean) = collectionHolder.selectPhoto(id, selected)
    fun selectCollectionAll(selected: Boolean) = collectionHolder.selectAll(selected)
    fun removeCollectionPhoto(id: String) = collectionHolder.removePhoto(id)
    fun refreshCollection() = collectionHolder.refresh()
    fun collectionSupportsHDRExport(skipping: Set<String> = emptySet()) = collectionHolder.supportsHDRExport(skipping)
    internal suspend fun estimateCollectionJpegSize(
        skipping: Set<String>,
        format: ExportFormat,
        longEdge: Int?,
        jpegQuality: Int,
        colorSpace: ExportColorSpace,
    ) = collectionHolder.estimateJpegSize(skipping, format, longEdge, jpegQuality, colorSpace)
    fun collectionDraftFailure(id: String): String? = collectionHolder.draftFailure(id)
    fun resolveCollectionDraft(apply: Boolean, completed: (Boolean) -> Unit = {}) = collectionHolder.resolveDraft(apply, completed)
    fun editCollectionPhoto(id: String, completed: (Boolean) -> Unit = {}) = collectionHolder.editPhoto(id, completed)
    fun returnToCollection(completed: (Boolean) -> Unit = {}) = collectionHolder.returnToCollection(completed)
    fun captureCollectionSynchronization(scope: AdjustmentScope, completed: (CollectionSynchronization?) -> Unit) =
        collectionHolder.captureSynchronization(scope, completed)
    fun prepareCollectionExport(skipping: Set<String>, format: ExportFormat, longEdge: Int?, destination: Uri?,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        tiffCompression: TiffCompression = TiffCompression.DEFLATE,
        exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false,
        jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT,
        completed: (CollectionExportReview?) -> Unit) =
        collectionHolder.prepareExport(skipping, format, longEdge, destination, completed,
            outputSharpening, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers, jpegQuality)
    fun freezeCollectionExport(review: CollectionExportReview, completed: (Boolean) -> Unit) =
        collectionHolder.freezeExport(review, completed)
    fun cancelCollectionExport() = collectionHolder.cancelExport()
    fun startCollectionExport(skipping: Set<String>, format: ExportFormat, longEdge: Int?, destination: Uri?,
        outputSharpening: OutputSharpening = OutputSharpening.OFF,
        tiffCompression: TiffCompression = TiffCompression.DEFLATE,
        exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false,
        jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT,
        completed: (Boolean) -> Unit = {}) =
        collectionHolder.startExport(skipping, format, longEdge, destination,
            outputSharpening, tiffCompression, exportColorSpace, includeLocation, includeSerialNumbers, jpegQuality, completed)

    fun beginBatch() = batchHolder.beginBatch()
    fun resumeBatch(job: BatchJob) = batchHolder.resumeBatch(job)
    fun closeBatch() = batchHolder.closeBatch()
    fun onBackground() = previewCoordinator.onBackground()

    internal fun protectedWorkingCopyFiles(): Set<File> {
        val result = LinkedHashSet<File>()
        state.value.photo?.file?.let(result::add)
        result.addAll(collectionHolder.ownedFiles())
        result.addAll(importRecoveryHolder.ownedFiles())
        result.addAll(adjustmentTransferHolder.protectedStagingFiles())
        batch.value?.state?.value?.job?.let { job ->
            result.add(job.source.sourceFile)
            job.source.lookFile?.let(result::add)
            for (row in job.rows) {
                result.add(row.target.sourceFile)
                row.target.frozen?.lookFile?.let(result::add)
            }
        }
        for (job in pendingBatch.value) {
            result.add(job.source.sourceFile)
            job.source.lookFile?.let(result::add)
            for (row in job.rows) {
                result.add(row.target.sourceFile)
                row.target.frozen?.lookFile?.let(result::add)
            }
        }
        return result
    }

    suspend fun inspectLocalImportedCopiesBytes(): Long = withContext(dependencies.ioDispatcher) {
        com.rawlab.android.photo.SettingsCacheCleaner.inspectLocalImportedCopiesBytes(
            cacheDir = appContext.cacheDir,
            journalRoot = File(appContext.filesDir, "RawLab/BatchJobs"),
            protectedFiles = protectedWorkingCopyFiles(),
            includeSystemPhotoImports = !systemPhotoHolder.hasActiveOrPendingImports && state.value.operation == Operation.NONE,
        )
    }

    suspend fun clearLocalImportedCopiesCache(): Long = withContext(dependencies.ioDispatcher) {
        if (state.value.operation != Operation.NONE ||
            state.value.committingAdjustments ||
            adjustmentTransferHolder.hasActivePreparations() ||
            collection.value.busy ||
            batch.value != null
        ) 0L
        else com.rawlab.android.photo.SettingsCacheCleaner.clearLocalImportedCopies(
            cacheDir = appContext.cacheDir,
            journalRoot = File(appContext.filesDir, "RawLab/BatchJobs"),
            protectedFiles = protectedWorkingCopyFiles(),
            includeSystemPhotoImports = !systemPhotoHolder.hasActiveOrPendingImports,
        )
    }

    override fun onCleared() {
        appContext.unregisterComponentCallbacks(memoryCallbacks)
        clearTransientCaches()
        draftHolder.preserveEditorDraft()
        previewCache.setForegroundBusy(photoPreviewOwner, false)
        previewCache.close()
        processingMigrationHolder.cancel()
        importRecoveryHolder.clearAll()
        session.disposed = true
        adjustmentTransferHolder.onDisposed()
        draftHolder.cancelResize()
        batchHolder.dispose()
        collectionHolder.close(storageRelease.releaserFor("collections"))
        lookHolder.close()
        viewport.close()
        adjustmentQueue.close()
        adjustmentTransferHolder.close()
        processingMigrationHolder.close()
        snapshotHolder.close()
        referenceHolder.close()
    }
}

internal fun isStage4EyedropperAvailabilityAcceptable(availability: HslTargetAvailability): Boolean =
    availability == HslTargetAvailability.AVAILABLE || availability == HslTargetAvailability.NEAR_GRAY

internal fun applyStage4EyedropperSample(
    component: LocalMaskComponent,
    sample: InspectionColorSample,
): LocalMaskComponent = when (component.kind) {
    MaskComponentKind.COLOR_RANGE -> component.copy(
        colorRange = component.colorRange.copy(
            srcHue = sample.hueDeg.toFloat().let { h -> if (h >= 360f || h < 0f) 0f else h },
            srcSaturation = (sample.saturationPct / 100.0).toFloat().coerceIn(0f, 1f),
            srcLuminance = (sample.brightnessPct / 100.0).toFloat().coerceIn(0f, 1f),
        ),
    )
    MaskComponentKind.LUMINANCE_RANGE -> {
        val lum = sample.luminance.toFloat().coerceIn(0f, 1f)
        val halfWidth = 0.15f
        component.copy(
            luminanceRange = component.luminanceRange.copy(
                low = (lum - halfWidth).coerceIn(0f, 1f),
                high = (lum + halfWidth).coerceIn(0f, 1f),
            ),
        )
    }
    else -> component
}
