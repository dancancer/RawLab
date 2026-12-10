package com.rawlab.android.editor.panels

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import kotlin.math.ceil
import kotlin.math.floor
import com.rawlab.android.R
import com.rawlab.android.editor.controls.NumericControl
import com.rawlab.android.settings.FilmOpticsSettings
import com.rawlab.android.settings.GrainFormatPreset
import com.rawlab.android.settings.GrainToneCurve
import com.rawlab.android.settings.PhotoEffectParameter
import com.rawlab.android.settings.PhotoEffectsSettings
import com.rawlab.android.settings.canonicalZero
import com.rawlab.android.ui.AppIcons

internal fun hasNonDefaultGrainFineAdjustments(
    value: PhotoEffectsSettings,
    isHDREditing: Boolean,
): Boolean = value.grainSize != PhotoEffectParameter.GRAIN_SIZE.defaultValue ||
    value.grainRoughness != PhotoEffectParameter.GRAIN_ROUGHNESS.defaultValue ||
    (!isHDREditing && value.grainToneCurve != GrainToneCurve.LEGACY)

@Composable
internal fun PhotoEffectsControls(
    value: PhotoEffectsSettings,
    vignette: Boolean,
    enabled: Boolean,
    isHDREditing: Boolean = false,
    sessionKey: String? = null,
    onChange: (PhotoEffectsSettings, Boolean) -> Unit,
) {
    if (vignette) {
        var advanced by rememberSaveable { mutableStateOf(false) }
        val parameters = PhotoEffectParameter.entries.filter {
            it.isVignette && (advanced || it == PhotoEffectParameter.VIGNETTE_AMOUNT)
        }
        Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
            parameters.forEachIndexed { idx, parameter ->
                val active = enabled && (parameter != PhotoEffectParameter.VIGNETTE_HIGHLIGHTS || value.vignetteAmount < 0f)
                NumericControl(
                    label = parameter.label,
                    value = value.value(parameter),
                    range = parameter.range,
                    unit = "",
                    enabled = active,
                    defaultValue = parameter.defaultValue,
                    onValue = { next, dragging -> onChange(value.withEffect(parameter, next), dragging) },
                    onReset = { onChange(value.withEffect(parameter, parameter.defaultValue), false) },
                    showReset = advanced,
                )
                if (idx == 0) {
                    Row(
                        Modifier.fillMaxWidth().padding(horizontal = 16.dp),
                        horizontalArrangement = Arrangement.End,
                    ) {
                        TextButton(
                            onClick = { advanced = !advanced },
                            modifier = Modifier.testTag("effects.vignette.advanced"),
                        ) {
                            Text(stringResource(if (advanced) R.string.collapse_vignette else R.string.expand_vignette))
                        }
                    }
                }
                if (parameter == PhotoEffectParameter.VIGNETTE_HIGHLIGHTS && value.vignetteAmount >= 0f)
                    Text(stringResource(R.string.vignette_highlights_unavailable), Modifier.padding(horizontal = 16.dp),
                        style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        return
    }

    val fineModified = hasNonDefaultGrainFineAdjustments(value, isHDREditing)
    var fineExpanded by rememberSaveable(sessionKey) { mutableStateOf(fineModified) }
    var wasFineModified by rememberSaveable(sessionKey) { mutableStateOf(fineModified) }
    LaunchedEffect(fineModified) {
        if (fineModified && !wasFineModified) fineExpanded = true
        wasFineModified = fineModified
    }
    Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
        if (!isHDREditing) {
            GrainFormatPresetRow(
                value = value,
                enabled = enabled,
                onChange = { next -> onChange(next, false) },
            )
        }
        val amountParam = PhotoEffectParameter.GRAIN_AMOUNT
        NumericControl(
            label = amountParam.label,
            value = value.value(amountParam),
            range = amountParam.range,
            unit = "",
            enabled = enabled,
            defaultValue = amountParam.defaultValue,
            onValue = { next, dragging -> onChange(value.withGrainEffect(amountParam, next), dragging) },
            onReset = { onChange(value.withGrainEffect(amountParam, amountParam.defaultValue), false) },
        )
        Row(
            Modifier.fillMaxWidth().padding(horizontal = 16.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            TextButton(
                onClick = { fineExpanded = !fineExpanded },
                modifier = Modifier.testTag("effects.grain.fineAdjustments"),
            ) {
                Icon(
                    if (fineExpanded) AppIcons.Outlined.ExpandLess else AppIcons.Outlined.ExpandMore,
                    contentDescription = null,
                    modifier = Modifier.size(18.dp),
                )
                Spacer(Modifier.width(4.dp))
                Text(stringResource(R.string.fine_adjustments))
                if (!fineExpanded && fineModified) {
                    Spacer(Modifier.width(6.dp))
                    Box(
                        Modifier
                            .size(4.dp)
                            .testTag("effects.grain.fineAdjustments.modifiedDot")
                            .background(MaterialTheme.colorScheme.primary, CircleShape),
                    )
                }
            }
        }
        if (fineExpanded) {
            listOf(PhotoEffectParameter.GRAIN_SIZE, PhotoEffectParameter.GRAIN_ROUGHNESS).forEach { parameter ->
                NumericControl(
                    label = parameter.label,
                    value = value.value(parameter),
                    range = parameter.range,
                    unit = "",
                    enabled = enabled,
                    defaultValue = parameter.defaultValue,
                    onValue = { next, dragging -> onChange(value.withGrainEffect(parameter, next), dragging) },
                    onReset = { onChange(value.withGrainEffect(parameter, parameter.defaultValue), false) },
                )
            }
            if (!isHDREditing) {
                GrainToneCurveRow(
                    value = value,
                    enabled = enabled,
                    onChange = { next -> onChange(next, false) },
                )
            }
        }
    }
}

@Composable
internal fun HalationControls(
    filmOptics: FilmOpticsSettings,
    enabled: Boolean,
    onChange: (FilmOpticsSettings, Boolean) -> Unit,
) {
    val halActive = enabled && filmOptics.halationAmount > 0f
    Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
        NumericControl(
            label = R.string.halation_amount,
            value = filmOptics.halationAmount,
            range = 0f..100f,
            unit = "",
            enabled = enabled,
            defaultValue = 0f,
            onValue = { v, d -> onChange(filmOptics.copy(halationAmount = round1(v, 0f..100f)), d) },
            onReset = { onChange(filmOptics.copy(halationAmount = 0f), false) },
        )
        NumericControl(
            label = R.string.halation_threshold,
            value = filmOptics.halationThreshold,
            range = 0f..100f,
            unit = "",
            enabled = halActive,
            defaultValue = 75f,
            onValue = { v, d -> onChange(filmOptics.copy(halationThreshold = round1(v, 0f..100f)), d) },
            onReset = { onChange(filmOptics.copy(halationThreshold = 75f), false) },
        )
        NumericControl(
            label = R.string.halation_radius,
            value = filmOptics.halationRadius,
            range = 0f..100f,
            unit = "",
            enabled = halActive,
            defaultValue = 35f,
            onValue = { v, d -> onChange(filmOptics.copy(halationRadius = round1(v, 0f..100f)), d) },
            onReset = { onChange(filmOptics.copy(halationRadius = 35f), false) },
        )
        NumericControl(
            label = R.string.halation_hue,
            value = filmOptics.halationHue,
            range = -100f..100f,
            unit = "",
            enabled = halActive,
            defaultValue = 0f,
            onValue = { v, d -> onChange(filmOptics.copy(halationHue = round1(v, -100f..100f)), d) },
            onReset = { onChange(filmOptics.copy(halationHue = 0f), false) },
        )
    }
}

@Composable
internal fun BloomControls(
    filmOptics: FilmOpticsSettings,
    enabled: Boolean,
    onChange: (FilmOpticsSettings, Boolean) -> Unit,
) {
    val bloomActive = enabled && filmOptics.bloomAmount > 0f
    Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
        NumericControl(
            label = R.string.bloom_amount,
            value = filmOptics.bloomAmount,
            range = 0f..100f,
            unit = "",
            enabled = enabled,
            defaultValue = 0f,
            onValue = { v, d -> onChange(filmOptics.copy(bloomAmount = round1(v, 0f..100f)), d) },
            onReset = { onChange(filmOptics.copy(bloomAmount = 0f), false) },
        )
        NumericControl(
            label = R.string.bloom_threshold,
            value = filmOptics.bloomThreshold,
            range = 0f..100f,
            unit = "",
            enabled = bloomActive,
            defaultValue = 70f,
            onValue = { v, d -> onChange(filmOptics.copy(bloomThreshold = round1(v, 0f..100f)), d) },
            onReset = { onChange(filmOptics.copy(bloomThreshold = 70f), false) },
        )
        NumericControl(
            label = R.string.bloom_radius,
            value = filmOptics.bloomRadius,
            range = 0f..100f,
            unit = "",
            enabled = bloomActive,
            defaultValue = 40f,
            onValue = { v, d -> onChange(filmOptics.copy(bloomRadius = round1(v, 0f..100f)), d) },
            onReset = { onChange(filmOptics.copy(bloomRadius = 40f), false) },
        )
    }
}

