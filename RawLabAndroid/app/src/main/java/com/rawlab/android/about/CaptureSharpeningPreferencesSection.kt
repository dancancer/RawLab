package com.rawlab.android.about

import androidx.compose.foundation.layout.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.settings.CaptureSharpeningDefaultRadiusMode
import com.rawlab.android.settings.CaptureSharpeningDefaults
import com.rawlab.android.settings.CaptureSharpeningSettings
import java.util.Locale
import kotlin.math.roundToInt

@Composable
internal fun CaptureSharpeningPreferencesSection() {
    val context = LocalContext.current
    var defaults by remember(context) { mutableStateOf(CaptureSharpeningDefaults.load(context)) }
    fun update(next: CaptureSharpeningDefaults) {
        val clean = next.normalized()
        defaults = clean
        CaptureSharpeningDefaults.save(context, clean)
    }
    HorizontalDivider()
    Column(
        modifier = Modifier.fillMaxWidth().testTag("settings.captureSharpening"),
        verticalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        Text(
            stringResource(R.string.settings_capture_sharpening_section),
            style = MaterialTheme.typography.titleSmall,
        )
        Text(
            stringResource(R.string.settings_capture_sharpening_description),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        val enableLabel = stringResource(R.string.settings_capture_sharpening_default_enabled)
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(enableLabel, Modifier.weight(1f))
            Switch(
                checked = defaults.enabled,
                onCheckedChange = { update(defaults.copy(enabled = it)) },
                modifier = Modifier
                    .testTag("settings.captureSharpening.enabled")
                    .semantics { contentDescription = enableLabel },
            )
        }
        Text(
            stringResource(R.string.settings_capture_sharpening_initial_radius),
            style = MaterialTheme.typography.labelMedium,
            color = if (defaults.enabled) MaterialTheme.colorScheme.onSurface else MaterialTheme.colorScheme.onSurfaceVariant,
        )
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            FilterChip(
                selected = defaults.radiusMode == CaptureSharpeningDefaultRadiusMode.AUTO,
                onClick = { update(defaults.copy(radiusMode = CaptureSharpeningDefaultRadiusMode.AUTO)) },
                enabled = defaults.enabled,
                label = { Text(stringResource(R.string.settings_capture_sharpening_mode_auto)) },
                modifier = Modifier.testTag("settings.captureSharpening.mode.auto"),
            )
            FilterChip(
                selected = defaults.radiusMode == CaptureSharpeningDefaultRadiusMode.FIXED,
                onClick = { update(defaults.copy(radiusMode = CaptureSharpeningDefaultRadiusMode.FIXED)) },
                enabled = defaults.enabled,
                label = { Text(stringResource(R.string.settings_capture_sharpening_mode_fixed)) },
                modifier = Modifier.testTag("settings.captureSharpening.mode.fixed"),
            )
        }
        if (defaults.radiusMode == CaptureSharpeningDefaultRadiusMode.FIXED) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(
                    stringResource(R.string.settings_capture_sharpening_fixed_radius),
                    style = MaterialTheme.typography.bodySmall,
                    modifier = Modifier.weight(1f),
                )
                Text(
                    String.format(Locale.US, "%.2f px", defaults.clampedRadiusPx),
                    style = MaterialTheme.typography.labelMedium,
                    modifier = Modifier.testTag("settings.captureSharpening.fixedRadius.value"),
                )
            }
            Slider(
                value = defaults.clampedRadiusPx,
                onValueChange = { raw ->
                    val snapped = ((raw * 50f).roundToInt() / 50f)
                        .coerceIn(CaptureSharpeningSettings.MIN_RADIUS, CaptureSharpeningSettings.MAX_RADIUS)
                    update(defaults.copy(radiusPx = snapped))
                },
                valueRange = CaptureSharpeningSettings.MIN_RADIUS..CaptureSharpeningSettings.MAX_RADIUS,
                enabled = defaults.enabled,
                modifier = Modifier.fillMaxWidth().testTag("settings.captureSharpening.fixedRadius"),
            )
        }
    }
    HorizontalDivider()
}
