package com.rawlab.android.editor.ui

import com.rawlab.android.ui.AppIcons

import com.rawlab.android.editor.controls.HslTargetActions
import com.rawlab.android.editor.controls.PointColorProbeActions
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.controls.WbProbeActions
import com.rawlab.android.editor.inspection.FocusPointProjection
import com.rawlab.android.editor.inspection.FocusPointStatus
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.editor.inspection.InspectionOverlayMode
import com.rawlab.android.editor.inspection.InspectionSessionState
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.PointerEventPass

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.ArrowBack
import androidx.compose.material.icons.outlined.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.platform.testTag
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.layout
import androidx.compose.ui.draw.alpha
import androidx.compose.animation.core.animateDpAsState
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.ui.semantics.*
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.AnnotatedString
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.runInterruptible
import kotlinx.coroutines.withContext
import com.rawlab.android.R
import com.rawlab.android.analytics.UsageFilmKind
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.*
import com.rawlab.android.editor.Operation
import com.rawlab.android.editor.canvas.PhotoCanvasState
import com.rawlab.android.editor.canvas.PhotoViewOptions
import com.rawlab.android.editor.canvas.ComparisonMode
import com.rawlab.android.editor.controls.AdjustmentHapticGate
import com.rawlab.android.editor.controls.LocalAdjustmentCancellation
import com.rawlab.android.editor.controls.LocalAdjustmentSession
import com.rawlab.android.editor.controls.LocalAdjustmentFocus
import com.rawlab.android.editor.controls.LocalAdjustmentHapticGate
import com.rawlab.android.editor.controls.LocalEditorHaptics
import com.rawlab.android.editor.controls.NumericControl
import com.rawlab.android.editor.controls.EDITOR_BOTTOM_DOCK_VERTICAL_INSET
import com.rawlab.android.editor.controls.EDITOR_SIDE_DOCK_VERTICAL_INSET
import com.rawlab.android.editor.controls.editorUsesSideDock
import com.rawlab.android.editor.controls.editorDockLayout
import com.rawlab.android.geometry.GeometryRatio
import com.rawlab.android.camera.CameraOriginalsSummary
import com.rawlab.android.photo.PhotoInfo
import com.rawlab.android.photo.PhotoInfoReader
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRRenditionSettings
import com.rawlab.android.ui.ToolIcon