@Composable
private fun GrainFormatPresetRow(
    value: PhotoEffectsSettings,
    enabled: Boolean,
    onChange: (PhotoEffectsSettings) -> Unit,
) {
    var presetMenu by rememberSaveable { mutableStateOf(false) }
    Row(
        Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 2.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(stringResource(R.string.grain_format_preset), style = MaterialTheme.typography.labelLarge)
        Spacer(Modifier.weight(1f))
        Box {
            TextButton(
                onClick = { presetMenu = true },
                enabled = enabled,
                modifier = Modifier.testTag("effects.grain.formatPreset"),
            ) {
                Text(stringResource(value.grainFormatPreset.labelRes))
            }
            DropdownMenu(expanded = presetMenu, onDismissRequest = { presetMenu = false }) {
                GrainFormatPreset.entries.forEach { preset ->
                    DropdownMenuItem(
                        text = { Text(stringResource(preset.labelRes)) },
                        onClick = {
                            presetMenu = false
                            onChange(value.applyGrainFormatPreset(preset))
                        },
                    )
                }
            }
        }
    }
}

@Composable
private fun GrainToneCurveRow(
    value: PhotoEffectsSettings,
    enabled: Boolean,
    onChange: (PhotoEffectsSettings) -> Unit,
) {
    var curveMenu by rememberSaveable { mutableStateOf(false) }
    Row(
        Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 2.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(stringResource(R.string.grain_tone_curve), style = MaterialTheme.typography.labelLarge)
        Spacer(Modifier.weight(1f))
        Box {
            TextButton(
                onClick = { curveMenu = true },
                enabled = enabled,
                modifier = Modifier.testTag("effects.grain.toneCurve"),
            ) {
                Text(stringResource(value.grainToneCurve.labelRes))
            }
            DropdownMenu(expanded = curveMenu, onDismissRequest = { curveMenu = false }) {
                GrainToneCurve.entries.forEach { curve ->
                    DropdownMenuItem(
                        text = { Text(stringResource(curve.labelRes)) },
                        onClick = {
                            curveMenu = false
                            onChange(value.copy(grainToneCurve = curve))
                        },
                    )
                }
            }
        }
    }
}

