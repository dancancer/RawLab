package com.rawlab.android.editor.ui

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Info
import androidx.compose.material.icons.outlined.Warning
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.editor.PendingLookCompatibility
import com.rawlab.android.editor.PendingXmpLook
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.looks.LUTCompatibility
import com.rawlab.android.looks.XmpImport
import com.rawlab.android.looks.XmpImportError
import com.rawlab.android.looks.XmpImportException
import com.rawlab.android.looks.XmpPresetImportDraft
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.presets.AdjustmentPreset
import com.rawlab.android.presets.AdjustmentPresetException
import com.rawlab.android.presets.AdjustmentPresetStore
import com.rawlab.android.presets.PresetFailure
import com.rawlab.android.ui.AppIcons
import java.io.File
import java.io.IOException

internal fun readXmpDocumentFromUri(context: Context, uri: Uri): Pair<String, ByteArray> {
    val resolver = context.contentResolver
    val name = runCatching {
        resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
            if (cursor.moveToFirst()) cursor.getString(0) else null
        }
    }.getOrNull()?.takeIf { it.isNotBlank() } ?: uri.lastPathSegment?.substringAfterLast('/') ?: "import.xmp"
    val stream = resolver.openInputStream(uri) ?: throw XmpImportException(XmpImportError.IoError("io_error", ""))
    val bytes = stream.use { XmpImport.readBoundedBytes(it) }
    return name to bytes
}

@Composable
internal fun XmpLookImportDialogHost(
    pending: PendingLookCompatibility,
    xmp: PendingXmpLook,
    storage: PhotoStorage,
    finish: (LUTCompatibility?) -> Unit,
) {
    when (xmp) {
        is PendingXmpLook.EnhancedProfile -> {
            XmpEnhancedProfileDialog(
                xmp = xmp,
                onCancel = { finish(null) },
                onConfirm = { finish(pending.draft) },
            )
        }
        is PendingXmpLook.ParametricRouting -> {
            var routeToPreset by rememberSaveable(pending.uri.toString()) { mutableStateOf(false) }
            if (routeToPreset) {
                val presetStore = remember(storage) {
                    AdjustmentPresetStore(File(storage.appContext.filesDir, "presets"))
                }
                val lookName: (String, String) -> String? = remember(storage) {
                    { kind, id ->
                        when (kind) {
                            "managed" -> storage.looks().firstOrNull { it.id == id }?.name
                            "builtin" -> storage.looks().firstOrNull { !it.managed && it.id == id }?.name
                            else -> null
                        }
                    }
                }
                XmpPresetImportDialog(
                    draft = XmpPresetImportDraft(xmp.sourceName, xmp.inspection),
                    presetStore = presetStore,
                    lookName = lookName,
                    onCancel = { finish(null) },
                    onImported = { finish(null) },
                )
            } else {
                XmpParametricRoutingDialog(
                    xmp = xmp,
                    onCancel = { finish(null) },
                    onImportToPresets = { routeToPreset = true },
                )
            }
        }
    }
}

