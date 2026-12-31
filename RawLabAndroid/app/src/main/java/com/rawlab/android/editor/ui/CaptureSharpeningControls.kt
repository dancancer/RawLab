package com.rawlab.android.editor.ui

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.EditorAdjustmentGroup
import com.rawlab.android.editor.EditorAdjustmentRules
import com.rawlab.android.editor.EditorResetScope
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.controls.LocalCompactAdjustmentRows
import com.rawlab.android.editor.controls.NumericControl
import com.rawlab.android.editor.resetContext
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.CaptureSharpeningAutoSource
import com.rawlab.android.settings.CaptureSharpeningRadiusMode
import com.rawlab.android.settings.CaptureSharpeningReport
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.CaptureSharpeningThresholdMode
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.ui.AppIcons
import java.util.Locale
import kotlin.math.roundToInt

internal data class CaptureSharpeningUiActions(
    val maskActive: Boolean = false,
    val onMaskPreviewChange: (Boolean) -> Unit = {},
    val zoomScale: Float = 1f,
    val onZoomTo100: () -> Unit = {},
    val aiDenoiseActive: Boolean = false,
)

internal fun detailGridTools(state: EditorState, group: EditorAdjustmentGroup): List<Int> {
    val base = mobileEditorTools(group)
    if (group != EditorAdjustmentGroup.DETAIL) return base
    val edits = state.visibleEdits
    val inputKind = state.photo?.inputKind ?: PhotoInputKind.RAW
    val isX3f = state.photo?.isX3f == true
    val isCameraRawHDR = state.photo?.let { it.isCameraRawHDR && it.hdrSource?.isProRAW != true } == true
    val supportsRawDetail = if (edits.isHDREditing) {
        state.photo?.hdrSource?.let { it.isCameraRaw && !it.isProRAW && it.supportsRawDetail } == true
    } else {
        state.preview?.supportsRawDetail ?: false
    }
    return if (EditorAdjustmentRules.showsCaptureSharpeningCard(inputKind, isX3f, edits, supportsRawDetail, isCameraRawHDR)) {
        base
    } else {
        base.filterNot { it == 37 }
    }
}

internal fun formatApertureLabel(aperture: Float): String {
    if (!aperture.isFinite() || aperture <= 0f) return ""
    val rounded = (aperture * 10f).roundToInt() / 10f
    return if (rounded == rounded.toInt().toFloat()) rounded.toInt().toString()
    else String.format(Locale.US, "%.1f", rounded)
}

@Composable
private fun captureSharpeningAutoSourceLabel(report: CaptureSharpeningReport): String = when (report.autoSource) {
    CaptureSharpeningAutoSource.EXIF_AND_IMAGE -> {
        val f = formatApertureLabel(report.aperture)
        if (f.isNotEmpty()) "${stringResource(R.string.capture_sharpening_source_exif_aperture, f)} + ${stringResource(R.string.capture_sharpening_source_image)}"
        else stringResource(R.string.capture_sharpening_source_exif_and_image)
    }
    CaptureSharpeningAutoSource.EXIF_ONLY -> {
        val f = formatApertureLabel(report.aperture)
        if (f.isNotEmpty()) stringResource(R.string.capture_sharpening_source_exif_aperture, f)
        else stringResource(R.string.capture_sharpening_source_exif)
    }
    CaptureSharpeningAutoSource.IMAGE_ONLY -> stringResource(R.string.capture_sharpening_source_image)
    CaptureSharpeningAutoSource.FALLBACK, CaptureSharpeningAutoSource.NONE -> stringResource(R.string.capture_sharpening_source_fallback)
}

