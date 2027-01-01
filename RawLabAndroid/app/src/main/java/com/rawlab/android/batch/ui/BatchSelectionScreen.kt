package com.rawlab.android.batch.ui

import android.net.Uri
import android.os.Build
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.rawlab.android.R
import com.rawlab.android.album.AlbumScreen
import com.rawlab.android.batch.CollectionExportReview
import com.rawlab.android.editor.collectionMessage
import com.rawlab.android.editor.adjustmentTransferFields
import com.rawlab.android.editor.canTransferCaptureSharpening
import com.rawlab.android.editor.CollectionSynchronization
import com.rawlab.android.editor.EditorViewModel
import com.rawlab.android.editor.ui.AdjustmentScopeEditor
import com.rawlab.android.editor.ui.AdjustmentSheet
import com.rawlab.android.editor.ui.AdjustmentTransferSheet
import com.rawlab.android.format.*
import com.rawlab.android.ui.ExportColorSpaceControls
import com.rawlab.android.ui.ExportFormatControls
import com.rawlab.android.ui.ExportPrivacyControls
import com.rawlab.android.ui.ExportSizeControls
import com.rawlab.android.ui.JpegQualityControls
import com.rawlab.android.ui.OutputSharpeningControls
import com.rawlab.android.ui.TiffCompressionControls
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun BatchSelectionScreen(model: EditorViewModel, onBack: () -> Unit, onEdit: () -> Unit) {
    val collection by model.collection.collectAsStateWithLifecycle()
    val editor by model.state.collectAsStateWithLifecycle()
    val pending by model.pendingBatch.collectAsStateWithLifecycle()
    var album by rememberSaveable { mutableStateOf(false) }
    var scope by rememberSaveable { mutableStateOf(false) }
    var captureGeneration by remember { mutableIntStateOf(0) }
    fun closeScope() { captureGeneration++; scope = false }
    DisposableEffect(model) { onDispose { captureGeneration++ } }
    var synchronization by remember { mutableStateOf<CollectionSynchronization?>(null) }
    var history by remember { mutableStateOf(false) }
    var export by rememberSaveable { mutableStateOf(false) }
    var pendingEdit by remember { mutableStateOf<String?>(null) }
    val list = rememberLazyListState(initialFirstVisibleItemIndex = collection.returnPosition.coerceAtMost((collection.photos.size - 1).coerceAtLeast(0)))
    val files = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { model.addCollectionPhotos(it) }
    LaunchedEffect(Unit) { model.refreshCollection() }
    BackHandler(enabled = !collection.busy) { onBack() }
    if (album) {
        var selected by rememberSaveable { mutableStateOf(emptySet<String>()) }
        AlbumScreen(model.storage, onBack = { album = false }, onFile = { album = false; files.launch(arrayOf("*/*")) },
            onPhoto = { uri -> selected = if (uri.toString() in selected) selected - uri.toString() else selected + uri.toString() },
            selectedPhotos = selected, onDone = { model.addCollectionPhotos(selected.map(Uri::parse)); album = false })
        return
    }
    Scaffold(topBar = { TopAppBar(title = { Text(stringResource(R.string.collection_title)) }, navigationIcon = {
        TextButton(onClick = onBack, enabled = !collection.busy) { Text(stringResource(R.string.back)) }
    }) }) { padding ->
        Column(Modifier.fillMaxSize().padding(padding).padding(horizontal = 16.dp).testTag("batch-selection-root"), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row {
                TextButton(onClick = { album = true }, enabled = !collection.busy) { Text(stringResource(R.string.open_album)) }
                TextButton(onClick = { files.launch(arrayOf("*/*")) }, enabled = !collection.busy) { Text(stringResource(R.string.collection_add)) }
                TextButton(onClick = { model.selectCollectionAll(collection.selected.size != collection.photos.size) }, enabled = !collection.busy) {
                    Text(if (collection.selected.size == collection.photos.size) stringResource(R.string.collection_deselect_all) else stringResource(R.string.collection_select_all))
                }
            }
            Text(stringResource(R.string.collection_selected_count, collection.selected.size))
            if (collection.busy) LinearProgressIndicator(Modifier.fillMaxWidth())
            collection.error?.let { Text(collectionMessage(it), color = MaterialTheme.colorScheme.error) }
            if (collection.photos.isEmpty()) Text(stringResource(R.string.collection_empty))
            LazyColumn(Modifier.weight(1f), state = list, verticalArrangement = Arrangement.spacedBy(8.dp)) {
                items(collection.photos, key = { it.id }) { photo ->
                    OutlinedCard(Modifier.fillMaxWidth()) {
                        Column(Modifier.padding(8.dp)) {
                            Row(verticalAlignment = Alignment.CenterVertically) {
                                Checkbox(photo.id in collection.selected, { model.selectCollectionPhoto(photo.id, it) }, enabled = !collection.busy)
                                Box(Modifier.size(48.dp)) { BatchThumbnail(model.storage, photo.sourceUri, photo.sourceFile) }
                                Text(photo.displayName, Modifier.weight(1f).padding(horizontal = 8.dp))
                                TextButton(onClick = {
                                    if (editor.photo != null && model.collectionDraftFailure(editor.photo!!.identity.value) != null) pendingEdit = photo.id
                                    else model.editCollectionPhoto(photo.id) { if (it) onEdit() }
                                }, enabled = !collection.busy && photo.id !in collection.failures, modifier = Modifier.testTag("collection-edit-${photo.id}")) { Text(stringResource(R.string.collection_edit)) }
                            }
                            collection.failures[photo.id]?.let {
                                Text(collectionMessage(it), color = MaterialTheme.colorScheme.error)
                                TextButton(onClick = { model.addCollectionPhotos(listOf(Uri.parse(photo.sourceUri))) }, enabled = !collection.busy) { Text(stringResource(R.string.transfer_retry)) }
                            }
                            TextButton(onClick = { model.removeCollectionPhoto(photo.id) }, enabled = !collection.busy) { Text(stringResource(R.string.message_remove)) }
                        }
                    }
                }
            }
            val targets = editor.photo?.let { collection.synchronizationTargets(it.identity.value) }.orEmpty()
            Text(editor.photo?.let { stringResource(R.string.collection_source_targets, it.name, targets.size) } ?: stringResource(R.string.collection_choose_source))
            if (editor.photo != null && targets.isEmpty()) Text(stringResource(R.string.collection_no_sync_targets))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Button(onClick = { scope = true }, enabled = !collection.busy && targets.isNotEmpty(), modifier = Modifier.weight(1f).testTag("collection-sync")) { Text(stringResource(R.string.collection_sync)) }
                Button(onClick = { export = true }, enabled = !collection.busy && pending.isEmpty() && collection.selected.isNotEmpty(), modifier = Modifier.weight(1f).testTag("collection-export")) { Text(stringResource(R.string.collection_export)) }
            }
            pending.firstOrNull()?.let { job ->
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(stringResource(R.string.message_unfinished_batch_export), Modifier.weight(1f))
                    TextButton(onClick = { model.resumeBatch(job) }, enabled = !collection.busy && !editor.committingAdjustments,
                        modifier = Modifier.testTag("collection-resume")) { Text(stringResource(R.string.message_view_task)) }
                }
            }
            if (collection.lastSynchronization != null) TextButton(onClick = { model.closeAdjustmentOperation(); history = true }, enabled = !collection.busy) { Text(stringResource(R.string.collection_sync_history)) }
        }
    }
    pendingEdit?.let { id ->
        AlertDialog(onDismissRequest = { pendingEdit = null }, title = { Text(stringResource(R.string.collection_resolve_draft)) },
            text = { Text(collectionMessage(model.collectionDraftFailure(editor.photo?.identity?.value.orEmpty()).orEmpty())) },
            confirmButton = { TextButton(onClick = {
                model.resolveCollectionDraft(true) { accepted -> if (accepted) model.editCollectionPhoto(id) { if (it) { pendingEdit = null; onEdit() } } }
            }) { Text(stringResource(R.string.collection_apply_draft)) } },
            dismissButton = { Row {
                TextButton(onClick = { model.resolveCollectionDraft(false) { accepted -> if (accepted) model.editCollectionPhoto(id) { if (it) { pendingEdit = null; onEdit() } } } }) { Text(stringResource(R.string.collection_discard_draft)) }
                TextButton(onClick = { pendingEdit = null }) { Text(stringResource(R.string.cancel)) }
            } })
    }
    if (scope) ModalBottomSheet(onDismissRequest = ::closeScope, sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)) {
        Column(Modifier.fillMaxHeight(.9f).verticalScroll(rememberScrollState()).padding(20.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(stringResource(R.string.collection_sync), style = MaterialTheme.typography.titleLarge)
            Text(stringResource(R.string.collection_source_targets, editor.photo?.name.orEmpty(), editor.photo?.let { collection.synchronizationTargets(it.identity.value).size } ?: 0))
            val draft = editor.photo?.let { model.collectionDraftFailure(it.identity.value) }
            if (draft != null) {
                Text(collectionMessage(draft), color = MaterialTheme.colorScheme.error)
                TextButton(onClick = { model.resolveCollectionDraft(true) }) { Text(stringResource(R.string.collection_apply_draft)) }
                TextButton(onClick = { model.resolveCollectionDraft(false) }) { Text(stringResource(R.string.collection_discard_draft)) }
            }
            AdjustmentScopeEditor(stringResource(R.string.collection_check_targets), "collection-sync-preflight", enabled = draft == null && !editor.committingAdjustments,
                allowed = editor.adjustmentTransferFields, allowsCaptureSharpening = editor.canTransferCaptureSharpening,
                previewCapture = model::previewAdjustmentPayload, lookName = model::adjustmentSummaryLookName) { selected ->
                val generation = ++captureGeneration
                model.captureCollectionSynchronization(selected) { captured ->
                    if (scope && generation == captureGeneration) captured?.let { closeScope(); synchronization = it }
                }
            }
            TextButton(onClick = ::closeScope) { Text(stringResource(R.string.cancel)) }
        }
    }
    synchronization?.let { operation ->
        AdjustmentTransferSheet(model, AdjustmentSheet.PASTE, synchronization = operation) { synchronization = null }
    }
    if (history) AdjustmentTransferSheet(model, AdjustmentSheet.HISTORY, focusedHistory = collection.lastSynchronization) { history = false }
    if (export) CollectionExportSheet(model) { export = false }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun CollectionExportSheet(model: EditorViewModel, onClose: () -> Unit) {
    val collection by model.collection.collectAsStateWithLifecycle()
    val editor by model.state.collectAsStateWithLifecycle()
    val flow by model.collectionExport.collectAsStateWithLifecycle()
    val context = LocalContext.current
    var skipped by rememberSaveable { mutableStateOf(emptySet<String>()) }
    var format by rememberSaveable { mutableStateOf(ExportFormat.JPEG) }
    var size by rememberSaveable { mutableStateOf(ExportSizeChoice.ORIGINAL) }
    var custom by rememberSaveable { mutableStateOf("") }
    var outputSharpening by rememberSaveable { mutableStateOf(OutputSharpening.OFF) }
    var tiffCompression by rememberSaveable { mutableStateOf(TiffCompression.DEFLATE) }
    var exportColorSpace by rememberSaveable { mutableStateOf(ExportColorSpace.SRGB) }
    var jpegQuality by rememberSaveable { mutableStateOf(ExportJpegQuality.DEFAULT) }
    var includeLocation by rememberSaveable { mutableStateOf(false) }
    var includeSerialNumbers by rememberSaveable { mutableStateOf(false) }
    var destination by rememberSaveable { mutableStateOf<Uri?>(null) }
    val review = flow.review
    val busy = collection.busy || flow.preparing || flow.freezing
    var supportsHDR by remember { mutableStateOf(false) }
    LaunchedEffect(collection.selectedPhotos, collection.lastSynchronization, editor.adjustmentRevision, skipped) {
        supportsHDR = withContext(Dispatchers.IO) { model.collectionSupportsHDRExport(skipped) }
    }
    LaunchedEffect(supportsHDR) {
        if (!supportsHDR && format == ExportFormat.HDR_JPEG) format = ExportFormat.JPEG
        if (supportsHDR && format == ExportFormat.TIFF) format = ExportFormat.JPEG
        if (supportsHDR) exportColorSpace = ExportColorSpace.SRGB
    }
    val directory = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) {
            runCatching { context.contentResolver.takePersistableUriPermission(uri,
                android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION or android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION) }
            destination = uri
        }
    }
    LaunchedEffect(collection.selected, editor.adjustmentRevision, editor.photo?.identity, format, size, custom, outputSharpening, tiffCompression, exportColorSpace, jpegQuality, includeLocation, includeSerialNumbers, destination, skipped) {
        model.cancelCollectionExport()
    }
    val parsedEdge = ExportSize.parse(size, custom)
    val parsedEdgeValid = size != ExportSizeChoice.CUSTOM || parsedEdge != null
    var sizeEstimateState by remember { mutableStateOf<JpegSizeEstimateState>(JpegSizeEstimateState.Idle) }
    LaunchedEffect(collection.selectedPhotos, collection.lastSynchronization, editor.adjustmentRevision, skipped, format, parsedEdge, parsedEdgeValid, jpegQuality, exportColorSpace, supportsHDR) {
        if (!format.supportsJpegSizeEstimation || !parsedEdgeValid || collection.selectedPhotos.none { it.id !in skipped }) {
            sizeEstimateState = JpegSizeEstimateState.Idle
            return@LaunchedEffect
        }
        sizeEstimateState = JpegSizeEstimateState.Estimating
        kotlinx.coroutines.delay(80)
        val est = model.estimateCollectionJpegSize(
            skipping = skipped,
            format = format,
            longEdge = parsedEdge,
            jpegQuality = jpegQuality,
            colorSpace = if (!supportsHDR && format.supportsExportColorSpace) exportColorSpace else ExportColorSpace.SRGB,
        )
        sizeEstimateState = if (est != null) JpegSizeEstimateState.Ready(est) else JpegSizeEstimateState.Unavailable
    }
    DisposableEffect(model) { onDispose { model.cancelCollectionExport() } }
    ModalBottomSheet(onDismissRequest = { model.cancelCollectionExport(); onClose() },
        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true)) {
        Column(Modifier.fillMaxHeight(.94f).padding(horizontal = 20.dp).testTag("collection-export-review"), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(stringResource(R.string.collection_export), style = MaterialTheme.typography.titleLarge)
            Column(Modifier.weight(1f).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                if (!busy) {
                    ExportFormatControls(
                        format,
                        { next ->
                            format = next
                            if (!next.supportsExportColorSpace) exportColorSpace = ExportColorSpace.SRGB
                        },
                        hdrEditing = supportsHDR,
                    )
                    if (format.supportsJpegQuality) {
                        JpegQualityControls(
                            quality = jpegQuality,
                            onQualityChange = { jpegQuality = ExportJpegQuality.clamped(it) },
                            estimateState = if (format.supportsJpegSizeEstimation) sizeEstimateState else null,
                            isBatch = true,
                        )
                    }
                    ExportSizeControls(size, custom, { size = it }, { custom = it })
                    OutputSharpeningControls(outputSharpening, { outputSharpening = it }, enabled = format != ExportFormat.DNG)
                    if (format == ExportFormat.TIFF) {
                        TiffCompressionControls(tiffCompression, { tiffCompression = it })
                    }
                    if (!supportsHDR && format.supportsExportColorSpace) {
                        ExportColorSpaceControls(
                            exportColorSpace,
                            { exportColorSpace = it },
                            hdrEditing = supportsHDR,
                            format = format,
                        )
                    }
                    if (format != ExportFormat.DNG) {
                        ExportPrivacyControls(
                            includeLocation = includeLocation,
                            includeSerialNumbers = includeSerialNumbers,
                            onIncludeLocationChange = { includeLocation = it },
                            onIncludeSerialNumbersChange = { includeSerialNumbers = it },
                        )
                    }
                    TextButton(onClick = { directory.launch(destination) }) { Text(destination?.toString() ?: stringResource(R.string.collection_output_directory)) }
                    if (Build.VERSION.SDK_INT >= 29 && format.allowsGallery) TextButton(onClick = { destination = null }) { Text(stringResource(R.string.save_album)) }
                }
                Text(stringResource(R.string.collection_export_saved_settings))
                for (photo in collection.selectedPhotos) {
                    OutlinedCard(Modifier.fillMaxWidth()) {
                        Column(Modifier.padding(12.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                            Text(photo.displayName, style = MaterialTheme.typography.titleMedium)
                            val draft = model.collectionDraftFailure(photo.id)
                            val row = review?.rows?.firstOrNull { it.target.id == photo.id }
                            (row?.error ?: collection.failures[photo.id] ?: draft)?.let { Text(collectionMessage(it), color = MaterialTheme.colorScheme.error) }
                            if (draft != null && editor.photo?.identity?.value == photo.id) Row {
                                TextButton(onClick = { model.cancelCollectionExport(); model.resolveCollectionDraft(true) }, enabled = !busy && photo.id !in skipped) { Text(stringResource(R.string.collection_apply_draft)) }
                                TextButton(onClick = { model.cancelCollectionExport(); model.resolveCollectionDraft(false) }, enabled = !busy && photo.id !in skipped) { Text(stringResource(R.string.collection_discard_draft)) }
                            }
                            Row(verticalAlignment = Alignment.CenterVertically) {
                                Checkbox(photo.id in skipped, { checked -> skipped = if (checked) skipped + photo.id else skipped - photo.id }, enabled = !busy)
                                Text(stringResource(R.string.collection_skip))
                            }
                            row?.settings?.let { settings ->
                                var expanded by remember { mutableStateOf(false) }
                                TextButton(onClick = { expanded = !expanded }) { Text(stringResource(R.string.collection_saved_settings)) }
                                if (expanded) SettingsSummary(settings, settings.film, row.target.inputKind == com.rawlab.android.format.PhotoInputKind.RAW)
                            }
                        }
                    }
                }
                collection.error?.let { Text(collectionMessage(it), color = MaterialTheme.colorScheme.error) }
                review?.let { Text(stringResource(R.string.collection_export_count, it.rows.size), Modifier.testTag("collection-export-count")) }
            }
            val edge = ExportSize.parse(size, custom)
            val valid = (size != ExportSizeChoice.CUSTOM || edge != null) && (destination != null || (format.allowsGallery && Build.VERSION.SDK_INT >= 29))
            val count = collection.selectedPhotos.count { it.id !in skipped }
            if (count == 0) Text(stringResource(R.string.collection_no_export_targets))
            if (busy) {
                LinearProgressIndicator(Modifier.fillMaxWidth())
                Text(stringResource(R.string.collection_preparing_export))
            }
            Button(onClick = {
                model.startCollectionExport(
                    skipped,
                    format,
                    edge,
                    destination,
                    if (format == ExportFormat.DNG) OutputSharpening.OFF else outputSharpening,
                    if (format == ExportFormat.TIFF) tiffCompression else TiffCompression.DEFLATE,
                    if (!supportsHDR && format.supportsExportColorSpace) exportColorSpace else ExportColorSpace.SRGB,
                    format != ExportFormat.DNG && includeLocation,
                    format != ExportFormat.DNG && includeSerialNumbers,
                    if (format.supportsJpegQuality) jpegQuality else ExportJpegQuality.DEFAULT,
                ) { if (it) onClose() }
            },
                enabled = !busy && valid && count > 0, modifier = Modifier.fillMaxWidth().testTag("collection-export-start")) {
                Text(stringResource(R.string.collection_start_export, count))
            }
            TextButton(onClick = { model.cancelCollectionExport(); onClose() }, modifier = Modifier.fillMaxWidth().testTag("collection-export-cancel")) {
                Text(stringResource(if (busy) R.string.collection_cancel_check else R.string.cancel))
            }
        }
    }
}
