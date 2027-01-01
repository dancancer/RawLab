package com.rawlab.android.editor.controls

import com.rawlab.android.ui.AppIcons

import androidx.compose.foundation.layout.*
import androidx.compose.material.icons.Icons
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import kotlin.math.roundToInt
import com.rawlab.android.R
import com.rawlab.android.settings.DenoiseDisplayPreset
import com.rawlab.android.settings.DenoiseSettings

@Composable
internal fun DenoiseControls(value: DenoiseSettings, enabled: Boolean,
    onChange: (DenoiseSettings, Boolean) -> Unit) {
    var menu by remember { mutableStateOf(false) }
    fun title(preset: DenoiseDisplayPreset) = when (preset) {
        DenoiseDisplayPreset.LIGHT -> R.string.denoise_light
        DenoiseDisplayPreset.DETAIL -> R.string.denoise_detail
        DenoiseDisplayPreset.CLEAN -> R.string.denoise_clean
        DenoiseDisplayPreset.CUSTOM -> R.string.denoise_custom
    }
    Column {
        Row(Modifier.fillMaxWidth().padding(horizontal = 16.dp), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.denoise), style = MaterialTheme.typography.labelLarge)
            Spacer(Modifier.width(8.dp))
            Switch(value.enabled, { onChange(value.copy(enabled = it), false) }, enabled = enabled)
            Spacer(Modifier.weight(1f))
            Box {
                TextButton(onClick = { menu = true }, enabled = enabled) { Text(stringResource(title(value.displayPreset))) }
                DropdownMenu(menu, { menu = false }) {
                    listOf(DenoiseDisplayPreset.LIGHT, DenoiseDisplayPreset.DETAIL, DenoiseDisplayPreset.CLEAN).forEach { preset ->
                        DropdownMenuItem(text = { Text(stringResource(title(preset))) },
                            onClick = { menu = false; onChange(value.withDisplayPreset(preset), false) })
                    }
                }
            }
        }
        val active = enabled && value.enabled
        NumericControl(R.string.denoise_luma, value.luma, 0f..100f, "", active,
            { number, dragging -> onChange(value.copy(luma = number.roundToInt().toFloat()), dragging) },
            { onChange(value.copy(luma = 0f), false) })
        NumericControl(R.string.denoise_chroma, value.chroma, 0f..100f, "", active,
            { number, dragging -> onChange(value.copy(chroma = number.roundToInt().toFloat()), dragging) },
            { onChange(value.copy(chroma = 46f), false) })
        NumericControl(R.string.denoise_coarse, value.coarse, 0f..100f, "", active,
            { number, dragging -> onChange(value.copy(coarse = number.roundToInt().toFloat()), dragging) },
            { onChange(value.copy(coarse = 50f), false) })
    }
}
