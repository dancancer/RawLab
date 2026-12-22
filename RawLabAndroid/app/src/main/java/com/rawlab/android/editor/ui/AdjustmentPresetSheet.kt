package com.rawlab.android.editor.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.MoreVert
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.compose.ui.text.input.ImeAction
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentField
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentTransferException
import com.rawlab.android.editor.EditorViewModel
import com.rawlab.android.editor.adjustmentErrorMessage
import com.rawlab.android.editor.adjustmentTransferFields
import com.rawlab.android.editor.canTransferCaptureSharpening
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.looks.XmpImport
import com.rawlab.android.looks.XmpImportError
import com.rawlab.android.looks.XmpImportException
import com.rawlab.android.looks.XmpImportKind
import com.rawlab.android.looks.XmpPresetImportDraft
import com.rawlab.android.presets.*
import com.rawlab.android.settings.PhotoChangedException
import com.rawlab.android.settings.AdjustmentOperationExpiredException
import com.rawlab.android.settings.AdjustmentHistoryOrderException
import com.rawlab.android.settings.AdjustmentNotReadyException
import com.rawlab.android.ui.EditorSheetSystemBars
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

sealed interface AdjustmentPresetAction {
    data object Save : AdjustmentPresetAction
    data class Apply(val preset: AdjustmentPreset) : AdjustmentPresetAction
    data class ApplyMultiple(val preset: AdjustmentPreset) : AdjustmentPresetAction
}