internal fun filmSelectionChanged(edits: EditSettings, selectedId: String): Boolean =
    edits.film != selectedId || edits.recipeID != null

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun EditorScreen(state: EditorState, onAlbum: () -> Unit, onFile: () -> Unit,
    onEdit: (EditSettings, Boolean) -> Unit, onRetry: () -> Unit,
    onExport: () -> Unit, onMessageDismiss: () -> Unit, onLicenses: () -> Unit, onGpuChange: (Boolean) -> Unit,
    onCancelExport: () -> Unit = {},
    onCamera: () -> Unit = {},
    onHDRChange: (Boolean) -> Unit = {},
    onRollbackProcessing: () -> Unit = {},
    onHDRCameraDevelopment: (HDRCameraDevelopmentSettings) -> Unit = {},
    onImportHDRCameraProfile: () -> Unit = {},
    onHDRCameraDraftChange: (HDRCameraDevelopmentSettings) -> Unit = {},
    onRefreshCameraInputProfileOptions: () -> Unit = {},
    onSelectEmbeddedMatrixInputProfile: () -> Unit = {},
    onSelectDngEmbeddedInputProfile: (com.rawlab.android.engine.DngEmbeddedProfileEntry) -> Unit = {},
    onSelectImportedCameraInputProfile: (com.rawlab.android.engine.StoredCameraInputProfileRecord) -> Unit = {},
    onImportCameraInputProfile: () -> Unit = {},
    onCameraInputProfileHueSatMapChange: (Boolean) -> Unit = {},
    onCameraInputProfileLookTableChange: (Boolean) -> Unit = {},
    onCameraInputProfileToneCurveChange: (Boolean) -> Unit = {},
    onSaveRetry: () -> Unit = {},
    onCancelAdjustment: () -> Unit = {},
    cameraOriginalsInspect: suspend () -> CameraOriginalsSummary? = { null },
    cameraOriginalsPending: suspend () -> CameraOriginalsSummary? = { null },
    cameraOriginalsPrune: suspend () -> CameraOriginalsSummary? = { null },
    canUndoAdjustment: Boolean = false, canRedoAdjustment: Boolean = false, canPasteAdjustment: Boolean = false,
    onCopyAdjustments: () -> Unit = {}, onPasteAdjustments: () -> Unit = {}, onAdjustmentHistory: () -> Unit = {},
    onPresets: () -> Unit = {}, onClosePresets: () -> Unit = {}, quickPresetsVisible: Boolean = false,
    quickPresetContent: @Composable () -> Unit = {}, presetAction: AdjustmentPresetAction? = null,
    onPresetActionConsumed: () -> Unit = {}, onPresetActionReady: (AdjustmentPresetAction) -> Unit = {},
    onUndoAdjustment: () -> Unit = {}, onRedoAdjustment: () -> Unit = {},
    hslTarget: HslTargetActions = HslTargetActions(),
    wbProbe: WbProbeActions = WbProbeActions(),
    pointColorProbe: PointColorProbeActions = PointColorProbeActions(),
    selectedPointColorSwatch: Int = 0,
    onSelectedPointColorSwatchChange: (Int) -> Unit = {},
    selectedSelectiveColorBand: Int = 0,
    onSelectedSelectiveColorBandChange: (Int) -> Unit = {},
    onAutoExposure: () -> Unit = {},
    onBatchExport: () -> Unit = {},
    onCollection: () -> Unit = {}, collectionEditing: Boolean = false,
    onImportLook: () -> Unit = {}, onRenameLook: (String, String) -> Unit = { _, _ -> },
    onImportHDRLook: () -> Unit = {},
    onApplyHDRSilver: (Boolean) -> Unit = {},
    onCancelHDRLookImport: () -> Unit = {},
    onDeleteUnreadableLook: (com.rawlab.android.looks.UnreadableLook) -> Unit = {},
    onDeleteLook: (String) -> Unit = {}, onLookImportReportDismiss: () -> Unit = {},
    onAbout: () -> Unit = {}, updateVersion: String? = null,
    onPreviewSizeChange: (Int) -> Unit = {},
    onDetailRequest: (com.rawlab.android.editor.canvas.ViewportRoiRequest?) -> Unit = {},
    onDetailNeedsBeforeChange: (Boolean) -> Unit = {},
    onBeginDraft: (AdjustmentGroup) -> Unit = {}, onDraftEdit: (EditSettings, Boolean) -> Unit = { _, _ -> },
    onUndoDraft: () -> Unit = {}, onRedoDraft: () -> Unit = {},
    onApplyDraft: ((Boolean) -> Unit) -> Unit = { it(false) }, onDiscardDraft: () -> Unit = {},
    onGeometryRatio: (GeometryRatio, Boolean) -> Unit = { _, _ -> },
    onGeometryLock: () -> Unit = {}, onGeometrySwap: () -> Unit = {}, onGeometryGrid: () -> Unit = {},
    onFilmSelected: (UsageFilmKind) -> Unit = {},
    onSelectFilm: (String) -> Boolean = { false },
    onSwitchToNeutralLook: () -> Unit = { onSelectFilm("neutral") },
    onPrepareReset: (EditorResetScope) -> EditorResetPreparation = {
        EditorResetPreparation(EditorResetResult.Blocked("The current preview is not ready"))
    },
    onCommitReset: (PreparedEditorReset) -> Boolean = { false },
    onResetUnusableRecord: () -> Unit = {},
    onDismissUnusableRecord: () -> Unit = {}, onDismissOpenFailure: () -> Unit = {},
    systemPhotoRequest: SystemPhotoOpenRequest? = null,
    onSystemPhotoConsumed: (SystemPhotoOpenRequest) -> Unit = {},
    onSystemPhotoReady: (SystemPhotoOpenRequest, (Boolean) -> Unit) -> Unit = { _, finish -> finish(false) },
    sharpenMaskOverlay: android.graphics.Bitmap? = null, captureSharpeningMaskActive: Boolean = false,
    onSharpenMaskPreviewChange: (Boolean, Float, Float) -> Unit = { _, _, _ -> },
    onSharpenMaskSettingsChange: (Float, Float) -> Unit = { _, _ -> }, onCaptureSharpeningMaskPreviewChange: (Boolean) -> Unit = {},
    localMaskOverlay: android.graphics.Bitmap? = null,
    maskColorEyedropperEnabled: Boolean = false,
    onToggleMaskColorEyedropper: (Boolean) -> Unit = {},
    onUpdateWorkspaceDraft: (AdjustmentDraft, Boolean) -> Unit = { _, _ -> },
    onPickMaskColorRange: (Float, Float) -> Unit = { _, _ -> },
    onMaskBrushFull: () -> Unit = {}, subjectMask: SubjectMaskActions = SubjectMaskActions(),
    masterRecipePreviews: Map<String, android.graphics.Bitmap> = emptyMap(),
    onMasterRecipePickerVisibilityChange: (Boolean) -> Unit = {},
    snapshotLibrary: SnapshotLibraryUiState = SnapshotLibraryUiState(),
    onReloadSnapshots: () -> Unit = {},
    onCreateSnapshot: (String) -> Unit = {},
    onApplySnapshot: (com.rawlab.android.settings.EditSnapshot) -> Unit = {},
    onRenameSnapshot: (com.rawlab.android.settings.EditSnapshot, String) -> Unit = { _, _ -> },
    onDeleteSnapshot: (String) -> Unit = {},
    onClearSnapshotNotices: () -> Unit = {},
    referenceView: ReferenceViewState = ReferenceViewState(),
    referenceAlbumCandidates: List<com.rawlab.android.photo.AlbumPhoto> = emptyList(),
    onLoadReferenceAlbumCandidates: () -> Unit = {},
    onSelectReferenceAlbumPhoto: (com.rawlab.android.photo.AlbumPhoto) -> Unit = {},
    onOpenReferenceExternal: () -> Unit = {},
    onSelectReferenceSavedSnapshot: (com.rawlab.android.settings.EditSnapshot) -> Unit = {},
    onClearReferenceView: () -> Unit = {},
    focusPointProjection: FocusPointProjection? = null,
    focusPointUnavailableStatus: FocusPointStatus? = null,
    onFocusPointOverlayEnabledChange: (Boolean) -> Unit = {},
    onSettings: () -> Unit = {},
) {
    var view by rememberSaveable(stateSaver = listSaver<PhotoViewOptions, Any>(save = {
        listOf(it.comparisonEnabled, it.preferredMode.ordinal, it.margins, it.infoMode, it.purePreview)
    }, restore = { PhotoViewOptions(it[0] as Boolean, ComparisonMode.entries[it[1] as Int], it[2] as Boolean, it[3] as Int, it[4] as Boolean) })) { mutableStateOf(PhotoViewOptions()) }
    var inspection by rememberSaveable(
        stateSaver = listSaver<InspectionSessionState, Any?>(
            save = { it.saveToList() },
            restore = { InspectionSessionState.restoreFromList(it) },
        )
    ) { mutableStateOf(InspectionSessionState()) }
    var overlaySubmenuOpen by remember { mutableStateOf(false) }
    var workspaceOverlaySubmenuOpen by remember { mutableStateOf(false) }
    val compare = (view.comparisonEnabled || referenceView.isActive) && state.draft?.group != AdjustmentGroup.GEOMETRY
    var zoomMenu by remember { mutableStateOf(false) }
    var resetMenu by remember { mutableStateOf(false) }
    var expanded by rememberSaveable { mutableStateOf(true) }
    var toolOpen by rememberSaveable(state.photo?.identity) { mutableStateOf(false) }
    var draftOpened by rememberSaveable(state.photo?.identity) { mutableStateOf(state.draft != null) }
    var workspaceHistogram by rememberSaveable(state.photo?.identity) { mutableStateOf(false) }
    var fine by rememberSaveable(state.photo?.identity) { mutableStateOf(false) }
    var toolMenu by remember { mutableStateOf(false) }
    var workspaceCompareMenu by remember { mutableStateOf(false) }
    var menu by remember { mutableStateOf(false) }
    var snapshotSheetOpen by rememberSaveable(state.photo?.identity) { mutableStateOf(false) }
    var referenceSubmenuOpen by remember { mutableStateOf(false) }
    var workspaceReferenceSubmenuOpen by remember { mutableStateOf(false) }
    var referenceFolderPickerOpen by remember { mutableStateOf(false) }
    var referenceSnapshotPickerOpen by remember { mutableStateOf(false) }
    var processingContext by remember { mutableStateOf(false) }
    var tool by rememberSaveable { mutableIntStateOf(0) }
    var channel by rememberSaveable { mutableIntStateOf(0) }
    var gradingZone by rememberSaveable(state.photo?.identity, state.photo?.file?.absolutePath) { mutableStateOf(com.rawlab.android.settings.ColorGradingZone.SHADOWS) }
    var gradingGlobal by rememberSaveable(state.photo?.identity, state.photo?.file?.absolutePath) { mutableStateOf(false) }
    var pendingAll by remember(state.photo?.identity, state.photo?.file?.absolutePath) { mutableStateOf(false) }
    var prepareAllWhenReady by remember(state.photo?.identity, state.photo?.file?.absolutePath) { mutableStateOf(false) }
    var preparedReset by remember { mutableStateOf<PreparedEditorReset?>(null) }
    var blockedScope by remember { mutableStateOf<EditorResetScope?>(null) }
    var resetError by remember { mutableStateOf<Int?>(null) }
    var pendingLeave by remember(state.photo?.identity, state.photo?.file?.absolutePath) { mutableStateOf<(() -> Unit)?>(null) }
    var pendingSystemPhoto by remember { mutableStateOf<SystemPhotoOpenRequest?>(null) }
    var adjusting by remember { mutableStateOf(false) }
    LaunchedEffect(tool, state.edits.isHDREditing) {
        val normalized = EditorAdjustmentRules.normalizeTool(if (tool == 9) 8 else tool, state.edits.isHDREditing)
        if (normalized != tool) tool = normalized
    }
    LaunchedEffect(state.edits.isHDREditing) { if (quickPresetsVisible) onClosePresets(); tool = if (state.edits.isHDREditing) 2 else EditorAdjustmentRules.normalizeTool(tool, false) }
    val surroundingAlpha by animateFloatAsState(if (adjusting) .32f else 1f, tween(160), label = "adjustment-context")
    val context = LocalContext.current
    val preferences = remember(context) { context.getSharedPreferences("editor", android.content.Context.MODE_PRIVATE) }
    var haptics by rememberSaveable { mutableStateOf(preferences.getBoolean("haptics", true)) }
    DisposableEffect(preferences) {
        val listener = android.content.SharedPreferences.OnSharedPreferenceChangeListener { prefs, key ->
            if (key == "haptics") haptics = prefs.getBoolean("haptics", true)
        }
        preferences.registerOnSharedPreferenceChangeListener(listener)
        onDispose { preferences.unregisterOnSharedPreferenceChangeListener(listener) }
    }
    fun leave(action: () -> Unit) {
        if (pendingAll) return
        onCancelAdjustment()
        if (state.draft?.changed == true) pendingLeave = action
        else { toolOpen = false; if (state.draft != null) onDiscardDraft(); action() }
    }
    fun applyAndLeave() {
        onApplyDraft { accepted ->
            if (accepted) {
                val destination = pendingLeave
                pendingLeave = null
                toolOpen = false
                if (destination != null) destination()
            }
        }
    }
    fun cancelLeave() {
        pendingSystemPhoto?.let(onSystemPhotoConsumed)
        pendingSystemPhoto = null
        pendingLeave = null
        pendingAll = false; prepareAllWhenReady = false
    }
    LaunchedEffect(systemPhotoRequest?.id, state.operation, state.committingAdjustments, state.saveState, pendingAll, pendingLeave != null) {
        val request = systemPhotoRequest
        if (request != null && state.operation == Operation.NONE && !state.committingAdjustments &&
            state.saveState != EditSaveState.FAILED && !pendingAll && pendingLeave == null) {
            pendingSystemPhoto = request
            leave {
                pendingSystemPhoto = null
                onSystemPhotoReady(request) { accepted -> if (accepted) onSystemPhotoConsumed(request) }
            }
        }
    }
    LaunchedEffect(presetAction) {
        presetAction?.let { action ->
            onPresetActionConsumed()
            leave { onPresetActionReady(action) }
        }
    }
    val retrySave = { if (state.draft != null) { applyAndLeave(); Unit } else onSaveRetry() }
    val selectTool: (Int) -> Unit = { next ->
        if (quickPresetsVisible) onClosePresets()
        if (next != tool || !toolOpen) leave { tool = next; fine = false; draftOpened = false; toolOpen = true; expanded = true }
    }
    fun openQuickPresets() { onCancelAdjustment(); expanded = true; onPresets() }
    val selectGroup: (EditorAdjustmentGroup) -> Unit = { group ->
        if (EditorAdjustmentRules.isGroupAvailable(group, state.edits.isHDREditing)) {
            if (quickPresetsVisible) onClosePresets()
            leave { tool = EditorAdjustmentRules.defaultTool(group); expanded = true }
        }
    }

    fun finishAll() { pendingAll = false; prepareAllWhenReady = false }
    fun prepareReset(scope: EditorResetScope) {
        val result = onPrepareReset(scope)
        when (val outcome = result.result) {
            EditorResetResult.NoChange -> finishAll()
            is EditorResetResult.Blocked -> {
                blockedScope = scope
                resetError = when {
                    outcome.reason.contains("Unknown recipe") -> R.string.editor_reset_unknown_recipe
                    outcome.reason.contains("Missing white balance") -> R.string.editor_reset_missing_wb
                    outcome.reason.contains("preview") -> R.string.editor_reset_not_ready
                    outcome.reason.contains("represented") -> R.string.editor_reset_unrepresentable
                    else -> R.string.editor_reset_invalid
                }
                finishAll()
            }
            is EditorResetResult.Ready -> result.prepared?.let { prepared ->
                if (outcome.requiresConfirmation) preparedReset = prepared
                else if (!onCommitReset(prepared)) resetError = R.string.editor_reset_stale
            }
        }
    }
    val requestReset: (EditorResetScope) -> Unit = { scope ->
        if (!pendingAll) {
            if (scope == EditorResetScope.All) {
                if (state.draft?.changed == true || EditorAdjustmentRules.isModified(scope, state.edits, state.resetContext())) {
                    leave { pendingAll = true; prepareAllWhenReady = true }
                    pendingAll = true
                }
            } else prepareReset(scope)
        }
    }
    LaunchedEffect(pendingAll, prepareAllWhenReady, state.draft, state.exact, state.rendering, state.previewResizePending) {
        if (pendingAll && prepareAllWhenReady && state.draft == null && state.exact &&
            !state.rendering && !state.previewResizePending) {
            prepareAllWhenReady = false
            prepareReset(EditorResetScope.All)
        }
    }
    LaunchedEffect(tool, toolOpen, draftOpened, state.canBeginDraft, pendingAll) {
        if (toolOpen && !draftOpened && !pendingAll && state.draft == null && state.canBeginDraft)
            onBeginDraft(AdjustmentGroup.forTool(tool))
    }
    LaunchedEffect(state.draft?.group) {
        val draft = state.draft
        if (draft != null) {
            tool = draft.group.tool
            toolOpen = true
            draftOpened = true
        } else if (draftOpened) {
            draftOpened = false
            toolOpen = false
        }
    }
    BackHandler(enabled = toolOpen) { leave { toolOpen = false } }
    BackHandler(enabled = state.operation == Operation.PREPARE_EXPORT || state.operation == Operation.EXPORT, onBack = onCancelExport)
    BackHandler(enabled = state.importingHDRLook, onBack = onCancelHDRLookImport)
    if (pendingLeave != null) AlertDialog(onDismissRequest = { cancelLeave() },
        title = { Text(stringResource(R.string.adjustment_leave)) },
        confirmButton = { TextButton(onClick = { applyAndLeave() },
            enabled = state.canApplyDraft) { Text(stringResource(R.string.adjustment_apply)) } },
        dismissButton = {
            Column {
                TextButton(onClick = { toolOpen = false; onDiscardDraft(); pendingLeave?.invoke(); pendingLeave = null }) { Text(stringResource(R.string.adjustment_discard)) }
                TextButton(onClick = { cancelLeave() }) { Text(stringResource(R.string.adjustment_continue)) }
            }
        })
    if (state.recoverUnusableRecord) AlertDialog(
        onDismissRequest = onDismissUnusableRecord,
        title = { Text(stringResource(R.string.editor_reset_all_title)) },
        text = { Text(listOfNotNull(state.openFailure, stringResource(R.string.editor_reset_all_message)).joinToString("\n\n")) },
        confirmButton = {
            TextButton(onClick = onResetUnusableRecord, enabled = !state.committingAdjustments) {
                Text(stringResource(R.string.editor_reset_confirm))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismissUnusableRecord) {
                Text(stringResource(R.string.cancel))
            }
        },
    )
    if (snapshotSheetOpen && state.photo != null) {
        SnapshotSheet(
            state = snapshotLibrary,
            controlsEnabled = state.controlsEnabled && state.draft == null,
            onDismiss = {
                snapshotSheetOpen = false
                onClearSnapshotNotices()
            },
            onCreateSnapshot = onCreateSnapshot,
            onApplySnapshot = onApplySnapshot,
            onCompareSnapshotInReference = onSelectReferenceSavedSnapshot,
            onRenameSnapshot = onRenameSnapshot,
            onDeleteSnapshot = onDeleteSnapshot,
        )
    }
    if (referenceFolderPickerOpen) {
        AlertDialog(
            onDismissRequest = { referenceFolderPickerOpen = false },
            title = { Text(stringResource(R.string.compare_folder_photo)) },
            text = {
                if (referenceAlbumCandidates.isEmpty()) {
                    Text(
                        text = stringResource(R.string.reference_no_other_folder_photos),
                        modifier = Modifier.testTag("reference-folder-empty"),
                    )
                } else {
                    Column(
                        Modifier.fillMaxWidth().heightIn(max = 360.dp).verticalScroll(rememberScrollState()),
                        verticalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        for (candidate in referenceAlbumCandidates) {
                            OutlinedCard(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clickable {
                                        referenceFolderPickerOpen = false
                                        onSelectReferenceAlbumPhoto(candidate)
                                    }
                                    .testTag("reference-folder-item-${candidate.name}"),
                            ) {
                                Column(Modifier.padding(12.dp)) {
                                    Text(candidate.name, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                    Text(candidate.album, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                }
                            }
                        }
                    }
                }
            },
            confirmButton = {
                TextButton(onClick = { referenceFolderPickerOpen = false }) {
                    Text(stringResource(R.string.cancel))
                }
            },
        )
    }
    if (referenceSnapshotPickerOpen) {
        AlertDialog(
            onDismissRequest = { referenceSnapshotPickerOpen = false },
            title = { Text(stringResource(R.string.compare_saved_snapshot)) },
            text = {
                if (snapshotLibrary.snapshots.isEmpty()) {
                    Text(
                        text = stringResource(R.string.snapshots_empty_hint),
                        modifier = Modifier.testTag("reference-snapshot-empty"),
                    )
                } else {
                    Column(
                        Modifier.fillMaxWidth().heightIn(max = 360.dp).verticalScroll(rememberScrollState()),
                        verticalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        for (snap in snapshotLibrary.snapshots) {
                            OutlinedCard(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clickable {
                                        referenceSnapshotPickerOpen = false
                                        onSelectReferenceSavedSnapshot(snap)
                                    }
                                    .testTag("reference-snapshot-item-${snap.snapshotId}"),
                            ) {
                                Text(snap.name, Modifier.padding(12.dp), style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            }
                        }
                    }
                }
            },
            confirmButton = {
                TextButton(onClick = { referenceSnapshotPickerOpen = false }) {
                    Text(stringResource(R.string.cancel))
                }
            },
        )
    }
    preparedReset?.let { prepared ->
        EditorResetConfirmation(prepared, onDismiss = { preparedReset = null; finishAll() }) {
            preparedReset = null
            if (!onCommitReset(prepared)) resetError = R.string.editor_reset_stale
            finishAll()
        }
    }
    resetError?.let { message -> AlertDialog(onDismissRequest = { resetError = null },
        title = { Text(stringResource(R.string.editor_reset_blocked_title)) }, text = { Text(stringResource(message)) },
        confirmButton = { TextButton(onClick = { resetError = null }) { Text(stringResource(R.string.confirm)) } },
        dismissButton = {
            if (blockedScope != EditorResetScope.All && message in listOf(R.string.editor_reset_unknown_recipe,
                    R.string.editor_reset_missing_wb, R.string.editor_reset_unrepresentable)) {
                TextButton(onClick = { resetError = null; requestReset(EditorResetScope.All) }) {
                    Text(stringResource(R.string.editor_reset_all))
                }
            }
        }) }
    val sourceKey = "${state.photo?.identity?.value}:${state.photo?.file?.absolutePath}"
    val liveSourceKey by rememberUpdatedState(sourceKey)
    val liveTarget by rememberUpdatedState(hslTarget)
    val hdrMode = state.edits.isHDREditing
    val liveHDRMode by rememberUpdatedState(hdrMode)
    val liveWbProbe by rememberUpdatedState(wbProbe)
    val livePointColorProbe by rememberUpdatedState(pointColorProbe)
    val targetAxis = hslTarget.state.axis
    val targetCurveChannel = hslTarget.state.curveChannel
    val hslWorkspace = toolOpen && tool == 14 && state.draft?.group == AdjustmentGroup.HSL
    val curveWorkspace = toolOpen && tool == 6 && state.draft?.group == AdjustmentGroup.CURVE
    val targetWorkspace = hslWorkspace || curveWorkspace
    val liveTargetWorkspace by rememberUpdatedState(targetWorkspace)
    val targetMode = hslTarget.state.enabled && targetWorkspace
    val canvasTarget = if (targetMode) hslTarget.guarded {
        liveTargetWorkspace && liveTarget.state.enabled &&
            liveSourceKey == sourceKey && liveTarget.state.axis == targetAxis &&
            liveTarget.state.curveChannel == targetCurveChannel && liveHDRMode == hdrMode
    } else null
    val wbWorkspace = toolOpen && tool == 8 && !hdrMode && state.draft?.group == AdjustmentGroup.WHITE_BALANCE
    val liveWbWorkspace by rememberUpdatedState(wbWorkspace)
    val wbTargetMode = wbProbe.state.enabled && wbWorkspace
    val canvasWbProbe = if (wbTargetMode) wbProbe.guarded {
        liveWbWorkspace && liveWbProbe.state.enabled && liveSourceKey == sourceKey && !liveHDRMode
    } else null
    val pointColorWorkspace = toolOpen && tool == 29 && !hdrMode && state.draft?.group == AdjustmentGroup.POINT_COLOR
    val livePointColorWorkspace by rememberUpdatedState(pointColorWorkspace)
    val pointColorTargetMode = pointColorProbe.enabled && pointColorWorkspace
    val canvasPointColorProbe = if (pointColorTargetMode) pointColorProbe.guarded {
        livePointColorWorkspace && livePointColorProbe.enabled && liveSourceKey == sourceKey && !liveHDRMode
    } else null
    LaunchedEffect(targetWorkspace) { if (!targetWorkspace && liveTarget.state.enabled) liveTarget.enabled(false) }
    LaunchedEffect(wbWorkspace) { if (!wbWorkspace && liveWbProbe.state.enabled) liveWbProbe.enabled(false) }
    LaunchedEffect(pointColorWorkspace) { if (!pointColorWorkspace && livePointColorProbe.enabled) livePointColorProbe.setEnabled(false) }
    val masterRecipePickerVisible = state.photo != null && !view.purePreview &&
        toolOpen && !quickPresetsVisible && tool == 15 && !hdrMode
    val liveOnMasterRecipePickerVisibilityChange by rememberUpdatedState(onMasterRecipePickerVisibilityChange)
    LaunchedEffect(masterRecipePickerVisible) {
        liveOnMasterRecipePickerVisibilityChange(masterRecipePickerVisible)
    }
    DisposableEffect(Unit) {
        onDispose { liveOnMasterRecipePickerVisibilityChange(false) }
    }
    LaunchedEffect(targetMode, wbTargetMode, pointColorTargetMode) {
        if (targetMode || wbTargetMode || pointColorTargetMode) {
            view = view.cancelHold()
            if (inspection.monitorEnabled) inspection = inspection.copy(monitorEnabled = false)
        }
    }
    BackHandler(targetMode) { hslTarget.enabled(false) }
    BackHandler(wbTargetMode) { wbProbe.enabled(false) }
    BackHandler(pointColorTargetMode) { pointColorProbe.setEnabled(false) }
    BackHandler(subjectMask.handlesBack, subjectMask::handleBack)
    val cancelAdjustment = onCancelAdjustment
    val cancelRuler: (() -> Unit) -> Unit = { restore ->
        if (liveSourceKey == sourceKey) {
            if (state.draft == null) cancelAdjustment() else restore()
        }
    }
    var viewSource by rememberSaveable { mutableStateOf(sourceKey) }
    val photoCanvas = rememberSaveable(sourceKey, saver = PhotoCanvasState.Saver) { PhotoCanvasState() }
    fun togglePure() {
        if (view.purePreview) { photoCanvas.exitPure(); view = view.copy(purePreview = false, holdingBefore = false) }
        else if (state.draft?.group != AdjustmentGroup.GEOMETRY && state.controlsEnabled && state.preview != null) {
            photoCanvas.enterPure(); view = view.enterPure(true)
        }
    }
    val holdBefore: (Boolean) -> Unit = { held -> view = if (held) view.beginHold(state.draft?.group != AdjustmentGroup.GEOMETRY && state.controlsEnabled) else view.cancelHold() }
    LaunchedEffect(toolOpen) {
        overlaySubmenuOpen = false
        workspaceOverlaySubmenuOpen = false
        toolMenu = false
        menu = false
    }
    LaunchedEffect(sourceKey) {
        if (viewSource != sourceKey) {
            view = view.forNewPhoto(); viewSource = sourceKey
            inspection = inspection.resetForNewSource()
            com.rawlab.android.editor.inspection.InspectionBitmap.clearOverlayCache()
            overlaySubmenuOpen = false
            workspaceOverlaySubmenuOpen = false
            toolMenu = false
            menu = false
            snapshotSheetOpen = false
            referenceSubmenuOpen = false
            workspaceReferenceSubmenuOpen = false
            referenceFolderPickerOpen = false
            referenceSnapshotPickerOpen = false
        }
    }
    val liveOnFocusPointOverlayEnabledChange by rememberUpdatedState(onFocusPointOverlayEnabledChange)
    LaunchedEffect(inspection.focusPointOverlayEnabled, sourceKey) {
        liveOnFocusPointOverlayEnabledChange(inspection.focusPointOverlayEnabled)
    }
    val liveOnRefreshCameraInputProfileOptions by rememberUpdatedState(onRefreshCameraInputProfileOptions)
    LaunchedEffect(processingContext, state.photo?.identity) {
        if (processingContext && state.photo != null) {
            liveOnRefreshCameraInputProfileOptions()
        }
    }
    LaunchedEffect(state.draft != null) {
        if (state.draft != null) { photoCanvas.exitPure(); view = view.copy(purePreview = false, holdingBefore = false) }
    }
    val lifecycle = LocalLifecycleOwner.current.lifecycle
    DisposableEffect(lifecycle) {
        val observer = LifecycleEventObserver { _, event -> if (event == Lifecycle.Event.ON_PAUSE || event == Lifecycle.Event.ON_STOP) { onClosePresets(); view = view.cancelHold(); liveTarget.cancel(); liveWbProbe.cancel(); livePointColorProbe.cancel() } }
        lifecycle.addObserver(observer)
        onDispose { lifecycle.removeObserver(observer); view = view.cancelHold(); liveTarget.cancel(); liveWbProbe.cancel(); livePointColorProbe.cancel() }
    }
    val windowFocused = LocalWindowInfo.current.isWindowFocused
    DisposableEffect(windowFocused, pendingLeave != null) { subjectMask.setWindowReady(windowFocused && pendingLeave == null); onDispose { subjectMask.setWindowReady(false) } }
    LaunchedEffect(windowFocused, menu, zoomMenu, pendingLeave, preparedReset, state.recoverUnusableRecord, state.operation) {
        if (!windowFocused || menu || zoomMenu || pendingLeave != null || preparedReset != null || state.recoverUnusableRecord || state.operation != Operation.NONE) { view = view.cancelHold(); liveTarget.cancel(); liveWbProbe.cancel(); livePointColorProbe.cancel() }
    }
    BackHandler(quickPresetsVisible) { onClosePresets() }
    BackHandler(view.purePreview) { togglePure() }
    BackHandler(
        !toolOpen && !quickPresetsVisible && !view.purePreview &&
            state.operation == Operation.NONE && !state.importingHDRLook &&
            inspection.overlay.isActive,
    ) {
        inspection = inspection.dismissOverlay()
    }
    val photoInfo by produceState<PhotoInfo?>(null, state.photo?.file?.absolutePath) {
        value = null
        val photo = state.photo ?: return@produceState
        value = runInterruptible(Dispatchers.IO) {
            try {
                PhotoInfoReader.read(photo.file, photo.name)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (_: Throwable) {
                PhotoInfo(fileName = photo.name)
            }
        }
    }
    val snackbar = remember { SnackbarHostState() }
    val snackbarScope = rememberCoroutineScope()
    LaunchedEffect(state.message) {
        state.message?.let { snackbar.showSnackbar(it); onMessageDismiss() }
    }
    state.lookImportReport?.takeIf { state.pendingLookImports.isEmpty() && !state.lookImportPreparing }?.let { report ->
        AlertDialog(onDismissRequest = onLookImportReportDismiss,
            title = { Text(stringResource(R.string.look_import_result)) },
            text = { Text(report, Modifier.heightIn(max = 320.dp).verticalScroll(rememberScrollState())) },
            confirmButton = { TextButton(onClick = onLookImportReportDismiss) { Text(stringResource(R.string.confirm)) } })
    }
    val hapticGate = remember { AdjustmentHapticGate() }
    CompositionLocalProvider(LocalEditorHaptics provides haptics, LocalAdjustmentFocus provides { adjusting = it },
        LocalAdjustmentHapticGate provides hapticGate, LocalAdjustmentCancellation provides cancelRuler) {
    val currentDock by rememberUpdatedState<@Composable (Modifier, Boolean, Boolean) -> Unit>({ modifier, side, compact ->
        val dockTool = tool
        AdjustmentDock(state, modifier, dockTool, selectTool, expanded, {
            if (quickPresetsVisible) onClosePresets()
            if (targetMode) expanded = !expanded else leave { expanded = !expanded }
        },
            compare, { view = view.toggleComparison() }, onEdit, onImportLook,
            { id, name -> leave { onRenameLook(id, name) } }, { id -> leave { onDeleteLook(id) } },
            onAutoExposure, onDraftEdit, { applyAndLeave(); Unit }, { toolOpen = false; onDiscardDraft() },
            onFilmSelected, onGeometryRatio, selectGroup, channel, { onCancelAdjustment(); channel = it }, requestReset, side, !pendingAll, compact,
            onGeometryLock, onGeometrySwap, onGeometryGrid, onPresets = { if (quickPresetsVisible) onClosePresets() else openQuickPresets() },
            quickPresetsVisible = quickPresetsVisible, quickPresetContent = quickPresetContent, gradingZone = gradingZone,
            onGradingZoneChange = { onCancelAdjustment(); gradingZone = it },
            gradingGlobal = gradingGlobal, onGradingGlobalChange = { onCancelAdjustment(); gradingGlobal = it },
            hslTarget = hslTarget, wbProbe = wbProbe,
            pointColorProbe = pointColorProbe,
            selectedPointColorSwatch = selectedPointColorSwatch,
            onSelectedPointColorSwatchChange = onSelectedPointColorSwatchChange,
            selectedSelectiveColorBand = selectedSelectiveColorBand,
            onSelectedSelectiveColorBandChange = onSelectedSelectiveColorBandChange,
            onSelectFilm = onSelectFilm,
            onImportHDRLook = onImportHDRLook, onApplyHDRSilver = onApplyHDRSilver,
            onRollbackProcessing = onRollbackProcessing, toolOpen = toolOpen, fine = fine, onDeleteUnreadableLook = onDeleteUnreadableLook,
            processingContext = processingContext, onDismissProcessingContext = { processingContext = false },
            onToolUnavailable = { reason ->
                snackbarScope.launch {
                    snackbar.currentSnackbarData?.dismiss()
                    snackbar.showSnackbar(reason)
                }
            },
            hdrProcessingContent = {
                if (state.photo?.isHDRSource == true) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(stringResource(R.string.hdr_editing), Modifier.weight(1f))
                        Switch(state.edits.isHDREditing, onHDRChange, enabled = state.controlsEnabled && state.draft == null,
                            modifier = Modifier.testTag("hdr-editing"))
                    }
                }
                state.edits.hdr?.takeIf { state.edits.isHDREditing }?.let { hdr ->
                    var hdrExpanded by rememberSaveable(sourceKey) { mutableStateOf(false) }
                    TextButton(onClick = { hdrExpanded = !hdrExpanded }, modifier = Modifier.testTag("hdr-rendition")) {
                        Text(stringResource(R.string.hdr_rendition))
                    }
                    if (hdrExpanded) CompositionLocalProvider(LocalAdjustmentSession provides sourceKey,
                        LocalAdjustmentCancellation provides { _ -> if (liveSourceKey == sourceKey) onCancelAdjustment() }) {
                        HDRRenditionRows(hdr.renditionSettings, state.controlsEnabled && state.draft == null) { next, dragging ->
                            if (liveSourceKey == sourceKey) onEdit(state.edits.copy(hdr = hdr.withRendition(next)), dragging)
                        }
                    }
                    if (state.photo?.isCameraRawHDR == true && state.photo.hdrSource?.isProRAW != true) {
                        var cameraOpen by rememberSaveable(sourceKey) { mutableStateOf(false) }
                        TextButton(onClick = { cameraOpen = !cameraOpen }, enabled = !state.importingHDRCameraProfile,
                            modifier = Modifier.testTag("hdr-camera")) { Text("HDR RAW") }
                        if (cameraOpen) HDRCameraDevelopmentRows(hdr.cameraSettings,
                            state.controlsEnabled && state.draft == null && !state.rendering && !state.importingHDRCameraProfile,
                            state.photo.hdrSource?.supportsBayerDevelopment == true, onHDRCameraDevelopment, onImportHDRCameraProfile,
                            state.hdrCameraDraftSettings ?: hdr.cameraSettings, onHDRCameraDraftChange)
                    }
                }
            },
            inputProfileProcessingContent = {
                CameraInputProfileProcessingSection(
                    state = state,
                    onSelectEmbeddedMatrix = onSelectEmbeddedMatrixInputProfile,
                    onSelectDngEmbedded = onSelectDngEmbeddedInputProfile,
                    onSelectImported = onSelectImportedCameraInputProfile,
                    onImportDcp = onImportCameraInputProfile,
                    onHueSatMapChange = onCameraInputProfileHueSatMapChange,
                    onLookTableChange = onCameraInputProfileLookTableChange,
                    onToneCurveChange = onCameraInputProfileToneCurveChange,
                )
            },
            workspaceIsCurrent = { toolOpen && tool == dockTool && !pendingAll },
            onSharpenMaskPreviewChange = onSharpenMaskPreviewChange, onSharpenMaskSettingsChange = onSharpenMaskSettingsChange,
            captureSharpening = CaptureSharpeningUiActions(captureSharpeningMaskActive, onCaptureSharpeningMaskPreviewChange,
                photoCanvas.zoom?.scale ?: 1f, { photoCanvas.zoom = com.rawlab.android.editor.canvas.PhotoZoom(1f) }),
            onWorkspaceDraftUpdate = onUpdateWorkspaceDraft,
            maskColorEyedropperEnabled = maskColorEyedropperEnabled, onToggleMaskColorEyedropper = onToggleMaskColorEyedropper, subjectMask = subjectMask,
            masterRecipePreviews = masterRecipePreviews)
    })
    val resetPresentation = if (state.photo != null && !view.purePreview) EditorWorkspaceResetPresentation.make(
        state = state, toolOpen = toolOpen, quickPresetsVisible = quickPresetsVisible,
        tool = tool, channel = channel, gradingZone = gradingZone, pendingAll = pendingAll, globalSelected = gradingGlobal,
    ) else null
    LaunchedEffect(resetPresentation?.isEnabled) { if (resetPresentation?.isEnabled != true) resetMenu = false }
    @Composable fun workspaceActions(modifier: Modifier) {
        if (state.photo != null && !view.purePreview) Row(
            modifier.fillMaxWidth().alpha(surroundingAlpha),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Surface(
                shape = CircleShape,
                color = Color.Black.copy(alpha = 0.62f),
                contentColor = Color.White,
                border = BorderStroke(1.dp, Color.White.copy(alpha = 0.14f)),
            ) {
                Row(Modifier.padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically) {
                    ToolIcon(AppIcons.Outlined.Undo, R.string.transfer_undo,
                        (if (toolOpen) (state.draft?.canUndo == true || subjectMask.objectSelect.state.canStepBack) else canUndoAdjustment) && state.controlsEnabled,
                        Modifier.testTag("workspace-undo")) {
                        if (toolOpen) onUndoDraft() else onUndoAdjustment()
                    }
                    ToolIcon(AppIcons.Outlined.Redo, R.string.transfer_redo,
                        (if (toolOpen) state.draft?.canRedo == true else canRedoAdjustment) && state.controlsEnabled,
                        Modifier.testTag("workspace-redo")) {
                        if (toolOpen) onRedoDraft() else onRedoAdjustment()
                    }
                    resetPresentation?.let { presentation ->
                        Box {
                            ToolIcon(AppIcons.Outlined.SettingsBackupRestore, R.string.reset, presentation.isEnabled) {
                                resetMenu = true
                            }
                            if (resetMenu) EditorResetMenu(presentation, onDismiss = { resetMenu = false }) { scope ->
                                resetMenu = false
                                requestReset(scope)
                            }
                        }
                    }
                }
            }
            Spacer(Modifier.weight(1f))
            if (toolOpen && fine) {
                Surface(
                    onClick = { fine = false },
                    shape = CircleShape,
                    color = Color.Black.copy(alpha = 0.72f),
                    contentColor = MaterialTheme.colorScheme.primary,
                    border = BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.65f)),
                    modifier = Modifier.heightIn(min = 32.dp).testTag("adjustment-fine-badge"),
                ) {
                    Text(
                        stringResource(R.string.adjustment_fine),
                        modifier = Modifier.padding(horizontal = 10.dp, vertical = 6.dp),
                        style = MaterialTheme.typography.labelMedium,
                    )
                }
            }
            Spacer(Modifier.weight(1f))
            Surface(
                shape = CircleShape,
                color = Color.Black.copy(alpha = 0.62f),
                contentColor = Color.White,
                border = BorderStroke(1.dp, Color.White.copy(alpha = 0.14f)),
            ) {
                Row(Modifier.padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically) {
                    ToolIcon(AppIcons.Outlined.Compare, R.string.editor_compare_enable, state.draft?.group != AdjustmentGroup.GEOMETRY) {
                        if (referenceView.isActive) {
                            onClearReferenceView()
                            view = view.copy(comparisonEnabled = false, holdingBefore = false)
                        } else {
                            view = view.toggleComparison()
                        }
                    }
                    if (toolOpen) Box(Modifier.testTag("workspace-more")) {
                        ToolIcon(AppIcons.Outlined.MoreHoriz, R.string.more) { toolMenu = true }
                        DropdownMenu(toolMenu, { toolMenu = false }) {
                            DropdownMenuItem(text = { Text(stringResource(R.string.camera_title)) },
                                modifier = Modifier.testTag("workspace-camera"), enabled = state.operation == Operation.NONE,
                                onClick = { toolMenu = false; onCancelAdjustment(); onCamera() })
                            DropdownMenuItem(text = { Text(stringResource(R.string.preset_library)) },
                                modifier = Modifier.testTag("workspace-presets"), onClick = { toolMenu = false; openQuickPresets() })
                            DropdownMenuItem(text = { Text(stringResource(R.string.edit_snapshots_title)) },
                                modifier = Modifier.testTag("workspace-snapshots"),
                                enabled = state.photo != null,
                                onClick = { toolMenu = false; onReloadSnapshots(); snapshotSheetOpen = true })
                            DropdownMenuItem(text = { Text(stringResource(R.string.compare_and_reference_view)) },
                                modifier = Modifier.testTag("workspace-reference"),
                                enabled = state.photo != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                                onClick = { toolMenu = false; workspaceReferenceSubmenuOpen = true })
                            val workspaceInfoLabel = stringResource(editorPhotoInfoModeLabelRes(view.infoMode))
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.editor_photo_info)) },
                                modifier = Modifier.semantics { stateDescription = workspaceInfoLabel },
                                leadingIcon = { if (view.infoMode != 0) Icon(Icons.Outlined.Check, null) },
                                trailingIcon = {
                                    Text(
                                        workspaceInfoLabel,
                                        style = MaterialTheme.typography.labelSmall,
                                        color = if (view.infoMode != 0) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
                                    )
                                },
                                onClick = { view = view.copy(infoMode = (view.infoMode + 1) % 3); toolMenu = false },
                            )
                            DropdownMenuItem(text = { Text(stringResource(R.string.editor_rgb_histogram)) },
                                modifier = Modifier.testTag("workspace-histogram"),
                                leadingIcon = { if (workspaceHistogram) Icon(Icons.Outlined.Check, null) },
                                onClick = { workspaceHistogram = !workspaceHistogram; toolMenu = false })
                            DropdownMenuItem(text = { Text(stringResource(R.string.sampling_monitor)) },
                                modifier = Modifier.testTag("inspection-sampling-toggle"),
                                leadingIcon = { if (inspection.monitorEnabled) Icon(Icons.Outlined.Check, null) },
                                enabled = state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                                onClick = {
                                    val next = !inspection.monitorEnabled
                                    if (next) { hslTarget.enabled(false); wbProbe.enabled(false) }
                                    inspection = inspection.copy(monitorEnabled = next)
                                    toolMenu = false
                                })
                            DropdownMenuItem(text = { Text(stringResource(R.string.focus_point_toggle)) },
                                modifier = Modifier.testTag("inspection-focus-point-toggle"),
                                leadingIcon = { if (inspection.focusPointOverlayEnabled) Icon(Icons.Outlined.Check, null) },
                                enabled = state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                                onClick = {
                                    val next = !inspection.focusPointOverlayEnabled
                                    inspection = inspection.copy(focusPointOverlayEnabled = next)
                                    onFocusPointOverlayEnabledChange(next)
                                    toolMenu = false
                                })
                            DropdownMenuItem(text = { Text(stringResource(R.string.overlay_gray_50)) },
                                modifier = Modifier.testTag("inspection-gray50-menu"),
                                leadingIcon = { if (inspection.overlay == InspectionOverlayMode.NEUTRAL_GRAY_50) Icon(Icons.Outlined.Check, null) },
                                enabled = state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                                onClick = { inspection = inspection.toggleNeutralGray50(); toolMenu = false })
                            DropdownMenuItem(text = { Text(stringResource(R.string.overlay_section)) },
                                modifier = Modifier.testTag("inspection-overlay-menu"),
                                enabled = state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                                onClick = { toolMenu = false; workspaceOverlaySubmenuOpen = true })
                            if (targetWorkspace) DropdownMenuItem(text = { Text(stringResource(R.string.hsl_target)) },
                                onClick = { hslTarget.enabled(!hslTarget.state.enabled); toolMenu = false })
                            DropdownMenuItem(text = { Text(stringResource(R.string.adjustment_fine)) },
                                leadingIcon = { if (fine) Icon(Icons.Outlined.Check, null) },
                                modifier = Modifier.testTag("adjustment-fine").semantics { selected = fine }, onClick = { fine = !fine; toolMenu = false })
                            DropdownMenuItem(text = { Text(stringResource(R.string.editor_compare_mode)) },
                                enabled = state.draft?.group != AdjustmentGroup.GEOMETRY,
                                onClick = { toolMenu = false; workspaceCompareMenu = true })
                            DropdownMenuItem(text = { Text(stringResource(R.string.editor_preview_enter)) },
                                onClick = { toolMenu = false; togglePure() })
                            DropdownMenuItem(text = { Text(stringResource(R.string.photo_processing_settings)) },
                                modifier = Modifier.testTag("processing-settings"),
                                onClick = { toolMenu = false; processingContext = true })
                        }
                        DropdownMenu(workspaceCompareMenu, { workspaceCompareMenu = false }) {
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.editor_compare_side_by_side)) },
                                leadingIcon = { if (view.preferredMode == ComparisonMode.SIDE_BY_SIDE) Icon(Icons.Outlined.Check, null) },
                                onClick = { view = view.selectComparison(ComparisonMode.SIDE_BY_SIDE); workspaceCompareMenu = false },
                            )
                            DropdownMenuItem(
                                text = { Text(stringResource(R.string.editor_compare_wipe)) },
                                leadingIcon = { if (view.preferredMode == ComparisonMode.WIPE) Icon(Icons.Outlined.Check, null) },
                                onClick = { view = view.selectComparison(ComparisonMode.WIPE); workspaceCompareMenu = false },
                            )
                        }
                        InspectionOverlayDropdownMenu(
                            expanded = workspaceOverlaySubmenuOpen,
                            selected = inspection.overlay,
                            onDismissRequest = { workspaceOverlaySubmenuOpen = false },
                        ) { mode ->
                            inspection = inspection.selectOverlay(mode)
                            workspaceOverlaySubmenuOpen = false
                        }
                        ReferenceCompareDropdownMenu(
                            expanded = workspaceReferenceSubmenuOpen,
                            referenceActive = referenceView.isActive,
                            onDismissRequest = { workspaceReferenceSubmenuOpen = false },
                            onBeforeAfter = {
                                workspaceReferenceSubmenuOpen = false
                                onClearReferenceView()
                                view = view.copy(comparisonEnabled = true, holdingBefore = false)
                            },
                            onFolderPhoto = {
                                workspaceReferenceSubmenuOpen = false
                                onLoadReferenceAlbumCandidates()
                                referenceFolderPickerOpen = true
                            },
                            onExternalReference = {
                                workspaceReferenceSubmenuOpen = false
                                onOpenReferenceExternal()
                            },
                            onSavedSnapshot = {
                                workspaceReferenceSubmenuOpen = false
                                onReloadSnapshots()
                                referenceSnapshotPickerOpen = true
                            },
                            onExitReference = {
                                workspaceReferenceSubmenuOpen = false
                                onClearReferenceView()
                            },
                        )
                    }
                }
            }
        }
    }
    val retainedDock = remember { movableContentOf<Modifier, Boolean, Boolean> { modifier, side, compact -> currentDock(modifier, side, compact) } }
    Scaffold(modifier = Modifier.pointerInput(targetMode) {
        if (targetMode) awaitPointerEventScope {
            while (true) {
                val event = awaitPointerEvent(PointerEventPass.Initial)
                if (event.changes.count { it.pressed } >= 2) liveTarget.cancel()
            }
        }
    }, snackbarHost = { SnackbarHost(snackbar) }, topBar = {
        if (!view.purePreview && !toolOpen) CenterAlignedTopAppBar(modifier = Modifier.alpha(surroundingAlpha), title = {
            Text(state.photo?.name ?: "RawLab", style = MaterialTheme.typography.titleMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }, navigationIcon = {
            ToolIcon(if (state.photo != null) Icons.AutoMirrored.Outlined.ArrowBack else AppIcons.Outlined.PhotoLibrary, R.string.open_album, state.operation == Operation.NONE) { leave(onAlbum) }
        }, actions = {
            if (state.photo == null) {
                IconButton(
                    onClick = { leave(onSettings) },
                    enabled = state.operation == Operation.NONE,
                    modifier = Modifier.testTag("editor.settings.toolbar"),
                ) {
                    Icon(AppIcons.Outlined.Settings, contentDescription = stringResource(R.string.app_settings))
                }
            }
            IconButton(onClick = { onCancelAdjustment(); onCamera() }, enabled = state.operation == Operation.NONE,
                modifier = Modifier.testTag("editor-camera")) {
                Icon(AppIcons.Outlined.CameraAlt, stringResource(R.string.camera_title))
            }
            ToolIcon(AppIcons.Outlined.SaveAlt, R.string.export, state.canExport, onClick = onExport)
            Box(Modifier.testTag("editor-menu")) {
                ToolIcon(Icons.Outlined.MoreVert, R.string.more) { menu = true }
                DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                    DropdownMenuItem(text = { Text(stringResource(R.string.open_file)) }, enabled = state.operation == Operation.NONE,
                        leadingIcon = { Icon(AppIcons.Outlined.FolderOpen, null) }, onClick = { menu = false; leave(onFile) })
                    DropdownMenuItem(text = { Text(if (collectionEditing) stringResource(R.string.collection_return) else stringResource(R.string.collection_title)) },
                        enabled = state.operation == Operation.NONE, modifier = Modifier.testTag("collection-menu"),
                        leadingIcon = { Icon(AppIcons.Outlined.Collections, null) }, onClick = {
                            menu = false
                            if (collectionEditing) leave(onCollection) else { onCancelAdjustment(); onCollection() }
                        })
                    DropdownMenuItem(text = { Text(stringResource(R.string.batch_export)) }, enabled = state.canExport,
                        leadingIcon = { Icon(AppIcons.Outlined.Layers, null) }, onClick = { menu = false; onBatchExport() })
                    HorizontalDivider()
                    DropdownMenuItem(text = { Text(stringResource(R.string.preset_library)) },
                        modifier = Modifier.testTag("preset-menu"), onClick = { menu = false; openQuickPresets() })
                    DropdownMenuItem(text = { Text(stringResource(R.string.transfer_copy)) }, enabled = state.controlsEnabled && !state.lookDegraded,
                        modifier = Modifier.testTag("adjustment-menu-copy"), leadingIcon = { Icon(AppIcons.Outlined.ContentCopy, null) },
                        onClick = { menu = false; leave(onCopyAdjustments) })
                    DropdownMenuItem(text = { Text(stringResource(R.string.transfer_paste)) }, enabled = state.controlsEnabled && canPasteAdjustment,
                        modifier = Modifier.testTag("adjustment-menu-paste"), leadingIcon = { Icon(AppIcons.Outlined.ContentPaste, null) },
                        onClick = { menu = false; leave(onPasteAdjustments) })
                    DropdownMenuItem(text = { Text(stringResource(R.string.transfer_history)) }, enabled = state.controlsEnabled,
                        modifier = Modifier.testTag("adjustment-menu-history"), leadingIcon = { Icon(AppIcons.Outlined.History, null) },
                        onClick = { menu = false; leave(onAdjustmentHistory) })
                    DropdownMenuItem(text = { Text(stringResource(R.string.edit_snapshots_title)) },
                        enabled = state.photo != null,
                        modifier = Modifier.testTag("snapshot-library-menu"),
                        leadingIcon = { Icon(AppIcons.Outlined.Layers, null) },
                        onClick = { menu = false; onReloadSnapshots(); snapshotSheetOpen = true })
                    DropdownMenuItem(text = { Text(stringResource(R.string.compare_and_reference_view)) },
                        enabled = state.photo != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                        modifier = Modifier.testTag("reference-view-menu"),
                        leadingIcon = { Icon(AppIcons.Outlined.Compare, null) },
                        onClick = { menu = false; referenceSubmenuOpen = true })
                    HorizontalDivider()
                    DropdownMenuItem(text = { Text(stringResource(R.string.photo_processing_settings)) },
                        enabled = state.photo != null, modifier = Modifier.testTag("processing-settings"),
                        onClick = { menu = false; processingContext = true })
                    val overviewInfoLabel = stringResource(editorPhotoInfoModeLabelRes(view.infoMode))
                    DropdownMenuItem(text = { Text(stringResource(R.string.editor_rgb_histogram)) },
                        leadingIcon = { if (workspaceHistogram) Icon(Icons.Outlined.Check, null) },
                        onClick = { workspaceHistogram = !workspaceHistogram; menu = false })
                    DropdownMenuItem(
                        text = { Text(stringResource(R.string.editor_photo_info)) },
                        enabled = state.preview != null,
                        modifier = Modifier.semantics { stateDescription = overviewInfoLabel },
                        leadingIcon = { Icon(if (view.infoMode != 0) Icons.Outlined.Check else Icons.Outlined.Info, null) },
                        trailingIcon = {
                            Text(
                                overviewInfoLabel,
                                style = MaterialTheme.typography.labelSmall,
                                color = if (view.infoMode != 0) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        },
                        onClick = { menu = false; view = view.copy(infoMode = (view.infoMode + 1) % 3) },
                    )
                    DropdownMenuItem(text = { Text(stringResource(R.string.sampling_monitor)) },
                        modifier = Modifier.testTag("inspection-sampling-toggle"),
                        leadingIcon = { if (inspection.monitorEnabled) Icon(Icons.Outlined.Check, null) },
                        enabled = state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                        onClick = {
                            val next = !inspection.monitorEnabled
                            if (next) { hslTarget.enabled(false); wbProbe.enabled(false) }
                            inspection = inspection.copy(monitorEnabled = next)
                            menu = false
                        })
                    DropdownMenuItem(text = { Text(stringResource(R.string.focus_point_toggle)) },
                        modifier = Modifier.testTag("inspection-focus-point-toggle"),
                        leadingIcon = { if (inspection.focusPointOverlayEnabled) Icon(Icons.Outlined.Check, null) },
                        enabled = state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                        onClick = {
                            val next = !inspection.focusPointOverlayEnabled
                            inspection = inspection.copy(focusPointOverlayEnabled = next)
                            onFocusPointOverlayEnabledChange(next)
                            menu = false
                        })
                    DropdownMenuItem(text = { Text(stringResource(R.string.overlay_gray_50)) },
                        modifier = Modifier.testTag("inspection-gray50-menu"),
                        leadingIcon = { if (inspection.overlay == InspectionOverlayMode.NEUTRAL_GRAY_50) Icon(Icons.Outlined.Check, null) },
                        enabled = state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                        onClick = { inspection = inspection.toggleNeutralGray50(); menu = false })
                    DropdownMenuItem(text = { Text(stringResource(R.string.overlay_section)) },
                        modifier = Modifier.testTag("inspection-overlay-menu"),
                        enabled = state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY,
                        onClick = { menu = false; overlaySubmenuOpen = true })
                    DropdownMenuItem(text = { Text(stringResource(R.string.editor_zoom_display)) }, enabled = state.preview != null && state.draft == null,
                        leadingIcon = { Icon(AppIcons.Outlined.ZoomIn, null) }, onClick = { menu = false; zoomMenu = true })
                    HorizontalDivider()
                    DropdownMenuItem(
                        text = { Text(stringResource(R.string.app_settings)) },
                        modifier = Modifier.testTag("editor.settings.menu"),
                        leadingIcon = { Icon(AppIcons.Outlined.Settings, null) },
                        onClick = { menu = false; leave(onSettings) },
                    )
                    DropdownMenuItem(text = { Text(stringResource(R.string.licenses)) },
                        leadingIcon = { Icon(AppIcons.Outlined.Description, null) }, onClick = { menu = false; leave(onLicenses) })
                    DropdownMenuItem(text = { Text(stringResource(R.string.about_rawlab)) },
                        leadingIcon = { Icon(Icons.Outlined.Info, null) }, onClick = { menu = false; leave(onAbout) })
                    if (updateVersion != null) DropdownMenuItem(text = { Text(stringResource(R.string.view_update)) },
                        leadingIcon = { Icon(AppIcons.Outlined.SystemUpdate, null) }, onClick = { menu = false; leave(onSettings) })
                }
                DropdownMenu(zoomMenu, { zoomMenu = false }) {
                    DropdownMenuItem(text = { Text(stringResource(R.string.zoom_fit)) }, onClick = { zoomMenu = false; photoCanvas.view = com.rawlab.android.editor.canvas.PhotoViewTransform() })
                    DropdownMenuItem(text = { Text("100%") }, onClick = { zoomMenu = false; photoCanvas.zoom = com.rawlab.android.editor.canvas.PhotoZoom(1f) })
                    DropdownMenuItem(text = { Text(stringResource(R.string.editor_photo_margin)) }, onClick = { view = view.copy(margins = !view.margins) },
                        trailingIcon = { Switch(view.margins, { view = view.copy(margins = it) }) })
                }
                InspectionOverlayDropdownMenu(
                    expanded = overlaySubmenuOpen,
                    selected = inspection.overlay,
                    onDismissRequest = { overlaySubmenuOpen = false },
                ) { mode ->
                    inspection = inspection.selectOverlay(mode)
                    overlaySubmenuOpen = false
                }
                ReferenceCompareDropdownMenu(
                    expanded = referenceSubmenuOpen,
                    referenceActive = referenceView.isActive,
                    onDismissRequest = { referenceSubmenuOpen = false },
                    onBeforeAfter = {
                        referenceSubmenuOpen = false
                        onClearReferenceView()
                        view = view.copy(comparisonEnabled = true, holdingBefore = false)
                    },
                    onFolderPhoto = {
                        referenceSubmenuOpen = false
                        onLoadReferenceAlbumCandidates()
                        referenceFolderPickerOpen = true
                    },
                    onExternalReference = {
                        referenceSubmenuOpen = false
                        onOpenReferenceExternal()
                    },
                    onSavedSnapshot = {
                        referenceSubmenuOpen = false
                        onReloadSnapshots()
                        referenceSnapshotPickerOpen = true
                    },
                    onExitReference = {
                        referenceSubmenuOpen = false
                        onClearReferenceView()
                    },
                )
            }
        }, expandedHeight = 48.dp)
    }) { padding ->
        BoxWithConstraints(Modifier.fillMaxSize().padding(padding)) {
            val density = LocalDensity.current
            val wide = editorUsesSideDock(maxWidth.value, maxHeight.value, density.fontScale)
            val availableDockHeight = maxHeight.value - if (wide) EDITOR_SIDE_DOCK_VERTICAL_INSET else EDITOR_BOTTOM_DOCK_VERTICAL_INSET
            val dockLayout = editorDockLayout(availableDockHeight, density.fontScale, wide, expanded)
            val homeGroup = EditorAdjustmentRules.groupFor(tool) ?: EditorAdjustmentGroup.LOOKS
            val homeItemCount = mobileEditorTools(homeGroup).size + if (homeGroup == EditorAdjustmentGroup.LOOKS) 1 else 0
            val adaptiveHomeDockHeight by animateDpAsState(
                com.rawlab.android.editor.controls.editorAdaptiveHomeDockHeight(
                    homeItemCount,
                    density.fontScale,
                    if (wide) Float.POSITIVE_INFINITY else availableDockHeight,
                ).dp,
                tween(160),
                label = "home-dock-height",
            )
            val dockHeight = if (!toolOpen && !quickPresetsVisible) adaptiveHomeDockHeight else dockLayout.height.dp
            val sideDockWidth = com.rawlab.android.editor.controls.EDITOR_SIDE_DOCK_WIDTH.dp
            LaunchedEffect(compare || view.holdingBefore || inspection.monitorEnabled || inspection.anchors.isNotEmpty()) {
                onDetailNeedsBeforeChange(compare || view.holdingBefore || inspection.monitorEnabled || inspection.anchors.isNotEmpty())
            }
            val pinCurrentInspectionAnchor: () -> Unit = {
                state.preview?.let { p ->
                    val outX = inspection.liveOutputX ?: 0.5f
                    val outY = inspection.liveOutputY ?: 0.5f
                    val srcSize = InspectionGeometryMapper.inferSourceSize(p.nativeWidth, p.nativeHeight, p.renderedGeometry)
                    val srcPt = InspectionGeometryMapper.outputNormToSourceNorm(outX, outY, srcSize.first, srcSize.second, p.renderedGeometry)
                    if (srcPt != null) {
                        inspection = inspection.pinAnchor(srcPt.first, srcPt.second)
                    }
                }
            }
            val showInspectionControls = !view.purePreview && state.photo != null &&
                state.preview != null && state.draft?.group != AdjustmentGroup.GEOMETRY
            var bottomControlsHeightPx by remember { mutableIntStateOf(0) }
            val bottomControlsInset = if (bottomControlsHeightPx > 0) {
                with(density) { bottomControlsHeightPx.toDp() }
            } else {
                64.dp
            }
            Column(Modifier.fillMaxSize()) {
                if (!view.purePreview) Spacer(Modifier.fillMaxWidth().height(4.dp))
                if (wide && state.photo != null) {
                    Row(Modifier.weight(1f)) {
                        Column(Modifier.weight(1f)) {
                            Box(Modifier.weight(1f)) {
                                EditorCanvas(
                                    state, compare, photoCanvas, photoInfo, view.infoMode,
                                    { view = view.copy(infoMode = (view.infoMode + 1) % 3) },
                                    Modifier.fillMaxSize(), onAlbum, onFile, onLicenses, onPreviewSizeChange,
                                    onDraftEdit, retrySave, view, ::togglePure, holdBefore,
                                    { view = view.selectComparison(it) },
                                    { view = view.copy(comparisonEnabled = false, holdingBefore = false) },
                                    onRetry, onDismissOpenFailure = onDismissOpenFailure, hslTarget = canvasTarget, showTargetStatus = !expanded,
                                    onCamera = onCamera, workspaceControls = true,
                                    histogramExpanded = workspaceHistogram,
                                    onHistogramExpandedChange = { workspaceHistogram = it },
                                    onCancelExport = onCancelExport,
                                    onDetailRequest = onDetailRequest,
                                    inspection = inspection,
                                    onInspectionMove = { x, y -> inspection = inspection.copy(liveOutputX = x, liveOutputY = y) },
                                    onInspectionAnchorSelect = { id -> inspection = inspection.copy(selectedAnchorId = id) },
                                    focusPointProjection = focusPointProjection,
                                    wbProbe = canvasWbProbe,
                                    pointColorProbe = canvasPointColorProbe,
                                    isAdjustingSlider = adjusting,
                                    bottomControlsInset = bottomControlsInset,
                                    sharpenMaskOverlay = sharpenMaskOverlay,
                                    localMaskOverlay = localMaskOverlay,
                                    maskColorEyedropperEnabled = maskColorEyedropperEnabled,
                                    onUpdateWorkspaceDraft = onUpdateWorkspaceDraft,
                                    onPickMaskColorRange = onPickMaskColorRange, onMaskBrushFull = onMaskBrushFull, subjectMask = subjectMask,
                                    onSwitchToNeutralLook = { leave(onSwitchToNeutralLook) },
                                    referenceView = referenceView,
                                    onClearReferenceView = onClearReferenceView,
                                )
                                EditorCanvasBottomStack(
                                    visible = !view.purePreview,
                                    showInspection = showInspectionControls,
                                    inspection = inspection,
                                    pair = state.preview,
                                    detailTiles = state.detailTiles,
                                    detailOverlay = state.detail,
                                    holdingBefore = view.holdingBefore && !compare && canvasTarget == null && canvasWbProbe == null && canvasPointColorProbe == null,
                                    onPinAnchor = pinCurrentInspectionAnchor,
                                    onSelectAnchor = { id -> inspection = inspection.copy(selectedAnchorId = id) },
                                    onRemoveAnchor = { id -> inspection = inspection.removeAnchor(id) },
                                    onClearAnchors = { inspection = inspection.clearAnchors() },
                                    onSelectOverlay = { mode -> inspection = inspection.selectOverlay(mode) },
                                    onToggleGray50 = { inspection = inspection.toggleNeutralGray50() },
                                    onCloseMonitor = { inspection = inspection.copy(monitorEnabled = false) },
                                    onHeightChanged = { h -> if (bottomControlsHeightPx != h) bottomControlsHeightPx = h },
                                    referenceView = referenceView,
                                    focusPointUnavailableStatus = focusPointUnavailableStatus.takeIf { state.draft?.group != AdjustmentGroup.GEOMETRY },
                                    modifier = Modifier.align(Alignment.BottomCenter),
                                ) {
                                    workspaceActions(Modifier)
                                }
                            }
                        }
                        if (!view.purePreview) VerticalDivider()
                        retainedDock(Modifier.hideForPurePreview(view.purePreview).width(sideDockWidth).fillMaxHeight(), true, dockLayout.compactNavigation)
                    }
                } else {
                    Box(Modifier.weight(1f)) {
                        EditorCanvas(
                            state, compare, photoCanvas, photoInfo, view.infoMode,
                            { view = view.copy(infoMode = (view.infoMode + 1) % 3) },
                            Modifier.fillMaxSize(), onAlbum, onFile, onLicenses, onPreviewSizeChange,
                            onDraftEdit, retrySave, view, ::togglePure, holdBefore,
                            { view = view.selectComparison(it) },
                            { view = view.copy(comparisonEnabled = false, holdingBefore = false) },
                            onRetry, onDismissOpenFailure = onDismissOpenFailure, hslTarget = canvasTarget, showTargetStatus = !expanded,
                            onCamera = onCamera, workspaceControls = true,
                            histogramExpanded = workspaceHistogram,
                            onHistogramExpandedChange = { workspaceHistogram = it },
                            onCancelExport = onCancelExport,
                            onDetailRequest = onDetailRequest,
                            inspection = inspection,
                            onInspectionMove = { x, y -> inspection = inspection.copy(liveOutputX = x, liveOutputY = y) },
                            onInspectionAnchorSelect = { id -> inspection = inspection.copy(selectedAnchorId = id) },
                            focusPointProjection = focusPointProjection,
                            wbProbe = canvasWbProbe,
                            pointColorProbe = canvasPointColorProbe,
                            isAdjustingSlider = adjusting,
                            bottomControlsInset = bottomControlsInset,
                            sharpenMaskOverlay = sharpenMaskOverlay,
                            localMaskOverlay = localMaskOverlay,
                            maskColorEyedropperEnabled = maskColorEyedropperEnabled,
                            onUpdateWorkspaceDraft = onUpdateWorkspaceDraft,
                            onPickMaskColorRange = onPickMaskColorRange, onMaskBrushFull = onMaskBrushFull, subjectMask = subjectMask,
                            onSwitchToNeutralLook = { leave(onSwitchToNeutralLook) },
                            referenceView = referenceView,
                            onClearReferenceView = onClearReferenceView,
                        )
                        EditorCanvasBottomStack(
                            visible = !view.purePreview && state.photo != null,
                            showInspection = showInspectionControls,
                            inspection = inspection,
                            pair = state.preview,
                            detailTiles = state.detailTiles,
                            detailOverlay = state.detail,
                            holdingBefore = view.holdingBefore && !compare && canvasTarget == null && canvasWbProbe == null && canvasPointColorProbe == null,
                            onPinAnchor = pinCurrentInspectionAnchor,
                            onSelectAnchor = { id -> inspection = inspection.copy(selectedAnchorId = id) },
                            onRemoveAnchor = { id -> inspection = inspection.removeAnchor(id) },
                            onClearAnchors = { inspection = inspection.clearAnchors() },
                            onSelectOverlay = { mode -> inspection = inspection.selectOverlay(mode) },
                            onToggleGray50 = { inspection = inspection.toggleNeutralGray50() },
                            onCloseMonitor = { inspection = inspection.copy(monitorEnabled = false) },
                            onHeightChanged = { h -> if (bottomControlsHeightPx != h) bottomControlsHeightPx = h },
                            referenceView = referenceView,
                            focusPointUnavailableStatus = focusPointUnavailableStatus.takeIf { state.draft?.group != AdjustmentGroup.GEOMETRY },
                            modifier = Modifier.align(Alignment.BottomCenter),
                        ) {
                            workspaceActions(Modifier)
                        }
                    }
                    if (state.photo != null) {
                        if (!view.purePreview) HorizontalDivider()
                        retainedDock(Modifier.hideForPurePreview(view.purePreview).fillMaxWidth().heightIn(max = dockHeight), false, dockLayout.compactNavigation)
                    }
                }
            }
        }
    }
    }
}

