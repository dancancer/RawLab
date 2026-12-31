package com.rawlab.android.editor.ui

import com.rawlab.android.ui.AppIcons

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.selection.selectable
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.*
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.*
import androidx.compose.ui.unit.dp
import kotlin.math.abs
import com.rawlab.android.R
import com.rawlab.android.editor.*
import com.rawlab.android.editor.controls.AdjustmentScale
import com.rawlab.android.editor.controls.formatAdjustment
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.canonicalZero
import com.rawlab.android.settings.editingBlackPoint
import com.rawlab.android.settings.editingClarity
import com.rawlab.android.settings.editingDehaze
import com.rawlab.android.settings.editingSharpening
import com.rawlab.android.settings.editingWhitePoint
import com.rawlab.android.settings.editingVibrance
import com.rawlab.android.settings.editingCurve
import com.rawlab.android.settings.editingCurveStrength

internal val editorToolOrder = EditorAdjustmentGroup.entries.flatMap(EditorAdjustmentRules::tools)

internal val editorToolTitles = listOf(R.string.film, R.string.strength, R.string.exposure, R.string.highlights,
    R.string.shadows, R.string.contrast, R.string.curve_title, R.string.saturation, R.string.white_balance,
    R.string.tint, R.string.sharpening, R.string.denoise, R.string.vignette, R.string.grain, R.string.hsl,
    R.string.master_recipes, R.string.info_lens, R.string.geometry, R.string.black_point, R.string.white_point, R.string.vibrance, R.string.color_grading, R.string.clarity, R.string.dehaze,
    R.string.hdr_peak_limit, R.string.hdr_sdr_exposure, R.string.hdr_sdr_contrast, R.string.hdr_sdr_saturation, R.string.texture,
    R.string.point_color, R.string.selective_color, R.string.bw_enabled, R.string.camera_calibration,
    R.string.local_masks, R.string.spot_heal, R.string.halation_amount, R.string.bloom_amount,
    R.string.capture_sharpening)

internal val editorToolIcons: List<ImageVector> get() = listOf(AppIcons.Outlined.PhotoFilter, AppIcons.Outlined.Tune,
    AppIcons.Outlined.Exposure, AppIcons.Outlined.WbSunny, AppIcons.Outlined.DarkMode, AppIcons.Outlined.Contrast,
    AppIcons.Outlined.SsidChart, AppIcons.Outlined.WaterDrop, AppIcons.Outlined.Thermostat, AppIcons.Outlined.Palette,
    AppIcons.Outlined.Deblur, AppIcons.Outlined.BlurOff, AppIcons.Outlined.Circle, AppIcons.Outlined.Grain,
    AppIcons.Outlined.ColorLens, AppIcons.Outlined.Layers, AppIcons.Outlined.CenterFocusStrong, AppIcons.Outlined.CropRotate, AppIcons.Filled.Circle, AppIcons.Outlined.RadioButtonUnchecked, AppIcons.Filled.WaterDrop, AppIcons.Outlined.Palette, AppIcons.Outlined.Tonality, AppIcons.Outlined.Cloud,
    AppIcons.Outlined.BrightnessHigh, AppIcons.Outlined.BrightnessMedium, AppIcons.Outlined.Brightness6, AppIcons.Outlined.Opacity, AppIcons.Outlined.GridView,
    AppIcons.Outlined.Colorize, AppIcons.Outlined.FilterList, AppIcons.Outlined.FilterBAndW, AppIcons.Outlined.PhotoCamera,
    AppIcons.Outlined.Brush, AppIcons.Outlined.Healing, AppIcons.Outlined.Halation, AppIcons.Outlined.Bloom,
    AppIcons.Outlined.AutoFixHigh)

internal fun whiteBalanceChanged(edits: EditSettings, shotTemperature: Float?, shotTint: Float?): Boolean {
    val temperature = shotTemperature ?: edits.temperature
    val tint = if (edits.isLegacyMasterRecipe) 0f else shotTint ?: edits.tint
    return abs(edits.temperature - temperature) > .0001f || abs(edits.tint - tint) > .0001f
}

