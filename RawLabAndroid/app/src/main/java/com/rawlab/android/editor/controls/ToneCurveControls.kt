package com.rawlab.android.editor.controls

import android.os.SystemClock
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.focusable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberUpdatedState
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Paint
import androidx.compose.ui.layout.onSizeChanged
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLifecycleOwner
import androidx.compose.ui.platform.LocalWindowInfo
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.CustomAccessibilityAction
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.customActions
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleEventObserver
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentFieldSpec
import com.rawlab.android.editor.EditorState
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HslTargetAvailability
import com.rawlab.android.settings.ToneCurveChannel
import com.rawlab.android.settings.ToneCurveCoordinates
import com.rawlab.android.settings.ToneCurveInputConfiguration
import com.rawlab.android.settings.ToneCurveInputSession
import com.rawlab.android.settings.ToneCurveMode
import com.rawlab.android.settings.ToneCurveParametric
import com.rawlab.android.settings.ToneCurveParametricBand
import com.rawlab.android.settings.ToneCurveParametricInputConfiguration
import com.rawlab.android.settings.ToneCurveParametricSession
import com.rawlab.android.settings.ToneCurveParametricSplit
import com.rawlab.android.settings.ToneCurvePointPreset
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.ToneCurveShape
import com.rawlab.android.settings.ToneCurveTab
import com.rawlab.android.settings.editingCurve
import com.rawlab.android.settings.editingCurveStrength
import com.rawlab.android.settings.withEditingCurve
import com.rawlab.android.settings.withEditingCurveStrength
import kotlin.math.abs
import kotlin.math.floor

/** 计算正方形曲线画布边长：侧栏/独立宽容器最宽 340 dp；竖屏底栏限制在可用视口预算内，保证整图可见且照片至少占屏高四成。 */
internal fun resolveToneCurveGraphSideDp(
    availableWidthDp: Float,
    sideDock: Boolean,
    maxViewportHeightDp: Float,
    usesExposureStops: Boolean,
): Float {
    val maxByWidth = (availableWidthDp - 24f).coerceAtLeast(160f).coerceAtMost(340f)
    if (sideDock || maxViewportHeightDp <= 0f || !maxViewportHeightDp.isFinite()) return maxByWidth
    val nonGraphChrome = if (usesExposureStops) 82f else 58f
    val maxByHeight = floor((maxViewportHeightDp - nonGraphChrome).toDouble()).toFloat().coerceAtLeast(168f)
    return minOf(maxByWidth, maxByHeight)
}

/** 记住当前照片最近一次有效直方图，使交互拖动期间衬底稳定不闪烁且不重复计算。 */
@Composable
internal fun rememberLatchedEditorHistogram(state: EditorState): RgbHistogram? {
    val identity = state.photo?.identity
    val resultHist = state.preview?.resultHistogram
    val neutralHist = state.preview?.neutralHistogram
    var latched by remember(identity) { mutableStateOf(resultHist ?: neutralHist) }
    LaunchedEffect(identity, resultHist, neutralHist) {
        if (resultHist != null) latched = resultHist
        else if (latched == null) latched = neutralHist
    }
    return latched
}

/** 竖屏打开曲线工具时限制底栏最大高度，确保照片区域在矮屏上也至少占屏幕高度四成。 */
@Composable
internal fun Modifier.toneCurvePortraitDockCap(
    sideDock: Boolean,
    toolOpen: Boolean,
    quickPresetsVisible: Boolean,
    tool: Int,
): Modifier {
    if (sideDock || !toolOpen || quickPresetsVisible || tool != 6) return this
    val screenHeightDp = LocalConfiguration.current.screenHeightDp.toFloat()
    val maxDockDp = (screenHeightDp * 0.60f - 53f).coerceAtLeast(220f)
    return this.heightIn(max = maxDockDp.dp)
}

@Composable
internal fun ToneCurveDockSection(
    state: EditorState,
    edits: EditSettings,
    parameterEnabled: Boolean,
    sideDock: Boolean,
    expanded: Boolean,
    hslTarget: HslTargetActions,
    histogram: RgbHistogram?,
    editParameter: (EditSettings, Boolean) -> Unit,
) {
    val screenHeightDp = LocalConfiguration.current.screenHeightDp.toFloat()
    val fontScale = LocalDensity.current.fontScale
    val viewportBudgetDp = if (sideDock) {
        0f
    } else {
        val maxPortraitDock = (screenHeightDp * 0.60f - 53f).coerceAtLeast(220f)
        val regularDock = editorDockLayout((screenHeightDp - 53f).coerceAtLeast(0f), fontScale, false, expanded).height
        (minOf(regularDock, maxPortraitDock) - 49f).coerceAtLeast(168f)
    }
    ToneCurveControls(
        settings = edits.editingCurve,
        legacy = edits.editingCurveStrength,
        enabled = parameterEnabled,
        onAtomicEdit = { nextCurve, nextLegacy, dragging ->
            editParameter(edits.withEditingCurve(nextCurve).withEditingCurveStrength(nextLegacy), dragging)
        },
        usesExposureStops = edits.isHDREditing,
        hslTarget = hslTarget,
        histogram = histogram,
        sideDock = sideDock,
        maxViewportHeightDp = viewportBudgetDp,
    )
}