@Composable
internal fun CaptureSharpeningControls(
    state: EditorState,
    edits: EditSettings,
    enabled: Boolean,
    actions: CaptureSharpeningUiActions,
    onEdit: (EditSettings, Boolean) -> Unit,
    onSwitchToV4: () -> Unit,
    onReset: () -> Unit,
) {
    val inputKind = state.photo?.inputKind ?: PhotoInputKind.RAW
    val isX3f = state.photo?.isX3f == true
    val isCameraRawHDR = state.photo?.let { it.isCameraRawHDR && it.hdrSource?.isProRAW != true } == true
    val supportsRawDetail = if (edits.isHDREditing) {
        state.photo?.hdrSource?.let { it.isCameraRaw && !it.isProRAW && it.supportsRawDetail } == true
    } else {
        state.preview?.supportsRawDetail ?: false
    }
    if (!EditorAdjustmentRules.showsCaptureSharpeningCard(inputKind, isX3f, edits, supportsRawDetail, isCameraRawHDR)) {
        return
    }
    val cs = edits.effectiveCaptureSharpening
    val report = state.preview?.captureSharpeningReport
    val isV4 = edits.processing.supportsRawFrontEndV4
    val canReset = isV4 && EditorAdjustmentRules.isModified(EditorResetScope.Tool(37), edits, state.resetContext())
    val activeEnabled = enabled && isV4 && !actions.aiDenoiseActive
    val slidersEnabled = activeEnabled && cs.enabled
    var fineExpanded by rememberSaveable(state.photo?.identity) { mutableStateOf(false) }

    DisposableEffect(Unit) {
        onDispose { actions.onMaskPreviewChange(false) }
    }
    LaunchedEffect(cs.enabled, isV4, actions.aiDenoiseActive) {
        if (!cs.enabled || !isV4 || actions.aiDenoiseActive) {
            actions.onMaskPreviewChange(false)
        }
    }

    Surface(
        shape = RoundedCornerShape(12.dp),
        color = MaterialTheme.colorScheme.surfaceContainerLow,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.6f)),
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 12.dp, vertical = 6.dp)
            .testTag("captureSharpening.card"),
    ) {
        Column(
            modifier = Modifier.fillMaxWidth().padding(vertical = 10.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            CaptureSharpeningCardHeader(
                checked = isV4 && cs.enabled,
                enabled = activeEnabled,
                canReset = canReset,
                onReset = onReset,
                onToggle = { onEdit(edits.withCaptureSharpening(cs.copy(enabled = it)), false) },
            )

            if (!isV4) {
                CaptureSharpeningStateBanner(
                    tag = "captureSharpening.v4RequiredBanner",
                    message = stringResource(R.string.capture_sharpening_requires_v4),
                    actionLabel = stringResource(R.string.capture_sharpening_switch_to_v4),
                    actionTag = "captureSharpening.switchToV4",
                    actionEnabled = enabled,
                    onAction = onSwitchToV4,
                )
                return@Column
            }

            if (actions.aiDenoiseActive) {
                CaptureSharpeningStateBanner(
                    tag = "captureSharpening.aiDenoiseBanner",
                    message = stringResource(R.string.capture_sharpening_ai_denoise_active),
                )
            }

            if (actions.zoomScale < 0.99f && cs.enabled && !actions.aiDenoiseActive) {
                CaptureSharpeningStateBanner(
                    tag = "captureSharpening.zoomBanner",
                    message = stringResource(R.string.capture_sharpening_zoom_hint),
                    actionLabel = stringResource(R.string.capture_sharpening_zoom_100),
                    actionTag = "captureSharpening.zoomTo100",
                    actionEnabled = true,
                    onAction = actions.onZoomTo100,
                )
            }

            CaptureSharpeningRadiusSection(cs, report, slidersEnabled, edits, onEdit)
            CaptureSharpeningThresholdSection(cs, slidersEnabled, edits, onEdit)
            CaptureSharpeningMaskToggle(actions.maskActive, slidersEnabled) {
                actions.onMaskPreviewChange(!actions.maskActive)
            }

            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .clickable(enabled = slidersEnabled, role = Role.Button) { fineExpanded = !fineExpanded }
                    .padding(horizontal = 12.dp, vertical = 4.dp)
                    .testTag("captureSharpening.fineAdjustments"),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    stringResource(R.string.capture_sharpening_fine_adjustments),
                    style = MaterialTheme.typography.labelLarge,
                    modifier = Modifier.weight(1f),
                )
                Icon(if (fineExpanded) AppIcons.Outlined.ExpandLess else AppIcons.Outlined.ExpandMore, null)
            }
            if (fineExpanded) {
                CaptureSharpeningFineAdjustments(cs, slidersEnabled, edits, onEdit)
            }
        }
    }
}

@Composable
private fun CaptureSharpeningCardHeader(
    checked: Boolean,
    enabled: Boolean,
    canReset: Boolean,
    onReset: () -> Unit,
    onToggle: (Boolean) -> Unit,
) {
    Row(
        modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                Text(stringResource(R.string.capture_sharpening), style = MaterialTheme.typography.titleSmall)
                Surface(
                    shape = RoundedCornerShape(6.dp),
                    color = MaterialTheme.colorScheme.secondaryContainer,
                    modifier = Modifier.testTag("captureSharpening.badge"),
                ) {
                    Text(
                        stringResource(R.string.capture_sharpening_badge_raw_frontend),
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSecondaryContainer,
                        modifier = Modifier.padding(horizontal = 6.dp, vertical = 2.dp),
                    )
                }
            }
            Text(
                stringResource(R.string.capture_sharpening_subtitle),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
        IconButton(
            onClick = onReset,
            enabled = enabled && canReset,
            modifier = Modifier.size(40.dp).testTag("captureSharpening.reset"),
        ) {
            Icon(AppIcons.Outlined.SettingsBackupRestore, stringResource(R.string.reset))
        }
        Switch(
            checked = checked,
            onCheckedChange = onToggle,
            enabled = enabled,
            modifier = Modifier.testTag("captureSharpening.enabled"),
        )
    }
}