internal fun mobileEditorGroups(isHDREditing: Boolean) = listOf(EditorAdjustmentGroup.LOOKS, EditorAdjustmentGroup.LIGHT, EditorAdjustmentGroup.COLOR,
    EditorAdjustmentGroup.DETAIL, EditorAdjustmentGroup.GEOMETRY, EditorAdjustmentGroup.EFFECTS, EditorAdjustmentGroup.LOCAL) +
    if (isHDREditing) listOf(EditorAdjustmentGroup.HDR_RENDITION) else emptyList()
internal fun mobileEditorTools(group: EditorAdjustmentGroup): List<Int> = when (group) {
    EditorAdjustmentGroup.LOOKS -> listOf(0, 15)
    EditorAdjustmentGroup.LIGHT -> listOf(2, 5, 3, 4, 19, 18, 6)
    EditorAdjustmentGroup.COLOR -> listOf(8, 20, 7, 14, 29, 30, 31, 21, 32)
    EditorAdjustmentGroup.DETAIL -> listOf(37, 11, 10)
    else -> EditorAdjustmentRules.tools(group)
}

@Composable
internal fun EditorTool(
    state: EditorState,
    index: Int,
    selected: Boolean,
    navigationEnabled: Boolean = true,
    inlineLabels: Boolean = false,
    onUnavailableClick: ((String) -> Unit)? = null,
    onClick: () -> Unit,
) {
    val edits = state.visibleEdits
    val rawOnly = state.photo?.inputKind == PhotoInputKind.RAW
    val isV5RelativeWb = com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.usesRelativeSlider(edits, rawOnly)
    val scalar = when (index) {
        1 -> Triple(edits.strength * 100f, 100f, 0f..200f)
        2 -> Triple(edits.exposure, 0f, if (edits.isHDREditing) -4f..4f else -5f..5f)
        3 -> Triple((-edits.highlights * 100f).canonicalZero(), 0f, -100f..100f)
        4 -> Triple(edits.shadows * 100f, 0f, -100f..100f)
        5 -> Triple((edits.contrast - 1f) * 100f, 0f, -100f..100f)
        6 -> if (edits.editingCurve.mode == com.rawlab.android.settings.ToneCurveMode.LEGACY) Triple(edits.editingCurveStrength * 100f, 0f, -100f..100f) else null
        7 -> Triple((edits.saturation - 1f) * 100f, 0f, -100f..100f)
        9 -> if (isV5RelativeWb) Triple(com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.clampedTint(edits.tint), 0f, com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.tintFloatRange)
             else Triple(edits.tint, if (edits.isLegacyMasterRecipe) 0f else state.preview?.tint ?: edits.tint, -150f..150f)
        10 -> Triple(edits.editingSharpening * 100f, 0f, 0f..200f)
        18 -> Triple(edits.editingBlackPoint, 0f, -100f..100f)
        19 -> Triple(edits.editingWhitePoint, 0f, -100f..100f)
        20 -> Triple(edits.editingVibrance, 0f, -100f..100f)
        22 -> Triple(edits.editingClarity, 0f, -100f..100f)
        23 -> Triple(edits.editingDehaze, 0f, -100f..100f)
        28 -> Triple(edits.texture, 0f, -100f..100f)
        24 -> Triple(edits.hdr?.renditionSettings?.peakLimitEV ?: 0f, 0f, 0f..6f)
        25 -> Triple(edits.hdr?.renditionSettings?.sdrExposureEV ?: 0f, 0f, -4f..4f)
        26 -> Triple(edits.hdr?.renditionSettings?.sdrContrast ?: 0f, 0f, -100f..100f)
        27 -> Triple(edits.hdr?.renditionSettings?.sdrSaturation ?: 0f, 0f, -100f..100f)
        35 -> if (!edits.isHDREditing) Triple(edits.filmOptics.halationAmount, 0f, 0f..100f) else null
        36 -> if (!edits.isHDREditing) Triple(edits.filmOptics.bloomAmount, 0f, 0f..100f) else null
        else -> null
    }
    val changed = EditorAdjustmentRules.isModified(EditorResetScope.Tool(index), edits, state.resetContext())
    val primary = MaterialTheme.colorScheme.primary
    val muted = MaterialTheme.colorScheme.onSurfaceVariant
    val color = if (selected) primary else muted
    val number = scalar?.let { formatAdjustment(it.first, if (index == 2) .05f else if (index == 24 || index == 25) .1f else 1f) }
    val title = stringResource(editorToolTitles[index])
    val status = stringResource(if (changed) R.string.hsl_adjusted else R.string.hsl_unadjusted)
    val valueDescription = if (index == 8) {
        if (isV5RelativeWb) {
            val wb = com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance
            listOf(wb.formattedSlider(wb.sliderFromKelvin(edits.temperature)), wb.formattedSlider(wb.clampedTint(edits.tint))).joinToString(" · ")
        } else {
            listOf("${formatAdjustment(edits.temperature, 1f)} K", formatAdjustment(edits.tint, 1f)).joinToString(" · ")
        }
    } else number
    val unavailableReason = when {
        state.edits.isHDREditing && !EditorAdjustmentRules.supportsHDR(index) -> stringResource(R.string.tool_unavailable_hdr)
        index == 16 && state.photo?.isX3f == true && edits.x3fMode == com.rawlab.android.settings.X3fMode.NORMAL -> stringResource(R.string.lens_input_unsupported)
        index == 8 && !state.edits.isHDREditing && rawOnly && state.preview?.temperature?.isFinite() != true -> stringResource(R.string.tool_white_balance_unavailable)
        else -> null
    }
    val toolAvailable = (!state.edits.isHDREditing || EditorAdjustmentRules.supportsHDR(index)) &&
        (index != 16 || !(state.photo?.isX3f == true && edits.x3fMode == com.rawlab.android.settings.X3fMode.NORMAL))
    val selectable = Modifier.selectable(selected,
        enabled = navigationEnabled && state.controlsEnabled && toolAvailable,
        role = Role.Tab, onClick = onClick).testTag("editor-tool-$index").semantics(mergeDescendants = true) {
        contentDescription = title
        stateDescription = listOfNotNull(unavailableReason, valueDescription, status).joinToString(" · ")
    }
    val dimAlpha = if (navigationEnabled && state.controlsEnabled && !toolAvailable) 0.38f else 1f
    val showUnavailableOverlay = !toolAvailable && navigationEnabled && state.controlsEnabled &&
        unavailableReason != null && onUnavailableClick != null
    @Composable fun marker() {
        Box(Modifier.size(3.dp).testTag("editor-tool-marker-$index").background(if (changed) primary else Color.Transparent, CircleShape))
    }
    Box(Modifier.fillMaxWidth()) {
        if (inlineLabels) Row(selectable.alpha(dimAlpha).heightIn(min = 48.dp).padding(horizontal = 8.dp),
            verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            Icon(editorToolIcons[index], null, Modifier.size(18.dp).testTag("editor-tool-ring-$index"), tint = color)
            Text(title, Modifier.testTag("editor-tool-label-$index"), style = MaterialTheme.typography.labelMedium, color = color)
            marker()
        } else Column(selectable.alpha(dimAlpha).fillMaxWidth().heightIn(min = if (LocalDensity.current.fontScale > 1.3f) 68.dp else 52.dp).padding(horizontal = 1.dp, vertical = 2.dp),
            horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(3.dp)) {
            Icon(editorToolIcons[index], null, Modifier.size(22.dp).testTag("editor-tool-ring-$index"), tint = color)
            Text(title, Modifier.testTag("editor-tool-label-$index"), style = MaterialTheme.typography.labelSmall,
                color = color, textAlign = androidx.compose.ui.text.style.TextAlign.Center)
            marker()
        }
        if (showUnavailableOverlay) {
            Box(Modifier.matchParentSize().clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
            ) { onUnavailableClick!!(unavailableReason!!) }.clearAndSetSemantics { })
        }
    }
}

