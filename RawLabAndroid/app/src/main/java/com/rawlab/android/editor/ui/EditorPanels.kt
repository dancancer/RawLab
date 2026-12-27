package com.rawlab.android.editor.ui

import com.rawlab.android.ui.AppIcons

import com.rawlab.android.editor.controls.HslTargetActions
import com.rawlab.android.editor.controls.PointColorCanvasControls
import com.rawlab.android.editor.controls.PointColorProbeActions
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.controls.WbProbeActions
import com.rawlab.android.editor.controls.WbProbeCanvasControls
import com.rawlab.android.editor.controls.HslTargetCanvasControls

import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.semantics.*
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalContext
import com.rawlab.android.editor.canvas.PhotoViewOptions
import com.rawlab.android.editor.canvas.ComparisonMode
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditSaveState
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.Operation
import com.rawlab.android.editor.ReferenceViewState
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.PhotoCanvas
import com.rawlab.android.editor.canvas.PhotoCanvasState
import com.rawlab.android.editor.canvas.photoViewMargin
import com.rawlab.android.editor.canvas.rememberPhotoHDRPreview
import com.rawlab.android.editor.geometry.GeometryCropCanvas
import com.rawlab.android.editor.inspection.FocusPointProjection
import com.rawlab.android.editor.inspection.InspectionSessionState
import com.rawlab.android.editor.objectmask.CanvasTopNotices
import com.rawlab.android.photo.PhotoInfo
import com.rawlab.android.settings.EditSettings
import kotlinx.coroutines.delay

internal data class EditorLoadingPresentation(
    val showsTopProgressLine: Boolean,
    val showsEmptyCanvasLoading: Boolean,
    val immediateBannerRes: Int?,
    val delayedBannerRes: Int?,
)

internal fun resolveEditorLoadingPresentation(
    state: EditorState,
    isAdjustingSlider: Boolean = false,
): EditorLoadingPresentation {
    val activeOperation = state.operation != Operation.NONE && state.operation != Operation.PICK_EXPORT
    val isRendering = state.rendering || state.previewResizePending
    // 拖动时每动一下都会重画照片，提示跟着闪；这时不提示，停手后画得久才提示。
    val interacting = isAdjustingSlider || state.draft?.interacting == true
    val showsTopProgressLine = (isRendering && state.preview == null) || activeOperation || state.matchingProcessing ||
        state.importingHDRCameraProfile || state.lookImportPreparing || state.committingAdjustments
    val showsEmptyCanvasLoading = state.preview == null &&
        (state.operation == Operation.IMPORT || (state.rendering && state.photo != null))

    val immediateBannerRes = when {
        state.operation == Operation.EXPORT -> null
        state.operation == Operation.IMPORT -> if (showsEmptyCanvasLoading) null else R.string.importing
        state.operation == Operation.IMPORT_LOOK || state.lookImportPreparing || state.importingHDRCameraProfile ->
            R.string.look_importing
        state.operation == Operation.PREPARE_EXPORT -> R.string.exporting
        state.matchingProcessing -> R.string.processing_migration_matching
        else -> null
    }
    val delayedBannerRes = if (
        immediateBannerRes == null &&
        state.operation != Operation.EXPORT &&
        !showsEmptyCanvasLoading &&
        isRendering &&
        !interacting
    ) {
        R.string.rendering
    } else {
        null
    }

    return EditorLoadingPresentation(
        showsTopProgressLine = showsTopProgressLine,
        showsEmptyCanvasLoading = showsEmptyCanvasLoading,
        immediateBannerRes = immediateBannerRes,
        delayedBannerRes = delayedBannerRes,
    )
}

/** 照片画了一阵还没画完才为真，很快就能画完的不用提示。 */
@Composable
private fun rememberSlowRendering(loading: EditorLoadingPresentation): Boolean {
    var slow by remember { mutableStateOf(false) }
    LaunchedEffect(loading.delayedBannerRes) {
        slow = false
        if (loading.delayedBannerRes != null) {
            delay(350)
            slow = true
        }
    }
    return slow && loading.delayedBannerRes != null
}

