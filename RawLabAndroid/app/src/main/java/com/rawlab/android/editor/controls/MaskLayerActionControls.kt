package com.rawlab.android.editor.controls

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Check
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.ui.AppIcons
import com.rawlab.android.ui.VisibilityIcons

internal val IsolationAccentColor = Color(0xFFD97706)
private val IsolationBannerBackground = Color(0xFFF59E0B).copy(alpha = 0.14f)
private val IsolationBannerBorder = Color(0xFFF59E0B).copy(alpha = 0.45f)

/** 挂在 [SubjectMaskActions] 上的图层菜单与「只看这一层」动作。 */
data class MaskLayerActions(
    val isolatedLayerId: String? = null,
    val duplicate: (layerId: String, invert: Boolean) -> Unit = { _, _ -> },
    val toggleIsolate: (layerId: String) -> Unit = {},
    val clearIsolate: () -> Unit = {},
)

/** 「只看这一层」开启时显示在图层列表上方的提示条，不占用照片画布高度。 */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun MaskLayerIsolationBanner(
    layerName: String,
    enabled: Boolean,
    onShowAll: () -> Unit,
) {
    Surface(
        shape = RoundedCornerShape(8.dp),
        color = IsolationBannerBackground,
        border = BorderStroke(1.dp, IsolationBannerBorder),
        modifier = Modifier.fillMaxWidth().testTag("mask.isolate.banner"),
    ) {
        FlowRow(
            modifier = Modifier.fillMaxWidth().padding(start = 10.dp, end = 4.dp, top = 2.dp, bottom = 2.dp),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalArrangement = Arrangement.spacedBy(2.dp),
        ) {
            Row(
                modifier = Modifier.align(Alignment.CenterVertically).padding(vertical = 6.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                Icon(
                    VisibilityIcons.On,
                    contentDescription = null,
                    modifier = Modifier.size(16.dp),
                    tint = IsolationAccentColor,
                )
                Text(
                    text = stringResource(R.string.mask_layer_showing_only, layerName),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurface,
                    modifier = Modifier.semantics { liveRegion = LiveRegionMode.Polite },
                )
            }
            TextButton(
                onClick = onShowAll,
                enabled = enabled,
                contentPadding = PaddingValues(horizontal = 10.dp, vertical = 4.dp),
                modifier = Modifier.align(Alignment.CenterVertically).testTag("mask.isolate.showAll"),
            ) {
                Text(stringResource(R.string.mask_layer_show_all), style = MaterialTheme.typography.labelMedium)
            }
        }
    }
}

/** 图层行「⋯」菜单与长按图层筹码共用的下拉菜单。 */
@Composable
internal fun MaskLayerActionsDropdownMenu(
    expanded: Boolean,
    onDismissRequest: () -> Unit,
    layerId: String,
    canDuplicate: Boolean,
    isIsolated: Boolean,
    onDuplicate: (String, Boolean) -> Unit,
    onToggleIsolate: (String) -> Unit,
    tagPrefix: String = "mask.action",
) {
    DropdownMenu(expanded = expanded, onDismissRequest = onDismissRequest) {
        DropdownMenuItem(
            text = { Text(stringResource(R.string.mask_layer_duplicate)) },
            enabled = canDuplicate,
            onClick = {
                onDismissRequest()
                onDuplicate(layerId, false)
            },
            modifier = Modifier.testTag("$tagPrefix.duplicate"),
        )
        DropdownMenuItem(
            text = { Text(stringResource(R.string.mask_layer_duplicate_invert)) },
            enabled = canDuplicate,
            onClick = {
                onDismissRequest()
                onDuplicate(layerId, true)
            },
            modifier = Modifier.testTag("$tagPrefix.duplicateInvert"),
        )
        HorizontalDivider()
        DropdownMenuItem(
            text = { Text(stringResource(R.string.mask_layer_show_only)) },
            leadingIcon = if (isIsolated) ({ Icon(Icons.Outlined.Check, contentDescription = null) }) else null,
            onClick = {
                onDismissRequest()
                onToggleIsolate(layerId)
            },
            modifier = Modifier.testTag("$tagPrefix.isolate").semantics { selected = isIsolated },
        )
    }
}

/** 图层控制行最右的「⋯」更多图层操作按钮与下拉菜单。 */
@Composable
internal fun MaskLayerMoreActionsButton(
    layerId: String,
    enabled: Boolean,
    canDuplicate: Boolean,
    isIsolated: Boolean,
    onDuplicate: (String, Boolean) -> Unit,
    onToggleIsolate: (String) -> Unit,
) {
    var moreMenuOpen by remember(layerId) { mutableStateOf(false) }
    Box {
        IconButton(
            onClick = { moreMenuOpen = true },
            enabled = enabled,
            modifier = Modifier.testTag("mask.moreActions"),
        ) {
            Icon(
                AppIcons.Outlined.MoreHoriz,
                contentDescription = stringResource(R.string.mask_layer_more_actions),
            )
        }
        MaskLayerActionsDropdownMenu(
            expanded = moreMenuOpen,
            onDismissRequest = { moreMenuOpen = false },
            layerId = layerId,
            canDuplicate = canDuplicate,
            isIsolated = isIsolated,
            onDuplicate = onDuplicate,
            onToggleIsolate = onToggleIsolate,
        )
    }
}
