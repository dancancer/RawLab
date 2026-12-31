package com.rawlab.android.editor.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance
import com.rawlab.android.editor.controls.NumericControl
import com.rawlab.android.editor.controls.WbProbeActions
import com.rawlab.android.editor.controls.WbProbeControls
import com.rawlab.android.settings.EditSettings

@Composable
internal fun WhiteBalanceToolControls(
    edits: EditSettings,
    calibrated: Boolean,
    rawInput: Boolean,
    neutralTemperature: Float,
    neutralTint: Float,
    parameterEnabled: Boolean,
    wbProbe: WbProbeActions,
    editParameter: (EditSettings, Boolean) -> Unit,
) {
    if (!calibrated) {
        Text(stringResource(R.string.wb_unavailable), Modifier.padding(12.dp), style = MaterialTheme.typography.bodySmall)
        return
    }
    Column {
        if (!rawInput && !edits.isHDREditing) {
            Text(
                stringResource(R.string.adjustment_summary_relative_white_balance),
                Modifier.padding(horizontal = 16.dp, vertical = 4.dp).testTag("wb-relative-note"),
                style = MaterialTheme.typography.labelSmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
        if (!edits.isHDREditing) {
            WbProbeControls(wbProbe, parameterEnabled)
        }
        if (DisplayV5RelativeWhiteBalance.usesRelativeSlider(edits, rawInput)) {
            val wb = DisplayV5RelativeWhiteBalance
            NumericControl(
                R.string.temperature, wb.sliderFromKelvin(edits.temperature), wb.sliderFloatRange, "", parameterEnabled,
                { value, dragging -> editParameter(edits.copy(customWb = false, temperature = wb.kelvinFromSlider(value)), dragging) },
                { editParameter(edits.copy(temperature = wb.zeroKelvinFloat, customWb = false), false) },
                reciprocal = false, defaultValue = 0f, stepOverride = 1f,
            )
            NumericControl(
                R.string.tint, wb.clampedTint(edits.tint), wb.tintFloatRange, "", parameterEnabled,
                { value, dragging -> editParameter(edits.copy(customWb = false, tint = wb.clampedTint(value)), dragging) },
                { editParameter(edits.copy(tint = 0f, customWb = false), false) },
                defaultValue = 0f,
            )
        } else {
            NumericControl(
                R.string.temperature, edits.temperature, 2000f..50000f, "K", parameterEnabled,
                { value, dragging ->
                    val nextCustomWb = if (rawInput || edits.isHDREditing) true else false
                    editParameter(edits.copy(customWb = nextCustomWb, temperature = value), dragging)
                },
                {
                    val nextCustomWb = if (rawInput || edits.isHDREditing) !edits.isLegacyMasterRecipe && edits.tint != neutralTint else false
                    editParameter(edits.copy(temperature = neutralTemperature, customWb = nextCustomWb), false)
                },
                reciprocal = true, defaultValue = neutralTemperature,
            )
            NumericControl(
                R.string.tint, edits.tint, -150f..150f, "", parameterEnabled,
                { value, dragging ->
                    val nextCustomWb = if (rawInput || edits.isHDREditing) {
                        if (!edits.isLegacyMasterRecipe) true else edits.customWb
                    } else false
                    editParameter(edits.copy(customWb = nextCustomWb, tint = value), dragging)
                },
                {
                    val nextTint = if (!edits.isLegacyMasterRecipe || !rawInput) neutralTint else 0f
                    val nextCustomWb = if (rawInput || edits.isHDREditing) edits.customWb && edits.temperature != neutralTemperature else false
                    editParameter(edits.copy(tint = nextTint, customWb = nextCustomWb), false)
                },
                defaultValue = if (!edits.isLegacyMasterRecipe || !rawInput) neutralTint else 0f,
            )
        }
    }
}