@Composable
internal fun EditorCanvas(state: EditorState, compare: Boolean, photoCanvas: PhotoCanvasState, photoInfo: PhotoInfo?, infoMode: Int,
    onInfoClick: () -> Unit, modifier: Modifier,
    onAlbum: () -> Unit, onFile: () -> Unit, onLicenses: () -> Unit, onPreviewSizeChange: (Int) -> Unit,
    onDraftEdit: (EditSettings, Boolean) -> Unit, onSaveRetry: () -> Unit,
    view: PhotoViewOptions = PhotoViewOptions(), onCanvasTap: () -> Unit = {}, onHoldBefore: (Boolean) -> Unit = {},
    onModeChange: (ComparisonMode) -> Unit = {}, onCompareClose: () -> Unit = {}, onRetry: () -> Unit = {}, hslTarget: HslTargetActions? = null, showTargetStatus: Boolean = false, onCamera: () -> Unit = {},
    workspaceControls: Boolean = false, histogramExpanded: Boolean? = null, onHistogramExpandedChange: (Boolean) -> Unit = {},
    onCancelExport: () -> Unit = {},
    onDetailRequest: (com.rawlab.android.editor.canvas.ViewportRoiRequest?) -> Unit = {},
    inspection: InspectionSessionState = InspectionSessionState(),
    onInspectionMove: (Float, Float) -> Unit = { _, _ -> },
    onInspectionAnchorSelect: (Long) -> Unit = {},
    focusPointProjection: FocusPointProjection? = null,
    wbProbe: WbProbeActions? = null,
    pointColorProbe: PointColorProbeActions? = null,
    isAdjustingSlider: Boolean = false,
    bottomControlsInset: Dp = 64.dp,
    sharpenMaskOverlay: android.graphics.Bitmap? = null,
    localMaskOverlay: android.graphics.Bitmap? = null,
    maskColorEyedropperEnabled: Boolean = false,
    onUpdateWorkspaceDraft: (AdjustmentDraft, Boolean) -> Unit = { _, _ -> },
    onPickMaskColorRange: (Float, Float) -> Unit = { _, _ -> }, onMaskBrushFull: () -> Unit = {},
    subjectMask: SubjectMaskActions = SubjectMaskActions(),
    onSwitchToNeutralLook: () -> Unit = {}, onDismissOpenFailure: () -> Unit = {},
    referenceView: ReferenceViewState? = null,
    onClearReferenceView: () -> Unit = {},
) {
    val controlsBaseInset = if (workspaceControls) maxOf(64.dp, bottomControlsInset) else 12.dp
    val comparisonInset = if (compare) with(LocalDensity.current) {
        MaterialTheme.typography.labelSmall.lineHeight.toDp() + controlsBaseInset + if (workspaceControls) 20.dp else 24.dp
    } else controlsBaseInset
    val loading = resolveEditorLoadingPresentation(state, isAdjustingSlider)
    val slowRendering = rememberSlowRendering(loading)
    val showsProgressLine = loading.showsTopProgressLine || slowRendering
    val context = LocalContext.current
    val reduceMotion = android.provider.Settings.Global.getFloat(context.contentResolver,
        android.provider.Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f
    Box(modifier.fillMaxWidth().background(MaterialTheme.colorScheme.background).testTag("editor-canvas"), contentAlignment = Alignment.Center) {
        state.preview?.let {
            val hdrResetKey = Triple(state.photo?.identity, it.renderedGeometry, it.hdr?.result?.let { f -> f.nativeWidth to f.nativeHeight })
            val hdrPreview = rememberPhotoHDRPreview(it.hdr?.result, resetKey = hdrResetKey)
            val geometryDraft = state.draft?.takeIf { draft -> draft.group == AdjustmentGroup.GEOMETRY }
            if (it.renderedGeometry.isIdentity && (geometryDraft != null || !state.edits.geometry.isIdentity))
                GeometryCropCanvas(it, state.visibleEdits.geometry, editing = geometryDraft != null,
                    enabled = state.draftReady, photoMargin = if (view.margins) photoViewMargin else 0.dp,
                    bitmap = hdrPreview.bitmap ?: it.result, physicalAspect = geometryDraft?.geometryAspect,
                    showsGrid = geometryDraft?.geometryGrid ?: true) { value ->
                onDraftEdit(state.visibleEdits.copy(geometry = value), false)
            }
            else PhotoCanvas(it, compare && state.draft?.group != AdjustmentGroup.GEOMETRY, state.photo?.name.orEmpty(), photoCanvas, photoInfo, infoMode, onInfoClick, onPreviewSizeChange,
                mode = view.preferredMode, holdingBefore = view.holdingBefore && state.draft?.group != AdjustmentGroup.GEOMETRY && hslTarget == null && wbProbe == null && pointColorProbe == null, hslTarget = hslTarget, wbProbe = wbProbe, pointColorProbe = pointColorProbe,
                showOverlays = !view.purePreview, margins = view.margins, workspaceControls = workspaceControls,
                histogramExpanded = histogramExpanded, onHistogramExpandedChange = onHistogramExpandedChange, hdrPreview = hdrPreview, hdrResetKey = hdrResetKey,
                detail = state.detail.takeIf { state.draft?.group != AdjustmentGroup.GEOMETRY },
                detailTiles = state.detailTiles.takeIf { state.draft?.group != AdjustmentGroup.GEOMETRY }.orEmpty(),
                onDetailRequest = if (state.draft?.group == AdjustmentGroup.GEOMETRY) ({}) else onDetailRequest,
                inspection = if (state.draft?.group == AdjustmentGroup.GEOMETRY) InspectionSessionState() else inspection,
                onInspectionMove = onInspectionMove,
                onInspectionAnchorSelect = onInspectionAnchorSelect,
                focusPointProjection = focusPointProjection.takeIf { state.draft?.group != AdjustmentGroup.GEOMETRY && inspection.focusPointOverlayEnabled },
                onCanvasTap = { if (state.draft?.group != AdjustmentGroup.GEOMETRY) onCanvasTap() }, onHoldBefore = { onHoldBefore(it && state.draft?.group != AdjustmentGroup.GEOMETRY) },
                onModeChange = onModeChange, onCompareClose = onCompareClose, viewingEnabled = state.draft?.group != AdjustmentGroup.GEOMETRY && state.controlsEnabled,
                bottomOverlayInset = comparisonInset, bottomOverlay = {
                    Column(Modifier.wrapContentWidth(), horizontalAlignment = Alignment.CenterHorizontally) {
                        if (showTargetStatus && hslTarget != null) HslTargetCanvasControls(hslTarget, Modifier.padding(8.dp))
                        if (showTargetStatus && wbProbe != null) WbProbeCanvasControls(wbProbe, Modifier.padding(8.dp))
                        if (showTargetStatus && pointColorProbe != null) PointColorCanvasControls(pointColorProbe, Modifier.padding(8.dp))
                        EditorSaveNotice(state, onSaveRetry, Modifier.padding(start = 4.dp, end = 4.dp, top = 8.dp))
                    }
                },
                sharpenMaskBitmap = sharpenMaskOverlay.takeIf { state.draft?.group != AdjustmentGroup.GEOMETRY },
                referenceView = referenceView.takeIf { state.draft?.group != AdjustmentGroup.GEOMETRY },
                onReferenceClose = onClearReferenceView,
                maskCanvas = state.draft?.takeIf {
                    !compare && !state.visibleEdits.isHDREditing &&
                        (it.group == AdjustmentGroup.LOCAL_MASKS || it.group == AdjustmentGroup.SPOT_HEAL)
                }?.let { draft ->
                    MaskCanvasState(
                        draft = draft,
                        overlayBitmap = localMaskOverlay,
                        colorEyedropperActive = maskColorEyedropperEnabled,
                        onUpdateDraft = onUpdateWorkspaceDraft,
                        onPickColorRange = onPickMaskColorRange, onBrushFull = onMaskBrushFull,
                        subject = subjectMask,
                    )
                })
        } ?: if (loading.showsEmptyCanvasLoading) {
            EmptyCanvasLoading(reduceMotion = reduceMotion)
        } else {
            EmptyEditor(onAlbum, onFile, state.operation == Operation.NONE, onCamera)
        }
        val previewStatus = stringResource(when {
            state.operation == Operation.IMPORT -> R.string.importing
            state.operation == Operation.IMPORT_LOOK || state.lookImportPreparing ||
                state.importingHDRCameraProfile || state.importingInputProfile ->
                R.string.look_importing
            state.operation == Operation.PREPARE_EXPORT || state.operation == Operation.EXPORT -> R.string.exporting
            state.matchingProcessing -> R.string.processing_migration_matching
            showsProgressLine -> R.string.rendering
            state.previewOutdated -> R.string.editor_preview_outdated
            else -> R.string.editor_preview_updated
        })
        if (state.preview != null || showsProgressLine) {
            Box(Modifier.align(Alignment.TopCenter).fillMaxWidth().height(3.dp)
                .testTag("preview-progress").semantics { stateDescription = previewStatus; liveRegion = LiveRegionMode.Polite }) {
                if (showsProgressLine) {
                    if (reduceMotion) Box(Modifier.fillMaxSize().background(MaterialTheme.colorScheme.primary))
                    else LinearProgressIndicator(
                        modifier = Modifier.fillMaxSize(),
                        color = MaterialTheme.colorScheme.primary,
                        trackColor = Color.White.copy(alpha = 0.16f),
                    )
                }
            }
        }
        if (!view.purePreview) {
            if (state.operation == Operation.EXPORT) {
                val progress = state.exportProgress?.coerceIn(0f, 1f)
                val animatedProgress by animateFloatAsState(targetValue = progress ?: 0f, label = "exportProgress")
                Column(
                    Modifier.align(Alignment.TopStart).padding(12.dp)
                        .background(Color.Black.copy(alpha = .72f), RoundedCornerShape(10.dp))
                        .padding(start = 10.dp, end = 4.dp, top = 4.dp, bottom = 6.dp),
                ) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        if (!reduceMotion) {
                            CircularProgressIndicator(
                                modifier = Modifier.size(14.dp).testTag("export-loading"),
                                strokeWidth = 2.dp,
                                color = Color.White,
                            )
                            Spacer(Modifier.width(6.dp))
                        }
                        Text(stringResource(R.string.exporting), color = Color.White, style = MaterialTheme.typography.labelSmall)
                        if (progress != null) {
                            Text(
                                " ${(progress * 100).toInt().coerceIn(0, 100)}%",
                                color = Color.White,
                                style = MaterialTheme.typography.labelSmall,
                            )
                        }
                        TextButton(
                            onClick = onCancelExport,
                            contentPadding = PaddingValues(horizontal = 8.dp, vertical = 2.dp),
                            modifier = Modifier.testTag("export-cancel"),
                        ) {
                            Text(stringResource(R.string.cancel), color = Color.White, style = MaterialTheme.typography.labelSmall)
                        }
                    }
                    if (progress != null && (progress > 0f || reduceMotion)) {
                        LinearProgressIndicator(
                            progress = { if (reduceMotion) progress else animatedProgress },
                            modifier = Modifier.width(140.dp).height(3.dp).padding(end = 6.dp).testTag("export-progress"),
                        )
                    } else if (!reduceMotion) {
                        LinearProgressIndicator(
                            modifier = Modifier.width(140.dp).height(3.dp).padding(end = 6.dp).testTag("export-progress"),
                        )
                    }
                }
            } else {
                val bannerRes = loading.immediateBannerRes ?: loading.delayedBannerRes?.takeIf { slowRendering }
                bannerRes?.let {
                    Row(
                        Modifier.align(Alignment.TopStart).padding(12.dp)
                            .background(Color.Black.copy(alpha = .72f), RoundedCornerShape(10.dp))
                            .padding(horizontal = 10.dp, vertical = 6.dp)
                            .testTag("editor-activity-banner"),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        if (!reduceMotion) {
                            CircularProgressIndicator(
                                modifier = Modifier.size(12.dp),
                                strokeWidth = 1.5.dp,
                                color = Color.White,
                            )
                            Spacer(Modifier.width(6.dp))
                        }
                        Text(stringResource(it), color = Color.White, style = MaterialTheme.typography.labelSmall)
                    }
                }
            }
            // 打开的直方图会盖住提示，等它关上再显示；HDR 照片不画直方图。
            val histogramCovers = histogramExpanded == true && state.preview?.hdr == null
            CanvasTopNotices(subjectMask.objectSelect, state.preview != null && !compare && !histogramCovers, photoInfo, infoMode, Modifier.align(Alignment.TopCenter)) {
                RenderError(
                    state = state,
                    onRetry = onRetry, onDismissOpenFailure = onDismissOpenFailure,
                    modifier = Modifier.padding(top = 4.dp),
                    onSwitchToNeutralLook = onSwitchToNeutralLook,
                )
            }
        }
        if (state.preview == null || (state.draft?.group == AdjustmentGroup.GEOMETRY && state.saveState == EditSaveState.FAILED)) EditorSaveNotice(state, onSaveRetry, Modifier.align(Alignment.BottomCenter)
            .padding(start = 12.dp, end = 12.dp, bottom = comparisonInset))
    }
}