@Composable
private fun HDRRenditionRows(settings: HDRRenditionSettings, enabled: Boolean,
    change: (HDRRenditionSettings, Boolean) -> Unit) {
    NumericControl(R.string.hdr_peak_limit, settings.peakLimitEV, 0f..6f, "EV", enabled,
        { value, dragging -> change(settings.copy(peakLimitEV = value), dragging) },
        { change(settings.copy(peakLimitEV = 0f), false) }, stepOverride = .1f)
    if (settings.peakLimitEV == 0f) Text(stringResource(R.string.hdr_peak_unlimited), style = MaterialTheme.typography.labelSmall)
    NumericControl(R.string.hdr_sdr_exposure, settings.sdrExposureEV, -4f..4f, "EV", enabled,
        { value, dragging -> change(settings.copy(sdrExposureEV = value), dragging) },
        { change(settings.copy(sdrExposureEV = 0f), false) }, stepOverride = .1f)
    NumericControl(R.string.hdr_sdr_contrast, settings.sdrContrast, -100f..100f, "%", enabled,
        { value, dragging -> change(settings.copy(sdrContrast = value), dragging) },
        { change(settings.copy(sdrContrast = 0f), false) })
    NumericControl(R.string.hdr_sdr_saturation, settings.sdrSaturation, -100f..100f, "%", enabled,
        { value, dragging -> change(settings.copy(sdrSaturation = value), dragging) },
        { change(settings.copy(sdrSaturation = 0f), false) })
    TextButton(onClick = { change(HDRRenditionSettings(), false) }, enabled = enabled && !settings.isDefault,
        modifier = Modifier.testTag("hdr-rendition-reset")) {
        Text(stringResource(R.string.editor_reset_confirm))
    }
}