@Composable
private fun CaptureSharpeningMaskToggle(
    maskActive: Boolean,
    enabled: Boolean,
    onToggle: () -> Unit,
) {
    Surface(
        shape = RoundedCornerShape(10.dp),
        color = if (maskActive) MaterialTheme.colorScheme.primaryContainer else MaterialTheme.colorScheme.surfaceContainerHigh,
        border = BorderStroke(
            1.dp,
            if (maskActive) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outlineVariant,
        ),
        modifier = Modifier
            .fillMaxWidth()
            .padding(horizontal = 12.dp)
            .heightIn(min = 44.dp)
            .testTag("captureSharpening.maskPreview")
            .clickable(enabled = enabled, role = Role.Button, onClick = onToggle),
    ) {
        Box(Modifier.fillMaxWidth().padding(vertical = 10.dp), contentAlignment = Alignment.Center) {
            Text(
                stringResource(if (maskActive) R.string.capture_sharpening_mask_preview_active else R.string.capture_sharpening_mask_preview),
                style = MaterialTheme.typography.labelLarge,
                color = if (enabled) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
    if (maskActive) {
        Text(
            stringResource(R.string.capture_sharpening_mask_legend),
            style = MaterialTheme.typography.labelSmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            modifier = Modifier.padding(horizontal = 14.dp).testTag("captureSharpening.maskLegend"),
        )
    }
}

@Composable
private fun CaptureSharpeningRadiusSection(
    cs: CaptureSharpeningSettings,
    report: CaptureSharpeningReport?,
    enabled: Boolean,
    edits: EditSettings,
    onEdit: (EditSettings, Boolean) -> Unit,
) {
    val autoRadius = cs.radiusMode == CaptureSharpeningRadiusMode.AUTO
    val displayRadius = if (autoRadius && report != null && report.estimatedAutoSigma.isFinite() && report.estimatedAutoSigma > 0f) {
        report.estimatedAutoSigma.coerceIn(CaptureSharpeningSettings.MIN_RADIUS, CaptureSharpeningSettings.MAX_RADIUS)
    } else cs.radius
    Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(stringResource(R.string.capture_sharpening_radius), style = MaterialTheme.typography.labelMedium, modifier = Modifier.weight(1f))
            Row(
                verticalAlignment = Alignment.CenterVertically,
                modifier = Modifier
                    .clickable(enabled = enabled, role = Role.Checkbox) {
                        val next = if (autoRadius) {
                            cs.copy(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = displayRadius)
                        } else {
                            cs.copy(radiusMode = CaptureSharpeningRadiusMode.AUTO)
                        }
                        onEdit(edits.withCaptureSharpening(next), false)
                    }
                    .testTag("captureSharpening.autoRadius"),
            ) {
                Checkbox(checked = autoRadius, onCheckedChange = null, enabled = enabled)
                Text(stringResource(R.string.capture_sharpening_auto), style = MaterialTheme.typography.labelMedium)
            }
        }
        if (autoRadius) {
            val caption = if (report != null && report.estimatedAutoSigma.isFinite() && report.estimatedAutoSigma > 0f) {
                stringResource(
                    R.string.capture_sharpening_auto_caption,
                    String.format(Locale.US, "%.2f", report.estimatedAutoSigma),
                    captureSharpeningAutoSourceLabel(report),
                )
            } else {
                stringResource(R.string.capture_sharpening_auto_pending)
            }
            Text(
                caption,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 14.dp).testTag("captureSharpening.autoCaption"),
            )
        }
        CompositionLocalProvider(LocalCompactAdjustmentRows provides true) {
            NumericControl(
                label = R.string.capture_sharpening_radius,
                value = displayRadius,
                range = CaptureSharpeningSettings.MIN_RADIUS..CaptureSharpeningSettings.MAX_RADIUS,
                unit = "px",
                enabled = enabled,
                onValue = { value, dragging ->
                    val clamped = value.coerceIn(CaptureSharpeningSettings.MIN_RADIUS, CaptureSharpeningSettings.MAX_RADIUS)
                    onEdit(edits.withCaptureSharpening(cs.copy(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = clamped)), dragging)
                },
                onReset = {
                    onEdit(edits.withCaptureSharpening(cs.copy(radiusMode = CaptureSharpeningRadiusMode.AUTO, radius = CaptureSharpeningSettings.DEFAULT_RADIUS)), false)
                },
                defaultValue = CaptureSharpeningSettings.DEFAULT_RADIUS,
                stepOverride = 0.02f,
                modifier = Modifier.testTag("value.captureSharpeningRadius"),
            )
        }
    }
}

