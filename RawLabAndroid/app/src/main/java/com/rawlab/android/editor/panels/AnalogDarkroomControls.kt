package com.rawlab.android.editor.panels

import androidx.annotation.StringRes
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.controls.NumericControl
import com.rawlab.android.engine.AnalogBridge
import com.rawlab.android.engine.FilmEmulsionSettings
import com.rawlab.android.engine.OpticalDiffusionSettings
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlin.math.roundToInt

@Composable
internal fun AnalogDarkroomControls(
    diffusionJson: String?,
    filmJson: String?,
    exifFocal35mm: Float?,
    licenseVersion: Int,
    enabled: Boolean,
    onChange: (String?, String?, Boolean) -> Unit,
    onOpenLicenseDialog: () -> Unit,
) {
    val catalog by AnalogBridge.catalogFlow.collectAsState()
    val license by AnalogBridge.licenseFlow.collectAsState()
    LaunchedEffect(licenseVersion) {
        withContext(Dispatchers.IO) {
            if (AnalogBridge.catalogFlow.value == null) AnalogBridge.catalog()
            AnalogBridge.licenseStatus()
        }
    }
    val diffusion = remember(diffusionJson) { OpticalDiffusionSettings.fromJson(diffusionJson) }
    val film = remember(filmJson) { FilmEmulsionSettings.fromJson(filmJson) }
    val activeStock = remember(catalog, film.stock) { catalog?.findStock(film.stock) }
    val activeDiff = remember(catalog, diffusion.family, diffusion.preset) {
        catalog?.findDiffusion(diffusion.family, diffusion.preset)
    }

    var showDiffAdvanced by rememberSaveable { mutableStateOf(false) }
    var showFilmAdvanced by rememberSaveable { mutableStateOf(false) }

    fun emitDiffusion(next: OpticalDiffusionSettings, dragging: Boolean) {
        onChange(next.toNormalizedJson(diffusionJson), filmJson, dragging)
    }

    fun emitFilm(next: FilmEmulsionSettings, dragging: Boolean) {
        onChange(diffusionJson, next.toNormalizedJson(filmJson), dragging)
    }

    Surface(
        modifier = Modifier.fillMaxWidth().padding(horizontal = 12.dp, vertical = 6.dp).testTag("analog.darkroom.panel"),
        shape = RoundedCornerShape(8.dp),
        tonalElevation = 1.dp,
        border = BorderStroke(1.dp, MaterialTheme.colorScheme.outlineVariant),
    ) {
        Column(Modifier.fillMaxWidth().padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(
                Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = stringResource(R.string.analog_darkroom_title),
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.SemiBold,
                )
                TextButton(
                    onClick = { onChange(null, null, false) },
                    enabled = enabled && (diffusionJson != null || filmJson != null),
                    modifier = Modifier.testTag("analog.resetAll"),
                ) {
                    Text(stringResource(R.string.analog_reset_all))
                }
            }

            OutlinedButton(
                onClick = onOpenLicenseDialog,
                modifier = Modifier.testTag("analog.license.badge"),
            ) {
                Text(
                    text = stringResource(
                        if (license.licensed) R.string.analog_license_active else R.string.analog_license_free_cta,
                    ),
                    style = MaterialTheme.typography.labelMedium,
                )
            }

            HorizontalDivider()

            // Stage 1: Optical Diffusion
            Row(
                Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(
                        text = stringResource(R.string.analog_stage_diffusion),
                        style = MaterialTheme.typography.labelLarge,
                        fontWeight = FontWeight.SemiBold,
                    )
                    if (diffusion.enabled && activeDiff != null) {
                        Text(
                            text = if (activeDiff.isFree) stringResource(R.string.analog_tier_free) else "Pro",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.primary,
                        )
                    }
                }
                Switch(
                    checked = diffusion.enabled,
                    onCheckedChange = { on -> emitDiffusion(diffusion.copy(enabled = on), false) },
                    enabled = enabled,
                    modifier = Modifier.testTag("analog.diffusion.enabled"),
                )
            }

            if (diffusion.enabled) {
                val families = catalog?.diffusionFamilies ?: listOf("Black Pro-Mist", "Glimmer Glass")
                val freeTag = stringResource(R.string.analog_tier_free)
                val hasFreeTag = stringResource(R.string.analog_has_free)
                AnalogDropdownRow(
                    label = stringResource(R.string.analog_filter_family),
                    selectedValue = diffusion.family,
                    options = families.map { fam ->
                        val hasFree = catalog?.presetsForFamily(fam)?.any { it.isFree } == true
                        fam to if (hasFree) "$fam · $hasFreeTag" else fam
                    },
                    enabled = enabled,
                    tag = "analog.diffusion.family",
                    onSelect = { fam ->
                        val first = catalog?.presetsForFamily(fam)?.firstOrNull()?.preset ?: diffusion.preset
                        emitDiffusion(diffusion.copy(family = fam, preset = first), false)
                    },
                )

                val presets = catalog?.presetsForFamily(diffusion.family).orEmpty()
                AnalogDropdownRow(
                    label = stringResource(R.string.analog_filter_grade),
                    selectedValue = diffusion.preset,
                    options = presets.map { p -> p.preset to if (p.isFree) "${p.preset} [$freeTag]" else "${p.preset} [Pro]" },
                    enabled = enabled,
                    tag = "analog.diffusion.preset",
                    onSelect = { preset -> emitDiffusion(diffusion.copy(preset = preset), false) },
                )

                NumericControl(
                    label = R.string.analog_diffusion_intensity,
                    value = (diffusion.intensity * 100.0).toFloat(),
                    range = 0f..300f,
                    unit = "%",
                    enabled = enabled,
                    defaultValue = 100f,
                    stepOverride = 1f,
                    onValue = { v, d -> emitDiffusion(diffusion.copy(intensity = (v / 100.0).coerceIn(0.0, 3.0)), d) },
                    onReset = { emitDiffusion(diffusion.copy(intensity = 1.0), false) },
                )

                val focalText = when {
                    diffusion.focalMm != null -> stringResource(R.string.analog_focal_manual, diffusion.focalMm.roundToInt())
                    exifFocal35mm != null && exifFocal35mm > 0f -> stringResource(R.string.analog_focal_exif, exifFocal35mm.roundToInt())
                    else -> stringResource(R.string.analog_focal_default)
                }
                Text(focalText, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)

                TextButton(onClick = { showDiffAdvanced = !showDiffAdvanced }) {
                    Text(stringResource(R.string.analog_diffusion_advanced))
                }
                if (showDiffAdvanced) {
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                        Text(stringResource(R.string.analog_manual_focal_toggle), style = MaterialTheme.typography.bodyMedium)
                        Switch(
                            checked = diffusion.focalMm != null,
                            onCheckedChange = { manual ->
                                emitDiffusion(diffusion.copy(focalMm = if (manual) (exifFocal35mm?.toDouble() ?: 50.0) else null), false)
                            },
                            enabled = enabled,
                        )
                    }
                    if (diffusion.focalMm != null) {
                        NumericControl(
                            label = R.string.analog_focal_length,
                            value = diffusion.focalMm.toFloat(),
                            range = 12f..300f,
                            unit = "mm",
                            enabled = enabled,
                            defaultValue = 50f,
                            stepOverride = 1f,
                            onValue = { v, d -> emitDiffusion(diffusion.copy(focalMm = v.toDouble().coerceIn(12.0, 300.0)), d) },
                            onReset = { emitDiffusion(diffusion.copy(focalMm = 50.0), false) },
                        )
                    }
                    AnalogDropdownRow(
                        label = stringResource(R.string.analog_edge_mode),
                        selectedValue = diffusion.edgeMode,
                        options = listOf(
                            "mirrored" to stringResource(R.string.analog_edge_mirrored),
                            "repeated" to stringResource(R.string.analog_edge_repeated),
                            "vignette" to stringResource(R.string.analog_edge_vignette),
                        ),
                        enabled = enabled,
                        tag = "analog.diffusion.edgeMode",
                        onSelect = { mode -> emitDiffusion(diffusion.copy(edgeMode = mode), false) },
                    )
                    NumericControl(
                        label = R.string.analog_highlight_boost,
                        value = diffusion.highlightBoostEv.toFloat(),
                        range = 0f..4f,
                        unit = "EV",
                        enabled = enabled,
                        defaultValue = 0f,
                        stepOverride = 0.05f,
                        onValue = { v, d -> emitDiffusion(diffusion.copy(highlightBoostEv = v.toDouble().coerceIn(0.0, 4.0)), d) },
                        onReset = { emitDiffusion(diffusion.copy(highlightBoostEv = 0.0), false) },
                    )
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                        Text(stringResource(R.string.analog_highlight_recovery), style = MaterialTheme.typography.bodyMedium)
                        Switch(
                            checked = diffusion.highlightRecovery.enabled,
                            onCheckedChange = { on ->
                                emitDiffusion(diffusion.copy(highlightRecovery = diffusion.highlightRecovery.copy(enabled = on)), false)
                            },
                            enabled = enabled,
                        )
                    }
                    if (diffusion.highlightRecovery.enabled) {
                        NumericControl(
                            label = R.string.analog_recovery_radius,
                            value = diffusion.highlightRecovery.radius.toFloat(),
                            range = 1f..32f,
                            unit = "px",
                            enabled = enabled,
                            defaultValue = 8f,
                            stepOverride = 1f,
                            onValue = { v, d ->
                                emitDiffusion(diffusion.copy(highlightRecovery = diffusion.highlightRecovery.copy(radius = v.toDouble().coerceIn(1.0, 32.0))), d)
                            },
                            onReset = {
                                emitDiffusion(diffusion.copy(highlightRecovery = diffusion.highlightRecovery.copy(radius = 8.0)), false)
                            },
                        )
                        NumericControl(
                            label = R.string.analog_recovery_saturation,
                            value = (diffusion.highlightRecovery.saturation * 100.0).toFloat(),
                            range = 0f..300f,
                            unit = "%",
                            enabled = enabled,
                            defaultValue = 200f,
                            stepOverride = 1f,
                            onValue = { v, d ->
                                emitDiffusion(diffusion.copy(highlightRecovery = diffusion.highlightRecovery.copy(saturation = (v / 100.0).coerceIn(0.0, 3.0))), d)
                            },
                            onReset = {
                                emitDiffusion(diffusion.copy(highlightRecovery = diffusion.highlightRecovery.copy(saturation = 2.0)), false)
                            },
                        )
                    }
                }
            }

            HorizontalDivider()

            // Stage 2: Film Emulsion
            Row(
                Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(
                        text = stringResource(R.string.analog_stage_film),
                        style = MaterialTheme.typography.labelLarge,
                        fontWeight = FontWeight.SemiBold,
                    )
                    if (film.enabled && activeStock != null) {
                        Text(
                            text = if (activeStock.isFree) stringResource(R.string.analog_tier_free) else "Pro",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.primary,
                        )
                    }
                }
                Switch(
                    checked = film.enabled,
                    onCheckedChange = { on -> emitFilm(film.copy(enabled = on), false) },
                    enabled = enabled,
                    modifier = Modifier.testTag("analog.film.enabled"),
                )
            }

            if (film.enabled) {
                val freeTag = stringResource(R.string.analog_tier_free)
                AnalogDropdownRow(
                    label = stringResource(R.string.analog_film_stock),
                    selectedValue = film.stock,
                    options = (catalog?.stocks.orEmpty()).map { s ->
                        s.name to if (s.isFree) "${s.name} [$freeTag]" else "${s.name} [Pro]"
                    },
                    enabled = enabled,
                    tag = "analog.film.stock",
                    onSelect = { stock -> emitFilm(film.copy(stock = stock), false) },
                )

                val formats = catalog?.formats?.takeIf { it.isNotEmpty() } ?: FilmEmulsionSettings.STANDARD_FORMATS
                AnalogDropdownRow(
                    label = stringResource(R.string.analog_film_format),
                    selectedValue = film.format,
                    options = formats.map { it to it },
                    enabled = enabled,
                    tag = "analog.film.format",
                    onSelect = { fmt -> emitFilm(film.copy(format = fmt), false) },
                )

                NumericControl(
                    label = R.string.analog_film_strength,
                    value = (film.strength * 100.0).toFloat(),
                    range = 0f..100f,
                    unit = "%",
                    enabled = enabled,
                    defaultValue = 100f,
                    stepOverride = 1f,
                    onValue = { v, d -> emitFilm(film.copy(strength = (v / 100.0).coerceIn(0.0, 1.0)), d) },
                    onReset = { emitFilm(film.copy(strength = 1.0), false) },
                )

                NumericControl(
                    label = R.string.analog_film_exposure,
                    value = film.exposureEv.toFloat(),
                    range = -4f..4f,
                    unit = "EV",
                    enabled = enabled,
                    defaultValue = 0f,
                    stepOverride = 0.05f,
                    onValue = { v, d -> emitFilm(film.copy(exposureEv = v.toDouble().coerceIn(-4.0, 4.0)), d) },
                    onReset = { emitFilm(film.copy(exposureEv = 0.0), false) },
                )

                TextButton(onClick = { showFilmAdvanced = !showFilmAdvanced }) {
                    Text(stringResource(R.string.analog_film_advanced))
                }
                if (showFilmAdvanced) {
                    val printOptions = buildList {
                        add("auto" to stringResource(R.string.analog_print_auto))
                        add("none" to stringResource(R.string.analog_print_none))
                        catalog?.prints?.forEach { add(it to it) }
                    }
                    AnalogDropdownRow(
                        label = stringResource(R.string.analog_print_profile),
                        selectedValue = film.printProfile,
                        options = printOptions,
                        enabled = enabled,
                        tag = "analog.film.print",
                        onSelect = { p -> emitFilm(film.copy(printProfile = p), false) },
                    )

                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                        Text(stringResource(R.string.analog_halation_toggle), style = MaterialTheme.typography.bodyMedium)
                        Switch(
                            checked = film.halation.enabled,
                            onCheckedChange = { on -> emitFilm(film.copy(halation = film.halation.copy(enabled = on)), false) },
                            enabled = enabled,
                        )
                    }
                    if (film.halation.enabled) {
                        NumericControl(
                            label = R.string.analog_halation_amount,
                            value = (film.halation.amount * 100.0).toFloat(),
                            range = 0f..250f,
                            unit = "%",
                            enabled = enabled,
                            defaultValue = 65f,
                            stepOverride = 1f,
                            onValue = { v, d -> emitFilm(film.copy(halation = film.halation.copy(amount = (v / 100.0).coerceIn(0.0, 2.5))), d) },
                            onReset = { emitFilm(film.copy(halation = film.halation.copy(amount = 0.65)), false) },
                        )
                        NumericControl(
                            label = R.string.analog_halation_threshold,
                            value = film.halation.thresholdEv.toFloat(),
                            range = -1f..5f,
                            unit = "EV",
                            enabled = enabled,
                            defaultValue = 1.6f,
                            stepOverride = 0.05f,
                            onValue = { v, d -> emitFilm(film.copy(halation = film.halation.copy(thresholdEv = v.toDouble().coerceIn(-1.0, 5.0))), d) },
                            onReset = { emitFilm(film.copy(halation = film.halation.copy(thresholdEv = 1.6)), false) },
                        )
                        NumericControl(
                            label = R.string.analog_halation_radius,
                            value = (film.halation.radiusScale * 100.0).toFloat(),
                            range = 25f..400f,
                            unit = "%",
                            enabled = enabled,
                            defaultValue = 100f,
                            stepOverride = 1f,
                            onValue = { v, d -> emitFilm(film.copy(halation = film.halation.copy(radiusScale = (v / 100.0).coerceIn(0.25, 4.0))), d) },
                            onReset = { emitFilm(film.copy(halation = film.halation.copy(radiusScale = 1.0)), false) },
                        )
                    }

                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                        Text(stringResource(R.string.analog_grain_toggle), style = MaterialTheme.typography.bodyMedium)
                        Switch(
                            checked = film.grain.enabled,
                            onCheckedChange = { on -> emitFilm(film.copy(grain = film.grain.copy(enabled = on)), false) },
                            enabled = enabled,
                        )
                    }
                    if (film.grain.enabled) {
                        NumericControl(
                            label = R.string.analog_grain_amount,
                            value = (film.grain.amount * 100.0).toFloat(),
                            range = 0f..250f,
                            unit = "%",
                            enabled = enabled,
                            defaultValue = 100f,
                            stepOverride = 1f,
                            onValue = { v, d -> emitFilm(film.copy(grain = film.grain.copy(amount = (v / 100.0).coerceIn(0.0, 2.5))), d) },
                            onReset = { emitFilm(film.copy(grain = film.grain.copy(amount = 1.0)), false) },
                        )
                        NumericControl(
                            label = R.string.analog_grain_iso,
                            value = film.grain.iso.toFloat(),
                            range = 0f..6400f,
                            unit = "",
                            enabled = enabled,
                            defaultValue = 0f,
                            stepOverride = 25f,
                            onValue = { v, d ->
                                val iso = if (v < 25f) 0.0 else v.toDouble().coerceIn(25.0, 6400.0)
                                emitFilm(film.copy(grain = film.grain.copy(iso = iso)), d)
                            },
                            onReset = { emitFilm(film.copy(grain = film.grain.copy(iso = 0.0)), false) },
                        )
                        val nativeIso = (activeStock?.nativeIso ?: 400.0).roundToInt()
                        Text(
                            text = if (film.grain.iso >= 25.0) {
                                stringResource(R.string.analog_grain_iso_manual, film.grain.iso.roundToInt())
                            } else {
                                stringResource(R.string.analog_grain_iso_native, nativeIso)
                            },
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                        NumericControl(
                            label = R.string.analog_grain_exposure_coupling,
                            value = (film.grain.exposureCoupling * 100.0).toFloat(),
                            range = 0f..200f,
                            unit = "%",
                            enabled = enabled,
                            defaultValue = 100f,
                            stepOverride = 1f,
                            onValue = { v, d -> emitFilm(film.copy(grain = film.grain.copy(exposureCoupling = (v / 100.0).coerceIn(0.0, 2.0))), d) },
                            onReset = { emitFilm(film.copy(grain = film.grain.copy(exposureCoupling = 1.0)), false) },
                        )
                    }

                    NumericControl(
                        label = R.string.analog_lab_vibrance,
                        value = (film.lab.vibrance * 100.0).toFloat(),
                        range = -100f..100f,
                        unit = "%",
                        enabled = enabled,
                        defaultValue = 0f,
                        stepOverride = 1f,
                        onValue = { v, d -> emitFilm(film.copy(lab = film.lab.copy(vibrance = (v / 100.0).coerceIn(-1.0, 1.0))), d) },
                        onReset = { emitFilm(film.copy(lab = film.lab.copy(vibrance = 0.0)), false) },
                    )
                    NumericControl(
                        label = R.string.analog_lab_density,
                        value = (film.lab.density * 100.0).toFloat(),
                        range = -100f..100f,
                        unit = "%",
                        enabled = enabled,
                        defaultValue = 0f,
                        stepOverride = 1f,
                        onValue = { v, d -> emitFilm(film.copy(lab = film.lab.copy(density = (v / 100.0).coerceIn(-1.0, 1.0))), d) },
                        onReset = { emitFilm(film.copy(lab = film.lab.copy(density = 0.0)), false) },
                    )
                    NumericControl(
                        label = R.string.analog_lab_separation,
                        value = (film.lab.separation * 100.0).toFloat(),
                        range = -100f..100f,
                        unit = "%",
                        enabled = enabled,
                        defaultValue = 0f,
                        stepOverride = 1f,
                        onValue = { v, d -> emitFilm(film.copy(lab = film.lab.copy(separation = (v / 100.0).coerceIn(-1.0, 1.0))), d) },
                        onReset = { emitFilm(film.copy(lab = film.lab.copy(separation = 0.0)), false) },
                    )

                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceBetween, verticalAlignment = Alignment.CenterVertically) {
                        Text(stringResource(R.string.analog_acutance_toggle), style = MaterialTheme.typography.bodyMedium)
                        Switch(
                            checked = film.acutance.enabled,
                            onCheckedChange = { on -> emitFilm(film.copy(acutance = film.acutance.copy(enabled = on)), false) },
                            enabled = enabled,
                        )
                    }
                    if (film.acutance.enabled) {
                        NumericControl(
                            label = R.string.analog_acutance_amount,
                            value = (film.acutance.amount * 100.0).toFloat(),
                            range = 0f..150f,
                            unit = "%",
                            enabled = enabled,
                            defaultValue = 25f,
                            stepOverride = 1f,
                            onValue = { v, d -> emitFilm(film.copy(acutance = film.acutance.copy(amount = (v / 100.0).coerceIn(0.0, 1.5))), d) },
                            onReset = { emitFilm(film.copy(acutance = film.acutance.copy(amount = 0.25)), false) },
                        )
                        NumericControl(
                            label = R.string.analog_acutance_radius,
                            value = film.acutance.radius.toFloat(),
                            range = 0.4f..6.0f,
                            unit = "px",
                            enabled = enabled,
                            defaultValue = 1.5f,
                            stepOverride = 0.1f,
                            onValue = { v, d -> emitFilm(film.copy(acutance = film.acutance.copy(radius = v.toDouble().coerceIn(0.4, 6.0))), d) },
                            onReset = { emitFilm(film.copy(acutance = film.acutance.copy(radius = 1.5)), false) },
                        )
                        NumericControl(
                            label = R.string.analog_acutance_ringing,
                            value = (film.acutance.ringing * 100.0).toFloat(),
                            range = 0f..100f,
                            unit = "%",
                            enabled = enabled,
                            defaultValue = 25f,
                            stepOverride = 1f,
                            onValue = { v, d -> emitFilm(film.copy(acutance = film.acutance.copy(ringing = (v / 100.0).coerceIn(0.0, 1.0))), d) },
                            onReset = { emitFilm(film.copy(acutance = film.acutance.copy(ringing = 0.25)), false) },
                        )
                    }
                }
            }

            if (AnalogBridge.requiresProLicenseForExport(diffusion, film, catalog, license)) {
                Surface(
                    shape = RoundedCornerShape(6.dp),
                    color = MaterialTheme.colorScheme.secondaryContainer,
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Column(Modifier.padding(10.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        Text(
                            text = stringResource(R.string.analog_pro_export_notice),
                            style = MaterialTheme.typography.bodySmall,
                        )
                        TextButton(onClick = onOpenLicenseDialog) {
                            Text(stringResource(R.string.analog_activate_pro_cta))
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun AnalogDropdownRow(
    label: String,
    selectedValue: String,
    options: List<Pair<String, String>>,
    enabled: Boolean,
    tag: String,
    onSelect: (String) -> Unit,
) {
    var expanded by remember { mutableStateOf(false) }
    val allOptions = remember(options, selectedValue) {
        if (selectedValue.isNotEmpty() && options.none { it.first == selectedValue }) {
            options + (selectedValue to selectedValue)
        } else {
            options
        }
    }
    val currentLabel = allOptions.firstOrNull { it.first == selectedValue }?.second ?: selectedValue

    Row(
        Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(label, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Box {
            OutlinedButton(
                onClick = { expanded = true },
                enabled = enabled,
                modifier = Modifier.testTag(tag),
            ) {
                Text(currentLabel, style = MaterialTheme.typography.labelMedium)
            }
            DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
                allOptions.forEach { (value, display) ->
                    DropdownMenuItem(
                        text = { Text(display) },
                        onClick = {
                            expanded = false
                            onSelect(value)
                        },
                    )
                }
            }
        }
    }
}

/** 激活失败提示：资源 id 与可选的原因码参数。 */
internal data class AnalogLicenseFailureText(@StringRes val resId: Int, val reason: String? = null)

// 凭据库存不下授权码时单独说明原因；其他原因码照旧附在通用提示后。
internal fun analogLicenseFailureText(reason: String): AnalogLicenseFailureText =
    if (reason == AnalogBridge.CREDENTIAL_STORE_UNAVAILABLE) {
        AnalogLicenseFailureText(R.string.analog_license_credential_store_unavailable)
    } else {
        AnalogLicenseFailureText(R.string.analog_license_failed, reason.ifEmpty { "invalid_token" })
    }

@Composable
internal fun AnalogLicenseDialog(
    licenseVersion: Int,
    onDismiss: () -> Unit,
    onLicenseChanged: () -> Unit,
) {
    val status by AnalogBridge.licenseFlow.collectAsState()
    LaunchedEffect(licenseVersion) {
        withContext(Dispatchers.IO) { AnalogBridge.licenseStatus() }
    }
    val coroutineScope = rememberCoroutineScope()
    var tokenInput by rememberSaveable { mutableStateOf("") }
    var feedback by remember { mutableStateOf<String?>(null) }
    var feedbackIsError by remember { mutableStateOf(false) }
    var busy by remember { mutableStateOf(false) }
    val context = LocalContext.current
    val emptyError = stringResource(R.string.analog_license_empty_error)
    val activatedMsg = stringResource(R.string.analog_license_activated_ok)
    val clearedMsg = stringResource(R.string.analog_license_cleared_ok)

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(stringResource(R.string.analog_license_dialog_title)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(
                    text = if (status.licensed) {
                        stringResource(
                            R.string.analog_license_status_active_detail,
                            status.uid ?: "Pro",
                            "v${status.maxMajor ?: 1}",
                        )
                    } else {
                        stringResource(R.string.analog_license_status_free_detail)
                    },
                    style = MaterialTheme.typography.bodyMedium,
                    fontWeight = FontWeight.Medium,
                )
                Text(
                    text = stringResource(R.string.analog_license_dialog_desc),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                OutlinedTextField(
                    value = tokenInput,
                    onValueChange = { tokenInput = it },
                    enabled = !busy,
                    label = { Text(stringResource(R.string.analog_license_paste_label)) },
                    minLines = 2,
                    maxLines = 4,
                    modifier = Modifier.fillMaxWidth().testTag("analog.license.tokenInput"),
                )
                feedback?.let { msg ->
                    Text(
                        text = msg,
                        style = MaterialTheme.typography.bodySmall,
                        color = if (feedbackIsError) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.primary,
                    )
                }
                if (status.licensed) {
                    Spacer(Modifier.height(2.dp))
                    TextButton(
                        enabled = !busy,
                        onClick = {
                            if (busy) return@TextButton
                            busy = true
                            coroutineScope.launch {
                                try {
                                    withContext(Dispatchers.IO) { AnalogBridge.clearLicense() }
                                    feedback = clearedMsg
                                    feedbackIsError = false
                                    onLicenseChanged()
                                } finally {
                                    busy = false
                                }
                            }
                        },
                        modifier = Modifier.testTag("analog.license.clear"),
                    ) {
                        Text(stringResource(R.string.analog_license_clear))
                    }
                }
            }
        },
        confirmButton = {
            TextButton(
                enabled = !busy,
                onClick = {
                    if (busy) return@TextButton
                    val trimmed = tokenInput.trim()
                    if (trimmed.isEmpty()) {
                        feedback = emptyError
                        feedbackIsError = true
                    } else {
                        busy = true
                        coroutineScope.launch {
                            try {
                                val (ok, result) = withContext(Dispatchers.IO) { AnalogBridge.activateLicense(trimmed) }
                                if (ok && result.licensed) {
                                    tokenInput = ""
                                    feedback = activatedMsg
                                    feedbackIsError = false
                                    onLicenseChanged()
                                } else {
                                    val failure = analogLicenseFailureText(result.reason)
                                    feedback = failure.reason?.let { context.getString(failure.resId, it) }
                                        ?: context.getString(failure.resId)
                                    feedbackIsError = true
                                }
                            } finally {
                                busy = false
                            }
                        }
                    }
                },
                modifier = Modifier.testTag("analog.license.activate"),
            ) {
                Text(stringResource(R.string.analog_license_activate))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) {
                Text(stringResource(R.string.message_close))
            }
        },
    )
}
