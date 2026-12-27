package com.rawlab.android.editor.canvas

import com.rawlab.android.ui.AppIcons

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.Image
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.layout.boundsInWindow
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.layout
import androidx.compose.ui.layout.positionInWindow
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.graphics.drawscope.Stroke
import com.rawlab.android.editor.controls.HslTargetActions
import com.rawlab.android.editor.controls.PointColorProbeActions
import com.rawlab.android.editor.controls.WbProbeActions
import com.rawlab.android.editor.ReferenceSource
import com.rawlab.android.editor.ReferenceViewState
import com.rawlab.android.editor.inspection.ReferenceInspectionTarget
import com.rawlab.android.editor.inspection.resolveActiveOutputFromReference
import com.rawlab.android.editor.inspection.resolveReferenceAnchorOutput
import com.rawlab.android.editor.inspection.resolveReferenceLiveOutput
import androidx.compose.foundation.focusable
import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.gestures.calculatePan
import androidx.compose.foundation.gestures.calculateZoom
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Info
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.listSaver
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.FilterQuality
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.input.key.*
import androidx.compose.ui.input.pointer.PointerInputScope
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.input.pointer.positionChanged
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import kotlin.math.max
import kotlin.math.abs
import kotlin.math.roundToInt
import com.rawlab.android.R
import com.rawlab.android.editor.inspection.FocusPointProjection
import com.rawlab.android.editor.inspection.InspectionBitmap
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.editor.inspection.InspectionOverlayMode
import com.rawlab.android.editor.inspection.InspectionSessionState
import com.rawlab.android.editor.objectmask.ObjectSelectGestureSession
import com.rawlab.android.editor.render.PreviewDetailOverlay
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.render.HDRBitmapAdapter
import com.rawlab.android.photo.PhotoInfo

internal val photoViewMargin = 8.dp

class PhotoCanvasState {
    var viewport by mutableStateOf<PhotoViewport?>(null)
    var view by mutableStateOf(PhotoViewTransform())
    var pureOrigin by mutableStateOf<PhotoViewTransform?>(null)
    var split by mutableFloatStateOf(.5f)
    var zoom: PhotoZoom?
        get() = viewport?.let(view::project)
        set(value) { viewport?.let { if (value != null) view = PhotoViewTransform.from(value, it) } }

    fun resize(next: PhotoViewport) { viewport = next }
    fun transform(factor: Float, pan: Offset, focus: Offset, pane: PhotoViewport? = viewport) {
        val area = pane ?: return
        view = PhotoViewTransform.from(view.project(area).transform(area, factor, pan.x, pan.y, focus.x, focus.y), area)
    }
    fun doubleTap(point: Offset, pane: PhotoViewport? = viewport) {
        val area = pane ?: return
        view = PhotoViewTransform.from(view.project(area).doubleTap(area, point.x, point.y), area)
    }
    fun enterPure() { if (pureOrigin == null) pureOrigin = view }
    fun exitPure() { pureOrigin?.let { view = it }; pureOrigin = null }

    companion object {
        private const val FORMAT = -3f
        val Saver = listSaver<PhotoCanvasState, Float>(save = {
            val origin = it.pureOrigin
            listOf(FORMAT, it.split, it.view.magnification, it.view.focusX, it.view.focusY,
                if (origin == null) 0f else 1f, origin?.magnification ?: 1f, origin?.focusX ?: .5f, origin?.focusY ?: .5f)
        }, restore = { saved ->
            PhotoCanvasState().apply {
                when {
                    saved.size == 1 -> if (saved[0].isFinite()) split = saved[0].coerceIn(0f, 1f)
                    saved.size == 8 && saved.all { it.isFinite() } && (1..5).all { saved[it] > 0f } -> {
                        split = saved[0].coerceIn(0f, 1f)
                        val area = PhotoViewport(saved[1], saved[2], saved[3], saved[4])
                        viewport = area
                        view = PhotoViewTransform.from(PhotoZoom(saved[5], saved[6], saved[7]).constrained(area), area)
                    }
                    saved.size == 9 && saved[0] == FORMAT && saved.all { it.isFinite() } &&
                        saved[2] > 0f && saved[3] in 0f..1f && saved[4] in 0f..1f &&
                        saved[5] in listOf(0f, 1f) && saved[6] > 0f && saved[7] in 0f..1f && saved[8] in 0f..1f -> {
                        split = saved[1].coerceIn(0f, 1f)
                        view = PhotoViewTransform(saved[2], saved[3], saved[4])
                        if (saved[5] == 1f) pureOrigin = PhotoViewTransform(saved[6], saved[7], saved[8])
                    }
                }
            }
        })
    }
}

@Composable
private fun DetailOverlayTiles(
    tiles: List<PreviewDetailOverlay>,
    useNeutral: Boolean,
    fullImage: PhotoImageRect,
    hdrParameters: com.rawlab.android.engine.HDRDisplayParameters,
    fp16Enabled: Boolean,
    overlayMode: InspectionOverlayMode = InspectionOverlayMode.NONE,
) {
    if (tiles.isEmpty() || fullImage.width <= 0f || fullImage.height <= 0f) return
    val preferHwBuffer = android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.Q &&
        androidx.compose.ui.platform.LocalView.current.isHardwareAccelerated &&
        !overlayMode.isActive
    val resolved = ArrayList<Pair<PreviewDetailOverlay, androidx.compose.ui.graphics.ImageBitmap>>(tiles.size)
    for (tile in tiles) {
        key(tile.tileKey ?: tile.normalizedRect) {
            val tileResetKey = tile.tileKey ?: tile.normalizedRect
            val rawBitmap = if (useNeutral) {
                (if (overlayMode.isActive) null else HDRBitmapAdapter.rememberBitmap(tile.hdrNeutral, hdrParameters, fp16Enabled, resetKey = tileResetKey, preferHardwareBuffer = preferHwBuffer)) ?: tile.neutral
            } else {
                (if (overlayMode.isActive) null else HDRBitmapAdapter.rememberBitmap(tile.hdrResult, hdrParameters, fp16Enabled, resetKey = tileResetKey, preferHardwareBuffer = preferHwBuffer)) ?: tile.result
            }
            if (rawBitmap != null) {
                val displayBitmap = InspectionBitmap.rememberBitmap(rawBitmap, overlayMode)
                resolved += tile to remember(displayBitmap) { displayBitmap.asImageBitmap() }
            }
        }
    }
    if (resolved.isEmpty()) return
    Canvas(Modifier.fillMaxSize()) {
        for ((tile, imageBitmap) in resolved) {
            val dst = detailTileDstRect(fullImage, tile.normalizedRect, size.width, size.height) ?: continue
            drawImage(
                image = imageBitmap,
                dstOffset = IntOffset(dst.left, dst.top),
                dstSize = IntSize(dst.width, dst.height),
                filterQuality = FilterQuality.Medium,
            )
        }
    }
}

