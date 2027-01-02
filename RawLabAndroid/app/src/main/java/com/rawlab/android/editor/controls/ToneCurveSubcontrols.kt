package com.rawlab.android.editor.controls

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material.icons.outlined.KeyboardArrowDown
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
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
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.key.Key
import androidx.compose.ui.input.key.KeyEventType
import androidx.compose.ui.input.key.isShiftPressed
import androidx.compose.ui.input.key.key
import androidx.compose.ui.input.key.onKeyEvent
import androidx.compose.ui.input.key.type
import androidx.compose.ui.layout.SubcomposeLayout
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.ProgressBarRangeInfo
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.disabled
import androidx.compose.ui.semantics.progressBarRangeInfo
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.setProgress
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.Constraints
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.engine.ToneCurveSampling
import com.rawlab.android.settings.LocalMaskToneCurve
import com.rawlab.android.settings.ToneCurveChannel
import com.rawlab.android.settings.ToneCurveCoordinates
import com.rawlab.android.settings.ToneCurveMode
import com.rawlab.android.settings.ToneCurvePoint
import com.rawlab.android.settings.ToneCurvePointPreset
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.ToneCurveShape
import com.rawlab.android.ui.AppIcons
import com.rawlab.android.ui.ToolIcon
import java.util.Locale
import kotlin.math.abs
import kotlin.math.roundToInt

private val FIELD_SHAPE = RoundedCornerShape(6.dp)

