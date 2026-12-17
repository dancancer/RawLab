package com.rawlab.android.ui

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.ArrowDropDown
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.ExportJpegQuality
import com.rawlab.android.format.JpegSizeEstimateState
import com.rawlab.android.format.TiffCompression
import kotlin.math.roundToInt

@Composable
internal fun ExportFormatControls(selected: ExportFormat, onSelect: (ExportFormat) -> Unit,
    modifier: Modifier = Modifier, hdrEditing: Boolean = false, enabled: (ExportFormat) -> Boolean = { true }) {
    var menu by remember { mutableStateOf(false) }
    val formats = ExportFormat.available(hdrEditing)
    Column(modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(stringResource(R.string.export_format), style = MaterialTheme.typography.titleSmall)
        Box {
            OutlinedButton(
                onClick = { menu = true },
                modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp).testTag("export-format"),
            ) {
                Text(
                    exportFormatTitle(selected),
                    modifier = Modifier.weight(1f),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Icon(Icons.Outlined.ArrowDropDown, contentDescription = null)
            }
            DropdownMenu(expanded = menu, onDismissRequest = { menu = false }) {
                formats.forEach { format ->
                    val allowed = enabled(format)
                    DropdownMenuItem(
                        modifier = Modifier
                            .testTag("export-format-${format.name}")
                            .semantics { this.selected = (format == selected) },
                        enabled = allowed,
                        text = {
                            Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                                Text(exportFormatTitle(format), style = MaterialTheme.typography.bodyMedium)
                                Text(
                                    exportFormatDescription(format),
                                    style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                                )
                            }
                        },
                        onClick = {
                            menu = false
                            onSelect(format)
                        },
                    )
                }
            }
        }
    }
}

@Composable
internal fun JpegQualityControls(
    quality: Int,
    onQualityChange: (Int) -> Unit,
    modifier: Modifier = Modifier,
    estimateState: JpegSizeEstimateState? = null,
    isBatch: Boolean = false,
    enabled: Boolean = true,
) {
    val clamped = ExportJpegQuality.clamped(quality)
    val accent = Color(0xFFF2CE48)
    Column(modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.camera_jpeg_quality), style = MaterialTheme.typography.titleSmall)
            Spacer(Modifier.weight(1f))
            Text(
                clamped.toString(),
                style = MaterialTheme.typography.titleSmall.copy(
                    fontWeight = FontWeight.SemiBold,
                    fontFeatureSettings = "tnum",
                ),
                modifier = Modifier.testTag("export-jpeg-quality-value"),
            )
        }
        Slider(
            value = clamped.toFloat(),
            onValueChange = { value -> onQualityChange(ExportJpegQuality.clamped(value.roundToInt())) },
            valueRange = ExportJpegQuality.RANGE.first.toFloat()..ExportJpegQuality.RANGE.last.toFloat(),
            enabled = enabled,
            colors = SliderDefaults.colors(
                thumbColor = accent,
                activeTrackColor = accent,
            ),
            modifier = Modifier.fillMaxWidth().testTag("export-jpeg-quality-slider"),
        )
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            ExportJpegQuality.PRESETS.forEach { preset ->
                val isSelected = clamped == preset
                OutlinedButton(
                    onClick = { onQualityChange(preset) },
                    enabled = enabled,
                    shape = RoundedCornerShape(8.dp),
                    border = BorderStroke(1.dp, if (isSelected) accent else MaterialTheme.colorScheme.outline),
                    colors = ButtonDefaults.outlinedButtonColors(
                        containerColor = if (isSelected) accent.copy(alpha = 0.16f) else Color.Transparent,
                        contentColor = if (isSelected) accent else MaterialTheme.colorScheme.onSurfaceVariant,
                    ),
                    contentPadding = PaddingValues(horizontal = 8.dp, vertical = 6.dp),
                    modifier = Modifier
                        .weight(1f)
                        .heightIn(min = 48.dp)
                        .testTag("export-jpeg-quality-preset-$preset"),
                ) {
                    Text(
                        preset.toString(),
                        style = MaterialTheme.typography.labelLarge.copy(fontFeatureSettings = "tnum"),
                    )
                }
            }
        }
        val estimateText = when (estimateState) {
            null, JpegSizeEstimateState.Idle -> null
            JpegSizeEstimateState.Estimating -> stringResource(R.string.export_estimating_size)
            is JpegSizeEstimateState.Ready -> {
                val formatted = JpegSizeEstimateState.formatByteCount(estimateState.estimate.estimatedBytes)
                if (isBatch) stringResource(R.string.export_approx_batch_size, formatted)
                else stringResource(R.string.export_approx_size, formatted)
            }
            JpegSizeEstimateState.Unavailable -> "—"
        }
        if (estimateText != null) {
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Text(
                    stringResource(R.string.export_estimated_file_size),
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Spacer(Modifier.weight(1f))
                Text(
                    estimateText,
                    style = MaterialTheme.typography.bodySmall.copy(
                        fontWeight = FontWeight.Medium,
                        fontFeatureSettings = "tnum",
                    ),
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.testTag("export-jpeg-size-estimate"),
                )
            }
        }
    }
}

