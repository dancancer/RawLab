package com.rawlab.android.editor.controls

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Delete
import androidx.compose.material3.*
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.settings.*

@Composable
internal fun SpotHealControls(
    draft: AdjustmentDraft,
    enabled: Boolean,
    onUpdateDraft: (AdjustmentDraft, Boolean) -> Unit,
) {
    val items = draft.value.spotHeal.items
    val activeItem = items.firstOrNull { it.id == draft.activeSpotHealId } ?: items.firstOrNull()

    fun updateActiveOrTool(
        interactive: Boolean = false,
        mode: String = draft.spotHealMode,
        shape: String = draft.spotHealShape,
        sourceMode: String = draft.spotHealSourceMode,
        radius: Float = draft.spotHealRadius,
        feather: Float = draft.spotHealFeather,
        opacity: Float = draft.spotHealOpacity,
        applyToActive: Boolean = false,
        activeEnabled: Boolean = activeItem?.enabled ?: true,
    ) {
        val nextDraftBase = if (applyToActive && activeItem != null) {
            val nextMode = runCatching { SpotHealMode.fromWire(mode) }.getOrDefault(activeItem.mode)
            val nextSrcMode = runCatching { SpotHealSourceMode.fromWire(sourceMode) }.getOrDefault(activeItem.sourceMode)
            val nextSource = when (nextSrcMode) {
                SpotHealSourceMode.AUTO -> null
                SpotHealSourceMode.MANUAL -> activeItem.source ?: MaskPoint(
                    (activeItem.target.x + 0.08f).coerceIn(0.02f, 0.98f),
                    (activeItem.target.y - 0.05f).coerceIn(0.02f, 0.98f),
                )
            }
            val nextItems = items.map {
                if (it.id != activeItem.id) it else it.copy(
                    mode = nextMode,
                    sourceMode = nextSrcMode,
                    enabled = activeEnabled,
                    radius = radius.coerceIn(0.0005f, 0.25f),
                    feather = feather.coerceIn(0f, 100f),
                    opacity = opacity.coerceIn(0f, 100f),
                    source = nextSource,
                )
            }
            draft.update(draft.value.copy(spotHeal = SpotHealSettings(nextItems)), interactive)
        } else {
            draft
        }
        onUpdateDraft(
            nextDraftBase.withSpotHealWorkspace(
                activeId = activeItem?.id,
                mode = mode,
                shape = shape,
                sourceMode = sourceMode,
                radius = radius,
                feather = feather,
                opacity = opacity,
            ),
            interactive,
        )
    }

    Column(
        Modifier.fillMaxWidth().padding(horizontal = 8.dp).testTag("spot-heal-controls"),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        // Mode: Heal / Clone & Shape: Circle / Stroke
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            SpotHealMode.entries.forEach { m ->
                FilterChip(
                    selected = (activeItem?.mode?.wireValue ?: draft.spotHealMode) == m.wireValue,
                    onClick = {
                        updateActiveOrTool(mode = m.wireValue, applyToActive = activeItem != null)
                    },
                    enabled = enabled,
                    label = {
                        Text(
                            stringResource(if (m == SpotHealMode.HEAL) R.string.spot_heal_mode_heal else R.string.spot_heal_mode_clone),
                            style = MaterialTheme.typography.labelSmall,
                        )
                    },
                    modifier = Modifier.testTag("spot.mode.${m.wireValue}"),
                )
            }
            Spacer(Modifier.weight(1f))
            SpotHealShape.entries.forEach { s ->
                FilterChip(
                    selected = draft.spotHealShape == s.wireValue,
                    onClick = { updateActiveOrTool(shape = s.wireValue, applyToActive = false) },
                    enabled = enabled,
                    label = {
                        Text(
                            stringResource(if (s == SpotHealShape.CIRCLE) R.string.spot_heal_shape_circle else R.string.spot_heal_shape_stroke),
                            style = MaterialTheme.typography.labelSmall,
                        )
                    },
                    modifier = Modifier.testTag("spot.shape.${s.wireValue}"),
                )
            }
        }

        // Source Mode: Auto / Manual
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp), verticalAlignment = Alignment.CenterVertically) {
            SpotHealSourceMode.entries.forEach { sm ->
                FilterChip(
                    selected = (activeItem?.sourceMode?.wireValue ?: draft.spotHealSourceMode) == sm.wireValue,
                    onClick = {
                        updateActiveOrTool(sourceMode = sm.wireValue, applyToActive = activeItem != null)
                    },
                    enabled = enabled,
                    label = {
                        Text(
                            stringResource(if (sm == SpotHealSourceMode.AUTO) R.string.spot_heal_source_auto else R.string.spot_heal_source_manual),
                            style = MaterialTheme.typography.labelSmall,
                        )
                    },
                    modifier = Modifier.testTag("spot.source.${sm.wireValue}"),
                )
            }
            Spacer(Modifier.weight(1f))
            if (activeItem != null) {
                IconButton(
                    onClick = {
                        val remaining = items.filterNot { it.id == activeItem.id }
                        val nextSel = remaining.lastOrNull()
                        val nextDraft = draft.update(draft.value.copy(spotHeal = SpotHealSettings(remaining)), false)
                            .withSpotHealWorkspace(
                                activeId = nextSel?.id,
                                mode = nextSel?.mode?.wireValue ?: draft.spotHealMode,
                                shape = draft.spotHealShape,
                                sourceMode = nextSel?.sourceMode?.wireValue ?: draft.spotHealSourceMode,
                                radius = nextSel?.radius ?: draft.spotHealRadius,
                                feather = nextSel?.feather ?: draft.spotHealFeather,
                                opacity = nextSel?.opacity ?: draft.spotHealOpacity,
                            )
                        onUpdateDraft(nextDraft, false)
                    },
                    enabled = enabled,
                    modifier = Modifier.size(36.dp).testTag("spot.delete"),
                ) { Icon(Icons.Outlined.Delete, stringResource(R.string.mask_delete)) }
            }
        }

        val currentRadiusPct = ((activeItem?.radius ?: draft.spotHealRadius) * 100f).coerceIn(0.05f, 25f)
        val currentFeather = activeItem?.feather ?: draft.spotHealFeather
        val currentOpacity = activeItem?.opacity ?: draft.spotHealOpacity

        CompositionLocalProvider(LocalCompactAdjustmentRows provides true) {
            NumericControl(
                R.string.mask_brush_size,
                currentRadiusPct,
                0.05f..25f,
                "%",
                enabled,
                { value, dragging ->
                    updateActiveOrTool(
                        interactive = dragging,
                        radius = (value / 100f).coerceIn(0.0005f, 0.25f),
                        applyToActive = activeItem != null,
                    )
                },
                { updateActiveOrTool(radius = 0.03f, applyToActive = activeItem != null) },
                defaultValue = 3f,
                stepOverride = 0.05f,
            )
            NumericControl(
                R.string.mask_feather,
                currentFeather,
                0f..100f,
                "%",
                enabled,
                { value, dragging ->
                    updateActiveOrTool(interactive = dragging, feather = value, applyToActive = activeItem != null)
                },
                { updateActiveOrTool(feather = 50f, applyToActive = activeItem != null) },
                defaultValue = 50f,
            )
            NumericControl(
                R.string.mask_opacity,
                currentOpacity,
                0f..100f,
                "%",
                enabled,
                { value, dragging ->
                    updateActiveOrTool(interactive = dragging, opacity = value, applyToActive = activeItem != null)
                },
                { updateActiveOrTool(opacity = 100f, applyToActive = activeItem != null) },
                defaultValue = 100f,
            )
        }

        if (items.isEmpty()) {
            Text(
                stringResource(R.string.spot_heal_empty_hint),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 4.dp),
            )
        } else {
            LazyRow(horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.fillMaxWidth().testTag("spot.itemStrip")) {
                itemsIndexed(items, key = { _, item -> item.id }) { idx, item ->
                    val selected = item.id == activeItem?.id
                    FilterChip(
                        selected = selected,
                        onClick = {
                            onUpdateDraft(
                                draft.withSpotHealWorkspace(
                                    activeId = item.id,
                                    mode = item.mode.wireValue,
                                    shape = item.shape.wireValue,
                                    sourceMode = item.sourceMode.wireValue,
                                    radius = item.radius,
                                    feather = item.feather,
                                    opacity = item.opacity,
                                ),
                                false,
                            )
                        },
                        enabled = enabled,
                        label = {
                            Text(
                                "#${idx + 1} ${if (item.mode == SpotHealMode.HEAL) stringResource(R.string.spot_heal_mode_heal) else stringResource(R.string.spot_heal_mode_clone)}",
                                style = MaterialTheme.typography.labelSmall,
                            )
                        },
                        modifier = Modifier.testTag("spot.itemChip.$idx"),
                    )
                }
            }
        }
    }
}
