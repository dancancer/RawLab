package com.rawlab.android.editor.controls

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.CheckCircle
import androidx.compose.material.icons.outlined.Warning
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.onClick
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.settings.ImageMaskBrush
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.RasterMask
import com.rawlab.android.ui.AppIcons
import com.rawlab.android.ui.VisibilityIcons

/** 只管照片上的蒙版区域显示不显示，不影响调整效果。 */
@Composable
internal fun MaskOverlayToggle(visible: Boolean, enabled: Boolean, onToggle: () -> Unit) {
    val action = stringResource(R.string.mask_overlay_action)
    FilterChip(
        selected = visible,
        onClick = onToggle,
        enabled = enabled,
        label = { Text(stringResource(R.string.mask_overlay_toggle)) },
        leadingIcon = {
            Icon(if (visible) VisibilityIcons.On else VisibilityIcons.Off, null, Modifier.size(18.dp))
        },
        modifier = Modifier.testTag("mask.overlayToggle").semantics { onClick(label = action, action = null) },
    )
}

/** 启用或停用一个图层或组件的勾选按钮。[action] 说明点下去会怎样，读屏读的就是它。 */
@Composable
internal fun MaskEnabledButton(checked: Boolean, action: Int, enabled: Boolean, tag: String, onToggle: () -> Unit) {
    IconButton(onClick = onToggle, enabled = enabled, modifier = Modifier.testTag(tag)) {
        Icon(
            if (checked) Icons.Outlined.CheckCircle else AppIcons.Outlined.RadioButtonUnchecked,
            contentDescription = stringResource(action),
            tint = if (checked) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable
internal fun MaskLayerChip(
    layer: LocalMaskLayer,
    index: Int,
    selected: Boolean,
    enabled: Boolean,
    onSelect: () -> Unit,
    onToggleEnabled: () -> Unit,
    isolated: Boolean = false,
    dimmed: Boolean = false,
    canDuplicate: Boolean = true,
    onDuplicate: ((String, Boolean) -> Unit)? = null,
    onToggleIsolate: ((String) -> Unit)? = null,
) {
    var menuOpen by remember(layer.id) { mutableStateOf(false) }
    val adjusted = !layer.adjustments.isDefault
    val adjustedLabel = stringResource(if (adjusted) R.string.hsl_adjusted else R.string.hsl_unadjusted)
    val status = if (isolated) {
        "${stringResource(R.string.mask_layer_show_only)}, $adjustedLabel"
    } else adjustedLabel
    val borderColor = when {
        isolated -> IsolationAccentColor
        selected -> MaterialTheme.colorScheme.primary
        else -> MaterialTheme.colorScheme.outlineVariant
    }
    Box {
        Surface(
            shape = RoundedCornerShape(10.dp),
            color = if (selected) MaterialTheme.colorScheme.primaryContainer else MaterialTheme.colorScheme.surfaceContainerHigh,
            border = BorderStroke(if (isolated) 1.5.dp else 1.dp, borderColor),
            modifier = if (dimmed) Modifier.alpha(0.55f) else Modifier,
        ) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                MaskEnabledButton(
                    checked = layer.enabled,
                    action = if (layer.enabled) R.string.mask_layer_disable else R.string.mask_layer_enable,
                    enabled = enabled,
                    tag = "mask.layerEnabled.$index",
                    onToggle = onToggleEnabled,
                )
                Row(
                    Modifier
                        .combinedClickable(
                            enabled = enabled,
                            role = Role.Tab,
                            onClick = onSelect,
                            onLongClick = if (onDuplicate != null && onToggleIsolate != null) ({ menuOpen = true }) else null,
                        )
                        .semantics {
                            this.selected = selected
                            stateDescription = status
                        }
                        .testTag("mask.layerChip.$index")
                        .heightIn(min = 48.dp)
                        .padding(end = 12.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    if (isolated) {
                        Icon(
                            VisibilityIcons.On,
                            contentDescription = null,
                            modifier = Modifier.size(14.dp).testTag("mask.layerIsolated.$index"),
                            tint = IsolationAccentColor,
                        )
                    }
                    if (adjusted) {
                        Icon(AppIcons.Outlined.Tune, null, Modifier.size(13.dp), tint = MaterialTheme.colorScheme.primary)
                    }
                    Text(
                        layer.name.ifBlank { stringResource(R.string.mask_layer_default_name, index + 1) },
                        style = MaterialTheme.typography.labelMedium,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        color = if (layer.enabled || isolated) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }
        }
        if (onDuplicate != null && onToggleIsolate != null) {
            MaskLayerActionsDropdownMenu(
                expanded = menuOpen,
                onDismissRequest = { menuOpen = false },
                layerId = layer.id,
                canDuplicate = canDuplicate,
                isIsolated = isolated,
                onDuplicate = onDuplicate,
                onToggleIsolate = onToggleIsolate,
                tagPrefix = "mask.chipAction.$index",
            )
        }
    }
}

@Composable
internal fun MaskLayerDisabledNotice(enabled: Boolean, onEnable: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().testTag("mask.layerDisabledNotice"),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Icon(Icons.Outlined.Warning, null, Modifier.size(18.dp))
        Text(stringResource(R.string.mask_layer_disabled_notice), Modifier.weight(1f), style = MaterialTheme.typography.bodySmall)
        FilledTonalButton(onClick = onEnable, enabled = enabled, modifier = Modifier.testTag("mask.layerDisabledEnable")) {
            Text(stringResource(R.string.mask_layer_disabled_enable))
        }
    }
}

/** 选中手动画笔时擦除碰不到识别出的选区，看上去像没反应，所以要说明。 */
@Composable
internal fun BrushEraseHint() {
    Text(
        stringResource(R.string.mask_brush_erase_hint),
        Modifier.testTag("mask.brush.eraseHint"),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
}

/** 图像蒙版自己的选项。画笔选项由面板接在后面，与画笔选区共用。 */
@Composable
internal fun ImageMaskControls(
    raster: RasterMask,
    draft: AdjustmentDraft,
    layerId: String,
    enabled: Boolean,
    onFeather: (Float, Boolean) -> Unit,
) {
    val masks = draft.value.localMasks
    val full = remember(masks, layerId, draft.brushErase) { ImageMaskBrush.begin(masks, layerId, draft.brushErase) == null }
    // 名称在一些语言里较长，放不进紧凑行的名称列，所以单独占一行。
    CompositionLocalProvider(LocalCompactAdjustmentRows provides false) {
        NumericControl(
            R.string.mask_raster_feather, raster.feather, 0f..RasterMask.MAX_FEATHER, "%", enabled,
            onFeather, { onFeather(0f, false) },
        )
    }
    Text(stringResource(R.string.mask_raster_edit_title), style = MaterialTheme.typography.titleSmall)
    Text(
        stringResource(R.string.mask_raster_edit_hint),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
    if (full) {
        Row(
            Modifier.testTag("mask.rasterBrushFull"),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Icon(Icons.Outlined.Warning, null, Modifier.size(18.dp))
            Text(stringResource(R.string.mask_raster_brush_full), style = MaterialTheme.typography.bodySmall)
        }
    }
}
