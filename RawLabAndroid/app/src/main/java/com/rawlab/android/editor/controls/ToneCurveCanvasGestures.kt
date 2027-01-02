package com.rawlab.android.editor.controls

import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.size
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.isAltPressed
import androidx.compose.ui.input.key.isShiftPressed
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onKeyEvent
import androidx.compose.ui.input.key.onPreviewKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.PointerEventType
import androidx.compose.ui.input.pointer.PointerType
import androidx.compose.ui.input.pointer.isAltPressed
import androidx.compose.ui.input.pointer.isSecondaryPressed
import androidx.compose.ui.input.pointer.isShiftPressed
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.CustomAccessibilityAction
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.customActions
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.progressBarRangeInfo
import androidx.compose.ui.semantics.setProgress
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.unit.DpOffset
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.settings.ToneCurveCoordinates
import com.rawlab.android.settings.ToneCurveInputSession
import com.rawlab.android.settings.ToneCurveParametricBand
import com.rawlab.android.settings.ToneCurveParametricSession
import com.rawlab.android.settings.ToneCurveParametricSplit
import com.rawlab.android.settings.ToneCurveSettings
import kotlin.math.abs
import kotlin.math.roundToInt

internal data class CurveContextMenuState(
    val offsetPx: Offset,
    val hitInteriorPointIndex: Int? = null,
)

internal fun Modifier.toneCurveKeyboardInput(
    interactive: Boolean,
    isParametricView: Boolean,
    keyFineHeld: () -> Boolean,
    onKeyFineChange: (Boolean) -> Unit,
    pointSession: ToneCurveInputSession,
    parametricSession: ToneCurveParametricSession,
): Modifier = this
    .onPreviewKeyEvent { event ->
        val fineNow = event.isAltPressed || event.isShiftPressed
        if (keyFineHeld() != fineNow) {
            onKeyFineChange(fineNow)
            pointSession.setFine(fineNow)
            parametricSession.setFine(fineNow)
        }
        false
    }
    .onKeyEvent { event ->
        if (!interactive || event.type != KeyEventType.KeyDown) return@onKeyEvent false
        if (event.key == Key.Escape) {
            if (pointSession.isActive) { pointSession.cancel(); return@onKeyEvent true }
            if (parametricSession.isActive) { parametricSession.cancel(); return@onKeyEvent true }
            return@onKeyEvent false
        }
        val coarse = event.isShiftPressed
        if (isParametricView) {
            when (event.key) {
                Key.DirectionLeft -> parametricSession.key(-1.0, coarse = coarse)
                Key.DirectionRight -> parametricSession.key(1.0, coarse = coarse)
                else -> false
            }
        } else {
            when (event.key) {
                Key.DirectionLeft -> pointSession.key(horizontal = -1.0, coarse = coarse)
                Key.DirectionRight -> pointSession.key(horizontal = 1.0, coarse = coarse)
                Key.DirectionUp -> pointSession.key(vertical = 1.0, coarse = coarse)
                Key.DirectionDown -> pointSession.key(vertical = -1.0, coarse = coarse)
                Key.Delete, Key.Backspace -> pointSession.key(remove = true)
                else -> false
            }
        }
    }