@Composable
internal fun XmpEnhancedProfileDialog(
    xmp: PendingXmpLook.EnhancedProfile,
    onCancel: () -> Unit,
    onConfirm: () -> Unit,
) {
    val report = xmp.conversion.report
    val warnings = remember(report) { report.localizedWarnings }
    var skippedExpanded by rememberSaveable(xmp.sourceHash) { mutableStateOf(true) }

    Dialog(
        onDismissRequest = onCancel,
        properties = DialogProperties(usePlatformDefaultWidth = false),
    ) {
        Surface(
            modifier = Modifier
                .fillMaxWidth(.94f)
                .widthIn(max = 560.dp)
                .fillMaxHeight(.86f)
                .testTag("xmp-enhanced-profile-dialog"),
            shape = MaterialTheme.shapes.large,
        ) {
            Column(
                modifier = Modifier.padding(20.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.Top,
                ) {
                    Column(
                        modifier = Modifier.weight(1f).padding(end = 8.dp),
                        verticalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        Text(
                            text = stringResource(R.string.xmp_import_enhanced_profile_title),
                            style = MaterialTheme.typography.titleLarge,
                        )
                        Text(
                            text = xmp.conversion.displayName,
                            style = MaterialTheme.typography.titleMedium,
                            modifier = Modifier.testTag("xmp-look-profile-name"),
                        )
                        Text(
                            text = xmp.sourceName,
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                        report.copyright?.takeIf { it.isNotBlank() }?.let { copyright ->
                            Text(
                                text = copyright,
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    }
                    Surface(
                        color = MaterialTheme.colorScheme.primary.copy(alpha = 0.14f),
                        shape = MaterialTheme.shapes.small,
                        border = BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.45f)),
                        modifier = Modifier.testTag("xmp-look-approximate-badge"),
                    ) {
                        Row(
                            modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
                            horizontalArrangement = Arrangement.spacedBy(4.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Icon(
                                imageVector = Icons.Outlined.Warning,
                                contentDescription = null,
                                tint = MaterialTheme.colorScheme.primary,
                                modifier = Modifier.size(16.dp),
                            )
                            Text(
                                text = stringResource(R.string.lut_approximate_badge),
                                style = MaterialTheme.typography.labelSmall,
                                color = MaterialTheme.colorScheme.primary,
                            )
                        }
                    }
                }

                Surface(
                    color = MaterialTheme.colorScheme.surfaceContainerHigh,
                    shape = MaterialTheme.shapes.medium,
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    Column(
                        modifier = Modifier.padding(12.dp),
                        verticalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        Text(
                            text = stringResource(R.string.xmp_enhanced_profile_conversion_note),
                            style = MaterialTheme.typography.bodyMedium,
                        )
                        Text(
                            text = stringResource(R.string.xmp_detached_look_notice),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }

                Column(
                    modifier = Modifier
                        .weight(1f, fill = false)
                        .verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    if (warnings.isNotEmpty()) {
                        Surface(
                            color = MaterialTheme.colorScheme.primary.copy(alpha = 0.1f),
                            shape = MaterialTheme.shapes.medium,
                            modifier = Modifier.fillMaxWidth().testTag("xmp-look-warnings"),
                        ) {
                            Column(
                                modifier = Modifier.padding(10.dp),
                                verticalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                warnings.forEach { warning ->
                                    Row(
                                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                                        verticalAlignment = Alignment.Top,
                                    ) {
                                        Icon(
                                            imageVector = Icons.Outlined.Warning,
                                            contentDescription = null,
                                            tint = MaterialTheme.colorScheme.primary,
                                            modifier = Modifier.size(16.dp).padding(top = 2.dp),
                                        )
                                        Text(warning, style = MaterialTheme.typography.bodySmall)
                                    }
                                }
                            }
                        }
                    }

                    if (report.skippedItems.isNotEmpty()) {
                        XmpDisclosure(
                            title = stringResource(
                                R.string.xmp_skipped_items_section,
                                report.skippedItems.size.toString(),
                            ),
                            expanded = skippedExpanded,
                            onToggle = { skippedExpanded = !skippedExpanded },
                            tag = "xmp-look-skipped",
                        ) {
                            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                report.skippedItems.forEach { item ->
                                    Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                                        Text(item.key, style = MaterialTheme.typography.labelMedium)
                                        Text(
                                            text = item.localizedReason(),
                                            style = MaterialTheme.typography.bodySmall,
                                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                                        )
                                    }
                                }
                            }
                        }
                    }
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.End,
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    TextButton(
                        onClick = onCancel,
                        modifier = Modifier.testTag("xmp-look-cancel"),
                    ) {
                        Text(stringResource(R.string.cancel))
                    }
                    Spacer(Modifier.width(8.dp))
                    Button(
                        onClick = onConfirm,
                        modifier = Modifier.testTag("xmp-look-confirm"),
                    ) {
                        Text(stringResource(R.string.import_look))
                    }
                }
            }
        }
    }
}

@Composable
internal fun XmpParametricRoutingDialog(
    xmp: PendingXmpLook.ParametricRouting,
    onCancel: () -> Unit,
    onImportToPresets: () -> Unit,
) {
    AlertDialog(
        onDismissRequest = onCancel,
        icon = {
            Icon(
                imageVector = Icons.Outlined.Warning,
                contentDescription = null,
                tint = MaterialTheme.colorScheme.primary,
            )
        },
        title = {
            Text(stringResource(R.string.xmp_parametric_title))
        },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text(
                    text = stringResource(R.string.xmp_parametric_look_routing_title),
                    style = MaterialTheme.typography.titleSmall,
                )
                Text(
                    text = stringResource(
                        R.string.xmp_parametric_look_routing_body,
                        xmp.sourceName,
                        xmp.inspection.report.mappedFields.size.toString(),
                    ),
                    style = MaterialTheme.typography.bodyMedium,
                )
            }
        },
        confirmButton = {
            Button(
                onClick = onImportToPresets,
                modifier = Modifier.testTag("xmp-look-routing-import-preset"),
            ) {
                Text(stringResource(R.string.xmp_route_to_presets_button))
            }
        },
        dismissButton = {
            TextButton(
                onClick = onCancel,
                modifier = Modifier.testTag("xmp-look-routing-cancel"),
            ) {
                Text(stringResource(R.string.cancel))
            }
        },
    )
}