internal fun groupTitle(group: EditorAdjustmentGroup): Int = when (group) {
    EditorAdjustmentGroup.LOOKS -> R.string.editor_group_looks
    EditorAdjustmentGroup.LIGHT -> R.string.editor_group_light
    EditorAdjustmentGroup.COLOR -> R.string.editor_group_color
    EditorAdjustmentGroup.EFFECTS -> R.string.editor_group_effects
    EditorAdjustmentGroup.DETAIL -> R.string.editor_group_detail
    EditorAdjustmentGroup.GEOMETRY -> R.string.editor_group_geometry
    EditorAdjustmentGroup.LOCAL -> R.string.editor_group_local
    EditorAdjustmentGroup.HDR_RENDITION -> R.string.hdr_rendition
}

@Composable
internal fun EditorGroupStrip(state: EditorState, expanded: Boolean, tool: Int,
    compact: Boolean = false, list: LazyListState = rememberLazyListState(),
    navigationEnabled: Boolean = true, inlineLabels: Boolean = false,
    onUnavailableClick: ((String) -> Unit)? = null,
    modifier: Modifier = Modifier, select: (EditorAdjustmentGroup) -> Unit) {
    LazyRow(modifier.fillMaxWidth().testTag("editor-groups"), state = list, contentPadding = PaddingValues(horizontal = 8.dp),
        horizontalArrangement = Arrangement.spacedBy(0.dp)) {
        items(mobileEditorGroups(state.visibleEdits.isHDREditing), key = { it.id }) { group ->
            EditorGroupButton(state, group, expanded && EditorAdjustmentRules.groupFor(tool) == group,
                Modifier.widthIn(min = 48.dp), compact = true, navigationEnabled = navigationEnabled,
                inlineLabels = true, onUnavailableClick = onUnavailableClick) { select(group) }
        }
    }

}