@Composable
internal fun ToneCurveControls(
    settings: ToneCurveSettings,
    legacy: Float,
    enabled: Boolean,
    onAtomicEdit: (ToneCurveSettings, Float, Boolean) -> Unit,
    usesExposureStops: Boolean = false,
    hslTarget: HslTargetActions = HslTargetActions(),
    histogram: RgbHistogram? = null,
    sideDock: Boolean = false,
    maxViewportHeightDp: Float = 0f,
    initialTabOverride: ToneCurveTab? = null,
    initialSelectedPointOverride: Int? = null,
    initialActiveBandOverride: ToneCurveParametricBand? = null,
) {
    val scopeKey = LocalAdjustmentSession.current?.toString().orEmpty()
    val fine = LocalAdjustmentFine.current
    val cancel = LocalAdjustmentCancellation.current
    val legacyPercent = legacy.toDouble() * 100.0
    val pointCurveModified = !settings.shape(ToneCurveChannel.RGB).isIdentity ||
        (settings.mode == ToneCurveMode.LEGACY && abs(legacyPercent) > 1e-6)
    val parametricModified = !settings.parametric.isDefault
    val anyCurveModified = pointCurveModified || parametricModified || !settings.channels.isDefault || settings.applyToLuminosity

    var activeTabName by rememberSaveable(scopeKey) {
        mutableStateOf((initialTabOverride ?: ToneCurveTab.preferredInitialTab(settings, legacyPercent)).name)
    }
    val activeTab = ToneCurveTab.entries.firstOrNull { it.name == activeTabName } ?: ToneCurveTab.RGB
    var selectedPointIndex by rememberSaveable(scopeKey, activeTabName) { mutableIntStateOf(initialSelectedPointOverride ?: -1) }
    var selectedSplitName by rememberSaveable(scopeKey) { mutableStateOf("") }
    val selectedSplit = ToneCurveParametricSplit.entries.firstOrNull { it.name == selectedSplitName }
    var hoverX by remember(scopeKey, activeTabName) { mutableStateOf<Double?>(null) }
    var activeBand by remember(scopeKey, activeTabName) { mutableStateOf(initialActiveBandOverride) }

    val liveRoot by rememberUpdatedState(settings)
    val liveLegacy by rememberUpdatedState(legacy)
    val liveEdit by rememberUpdatedState(onAtomicEdit)
    val liveHslTarget by rememberUpdatedState(hslTarget)

    LaunchedEffect(scopeKey, activeTab) {
        val target = liveHslTarget
        if (target.state.curveChannel != activeTab.channel) target.curveChannel(activeTab.channel)
        if (target.state.curveParametric != activeTab.isParametric) target.curveParametric(activeTab.isParametric)
    }

    val activeShape = settings.shape(activeTab.channel)
    var lastObservedShape by remember(scopeKey, activeTabName) { mutableStateOf(activeShape) }
    LaunchedEffect(activeShape) {
        val editingPts = if (activeShape.mode == ToneCurveMode.CUSTOM) activeShape.points else ToneCurveShape.identity.points
        if ((activeShape.mode == ToneCurveMode.LEGACY || (activeShape.points.size <= 2 && activeShape.isIdentity)) && activeShape != lastObservedShape) {
            if (activeShape.isIdentity) selectedPointIndex = -1
        } else if (selectedPointIndex >= editingPts.size) {
            selectedPointIndex = -1
        }
        lastObservedShape = activeShape
    }

    val targetEnabled = hslTarget.state.enabled && hslTarget.state.curveMode
    val displayedSelectedPoint = selectedPointIndex.takeIf { it >= 0 }
        ?: hslTarget.state.curveSelectedPoint.takeIf { targetEnabled && !activeTab.isParametric }
    val displayedActiveBand = activeBand
        ?: hslTarget.state.curveParametricBand.takeIf { targetEnabled && activeTab.isParametric }

    val channelCurveView = remember(settings, activeTab) {
        val s = settings.shape(activeTab.channel)
        ToneCurveSettings(s.mode, s.points, settings.channels, settings.applyToLuminosity, settings.parametric)
    }

    fun normalizeShape(owner: ToneCurveChannel, incoming: ToneCurveShape, nextLegacy: Float): ToneCurveShape =
        if (incoming.mode == ToneCurveMode.CUSTOM && incoming.points.size == 2 && incoming.isIdentity &&
            (owner != ToneCurveChannel.RGB || abs(nextLegacy) <= 1e-6f)
        ) ToneCurveShape() else incoming

    fun commitChannelView(owner: ToneCurveChannel, nextView: ToneCurveSettings, clearLegacy: Boolean, dragging: Boolean) {
        if (owner != activeTab.channel) return
        val nextLegacy = if (clearLegacy && owner == ToneCurveChannel.RGB) 0f else liveLegacy
        val replaced = liveRoot.replacing(owner, normalizeShape(owner, nextView.master, nextLegacy))
        val nextParam = if (activeTab.isParametric || owner == ToneCurveChannel.RGB) nextView.parametric else liveRoot.parametric
        liveEdit(ToneCurveSettings(replaced.mode, replaced.points, replaced.channels, nextView.applyToLuminosity, nextParam), nextLegacy, dragging)
    }

    fun isTabModified(tab: ToneCurveTab): Boolean = ToneCurveTab.isTabModified(tab, settings, legacyPercent)

    fun resetActiveTab() {
        if (!enabled || !isTabModified(activeTab)) return
        liveHslTarget.cancel()
        when (activeTab) {
            ToneCurveTab.PARAMETRIC -> {
                selectedSplitName = ""; activeBand = null
                liveEdit(ToneCurveSettings(liveRoot.mode, liveRoot.points, liveRoot.channels, liveRoot.applyToLuminosity, ToneCurveParametric()), liveLegacy, false)
            }
            ToneCurveTab.RGB -> {
                selectedPointIndex = -1
                liveEdit(liveRoot.replacing(ToneCurveChannel.RGB, ToneCurveShape()), 0f, false)
            }
            ToneCurveTab.RED, ToneCurveTab.GREEN, ToneCurveTab.BLUE -> {
                selectedPointIndex = -1
                liveEdit(liveRoot.replacing(activeTab.channel, ToneCurveShape()), liveLegacy, false)
            }
        }
    }

    fun resetAllCurves() {
        if (!enabled || !anyCurveModified) return
        liveHslTarget.cancel(); selectedPointIndex = -1; selectedSplitName = ""; activeBand = null
        liveEdit(ToneCurveSettings(), 0f, false)
    }

    val targetStatusMessage: String? = if (!targetEnabled) null else when {
        hslTarget.state.waiting -> stringResource(R.string.hsl_target_waiting)
        hslTarget.state.notice == HslTargetAvailability.OUTSIDE -> stringResource(R.string.hsl_target_outside)
        hslTarget.state.notice == HslTargetAvailability.STALE -> stringResource(R.string.hsl_target_stale)
        hslTarget.state.notice == HslTargetAvailability.NONFINITE -> stringResource(R.string.hsl_target_unavailable)
        hslTarget.state.notice == HslTargetAvailability.FAILED -> stringResource(R.string.hsl_target_failed)
        else -> null
    }

    BoxWithConstraints(Modifier.fillMaxWidth().testTag("tone-curve-panel")) {
        val contentColumnWidth = (maxWidth.value - 24f).coerceAtLeast(160f).coerceAtMost(340f).dp
        val graphSide = resolveToneCurveGraphSideDp(maxWidth.value, sideDock, maxViewportHeightDp, usesExposureStops).dp
        val canvasScope = "$scopeKey.${activeTab.name}"
        val effectiveLegacyForCanvas = if (activeTab == ToneCurveTab.RGB || activeTab.isParametric) legacyPercent else 0.0
        val owner = activeTab.channel

        Column(Modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(6.dp)) {
            ToneCurveHeaderBar(
                activeTab = activeTab,
                onSelectTab = { next ->
                    if (next != activeTab) {
                        liveHslTarget.cancel(); activeTabName = next.name
                        selectedPointIndex = -1; selectedSplitName = ""; hoverX = null; activeBand = null
                        liveHslTarget.curveChannel(next.channel); liveHslTarget.curveParametric(next.isParametric)
                    }
                },
                isTabModified = ::isTabModified,
                anyCurveModified = anyCurveModified,
                targetEnabled = targetEnabled,
                onToggleTarget = {
                    liveHslTarget.cancel(); liveHslTarget.curveChannel(activeTab.channel)
                    liveHslTarget.curveParametric(activeTab.isParametric); liveHslTarget.enabled(!liveHslTarget.state.enabled)
                },
                onResetActiveTab = ::resetActiveTab,
                onResetAllCurves = ::resetAllCurves,
                enabled = enabled,
            )

            if (targetStatusMessage != null) {
                Text(targetStatusMessage, style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.width(contentColumnWidth).testTag("curve-target-status"))
            }

            CurveCanvas(
                value = channelCurveView,
                selectedPoint = displayedSelectedPoint,
                onSelectPoint = { selectedPointIndex = it ?: -1 },
                scopeKey = canvasScope,
                enabled = enabled,
                modifier = Modifier.size(graphSide),
                channel = owner,
                showSplitMarkers = activeTab.isParametric,
                allowsPointEditing = !activeTab.isParametric,
                allowsParametricEditing = activeTab.isParametric,
                fine = fine,
                usesExposureStops = usesExposureStops,
                legacyPercent = effectiveLegacyForCanvas,
                histogram = histogram,
                selectedSplit = selectedSplit,
                onSelectSplit = { selectedSplitName = it?.name.orEmpty() },
                hoverX = hoverX,
                onHoverXChange = { hoverX = it },
                activeParametricBand = displayedActiveBand,
                onActiveParametricBandChange = { activeBand = it },
                pointMenuActions = ToneCurvePointMenuActions({ isTabModified(activeTab) }, ::resetActiveTab, { anyCurveModified }, ::resetAllCurves),
                parametricMenuActions = ToneCurveParametricMenuActions(
                    canResetBands = { !settings.parametric.isIdentity },
                    onResetBands = {
                        if (enabled && !liveRoot.parametric.isIdentity) {
                            liveHslTarget.cancel()
                            liveEdit(ToneCurveSettings(liveRoot.mode, liveRoot.points, liveRoot.channels, liveRoot.applyToLuminosity, liveRoot.parametric.resettingBands()), liveLegacy, false)
                        }
                    },
                    canResetSplits = { !settings.parametric.areSplitsDefault },
                    onResetSplits = {
                        if (enabled && !liveRoot.parametric.areSplitsDefault) {
                            liveHslTarget.cancel(); selectedSplitName = ""
                            liveEdit(ToneCurveSettings(liveRoot.mode, liveRoot.points, liveRoot.channels, liveRoot.applyToLuminosity, liveRoot.parametric.resettingSplits()), liveLegacy, false)
                        }
                    },
                    canResetAll = { !settings.parametric.isDefault },
                    onResetAll = {
                        if (enabled && !liveRoot.parametric.isDefault) {
                            liveHslTarget.cancel(); selectedSplitName = ""; activeBand = null
                            liveEdit(ToneCurveSettings(liveRoot.mode, liveRoot.points, liveRoot.channels, liveRoot.applyToLuminosity, ToneCurveParametric()), liveLegacy, false)
                        }
                    },
                ),
                onCommitPointEdit = { next, clearLeg, dragging -> commitChannelView(owner, next, clearLeg, dragging) },
                onCancelEdit = { restoreView, restoreLegacyPct ->
                    cancel {
                        if (owner == activeTab.channel) {
                            val restoredLeg = if (owner == ToneCurveChannel.RGB) (restoreLegacyPct / 100.0).toFloat() else liveLegacy
                            val replaced = liveRoot.replacing(owner, normalizeShape(owner, restoreView.master, restoredLeg))
                            val param = if (activeTab.isParametric || owner == ToneCurveChannel.RGB) restoreView.parametric else liveRoot.parametric
                            liveEdit(ToneCurveSettings(replaced.mode, replaced.points, replaced.channels, restoreView.applyToLuminosity, param), restoredLeg, false)
                        }
                    }
                },
            )

            if (usesExposureStops) ToneCurveHdrExposureAxis(Modifier.width(graphSide))

            if (activeTab.isParametric) {
                ToneCurveParametricReadoutRow(settings.parametric, displayedActiveBand, selectedSplit, Modifier.width(contentColumnWidth))
                ToneCurveParametricSliders(settings.parametric, enabled) { nextParam, dragging ->
                    liveEdit(ToneCurveSettings(liveRoot.mode, liveRoot.points, liveRoot.channels, liveRoot.applyToLuminosity, nextParam), liveLegacy, dragging)
                }
            } else {
                val coordinateSamples = remember(channelCurveView, activeTab, legacyPercent, usesExposureStops) {
                    sampleCurveSafe(channelCurveView, ToneCurveChannel.RGB, false, if (activeTab == ToneCurveTab.RGB) legacyPercent else 0.0, usesExposureStops, 257)
                }
                ToneCurveCoordinateBar(
                    shape = activeShape,
                    selectedPoint = displayedSelectedPoint,
                    hoverX = hoverX,
                    sampledCurve = coordinateSamples,
                    enabled = enabled,
                    usesExposureStops = usesExposureStops,
                    hasActiveLegacySCurve = activeTab == ToneCurveTab.RGB && settings.mode == ToneCurveMode.LEGACY && abs(legacyPercent) > 1e-6,
                    scopeKey = canvasScope,
                    onUpdateShape = { updated -> liveEdit(liveRoot.replacing(owner, normalizeShape(owner, updated, liveLegacy)), liveLegacy, false) },
                    modifier = Modifier.width(contentColumnWidth),
                )
                if (activeTab == ToneCurveTab.RGB) {
                    ToneCurveRgbExtras(
                        shape = activeShape,
                        legacyPercent = legacyPercent,
                        applyToLuminosity = settings.applyToLuminosity,
                        usesExposureStops = usesExposureStops,
                        enabled = enabled,
                        onSelectPreset = { preset ->
                            val targetShape = preset.shape
                            if (enabled && targetShape != null && (liveRoot.shape(ToneCurveChannel.RGB) != targetShape || abs(liveLegacy) > 1e-6f)) {
                                liveHslTarget.cancel(); selectedPointIndex = -1
                                liveEdit(liveRoot.replacing(ToneCurveChannel.RGB, targetShape), 0f, false)
                            }
                        },
                        onToggleLuminosity = { checked ->
                            liveHslTarget.cancel()
                            liveEdit(ToneCurveSettings(liveRoot.mode, liveRoot.points, liveRoot.channels, checked, liveRoot.parametric), liveLegacy, false)
                        },
                        modifier = Modifier.width(contentColumnWidth),
                    )
                }
            }
        }
    }
}