@Composable
internal fun XmpPresetImportDialog(
    draft: XmpPresetImportDraft,
    presetStore: AdjustmentPresetStore,
    lookName: (String, String) -> String?,
    onCancel: () -> Unit,
    onImported: () -> Unit,
) {
    val focus = LocalFocusManager.current
    val report = draft.inspection.report
    val mappedFields = remember(report) { report.mappedTransferFields }
    val warnings = remember(report) { report.localizedWarnings }
    var presetName by rememberSaveable(draft.sourceName) { mutableStateOf(draft.inspection.displayName) }
    var mappedExpanded by rememberSaveable(draft.sourceName) { mutableStateOf(true) }
    var skippedExpanded by rememberSaveable(draft.sourceName) { mutableStateOf(true) }
    var message by remember { mutableStateOf<String?>(null) }
    var overwriteCandidate by remember { mutableStateOf<Pair<AdjustmentPreset, AdjustmentPayload>?>(null) }

    fun confirmImport() {
        val payload = report.presetPayload
        if (payload == null) {
            message = XmpImportError.NothingMappable.localizedMessage()
            return
        }
        try {
            presetStore.create(presetName, payload)
            onImported()
        } catch (duplicate: AdjustmentPresetException) {
            if (duplicate.reason == PresetFailure.DUPLICATE_NAME && duplicate.existing != null) {
                overwriteCandidate = duplicate.existing to payload
            } else {
                message = presetErrorMessage(duplicate)
            }
        } catch (failure: Exception) {
            message = presetErrorMessage(failure)
        }
    }

    Dialog(
        onDismissRequest = onCancel,
        properties = DialogProperties(usePlatformDefaultWidth = false),
    ) {
        Surface(
            modifier = Modifier
                .fillMaxWidth(.95f)
                .widthIn(max = 600.dp)
                .fillMaxHeight(.9f)
                .imePadding()
                .testTag("xmp-preset-import-dialog"),
            shape = MaterialTheme.shapes.large,
        ) {
            Column(
                modifier = Modifier.padding(20.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.SpaceBetween,
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Text(
                        text = stringResource(R.string.xmp_import_preset_title),
                        style = MaterialTheme.typography.titleLarge,
                        modifier = Modifier.weight(1f),
                    )
                    TextButton(
                        onClick = onCancel,
                        modifier = Modifier.testTag("xmp-preset-cancel"),
                    ) {
                        Text(stringResource(R.string.cancel))
                    }
                }

                OutlinedTextField(
                    value = presetName,
                    onValueChange = { presetName = it; message = null },
                    label = { Text(stringResource(R.string.preset_name)) },
                    singleLine = true,
                    keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done),
                    keyboardActions = KeyboardActions(onDone = { focus.clearFocus() }),
                    modifier = Modifier.fillMaxWidth().testTag("xmp-preset-name"),
                )

                val metaLine = buildString {
                    append(draft.sourceName)
                    report.copyright?.takeIf { it.isNotBlank() }?.let { append(" · ").append(it) }
                }
                Text(
                    text = metaLine,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )

                Surface(
                    color = MaterialTheme.colorScheme.surfaceContainerHigh,
                    shape = MaterialTheme.shapes.medium,
                    modifier = Modifier.fillMaxWidth().testTag("xmp-preset-detached-notice"),
                ) {
                    Row(
                        modifier = Modifier.padding(10.dp),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalAlignment = Alignment.Top,
                    ) {
                        Icon(
                            imageVector = Icons.Outlined.Info,
                            contentDescription = null,
                            tint = MaterialTheme.colorScheme.onSurfaceVariant,
                            modifier = Modifier.size(16.dp).padding(top = 2.dp),
                        )
                        Text(
                            text = stringResource(R.string.xmp_detached_preset_notice),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }

                if (warnings.isNotEmpty()) {
                    Surface(
                        color = MaterialTheme.colorScheme.primary.copy(alpha = 0.12f),
                        shape = MaterialTheme.shapes.medium,
                        border = BorderStroke(1.dp, MaterialTheme.colorScheme.primary.copy(alpha = 0.35f)),
                        modifier = Modifier.fillMaxWidth().testTag("xmp-preset-warnings"),
                    ) {
                        Column(
                            modifier = Modifier.padding(10.dp),
                            verticalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            warnings.forEach { warning ->
                                Row(
                                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                                    verticalAlignment = Alignment.Top,
                                ) {
                                    Icon(
                                        imageVector = Icons.Outlined.Warning,
                                        contentDescription = null,
                                        tint = MaterialTheme.colorScheme.primary,
                                        modifier = Modifier.size(16.dp).padding(top = 2.dp),
                                    )
                                    Text(warning, style = MaterialTheme.typography.bodySmall)
                                }
                            }
                        }
                    }
                }

                Column(
                    modifier = Modifier
                        .weight(1f)
                        .verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    val summary = report.presetPayload?.let { adjustmentSummary(it) }
                    XmpDisclosure(
                        title = stringResource(R.string.xmp_mapped_items_section, mappedFields.size.toString()),
                        expanded = mappedExpanded,
                        onToggle = { mappedExpanded = !mappedExpanded },
                        tag = "xmp-preset-mapped",
                    ) {
                        if (mappedFields.isEmpty()) {
                            Text(
                                text = stringResource(R.string.xmp_no_mapped_items),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        } else {
                            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                mappedFields.forEach { field ->
                                    Row(
                                        modifier = Modifier.fillMaxWidth(),
                                        horizontalArrangement = Arrangement.SpaceBetween,
                                        verticalAlignment = Alignment.CenterVertically,
                                    ) {
                                        Text(
                                            text = field.title,
                                            style = MaterialTheme.typography.labelLarge,
                                            modifier = Modifier.weight(1f).padding(end = 8.dp),
                                        )
                                        summary?.let { s ->
                                            Text(
                                                text = s.valueText(field, lookName),
                                                style = MaterialTheme.typography.bodyMedium,
                                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                            )
                                        }
                                    }
                                }
                            }
                        }
                    }

                    HorizontalDivider()

                    XmpDisclosure(
                        title = stringResource(
                            R.string.xmp_skipped_items_section,
                            report.skippedItems.size.toString(),
                        ),
                        expanded = skippedExpanded,
                        onToggle = { skippedExpanded = !skippedExpanded },
                        tag = "xmp-preset-skipped",
                    ) {
                        if (report.skippedItems.isEmpty()) {
                            Text(
                                text = stringResource(R.string.xmp_no_skipped_items),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        } else {
                            Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                report.skippedItems.forEach { item ->
                                    Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                                        Text(item.key, style = MaterialTheme.typography.labelMedium)
                                        Text(
                                            text = item.localizedReason(),
                                            style = MaterialTheme.typography.bodySmall,
                                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                                        )
                                    }
                                }
                            }
                        }
                    }
                }

                message?.let { msg ->
                    Text(
                        text = msg,
                        color = MaterialTheme.colorScheme.error,
                        style = MaterialTheme.typography.bodySmall,
                        modifier = Modifier.testTag("xmp-preset-message"),
                    )
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.End,
                ) {
                    Button(
                        onClick = ::confirmImport,
                        enabled = AdjustmentPreset.normalizedName(presetName).isNotEmpty() && report.presetPayload != null,
                        modifier = Modifier.testTag("xmp-preset-confirm"),
                    ) {
                        Text(stringResource(R.string.xmp_import_preset_confirm))
                    }
                }
            }
        }
    }

    overwriteCandidate?.let { (expected, payload) ->
        AlertDialog(
            onDismissRequest = { overwriteCandidate = null },
            title = { Text(stringResource(R.string.preset_overwrite_confirm)) },
            text = { Text(expected.name) },
            confirmButton = {
                TextButton(
                    onClick = {
                        overwriteCandidate = null
                        try {
                            presetStore.overwrite(expected, payload)
                            onImported()
                        } catch (failure: Exception) {
                            message = presetErrorMessage(failure)
                        }
                    },
                    modifier = Modifier.testTag("xmp-preset-overwrite-confirm"),
                ) {
                    Text(stringResource(R.string.preset_overwrite))
                }
            },
            dismissButton = {
                Column {
                    TextButton(
                        onClick = {
                            overwriteCandidate = null
                            presetName = ""
                            message = AppStrings.text(R.string.preset_another_name)
                        },
                        modifier = Modifier.testTag("xmp-preset-save-as"),
                    ) {
                        Text(stringResource(R.string.preset_save_as))
                    }
                    TextButton(onClick = { overwriteCandidate = null }) {
                        Text(stringResource(R.string.cancel))
                    }
                }
            },
        )
    }
}

@Composable
private fun XmpDisclosure(
    title: String,
    expanded: Boolean,
    onToggle: () -> Unit,
    tag: String,
    content: @Composable ColumnScope.() -> Unit,
) {
    Column {
        TextButton(onClick = onToggle, modifier = Modifier.fillMaxWidth().testTag(tag)) {
            Text(title, Modifier.weight(1f))
            Icon(
                imageVector = if (expanded) AppIcons.Outlined.ExpandLess else AppIcons.Outlined.ExpandMore,
                contentDescription = null,
            )
        }
        if (expanded) {
            Column(modifier = Modifier.padding(start = 8.dp), content = content)
        }
    }
}