/** 点曲线图下方的“输入 / 输出”数字栏（支持 0–255 整数与 HDR EV；无选中点时置灰只读并显示鼠标悬停读数，窄屏/大字号自动换行）。 */
@Composable
internal fun ToneCurveCoordinateBar(
    shape: ToneCurveShape,
    selectedPoint: Int?,
    hoverX: Double?,
    sampledCurve: List<ToneCurvePoint>,
    enabled: Boolean,
    usesExposureStops: Boolean = false,
    hasActiveLegacySCurve: Boolean = false,
    scopeKey: String,
    onUpdateShape: (ToneCurveShape) -> Unit,
    modifier: Modifier = Modifier,
) {
    val editingShape = if (shape.mode == ToneCurveMode.CUSTOM) shape else ToneCurveShape.identity
    val activeIndex = if (!hasActiveLegacySCurve && selectedPoint != null && selectedPoint in editingShape.points.indices) {
        selectedPoint
    } else null
    val largeFont = LocalDensity.current.fontScale >= 1.45f

    @Composable
    fun item(horizontal: Boolean, itemMod: Modifier) {
        if (activeIndex != null) {
            EditableCoordinateBox(horizontal, editingShape, activeIndex, enabled, usesExposureStops, scopeKey, onUpdateShape, itemMod)
        } else {
            ReadOnlyCoordinateBox(horizontal, hoverX, sampledCurve, usesExposureStops, itemMod)
        }
    }

    BoxWithConstraints(modifier.fillMaxWidth()) {
        if (largeFont || maxWidth < 236.dp) {
            Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                item(horizontal = true, itemMod = Modifier.fillMaxWidth())
                item(horizontal = false, itemMod = Modifier.fillMaxWidth())
            }
        } else {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                item(horizontal = true, itemMod = Modifier.weight(1f))
                item(horizontal = false, itemMod = Modifier.weight(1f))
            }
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun EditableCoordinateBox(
    horizontal: Boolean,
    editingShape: ToneCurveShape,
    activeIndex: Int,
    enabled: Boolean,
    usesExposureStops: Boolean,
    scopeKey: String,
    onUpdateShape: (ToneCurveShape) -> Unit,
    modifier: Modifier = Modifier,
) {
    val locale = LocalConfiguration.current.locales[0]
    val title = stringResource(if (horizontal) R.string.curve_input_short else R.string.message_output)
    val valueSemanticsLabel = stringResource(R.string.curve_value_label, title)
    val tag = if (horizontal) "curve-x" else "curve-y"
    val point = editingShape.points[activeIndex]
    val norm = if (horizontal) point.x else point.y
    val canMove = enabled && (if (horizontal) editingShape.canMoveX(activeIndex) else editingShape.canMoveY(activeIndex))
    val defaultNorm = if (horizontal) {
        when (activeIndex) {
            0 -> 0.0
            editingShape.points.lastIndex -> 1.0
            else -> point.x
        }
    } else point.x
    val displayedNumber = if (usesExposureStops) ToneCurveCoordinates.formatHdrEv(norm, false, locale)
    else ToneCurveCoordinates.sdrByteFromNorm(norm).toString()
    val isModifiedFromDiag = abs(norm - defaultNorm) > (if (usesExposureStops) 1e-4 else 0.5 / 255.0)
    val range = if (usesExposureStops) -8.0..8.0 else 0.0..255.0

    val dialogSession = remember(scopeKey, activeIndex, horizontal, norm, canMove) { Any() }
    val liveShape by rememberUpdatedState(editingShape)
    val liveUpdate by rememberUpdatedState(onUpdateShape)
    var dialogOpen by remember(dialogSession) { mutableStateOf(false) }

    fun applyNorm(nextNorm: Double) {
        if (activeIndex !in liveShape.points.indices) return
        val pt = liveShape.points[activeIndex]
        val updated = liveShape.moving(activeIndex, if (horizontal) nextNorm else pt.x, if (horizontal) pt.y else nextNorm)
        if (updated != liveShape) liveUpdate(updated)
    }

    val stateText = if (usesExposureStops) "$displayedNumber EV" else displayedNumber
    val currentDisplayVal = if (usesExposureStops) ToneCurveCoordinates.hdrEvFromNorm(norm).toFloat()
    else ToneCurveCoordinates.sdrByteFromNorm(norm).toFloat()

    FlowRow(
        modifier
            .heightIn(min = 48.dp)
            .clip(FIELD_SHAPE)
            .background(Color.White.copy(alpha = 0.06f), FIELD_SHAPE)
            .border(1.dp, Color.White.copy(alpha = 0.12f), FIELD_SHAPE)
            .clickable(enabled = canMove, role = Role.Button) { dialogOpen = true }
            .padding(horizontal = 10.dp, vertical = 8.dp)
            .testTag(tag)
            .semantics {
                contentDescription = valueSemanticsLabel
                stateDescription = stateText
                role = Role.Button
                progressBarRangeInfo = ProgressBarRangeInfo(currentDisplayVal, range.start.toFloat()..range.endInclusive.toFloat())
                if (canMove) {
                    setProgress { targetVal ->
                        if (!targetVal.isFinite()) false else {
                            val n = if (usesExposureStops) ToneCurveCoordinates.normFromHdrEv(targetVal.toDouble())
                            else ToneCurveCoordinates.normFromSdrByte(targetVal.roundToInt().toDouble())
                            applyNorm(n); true
                        }
                    }
                } else disabled()
            },
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalArrangement = Arrangement.Center,
    ) {
        Text(title, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Spacer(Modifier.width(6.dp))
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(3.dp)) {
            Text(
                displayedNumber,
                fontFamily = FontFamily.Monospace,
                fontWeight = FontWeight.SemiBold,
                style = MaterialTheme.typography.bodyMedium.copy(fontFeatureSettings = "tnum"),
                color = if (isModifiedFromDiag) TONE_CURVE_ACCENT_YELLOW else MaterialTheme.colorScheme.onSurface,
            )
            if (usesExposureStops) {
                Text("EV", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.clearAndSetSemantics { })
            }
        }
    }

    if (dialogOpen) {
        CoordinateInputDialog(
            title = title,
            initialText = displayedNumber,
            currentNorm = norm,
            defaultNorm = defaultNorm,
            usesExposureStops = usesExposureStops,
            locale = locale,
            dialogSession = dialogSession,
            onDismiss = { dialogOpen = false },
            onApplyNorm = { next -> dialogOpen = false; applyNorm(next) },
        )
    }
}

@Composable
private fun CoordinateInputDialog(
    title: String,
    initialText: String,
    currentNorm: Double,
    defaultNorm: Double,
    usesExposureStops: Boolean,
    locale: Locale,
    dialogSession: Any,
    onDismiss: () -> Unit,
    onApplyNorm: (Double) -> Unit,
) {
    val liveSession by rememberUpdatedState(dialogSession)
    var inputText by remember(dialogSession) { mutableStateOf(initialText) }
    val range = if (usesExposureStops) -8.0..8.0 else 0.0..255.0
    val step = if (usesExposureStops) 0.01f else 1f
    val baselineVal = if (usesExposureStops) ToneCurveCoordinates.hdrEvFromNorm(defaultNorm).toFloat()
    else ToneCurveCoordinates.sdrByteFromNorm(defaultNorm).toFloat()

    val parsedNorm: Double? = parseAdjustmentNumber(inputText, locale)
        ?.takeIf { it.isFinite() && it in range }
        ?.let { raw ->
            val displayedParsed = parseAdjustmentNumber(initialText, locale)
            if (displayedParsed != null && abs(raw - displayedParsed) < 1e-9) currentNorm
            else if (usesExposureStops) ToneCurveCoordinates.normFromHdrEv(raw)
            else ToneCurveCoordinates.normFromSdrByte(raw.roundToInt().toDouble())
        }

    val helpText = stringResource(
        R.string.editor_numeric_help,
        formatAdjustment(baselineVal, step, locale),
        formatAdjustment(range.start.toFloat(), step, locale),
        formatAdjustment(range.endInclusive.toFloat(), step, locale),
        formatAdjustmentStep(step, locale),
    )

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = {
            Column(Modifier.imePadding().verticalScroll(rememberScrollState())) {
                Text(helpText, style = MaterialTheme.typography.bodySmall)
                OutlinedTextField(
                    value = inputText,
                    onValueChange = { inputText = it },
                    singleLine = true,
                    isError = parsedNorm == null,
                    keyboardOptions = KeyboardOptions(keyboardType = if (usesExposureStops) KeyboardType.Decimal else KeyboardType.Number),
                    leadingIcon = if (usesExposureStops) ({
                        ToolIcon(AppIcons.Outlined.Exposure, R.string.adjustment_toggle_sign) {
                            val draft = inputText.trim()
                            inputText = if (draft.startsWith("-")) draft.removePrefix("-") else "-" + draft.removePrefix("+")
                        }
                    }) else null,
                    suffix = if (usesExposureStops) ({ Text("EV") }) else null,
                    supportingText = { if (parsedNorm == null) Text(stringResource(R.string.invalid_value)) },
                    modifier = Modifier
                        .fillMaxWidth()
                        .testTag("curve-coordinate-input")
                        .onKeyEvent { event ->
                            if (event.type != KeyEventType.KeyDown) return@onKeyEvent false
                            val dir = when (event.key) { Key.DirectionUp -> 1.0; Key.DirectionDown -> -1.0; else -> return@onKeyEvent false }
                            val cur = parseAdjustmentNumber(inputText, locale) ?: return@onKeyEvent false
                            if (usesExposureStops) {
                                val delta = if (event.isShiftPressed) 0.10 else 0.01
                                val nextEv = (cur + dir * delta).coerceIn(-8.0, 8.0)
                                inputText = ToneCurveCoordinates.formatHdrEv(ToneCurveCoordinates.normFromHdrEv(nextEv), false, locale)
                            } else {
                                val delta = if (event.isShiftPressed) 10 else 1
                                inputText = (cur.roundToInt() + (dir * delta).toInt()).coerceIn(0, 255).toString()
                            }
                            true
                        },
                )
            }
        },
        confirmButton = {
            TextButton(
                onClick = { if (liveSession === dialogSession && parsedNorm != null) onApplyNorm(parsedNorm) },
                enabled = parsedNorm != null,
                modifier = Modifier.testTag("curve-coordinate-apply"),
            ) { Text(stringResource(R.string.adjustment_apply)) }
        },
        dismissButton = { TextButton(onClick = onDismiss) { Text(stringResource(R.string.cancel)) } },
    )
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ReadOnlyCoordinateBox(
    horizontal: Boolean,
    hoverX: Double?,
    sampledCurve: List<ToneCurvePoint>,
    usesExposureStops: Boolean,
    modifier: Modifier = Modifier,
) {
    val locale = LocalConfiguration.current.locales[0]
    val title = stringResource(if (horizontal) R.string.curve_input_short else R.string.message_output)
    val valueSemanticsLabel = stringResource(R.string.curve_value_label, title)
    val tag = if (horizontal) "curve-x" else "curve-y"
    val readout = remember(hoverX, sampledCurve, horizontal, usesExposureStops, locale) {
        if (hoverX == null || !hoverX.isFinite()) "—" else {
            val clampedX = hoverX.coerceIn(0.0, 1.0)
            val norm = if (horizontal) clampedX else ToneCurveSampling.interpolateSampledY(sampledCurve, clampedX)
            if (usesExposureStops) ToneCurveCoordinates.formatHdrEv(norm, true, locale)
            else ToneCurveCoordinates.sdrByteFromNorm(norm).toString()
        }
    }
    val axValue = if (usesExposureStops && readout != "—") "$readout EV" else readout
    FlowRow(
        modifier
            .heightIn(min = 48.dp)
            .clip(FIELD_SHAPE)
            .background(Color.White.copy(alpha = 0.035f), FIELD_SHAPE)
            .border(1.dp, Color.White.copy(alpha = 0.07f), FIELD_SHAPE)
            .padding(horizontal = 10.dp, vertical = 8.dp)
            .testTag(tag)
            .semantics {
                contentDescription = valueSemanticsLabel
                stateDescription = axValue
                disabled()
            },
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalArrangement = Arrangement.Center,
    ) {
        Text(title, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.6f))
        Spacer(Modifier.width(6.dp))
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(3.dp)) {
            Text(
                readout,
                fontFamily = FontFamily.Monospace,
                fontWeight = FontWeight.SemiBold,
                style = MaterialTheme.typography.bodyMedium.copy(fontFeatureSettings = "tnum"),
                color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.52f),
            )
            if (usesExposureStops) {
                Text("EV", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.45f), modifier = Modifier.clearAndSetSemantics { })
            }
        }
    }
}

