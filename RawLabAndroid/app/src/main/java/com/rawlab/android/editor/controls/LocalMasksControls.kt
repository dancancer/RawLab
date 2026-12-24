package com.rawlab.android.editor.controls

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.gestures.awaitEachGesture
import androidx.compose.foundation.gestures.awaitFirstDown
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.settings.*
import com.rawlab.android.ui.AppIcons
import kotlin.math.hypot

private enum class MaskAdjustmentSection(val labelRes: Int) { LIGHT(R.string.editor_group_light), COLOR(R.string.editor_group_color), CURVE(R.string.curve_title), DETAIL(R.string.editor_group_detail) }

@Composable
internal fun LocalMasksControls(
    draft: AdjustmentDraft,
    enabled: Boolean,
    colorEyedropperEnabled: Boolean,
    onToggleColorEyedropper: (Boolean) -> Unit,
    onUpdateDraft: (AdjustmentDraft, Boolean) -> Unit,
) {
    val stack = draft.value.localMasks
    val layers = stack.layers
    val activeLayer = layers.firstOrNull { it.id == draft.activeMaskLayerId } ?: layers.firstOrNull()
    val activeLayerIdx = activeLayer?.let { l -> layers.indexOfFirst { it.id == l.id } } ?: -1
    val activeComponent = activeLayer?.components?.firstOrNull { it.id == draft.activeMaskComponentId }
        ?: activeLayer?.components?.firstOrNull()

    var renamingLayerId by rememberSaveable { mutableStateOf<String?>(null) }
    var renameText by rememberSaveable { mutableStateOf("") }
    var addComponentMenuOpen by remember { mutableStateOf(false) }
    var adjSection by rememberSaveable { mutableStateOf(MaskAdjustmentSection.LIGHT) }

    fun updateStack(
        nextStack: LocalMaskStackSettings,
        interactive: Boolean = false,
        layerId: String? = activeLayer?.id,
        compId: String? = activeComponent?.id,
        toolMode: String = draft.maskToolMode,
    ) {
        val nextDraft = draft.update(draft.value.copy(localMasks = nextStack), interactive)
            .withMaskSelection(layerId = layerId, componentId = compId, toolMode = toolMode)
        onUpdateDraft(nextDraft, interactive)
    }

    fun updateActiveLayer(interactive: Boolean = false, transform: (LocalMaskLayer) -> LocalMaskLayer) {
        val layer = activeLayer ?: return
        val nextLayers = layers.map { if (it.id == layer.id) transform(it) else it }
        updateStack(LocalMaskStackSettings(nextLayers), interactive)
    }

    fun updateActiveComponent(interactive: Boolean = false, transform: (LocalMaskComponent) -> LocalMaskComponent) {
        val comp = activeComponent ?: return
        updateActiveLayer(interactive) { layer ->
            layer.copy(components = layer.components.map { if (it.id == comp.id) transform(it) else it })
        }
    }

    fun createComponent(kind: MaskComponentKind): LocalMaskComponent = LocalMaskComponent(
        id = newMaskComponentId(),
        kind = kind,
        op = MaskBoolOp.ADD,
        enabled = true,
        inverted = false,
        opacity = 100f,
    )

    fun addNewLayer(initialKind: MaskComponentKind = MaskComponentKind.LINEAR_GRADIENT) {
        if (layers.size >= LocalMaskConstants.MAX_LAYERS) return
        val comp = createComponent(initialKind)
        val newLayer = LocalMaskLayer(
            id = newMaskLayerId(),
            name = "Mask ${layers.size + 1}",
            enabled = true,
            inverted = false,
            amount = 100f,
            components = listOf(comp),
            adjustments = LocalMaskAdjustments(),
        )
        updateStack(
            LocalMaskStackSettings(layers + newLayer),
            interactive = false,
            layerId = newLayer.id,
            compId = comp.id,
            toolMode = initialKind.wireValue,
        )
    }

    Column(
        Modifier.fillMaxWidth().padding(horizontal = 8.dp).testTag("local-masks-controls"),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Row(
            Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            FilterChip(
                selected = draft.maskOverlayVisible,
                onClick = {
                    onUpdateDraft(draft.withMaskSelection(overlayVisible = !draft.maskOverlayVisible), false)
                },
                enabled = enabled,
                label = { Text(stringResource(R.string.mask_overlay_toggle), maxLines = 1, overflow = TextOverflow.Ellipsis) },
                leadingIcon = {
                    Box(
                        Modifier.size(10.dp).background(
                            if (draft.maskOverlayVisible) Color(0xFFFF26BF) else MaterialTheme.colorScheme.outline,
                            CircleShape,
                        )
                    )
                },
                modifier = Modifier.testTag("mask.overlayToggle"),
            )
            Spacer(Modifier.weight(1f))
            FilledTonalButton(
                onClick = { addNewLayer(MaskComponentKind.LINEAR_GRADIENT) },
                enabled = enabled && layers.size < LocalMaskConstants.MAX_LAYERS,
                contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp),
                modifier = Modifier.heightIn(min = 36.dp).testTag("mask.addLayer"),
            ) {
                Icon(Icons.Outlined.Add, null, Modifier.size(18.dp))
                Spacer(Modifier.width(4.dp))
                Text(stringResource(R.string.mask_add_layer))
            }
        }

        if (layers.isEmpty()) {
            Text(
                stringResource(R.string.mask_empty_hint),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 4.dp, vertical = 4.dp),
            )
            return
        }

        LazyRow(
            horizontalArrangement = Arrangement.spacedBy(6.dp),
            modifier = Modifier.fillMaxWidth().testTag("mask.layerStrip"),
        ) {
            itemsIndexed(layers, key = { _, l -> l.id }) { idx, layer ->
                val selected = layer.id == activeLayer?.id
                val hasAdjusted = !layer.adjustments.isDefault
                val chipStateDesc = when {
                    !layer.enabled && hasAdjusted -> "${stringResource(R.string.mask_show_hide)}, ${stringResource(R.string.mask_adjustments)}"
                    !layer.enabled -> stringResource(R.string.mask_show_hide)
                    hasAdjusted -> stringResource(R.string.mask_adjustments)
                    else -> null
                }
                Surface(
                    shape = RoundedCornerShape(10.dp),
                    color = if (selected) MaterialTheme.colorScheme.primaryContainer else MaterialTheme.colorScheme.surfaceContainerHigh,
                    border = androidx.compose.foundation.BorderStroke(
                        1.dp,
                        if (selected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outlineVariant,
                    ),
                    modifier = Modifier
                        .semantics { if (chipStateDesc != null) stateDescription = chipStateDesc }
                        .clickable(enabled = enabled) {
                            onToggleColorEyedropper(false)
                            val firstComp = layer.components.firstOrNull()
                            onUpdateDraft(
                                draft.withMaskSelection(
                                    layerId = layer.id,
                                    componentId = firstComp?.id,
                                    toolMode = firstComp?.kind?.wireValue ?: draft.maskToolMode,
                                ),
                                false,
                            )
                        }
                        .testTag("mask.layerChip.$idx"),
                ) {
                    Row(
                        Modifier.padding(horizontal = 10.dp, vertical = 6.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        if (!layer.enabled) {
                            Icon(
                                Icons.Outlined.Close,
                                contentDescription = null,
                                modifier = Modifier.size(13.dp),
                                tint = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        } else if (hasAdjusted) {
                            Icon(
                                AppIcons.Outlined.Tune,
                                contentDescription = null,
                                modifier = Modifier.size(13.dp),
                                tint = MaterialTheme.colorScheme.primary,
                            )
                        }
                        Text(
                            layer.name.ifBlank { stringResource(R.string.mask_layer_default_name, idx + 1) },
                            style = MaterialTheme.typography.labelMedium,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                            color = if (!layer.enabled) MaterialTheme.colorScheme.onSurfaceVariant else MaterialTheme.colorScheme.onSurface,
                        )
                    }
                }
            }
        }

        if (activeLayer != null) {
            Row(
                Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                TextButton(
                    onClick = {
                        renameText = activeLayer.name
                        renamingLayerId = activeLayer.id
                    },
                    enabled = enabled,
                    contentPadding = PaddingValues(horizontal = 8.dp),
                ) { Text(stringResource(R.string.mask_rename), style = MaterialTheme.typography.labelSmall) }
                FilterChip(
                    selected = activeLayer.enabled,
                    onClick = { updateActiveLayer { it.copy(enabled = !it.enabled) } },
                    enabled = enabled,
                    label = { Text(stringResource(R.string.mask_show_hide), style = MaterialTheme.typography.labelSmall) },
                )
                FilterChip(
                    selected = activeLayer.inverted,
                    onClick = { updateActiveLayer { it.copy(inverted = !it.inverted) } },
                    enabled = enabled,
                    label = { Text(stringResource(R.string.mask_invert), style = MaterialTheme.typography.labelSmall) },
                )
                Spacer(Modifier.weight(1f))
                IconButton(
                    onClick = {
                        if (activeLayerIdx > 0) {
                            val list = layers.toMutableList()
                            val moved = list.removeAt(activeLayerIdx)
                            list.add(activeLayerIdx - 1, moved)
                            updateStack(LocalMaskStackSettings(list))
                        }
                    },
                    enabled = enabled && activeLayerIdx > 0,
                    modifier = Modifier.size(36.dp),
                ) { Icon(Icons.Outlined.KeyboardArrowUp, stringResource(R.string.mask_move_up)) }
                IconButton(
                    onClick = {
                        if (activeLayerIdx in 0 until layers.lastIndex) {
                            val list = layers.toMutableList()
                            val moved = list.removeAt(activeLayerIdx)
                            list.add(activeLayerIdx + 1, moved)
                            updateStack(LocalMaskStackSettings(list))
                        }
                    },
                    enabled = enabled && activeLayerIdx in 0 until layers.lastIndex,
                    modifier = Modifier.size(36.dp),
                ) { Icon(Icons.Outlined.KeyboardArrowDown, stringResource(R.string.mask_move_down)) }
                IconButton(
                    onClick = {
                        onToggleColorEyedropper(false)
                        val remaining = layers.filterNot { it.id == activeLayer.id }
                        val nextSel = remaining.getOrNull(activeLayerIdx.coerceAtMost(remaining.lastIndex))
                        val nextComp = nextSel?.components?.firstOrNull()
                        updateStack(
                            LocalMaskStackSettings(remaining),
                            layerId = nextSel?.id,
                            compId = nextComp?.id,
                            toolMode = nextComp?.kind?.wireValue ?: "linear_gradient",
                        )
                    },
                    enabled = enabled,
                    modifier = Modifier.size(36.dp).testTag("mask.deleteLayer"),
                ) { Icon(Icons.Outlined.Delete, stringResource(R.string.mask_delete)) }
            }

            CompositionLocalProvider(LocalCompactAdjustmentRows provides true) {
                NumericControl(
                    R.string.amount_short,
                    activeLayer.amount,
                    0f..100f,
                    "%",
                    enabled,
                    { value, dragging -> updateActiveLayer(dragging) { it.copy(amount = value) } },
                    { updateActiveLayer { it.copy(amount = 100f) } },
                    defaultValue = 100f,
                )
            }

            Row(
                Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(stringResource(R.string.mask_components), style = MaterialTheme.typography.titleSmall, modifier = Modifier.weight(1f))
                Box {
                    TextButton(
                        onClick = { addComponentMenuOpen = true },
                        enabled = enabled && activeLayer.components.size < LocalMaskConstants.MAX_COMPONENTS_PER_LAYER,
                        modifier = Modifier.testTag("mask.addComponent"),
                    ) {
                        Icon(Icons.Outlined.Add, null, Modifier.size(16.dp))
                        Spacer(Modifier.width(4.dp))
                        Text(stringResource(R.string.mask_add_component))
                    }
                    DropdownMenu(expanded = addComponentMenuOpen, onDismissRequest = { addComponentMenuOpen = false }) {
                        MaskComponentKind.entries.filter { it != MaskComponentKind.RASTER }.forEach { kind ->
                            DropdownMenuItem(
                                text = { Text(stringResource(componentKindLabel(kind))) },
                                onClick = {
                                    addComponentMenuOpen = false
                                    onToggleColorEyedropper(false)
                                    val comp = createComponent(kind)
                                    val nextLayer = activeLayer.copy(components = activeLayer.components + comp)
                                    val nextLayers = layers.map { if (it.id == activeLayer.id) nextLayer else it }
                                    updateStack(
                                        LocalMaskStackSettings(nextLayers),
                                        layerId = activeLayer.id,
                                        compId = comp.id,
                                        toolMode = kind.wireValue,
                                    )
                                },
                            )
                        }
                    }
                }
            }

            if (activeLayer.components.isNotEmpty()) {
                LazyRow(horizontalArrangement = Arrangement.spacedBy(6.dp), modifier = Modifier.fillMaxWidth()) {
                    itemsIndexed(activeLayer.components, key = { _, c -> c.id }) { idx, comp ->
                        val selected = comp.id == activeComponent?.id
                        FilterChip(
                            selected = selected,
                            onClick = {
                                onToggleColorEyedropper(false)
                                onUpdateDraft(
                                    draft.withMaskSelection(
                                        layerId = activeLayer.id,
                                        componentId = comp.id,
                                        toolMode = comp.kind.wireValue,
                                    ),
                                    false,
                                )
                            },
                            enabled = enabled,
                            label = {
                                Text(
                                    "${opSymbol(comp.op)} ${stringResource(componentKindLabel(comp.kind))}",
                                    style = MaterialTheme.typography.labelSmall,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            },
                            modifier = Modifier.testTag("mask.compChip.$idx"),
                        )
                    }
                }
            }

            if (activeComponent != null) {
                Surface(
                    shape = RoundedCornerShape(10.dp),
                    color = MaterialTheme.colorScheme.surfaceContainerLow,
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Column(Modifier.padding(8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                            MaskBoolOp.entries.forEach { op ->
                                FilterChip(
                                    selected = activeComponent.op == op,
                                    onClick = { updateActiveComponent { it.copy(op = op) } },
                                    enabled = enabled,
                                    label = { Text(stringResource(boolOpLabel(op)), style = MaterialTheme.typography.labelSmall) },
                                )
                            }
                            Spacer(Modifier.weight(1f))
                            FilterChip(
                                selected = activeComponent.inverted,
                                onClick = { updateActiveComponent { it.copy(inverted = !it.inverted) } },
                                enabled = enabled,
                                label = { Text(stringResource(R.string.mask_invert), style = MaterialTheme.typography.labelSmall) },
                            )
                            IconButton(
                                onClick = {
                                    onToggleColorEyedropper(false)
                                    val remaining = activeLayer.components.filterNot { it.id == activeComponent.id }
                                    val nextComp = remaining.firstOrNull()
                                    val nextLayers = layers.map { if (it.id == activeLayer.id) it.copy(components = remaining) else it }
                                    updateStack(
                                        LocalMaskStackSettings(nextLayers),
                                        compId = nextComp?.id,
                                        toolMode = nextComp?.kind?.wireValue ?: "linear_gradient",
                                    )
                                },
                                enabled = enabled,
                                modifier = Modifier.size(32.dp),
                            ) { Icon(Icons.Outlined.Delete, stringResource(R.string.mask_delete), Modifier.size(18.dp)) }
                        }

                        CompositionLocalProvider(LocalCompactAdjustmentRows provides true) {
                            NumericControl(
                                R.string.mask_opacity,
                                activeComponent.opacity,
                                0f..100f,
                                "%",
                                enabled,
                                { value, dragging -> updateActiveComponent(dragging) { it.copy(opacity = value) } },
                                { updateActiveComponent { it.copy(opacity = 100f) } },
                                defaultValue = 100f,
                            )

                            when (activeComponent.kind) {
                                MaskComponentKind.LINEAR_GRADIENT -> {
                                    NumericControl(
                                        R.string.mask_feather,
                                        activeComponent.linear.feather,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging ->
                                            updateActiveComponent(dragging) { it.copy(linear = it.linear.copy(feather = value)) }
                                        },
                                        { updateActiveComponent { it.copy(linear = it.linear.copy(feather = 50f)) } },
                                        defaultValue = 50f,
                                    )
                                }
                                MaskComponentKind.RADIAL_GRADIENT -> {
                                    NumericControl(
                                        R.string.mask_feather,
                                        activeComponent.radial.feather,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging ->
                                            updateActiveComponent(dragging) { it.copy(radial = it.radial.copy(feather = value)) }
                                        },
                                        { updateActiveComponent { it.copy(radial = it.radial.copy(feather = 50f)) } },
                                        defaultValue = 50f,
                                    )
                                    NumericControl(
                                        R.string.mask_midpoint,
                                        activeComponent.radial.midpoint,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging ->
                                            updateActiveComponent(dragging) { it.copy(radial = it.radial.copy(midpoint = value)) }
                                        },
                                        { updateActiveComponent { it.copy(radial = it.radial.copy(midpoint = 50f)) } },
                                        defaultValue = 50f,
                                    )
                                    NumericControl(
                                        R.string.mask_rotation,
                                        activeComponent.radial.rotationDeg,
                                        -180f..180f,
                                        "°",
                                        enabled,
                                        { value, dragging ->
                                            updateActiveComponent(dragging) { it.copy(radial = it.radial.copy(rotationDeg = value)) }
                                        },
                                        { updateActiveComponent { it.copy(radial = it.radial.copy(rotationDeg = 0f)) } },
                                    )
                                }
                                MaskComponentKind.BRUSH -> {
                                    val brushRadiusPct = (draft.brushRadius * 100f).coerceIn(0.1f, 50f)
                                    val brushFeather = draft.brushFeather
                                    val brushFlow = draft.brushFlow
                                    val brushDensity = draft.brushDensity
                                    val brushErase = draft.brushErase
                                    val brushAutoMask = draft.brushAutoMask
                                    fun updateBrushParams(
                                        dragging: Boolean = false,
                                        radiusPct: Float = brushRadiusPct,
                                        feather: Float = brushFeather,
                                        flow: Float = brushFlow,
                                        density: Float = brushDensity,
                                        erase: Boolean = brushErase,
                                        autoMask: Boolean = brushAutoMask,
                                    ) {
                                        onUpdateDraft(
                                            draft.withMaskBrushWorkspace(
                                                radius = (radiusPct / 100f).coerceIn(0.0005f, 0.5f),
                                                feather = feather,
                                                flow = flow,
                                                density = density,
                                                autoMask = autoMask,
                                                erase = erase,
                                            ),
                                            dragging,
                                        )
                                    }
                                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                        FilterChip(
                                            selected = brushErase,
                                            onClick = { updateBrushParams(erase = !brushErase) },
                                            enabled = enabled,
                                            label = { Text(stringResource(R.string.mask_brush_erase), style = MaterialTheme.typography.labelSmall) },
                                        )
                                        FilterChip(
                                            selected = brushAutoMask,
                                            onClick = { updateBrushParams(autoMask = !brushAutoMask) },
                                            enabled = enabled,
                                            label = { Text(stringResource(R.string.mask_brush_auto_mask), style = MaterialTheme.typography.labelSmall) },
                                        )
                                    }
                                    NumericControl(
                                        R.string.mask_brush_size,
                                        brushRadiusPct,
                                        0.1f..50f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateBrushParams(dragging, radiusPct = value) },
                                        { updateBrushParams(radiusPct = 5f) },
                                        defaultValue = 5f,
                                        stepOverride = 0.5f,
                                    )
                                    NumericControl(
                                        R.string.mask_feather,
                                        brushFeather,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateBrushParams(dragging, feather = value) },
                                        { updateBrushParams(feather = 50f) },
                                        defaultValue = 50f,
                                    )
                                    NumericControl(
                                        R.string.mask_brush_flow,
                                        brushFlow,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateBrushParams(dragging, flow = value) },
                                        { updateBrushParams(flow = 100f) },
                                        defaultValue = 100f,
                                    )
                                    NumericControl(
                                        R.string.mask_brush_density,
                                        brushDensity,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateBrushParams(dragging, density = value) },
                                        { updateBrushParams(density = 100f) },
                                        defaultValue = 100f,
                                    )
                                }
                                MaskComponentKind.LUMINANCE_RANGE -> {
                                    val lr = activeComponent.luminanceRange
                                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                                        FilterChip(
                                            selected = colorEyedropperEnabled,
                                            onClick = { onToggleColorEyedropper(!colorEyedropperEnabled) },
                                            enabled = enabled,
                                            label = { Text(stringResource(R.string.point_color_eyedropper), style = MaterialTheme.typography.labelSmall) },
                                            modifier = Modifier.testTag("mask.lumRange.eyedropper"),
                                        )
                                    }
                                    NumericControl(
                                        R.string.mask_range_low,
                                        lr.low * 100f,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging ->
                                            val low = (value / 100f).coerceIn(0f, lr.high)
                                            updateActiveComponent(dragging) { it.copy(luminanceRange = lr.copy(low = low)) }
                                        },
                                        { updateActiveComponent { it.copy(luminanceRange = lr.copy(low = 0f)) } },
                                    )
                                    NumericControl(
                                        R.string.mask_range_high,
                                        lr.high * 100f,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging ->
                                            val high = (value / 100f).coerceIn(lr.low, 1f)
                                            updateActiveComponent(dragging) { it.copy(luminanceRange = lr.copy(high = high)) }
                                        },
                                        { updateActiveComponent { it.copy(luminanceRange = lr.copy(high = 1f)) } },
                                        defaultValue = 100f,
                                    )
                                    NumericControl(
                                        R.string.mask_range_low_feather,
                                        lr.lowFeather * 100f,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging ->
                                            updateActiveComponent(dragging) { it.copy(luminanceRange = lr.copy(lowFeather = value / 100f)) }
                                        },
                                        { updateActiveComponent { it.copy(luminanceRange = lr.copy(lowFeather = 0.1f)) } },
                                        defaultValue = 10f,
                                    )
                                    NumericControl(
                                        R.string.mask_range_high_feather,
                                        lr.highFeather * 100f,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging ->
                                            updateActiveComponent(dragging) { it.copy(luminanceRange = lr.copy(highFeather = value / 100f)) }
                                        },
                                        { updateActiveComponent { it.copy(luminanceRange = lr.copy(highFeather = 0.1f)) } },
                                        defaultValue = 10f,
                                    )
                                }
                                MaskComponentKind.COLOR_RANGE -> {
                                    val cr = activeComponent.colorRange
                                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                                        FilterChip(
                                            selected = colorEyedropperEnabled,
                                            onClick = { onToggleColorEyedropper(!colorEyedropperEnabled) },
                                            enabled = enabled,
                                            label = { Text(stringResource(R.string.point_color_eyedropper), style = MaterialTheme.typography.labelSmall) },
                                            modifier = Modifier.testTag("mask.colorRange.eyedropper"),
                                        )
                                        Box(
                                            Modifier.size(22.dp).clip(CircleShape).background(
                                                Color.hsl(cr.srcHue.coerceIn(0f, 359.9f), cr.srcSaturation.coerceIn(0f, 1f), cr.srcLuminance.coerceIn(0f, 1f)),
                                            ).border(1.dp, MaterialTheme.colorScheme.outline, CircleShape),
                                        )
                                    }
                                    NumericControl(
                                        R.string.point_color_range,
                                        cr.range,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateActiveComponent(dragging) { it.copy(colorRange = cr.copy(range = value)) } },
                                        { updateActiveComponent { it.copy(colorRange = cr.copy(range = 50f)) } },
                                        defaultValue = 50f,
                                    )
                                    NumericControl(
                                        R.string.point_color_hue_range,
                                        cr.hueRange,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateActiveComponent(dragging) { it.copy(colorRange = cr.copy(hueRange = value)) } },
                                        { updateActiveComponent { it.copy(colorRange = cr.copy(hueRange = 50f)) } },
                                        defaultValue = 50f,
                                    )
                                    NumericControl(
                                        R.string.point_color_sat_range,
                                        cr.satRange,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateActiveComponent(dragging) { it.copy(colorRange = cr.copy(satRange = value)) } },
                                        { updateActiveComponent { it.copy(colorRange = cr.copy(satRange = 50f)) } },
                                        defaultValue = 50f,
                                    )
                                    NumericControl(
                                        R.string.point_color_lum_range,
                                        cr.lumRange,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateActiveComponent(dragging) { it.copy(colorRange = cr.copy(lumRange = value)) } },
                                        { updateActiveComponent { it.copy(colorRange = cr.copy(lumRange = 50f)) } },
                                        defaultValue = 50f,
                                    )
                                }
                                MaskComponentKind.LOW_SAT_PROTECT -> {
                                    val ls = activeComponent.lowSatProtect
                                    NumericControl(
                                        R.string.threshold_short,
                                        ls.threshold * 100f,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateActiveComponent(dragging) { it.copy(lowSatProtect = ls.copy(threshold = value / 100f)) } },
                                        { updateActiveComponent { it.copy(lowSatProtect = ls.copy(threshold = 0.15f)) } },
                                        defaultValue = 15f,
                                    )
                                    NumericControl(
                                        R.string.mask_feather,
                                        ls.feather * 100f,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateActiveComponent(dragging) { it.copy(lowSatProtect = ls.copy(feather = value / 100f)) } },
                                        { updateActiveComponent { it.copy(lowSatProtect = ls.copy(feather = 0.15f)) } },
                                        defaultValue = 15f,
                                    )
                                    NumericControl(
                                        R.string.mask_low_sat_strength,
                                        ls.strength,
                                        0f..100f,
                                        "%",
                                        enabled,
                                        { value, dragging -> updateActiveComponent(dragging) { it.copy(lowSatProtect = ls.copy(strength = value)) } },
                                        { updateActiveComponent { it.copy(lowSatProtect = ls.copy(strength = 100f)) } },
                                        defaultValue = 100f,
                                    )
                                }
                                MaskComponentKind.RASTER -> FilterChip(
                                    selected = activeComponent.enabled,
                                    onClick = { updateActiveComponent { it.copy(enabled = !it.enabled) } },
                                    enabled = enabled,
                                    label = { Text(stringResource(R.string.mask_show_hide), style = MaterialTheme.typography.labelSmall) },
                                    modifier = Modifier.testTag("mask.rasterEnabled"),
                                )
                            }
                        }
                    }
                }
            }

            Text(stringResource(R.string.mask_adjustments), style = MaterialTheme.typography.titleSmall)
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                MaskAdjustmentSection.entries.forEach { section ->
                    FilterChip(
                        selected = adjSection == section,
                        onClick = { adjSection = section },
                        enabled = enabled,
                        label = { Text(stringResource(section.labelRes), style = MaterialTheme.typography.labelSmall) },
                    )
                }
            }

            val adj = activeLayer.adjustments
            fun updateAdj(interactive: Boolean = false, transform: (LocalMaskAdjustments) -> LocalMaskAdjustments) {
                updateActiveLayer(interactive) { it.copy(adjustments = transform(it.adjustments)) }
            }

            CompositionLocalProvider(LocalCompactAdjustmentRows provides true) {
                when (adjSection) {
                    MaskAdjustmentSection.LIGHT -> {
                        NumericControl(
                            R.string.exposure, adj.exposureEv, -4f..4f, "EV", enabled,
                            { v, d -> updateAdj(d) { it.copy(exposureEv = v) } },
                            { updateAdj { it.copy(exposureEv = 0f) } },
                            stepOverride = 0.05f,
                        )
                        NumericControl(
                            R.string.contrast, adj.contrast * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(contrast = v / 100f) } },
                            { updateAdj { it.copy(contrast = 0f) } },
                        )
                        NumericControl(
                            R.string.highlights, adj.highlights * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(highlights = v / 100f) } },
                            { updateAdj { it.copy(highlights = 0f) } },
                        )
                        NumericControl(
                            R.string.shadows, adj.shadows * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(shadows = v / 100f) } },
                            { updateAdj { it.copy(shadows = 0f) } },
                        )
                        NumericControl(
                            R.string.black_point, adj.blackPoint * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(blackPoint = v / 100f) } },
                            { updateAdj { it.copy(blackPoint = 0f) } },
                        )
                        NumericControl(
                            R.string.white_point, adj.whitePoint * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(whitePoint = v / 100f) } },
                            { updateAdj { it.copy(whitePoint = 0f) } },
                        )
                    }
                    MaskAdjustmentSection.COLOR -> {
                        NumericControl(
                            R.string.temperature, adj.temperature, -100f..100f, "", enabled,
                            { v, d -> updateAdj(d) { it.copy(temperature = v) } },
                            { updateAdj { it.copy(temperature = 0f) } },
                            stepOverride = 1f,
                        )
                        NumericControl(
                            R.string.tint, adj.tint, -100f..100f, "", enabled,
                            { v, d -> updateAdj(d) { it.copy(tint = v) } },
                            { updateAdj { it.copy(tint = 0f) } },
                        )
                        NumericControl(
                            R.string.saturation, adj.saturation * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(saturation = v / 100f) } },
                            { updateAdj { it.copy(saturation = 0f) } },
                        )
                        NumericControl(
                            R.string.point_color_hue_shift, adj.hueShift, -180f..180f, "°", enabled,
                            { v, d -> updateAdj(d) { it.copy(hueShift = v) } },
                            { updateAdj { it.copy(hueShift = 0f) } },
                        )
                    }
                    MaskAdjustmentSection.CURVE -> {
                        LocalMaskToneCurveEditor(
                            curve = adj.toneCurve,
                            enabled = enabled,
                            onChange = { nextCurve, dragging -> updateAdj(dragging) { it.copy(toneCurve = nextCurve) } },
                        )
                    }
                    MaskAdjustmentSection.DETAIL -> {
                        NumericControl(
                            R.string.texture, adj.texture * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(texture = v / 100f) } },
                            { updateAdj { it.copy(texture = 0f) } },
                        )
                        NumericControl(
                            R.string.clarity, adj.clarity * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(clarity = v / 100f) } },
                            { updateAdj { it.copy(clarity = 0f) } },
                        )
                        NumericControl(
                            R.string.dehaze, adj.dehaze * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(dehaze = v / 100f) } },
                            { updateAdj { it.copy(dehaze = 0f) } },
                        )
                        NumericControl(
                            R.string.sharpening, adj.sharpening * 100f, -100f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(sharpening = v / 100f) } },
                            { updateAdj { it.copy(sharpening = 0f) } },
                        )
                        NumericControl(
                            R.string.denoise, adj.denoise * 100f, 0f..100f, "%", enabled,
                            { v, d -> updateAdj(d) { it.copy(denoise = v / 100f) } },
                            { updateAdj { it.copy(denoise = 0f) } },
                        )
                    }
                }
            }
        }
    }

    renamingLayerId?.let { id ->
        AlertDialog(
            onDismissRequest = { renamingLayerId = null },
            title = { Text(stringResource(R.string.mask_rename)) },
            text = {
                OutlinedTextField(
                    value = renameText,
                    onValueChange = { renameText = sanitizeMaskLabel(it) },
                    singleLine = true,
                )
            },
            confirmButton = {
                TextButton(
                    onClick = {
                        val trimmed = sanitizeMaskLabel(renameText).trim()
                        if (trimmed.isNotEmpty() && trimmed.toByteArray(Charsets.UTF_8).size <= LocalMaskConstants.MAX_NAME_BYTES) {
                            val nextLayers = layers.map { if (it.id == id) it.copy(name = trimmed) else it }
                            updateStack(LocalMaskStackSettings(nextLayers))
                        }
                        renamingLayerId = null
                    },
                    enabled = sanitizeMaskLabel(renameText).trim().let {
                        it.isNotEmpty() && it.toByteArray(Charsets.UTF_8).size <= LocalMaskConstants.MAX_NAME_BYTES
                    },
                ) { Text(stringResource(R.string.confirm)) }
            },
            dismissButton = {
                TextButton(onClick = { renamingLayerId = null }) { Text(stringResource(R.string.cancel)) }
            },
        )
    }
}