@Composable
internal fun HDRCameraDevelopmentRows(settings: HDRCameraDevelopmentSettings, enabled: Boolean, supportsBayerDevelopment: Boolean,
    apply: (HDRCameraDevelopmentSettings) -> Unit, importProfile: () -> Unit,
    draft: HDRCameraDevelopmentSettings, changeDraft: (HDRCameraDevelopmentSettings) -> Unit) {
    @Composable fun switch(label: Int, value: Boolean, tag: String, update: (Boolean) -> Unit, allowed: Boolean = enabled) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(label), Modifier.weight(1f))
            Switch(value, update, enabled = allowed, modifier = Modifier.testTag(tag))
        }
    }
    switch(R.string.transfer_field_white_balance_mode, draft.customWhiteBalance, "hdr-camera-wb", {
        changeDraft(draft.copy(customWhiteBalance = it, temperature = if (it) 6500f else 0f, tint = 0f))
    })
    if (draft.customWhiteBalance) {
        NumericControl(R.string.temperature, draft.temperature, 2000f..50000f, "K", enabled,
            { value, _ -> changeDraft(draft.copy(temperature = value)) }, { changeDraft(draft.copy(temperature = 6500f)) }, defaultValue = 6500f)
        NumericControl(R.string.tint, draft.tint, -150f..150f, "", enabled,
            { value, _ -> changeDraft(draft.copy(tint = value)) }, { changeDraft(draft.copy(tint = 0f)) })
    }
    Text(stringResource(R.string.transfer_field_exposure_mode))
    Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        FilterChip(!draft.sensorExposure, { changeDraft(draft.copy(sensorExposure = false)) }, { Text(stringResource(R.string.adjustment_summary_exposure_scene)) },
            enabled = enabled)
        FilterChip(draft.sensorExposure, { changeDraft(draft.copy(sensorExposure = true)) }, { Text(stringResource(R.string.exposure_sensor)) },
            enabled = enabled, modifier = Modifier.testTag("hdr-camera-sensor"))
    }
    if (supportsBayerDevelopment) {
        Text(stringResource(R.string.transfer_field_raw_denoise))
        Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            for (level in 0..2) {
                FilterChip(draft.fbddLevel == level, { changeDraft(draft.copy(fbddLevel = level)) },
                    { Text(if (level == 0) stringResource(R.string.disabled) else "FBDD $level") },
                    enabled = enabled, modifier = Modifier.testTag("hdr-camera-fbdd-$level"))
            }
        }
    }
    switch(R.string.transfer_field_lens_distortion, draft.lensDistortion, "hdr-camera-distortion", {
        changeDraft(draft.copy(lensDistortion = it, lensProfile = draft.lensProfile.takeIf { _ -> it || draft.lensTca || draft.lensVignetting }))
    })
    switch(R.string.transfer_field_lens_tca, draft.lensTca, "hdr-camera-tca", {
        changeDraft(draft.copy(lensTca = it, lensProfile = draft.lensProfile.takeIf { _ -> it || draft.lensDistortion || draft.lensVignetting }))
    })
    switch(R.string.lens_vignetting, draft.lensVignetting, "hdr-camera-vignetting", {
        changeDraft(draft.copy(lensVignetting = it, lensProfile = draft.lensProfile.takeIf { _ -> it || draft.lensDistortion || draft.lensTca }))
    })
    switch(R.string.transfer_field_lens_auto_crop, draft.lensAutoCrop, "hdr-camera-autocrop",
        { changeDraft(draft.copy(lensAutoCrop = it)) }, allowed = enabled && draft.lensActive)
    draft.cameraProfile?.let { profile ->
        Text(stringResource(R.string.hdr_camera_profile))
        Text(profile.name, modifier = Modifier.testTag("hdr-camera-profile-name"))
    }
    Row {
        TextButton(onClick = importProfile, enabled = enabled, modifier = Modifier.testTag("hdr-camera-profile-import")) {
            Text(stringResource(R.string.hdr_camera_profile_import))
        }
        if (draft.cameraProfile != null) {
            TextButton(onClick = { changeDraft(draft.copy(cameraProfile = null)) }, enabled = enabled) {
                Text(stringResource(R.string.hdr_camera_profile_clear))
            }
        }
    }
    Row {
        TextButton(onClick = { changeDraft(HDRCameraDevelopmentSettings()) }, enabled = enabled && !draft.isDefault,
            modifier = Modifier.testTag("hdr-camera-reset")) {
            Text(stringResource(R.string.editor_reset_confirm))
        }
        TextButton(onClick = { apply(draft) }, enabled = enabled && draft != settings, modifier = Modifier.testTag("hdr-camera-apply")) {
            Text(stringResource(R.string.adjustment_apply))
        }
    }
}