@Composable
internal fun EditorSaveNotice(state: EditorState, onRetry: () -> Unit, modifier: Modifier) {
    if (state.saveState == EditSaveState.NONE || (state.draft != null && state.saveState != EditSaveState.FAILED)) return
    val failed = state.saveState == EditSaveState.FAILED
    val text = stringResource(when (state.saveState) {
        EditSaveState.SAVED -> R.string.edit_saved
        EditSaveState.RESTORED -> R.string.edit_restored
        else -> R.string.edit_unsaved
    })
    Surface(modifier.widthIn(max = 400.dp).testTag("edit-save-notice"),
        shape = MaterialTheme.shapes.small,
        color = if (failed) MaterialTheme.colorScheme.errorContainer else MaterialTheme.colorScheme.surfaceContainerHigh,
        contentColor = if (failed) MaterialTheme.colorScheme.onErrorContainer else MaterialTheme.colorScheme.onSurfaceVariant) {
        if (failed) TextButton(onClick = onRetry, modifier = Modifier.testTag("edit-save-retry").semantics { liveRegion = LiveRegionMode.Polite }) {
            Text(state.saveError ?: text, Modifier.heightIn(max = 72.dp).verticalScroll(rememberScrollState()), color = MaterialTheme.colorScheme.onErrorContainer,
                style = MaterialTheme.typography.labelSmall)
        } else Text(text, Modifier.padding(horizontal = 12.dp, vertical = 8.dp).semantics { liveRegion = LiveRegionMode.Polite }, maxLines = 3,
            overflow = TextOverflow.Ellipsis, style = MaterialTheme.typography.labelSmall)
    }
}