/** 全局曲线与局部蒙版曲线共用的 1:1 正方形曲线画布。 */
@Composable
internal fun CurveCanvas(
    value: ToneCurveSettings,
    selectedPoint: Int?,
    onSelectPoint: (Int?) -> Unit,
    scopeKey: String,
    enabled: Boolean,
    modifier: Modifier = Modifier,
    channel: ToneCurveChannel = ToneCurveChannel.RGB,
    showSplitMarkers: Boolean = false,
    allowsPointEditing: Boolean = true,
    allowsParametricEditing: Boolean = false,
    fine: Boolean = false,
    usesExposureStops: Boolean = false,
    legacyPercent: Double = 0.0,
    histogram: RgbHistogram? = null,
    selectedSplit: ToneCurveParametricSplit? = null,
    onSelectSplit: (ToneCurveParametricSplit?) -> Unit = {},
    hoverX: Double? = null,
    onHoverXChange: (Double?) -> Unit = {},
    activeParametricBand: ToneCurveParametricBand? = null,
    onActiveParametricBandChange: (ToneCurveParametricBand?) -> Unit = {},
    pointMenuActions: ToneCurvePointMenuActions = ToneCurvePointMenuActions(),
    parametricMenuActions: ToneCurveParametricMenuActions = ToneCurveParametricMenuActions(),
    onCommitPointEdit: (nextCurve: ToneCurveSettings, clearLegacy: Boolean, dragging: Boolean) -> Unit,
    onCancelEdit: (restoreCurve: ToneCurveSettings, restoreLegacy: Double) -> Unit,
) {
    val focus = LocalAdjustmentFocus.current
    val windowFocused = LocalWindowInfo.current.isWindowFocused
    val lifecycleOwner = LocalLifecycleOwner.current
    val requester = remember { FocusRequester() }
    var canvasSize by remember { mutableStateOf(IntSize.Zero) }
    var keyFineHeld by remember { mutableStateOf(false) }
    var menuState by remember { mutableStateOf<CurveContextMenuState?>(null) }

    val isParametricView = showSplitMarkers && channel == ToneCurveChannel.RGB
    val effectiveLegacyPercent = if (channel == ToneCurveChannel.RGB) legacyPercent else 0.0
    val hasActiveLegacy = value.mode == ToneCurveMode.LEGACY && abs(effectiveLegacyPercent) > 1e-6
    val liveValue by rememberUpdatedState(value)
    val liveLegacyPercent by rememberUpdatedState(effectiveLegacyPercent)
    val liveSelectedPoint by rememberUpdatedState(if (hasActiveLegacy) null else selectedPoint)
    val liveSelectedSplit by rememberUpdatedState(selectedSplit)
    val liveEnabled by rememberUpdatedState(enabled)
    val liveFine by rememberUpdatedState(fine)
    val liveIsHdr by rememberUpdatedState(usesExposureStops)
    val liveCommit by rememberUpdatedState(onCommitPointEdit)
    val liveCancel by rememberUpdatedState(onCancelEdit)
    val liveSelectPoint by rememberUpdatedState(onSelectPoint)
    val liveSelectSplit by rememberUpdatedState(onSelectSplit)
    val liveHoverXChange by rememberUpdatedState(onHoverXChange)
    val liveActiveBandChange by rememberUpdatedState(onActiveParametricBandChange)

    var dragStartCurve by remember { mutableStateOf(value) }
    var dragStartLegacy by remember { mutableStateOf(effectiveLegacyPercent) }
    var pendingClearLegacy by remember { mutableStateOf(false) }
    var latestDraggedCurve by remember { mutableStateOf(value) }

    val pointSession = remember { ToneCurveInputSession(nowSeconds = { SystemClock.uptimeMillis() / 1000.0 }) }
    val parametricSession = remember { ToneCurveParametricSession(nowSeconds = { SystemClock.uptimeMillis() / 1000.0 }) }

    pointSession.configure(
        ToneCurveInputConfiguration(
            read = { liveValue }, selected = liveSelectedPoint, scope = scopeKey, fine = liveFine || keyFineHeld,
            enabled = liveEnabled && allowsPointEditing && !isParametricView, isHdr = liveIsHdr,
            readLegacyPercent = { liveLegacyPercent }, clearLegacy = { pendingClearLegacy = true },
            evaluateY = { curve, x -> sampleSinglePointCurveSafe(curve, x, if (pendingClearLegacy) 0.0 else liveLegacyPercent, liveIsHdr) },
            isCurrent = { liveEnabled }, prepare = { liveEnabled },
            begin = {
                if (!liveEnabled) false else {
                    dragStartCurve = liveValue; dragStartLegacy = liveLegacyPercent
                    pendingClearLegacy = false; latestDraggedCurve = liveValue; focus(true); true
                }
            },
            select = { liveSelectPoint(it) },
            change = { next -> latestDraggedCurve = next; liveCommit(next, pendingClearLegacy, pointSession.isActive) },
            end = { focus(false); val clr = pendingClearLegacy; pendingClearLegacy = false; liveCommit(latestDraggedCurve, clr, false) },
            cancel = { focus(false); pendingClearLegacy = false; liveCancel(dragStartCurve, dragStartLegacy) },
        ),
    )

    parametricSession.configure(
        ToneCurveParametricInputConfiguration(
            read = { liveValue.parametric }, selectedSplit = liveSelectedSplit, scope = "$scopeKey.parametric",
            fine = liveFine || keyFineHeld, enabled = liveEnabled && isParametricView && allowsParametricEditing,
            isCurrent = { liveEnabled }, prepare = { liveEnabled },
            begin = { if (!liveEnabled) false else { dragStartCurve = liveValue; dragStartLegacy = liveLegacyPercent; latestDraggedCurve = liveValue; focus(true); true } },
            selectSplit = { liveSelectSplit(it) }, activeBandChanged = { liveActiveBandChange(it) },
            change = { nextParam ->
                val next = ToneCurveSettings(liveValue.mode, liveValue.points, liveValue.channels, liveValue.applyToLuminosity, nextParam)
                latestDraggedCurve = next; liveCommit(next, false, parametricSession.isActive)
            },
            end = { focus(false); liveCommit(latestDraggedCurve, false, false) },
            cancel = { focus(false); liveCancel(dragStartCurve, dragStartLegacy) },
        ),
    )

    DisposableEffect(lifecycleOwner, scopeKey) {
        val observer = LifecycleEventObserver { _, event ->
            if (event == Lifecycle.Event.ON_PAUSE || event == Lifecycle.Event.ON_STOP) {
                keyFineHeld = false; pointSession.cancel(); parametricSession.cancel(); liveHoverXChange(null)
            }
        }
        lifecycleOwner.lifecycle.addObserver(observer)
        onDispose { lifecycleOwner.lifecycle.removeObserver(observer); keyFineHeld = false; pointSession.cancel(); parametricSession.cancel() }
    }
    DisposableEffect(windowFocused) {
        if (!windowFocused) { keyFineHeld = false; pointSession.cancel(); parametricSession.cancel() }
        onDispose { }
    }

    val histogramData = remember(histogram) {
        histogram?.let { h -> h.curves().takeUnless { it.isEmpty }?.let { CurveHistogramBackdropData(it, it.tripleMinPoints()) } }
    }
    val histogramPathCache = remember { CurveHistogramBackdropPathCache() }
    val backdropLayerPaint = remember { Paint().apply { alpha = 0.20f } }
    val samples = remember(value, channel, isParametricView, effectiveLegacyPercent, usesExposureStops) {
        sampleCurveSafe(value, ToneCurveChannel.RGB, isParametricView, effectiveLegacyPercent, usesExposureStops, 257)
    }
    val bandEnvelope = remember(value, isParametricView, activeParametricBand, effectiveLegacyPercent, usesExposureStops) {
        if (!isParametricView || activeParametricBand == null) null else {
            val low = ToneCurveSettings(value.mode, value.points, value.channels, value.applyToLuminosity, value.parametric.settingBand(activeParametricBand, -100.0))
            val high = ToneCurveSettings(value.mode, value.points, value.channels, value.applyToLuminosity, value.parametric.settingBand(activeParametricBand, 100.0))
            sampleCurveSafe(low, ToneCurveChannel.RGB, true, effectiveLegacyPercent, usesExposureStops, 65) to
                sampleCurveSafe(high, ToneCurveChannel.RGB, true, effectiveLegacyPercent, usesExposureStops, 65)
        }
    }
    val displayedPoints = remember(value.mode, value.points, hasActiveLegacy) {
        when { value.mode == ToneCurveMode.CUSTOM -> value.points; hasActiveLegacy -> emptyList(); else -> ToneCurveShape.identity.points }
    }
    val strokeColor = when (channel) {
        ToneCurveChannel.RGB -> Color.White; ToneCurveChannel.RED -> Color(0xFFF55C57)
        ToneCurveChannel.GREEN -> Color(0xFF57DB70); ToneCurveChannel.BLUE -> Color(0xFF619EFA)
    }
    val interactive = enabled && ((allowsPointEditing && !isParametricView) || (isParametricView && allowsParametricEditing))
    val canvasTitle = stringResource(if (isParametricView) R.string.curve_parametric_mode else R.string.curve_title)
    val editingPts = if (value.mode == ToneCurveMode.CUSTOM) value.points else ToneCurveShape.identity.points
    val activeSelected = if (hasActiveLegacy) null else selectedPoint?.takeIf { it in editingPts.indices }
    val stateSummary = buildCurveCanvasStateDescription(isParametricView, value, hasActiveLegacy, editingPts, activeSelected, usesExposureStops)
    val talkBackActions = buildCurveTalkBackActions(isParametricView, interactive, hasActiveLegacy, editingPts, activeSelected, value, pointSession, pointMenuActions, parametricMenuActions)

    Box(
        modifier.alpha(if (enabled) 1f else 0.4f).clip(TONE_CURVE_SHAPE)
            .background(Color.Black.copy(alpha = 0.26f), TONE_CURVE_SHAPE)
            .border(1.dp, Color.White.copy(alpha = 0.10f), TONE_CURVE_SHAPE)
            .onSizeChanged { canvasSize = it },
    ) {
        Canvas(
            Modifier.fillMaxSize().testTag("curve-canvas")
                .semantics { contentDescription = canvasTitle; stateDescription = stateSummary; customActions = talkBackActions; if (!enabled) disabled() }
                .focusRequester(requester)
                .toneCurveKeyboardInput(interactive, isParametricView, { keyFineHeld }, { keyFineHeld = it }, pointSession, parametricSession)
                .focusable(interactive)
                .toneCurveHoverAndSecondaryClick(scopeKey, isParametricView, interactive, pointSession, parametricSession, { liveValue }, liveSelectPoint, liveHoverXChange, liveActiveBandChange) { menuState = it }
                .toneCurvePrimaryGesture(scopeKey, isParametricView, interactive, requester, pointSession, parametricSession, { keyFineHeld || liveFine }, liveSelectPoint, liveSelectSplit, liveHoverXChange, liveActiveBandChange) { menuState = it },
        ) {
            val insetPx = TONE_CURVE_PLOT_INSET.toPx()
            val plotRect = Rect(insetPx, insetPx, (size.width - insetPx).coerceAtLeast(insetPx + 1f), (size.height - insetPx).coerceAtLeast(insetPx + 1f))
            if (plotRect.width <= 0f || plotRect.height <= 0f) return@Canvas
            if (!isParametricView && channel != ToneCurveChannel.RGB) drawChannelCornerTint(channel, plotRect)
            if (histogramData != null) {
                val backdropCh = if (isParametricView) ToneCurveChannel.RGB else channel
                histogramPathCache.ensure(histogramData, backdropCh, plotRect)
                drawHistogramBackdrop(histogramPathCache, backdropCh, plotRect, backdropLayerPaint)
            }
            drawCurveOverlay(plotRect, value, isParametricView, activeParametricBand, bandEnvelope, samples, displayedPoints, activeSelected, selectedSplit, hoverX, strokeColor)
        }
        if (isParametricView && allowsParametricEditing) {
            ToneCurveSplitAccessibilityNodes(canvasSize, value, enabled, liveSelectSplit) { liveCommit(it, false, false) }
        }
        ToneCurveContextMenu(menuState, isParametricView, enabled, pointSession, requester, pointMenuActions, parametricMenuActions) { menuState = null }
    }
}