internal fun canCreatePresetFromEditor(controlsEnabled: Boolean, lookDegraded: Boolean): Boolean =
    controlsEnabled && !lookDegraded

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun AdjustmentPresetSheet(model: EditorViewModel, saving: Boolean = false, onClose: () -> Unit,
    onRequest: (AdjustmentPresetAction) -> Unit) {
    val editor by model.state.collectAsStateWithLifecycle()
    val configuration = LocalConfiguration.current
    val context = LocalContext.current
    val density = LocalDensity.current
    val focus = LocalFocusManager.current
    var presets by remember { mutableStateOf(emptyList<AdjustmentPreset>()) }
    var unreadable by remember { mutableStateOf(emptyList<UnreadablePreset>()) }
    var loaded by remember { mutableStateOf(false) }
    var error by remember { mutableStateOf<String?>(null) }
    var creating by rememberSaveable { mutableStateOf(saving) }
    var captureGeneration by remember { mutableIntStateOf(0) }
    fun close() { captureGeneration++; onClose() }
    DisposableEffect(model) { onDispose { captureGeneration++ } }
    var rename by remember { mutableStateOf<AdjustmentPreset?>(null) }
    var deleting by remember { mutableStateOf<AdjustmentPreset?>(null) }
    var deletingUnreadable by remember { mutableStateOf<UnreadablePreset?>(null) }
    var overwrite by remember { mutableStateOf<Pair<AdjustmentPreset, AdjustmentPayload>?>(null) }
    var xmpDraft by remember { mutableStateOf<XmpPresetImportDraft?>(null) }
    var importingXmp by remember { mutableStateOf(false) }
    val coroutineScope = rememberCoroutineScope()
    var name by rememberSaveable { mutableStateOf(if (saving) AppStrings.text(R.string.preset_new_name) else "") }
    fun reload() {
        try { presets = model.presetStore.list(); unreadable = model.presetStore.listUnreadable(); loaded = true; error = null }
        catch (failure: Exception) { loaded = false; unreadable = emptyList(); error = presetErrorMessage(failure) }
    }
    fun finish() { creating = false; rename = null; name = ""; reload() }
    fun operation(action: () -> Unit) {
        try { action(); finish() } catch (failure: Exception) { error = presetErrorMessage(failure) }
    }
    val openXmpPreset = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri == null) return@rememberLauncherForActivityResult
        importingXmp = true
        error = null
        coroutineScope.launch {
            val outcome = withContext(Dispatchers.IO) {
                runCatching {
                    val (fileName, bytes) = readXmpDocumentFromUri(context, uri)
                    fileName to XmpImport.inspectBytes(bytes, fileName)
                }
            }
            importingXmp = false
            outcome.fold(
                onSuccess = { (fileName, inspection) ->
                    val report = inspection.report
                    when {
                        report.kind == XmpImportKind.ENHANCED_PROFILE && report.presetPayload == null -> {
                            error = AppStrings.text(R.string.xmp_error_enhanced_in_preset_picker)
                        }
                        report.presetPayload == null -> {
                            error = XmpImportError.NothingMappable.localizedMessage()
                        }
                        else -> {
                            xmpDraft = XmpPresetImportDraft(fileName, inspection)
                        }
                    }
                },
                onFailure = { failure ->
                    error = if (failure is XmpImportException) failure.error.localizedMessage()
                    else presetErrorMessage(failure)
                },
            )
        }
    }
    LaunchedEffect(model) { reload() }
    ModalBottomSheet(onDismissRequest = ::close,
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)) {
        CompositionLocalProvider(
            LocalConfiguration provides configuration,
            LocalContext provides context,
            LocalDensity provides density,
        ) {
            EditorSheetSystemBars()
            Column(Modifier.fillMaxWidth().fillMaxHeight(.94f).imePadding().padding(horizontal = 20.dp).testTag("preset-root")) {
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                Text(stringResource(if (creating) R.string.preset_save else if (rename != null) R.string.preset_rename else R.string.preset_library),
                    Modifier.weight(1f), style = MaterialTheme.typography.titleLarge)
                TextButton(onClick = ::close, modifier = Modifier.testTag("preset-close")) { Text(stringResource(R.string.message_close)) }
            }
            Column(Modifier.weight(1f).verticalScroll(rememberScrollState()).padding(bottom = 24.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp)) {
                error?.let {
                    Text(it, color = MaterialTheme.colorScheme.error, modifier = Modifier.testTag("preset-error"))
                    TextButton(onClick = ::reload, modifier = Modifier.testTag("preset-reload")) { Text(stringResource(R.string.preset_reload)) }
                }
                if (creating || rename != null) {
                    OutlinedTextField(name, { name = it; error = null }, label = { Text(stringResource(R.string.preset_name)) },
                        modifier = Modifier.fillMaxWidth().testTag("preset-name"), singleLine = true,
                        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Done),
                        keyboardActions = KeyboardActions(onDone = { focus.clearFocus() }))
                    val validName = AdjustmentPreset.normalizedName(name).isNotEmpty()
                    if (creating) AdjustmentScopeEditor(
                        stringResource(R.string.preset_save),
                        "preset-save",
                        validName && canCreatePresetFromEditor(editor.controlsEnabled, editor.lookDegraded),
                        allowed = editor.adjustmentTransferFields, allowsCaptureSharpening = editor.canTransferCaptureSharpening,
                        previewCapture = model::previewAdjustmentPayload, lookName = model::adjustmentSummaryLookName) { scope ->
                        val savedName = name
                        val generation = ++captureGeneration
                        model.capturePresetAdjustments(scope) capture@ { captured ->
                            if (captureGeneration != generation) return@capture
                            try {
                                val payload = captured.getOrThrow()
                                try { model.presetStore.create(savedName, payload); finish() }
                                catch (duplicate: AdjustmentPresetException) {
                                    if (duplicate.reason == PresetFailure.DUPLICATE_NAME && duplicate.existing != null)
                                        overwrite = duplicate.existing to payload
                                    else throw duplicate
                                }
                            } catch (failure: Exception) { error = presetErrorMessage(failure) }
                        }
                    } else Button(onClick = { rename?.let { expected -> operation { model.presetStore.rename(expected, name) } } },
                        enabled = validName, modifier = Modifier.testTag("preset-rename-save")) { Text(stringResource(R.string.preset_rename_action)) }
                    TextButton(onClick = { captureGeneration++; creating = false; rename = null; error = null; name = "" }, modifier = Modifier.testTag("preset-cancel")) {
                        Text(stringResource(R.string.cancel))
                    }
                } else {
                    Button(
                        onClick = { onRequest(AdjustmentPresetAction.Save) },
                        enabled = loaded && canCreatePresetFromEditor(editor.controlsEnabled, editor.lookDegraded),
                        modifier = Modifier.testTag("preset-create"),
                    ) { Text(stringResource(R.string.preset_create)) }
                    OutlinedButton(
                        onClick = { openXmpPreset.launch(arrayOf("*/*")) },
                        enabled = loaded && !importingXmp,
                        modifier = Modifier.testTag("preset-import-xmp"),
                    ) { Text(stringResource(R.string.xmp_import_preset_button)) }
                    if (loaded && presets.isEmpty() && unreadable.isEmpty()) {
                        Text(stringResource(R.string.preset_empty), style = MaterialTheme.typography.titleMedium)
                        Text(stringResource(R.string.preset_empty_hint))
                    }
                    for (preset in presets) key(preset.id) {
                        var menu by remember { mutableStateOf(false) }
                        OutlinedCard(Modifier.fillMaxWidth().testTag("preset-row-${preset.id}")) {
                            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                                    Text(preset.name, Modifier.weight(1f), style = MaterialTheme.typography.titleMedium)
                                    Box {
                                        IconButton(onClick = { menu = true }, modifier = Modifier.testTag("preset-manage-${preset.id}")) {
                                            Icon(Icons.Outlined.MoreVert, stringResource(R.string.preset_manage, preset.name))
                                        }
                                        DropdownMenu(menu, { menu = false }) {
                                            DropdownMenuItem(text = { Text(stringResource(R.string.preset_quick_apply_multiple)) },
                                                onClick = { menu = false; onRequest(AdjustmentPresetAction.ApplyMultiple(preset)) },
                                                enabled = editor.controlsEnabled, modifier = Modifier.testTag("preset-multiple-${preset.id}"))
                                            DropdownMenuItem(text = { Text(stringResource(R.string.preset_rename_action)) },
                                                onClick = { menu = false; rename = preset; name = preset.name; error = null }, modifier = Modifier.testTag("preset-rename"))
                                            DropdownMenuItem(text = { Text(stringResource(R.string.preset_delete)) },
                                                onClick = { menu = false; deleting = preset }, modifier = Modifier.testTag("preset-delete"))
                                        }
                                    }
                                }
                                TransferDisclosure(stringResource(R.string.transfer_selected, AdjustmentField.withoutUnavailableAnalog(preset.payload.fields, com.rawlab.android.engine.AnalogBridge.isAvailable()).size.toString()), "preset-summary-${preset.id}") {
                                    AdjustmentSummaryContent(preset.payload, model::adjustmentSummaryLookName, "preset-summary-${preset.id}")
                                }
                                TextButton(onClick = { onRequest(AdjustmentPresetAction.Apply(preset)) }, enabled = editor.controlsEnabled,
                                    modifier = Modifier.heightIn(min = 48.dp).testTag("preset-apply-${preset.id}")) { Text(stringResource(R.string.preset_apply)) }
                            }
                        }
                    }
                    for (entry in unreadable) key("unreadable-${entry.raw.hashCode()}") {
                        OutlinedCard(Modifier.fillMaxWidth().testTag("preset-row-unreadable")) {
                            Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                                    Text(entry.name ?: stringResource(R.string.preset_unreadable_name), Modifier.weight(1f),
                                        style = MaterialTheme.typography.titleMedium)
                                    TextButton(onClick = { deletingUnreadable = entry },
                                        modifier = Modifier.testTag("preset-delete-unreadable")) { Text(stringResource(R.string.preset_delete)) }
                                }
                                Text(stringResource(R.string.preset_unreadable_note), style = MaterialTheme.typography.bodySmall,
                                    color = MaterialTheme.colorScheme.onSurfaceVariant)
                            }
                        }
                    }
                }
            }
        }
        }
    }
    overwrite?.let { (expected, payload) ->
        AlertDialog(onDismissRequest = { overwrite = null }, title = { Text(stringResource(R.string.preset_overwrite_confirm)) },
            text = { Text(expected.name) }, confirmButton = {
                TextButton(onClick = { overwrite = null; operation { model.presetStore.overwrite(expected, payload) } },
                    modifier = Modifier.testTag("preset-overwrite-confirm")) { Text(stringResource(R.string.preset_overwrite)) }
            }, dismissButton = { Column {
                TextButton(onClick = { overwrite = null; name = ""; error = AppStrings.text(R.string.preset_another_name) },
                    modifier = Modifier.testTag("preset-save-as")) { Text(stringResource(R.string.preset_save_as)) }
                TextButton(onClick = { overwrite = null }) { Text(stringResource(R.string.cancel)) }
            } })
    }
    deletingUnreadable?.let { entry ->
        AlertDialog(onDismissRequest = { deletingUnreadable = null }, title = { Text(stringResource(R.string.preset_delete_confirm)) },
            text = { Text(entry.name ?: AppStrings.text(R.string.preset_unreadable_name)) }, confirmButton = {
                TextButton(onClick = { deletingUnreadable = null; operation { model.presetStore.delete(entry) } },
                    modifier = Modifier.testTag("preset-delete-unreadable-confirm")) { Text(stringResource(R.string.preset_delete)) }
            }, dismissButton = { TextButton(onClick = { deletingUnreadable = null }) { Text(stringResource(R.string.cancel)) } })
    }
    deleting?.let { expected ->
        AlertDialog(onDismissRequest = { deleting = null }, title = { Text(stringResource(R.string.preset_delete_confirm)) },
            text = { Text(expected.name) }, confirmButton = {
                TextButton(onClick = { deleting = null; operation { model.presetStore.delete(expected) } },
                    modifier = Modifier.testTag("preset-delete-confirm")) { Text(stringResource(R.string.preset_delete)) }
            }, dismissButton = { TextButton(onClick = { deleting = null }, modifier = Modifier.testTag("preset-delete-cancel")) { Text(stringResource(R.string.cancel)) } })
    }
    xmpDraft?.let { draft ->
        XmpPresetImportDialog(
            draft = draft,
            presetStore = model.presetStore,
            lookName = model::adjustmentSummaryLookName,
            onCancel = { xmpDraft = null },
            onImported = {
                xmpDraft = null
                finish()
            },
        )
    }
}

internal fun presetErrorMessage(error: Throwable): String {
    if (error is AdjustmentTransferException || error is PhotoChangedException || error is AdjustmentOperationExpiredException ||
        error is AdjustmentHistoryOrderException || error is AdjustmentNotReadyException) return adjustmentErrorMessage(error)
    return if (error is AdjustmentPresetException) AppStrings.text(when (error.reason) {
        PresetFailure.EMPTY_NAME -> R.string.preset_enter_name
        PresetFailure.DUPLICATE_NAME -> R.string.preset_duplicate_name
        PresetFailure.CHANGED -> R.string.preset_changed
        PresetFailure.CORRUPT_LIBRARY -> R.string.preset_corrupt
        PresetFailure.UNSUPPORTED_VERSION -> R.string.preset_future
        PresetFailure.IDENTITY_COLLISION -> R.string.preset_identity_error
    }) else String.format(AppStrings.text(R.string.preset_error), error.localizedMessage.orEmpty())
}