@Composable
internal fun RenderError(
    state: EditorState,
    onRetry: () -> Unit,
    modifier: Modifier = Modifier,
    onSwitchToNeutralLook: () -> Unit = {},
    onDismissOpenFailure: () -> Unit = {},
) {
    (state.openFailure ?: state.error)?.let { error ->
        Row(modifier.fillMaxWidth().heightIn(max = 96.dp).background(MaterialTheme.colorScheme.errorContainer)
            .padding(horizontal = 12.dp), verticalAlignment = Alignment.CenterVertically) {
            val message = if (state.openFailure == null && state.previewOutdated) "${stringResource(R.string.editor_preview_outdated)}\n$error" else error
            Text(message, Modifier.weight(1f).verticalScroll(rememberScrollState()), style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onErrorContainer)
            if (state.openFailure != null) {
                // 用旧版显影重试会换掉照片，正在调整时不能点。
                if (state.retryLegacyX3f) TextButton(onClick = onRetry, enabled = state.operation == Operation.NONE && state.draft == null,
                    modifier = Modifier.testTag("x3f.retryLegacy")) { Text(stringResource(R.string.x3f_retry_legacy)) }
                TextButton(onClick = onDismissOpenFailure, modifier = Modifier.testTag("open-failure.close")) {
                    Text(stringResource(R.string.message_close))
                }
            } else if (state.lookDegraded && state.photo != null) {
                TextButton(
                    onClick = onSwitchToNeutralLook,
                    enabled = state.operation == Operation.NONE && !state.committingAdjustments,
                    modifier = Modifier.testTag("look.switchNeutral"),
                ) {
                    Text(stringResource(R.string.switch_to_neutral_look))
                }
            } else if (state.previewOutdated) TextButton(onClick = onRetry, enabled = state.operation == Operation.NONE,
                modifier = Modifier.testTag("preview.retry")) {
                Text(stringResource(R.string.retry))
            } else if (!state.lookDegraded) TextButton(onClick = onDismissOpenFailure, modifier = Modifier.testTag("error-notice.close")) {
                Text(stringResource(R.string.message_close))
            }
        }
    }
}