@Composable
private fun EditorGroupButton(state: EditorState, group: EditorAdjustmentGroup, active: Boolean,
    modifier: Modifier, compact: Boolean, navigationEnabled: Boolean, inlineLabels: Boolean = false,
    onUnavailableClick: ((String) -> Unit)? = null, onClick: () -> Unit) {
    val title = stringResource(groupTitle(group))
    val changed = EditorAdjustmentRules.isModified(EditorResetScope.Group(group), state.visibleEdits, state.resetContext())
    val status = stringResource(if (changed) R.string.hsl_adjusted else R.string.hsl_unadjusted)
    val groupAvailable = !state.edits.isHDREditing || EditorAdjustmentRules.tools(group).any(EditorAdjustmentRules::supportsHDR)
    val unavailableReason = if (!groupAvailable) stringResource(R.string.tool_unavailable_hdr) else null
    val dimAlpha = if (navigationEnabled && state.controlsEnabled && !groupAvailable) 0.38f else 1f
    val showUnavailableOverlay = !groupAvailable && navigationEnabled && state.controlsEnabled &&
        unavailableReason != null && onUnavailableClick != null
    val tint = if (active) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant
    val selectable = modifier.selectable(active, enabled = state.controlsEnabled && navigationEnabled && groupAvailable, role = Role.Tab, onClick = onClick)
        .testTag("editor-group-${group.id}").semantics(mergeDescendants = true) {
            contentDescription = title
            stateDescription = listOfNotNull(unavailableReason, status).joinToString(" · ")
        }
    Box {
        Box(selectable.alpha(dimAlpha).heightIn(min = 48.dp)
            .padding(horizontal = 8.dp, vertical = 4.dp), contentAlignment = Alignment.Center) {
            Column(horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Text(title, Modifier.testTag("editor-group-label-${group.id}"), style = MaterialTheme.typography.labelMedium, color = tint)
                Box(Modifier.size(3.dp).background(if (changed) MaterialTheme.colorScheme.primary else Color.Transparent, CircleShape))
            }
        }
        if (showUnavailableOverlay) {
            Box(Modifier.matchParentSize().clickable(
                interactionSource = remember { MutableInteractionSource() },
                indication = null,
            ) { onUnavailableClick!!(unavailableReason!!) }.clearAndSetSemantics { })
        }
    }
}