@Composable
internal fun PhotoCanvas(
    pair: PreviewPair, compare: Boolean, filename: String, state: PhotoCanvasState,
    info: PhotoInfo? = null, infoMode: Int = 0, onInfoClick: () -> Unit = {},
    onPreviewSizeChange: (Int) -> Unit = {}, bottomOverlayInset: Dp = 0.dp,
    bottomOverlay: @Composable () -> Unit = {},
    mode: ComparisonMode = ComparisonMode.SIDE_BY_SIDE, holdingBefore: Boolean = false,
    showOverlays: Boolean = true, margins: Boolean = false,
    onCanvasTap: () -> Unit = {}, onHoldBefore: (Boolean) -> Unit = {},
    onModeChange: (ComparisonMode) -> Unit = {}, onCompareClose: () -> Unit = {}, viewingEnabled: Boolean = true,
    hslTarget: HslTargetActions? = null, workspaceControls: Boolean = false,
    histogramExpanded: Boolean? = null, onHistogramExpandedChange: (Boolean) -> Unit = {},
    hdrPreview: PhotoHDRPreview = rememberPhotoHDRPreview(pair.hdr?.result),
    hdrResetKey: Any? = null,
    detail: PreviewDetailOverlay? = null,
    detailTiles: List<PreviewDetailOverlay> = emptyList(),
    onDetailRequest: (ViewportRoiRequest?) -> Unit = {},
    inspection: InspectionSessionState = InspectionSessionState(),
    onInspectionMove: (Float, Float) -> Unit = { _, _ -> },
    onInspectionAnchorSelect: (Long) -> Unit = {},
    focusPointProjection: FocusPointProjection? = null,
    wbProbe: WbProbeActions? = null,
    pointColorProbe: PointColorProbeActions? = null,
    sharpenMaskBitmap: android.graphics.Bitmap? = null,
    maskCanvas: MaskCanvasState? = null,
    referenceView: ReferenceViewState? = null,
    onReferenceClose: () -> Unit = {},
) {
    val wipeDescription = stringResource(R.string.editor_compare_split)
    val fitDescription = stringResource(R.string.zoom_fit)
    val beforeLabel = stringResource(R.string.editor_compare_before)
    val afterLabel = stringResource(R.string.result)
    val activeEditLabel = stringResource(R.string.active_edit_label)
    val falseColorLabel = stringResource(R.string.hdr_false_color)
    val activeReference = referenceView?.takeIf { it.isActive }
    val refFrame = activeReference?.frame
    val referenceDisplayLabel: String = when (val src = activeReference?.source) {
        is ReferenceSource.AlbumPhotoRef -> stringResource(R.string.reference_with_name, src.displayName)
        is ReferenceSource.ExternalImageRef -> stringResource(R.string.reference_external_with_name, src.displayName)
        is ReferenceSource.SavedSnapshotRef -> stringResource(R.string.snapshot_with_name, src.displayName)
        null -> beforeLabel
    }
    val effectiveCompare = compare || activeReference != null
    val leftPaneLabel = if (activeReference != null) referenceDisplayLabel else beforeLabel
    val rightPaneLabel = if (activeReference != null) activeEditLabel else afterLabel
    val pureAction = stringResource(if (showOverlays) R.string.editor_preview_enter else R.string.editor_preview_exit)
    val holdAction = stringResource(if (holdingBefore) R.string.editor_compare_show_after else R.string.editor_compare_hold_before)
    val resetSplit = stringResource(R.string.editor_compare_reset_split)
    val tap by rememberUpdatedState(onCanvasTap)
    val hold by rememberUpdatedState(onHoldBefore)
    val target by rememberUpdatedState(hslTarget)
    val probe by rememberUpdatedState(wbProbe)
    val pointProbe by rememberUpdatedState(pointColorProbe)
    val latestOnDetailRequest by rememberUpdatedState(onDetailRequest)
    val latestInspection by rememberUpdatedState(inspection)
    val latestOnInspectionMove by rememberUpdatedState(onInspectionMove)
    val latestMaskCanvas by rememberUpdatedState(maskCanvas)
    val focusRequester = remember { FocusRequester() }
    var canvasOrigin by remember { mutableStateOf(Offset.Zero) }
    val labelBounds = remember { mutableStateMapOf<String, Rect>() }
    var targetTouch by remember { mutableStateOf<Offset?>(null) }
    var targetAnchor by remember { mutableStateOf<Offset?>(null) }
    var targetImage by remember { mutableStateOf<android.graphics.Bitmap?>(null) }
    var inspectionTouch by remember { mutableStateOf<Offset?>(null) }
    var inspectionAnchorPt by remember { mutableStateOf<Offset?>(null) }
    val hdrParameters = hdrPreview.parameters
    DisposableEffect(Unit) { onDispose { hold(false); target?.cancel(); probe?.cancel(); pointProbe?.cancel() } }
    BoxWithConstraints(Modifier.fillMaxSize().padding(if (margins) photoViewMargin else 0.dp).clipToBounds()) {
        if (constraints.maxWidth == 0 || constraints.maxHeight == 0) return@BoxWithConstraints
        val canvasWidth = constraints.maxWidth.toFloat(); val canvasHeight = constraints.maxHeight.toFloat()
        val horizontal = constraints.maxWidth >= constraints.maxHeight
        val sideBySide = effectiveCompare && mode == ComparisonMode.SIDE_BY_SIDE
        val gap = 1.dp
        val gapPx = with(androidx.compose.ui.platform.LocalDensity.current) { gap.roundToPx() }
        val nativeWidth = pair.nativeWidth.coerceAtLeast(1).toFloat()
        val nativeHeight = pair.nativeHeight.coerceAtLeast(1).toFloat()
        val primary = PhotoViewport(nativeWidth, nativeHeight,
            if (sideBySide && horizontal) ((constraints.maxWidth - gapPx) / 2).toFloat() else constraints.maxWidth.toFloat(),
            if (sideBySide && !horizontal) ((constraints.maxHeight - gapPx) / 2).toFloat() else constraints.maxHeight.toFloat())
        SideEffect { if (state.viewport != primary) state.resize(primary) }
        val projectedZoom = state.view.project(primary)
        val previewEdge = if (pair.hdr == null) {
            minOf(1600, maxOf(pair.nativeWidth, pair.nativeHeight))
        } else {
            primary.previewLongEdge(projectedZoom.scale)
        }
        val baseLongEdge = maxOf(pair.result.width, pair.result.height)
        val detailRequest = primary.detailRequest(
            projectedZoom,
            baseLongEdge,
            if (pair.hdr != null) 1280 else 2048,
            active = true,
        )
        LaunchedEffect(previewEdge) { onPreviewSizeChange(previewEdge) }
        LaunchedEffect(detailRequest, pair.nativeWidth, pair.nativeHeight) { latestOnDetailRequest(detailRequest) }
        val percent = "${(projectedZoom.scale * 100).roundToInt()}%"
        val before = holdingBefore && !effectiveCompare && hslTarget == null && wbProbe == null && pointColorProbe == null
        val resultOrigin = Offset(if (sideBySide && horizontal) primary.width + gapPx else 0f,
            if (sideBySide && !horizontal) primary.height + gapPx else 0f)
        val touchImage by rememberUpdatedState(pair.result)
        val targetDividerRadius = with(androidx.compose.ui.platform.LocalDensity.current) { 24.dp.toPx() }
        val targetHit: (Offset) -> Offset? = { point ->
            if (labelBounds.values.any { it.contains(point + canvasOrigin) }) null else {
                val local = point-resultOrigin
                hslTargetCoordinates(primary, state.view.project(primary), local.x, local.y,
                    if (effectiveCompare && mode == ComparisonMode.WIPE) state.split else null, targetDividerRadius)
                    ?.let { Offset(it.first,it.second) }
            }
        }
        @Composable fun pane(modifier: Modifier, neutralOnly: Boolean = false, paneLabel: String? = null) {
            BoxWithConstraints(modifier.clipToBounds()) {
                val isReferencePane = neutralOnly && activeReference != null
                val refBmpWidth = refFrame?.bitmap?.width?.coerceAtLeast(1)?.toFloat() ?: nativeWidth
                val refBmpHeight = refFrame?.bitmap?.height?.coerceAtLeast(1)?.toFloat() ?: nativeHeight
                val area = PhotoViewport(
                    if (isReferencePane) refBmpWidth else nativeWidth,
                    if (isReferencePane) refBmpHeight else nativeHeight,
                    constraints.maxWidth.toFloat(),
                    constraints.maxHeight.toFloat(),
                )
                val zoom = state.view.project(area)
                val fullImage = photoFullImageRect(area, zoom)
                val image = photoImageRect(area, zoom)
                val transform = Modifier.fillMaxSize().graphicsLayer {
                    scaleX = zoom.scale / area.fitScale; scaleY = zoom.scale / area.fitScale
                    translationX = zoom.x; translationY = zoom.y
                }
                val wipe = effectiveCompare && mode == ComparisonMode.WIPE
                val overlayActive = inspection.overlay.isActive
                val preferHwBuffer = android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.Q &&
                    androidx.compose.ui.platform.LocalView.current.isHardwareAccelerated &&
                    !overlayActive
                val activeMaskBitmap = if (!neutralOnly && !before) sharpenMaskBitmap else null
                val hdrBitmap = if (isReferencePane || overlayActive || activeMaskBitmap != null) null else if (neutralOnly || before)
                    HDRBitmapAdapter.rememberBitmap(pair.hdr?.neutral, hdrParameters, hdrPreview.fp16Enabled, resetKey = hdrResetKey, preferHardwareBuffer = preferHwBuffer)
                else hdrPreview.bitmap
                val rawShownBitmap = when {
                    isReferencePane -> refFrame?.bitmap
                    hdrBitmap != null -> hdrBitmap
                    neutralOnly || before -> pair.neutral
                    else -> pair.result
                }
                val shownBitmap = activeMaskBitmap ?: rawShownBitmap?.let { InspectionBitmap.rememberBitmap(it, inspection.overlay) }
                val activeTiles = if (isReferencePane || activeMaskBitmap != null) emptyList()
                else if (detailTiles.isNotEmpty() && pair.hdr == null) detailTiles else listOfNotNull(detail)
                Box(Modifier.fillMaxSize()
                    .pointerInput(state, area, effectiveCompare, mode, viewingEnabled, hslTarget != null, wbProbe != null, pointColorProbe != null, maskCanvas != null, inspection.monitorEnabled) {
                        if (hslTarget == null && wbProbe == null && pointColorProbe == null && maskCanvas == null && !inspection.monitorEnabled) detectTapGestures(onDoubleTap = { hold(false); state.doubleTap(it, area) },
                            onLongPress = { if (!effectiveCompare && viewingEnabled) hold(true) },
                            onPress = { try { tryAwaitRelease() } finally { hold(false) } }, onTap = { if (viewingEnabled || !showOverlays) tap() })
                    }) {
                    if (isReferencePane && shownBitmap == null) {
                        Box(Modifier.fillMaxSize().background(Color(0xff141414)), contentAlignment = Alignment.Center) {
                            when {
                                activeReference?.loading == true ->
                                    CircularProgressIndicator(Modifier.testTag("reference-loading"))
                                activeReference?.errorMessage != null ->
                                    Text(
                                        activeReference.errorMessage,
                                        color = Color.White,
                                        style = MaterialTheme.typography.bodyMedium,
                                        modifier = Modifier.padding(16.dp).testTag("reference-error"),
                                    )
                            }
                        }
                    } else if (shownBitmap != null) {
                        Image(shownBitmap.asImageBitmap(), null,
                            transform.testTag(
                                if (isReferencePane) "reference-preview-image"
                                else if (neutralOnly || before) "comparison-before" else "comparison-after"
                            ).semantics {
                                if (!isReferencePane && hdrParameters.falseColor && hdrBitmap != null) stateDescription = falseColorLabel
                            }, contentScale = ContentScale.Fit)
                    }
                    if (!isReferencePane) {
                        DetailOverlayTiles(activeTiles, useNeutral = neutralOnly || before, fullImage = fullImage, hdrParameters = hdrParameters, fp16Enabled = hdrPreview.fp16Enabled, overlayMode = inspection.overlay)
                    }
                    if (!neutralOnly && !before && maskCanvas != null) {
                        com.rawlab.android.editor.objectmask.ActiveMaskCanvasOverlay(maskCanvas, area, fullImage, pair, targetDividerRadius)
                    }
                    if (wipe) {
                        Box(Modifier.fillMaxSize().drawWithContent {
                            val x = image.splitX(state.split)
                            clipRect(image.left, image.top, x, image.bottom) { this@drawWithContent.drawContent() }
                            drawLine(Color.White, Offset(x, image.top), Offset(x, image.bottom), 1.dp.toPx())
                        }) {
                            if (activeReference != null) {
                                if (refFrame != null) {
                                    val refWipeBitmap = InspectionBitmap.rememberBitmap(refFrame.bitmap, inspection.overlay)
                                    val refWipeArea = PhotoViewport(
                                        refFrame.bitmap.width.coerceAtLeast(1).toFloat(),
                                        refFrame.bitmap.height.coerceAtLeast(1).toFloat(),
                                        area.width,
                                        area.height,
                                    )
                                    val refWipeZoom = state.view.project(refWipeArea)
                                    val refWipeTransform = Modifier.fillMaxSize().graphicsLayer {
                                        scaleX = refWipeZoom.scale / refWipeArea.fitScale
                                        scaleY = refWipeZoom.scale / refWipeArea.fitScale
                                        translationX = refWipeZoom.x
                                        translationY = refWipeZoom.y
                                    }
                                    Image(refWipeBitmap.asImageBitmap(), null, refWipeTransform.testTag("reference-preview-image"), contentScale = ContentScale.Fit)
                                } else {
                                    Box(Modifier.fillMaxSize().background(Color(0xff141414)), contentAlignment = Alignment.Center) {
                                        when {
                                            activeReference.loading -> CircularProgressIndicator(Modifier.testTag("reference-loading"))
                                            activeReference.errorMessage != null -> Text(
                                                activeReference.errorMessage,
                                                color = Color.White,
                                                style = MaterialTheme.typography.bodyMedium,
                                                modifier = Modifier.padding(16.dp).testTag("reference-error"),
                                            )
                                        }
                                    }
                                }
                            } else {
                                val neutralBase = if (overlayActive) null else HDRBitmapAdapter.rememberBitmap(pair.hdr?.neutral, hdrParameters, hdrPreview.fp16Enabled, resetKey = hdrResetKey, preferHardwareBuffer = preferHwBuffer)
                                val neutralShown = InspectionBitmap.rememberBitmap(neutralBase ?: pair.neutral, inspection.overlay)
                                Image(neutralShown.asImageBitmap(), null, transform, contentScale = ContentScale.Fit)
                                DetailOverlayTiles(activeTiles, useNeutral = true, fullImage = fullImage, hdrParameters = hdrParameters, fp16Enabled = hdrPreview.fp16Enabled, overlayMode = inspection.overlay)
                            }
                        }
                        Box(Modifier.offset { IntOffset(image.left.roundToInt(), image.top.roundToInt()) }
                            .size(with(androidx.compose.ui.platform.LocalDensity.current) { image.width.toDp() }, with(androidx.compose.ui.platform.LocalDensity.current) { image.height.toDp() })
                            .testTag("comparison-wipe").semantics {
                            contentDescription = wipeDescription
                            stateDescription = "${(state.split * 100).roundToInt()}%"
                            progressBarRangeInfo = ProgressBarRangeInfo(state.split, 0f..1f)
                            setProgress { if (!it.isFinite()) false else { state.split = it.coerceIn(0f, 1f); true } }
                            customActions = listOf(CustomAccessibilityAction(resetSplit) { state.split = .5f; true })
                        }.onKeyEvent {
                            if (it.type != KeyEventType.KeyDown) false else when (it.key) {
                                Key.DirectionLeft, Key.DirectionDown -> { state.split = (state.split - .02f).coerceAtLeast(0f); true }
                                Key.DirectionRight, Key.DirectionUp -> { state.split = (state.split + .02f).coerceAtMost(1f); true }
                                Key.MoveHome -> { state.split = .5f; true }
                                else -> false
                            }
                        }.focusable())
                        Box(Modifier.offset { IntOffset((image.splitX(state.split).coerceIn(image.left + minOf(24.dp.toPx(), image.width / 2), image.right - minOf(24.dp.toPx(), image.width / 2)) - 16.dp.toPx()).roundToInt(), ((image.top + image.bottom) / 2 - 16.dp.toPx()).roundToInt()) }
                            .size(32.dp).testTag("comparison-handle").background(Color.White, CircleShape).padding(4.dp)) {
                            Icon(AppIcons.Outlined.SwapHoriz, null, Modifier.fillMaxSize().testTag("comparison-handle-glyph"), tint = Color.Black)
                        }
                    }
                    if (showOverlays && (paneLabel != null || wipe)) {
                        Box(Modifier.offset { IntOffset(image.left.roundToInt(), image.top.roundToInt()) }
                            .size(with(androidx.compose.ui.platform.LocalDensity.current) { image.width.toDp() }, with(androidx.compose.ui.platform.LocalDensity.current) { image.height.toDp() })) {
                            val labels = if (paneLabel != null) listOf(paneLabel) else listOf(leftPaneLabel, rightPaneLabel)
                            val labelStyle = MaterialTheme.typography.labelSmall
                            val measurer = rememberTextMeasurer()
                            val separateRows = paneLabel == null && labels.sumOf { measurer.measure(it, labelStyle).size.width } +
                                with(androidx.compose.ui.platform.LocalDensity.current) { 32.dp.toPx() } > image.width
                            val labelPadding = if (separateRows) 0.dp else 4.dp
                            val afterTop = with(androidx.compose.ui.platform.LocalDensity.current) {
                                if (paneLabel == null && !separateRows && image.right > area.width - 60.dp.toPx())
                                    (60.dp.toPx() - image.top).coerceAtLeast(0f).toDp() else 0.dp
                            }
                            for ((index, label) in labels.withIndex()) {
                                val labelKey = "$neutralOnly-$index"
                                DisposableEffect(labelKey) { onDispose { labelBounds.remove(labelKey) } }
                                Text(label,
                                Modifier.align(if (paneLabel != null || index == 0) Alignment.TopStart
                                    else if (separateRows) Alignment.BottomEnd else Alignment.TopEnd)
                                    .padding(top = if (index == 1) afterTop else 0.dp).padding(labelPadding).testTag(if (neutralOnly || paneLabel == null && index == 0) "comparison-label-before" else "comparison-label-after")
                                    .background(Color.Black.copy(alpha = .65f)).padding(labelPadding)
                                    .onGloballyPositioned { labelBounds[labelKey] = it.boundsInWindow() }, color = Color.White,
                                style = labelStyle, maxLines = 1)
                            }
                        }
                    }
                }
            }
        }
        Box(Modifier.fillMaxSize().testTag("photo-canvas")
            .onGloballyPositioned { canvasOrigin = it.positionInWindow() }
            .focusRequester(focusRequester).onKeyEvent { event ->
                val action = target
                if (action == null || event.type != KeyEventType.KeyDown) false else when (event.key) {
                    Key.Escape -> { action.cancel(); true }
                    Key.DirectionUp, Key.DirectionRight -> { action.key(if (event.isShiftPressed) .1f else 1f); true }
                    Key.DirectionDown, Key.DirectionLeft -> { action.key(if (event.isShiftPressed) -.1f else -1f); true }
                    else -> false
                }
            }.focusable(hslTarget != null).semantics {
            contentDescription = filename
            stateDescription = if (before) beforeLabel else if (primary.isFit(state.view.project(primary).scale)) "$fitDescription $percent" else percent
            customActions = buildList {
                add(CustomAccessibilityAction("100%") { state.zoom = PhotoZoom(1f); true })
                add(CustomAccessibilityAction(fitDescription) { state.view = PhotoViewTransform(); true })
                if (hslTarget == null && wbProbe == null && pointColorProbe == null && (viewingEnabled || !showOverlays)) add(CustomAccessibilityAction(pureAction) { tap(); true })
                if (hslTarget == null && wbProbe == null && pointColorProbe == null && viewingEnabled && !compare) add(CustomAccessibilityAction(holdAction) { hold(!holdingBefore); true })
            }
        }) {
            val activeSrcSize = InspectionGeometryMapper.inferSourceSize(pair.nativeWidth, pair.nativeHeight, pair.renderedGeometry)
            val inspectionHit: (Offset) -> Offset? = { point ->
                val inLeftPane = sideBySide && activeReference != null && refFrame != null &&
                    (if (horizontal) point.x < resultOrigin.x else point.y < resultOrigin.y)
                if (inLeftPane && refFrame != null && activeReference != null) {
                    val leftArea = PhotoViewport(
                        refFrame.bitmap.width.coerceAtLeast(1).toFloat(),
                        refFrame.bitmap.height.coerceAtLeast(1).toFloat(),
                        primary.width,
                        primary.height,
                    )
                    hslTargetCoordinates(leftArea, state.view.project(leftArea), point.x, point.y, null, 0f)
                        ?.let { rawRef ->
                            val refTarget = ReferenceInspectionTarget(
                                bitmap = refFrame.bitmap,
                                sourceWidth = refFrame.sourceWidth,
                                sourceHeight = refFrame.sourceHeight,
                                renderedGeometry = refFrame.renderedGeometry,
                                isSnapshot = activeReference.isSnapshotReference,
                            )
                            resolveActiveOutputFromReference(
                                refOutX = rawRef.first.coerceIn(0f, 1f),
                                refOutY = rawRef.second.coerceIn(0f, 1f),
                                activeSourceWidth = activeSrcSize.first,
                                activeSourceHeight = activeSrcSize.second,
                                activeGeometry = pair.renderedGeometry,
                                reference = refTarget,
                            )?.let { (ax, ay) -> Offset(ax, ay) }
                        }
                } else {
                    val local = point - resultOrigin
                    hslTargetCoordinates(primary, state.view.project(primary), local.x, local.y, null, 0f)
                        ?.let { Offset(it.first.coerceIn(0f, 1f), it.second.coerceIn(0f, 1f)) }
                }
            }
            Box(Modifier.fillMaxSize().pointerInput(state, primary, effectiveCompare, mode, horizontal, hslTarget != null, hslTarget?.state?.axis, hslTarget?.state?.curveMode, hslTarget?.state?.curveChannel, wbProbe != null, pointColorProbe != null, maskCanvas != null, inspection.monitorEnabled, pair.nativeWidth, pair.nativeHeight, pair.renderedGeometry, refFrame?.bitmap?.width, refFrame?.bitmap?.height, refFrame?.sourceWidth, refFrame?.sourceHeight, refFrame?.renderedGeometry, activeReference?.isSnapshotReference) {
                photoGestures(state, primary, effectiveCompare && mode == ComparisonMode.WIPE, { hold(false) },
                    target = { target }, wbProbe = { probe }, pointColorProbe = { pointProbe }, targetHit = targetHit, targetFocus = { focusRequester.requestFocus() },
                    targetPointer = { position, anchor ->
                        targetTouch = position
                        if (anchor != null) { targetAnchor = anchor; targetImage = touchImage }
                        if (position == null) targetImage = null
                    },
                    inspectionProbe = { target == null && probe == null && pointProbe == null && latestMaskCanvas == null && latestInspection.monitorEnabled },
                    inspectionHit = inspectionHit,
                    inspectionMove = { x, y -> latestOnInspectionMove(x, y) },
                    inspectionPointer = { pos, anchor ->
                        inspectionTouch = pos
                        inspectionAnchorPt = anchor
                    },
                    maskCanvas = { if (target == null && probe == null && pointProbe == null) latestMaskCanvas else null },
                    maskPair = pair,
                    maskResultOrigin = resultOrigin,
                    maskHitRadiusPx = targetDividerRadius,
                    maskBlocked = { point -> labelBounds.values.any { it.contains(point + canvasOrigin) } }) { point ->
                    Offset(if (sideBySide && horizontal && point.x > primary.width) primary.width + gapPx else 0f,
                        if (sideBySide && !horizontal && point.y > primary.height) primary.height + gapPx else 0f)
                }
            }) {
            if (sideBySide) {
                if (horizontal) Row(Modifier.fillMaxSize()) {
                    pane(Modifier.weight(1f).fillMaxHeight(), true, leftPaneLabel); Spacer(Modifier.width(gap)); pane(Modifier.weight(1f).fillMaxHeight(), paneLabel = rightPaneLabel)
                } else Column(Modifier.fillMaxSize()) {
                    pane(Modifier.weight(1f).fillMaxWidth(), true, leftPaneLabel); Spacer(Modifier.height(gap)); pane(Modifier.weight(1f).fillMaxWidth(), paneLabel = rightPaneLabel)
                }
            } else pane(Modifier.fillMaxSize())
            }
            if (showOverlays) {
                pair.hdr?.let { hdr ->
                    HDRMonitoring((if (before) hdr.neutral else hdr.result).statistics, hdrPreview.display,
                        hdrParameters.mode, hdrParameters.falseColor, hdrPreview.onModeChange, hdrPreview.onFalseColorChange,
                        Modifier.align(Alignment.TopEnd)
                            .padding(top = if (effectiveCompare) 64.dp else if (workspaceControls) 48.dp else 8.dp, end = 8.dp))
                }
                if (hslTarget == null && wbProbe == null && pointColorProbe == null) {
                    BoxWithConstraints(Modifier.fillMaxSize().padding(top = if (workspaceControls) 48.dp else 0.dp)) {
                        PhotoInfoOverlay(info, infoMode, onInfoClick, maxHeight, if (effectiveCompare) 112.dp else 64.dp, !workspaceControls)
                    }
                }
                DisposableEffect(Unit) { onDispose { labelBounds.remove("bottom-overlay") } }
                Box(Modifier.align(Alignment.BottomCenter).wrapContentWidth().layout { measurable, constraints ->
                    val overlay = measurable.measure(constraints.copy(minWidth = 0, minHeight = 0))
                    val inset = bottomOverlayInset.roundToPx()
                        .coerceIn(0, (constraints.maxHeight - overlay.height).coerceAtLeast(0))
                    layout(overlay.width, overlay.height + inset) { overlay.placeRelative(0, 0) }
                }.onGloballyPositioned { labelBounds["bottom-overlay"] = it.boundsInWindow() }) { bottomOverlay() }
                if (effectiveCompare) {
                    var menu by remember { mutableStateOf(false) }
                    Box(Modifier.align(Alignment.TopEnd).padding(top = 8.dp, end = 8.dp)) {
                        IconButton(onClick = { menu = true }, Modifier.size(48.dp)
                            .background(Color.Black.copy(alpha = .65f), CircleShape).testTag("comparison-mode")) {
                            Icon(AppIcons.Outlined.SwapHoriz, stringResource(R.string.editor_compare_mode), tint = Color.White)
                        }
                        DropdownMenu(menu, { menu = false }) {
                            DropdownMenuItem(text = { Text(stringResource(R.string.editor_compare_side_by_side)) }, onClick = { menu = false; onModeChange(ComparisonMode.SIDE_BY_SIDE) })
                            DropdownMenuItem(text = { Text(stringResource(R.string.editor_compare_wipe)) }, onClick = { menu = false; onModeChange(ComparisonMode.WIPE) })
                            if (activeReference != null) {
                                DropdownMenuItem(
                                    text = { Text(stringResource(R.string.reference_exit_view)) },
                                    modifier = Modifier.testTag("comparison-exit-reference"),
                                    onClick = { menu = false; onReferenceClose() },
                                )
                            } else {
                                DropdownMenuItem(text = { Text(stringResource(R.string.editor_compare_disable)) }, onClick = { menu = false; onCompareClose() })
                            }
                        }
                    }
                }
            }
            val markerPoint = when {
                hslTarget != null && hslTarget.state.x != null && hslTarget.state.y != null ->
                    Offset(hslTarget.state.x, hslTarget.state.y)
                wbProbe != null && wbProbe.state.x != null && wbProbe.state.y != null ->
                    Offset(wbProbe.state.x, wbProbe.state.y)
                else -> null
            }
            if (markerPoint != null) {
                val projected = state.view.project(primary)
                val photoWidth = primary.imageWidth*projected.scale; val photoHeight = primary.imageHeight*projected.scale
                val photoLeft = resultOrigin.x+(primary.width-photoWidth)/2+projected.x
                val photoTop = resultOrigin.y+(primary.height-photoHeight)/2+projected.y
                Canvas(Modifier.fillMaxSize()) {
                    val point = Offset(photoLeft+markerPoint.x*photoWidth, photoTop+markerPoint.y*photoHeight)
                    drawCircle(Color.Black, 9.dp.toPx(), point, style = Stroke(4.dp.toPx()))
                    drawCircle(Color.White, 9.dp.toPx(), point, style = Stroke(2.dp.toPx()))
                }
                val finger = targetTouch; val anchor = targetAnchor; val magnified = targetImage
                if (hslTarget != null && finger != null && anchor != null && magnified != null) {
                    val radius = with(androidx.compose.ui.platform.LocalDensity.current) { 44.dp.toPx() }
                    val centerX = finger.x.coerceIn(radius, maxOf(radius, canvasWidth-radius))
                    val centerY = (if (finger.y > radius*2.5f) finger.y-radius*1.65f else finger.y+radius*1.65f)
                        .coerceIn(radius, maxOf(radius, canvasHeight-radius))
                    Canvas(Modifier.offset { IntOffset((centerX-radius).roundToInt(), (centerY-radius).roundToInt()) }
                        .size(88.dp).clip(CircleShape).background(Color.Black).border(2.dp, Color.White, CircleShape)
                        .testTag("hsl-target-loupe")) {
                        drawImage(magnified.asImageBitmap(), srcSize = IntSize(magnified.width, magnified.height),
                            dstOffset = IntOffset((size.width/2-anchor.x*photoWidth*3).roundToInt(), (size.height/2-anchor.y*photoHeight*3).roundToInt()),
                            dstSize = IntSize((photoWidth*3).roundToInt().coerceAtLeast(1), (photoHeight*3).roundToInt().coerceAtLeast(1)))
                        drawCircle(Color.Black, 6.dp.toPx(), style = Stroke(4.dp.toPx()))
                        drawCircle(Color.White, 6.dp.toPx(), style = Stroke(2.dp.toPx()))
                    }
                }
            }
            if (hslTarget == null && wbProbe == null && inspection.overlay != InspectionOverlayMode.NEUTRAL_GRAY_50 &&
                (inspection.monitorEnabled || inspection.anchors.isNotEmpty())
            ) {
                val projected = state.view.project(primary)
                val photoWidth = primary.imageWidth * projected.scale
                val photoHeight = primary.imageHeight * projected.scale
                val photoLeft = resultOrigin.x + (primary.width - photoWidth) / 2f + projected.x
                val photoTop = resultOrigin.y + (primary.height - photoHeight) / 2f + projected.y
                val srcSize = InspectionGeometryMapper.inferSourceSize(pair.nativeWidth, pair.nativeHeight, pair.renderedGeometry)

                if (inspection.monitorEnabled) {
                    val cx = inspection.liveOutputX ?: 0.5f
                    val cy = inspection.liveOutputY ?: 0.5f
                    Canvas(Modifier.fillMaxSize().testTag("inspection-crosshair")) {
                        val pt = Offset(photoLeft + cx * photoWidth, photoTop + cy * photoHeight)
                        drawProbeReticle(
                            center = pt,
                            outerRadiusPx = 6.5.dp.toPx(),
                            tickInnerPx = 3.5.dp.toPx(),
                            tickOuterPx = 11.dp.toPx(),
                            centerDotPx = 1.1.dp.toPx(),
                            haloWidthPx = 3.dp.toPx(),
                            strokeWidthPx = 1.4.dp.toPx(),
                        )
                    }
                    val finger = inspectionTouch
                    val anchor = inspectionAnchorPt
                    val loupeImg = if (before) pair.neutral else pair.result
                    if (finger != null && anchor != null) {
                        val radius = with(androidx.compose.ui.platform.LocalDensity.current) { 44.dp.toPx() }
                        val centerX = finger.x.coerceIn(radius, maxOf(radius, canvasWidth - radius))
                        val centerY = (if (finger.y > radius * 2.5f) finger.y - radius * 1.65f else finger.y + radius * 1.65f)
                            .coerceIn(radius, maxOf(radius, canvasHeight - radius))
                        Canvas(Modifier.offset { IntOffset((centerX - radius).roundToInt(), (centerY - radius).roundToInt()) }
                            .size(88.dp).clip(CircleShape).background(Color.Black).border(2.dp, Color.Yellow, CircleShape)
                            .testTag("inspection-crosshair-loupe")) {
                            drawImage(loupeImg.asImageBitmap(), srcSize = IntSize(loupeImg.width, loupeImg.height),
                                dstOffset = IntOffset((size.width / 2 - anchor.x * photoWidth * 3).roundToInt(), (size.height / 2 - anchor.y * photoHeight * 3).roundToInt()),
                                dstSize = IntSize((photoWidth * 3).roundToInt().coerceAtLeast(1), (photoHeight * 3).roundToInt().coerceAtLeast(1)))
                            drawProbeReticle(
                                center = Offset(size.width / 2f, size.height / 2f),
                                outerRadiusPx = 5.dp.toPx(),
                                tickInnerPx = 2.8.dp.toPx(),
                                tickOuterPx = 9.dp.toPx(),
                                centerDotPx = 1.dp.toPx(),
                                haloWidthPx = 2.8.dp.toPx(),
                                strokeWidthPx = 1.3.dp.toPx(),
                            )
                        }
                    }
                }

                inspection.anchors.forEachIndexed { idx, anchor ->
                    val outPt = InspectionGeometryMapper.sourceNormToOutputNorm(
                        anchor.sourceX, anchor.sourceY, srcSize.first, srcSize.second, pair.renderedGeometry
                    )
                    if (outPt != null) {
                        val selected = inspection.selectedAnchorId == anchor.id
                        val px = (photoLeft + outPt.first * photoWidth).roundToInt()
                        val py = (photoTop + outPt.second * photoHeight).roundToInt()
                        val pinRadiusPx = with(androidx.compose.ui.platform.LocalDensity.current) { 10.dp.roundToPx() }
                        Box(
                            contentAlignment = Alignment.Center,
                            modifier = Modifier
                                .offset { IntOffset(px - pinRadiusPx, py - pinRadiusPx) }
                                .size(20.dp)
                                .clip(CircleShape)
                                .background(if (selected) Color.Yellow else Color.Black.copy(alpha = 0.78f), CircleShape)
                                .border(1.5.dp, if (selected) Color.Black else Color.White, CircleShape)
                                .clickable { onInspectionAnchorSelect(anchor.id) }
                                .testTag("inspection-anchor-pin-${idx + 1}")
                        ) {
                            Text(
                                "${idx + 1}",
                                style = MaterialTheme.typography.labelSmall,
                                color = if (selected) Color.Black else Color.White
                            )
                        }
                    }
                }
                if (sideBySide && activeReference != null && refFrame != null) {
                    val refVp = PhotoViewport(
                        refFrame.bitmap.width.coerceAtLeast(1).toFloat(),
                        refFrame.bitmap.height.coerceAtLeast(1).toFloat(),
                        primary.width,
                        primary.height,
                    )
                    val refProjected = state.view.project(refVp)
                    val refWidth = refVp.imageWidth * refProjected.scale
                    val refHeight = refVp.imageHeight * refProjected.scale
                    val refLeft = (refVp.width - refWidth) / 2f + refProjected.x
                    val refTop = (refVp.height - refHeight) / 2f + refProjected.y
                    val refTarget = ReferenceInspectionTarget(
                        bitmap = refFrame.bitmap,
                        sourceWidth = refFrame.sourceWidth,
                        sourceHeight = refFrame.sourceHeight,
                        renderedGeometry = refFrame.renderedGeometry,
                        isSnapshot = activeReference.isSnapshotReference,
                    )
                    if (inspection.monitorEnabled) {
                        val cx = inspection.liveOutputX ?: 0.5f
                        val cy = inspection.liveOutputY ?: 0.5f
                        val refLivePt = resolveReferenceLiveOutput(
                            activeOutX = cx,
                            activeOutY = cy,
                            activeSourceWidth = srcSize.first,
                            activeSourceHeight = srcSize.second,
                            activeGeometry = pair.renderedGeometry,
                            reference = refTarget,
                        )
                        if (refLivePt != null) {
                            Canvas(Modifier.fillMaxSize().testTag("inspection-reference-crosshair")) {
                                val pt = Offset(refLeft + refLivePt.first * refWidth, refTop + refLivePt.second * refHeight)
                                drawProbeReticle(
                                    center = pt,
                                    outerRadiusPx = 6.5.dp.toPx(),
                                    tickInnerPx = 3.5.dp.toPx(),
                                    tickOuterPx = 11.dp.toPx(),
                                    centerDotPx = 1.1.dp.toPx(),
                                    haloWidthPx = 3.dp.toPx(),
                                    strokeWidthPx = 1.4.dp.toPx(),
                                )
                            }
                        }
                    }
                    inspection.anchors.forEachIndexed { idx, anchor ->
                        val refOut = resolveReferenceAnchorOutput(
                            anchor = anchor,
                            activeSourceWidth = srcSize.first,
                            activeSourceHeight = srcSize.second,
                            activeGeometry = pair.renderedGeometry,
                            reference = refTarget,
                        )
                        if (refOut != null) {
                            val selected = inspection.selectedAnchorId == anchor.id
                            val rpx = (refLeft + refOut.first * refWidth).roundToInt()
                            val rpy = (refTop + refOut.second * refHeight).roundToInt()
                            val pinRadiusPx = with(androidx.compose.ui.platform.LocalDensity.current) { 10.dp.roundToPx() }
                            Box(
                                contentAlignment = Alignment.Center,
                                modifier = Modifier
                                    .offset { IntOffset(rpx - pinRadiusPx, rpy - pinRadiusPx) }
                                    .size(20.dp)
                                    .clip(CircleShape)
                                    .background(if (selected) Color.Yellow else Color.Black.copy(alpha = 0.78f), CircleShape)
                                    .border(1.5.dp, if (selected) Color.Black else Color.White, CircleShape)
                                    .clickable { onInspectionAnchorSelect(anchor.id) }
                                    .testTag("inspection-reference-anchor-pin-${idx + 1}")
                            ) {
                                Text(
                                    "${idx + 1}",
                                    style = MaterialTheme.typography.labelSmall,
                                    color = if (selected) Color.Black else Color.White
                                )
                            }
                        }
                    }
                }
            }
            val activeFocusProjection = focusPointProjection?.takeIf {
                inspection.focusPointOverlayEnabled &&
                    it.visible &&
                    !before &&
                    !(effectiveCompare && mode == ComparisonMode.WIPE) &&
                    inspection.overlay != InspectionOverlayMode.NEUTRAL_GRAY_50
            }
            if (activeFocusProjection != null) {
                val projected = state.view.project(primary)
                val photoWidth = primary.imageWidth * projected.scale
                val photoHeight = primary.imageHeight * projected.scale
                val photoLeft = resultOrigin.x + (primary.width - photoWidth) / 2f + projected.x
                val photoTop = resultOrigin.y + (primary.height - photoHeight) / 2f + projected.y
                if (photoWidth > 0f && photoHeight > 0f) {
                    Canvas(Modifier.fillMaxSize().testTag("inspection-focus-point-overlay")) {
                        clipRect(photoLeft, photoTop, photoLeft + photoWidth, photoTop + photoHeight) {
                            drawFocusPointReticle(
                                projection = activeFocusProjection,
                                photoLeft = photoLeft,
                                photoTop = photoTop,
                                photoWidth = photoWidth,
                                photoHeight = photoHeight,
                            )
                        }
                    }
                }
            }
            val liveLumCursor: Float? = if (hslTarget == null && wbProbe == null && (inspection.monitorEnabled || inspection.selectedAnchorId != null)) {
                val activeTilesForSample = if (detailTiles.isNotEmpty() && pair.hdr == null) detailTiles else emptyList()
                val activeDetailForSample = if (activeTilesForSample.isEmpty()) detail else null
                val cursorPt: Pair<Float, Float>? = if (inspection.liveOutputX != null && inspection.liveOutputY != null) {
                    inspection.liveOutputX to inspection.liveOutputY
                } else if (inspection.selectedAnchorId != null) {
                    val sel = inspection.anchors.firstOrNull { it.id == inspection.selectedAnchorId }
                    sel?.let {
                        val srcSize = InspectionGeometryMapper.inferSourceSize(pair.nativeWidth, pair.nativeHeight, pair.renderedGeometry)
                        InspectionGeometryMapper.sourceNormToOutputNorm(it.sourceX, it.sourceY, srcSize.first, srcSize.second, pair.renderedGeometry)
                    }
                } else if (inspection.monitorEnabled) {
                    0.5f to 0.5f
                } else null
                cursorPt?.let { (nx, ny) ->
                    InspectionBitmap.samplePreview(
                        base = if (before) pair.neutral else pair.result,
                        detailTiles = activeTilesForSample,
                        detailOverlay = activeDetailForSample,
                        useNeutral = before,
                        normX = nx,
                        normY = ny
                    )?.luminance?.toFloat()
                }
            } else null
            val refLumCursor: Float? = if (activeReference != null && refFrame != null && hslTarget == null && wbProbe == null && (inspection.monitorEnabled || inspection.selectedAnchorId != null)) {
                val srcSize = InspectionGeometryMapper.inferSourceSize(pair.nativeWidth, pair.nativeHeight, pair.renderedGeometry)
                val refTarget = ReferenceInspectionTarget(
                    bitmap = refFrame.bitmap,
                    sourceWidth = refFrame.sourceWidth,
                    sourceHeight = refFrame.sourceHeight,
                    renderedGeometry = refFrame.renderedGeometry,
                    isSnapshot = activeReference.isSnapshotReference,
                )
                val refCursorPt: Pair<Float, Float>? = if (inspection.liveOutputX != null && inspection.liveOutputY != null) {
                    resolveReferenceLiveOutput(
                        activeOutX = inspection.liveOutputX,
                        activeOutY = inspection.liveOutputY,
                        activeSourceWidth = srcSize.first,
                        activeSourceHeight = srcSize.second,
                        activeGeometry = pair.renderedGeometry,
                        reference = refTarget,
                    )
                } else if (inspection.selectedAnchorId != null) {
                    val sel = inspection.anchors.firstOrNull { it.id == inspection.selectedAnchorId }
                    sel?.let {
                        resolveReferenceAnchorOutput(
                            anchor = it,
                            activeSourceWidth = srcSize.first,
                            activeSourceHeight = srcSize.second,
                            activeGeometry = pair.renderedGeometry,
                            reference = refTarget,
                        )
                    }
                } else if (inspection.monitorEnabled) {
                    resolveReferenceLiveOutput(
                        activeOutX = 0.5f,
                        activeOutY = 0.5f,
                        activeSourceWidth = srcSize.first,
                        activeSourceHeight = srcSize.second,
                        activeGeometry = pair.renderedGeometry,
                        reference = refTarget,
                    )
                } else null
                refCursorPt?.let { (rx, ry) ->
                    InspectionBitmap.samplePreview(
                        base = refFrame.bitmap,
                        detailTiles = emptyList(),
                        detailOverlay = null,
                        useNeutral = false,
                        normX = rx,
                        normY = ry,
                    )?.luminance?.toFloat()
                }
            } else null
            RgbHistogramOverlay(if (before) pair.neutralHistogram else pair.resultHistogram, before, showOverlays && hslTarget == null && wbProbe == null && pair.hdr == null,
                Modifier.align(Alignment.TopEnd).padding(top = if (effectiveCompare) 56.dp else if (workspaceControls) 48.dp else 8.dp, end = 8.dp),
                showToggle = !workspaceControls, expandedOverride = histogramExpanded, onExpandedChange = onHistogramExpandedChange,
                luminanceCursor = liveLumCursor,
                referenceHistogram = refFrame?.histogram,
                referenceActive = activeReference != null,
                referenceLabel = if (activeReference != null) referenceDisplayLabel else null,
                activeLabel = if (activeReference != null) activeEditLabel else null,
                referenceLuminanceCursor = refLumCursor)
        }
    }
}