internal fun Modifier.toneCurveHoverAndSecondaryClick(
    scopeKey: String,
    isParametricView: Boolean,
    interactive: Boolean,
    pointSession: ToneCurveInputSession,
    parametricSession: ToneCurveParametricSession,
    readSettings: () -> ToneCurveSettings,
    onSelectPoint: (Int?) -> Unit,
    onHoverXChange: (Double?) -> Unit,
    onActiveBandChange: (ToneCurveParametricBand?) -> Unit,
    onOpenMenu: (CurveContextMenuState) -> Unit,
): Modifier = this.pointerInput(scopeKey, isParametricView, interactive) {
    if (!interactive) return@pointerInput
    awaitPointerEventScope {
        while (true) {
            val event = awaitPointerEvent(PointerEventPass.Initial)
            val insetPx = TONE_CURVE_PLOT_INSET.toPx()
            val plotW = (size.width - insetPx * 2f).coerceAtLeast(1f)
            val plotH = (size.height - insetPx * 2f).coerceAtLeast(1f)
            fun norm(pos: Offset): Pair<Double, Double> =
                ((pos.x - insetPx) / plotW).toDouble() to (1.0 - (pos.y - insetPx) / plotH)

            if (event.type == PointerEventType.Press && event.buttons.isSecondaryPressed) {
                val change = event.changes.firstOrNull() ?: continue
                change.consume()
                pointSession.cancel()
                parametricSession.cancel()
                val (nx, ny) = norm(change.position)
                val hitR = TONE_CURVE_MOUSE_HIT_RADIUS.toPx()
                val tolX = (hitR / plotW).toDouble()
                val tolY = (hitR / plotH).toDouble()
                val hitInterior = if (!isParametricView) {
                    pointSession.hitPointIndex(nx, ny, tolX, tolY)?.let(onSelectPoint)
                    pointSession.hitInteriorPointIndex(nx, ny, tolX, tolY)
                } else null
                onOpenMenu(CurveContextMenuState(change.position, hitInterior))
            } else if (event.type == PointerEventType.Move && event.changes.none { it.pressed }) {
                val change = event.changes.firstOrNull() ?: continue
                if (!pointSession.isActive && !parametricSession.isActive) {
                    val (nx, ny) = norm(change.position)
                    val inPlot = nx in 0.0..1.0 && ny in 0.0..1.0
                    if (isParametricView) {
                        val hitR = TONE_CURVE_MOUSE_HIT_RADIUS.toPx()
                        if (parametricSession.hitSplit(nx, ny, (hitR / plotW).toDouble(), (hitR / plotH).toDouble()) != null) {
                            onHoverXChange(nx.coerceIn(0.0, 1.0)); onActiveBandChange(null)
                        } else if (inPlot) {
                            onHoverXChange(nx); onActiveBandChange(readSettings().parametric.bandAt(nx))
                        } else {
                            onHoverXChange(null); onActiveBandChange(null)
                        }
                    } else {
                        onHoverXChange(if (inPlot) nx else null)
                    }
                }
            } else if (event.type == PointerEventType.Exit && event.changes.none { it.pressed }) {
                if (!pointSession.isActive && !parametricSession.isActive) {
                    onHoverXChange(null)
                    if (isParametricView) onActiveBandChange(null)
                }
            }
        }
    }
}