@Composable
private fun CaptureSharpeningThresholdSection(
    cs: CaptureSharpeningSettings,
    enabled: Boolean,
    edits: EditSettings,
    onEdit: (EditSettings, Boolean) -> Unit,
) {
    val autoThreshold = cs.thresholdMode == CaptureSharpeningThresholdMode.AUTO
    Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(stringResource(R.string.capture_sharpening_threshold), style = MaterialTheme.typography.labelMedium, modifier = Modifier.weight(1f))
            Row(
                verticalAlignment = Alignment.CenterVertically,
                modifier = Modifier
                    .clickable(enabled = enabled, role = Role.Checkbox) {
                        val nextMode = if (autoThreshold) CaptureSharpeningThresholdMode.MANUAL else CaptureSharpeningThresholdMode.AUTO
                        onEdit(edits.withCaptureSharpening(cs.copy(thresholdMode = nextMode)), false)
                    }
                    .testTag("captureSharpening.autoThreshold"),
            ) {
                Checkbox(checked = autoThreshold, onCheckedChange = null, enabled = enabled)
                Text(stringResource(R.string.capture_sharpening_auto), style = MaterialTheme.typography.labelMedium)
            }
        }
        CompositionLocalProvider(LocalCompactAdjustmentRows provides true) {
            NumericControl(
                label = R.string.capture_sharpening_threshold,
                value = cs.threshold,
                range = CaptureSharpeningSettings.MIN_THRESHOLD..CaptureSharpeningSettings.MAX_THRESHOLD,
                unit = "",
                enabled = enabled,
                onValue = { value, dragging ->
                    val clamped = value.roundToInt().toFloat().coerceIn(CaptureSharpeningSettings.MIN_THRESHOLD, CaptureSharpeningSettings.MAX_THRESHOLD)
                    onEdit(edits.withCaptureSharpening(cs.copy(thresholdMode = CaptureSharpeningThresholdMode.MANUAL, threshold = clamped)), dragging)
                },
                onReset = {
                    onEdit(edits.withCaptureSharpening(cs.copy(thresholdMode = CaptureSharpeningThresholdMode.AUTO, threshold = CaptureSharpeningSettings.DEFAULT_THRESHOLD)), false)
                },
                defaultValue = CaptureSharpeningSettings.DEFAULT_THRESHOLD,
                stepOverride = 1f,
                modifier = Modifier.testTag("value.captureSharpeningThreshold"),
            )
        }
    }
}

