package com.rawlab.android.editor.controls

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.PointerEventPass
import androidx.compose.ui.input.pointer.PointerEventType
import androidx.compose.ui.input.pointer.isSecondaryPressed
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.CustomAccessibilityAction
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.customActions
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.settings.ToneCurveTab

internal fun ToneCurveTab.testTagName(): String = when (this) {
    ToneCurveTab.PARAMETRIC -> "curve-mode-parametric"
    ToneCurveTab.RGB -> "curve-channel-rgb"
    ToneCurveTab.RED -> "curve-channel-red"
    ToneCurveTab.GREEN -> "curve-channel-green"
    ToneCurveTab.BLUE -> "curve-channel-blue"
}

@Composable
internal fun ToneCurveTab.localizedTitle(): String = stringResource(
    when (this) {
        ToneCurveTab.PARAMETRIC -> R.string.curve_parametric_mode
        ToneCurveTab.RGB -> R.string.curve_point_mode
        ToneCurveTab.RED -> R.string.hsl_red
        ToneCurveTab.GREEN -> R.string.hsl_green
        ToneCurveTab.BLUE -> R.string.hsl_blue
    },
)

/** 顶栏图标栏（>=308 dp 保持单行，320 dp 下点按宽度缩至 44..48 dp、高度保持 48 dp、圆图标不变；<308 dp 才分两行）。 */
@Composable
internal fun ToneCurveHeaderBar(
    activeTab: ToneCurveTab,
    onSelectTab: (ToneCurveTab) -> Unit,
    isTabModified: (ToneCurveTab) -> Boolean,
    anyCurveModified: Boolean,
    targetEnabled: Boolean,
    onToggleTarget: () -> Unit,
    onResetActiveTab: () -> Unit,
    onResetAllCurves: () -> Unit,
    enabled: Boolean,
    modifier: Modifier = Modifier,
) {
    val currentModified = isTabModified(activeTab)
    BoxWithConstraints(modifier.fillMaxWidth()) {
        val widthDp = maxWidth.value
        val buttonWidthDp = toneCurveHeaderButtonWidth(widthDp)
        if (toneCurveHeaderRows(widthDp) == 1) {
            val spare = (widthDp - 7f * buttonWidthDp).coerceAtLeast(0f)
            val tabSpacing = if (widthDp >= 336f) (spare / 8f).coerceAtMost(6f) else 0f
            Row(
                Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween,
            ) {
                ToneCurveTargetButton(targetEnabled = targetEnabled, enabled = enabled, buttonWidthDp = buttonWidthDp, onToggleTarget = onToggleTarget)
                ToneCurveTabButtonsRow(activeTab = activeTab, spacingDp = tabSpacing, buttonWidthDp = buttonWidthDp, isTabModified = isTabModified, onSelectTab = onSelectTab)
                ToneCurveResetButton(
                    currentModified = currentModified,
                    anyCurveModified = anyCurveModified,
                    enabled = enabled,
                    buttonWidthDp = buttonWidthDp,
                    onResetActiveTab = onResetActiveTab,
                    onResetAllCurves = onResetAllCurves,
                )
            }
        } else {
            val rowTabWidth = ((widthDp - 8f) / 5f).coerceIn(36f, 48f)
            Column(Modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally) {
                ToneCurveTabButtonsRow(activeTab = activeTab, spacingDp = 2f, buttonWidthDp = rowTabWidth, isTabModified = isTabModified, onSelectTab = onSelectTab)
                Row(
                    Modifier.fillMaxWidth().padding(horizontal = 4.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    ToneCurveTargetButton(targetEnabled = targetEnabled, enabled = enabled, buttonWidthDp = 48f, onToggleTarget = onToggleTarget)
                    ToneCurveResetButton(
                        currentModified = currentModified,
                        anyCurveModified = anyCurveModified,
                        enabled = enabled,
                        buttonWidthDp = 48f,
                        onResetActiveTab = onResetActiveTab,
                        onResetAllCurves = onResetAllCurves,
                    )
                }
            }
        }
    }
}

@Composable
private fun ToneCurveTargetButton(
    targetEnabled: Boolean,
    enabled: Boolean,
    buttonWidthDp: Float,
    onToggleTarget: () -> Unit,
) {
    val targetTitle = stringResource(R.string.hsl_target)
    val targetState = stringResource(if (targetEnabled) R.string.message_on else R.string.message_close)
    Box(
        Modifier
            .size(width = buttonWidthDp.dp, height = 48.dp)
            .clip(CircleShape)
            .clickable(enabled = enabled, role = Role.Button, onClick = onToggleTarget)
            .testTag("curve-target")
            .semantics {
                contentDescription = targetTitle
                stateDescription = targetState
                selected = targetEnabled
                if (!enabled) disabled()
            },
        contentAlignment = Alignment.Center,
    ) {
        HeaderCircleVisual(selected = targetEnabled, modified = false, enabled = enabled) {
            TargetCrosshairGlyph(active = targetEnabled, enabled = enabled)
        }
    }
}

@Composable
private fun ToneCurveTabButtonsRow(
    activeTab: ToneCurveTab,
    spacingDp: Float,
    buttonWidthDp: Float,
    isTabModified: (ToneCurveTab) -> Boolean,
    onSelectTab: (ToneCurveTab) -> Unit,
) {
    val adjustedLabel = stringResource(R.string.hsl_adjusted)
    val unadjustedLabel = stringResource(R.string.hsl_unadjusted)
    Row(horizontalArrangement = Arrangement.spacedBy(spacingDp.dp), verticalAlignment = Alignment.CenterVertically) {
        ToneCurveTab.entries.forEach { tab ->
            val isSelected = activeTab == tab
            val modified = isTabModified(tab)
            val title = tab.localizedTitle()
            val status = if (modified) adjustedLabel else unadjustedLabel
            Box(
                Modifier
                    .size(width = buttonWidthDp.dp, height = 48.dp)
                    .clip(CircleShape)
                    .clickable(role = Role.Tab) { onSelectTab(tab) }
                    .testTag(tab.testTagName())
                    .semantics {
                        contentDescription = title
                        stateDescription = status
                        selected = isSelected
                    },
                contentAlignment = Alignment.Center,
            ) {
                HeaderCircleVisual(selected = isSelected, modified = modified, enabled = true) {
                    TabIconGlyph(tab = tab, isSelected = isSelected)
                }
            }
        }
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun ToneCurveResetButton(
    currentModified: Boolean,
    anyCurveModified: Boolean,
    enabled: Boolean,
    buttonWidthDp: Float,
    onResetActiveTab: () -> Unit,
    onResetAllCurves: () -> Unit,
) {
    var resetMenuOpen by remember { mutableStateOf(false) }
    val resetOneTitle = stringResource(R.string.curve_reset_channel)
    val resetAllTitle = stringResource(R.string.curve_reset_all)
    val buttonActive = enabled && (currentModified || anyCurveModified)

    Box(contentAlignment = Alignment.Center) {
        Box(
            Modifier
                .size(width = buttonWidthDp.dp, height = 48.dp)
                .clip(CircleShape)
                .pointerInput(buttonActive) {
                    if (!buttonActive) return@pointerInput
                    awaitPointerEventScope {
                        while (true) {
                            val ev = awaitPointerEvent(PointerEventPass.Initial)
                            if (ev.type == PointerEventType.Press && ev.buttons.isSecondaryPressed) {
                                ev.changes.forEach { it.consume() }
                                resetMenuOpen = true
                            }
                        }
                    }
                }
                .combinedClickable(
                    enabled = buttonActive,
                    role = Role.Button,
                    onClick = { if (currentModified) onResetActiveTab() else resetMenuOpen = true },
                    onLongClick = { resetMenuOpen = true },
                )
                .testTag("curve-reset")
                .semantics {
                    contentDescription = resetOneTitle
                    if (enabled && anyCurveModified) {
                        customActions = listOf(CustomAccessibilityAction(resetAllTitle) { onResetAllCurves(); true })
                    }
                    if (!buttonActive) disabled()
                },
            contentAlignment = Alignment.Center,
        ) {
            HeaderCircleVisual(selected = false, modified = false, enabled = buttonActive) {
                ResetCounterClockwiseGlyph(enabled = enabled && currentModified)
            }
        }
        DropdownMenu(expanded = resetMenuOpen, onDismissRequest = { resetMenuOpen = false }) {
            DropdownMenuItem(
                text = { Text(resetOneTitle) },
                enabled = enabled && currentModified,
                onClick = { resetMenuOpen = false; onResetActiveTab() },
                modifier = Modifier.testTag("curve-reset-menu-channel"),
            )
            DropdownMenuItem(
                text = { Text(resetAllTitle) },
                enabled = enabled && anyCurveModified,
                onClick = { resetMenuOpen = false; onResetAllCurves() },
                modifier = Modifier.testTag("curve-reset-menu-all"),
            )
        }
    }
}

@Composable
private fun HeaderCircleVisual(
    selected: Boolean,
    modified: Boolean,
    enabled: Boolean,
    content: @Composable () -> Unit,
) {
    Box(Modifier.size(32.dp), contentAlignment = Alignment.Center) {
        Box(
            Modifier
                .size(30.dp)
                .background(if (selected) TONE_CURVE_ACCENT_YELLOW.copy(alpha = 0.16f) else Color.White.copy(alpha = 0.05f), CircleShape)
                .border(if (selected) 1.6.dp else 1.0.dp, if (selected) TONE_CURVE_ACCENT_YELLOW else Color.White.copy(alpha = 0.12f), CircleShape)
                .alpha(if (enabled) 1f else 0.42f),
            contentAlignment = Alignment.Center,
        ) {
            content()
        }
        if (modified) {
            Box(
                Modifier
                    .align(Alignment.TopEnd)
                    .offset(x = (-0.5).dp, y = 0.5.dp)
                    .size(5.5.dp)
                    .background(TONE_CURVE_ACCENT_YELLOW, CircleShape)
                    .border(0.8.dp, Color.Black.copy(alpha = 0.85f), CircleShape),
            )
        }
    }
}

@Composable
private fun TabIconGlyph(tab: ToneCurveTab, isSelected: Boolean) {
    when (tab) {
        ToneCurveTab.PARAMETRIC -> Canvas(Modifier.size(15.dp)) {
            val pad = 2.dp.toPx()
            val w = size.width - pad * 2f
            val h = size.height - pad * 2f
            val shade = Path().apply {
                moveTo(pad, pad + h)
                cubicTo(pad + w * 0.42f, pad + h * 1.16f, pad + w * 0.58f, pad - h * 0.16f, pad + w, pad)
                lineTo(pad, pad + h); close()
            }
            drawPath(shade, (if (isSelected) TONE_CURVE_ACCENT_YELLOW else Color.White).copy(alpha = 0.24f))
            drawLine(Color.White.copy(alpha = 0.32f), Offset(pad, pad + h), Offset(pad + w, pad), strokeWidth = 1.dp.toPx())
            val sCurve = Path().apply {
                moveTo(pad, pad + h)
                cubicTo(pad + w * 0.45f, pad + h * 1.12f, pad + w * 0.55f, pad - h * 0.12f, pad + w, pad)
            }
            drawPath(sCurve, if (isSelected) Color.White else Color(0xFFDBDBDB), style = Stroke(width = 1.5.dp.toPx(), cap = StrokeCap.Round))
        }
        ToneCurveTab.RGB -> Canvas(Modifier.size(15.dp)) {
            val pad = 2.dp.toPx()
            val w = size.width - pad * 2f
            val h = size.height - pad * 2f
            val curve = Path().apply {
                moveTo(pad, pad + h)
                quadraticTo(pad + w * 0.34f, pad + h * 0.28f, pad + w, pad)
            }
            drawPath(curve, if (isSelected) Color.White else Color(0xFFDBDBDB), style = Stroke(width = 1.5.dp.toPx(), cap = StrokeCap.Round))
            val pt = Offset(pad + w * 0.44f, pad + h * 0.39f)
            drawCircle(Color.White, 2.4.dp.toPx(), pt)
            drawCircle(Color.Black.copy(alpha = 0.8f), 2.4.dp.toPx(), pt, style = Stroke(width = 0.8.dp.toPx()))
        }
        ToneCurveTab.RED -> Box(Modifier.size(10.dp).background(Color(0xFFEB524D), CircleShape))
        ToneCurveTab.GREEN -> Box(Modifier.size(10.dp).background(Color(0xFF52CC66), CircleShape))
        ToneCurveTab.BLUE -> Box(Modifier.size(10.dp).background(Color(0xFF5794F5), CircleShape))
    }
}

@Composable
private fun TargetCrosshairGlyph(active: Boolean, enabled: Boolean) {
    val color = when {
        active -> TONE_CURVE_ACCENT_YELLOW
        enabled -> Color(0xFFE6E6E6)
        else -> Color(0xFF888888)
    }
    Canvas(Modifier.size(15.dp)) {
        val c = center
        val r = size.minDimension * 0.32f
        val outer = size.minDimension * 0.48f
        val stroke = (if (active) 1.5.dp else 1.25.dp).toPx()
        drawCircle(color, r, c, style = Stroke(width = stroke))
        drawLine(color, Offset(c.x - outer, c.y), Offset(c.x - r * 0.45f, c.y), strokeWidth = stroke, cap = StrokeCap.Round)
        drawLine(color, Offset(c.x + r * 0.45f, c.y), Offset(c.x + outer, c.y), strokeWidth = stroke, cap = StrokeCap.Round)
        drawLine(color, Offset(c.x, c.y - outer), Offset(c.x, c.y - r * 0.45f), strokeWidth = stroke, cap = StrokeCap.Round)
        drawLine(color, Offset(c.x, c.y + r * 0.45f), Offset(c.x, c.y + outer), strokeWidth = stroke, cap = StrokeCap.Round)
    }
}

@Composable
private fun ResetCounterClockwiseGlyph(enabled: Boolean) {
    val color = if (enabled) Color(0xFFE6E6E6) else Color(0xFF707075)
    Canvas(Modifier.size(14.dp)) {
        val stroke = 1.4.dp.toPx()
        val inset = 2.dp.toPx()
        drawArc(color, -55f, 290f, false, Offset(inset, inset), Size(size.width - inset * 2f, size.height - inset * 2f), style = Stroke(stroke, cap = StrokeCap.Round))
        val tip = Offset(size.width * 0.34f, inset + 0.6.dp.toPx())
        val head = 3.0.dp.toPx()
        drawLine(color, tip, Offset(tip.x + head, tip.y - head * 0.45f), strokeWidth = stroke, cap = StrokeCap.Round)
        drawLine(color, tip, Offset(tip.x + head * 0.85f, tip.y + head * 0.8f), strokeWidth = stroke, cap = StrokeCap.Round)
    }
}

/** HDR 编辑模式下画布底部的曝光档位刻度（−8 EV / 0 EV 参考白 / +8 EV）。 */
@Composable
internal fun ToneCurveHdrExposureAxis(modifier: Modifier = Modifier) {
    Row(
        modifier.padding(horizontal = TONE_CURVE_PLOT_INSET).testTag("curve-hdr-ev-axis"),
        verticalAlignment = Alignment.Top,
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Text("−8 EV", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Column(Modifier.weight(1f), horizontalAlignment = Alignment.CenterHorizontally) {
            Text("0 EV", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Text(stringResource(R.string.hdr_reference_white), style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, textAlign = TextAlign.Center)
        }
        Text("+8 EV", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}