@Composable
private fun buildCurveCanvasStateDescription(
    isParametricView: Boolean,
    value: ToneCurveSettings,
    hasActiveLegacy: Boolean,
    editingPts: List<com.rawlab.android.settings.ToneCurvePoint>,
    activeSelected: Int?,
    usesExposureStops: Boolean,
): String {
    if (isParametricView) return stringResource(if (value.parametric.isDefault) R.string.hsl_unadjusted else R.string.hsl_adjusted)
    if (hasActiveLegacy) return stringResource(R.string.hsl_adjusted)
    val base = stringResource(R.string.curve_summary, editingPts.size)
    if (activeSelected == null) return base
    val pt = editingPts[activeSelected]
    val xText = if (usesExposureStops) ToneCurveCoordinates.formatHdrEvWithUnit(pt.x) else ToneCurveCoordinates.sdrByteFromNorm(pt.x).toString()
    val yText = if (usesExposureStops) ToneCurveCoordinates.formatHdrEvWithUnit(pt.y) else ToneCurveCoordinates.sdrByteFromNorm(pt.y).toString()
    return "$base · ${stringResource(R.string.curve_input_short)} $xText, ${stringResource(R.string.message_output)} $yText"
}

@Composable
private fun buildCurveTalkBackActions(
    isParametricView: Boolean,
    interactive: Boolean,
    hasActiveLegacy: Boolean,
    editingPts: List<com.rawlab.android.settings.ToneCurvePoint>,
    activeSelected: Int?,
    value: ToneCurveSettings,
    pointSession: ToneCurveInputSession,
    pointMenuActions: ToneCurvePointMenuActions,
    parametricMenuActions: ToneCurveParametricMenuActions,
): List<CustomAccessibilityAction> {
    val nextLabel = stringResource(R.string.curve_select_next_point)
    val prevLabel = stringResource(R.string.curve_select_prev_point)
    val addLabel = stringResource(R.string.curve_add_point)
    val removeLabel = stringResource(R.string.curve_remove_point)
    val resetChannelLabel = stringResource(R.string.curve_reset_channel)
    val resetAllLabel = stringResource(R.string.curve_reset_all)
    val resetBandsLabel = stringResource(R.string.curve_reset_bands)
    val resetSplitsLabel = stringResource(R.string.curve_reset_splits)
    val resetParamAllLabel = stringResource(R.string.curve_reset_parametric_all)
    return buildList {
        if (!isParametricView && interactive) {
            if (!hasActiveLegacy && editingPts.size >= 2) {
                add(CustomAccessibilityAction(nextLabel) { pointSession.selectAdjacentPoint(1) })
                add(CustomAccessibilityAction(prevLabel) { pointSession.selectAdjacentPoint(-1) })
            }
            if ((if (hasActiveLegacy) 5 else editingPts.size) < 33) {
                add(CustomAccessibilityAction(addLabel) { pointSession.insertPointInLargestGap() })
            }
            if (activeSelected != null && value.mode == ToneCurveMode.CUSTOM && value.isInterior(activeSelected)) {
                add(CustomAccessibilityAction(removeLabel) { pointSession.removePoint(activeSelected) })
            }
            if (pointMenuActions.onResetChannel != null && pointMenuActions.canResetChannel()) {
                add(CustomAccessibilityAction(resetChannelLabel) { pointMenuActions.onResetChannel.invoke(); true })
            }
            if (pointMenuActions.onResetAll != null && pointMenuActions.canResetAll()) {
                add(CustomAccessibilityAction(resetAllLabel) { pointMenuActions.onResetAll.invoke(); true })
            }
        } else if (isParametricView && interactive) {
            if (parametricMenuActions.onResetBands != null && parametricMenuActions.canResetBands()) {
                add(CustomAccessibilityAction(resetBandsLabel) { parametricMenuActions.onResetBands.invoke(); true })
            }
            if (parametricMenuActions.onResetSplits != null && parametricMenuActions.canResetSplits()) {
                add(CustomAccessibilityAction(resetSplitsLabel) { parametricMenuActions.onResetSplits.invoke(); true })
            }
            if (parametricMenuActions.onResetAll != null && parametricMenuActions.canResetAll()) {
                add(CustomAccessibilityAction(resetParamAllLabel) { parametricMenuActions.onResetAll.invoke(); true })
            }
        }
    }
}