internal fun Modifier.toneCurvePrimaryGesture(
    scopeKey: String,
    isParametricView: Boolean,
    interactive: Boolean,
    requester: FocusRequester,
    pointSession: ToneCurveInputSession,
    parametricSession: ToneCurveParametricSession,
    isFineActive: () -> Boolean,
    onSelectPoint: (Int?) -> Unit,
    onSelectSplit: (ToneCurveParametricSplit?) -> Unit,
    onHoverXChange: (Double?) -> Unit,
    onActiveBandChange: (ToneCurveParametricBand?) -> Unit,
    onOpenMenu: (CurveContextMenuState) -> Unit,
): Modifier = this.pointerInput(scopeKey, isParametricView, interactive) {
    if (!interactive) return@pointerInput
    awaitEachGesture {
        val down = awaitFirstDown(requireUnconsumed = true)
        // 按下立刻消费事件，使外层可滚动调整栏不会在曲线图拖动时跟着上下滚动。
        down.consume()
        val downTimeSec = down.uptimeMillis / 1000.0
        val downPos = down.position
        val isMouse = down.type == PointerType.Mouse
        val insetPx = TONE_CURVE_PLOT_INSET.toPx()
        val plotW = (size.width - insetPx * 2f).coerceAtLeast(1f)
        val plotH = (size.height - insetPx * 2f).coerceAtLeast(1f)
        val hitRadiusPx = (if (isMouse) TONE_CURVE_MOUSE_HIT_RADIUS else TONE_CURVE_TOUCH_HIT_RADIUS).toPx()
        val tolX = (hitRadiusPx / plotW).toDouble()
        val tolY = (hitRadiusPx / plotH).toDouble()
        fun norm(pos: Offset): Pair<Double, Double> =
            ((pos.x - insetPx) / plotW).toDouble() to (1.0 - (pos.y - insetPx) / plotH)

        val (originX, originY) = norm(downPos)
        val moveSlop = if (isMouse) 1f else viewConfiguration.touchSlop
        val initialFine = isFineActive()
        var firstMovePos: Offset? = null
        var firstMoveFine = initialFine

        val outcome = withTimeoutOrNull(viewConfiguration.longPressTimeoutMillis) {
            while (true) {
                val ev = awaitPointerEvent()
                val evFine = ev.keyboardModifiers.isAltPressed || ev.keyboardModifiers.isShiftPressed || isFineActive()
                val ch = ev.changes.firstOrNull { it.id == down.id } ?: return@withTimeoutOrNull "cancelled"
                if (ch.isConsumed) return@withTimeoutOrNull "cancelled"
                if (!ch.pressed) { ch.consume(); firstMoveFine = evFine; return@withTimeoutOrNull "tap" }
                val dist = (ch.position - downPos).getDistance()
                ch.consume()
                if (dist > moveSlop) { firstMovePos = ch.position; firstMoveFine = evFine; return@withTimeoutOrNull "drag" }
            }
        }

        when (outcome) {
            null -> {
                val hitInterior = if (!isParametricView) {
                    pointSession.hitPointIndex(originX, originY, tolX, tolY)?.let(onSelectPoint)
                    pointSession.hitInteriorPointIndex(originX, originY, tolX, tolY)
                } else null
                onOpenMenu(CurveContextMenuState(downPos, hitInterior))
                while (true) {
                    val ev = awaitPointerEvent()
                    ev.changes.forEach { it.consume() }
                    if (ev.changes.none { it.pressed }) break
                }
            }
            "tap" -> {
                requester.requestFocus()
                if (isParametricView) {
                    if (parametricSession.hitSplit(originX, originY, tolX, tolY) != null) {
                        if (parametricSession.begin(originX, originY, tolX, tolY, fine = firstMoveFine, timestampSeconds = downTimeSec)) {
                            parametricSession.end()
                        }
                    } else onSelectSplit(null)
                } else if (pointSession.begin(originX, originY, tolX, tolY, fine = firstMoveFine, timestampSeconds = downTimeSec)) {
                    pointSession.end()
                }
                if (!isMouse) { onHoverXChange(null); if (isParametricView) onActiveBandChange(null) }
            }
            "drag" -> {
                requester.requestFocus()
                val began = if (isParametricView) {
                    parametricSession.begin(originX, originY, tolX, tolY, fine = initialFine, timestampSeconds = downTimeSec)
                } else {
                    pointSession.begin(originX, originY, tolX, tolY, fine = initialFine, timestampSeconds = downTimeSec)
                }
                if (began) {
                    var releasedCleanly = false
                    try {
                        firstMovePos?.let { pos ->
                            val (mx, my) = norm(pos)
                            onHoverXChange(mx.coerceIn(0.0, 1.0))
                            if (isParametricView) parametricSession.move(mx, my, fine = firstMoveFine)
                            else pointSession.move(mx, my, fine = firstMoveFine)
                        }
                        while (true) {
                            val ev = awaitPointerEvent()
                            val evFine = ev.keyboardModifiers.isAltPressed || ev.keyboardModifiers.isShiftPressed || isFineActive()
                            val ch = ev.changes.firstOrNull { it.id == down.id } ?: break
                            if (ch.isConsumed) break
                            val (cx, cy) = norm(ch.position)
                            if (!ch.pressed) {
                                if (isParametricView) parametricSession.move(cx, cy, fine = evFine)
                                else pointSession.move(cx, cy, fine = evFine)
                                releasedCleanly = true; ch.consume(); break
                            }
                            onHoverXChange(cx.coerceIn(0.0, 1.0))
                            if (isParametricView) parametricSession.move(cx, cy, fine = evFine)
                            else pointSession.move(cx, cy, fine = evFine)
                            ch.consume()
                        }
                    } finally {
                        if (releasedCleanly) {
                            if (isParametricView) parametricSession.end() else pointSession.end()
                        } else {
                            if (isParametricView) parametricSession.cancel() else pointSession.cancel()
                        }
                        if (!isMouse) { onHoverXChange(null); if (isParametricView) onActiveBandChange(null) }
                    }
                }
            }
            else -> { pointSession.cancel(); parametricSession.cancel() }
        }
    }
}