@Composable
internal fun PhotoInfoOverlay(info: PhotoInfo?, mode: Int, onInfoClick: () -> Unit, availableHeight: Dp, endInset: Dp, showsButton: Boolean = true, tagged: Boolean = true) {
    val modeDescription = when (mode) {
        1 -> stringResource(R.string.info_file)
        2 -> stringResource(R.string.info_capture)
        else -> stringResource(R.string.info_hidden)
    }
    if (showsButton) IconButton(
        onClick = onInfoClick,
        modifier = Modifier.padding(8.dp).size(48.dp)
            .background(Color.Black.copy(alpha = .65f), CircleShape)
            .testTag("photo-info-button")
            .semantics { contentDescription = modeDescription },
    ) {
        Icon(Icons.Outlined.Info, modeDescription, Modifier.size(24.dp), tint = Color.White)
    }
    if (mode != 0 && info != null) {
        Column(
            Modifier.heightIn(max = availableHeight).padding(start = if (showsButton) 60.dp else 8.dp, top = 12.dp, end = endInset).widthIn(max = 360.dp)
                .background(Color.Black.copy(alpha = .72f))
                .padding(horizontal = 10.dp, vertical = 8.dp)
                .then(if (tagged) Modifier.testTag("photo-info-panel") else Modifier),
            verticalArrangement = Arrangement.spacedBy(2.dp),
        ) {
            if (mode == 1) {
                InfoLine(stringResource(R.string.info_filename), info.fileName)
                InfoLine(stringResource(R.string.info_capture_time), info.captureTime)
                InfoLine(stringResource(R.string.info_orientation), info.orientationCorrection)
                InfoLine(stringResource(R.string.info_original_dimensions),
                    if (info.originalWidth != null && info.originalHeight != null) "${info.originalWidth} × ${info.originalHeight}" else null)
            } else {
                InfoLine(stringResource(R.string.info_filename), info.fileName)
                val hasCaptureParameters = info.camera != null || info.lens != null || info.shutter != null ||
                    info.aperture != null || info.iso != null || info.focalLength != null
                if (!hasCaptureParameters) {
                    Text(stringResource(R.string.info_capture_missing), color = Color.White, style = MaterialTheme.typography.labelSmall)
                }
                InfoLine(stringResource(R.string.info_camera), info.camera)
                InfoLine(stringResource(R.string.info_lens), info.lens)
                InfoLine(stringResource(R.string.info_shutter), info.shutter)
                InfoLine(stringResource(R.string.info_aperture), info.aperture?.let { "f/$it" })
                InfoLine(stringResource(R.string.info_iso), info.iso)
                InfoLine(stringResource(R.string.info_focal_length), info.focalLength)
            }
        }
    }
}