internal fun editorPhotoInfoModeLabelRes(infoMode: Int): Int = when (infoMode) {
    1 -> R.string.info_file
    2 -> R.string.info_capture
    else -> R.string.output_sharpening_off
}

private fun Modifier.hideForPurePreview(hidden: Boolean): Modifier = if (!hidden) this else
    this.clearAndSetSemantics { }.layout { _, _ -> layout(0, 0) { } }

@Composable
private fun ReferenceCompareDropdownMenu(
    expanded: Boolean,
    referenceActive: Boolean,
    onDismissRequest: () -> Unit,
    onBeforeAfter: () -> Unit,
    onFolderPhoto: () -> Unit,
    onExternalReference: () -> Unit,
    onSavedSnapshot: () -> Unit,
    onExitReference: () -> Unit,
) {
    DropdownMenu(expanded = expanded, onDismissRequest = onDismissRequest) {
        DropdownMenuItem(
            text = { Text(stringResource(R.string.compare_before_and_after)) },
            modifier = Modifier.testTag("reference-menu-before-after"),
            onClick = onBeforeAfter,
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.compare_folder_photo)) },
            modifier = Modifier.testTag("reference-menu-folder-photo"),
            onClick = onFolderPhoto,
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.reference_open_external)) },
            modifier = Modifier.testTag("reference-menu-external"),
            onClick = onExternalReference,
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.compare_saved_snapshot)) },
            modifier = Modifier.testTag("reference-menu-snapshot"),
            onClick = onSavedSnapshot,
        )
        if (referenceActive) {
            HorizontalDivider()
            DropdownMenuItem(
                text = { Text(stringResource(R.string.reference_exit_view)) },
                modifier = Modifier.testTag("reference-menu-exit"),
                onClick = onExitReference,
            )
        }
    }
}