@Composable
internal fun EmptyCanvasLoading(reduceMotion: Boolean) {
    Surface(
        modifier = Modifier.testTag("empty-canvas-loading"),
        shape = RoundedCornerShape(12.dp),
        color = Color.Black.copy(alpha = 0.45f),
        border = BorderStroke(1.dp, Color.White.copy(alpha = 0.12f)),
    ) {
        Column(
            modifier = Modifier.padding(horizontal = 24.dp, vertical = 20.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            if (!reduceMotion) {
                CircularProgressIndicator(
                    modifier = Modifier.size(24.dp),
                    strokeWidth = 2.5.dp,
                    color = MaterialTheme.colorScheme.primary,
                )
            }
            Text(
                stringResource(R.string.importing),
                color = Color.White,
                style = MaterialTheme.typography.bodyMedium,
            )
        }
    }
}

@Composable
internal fun EmptyEditor(onAlbum: () -> Unit, onFile: () -> Unit, enabled: Boolean, onCamera: () -> Unit = {}) {
    Column(Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(24.dp), horizontalAlignment = Alignment.CenterHorizontally,
        verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Button(onClick = onAlbum, enabled = enabled) { Icon(AppIcons.Outlined.PhotoLibrary, null); Spacer(Modifier.width(8.dp)); Text(stringResource(R.string.select_photo)) }
        TextButton(onClick = onFile, enabled = enabled) { Text(stringResource(R.string.open_file)) }
        TextButton(onClick = onCamera, enabled = enabled, modifier = Modifier.testTag("camera-entry")) { Text(stringResource(R.string.camera_import)) }
        Text(stringResource(R.string.empty_hint), color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodyMedium)
    }
}