private fun round1(value: Float, range: ClosedFloatingPointRange<Float>): Float {
    if (!value.isFinite()) return range.start
    val r = if (value >= 0f) floor(value + .5f) else ceil(value - .5f)
    return r.coerceIn(range.start, range.endInclusive).canonicalZero()
}

private val GrainToneCurve.labelRes: Int
    get() = when (this) {
        GrainToneCurve.LEGACY -> R.string.grain_curve_legacy
        GrainToneCurve.NEGATIVE_ASYMMETRIC -> R.string.grain_curve_negative_asymmetric
    }

private val GrainFormatPreset.labelRes: Int
    get() = when (this) {
        GrainFormatPreset.CUSTOM -> R.string.denoise_custom
        GrainFormatPreset.FILM_135 -> R.string.grain_format_135
        GrainFormatPreset.FILM_120 -> R.string.grain_format_120
    }

private val PhotoEffectParameter.label: Int
    get() = when (this) {
        PhotoEffectParameter.VIGNETTE_AMOUNT -> R.string.vignette_amount
        PhotoEffectParameter.VIGNETTE_MIDPOINT -> R.string.vignette_midpoint
        PhotoEffectParameter.VIGNETTE_ROUNDNESS -> R.string.vignette_roundness
        PhotoEffectParameter.VIGNETTE_FEATHER -> R.string.vignette_feather
        PhotoEffectParameter.VIGNETTE_HIGHLIGHTS -> R.string.vignette_highlights
        PhotoEffectParameter.GRAIN_AMOUNT -> R.string.grain_amount
        PhotoEffectParameter.GRAIN_SIZE -> R.string.grain_size
        PhotoEffectParameter.GRAIN_ROUGHNESS -> R.string.grain_roughness
    }