@Composable
private fun InfoLine(title: String, value: String?) {
    Text(
        "${title}  ${value ?: stringResource(R.string.info_unavailable)}",
        color = Color.White,
        style = MaterialTheme.typography.labelSmall,
        modifier = Modifier.fillMaxWidth(),
    )
}

private fun DrawScope.drawProbeReticle(
    center: Offset,
    outerRadiusPx: Float,
    tickInnerPx: Float,
    tickOuterPx: Float,
    centerDotPx: Float,
    haloWidthPx: Float,
    strokeWidthPx: Float,
    strokeColor: Color = Color.Yellow,
) {
    val haloColor = Color.Black.copy(alpha = 0.85f)
    val haloExtra = ((haloWidthPx - strokeWidthPx) * 0.5f).coerceAtLeast(0f)

    drawCircle(haloColor, outerRadiusPx, center, style = Stroke(width = haloWidthPx))
    drawLine(haloColor, Offset(center.x - tickOuterPx, center.y), Offset(center.x - tickInnerPx, center.y), strokeWidth = haloWidthPx, cap = StrokeCap.Round)
    drawLine(haloColor, Offset(center.x + tickInnerPx, center.y), Offset(center.x + tickOuterPx, center.y), strokeWidth = haloWidthPx, cap = StrokeCap.Round)
    drawLine(haloColor, Offset(center.x, center.y - tickOuterPx), Offset(center.x, center.y - tickInnerPx), strokeWidth = haloWidthPx, cap = StrokeCap.Round)
    drawLine(haloColor, Offset(center.x, center.y + tickInnerPx), Offset(center.x, center.y + tickOuterPx), strokeWidth = haloWidthPx, cap = StrokeCap.Round)
    drawCircle(haloColor, centerDotPx + haloExtra, center)

    drawCircle(strokeColor, outerRadiusPx, center, style = Stroke(width = strokeWidthPx))
    drawLine(strokeColor, Offset(center.x - tickOuterPx, center.y), Offset(center.x - tickInnerPx, center.y), strokeWidth = strokeWidthPx, cap = StrokeCap.Round)
    drawLine(strokeColor, Offset(center.x + tickInnerPx, center.y), Offset(center.x + tickOuterPx, center.y), strokeWidth = strokeWidthPx, cap = StrokeCap.Round)
    drawLine(strokeColor, Offset(center.x, center.y - tickOuterPx), Offset(center.x, center.y - tickInnerPx), strokeWidth = strokeWidthPx, cap = StrokeCap.Round)
    drawLine(strokeColor, Offset(center.x, center.y + tickInnerPx), Offset(center.x, center.y + tickOuterPx), strokeWidth = strokeWidthPx, cap = StrokeCap.Round)
    drawCircle(strokeColor, centerDotPx, center)
}