@Composable
private fun exportFormatTitle(format: ExportFormat): String = stringResource(
    when (format) {
        ExportFormat.JPEG -> R.string.jpeg
        ExportFormat.HDR_JPEG -> R.string.hdr_jpeg
        ExportFormat.PNG -> R.string.png
        ExportFormat.TIFF -> R.string.tiff
        ExportFormat.DNG -> R.string.dng
    }
)

@Composable
private fun exportFormatDescription(format: ExportFormat): String = stringResource(
    when (format) {
        ExportFormat.JPEG -> R.string.jpeg_description
        ExportFormat.HDR_JPEG -> R.string.hdr_jpeg_description
        ExportFormat.PNG -> R.string.png_description
        ExportFormat.TIFF -> R.string.tiff_description
        ExportFormat.DNG -> R.string.dng_description
    }
)

@Composable
internal fun TiffCompressionControls(
    selected: TiffCompression,
    onSelected: (TiffCompression) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    var menu by remember { mutableStateOf(false) }
    Column(modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(stringResource(R.string.tiff_compression), style = MaterialTheme.typography.titleSmall)
        Box {
            OutlinedButton(
                onClick = { menu = true },
                enabled = enabled,
                modifier = Modifier.fillMaxWidth().testTag("export-tiff-compression"),
            ) {
                Text(tiffCompressionLabel(selected), Modifier.weight(1f))
                Icon(Icons.Outlined.ArrowDropDown, contentDescription = null)
            }
            DropdownMenu(expanded = menu && enabled, onDismissRequest = { menu = false }) {
                TiffCompression.entries.forEach { compression ->
                    DropdownMenuItem(
                        modifier = Modifier.testTag("export-tiff-compression-${compression.wireValue}"),
                        text = { Text(tiffCompressionLabel(compression)) },
                        onClick = {
                            menu = false
                            onSelected(compression)
                        },
                    )
                }
            }
        }
    }
}

@Composable
internal fun ExportColorSpaceControls(
    selected: ExportColorSpace,
    onSelected: (ExportColorSpace) -> Unit,
    modifier: Modifier = Modifier,
    hdrEditing: Boolean = false,
    format: ExportFormat? = null,
    enabled: Boolean = true,
) {
    val options = ExportColorSpace.available(hdrEditing, format)
    val effectiveSelected = if (selected in options) selected else ExportColorSpace.SRGB
    var menu by remember { mutableStateOf(false) }
    Column(modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(stringResource(R.string.export_color_space), style = MaterialTheme.typography.titleSmall)
        Box {
            OutlinedButton(
                onClick = { menu = true },
                enabled = enabled && options.size > 1,
                modifier = Modifier.fillMaxWidth().testTag("export-color-space"),
            ) {
                Text(exportColorSpaceLabel(effectiveSelected), Modifier.weight(1f))
                Icon(Icons.Outlined.ArrowDropDown, contentDescription = null)
            }
            DropdownMenu(expanded = menu && enabled && options.size > 1, onDismissRequest = { menu = false }) {
                options.forEach { space ->
                    DropdownMenuItem(
                        modifier = Modifier.testTag("export-color-space-${space.wireValue}"),
                        text = { Text(exportColorSpaceLabel(space)) },
                        onClick = {
                            menu = false
                            onSelected(space)
                        },
                    )
                }
            }
        }
    }
}

@Composable
internal fun ExportPrivacyControls(
    includeLocation: Boolean,
    includeSerialNumbers: Boolean,
    onIncludeLocationChange: (Boolean) -> Unit,
    onIncludeSerialNumbersChange: (Boolean) -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
) {
    Column(modifier.fillMaxWidth(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(stringResource(R.string.export_metadata_privacy), style = MaterialTheme.typography.titleSmall)
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                stringResource(R.string.export_include_location),
                style = MaterialTheme.typography.bodyMedium,
                modifier = Modifier.weight(1f).padding(end = 12.dp),
            )
            Switch(
                checked = includeLocation,
                onCheckedChange = onIncludeLocationChange,
                enabled = enabled,
                modifier = Modifier.testTag("export-include-location"),
            )
        }
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Text(
                stringResource(R.string.export_include_serial_numbers),
                style = MaterialTheme.typography.bodyMedium,
                modifier = Modifier.weight(1f).padding(end = 12.dp),
            )
            Switch(
                checked = includeSerialNumbers,
                onCheckedChange = onIncludeSerialNumbersChange,
                enabled = enabled,
                modifier = Modifier.testTag("export-include-serial-numbers"),
            )
        }
        Text(
            stringResource(R.string.export_privacy_hint),
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
}

@Composable
internal fun tiffCompressionLabel(compression: TiffCompression): String = when (compression) {
    TiffCompression.DEFLATE -> stringResource(R.string.tiff_compression_deflate)
    TiffCompression.LZW -> stringResource(R.string.tiff_compression_lzw)
}

@Composable
internal fun exportColorSpaceLabel(colorSpace: ExportColorSpace): String = when (colorSpace) {
    ExportColorSpace.SRGB -> stringResource(R.string.color_space_srgb)
    ExportColorSpace.DISPLAY_P3 -> stringResource(R.string.color_space_display_p3)
    ExportColorSpace.ADOBE_RGB -> stringResource(R.string.color_space_adobe_rgb)
    ExportColorSpace.PROPHOTO_RGB -> stringResource(R.string.color_space_prophoto_rgb)
}