@Composable
private fun CameraInputProfileProcessingSection(
    state: EditorState,
    onSelectEmbeddedMatrix: () -> Unit,
    onSelectDngEmbedded: (com.rawlab.android.engine.DngEmbeddedProfileEntry) -> Unit,
    onSelectImported: (com.rawlab.android.engine.StoredCameraInputProfileRecord) -> Unit,
    onImportDcp: () -> Unit,
    onHueSatMapChange: (Boolean) -> Unit,
    onLookTableChange: (Boolean) -> Unit,
    onToneCurveChange: (Boolean) -> Unit,
) {
    val photo = state.photo ?: return
    val edits = state.visibleEdits
    if (!com.rawlab.android.editor.EditorAdjustmentRules.showsCameraInputProfileControls(
            input = photo.inputKind,
            isX3f = photo.isX3f,
            edits = edits,
        )
    ) return
    val controlsAllowed = state.controlsEnabled &&
        state.draft == null &&
        !state.matchingProcessing &&
        !state.importingInputProfile &&
        com.rawlab.android.editor.EditorAdjustmentRules.canEditCameraInputProfile(
            input = photo.inputKind,
            isX3f = photo.isX3f,
            edits = edits,
            locked = false,
        )
    val activeProfile = edits.inputProfile
    val currentLabel = when (activeProfile?.source) {
        null -> stringResource(R.string.camera_input_profile_embedded_matrix)
        com.rawlab.android.settings.CameraInputProfileSource.DNG_EMBEDDED ->
            stringResource(R.string.camera_input_profile_dng_embedded, activeProfile.displayName)
        com.rawlab.android.settings.CameraInputProfileSource.DCP_FILE ->
            activeProfile.displayName
    }
    var menuExpanded by remember { mutableStateOf(false) }

    Text(stringResource(R.string.camera_input_profile), style = MaterialTheme.typography.titleSmall)
    Box(Modifier.fillMaxWidth()) {
        OutlinedButton(
            onClick = { menuExpanded = true },
            enabled = controlsAllowed,
            modifier = Modifier.fillMaxWidth().testTag("processing.inputProfile.picker"),
        ) {
            Text(currentLabel, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        DropdownMenu(expanded = menuExpanded, onDismissRequest = { menuExpanded = false }) {
            DropdownMenuItem(
                text = { Text(stringResource(R.string.camera_input_profile_embedded_matrix)) },
                onClick = {
                    menuExpanded = false
                    onSelectEmbeddedMatrix()
                },
            )
            state.dngEmbeddedProfiles.forEach { entry ->
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.camera_input_profile_dng_embedded, entry.displayName)) },
                    onClick = {
                        menuExpanded = false
                        onSelectDngEmbedded(entry)
                    },
                )
            }
            if (state.importedInputProfiles.isNotEmpty()) {
                HorizontalDivider()
                state.importedInputProfiles.forEach { record ->
                    DropdownMenuItem(
                        text = { Text(record.displayName) },
                        onClick = {
                            menuExpanded = false
                            onSelectImported(record)
                        },
                    )
                }
            }
            HorizontalDivider()
            DropdownMenuItem(
                text = { Text(stringResource(R.string.camera_input_profile_import_dcp)) },
                onClick = {
                    menuExpanded = false
                    onImportDcp()
                },
            )
        }
    }
    if (state.inputProfileMissing && activeProfile?.source == com.rawlab.android.settings.CameraInputProfileSource.DCP_FILE) {
        Text(
            text = stringResource(R.string.camera_input_profile_missing_fallback),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.error,
            modifier = Modifier.testTag("processing.inputProfile.missing"),
        )
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            TextButton(
                onClick = onImportDcp,
                enabled = controlsAllowed,
                modifier = Modifier.testTag("processing.inputProfile.reimport"),
            ) {
                Text(stringResource(R.string.camera_input_profile_reimport_dcp))
            }
            TextButton(
                onClick = onSelectEmbeddedMatrix,
                enabled = controlsAllowed,
                modifier = Modifier.testTag("processing.inputProfile.fallback"),
            ) {
                Text(stringResource(R.string.camera_input_profile_use_embedded_matrix))
            }
        }
    }
    if (activeProfile != null) {
        Row(Modifier.fillMaxWidth().heightIn(min = 48.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.camera_input_profile_hue_sat_map), Modifier.weight(1f))
            Switch(
                checked = activeProfile.hueSatMap,
                onCheckedChange = onHueSatMapChange,
                enabled = controlsAllowed,
                modifier = Modifier.testTag("processing.inputProfile.hueSatMap"),
            )
        }
        Row(Modifier.fillMaxWidth().heightIn(min = 48.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.camera_input_profile_look_table), Modifier.weight(1f))
            Switch(
                checked = activeProfile.lookTable,
                onCheckedChange = onLookTableChange,
                enabled = controlsAllowed,
                modifier = Modifier.testTag("processing.inputProfile.lookTable"),
            )
        }
        Row(Modifier.fillMaxWidth().heightIn(min = 48.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.camera_input_profile_tone_curve), Modifier.weight(1f))
            Switch(
                checked = activeProfile.toneCurve,
                onCheckedChange = onToneCurveChange,
                enabled = controlsAllowed,
                modifier = Modifier.testTag("processing.inputProfile.toneCurve"),
            )
        }
        Text(
            text = stringResource(R.string.camera_input_profile_tone_curve_caption),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.testTag("processing.inputProfile.toneCurve.caption"),
        )
    }
    state.inputProfileError?.let { errorText ->
        Text(
            text = errorText,
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.error,
            modifier = Modifier.testTag("processing.inputProfile.error"),
        )
    }
}