@Composable
private fun ToneCurveParametricReadoutRow(
    parametric: ToneCurveParametric,
    activeBand: ToneCurveParametricBand?,
    selectedSplit: ToneCurveParametricSplit?,
    modifier: Modifier = Modifier,
) {
    Row(modifier.heightIn(min = 24.dp).padding(horizontal = 4.dp).testTag("curve-parametric-readout"), verticalAlignment = Alignment.CenterVertically) {
        if (activeBand != null) {
            val bandLabel = stringResource(
                when (activeBand) {
                    ToneCurveParametricBand.SHADOWS -> R.string.shadows
                    ToneCurveParametricBand.DARKS -> R.string.curve_darks
                    ToneCurveParametricBand.LIGHTS -> R.string.curve_lights
                    ToneCurveParametricBand.HIGHLIGHTS -> R.string.highlights
                },
            )
            val valText = ToneCurveCoordinates.formatParametricBandValue(parametric.valueFor(activeBand))
            Text(bandLabel, style = MaterialTheme.typography.bodySmall, fontWeight = FontWeight.Medium, color = MaterialTheme.colorScheme.onSurface)
            Spacer(Modifier.weight(1f))
            Text(valText, fontFamily = FontFamily.Monospace, fontWeight = FontWeight.SemiBold, style = MaterialTheme.typography.bodySmall.copy(fontFeatureSettings = "tnum"), color = if (valText != "0") TONE_CURVE_ACCENT_YELLOW else MaterialTheme.colorScheme.onSurfaceVariant)
        } else if (selectedSplit != null) {
            val splitLabel = stringResource(
                when (selectedSplit) {
                    ToneCurveParametricSplit.SHADOW -> R.string.curve_split_shadow
                    ToneCurveParametricSplit.MIDTONE -> R.string.curve_split_midtone
                    ToneCurveParametricSplit.HIGHLIGHT -> R.string.curve_split_highlight
                },
            )
            Text(splitLabel, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Spacer(Modifier.weight(1f))
            Text(ToneCurveCoordinates.formatParametricSplitPercent(parametric.valueFor(selectedSplit)), fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall.copy(fontFeatureSettings = "tnum"), color = MaterialTheme.colorScheme.onSurfaceVariant)
        } else {
            Text(stringResource(R.string.curve_parametric_mode), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.65f))
            Spacer(Modifier.weight(1f))
            Text("—", fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.5f))
        }
    }
}