/** 白色点曲线专属控件（预设下拉 + “仅作用于明度”开关；单行放不下或大字号时自动分行且不截断）。 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun ToneCurveRgbExtras(
    shape: ToneCurveShape,
    legacyPercent: Double,
    applyToLuminosity: Boolean,
    usesExposureStops: Boolean,
    enabled: Boolean,
    onSelectPreset: (ToneCurvePointPreset) -> Unit,
    onToggleLuminosity: (Boolean) -> Unit,
    modifier: Modifier = Modifier,
) {
    val detected = remember(shape, legacyPercent) { ToneCurvePointPreset.detect(shape, legacyPercent) }

    @Composable
    fun LuminositySwitchRow(fillWidth: Boolean) {
        FlowRow(
            (if (fillWidth) Modifier.fillMaxWidth() else Modifier).heightIn(min = 48.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalArrangement = Arrangement.Center,
        ) {
            Text(stringResource(R.string.curve_luminosity_only), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurface, modifier = Modifier.align(Alignment.CenterVertically).padding(end = 8.dp))
            Switch(checked = applyToLuminosity, onCheckedChange = onToggleLuminosity, enabled = enabled, modifier = Modifier.align(Alignment.CenterVertically).testTag("curve-luminosity-only"))
        }
    }

    if (usesExposureStops) {
        LuminositySwitchRow(fillWidth = true)
        return
    }

    val pointCurveLabel = stringResource(R.string.curve_point_mode)
    val largeFont = LocalDensity.current.fontScale >= 1.35f
    AdaptiveInlineOrStackedRow(
        forceStack = largeFont,
        inlineLeft = { ToneCurvePresetDropdown(detected = detected, enabled = enabled, onSelectPreset = onSelectPreset) },
        inlineRight = { LuminositySwitchRow(fillWidth = false) },
        stacked = {
            Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                FlowRow(Modifier.fillMaxWidth().heightIn(min = 48.dp), horizontalArrangement = Arrangement.SpaceBetween, verticalArrangement = Arrangement.Center) {
                    Text(pointCurveLabel, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.align(Alignment.CenterVertically).padding(end = 8.dp))
                    ToneCurvePresetDropdown(detected = detected, enabled = enabled, onSelectPreset = onSelectPreset)
                }
                LuminositySwitchRow(fillWidth = true)
            }
        },
        modifier = modifier.fillMaxWidth(),
    )
}

@Composable
private fun ToneCurvePresetDropdown(
    detected: ToneCurvePointPreset,
    enabled: Boolean,
    onSelectPreset: (ToneCurvePointPreset) -> Unit,
) {
    var presetMenuOpen by remember { mutableStateOf(false) }

    @Composable
    fun presetTitle(preset: ToneCurvePointPreset): String = stringResource(
        when (preset) {
            ToneCurvePointPreset.LINEAR -> R.string.curve_preset_linear
            ToneCurvePointPreset.MEDIUM_CONTRAST -> R.string.curve_preset_medium_contrast
            ToneCurvePointPreset.STRONG_CONTRAST -> R.string.curve_preset_strong_contrast
            ToneCurvePointPreset.CUSTOM -> R.string.curve_preset_custom
        },
    )

    val currentPresetTitle = presetTitle(detected)
    val pointCurveLabel = stringResource(R.string.curve_point_mode)

    Box {
        Row(
            Modifier
                .widthIn(min = 48.dp)
                .heightIn(min = 48.dp)
                .clip(RoundedCornerShape(8.dp))
                .background(Color.White.copy(alpha = 0.06f), RoundedCornerShape(8.dp))
                .border(1.dp, Color.White.copy(alpha = 0.12f), RoundedCornerShape(8.dp))
                .clickable(enabled = enabled, role = Role.DropdownList) { presetMenuOpen = true }
                .padding(horizontal = 12.dp, vertical = 10.dp)
                .testTag("curve-preset")
                .semantics {
                    contentDescription = pointCurveLabel
                    stateDescription = currentPresetTitle
                    if (!enabled) disabled()
                },
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(4.dp),
        ) {
            Text(currentPresetTitle, style = MaterialTheme.typography.bodySmall, fontWeight = FontWeight.Medium, color = MaterialTheme.colorScheme.onSurface)
            Icon(Icons.Outlined.KeyboardArrowDown, contentDescription = null, tint = MaterialTheme.colorScheme.onSurfaceVariant, modifier = Modifier.size(16.dp))
        }
        DropdownMenu(expanded = presetMenuOpen, onDismissRequest = { presetMenuOpen = false }) {
            ToneCurvePointPreset.selectableEntries.forEach { preset ->
                DropdownMenuItem(
                    text = { Text(presetTitle(preset)) },
                    leadingIcon = if (detected == preset) ({ Icon(Icons.Outlined.Check, contentDescription = null, modifier = Modifier.size(18.dp)) }) else null,
                    onClick = { presetMenuOpen = false; onSelectPreset(preset) },
                    modifier = Modifier.testTag("curve-preset-${preset.name.lowercase()}"),
                )
            }
            if (detected == ToneCurvePointPreset.CUSTOM) {
                HorizontalDivider()
                DropdownMenuItem(
                    text = { Text(presetTitle(ToneCurvePointPreset.CUSTOM)) },
                    leadingIcon = { Icon(Icons.Outlined.Check, contentDescription = null, modifier = Modifier.size(18.dp)) },
                    enabled = false,
                    onClick = {},
                    modifier = Modifier.testTag("curve-preset-custom"),
                )
            }
        }
    }
}

@Composable
private fun AdaptiveInlineOrStackedRow(
    forceStack: Boolean,
    inlineLeft: @Composable () -> Unit,
    inlineRight: @Composable () -> Unit,
    stacked: @Composable () -> Unit,
    modifier: Modifier = Modifier,
) {
    val gapPx = with(LocalDensity.current) { 12.dp.roundToPx() }
    SubcomposeLayout(modifier) { constraints ->
        val maxW = constraints.maxWidth
        if (!forceStack && maxW != Constraints.Infinity) {
            val unbounded = Constraints(maxWidth = Constraints.Infinity, maxHeight = constraints.maxHeight)
            val leftP = subcompose("left", inlineLeft).map { it.measure(unbounded) }
            val rightP = subcompose("right", inlineRight).map { it.measure(unbounded) }
            val leftW = leftP.maxOfOrNull { it.width } ?: 0
            val rightW = rightP.maxOfOrNull { it.width } ?: 0
            if (leftW + gapPx + rightW <= maxW) {
                val rowH = maxOf(leftP.maxOfOrNull { it.height } ?: 0, rightP.maxOfOrNull { it.height } ?: 0)
                return@SubcomposeLayout layout(maxW, rowH) {
                    leftP.forEach { it.placeRelative(0, (rowH - it.height) / 2) }
                    rightP.forEach { it.placeRelative(maxW - it.width, (rowH - it.height) / 2) }
                }
            }
        }
        val stackedP = subcompose("stacked", stacked).map { it.measure(constraints.copy(minWidth = 0, minHeight = 0)) }
        val h = stackedP.sumOf { it.height }
        val w = if (maxW == Constraints.Infinity) (stackedP.maxOfOrNull { it.width } ?: 0) else maxW
        layout(w, h) {
            var y = 0
            stackedP.forEach { it.placeRelative(0, y); y += it.height }
        }
    }
}

/** 局部蒙版内的同款正方形白色点曲线组件（无顶栏通道图标，去掉旧“开关”，直线即无曲线，带直方图背景与 0–255 输入/输出）。 */
@Composable
internal fun LocalMaskToneCurveEditor(
    layerId: String,
    curve: LocalMaskToneCurve,
    enabled: Boolean,
    histogram: RgbHistogram? = null,
    onChange: (LocalMaskToneCurve, Boolean) -> Unit,
    modifier: Modifier = Modifier,
) {
    val fine = LocalAdjustmentFine.current
    val cancel = LocalAdjustmentCancellation.current
    val scopeKey = "${LocalAdjustmentSession.current?.toString().orEmpty()}.localMask.$layerId"
    val shape = remember(curve) { curve.asShape() }
    val isModified = !curve.isIdentity

    var selectedPointIndex by rememberSaveable(scopeKey) { mutableIntStateOf(-1) }
    var hoverX by remember(scopeKey) { mutableStateOf<Double?>(null) }

    LaunchedEffect(curve) {
        if (curve.isIdentity || selectedPointIndex >= shape.points.size) {
            selectedPointIndex = -1
        }
    }

    val curveSettings = remember(curve) {
        ToneCurveSettings(mode = curve.mode, points = if (curve.mode == ToneCurveMode.CUSTOM) curve.points else emptyList())
    }
    val sampled = remember(curveSettings) {
        sampleCurveSafe(curveSettings, ToneCurveChannel.RGB, false, 0.0, false, 257)
    }

    fun applyShape(nextShape: ToneCurveShape, dragging: Boolean) {
        val collapse = !dragging && (nextShape.mode == ToneCurveMode.LEGACY || (nextShape.points.size <= 2 && nextShape.isIdentity))
        val nextMaskCurve = if (collapse || nextShape.mode == ToneCurveMode.LEGACY) LocalMaskToneCurve()
        else LocalMaskToneCurve(ToneCurveMode.CUSTOM, nextShape.points)
        onChange(nextMaskCurve, dragging)
    }

    val viewportMetrics = LocalEditorViewportMetrics.current
    val fontScale = LocalDensity.current.fontScale
    BoxWithConstraints(modifier.fillMaxWidth().padding(horizontal = 4.dp).testTag("local-mask-curve-editor")) {
        val graphSideValue = editorLocalMaskCurveGraphSide(
            availableWidth = maxWidth.value,
            editorHeight = viewportMetrics.heightDp,
            fontScale = fontScale,
            sideDock = viewportMetrics.sideDock,
        )
        val graphSide = graphSideValue.dp
        val coordWidth = (maxWidth.value - 8f).coerceAtMost(340f).coerceAtLeast(graphSideValue).dp
        Column(Modifier.fillMaxWidth(), horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(8.dp)) {
            CurveCanvas(
                value = curveSettings,
                selectedPoint = selectedPointIndex.takeIf { it >= 0 },
                onSelectPoint = { selectedPointIndex = it ?: -1 },
                scopeKey = scopeKey,
                enabled = enabled,
                modifier = Modifier.size(graphSide),
                channel = ToneCurveChannel.RGB,
                showSplitMarkers = false,
                allowsPointEditing = true,
                allowsParametricEditing = false,
                fine = fine,
                usesExposureStops = false,
                legacyPercent = 0.0,
                histogram = histogram,
                hoverX = hoverX,
                onHoverXChange = { hoverX = it },
                pointMenuActions = ToneCurvePointMenuActions(
                    canResetChannel = { isModified },
                    onResetChannel = { if (enabled && isModified) { selectedPointIndex = -1; onChange(LocalMaskToneCurve(), false) } },
                ),
                onCommitPointEdit = { next, _, dragging -> applyShape(next.master, dragging) },
                onCancelEdit = { restore, _ -> cancel { applyShape(restore.master, false) } },
            )
            ToneCurveCoordinateBar(
                shape = shape,
                selectedPoint = selectedPointIndex.takeIf { it >= 0 },
                hoverX = hoverX,
                sampledCurve = sampled,
                enabled = enabled,
                usesExposureStops = false,
                hasActiveLegacySCurve = false,
                scopeKey = scopeKey,
                onUpdateShape = { updated -> applyShape(updated, false) },
                modifier = Modifier.width(coordWidth),
            )
        }
    }
}
