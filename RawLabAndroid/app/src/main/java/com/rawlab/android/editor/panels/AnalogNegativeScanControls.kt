package com.rawlab.android.editor.panels

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.controls.NumericControl
import com.rawlab.android.engine.AnalogNegativeScanPreset
import com.rawlab.android.engine.AnalogNegativeScanSettings

@Composable
internal fun AnalogNegativeScanControls(
    scan: AnalogNegativeScanSettings,
    enabled: Boolean,
    onUpdate: (AnalogNegativeScanSettings, Boolean) -> Unit,
) {
    val activePresetId = AnalogNegativeScanPreset.selectionId(scan)
    val presetOptions = buildList {
        AnalogNegativeScanPreset.entries.forEach { preset ->
            add(preset.id to stringResource(preset.titleRes))
        }
        if (activePresetId == AnalogNegativeScanPreset.CUSTOM_ID) {
            add(AnalogNegativeScanPreset.CUSTOM_ID to stringResource(R.string.analog_scan_preset_custom))
        }
    }
    var showSpectrum by rememberSaveable { mutableStateOf(false) }

    Column(Modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(6.dp)) {
        AnalogDropdownRow(
            label = stringResource(R.string.analog_scan_preset),
            selectedValue = activePresetId,
            options = presetOptions,
            enabled = enabled,
            tag = "analog.film.scanPreset",
            onSelect = { id ->
                AnalogNegativeScanPreset.byId(id)?.let { preset ->
                    onUpdate(preset.settings, false)
                }
            },
        )

        Row(
            Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(stringResource(R.string.analog_scan_auto_wb), style = MaterialTheme.typography.bodyMedium)
            Switch(
                checked = scan.autoWb == "smaller_cast",
                onCheckedChange = { on ->
                    onUpdate(scan.copy(autoWb = if (on) "smaller_cast" else "off"), false)
                },
                enabled = enabled,
                modifier = Modifier.testTag("analog.film.scan.autoWb"),
            )
        }

        NumericControl(
            label = R.string.analog_scan_exposure,
            value = scan.exposureEv.toFloat(),
            range = -4f..4f,
            unit = "EV",
            enabled = enabled,
            defaultValue = 0f,
            stepOverride = 0.05f,
            onValue = { v, d -> onUpdate(scan.copy(exposureEv = v.toDouble().coerceIn(-4.0, 4.0)), d) },
            onReset = { onUpdate(scan.copy(exposureEv = 0.0), false) },
        )

        NumericControl(
            label = R.string.analog_scan_contrast,
            value = scan.contrast.toFloat(),
            range = 0.5f..2.0f,
            unit = "",
            enabled = enabled,
            defaultValue = 1.0f,
            stepOverride = 0.05f,
            onValue = { v, d -> onUpdate(scan.copy(contrast = v.toDouble().coerceIn(0.5, 2.0)), d) },
            onReset = { onUpdate(scan.copy(contrast = 1.0), false) },
        )

        NumericControl(
            label = R.string.analog_scan_cyan,
            value = (scan.cyan * 100.0).toFloat(),
            range = -100f..100f,
            unit = "%",
            enabled = enabled,
            defaultValue = 0f,
            stepOverride = 1f,
            onValue = { v, d -> onUpdate(scan.copy(cyan = (v / 100.0).coerceIn(-1.0, 1.0)), d) },
            onReset = { onUpdate(scan.copy(cyan = 0.0), false) },
        )

        NumericControl(
            label = R.string.analog_scan_magenta,
            value = (scan.magenta * 100.0).toFloat(),
            range = -100f..100f,
            unit = "%",
            enabled = enabled,
            defaultValue = 0f,
            stepOverride = 1f,
            onValue = { v, d -> onUpdate(scan.copy(magenta = (v / 100.0).coerceIn(-1.0, 1.0)), d) },
            onReset = { onUpdate(scan.copy(magenta = 0.0), false) },
        )

        NumericControl(
            label = R.string.analog_scan_yellow,
            value = (scan.yellow * 100.0).toFloat(),
            range = -100f..100f,
            unit = "%",
            enabled = enabled,
            defaultValue = 0f,
            stepOverride = 1f,
            onValue = { v, d -> onUpdate(scan.copy(yellow = (v / 100.0).coerceIn(-1.0, 1.0)), d) },
            onReset = { onUpdate(scan.copy(yellow = 0.0), false) },
        )

        TextButton(onClick = { showSpectrum = !showSpectrum }) {
            Text(stringResource(R.string.analog_scan_spectrum))
        }
        if (showSpectrum) {
            NumericControl(
                label = R.string.analog_scan_red_nm,
                value = scan.redNm.toFloat(),
                range = 590f..700f,
                unit = "nm",
                enabled = enabled,
                defaultValue = 650f,
                stepOverride = 1f,
                onValue = { v, d -> onUpdate(scan.copy(redNm = v.toDouble().coerceIn(590.0, 700.0)), d) },
                onReset = { onUpdate(scan.copy(redNm = 650.0), false) },
            )
            NumericControl(
                label = R.string.analog_scan_green_nm,
                value = scan.greenNm.toFloat(),
                range = 500f..590f,
                unit = "nm",
                enabled = enabled,
                defaultValue = 545f,
                stepOverride = 1f,
                onValue = { v, d -> onUpdate(scan.copy(greenNm = v.toDouble().coerceIn(500.0, 590.0)), d) },
                onReset = { onUpdate(scan.copy(greenNm = 545.0), false) },
            )
            NumericControl(
                label = R.string.analog_scan_blue_nm,
                value = scan.blueNm.toFloat(),
                range = 410f..495f,
                unit = "nm",
                enabled = enabled,
                defaultValue = 450f,
                stepOverride = 1f,
                onValue = { v, d -> onUpdate(scan.copy(blueNm = v.toDouble().coerceIn(410.0, 495.0)), d) },
                onReset = { onUpdate(scan.copy(blueNm = 450.0), false) },
            )
            NumericControl(
                label = R.string.analog_scan_bandwidth_nm,
                value = scan.bandwidthNm.toFloat(),
                range = 10f..100f,
                unit = "nm",
                enabled = enabled,
                defaultValue = 40f,
                stepOverride = 1f,
                onValue = { v, d -> onUpdate(scan.copy(bandwidthNm = v.toDouble().coerceIn(10.0, 100.0)), d) },
                onReset = { onUpdate(scan.copy(bandwidthNm = 40.0), false) },
            )
        }
    }
}
