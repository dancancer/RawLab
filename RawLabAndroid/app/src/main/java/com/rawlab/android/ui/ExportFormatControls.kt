package com.rawlab.android.ui

import androidx.compose.foundation.border
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.ArrowDropDown
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.TiffCompression

@Composable
internal fun ExportFormatControls(selected: ExportFormat, onSelect: (ExportFormat) -> Unit,
    modifier: Modifier = Modifier, hdrEditing: Boolean = false, enabled: (ExportFormat) -> Boolean = { true }) {
    Column(modifier.fillMaxWidth().selectableGroup(), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        ExportFormat.available(hdrEditing).forEach { format ->
            val title = when (format) {
                ExportFormat.JPEG -> R.string.jpeg
                ExportFormat.HDR_JPEG -> R.string.hdr_jpeg
                ExportFormat.PNG -> R.string.png
                ExportFormat.TIFF -> R.string.tiff
                ExportFormat.DNG -> R.string.dng
            }
            val description = when (format) {
                ExportFormat.JPEG -> R.string.jpeg_description
                ExportFormat.HDR_JPEG -> R.string.hdr_jpeg_description
                ExportFormat.PNG -> R.string.png_description
                ExportFormat.TIFF -> R.string.tiff_description
                ExportFormat.DNG -> R.string.dng_description
            }
            val allowed = enabled(format)
            Row(Modifier.fillMaxWidth().heightIn(min = 80.dp)
                .border(1.dp, if (format == selected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.outline,
                    RoundedCornerShape(6.dp))
                .selectable(format == selected, enabled = allowed, role = Role.RadioButton, onClick = { onSelect(format) })
                .alpha(if (allowed) 1f else .5f)
                .testTag("export-format-${format.name}").padding(12.dp), verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                RadioButton(selected == format, onClick = null, enabled = allowed)
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(stringResource(title), style = MaterialTheme.typography.titleSmall)
                    Text(stringResource(description), style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
            }
        }
    }
}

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