@Composable
private fun CaptureSharpeningFineAdjustments(
    cs: CaptureSharpeningSettings,
    enabled: Boolean,
    edits: EditSettings,
    onEdit: (EditSettings, Boolean) -> Unit,
) {
    Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        CompositionLocalProvider(LocalCompactAdjustmentRows provides true) {
            NumericControl(
                label = R.string.capture_sharpening_iterations,
                value = cs.iterations.toFloat(),
                range = CaptureSharpeningSettings.MIN_ITERATIONS.toFloat()..CaptureSharpeningSettings.MAX_ITERATIONS.toFloat(),
                unit = "",
                enabled = enabled,
                onValue = { value, dragging ->
                    val iter = value.roundToInt().coerceIn(CaptureSharpeningSettings.MIN_ITERATIONS, CaptureSharpeningSettings.MAX_ITERATIONS)
                    onEdit(edits.withCaptureSharpening(cs.copy(iterations = iter)), dragging)
                },
                onReset = {
                    onEdit(edits.withCaptureSharpening(cs.copy(iterations = CaptureSharpeningSettings.DEFAULT_ITERATIONS)), false)
                },
                defaultValue = CaptureSharpeningSettings.DEFAULT_ITERATIONS.toFloat(),
                stepOverride = 1f,
                modifier = Modifier.testTag("value.captureSharpeningIterations"),
            )
            NumericControl(
                label = R.string.capture_sharpening_corner_boost,
                value = cs.cornerBoost,
                range = CaptureSharpeningSettings.MIN_CORNER_BOOST..CaptureSharpeningSettings.MAX_CORNER_BOOST,
                unit = "px",
                enabled = enabled,
                onValue = { value, dragging ->
                    val clamped = value.coerceIn(CaptureSharpeningSettings.MIN_CORNER_BOOST, CaptureSharpeningSettings.MAX_CORNER_BOOST)
                    onEdit(edits.withCaptureSharpening(cs.copy(cornerBoost = clamped)), dragging)
                },
                onReset = {
                    onEdit(edits.withCaptureSharpening(cs.copy(cornerBoost = CaptureSharpeningSettings.DEFAULT_CORNER_BOOST)), false)
                },
                defaultValue = CaptureSharpeningSettings.DEFAULT_CORNER_BOOST,
                stepOverride = 0.02f,
                modifier = Modifier.testTag("value.captureSharpeningCornerBoost"),
            )
        }
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(stringResource(R.string.capture_sharpening_anti_ringing), Modifier.weight(1f), style = MaterialTheme.typography.bodyMedium)
            Switch(
                checked = cs.antiRinging,
                onCheckedChange = { onEdit(edits.withCaptureSharpening(cs.copy(antiRinging = it)), false) },
                enabled = enabled,
                modifier = Modifier.testTag("captureSharpening.antiRinging"),
            )
        }
    }
}

@Composable
private fun CaptureSharpeningStateBanner(
    tag: String,
    message: String,
    actionLabel: String? = null,
    actionTag: String? = null,
    actionEnabled: Boolean = true,
    onAction: (() -> Unit)? = null,
) {
    Surface(
        shape = RoundedCornerShape(10.dp),
        color = MaterialTheme.colorScheme.surfaceContainerHigh,
        modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp).testTag(tag),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 8.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text(message, style = MaterialTheme.typography.bodySmall, modifier = Modifier.weight(1f))
            if (actionLabel != null && onAction != null) {
                TextButton(
                    onClick = onAction,
                    enabled = actionEnabled,
                    modifier = if (actionTag != null) Modifier.testTag(actionTag) else Modifier,
                ) {
                    Text(actionLabel)
                }
            }
        }
    }
}

@Composable
internal fun CaptureSharpeningProcessingSummary(
    state: EditorState,
    edits: EditSettings,
    controlsAllowed: Boolean,
    onJumpToDetail: () -> Unit,
) {
    val inputKind = state.photo?.inputKind ?: PhotoInputKind.RAW
    val x3fInput = state.photo?.isX3f == true
    val isCameraRawHDR = state.photo?.let { it.isCameraRawHDR && it.hdrSource?.isProRAW != true } == true
    val sourceSupportsRawDetail = if (edits.isHDREditing) {
        state.photo?.hdrSource?.let { it.isCameraRaw && !it.isProRAW && it.supportsRawDetail } == true
    } else {
        state.preview?.supportsRawDetail ?: false
    }
    if (!EditorAdjustmentRules.showsRawDetailToggle(inputKind, x3fInput, edits, sourceSupportsRawDetail, isCameraRawHDR)) {
        return
    }
    val cs = edits.effectiveCaptureSharpening
    val report = state.preview?.captureSharpeningReport
    val statusText = when {
        !cs.enabled -> stringResource(R.string.disabled)
        cs.radiusMode == CaptureSharpeningRadiusMode.AUTO -> {
            val sigma = report?.estimatedAutoSigma?.takeIf { it.isFinite() && it > 0f }
            if (sigma != null) "${stringResource(R.string.capture_sharpening_auto)} ${String.format(Locale.US, "%.2f", sigma)} px"
            else stringResource(R.string.capture_sharpening_auto)
        }
        cs.radiusMode == CaptureSharpeningRadiusMode.MANUAL -> String.format(Locale.US, "%.2f px", cs.radius)
        else -> stringResource(R.string.capture_sharpening_v4_default_status)
    }
    Row(
        modifier = Modifier.fillMaxWidth().heightIn(min = 44.dp).testTag("processing.captureSharpening.status"),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f)) {
            Text(stringResource(R.string.capture_sharpening), style = MaterialTheme.typography.bodyMedium)
            Text(statusText, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        TextButton(
            onClick = onJumpToDetail,
            enabled = controlsAllowed,
            modifier = Modifier.testTag("processing.captureSharpening.edit"),
        ) {
            Text(stringResource(R.string.capture_sharpening_edit_in_detail))
        }
    }
}