@Composable
private fun ToneCurveParametricSliders(
    parametric: ToneCurveParametric,
    enabled: Boolean,
    onUpdateParametric: (ToneCurveParametric, Boolean) -> Unit,
) {
    val sub = AdjustmentFieldSpec.SubFields.LightCurveParametric
    val range = sub.bandMin.toFloat()..sub.bandMax.toFloat()
    val liveParam by rememberUpdatedState(parametric)
    Column(Modifier.fillMaxWidth()) {
        NumericControl(R.string.highlights, parametric.highlights.toFloat(), range, "", enabled,
            { v, d -> onUpdateParametric(liveParam.settingBand(ToneCurveParametricBand.HIGHLIGHTS, v.toDouble()), d) },
            { onUpdateParametric(liveParam.settingBand(ToneCurveParametricBand.HIGHLIGHTS, sub.bandDefault), false) })
        NumericControl(R.string.curve_lights, parametric.lights.toFloat(), range, "", enabled,
            { v, d -> onUpdateParametric(liveParam.settingBand(ToneCurveParametricBand.LIGHTS, v.toDouble()), d) },
            { onUpdateParametric(liveParam.settingBand(ToneCurveParametricBand.LIGHTS, sub.bandDefault), false) })
        NumericControl(R.string.curve_darks, parametric.darks.toFloat(), range, "", enabled,
            { v, d -> onUpdateParametric(liveParam.settingBand(ToneCurveParametricBand.DARKS, v.toDouble()), d) },
            { onUpdateParametric(liveParam.settingBand(ToneCurveParametricBand.DARKS, sub.bandDefault), false) })
        NumericControl(R.string.shadows, parametric.shadows.toFloat(), range, "", enabled,
            { v, d -> onUpdateParametric(liveParam.settingBand(ToneCurveParametricBand.SHADOWS, v.toDouble()), d) },
            { onUpdateParametric(liveParam.settingBand(ToneCurveParametricBand.SHADOWS, sub.bandDefault), false) })
    }
}