@Composable
internal fun ToneCurveSplitAccessibilityNodes(
    canvasSize: IntSize,
    value: ToneCurveSettings,
    enabled: Boolean,
    onSelectSplit: (ToneCurveParametricSplit?) -> Unit,
    onCommitSplit: (ToneCurveSettings) -> Unit,
) {
    if (canvasSize.width <= 0 || canvasSize.height <= 0) return
    val density = LocalDensity.current
    val insetPx = with(density) { TONE_CURVE_PLOT_INSET.toPx() }
    val plotW = (canvasSize.width - insetPx * 2f).coerceAtLeast(1f)
    val nodeSizePx = with(density) { 48.dp.roundToPx() }
    val resetValueLabel = stringResource(R.string.reset_value)

    ToneCurveParametricSplit.entries.forEach { split ->
        val splitVal = value.parametric.valueFor(split)
        val range = value.parametric.allowedRange(split)
        val pctText = ToneCurveCoordinates.formatParametricSplitPercent(splitVal)
        val splitTitle = stringResource(
            when (split) {
                ToneCurveParametricSplit.SHADOW -> R.string.curve_split_shadow
                ToneCurveParametricSplit.MIDTONE -> R.string.curve_split_midtone
                ToneCurveParametricSplit.HIGHLIGHT -> R.string.curve_split_highlight
            },
        )
        val centerX = (insetPx + splitVal.toFloat() * plotW).roundToInt()
        val offsetX = (centerX - nodeSizePx / 2).coerceIn(0, (canvasSize.width - nodeSizePx).coerceAtLeast(0))
        val offsetY = (canvasSize.height - nodeSizePx).coerceAtLeast(0)
        val canResetSplit = enabled && abs(splitVal - split.defaultValue) > 1e-6

        Box(
            Modifier
                .offset { IntOffset(offsetX, offsetY) }
                .size(48.dp)
                .testTag("curve-split-${split.name.lowercase()}")
                .clearAndSetSemantics {
                    contentDescription = splitTitle
                    stateDescription = pctText
                    progressBarRangeInfo = ProgressBarRangeInfo(splitVal.toFloat(), range.start.toFloat()..range.endInclusive.toFloat())
                    if (enabled) {
                        setProgress { next ->
                            if (!next.isFinite()) false else {
                                val nextParam = value.parametric.settingSplit(split, next.toDouble())
                                onSelectSplit(split)
                                if (nextParam != value.parametric) {
                                    onCommitSplit(ToneCurveSettings(value.mode, value.points, value.channels, value.applyToLuminosity, nextParam))
                                }
                                true
                            }
                        }
                        if (canResetSplit) {
                            customActions = listOf(
                                CustomAccessibilityAction(resetValueLabel) {
                                    val resetParam = value.parametric.resettingSplit(split)
                                    onSelectSplit(split)
                                    if (resetParam != value.parametric) {
                                        onCommitSplit(ToneCurveSettings(value.mode, value.points, value.channels, value.applyToLuminosity, resetParam))
                                    }
                                    true
                                },
                            )
                        }
                    } else disabled()
                },
        )
    }
}

@Composable
internal fun ToneCurveContextMenu(
    menuState: CurveContextMenuState?,
    isParametricView: Boolean,
    enabled: Boolean,
    pointSession: ToneCurveInputSession,
    requester: FocusRequester,
    pointMenuActions: ToneCurvePointMenuActions,
    parametricMenuActions: ToneCurveParametricMenuActions,
    onDismiss: () -> Unit,
) {
    val density = LocalDensity.current
    DropdownMenu(
        expanded = menuState != null,
        onDismissRequest = onDismiss,
        offset = if (menuState != null) with(density) { DpOffset(menuState.offsetPx.x.toDp(), menuState.offsetPx.y.toDp()) } else DpOffset.Zero,
    ) {
        if (!isParametricView) {
            val delIdx = menuState?.hitInteriorPointIndex
            DropdownMenuItem(
                text = { Text(stringResource(R.string.curve_remove_point)) },
                enabled = enabled && delIdx != null,
                onClick = { onDismiss(); if (delIdx != null) { pointSession.removePoint(delIdx); requester.requestFocus() } },
                modifier = Modifier.testTag("curve-menu-delete-point"),
            )
            if (pointMenuActions.onResetChannel != null) {
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.curve_reset_channel)) },
                    enabled = enabled && pointMenuActions.canResetChannel(),
                    onClick = { onDismiss(); pointMenuActions.onResetChannel.invoke() },
                    modifier = Modifier.testTag("curve-menu-reset-channel"),
                )
            }
            if (pointMenuActions.onResetAll != null) {
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.curve_reset_all)) },
                    enabled = enabled && pointMenuActions.canResetAll(),
                    onClick = { onDismiss(); pointMenuActions.onResetAll.invoke() },
                    modifier = Modifier.testTag("curve-menu-reset-all"),
                )
            }
        } else {
            if (parametricMenuActions.onResetBands != null) {
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.curve_reset_bands)) },
                    enabled = enabled && parametricMenuActions.canResetBands(),
                    onClick = { onDismiss(); parametricMenuActions.onResetBands.invoke() },
                    modifier = Modifier.testTag("curve-menu-reset-bands"),
                )
            }
            if (parametricMenuActions.onResetSplits != null) {
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.curve_reset_splits)) },
                    enabled = enabled && parametricMenuActions.canResetSplits(),
                    onClick = { onDismiss(); parametricMenuActions.onResetSplits.invoke() },
                    modifier = Modifier.testTag("curve-menu-reset-splits"),
                )
            }
            if (parametricMenuActions.onResetAll != null) {
                DropdownMenuItem(
                    text = { Text(stringResource(R.string.curve_reset_parametric_all)) },
                    enabled = enabled && parametricMenuActions.canResetAll(),
                    onClick = { onDismiss(); parametricMenuActions.onResetAll.invoke() },
                    modifier = Modifier.testTag("curve-menu-reset-parametric-all"),
                )
            }
        }
    }
}