private fun buildCornerBracketsPath(
    left: Float,
    top: Float,
    right: Float,
    bottom: Float,
    leg: Float,
): Path = Path().apply {
    moveTo(left, top + leg)
    lineTo(left, top)
    lineTo(left + leg, top)
    moveTo(right - leg, top)
    lineTo(right, top)
    lineTo(right, top + leg)
    moveTo(right, bottom - leg)
    lineTo(right, bottom)
    lineTo(right - leg, bottom)
    moveTo(left + leg, bottom)
    lineTo(left, bottom)
    lineTo(left, bottom - leg)
}

private fun DrawScope.drawFocusPointReticle(
    projection: FocusPointProjection,
    photoLeft: Float,
    photoTop: Float,
    photoWidth: Float,
    photoHeight: Float,
) {
    val cx = photoLeft + projection.normX.toFloat() * photoWidth
    val cy = photoTop + projection.normY.toFloat() * photoHeight
    if (!cx.isFinite() || !cy.isFinite()) return

    val afColor = Color(0.24f, 0.92f, 0.45f)
    val haloColor = Color.Black.copy(alpha = 0.72f)
    val haloStroke = Stroke(width = 3.5.dp.toPx(), cap = StrokeCap.Round, join = StrokeJoin.Round)
    val fgStroke = Stroke(width = 1.75.dp.toPx(), cap = StrokeCap.Round, join = StrokeJoin.Round)

    if (projection.hasBox && projection.normWidth > 0.0 && projection.normHeight > 0.0) {
        val w = maxOf(14.dp.toPx(), projection.normWidth.toFloat() * photoWidth)
        val h = maxOf(14.dp.toPx(), projection.normHeight.toFloat() * photoHeight)
        val left = cx - w * 0.5f
        val top = cy - h * 0.5f
        val corner = minOf(14.dp.toPx(), minOf(w, h) * 0.28f).coerceAtLeast(4.dp.toPx())

        drawRect(haloColor, Offset(left, top), Size(w, h), style = Stroke(width = 2.5.dp.toPx()))
        drawRect(afColor.copy(alpha = 0.65f), Offset(left, top), Size(w, h), style = Stroke(width = 1.dp.toPx()))

        val brackets = buildCornerBracketsPath(left, top, left + w, top + h, corner)
        val crossHalf = minOf(4.dp.toPx(), minOf(w, h) * 0.2f)
        drawPath(brackets, haloColor, style = haloStroke)
        drawLine(haloColor, Offset(cx - crossHalf, cy), Offset(cx + crossHalf, cy), strokeWidth = 3.5.dp.toPx(), cap = StrokeCap.Round)
        drawLine(haloColor, Offset(cx, cy - crossHalf), Offset(cx, cy + crossHalf), strokeWidth = 3.5.dp.toPx(), cap = StrokeCap.Round)

        drawPath(brackets, afColor, style = fgStroke)
        drawLine(afColor, Offset(cx - crossHalf, cy), Offset(cx + crossHalf, cy), strokeWidth = 1.75.dp.toPx(), cap = StrokeCap.Round)
        drawLine(afColor, Offset(cx, cy - crossHalf), Offset(cx, cy + crossHalf), strokeWidth = 1.75.dp.toPx(), cap = StrokeCap.Round)
    } else {
        val side = 22.dp.toPx()
        val half = side * 0.5f
        val brackets = buildCornerBracketsPath(cx - half, cy - half, cx + half, cy + half, 6.dp.toPx())
        val crossHalf = 5.dp.toPx()
        drawPath(brackets, haloColor, style = haloStroke)
        drawLine(haloColor, Offset(cx - crossHalf, cy), Offset(cx + crossHalf, cy), strokeWidth = 3.5.dp.toPx(), cap = StrokeCap.Round)
        drawLine(haloColor, Offset(cx, cy - crossHalf), Offset(cx, cy + crossHalf), strokeWidth = 3.5.dp.toPx(), cap = StrokeCap.Round)

        drawPath(brackets, afColor, style = fgStroke)
        drawLine(afColor, Offset(cx - crossHalf, cy), Offset(cx + crossHalf, cy), strokeWidth = 1.75.dp.toPx(), cap = StrokeCap.Round)
        drawLine(afColor, Offset(cx, cy - crossHalf), Offset(cx, cy + crossHalf), strokeWidth = 1.75.dp.toPx(), cap = StrokeCap.Round)
        drawCircle(afColor, 1.75.dp.toPx(), Offset(cx, cy))
    }
}