@Composable
private fun LocalMaskToneCurveEditor(
    curve: LocalMaskToneCurve,
    enabled: Boolean,
    onChange: (LocalMaskToneCurve, Boolean) -> Unit,
) {
    val shape = curve.asShape()
    var selected by remember { mutableIntStateOf(0) }
    val clampedSelected = selected.coerceIn(0, shape.points.lastIndex)
    val latestShape by rememberUpdatedState(shape)

    Column(Modifier.fillMaxWidth().padding(horizontal = 8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FilterChip(
                selected = !curve.isDefault,
                onClick = {
                    val next = if (curve.isDefault) LocalMaskToneCurve.IDENTITY_CUSTOM else LocalMaskToneCurve()
                    onChange(next, false)
                },
                enabled = enabled,
                label = { Text(stringResource(R.string.curve_point_mode), style = MaterialTheme.typography.labelSmall) },
            )
            Spacer(Modifier.weight(1f))
            if (!curve.isDefault) {
                TextButton(
                    onClick = { onChange(LocalMaskToneCurve(), false) },
                    enabled = enabled,
                ) { Text(stringResource(R.string.curve_reset_identity), style = MaterialTheme.typography.labelSmall) }
            }
        }
        val surfaceColor = MaterialTheme.colorScheme.surfaceContainerHigh
        val gridColor = MaterialTheme.colorScheme.outlineVariant
        val lineColor = MaterialTheme.colorScheme.primary
        Canvas(
            Modifier
                .fillMaxWidth()
                .height(140.dp)
                .clip(RoundedCornerShape(8.dp))
                .background(surfaceColor)
                .pointerInput(enabled) {
                    if (!enabled) return@pointerInput
                    awaitEachGesture {
                        val down = awaitFirstDown(requireUnconsumed = false)
                        val w = size.width.toFloat().coerceAtLeast(1f)
                        val h = size.height.toFloat().coerceAtLeast(1f)
                        val cur = if (latestShape.mode == ToneCurveMode.LEGACY) ToneCurveShape.identity else latestShape
                        var activeIndex = cur.points.indices.minByOrNull { idx ->
                            val px = cur.points[idx].x.toFloat() * w
                            val py = (1f - cur.points[idx].y.toFloat()) * h
                            hypot(down.position.x - px, down.position.y - py)
                        }?.takeIf { idx ->
                            val px = cur.points[idx].x.toFloat() * w
                            val py = (1f - cur.points[idx].y.toFloat()) * h
                            hypot(down.position.x - px, down.position.y - py) <= 24.dp.toPx()
                        }
                        if (activeIndex == null) {
                            val nx = (down.position.x / w).toDouble().coerceIn(0.0, 1.0)
                            val ny = (1.0 - down.position.y / h).toDouble().coerceIn(0.0, 1.0)
                            val inserted = cur.inserting(nx, ny)
                            activeIndex = inserted.points.indexOfFirst { it.x == nx }.takeIf { it >= 0 }
                            if (activeIndex != null) {
                                selected = activeIndex
                                onChange(LocalMaskToneCurve(ToneCurveMode.CUSTOM, inserted.points), true)
                            }
                        } else {
                            selected = activeIndex
                        }
                        if (activeIndex == null) return@awaitEachGesture
                        var working = latestShape
                        do {
                            val event = awaitPointerEvent()
                            val change = event.changes.firstOrNull { it.id == down.id } ?: continue
                            if (change.pressed) {
                                val nx = (change.position.x / w).toDouble().coerceIn(0.0, 1.0)
                                val ny = (1.0 - change.position.y / h).toDouble().coerceIn(0.0, 1.0)
                                working = working.moving(activeIndex, nx, ny)
                                onChange(LocalMaskToneCurve(ToneCurveMode.CUSTOM, working.points), true)
                                change.consume()
                            } else {
                                onChange(LocalMaskToneCurve.fromShape(working), false)
                            }
                        } while (event.changes.any { it.pressed })
                    }
                },
        ) {
            for (i in 1..3) {
                val x = size.width * i / 4f
                val y = size.height * i / 4f
                drawLine(gridColor, Offset(x, 0f), Offset(x, size.height), 1f)
                drawLine(gridColor, Offset(0f, y), Offset(size.width, y), 1f)
            }
            val path = Path()
            shape.points.forEachIndexed { idx, pt ->
                val x = pt.x.toFloat() * size.width
                val y = (1f - pt.y.toFloat()) * size.height
                if (idx == 0) path.moveTo(x, y) else path.lineTo(x, y)
            }
            drawPath(path, lineColor, style = Stroke(2.dp.toPx()))
            shape.points.forEachIndexed { idx, pt ->
                val c = Offset(pt.x.toFloat() * size.width, (1f - pt.y.toFloat()) * size.height)
                drawCircle(if (idx == clampedSelected) lineColor else Color.White, if (idx == clampedSelected) 6.dp.toPx() else 4.dp.toPx(), c)
                drawCircle(Color.Black, 6.dp.toPx(), c, style = Stroke(1.5.dp.toPx()))
            }
        }
    }
}

private fun componentKindLabel(kind: MaskComponentKind): Int = when (kind) {
    MaskComponentKind.LINEAR_GRADIENT -> R.string.mask_kind_linear
    MaskComponentKind.RADIAL_GRADIENT -> R.string.mask_kind_radial
    MaskComponentKind.BRUSH -> R.string.mask_kind_brush
    MaskComponentKind.LUMINANCE_RANGE -> R.string.mask_kind_luminance_range
    MaskComponentKind.COLOR_RANGE -> R.string.mask_kind_color_range
    MaskComponentKind.LOW_SAT_PROTECT -> R.string.mask_kind_low_sat_protect
    MaskComponentKind.RASTER -> R.string.mask_kind_raster
}

private fun boolOpLabel(op: MaskBoolOp): Int = when (op) {
    MaskBoolOp.ADD -> R.string.mask_op_add
    MaskBoolOp.SUBTRACT -> R.string.mask_op_subtract
    MaskBoolOp.INTERSECT -> R.string.mask_op_intersect
}

private fun opSymbol(op: MaskBoolOp): String = when (op) {
    MaskBoolOp.ADD -> "+"
    MaskBoolOp.SUBTRACT -> "−"
    MaskBoolOp.INTERSECT -> "∩"
}