private suspend fun PointerInputScope.photoGestures(state: PhotoCanvasState, area: PhotoViewport, wipe: Boolean,
    cancelHold: () -> Unit, target: () -> HslTargetActions? = { null }, wbProbe: () -> WbProbeActions? = { null },
    pointColorProbe: () -> PointColorProbeActions? = { null },
    targetHit: (Offset) -> Offset? = { null }, targetPointer: (Offset?, Offset?) -> Unit = { _, _ -> }, targetFocus: () -> Unit = {},
    inspectionProbe: () -> Boolean = { false }, inspectionHit: (Offset) -> Offset? = { null },
    inspectionMove: (Float, Float) -> Unit = { _, _ -> }, inspectionPointer: (Offset?, Offset?) -> Unit = { _, _ -> },
    maskCanvas: () -> MaskCanvasState? = { null },
    maskPair: PreviewPair? = null,
    maskResultOrigin: Offset = Offset.Zero,
    maskHitRadiusPx: Float = 0f,
    maskBlocked: (Offset) -> Boolean = { false },
    paneOrigin: (Offset) -> Offset) {
    awaitEachGesture {
        val down = awaitFirstDown(requireUnconsumed = false)
        val origin = paneOrigin(down.position)
        val origins = mutableMapOf(down.id to origin)
        val downPosition = down.position - origin
        val image = photoImageRect(area, state.view.project(area))
        val initialSplit = state.split
        val handleX = image.splitX(initialSplit).coerceIn(image.left + minOf(24.dp.toPx(), image.width / 2), image.right - minOf(24.dp.toPx(), image.width / 2))
        val wipeHit = wipe && abs(downPosition.x - handleX) <= 24.dp.toPx() && downPosition.x in image.left..image.right && downPosition.y in image.top..image.bottom
        var targeting = target()
        var activeProbe = if (targeting == null) wbProbe() else null
        var activePointProbe = if (targeting == null && activeProbe == null) pointColorProbe() else null
        if (wipeHit) {
            targeting?.cancel(); targeting = null
            activeProbe?.cancel(); activeProbe = null
            activePointProbe?.cancel(); activePointProbe = null
        }
        var targetStarted = false; var targetEnded = false
        var inspectionStarted = false
        var probeDownPoint: Offset? = null
        var maskSession: MaskCanvasGesture? = null
        if (targeting != null) {
            val point = targetHit(down.position)
            if (point != null) {
                targetStarted = true; targeting.begin(point.x, point.y); targetPointer(down.position, point)
                targetFocus(); down.consume()
            } else targeting.reject()
        } else if (activeProbe != null || activePointProbe != null) {
            probeDownPoint = targetHit(down.position)
        } else if (!wipeHit && maskCanvas() != null && maskPair != null && !maskBlocked(down.position)) {
            val point = down.position - maskResultOrigin
            val candidate = touchedPhotoRect(area, state.view.project(area), point.x, point.y)
                ?.let { maskCanvas()!!.gesture(it, maskPair, maskHitRadiusPx) }
            if (candidate?.tryBegin(point) == true) {
                maskSession = candidate
                if (candidate.blocksDefaultPanOnDrag) down.consume()
            }
        } else if (!wipeHit && inspectionProbe()) {
            val point = inspectionHit(down.position)
            if (point != null) {
                inspectionStarted = true
                inspectionMove(point.x, point.y)
                inspectionPointer(down.position, point)
                down.consume()
            }
        }
        val targetScale = .5f / 1.dp.toPx()
        var transformed = false
        var dragging = false
        try {
            do {
                val event = awaitPointerEvent()
                val fingers = event.changes.count { it.pressed }
                event.changes.filter { it.pressed }.forEach { origins.getOrPut(it.id) { paneOrigin(it.position) } }
                if (fingers >= 2) {
                    if (targetStarted) { targeting?.cancel(); targetStarted = false; targetPointer(null, null) }
                    if (inspectionStarted) { inspectionStarted = false; inspectionPointer(null, null) }
                    maskSession?.cancelOnMultiTouchOrAbort(); maskSession = null
                    activeProbe = null; activePointProbe = null; probeDownPoint = null
                    cancelHold(); transformed = true
                    val zoom = state.view.project(area)
                    val pointers = event.changes.filter { it.pressed && it.previousPressed }
                    val photoFocus = pointers.map { pointer ->
                        val point = pointer.previousPosition - origins.getValue(pointer.id)
                        Offset(.5f + (point.x - area.width / 2 - zoom.x) / (area.imageWidth * zoom.scale),
                            .5f + (point.y - area.height / 2 - zoom.y) / (area.imageHeight * zoom.scale))
                    }.fold(Offset.Zero) { total, point -> total + point } / pointers.size.coerceAtLeast(1).toFloat()
                    val focus = Offset(area.width / 2 + zoom.x + (photoFocus.x - .5f) * area.imageWidth * zoom.scale,
                        area.height / 2 + zoom.y + (photoFocus.y - .5f) * area.imageHeight * zoom.scale)
                    state.transform(event.calculateZoom(), event.calculatePan(), focus, area)
                    event.changes.forEach { if (it.positionChanged()) it.consume() }
                } else if (!transformed && fingers == 1) {
                    val change = event.changes.first { it.pressed }
                    dragging = dragging || (change.position - down.position).getDistance() > viewConfiguration.touchSlop
                    if (targeting != null) {
                        if (targetStarted) { targeting.move((down.position.y-change.position.y)*targetScale); targetPointer(change.position, null) }
                        change.consume()
                    } else if (maskSession != null && (maskSession.blocksDefaultPanOnDrag || !dragging)) {
                        maskSession.onMove(change.position - maskResultOrigin, dragging)
                        if (maskSession.blocksDefaultPanOnDrag) change.consume()
                    } else if (inspectionStarted) {
                        val pt = inspectionHit(change.position)
                        if (pt != null) {
                            inspectionMove(pt.x, pt.y)
                            inspectionPointer(change.position, pt)
                        }
                        change.consume()
                    } else if (dragging) {
                        maskSession?.cancelOnMultiTouchOrAbort(); maskSession = null
                        activeProbe = null; activePointProbe = null; probeDownPoint = null
                        cancelHold()
                        if (wipeHit) state.split = (initialSplit + (change.position.x - down.position.x) / image.width).coerceIn(0f, 1f)
                        else state.transform(1f, event.calculatePan(), change.previousPosition - origin, area)
                        change.consume()
                    }
                } else if (transformed) event.changes.forEach { it.consume() }
                if (fingers == 0 && targetStarted) {
                    event.changes.firstOrNull { it.id == down.id }?.let { targeting?.move((down.position.y-it.position.y)*targetScale) }
                    targeting?.end(); targetEnded = true
                }
                if (fingers == 0 && maskSession != null && !transformed) {
                    val releasePos = event.changes.firstOrNull { it.id == down.id }?.position ?: down.position
                    // 系统收回的触摸（手掌、系统手势、界面重建）补发的抬起已标成用过，不能当成一个点或一个框。
                    if (maskSession is ObjectSelectGestureSession && event.changes.any { it.isConsumed }) maskSession.cancelOnMultiTouchOrAbort()
                    else maskSession.onUp(releasePos - maskResultOrigin, dragging)
                    maskSession = null
                }
                if (fingers == 0 && (activeProbe != null || activePointProbe != null) && !transformed && !dragging) {
                    val sampled = probeDownPoint
                    if (activeProbe != null) {
                        if (sampled != null) activeProbe.sample(sampled.x, sampled.y, area.displayedLongEdge(state.view.project(area).scale))
                        else activeProbe.reject()
                    } else if (activePointProbe != null) {
                        if (sampled != null) activePointProbe.sample(sampled.x, sampled.y)
                        else activePointProbe.reject()
                    }
                    activeProbe = null
                    activePointProbe = null
                }
            } while (event.changes.any { it.pressed })
        } finally {
            if (targetStarted && !targetEnded) targeting?.cancel()
            maskSession?.cancelOnMultiTouchOrAbort()
            targetPointer(null, null); inspectionPointer(null, null); cancelHold()
        }
    }
}
