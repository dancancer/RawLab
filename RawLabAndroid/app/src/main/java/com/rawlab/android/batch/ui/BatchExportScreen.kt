package com.rawlab.android.batch.ui

import com.rawlab.android.ui.AppIcons

import android.net.Uri
import android.os.Build
import android.provider.Settings
import com.rawlab.android.editor.controls.formatAdjustment

import androidx.activity.compose.BackHandler
import androidx.compose.animation.core.animateFloatAsState
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.outlined.ArrowBack
import androidx.compose.material.icons.outlined.CheckCircle
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material.icons.outlined.Refresh
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.rawlab.android.R
import com.rawlab.android.album.AlbumScreen
import com.rawlab.android.batch.BatchExportModel
import com.rawlab.android.batch.BatchExportState
import com.rawlab.android.batch.BatchSettingsMode
import com.rawlab.android.batch.BatchPhase
import com.rawlab.android.batch.BatchRow
import com.rawlab.android.batch.BatchRowStatus
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.ExportJpegQuality
import com.rawlab.android.format.ExportSize
import com.rawlab.android.format.ExportSizeChoice
import com.rawlab.android.format.JpegSizeEstimateState
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.looks.BundledLooks
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.localizedName
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.Film
import com.rawlab.android.settings.canonicalZero
import com.rawlab.android.ui.ExportColorSpaceControls
import com.rawlab.android.ui.ExportFormatControls
import com.rawlab.android.ui.ExportPrivacyControls
import com.rawlab.android.ui.ExportSizeControls
import com.rawlab.android.ui.JpegQualityControls
import com.rawlab.android.ui.OutputSharpeningControls
import com.rawlab.android.ui.TiffCompressionControls

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun BatchExportScreen(
    model: BatchExportModel,
    storage: PhotoStorage,
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val state by model.state.collectAsStateWithLifecycle()
    var album by rememberSaveable { mutableStateOf(false) }
    var discard by remember { mutableStateOf(false) }
    var effectTarget by remember { mutableStateOf<BatchRow?>(null) }
    var format by rememberSaveable(state.job.id) { mutableStateOf(state.job.outputFormat) }
    var exportSizeKey by rememberSaveable(state.job.id) {
        mutableStateOf(exportSizeChoice(state.job.outputLongEdge).key)
    }
    var exportCustomSize by rememberSaveable(state.job.id) {
        mutableStateOf(if (state.job.outputLongEdge != null && exportSizeChoice(state.job.outputLongEdge) == ExportSizeChoice.CUSTOM)
            state.job.outputLongEdge.toString() else "")
    }
    var outputSharpening by rememberSaveable(state.job.id) { mutableStateOf(state.job.effectiveOutputSharpening) }
    var tiffCompression by rememberSaveable(state.job.id) { mutableStateOf(state.job.effectiveTiffCompression) }
    var exportColorSpace by rememberSaveable(state.job.id) { mutableStateOf(state.job.effectiveExportColorSpace) }
    var jpegQuality by rememberSaveable(state.job.id) { mutableStateOf(state.job.effectiveJpegQuality) }
    var includeLocation by rememberSaveable(state.job.id) { mutableStateOf(state.job.effectiveIncludeLocation) }
    var includeSerialNumbers by rememberSaveable(state.job.id) { mutableStateOf(state.job.effectiveIncludeSerialNumbers) }
    var sizeEstimateState by remember { mutableStateOf<JpegSizeEstimateState>(JpegSizeEstimateState.Idle) }
    val sizeChoice = ExportSizeChoice.fromKey(exportSizeKey)
    val parsedLongEdge = ExportSize.parse(sizeChoice, exportCustomSize)
    val parsedSizeValid = sizeChoice != ExportSizeChoice.CUSTOM || parsedLongEdge != null
    LaunchedEffect(state.phase, state.job.id, state.job.rows.size, format, parsedLongEdge, parsedSizeValid, jpegQuality, exportColorSpace) {
        if (state.phase != BatchPhase.SELECTING || state.job.settingsMode == BatchSettingsMode.PER_TARGET_FROZEN ||
            !format.supportsJpegSizeEstimation || !parsedSizeValid || state.job.rows.isEmpty()) {
            sizeEstimateState = JpegSizeEstimateState.Idle
            return@LaunchedEffect
        }
        sizeEstimateState = JpegSizeEstimateState.Estimating
        kotlinx.coroutines.delay(80)
        val est = model.estimateJpegSize(format, parsedLongEdge, jpegQuality, exportColorSpace)
        sizeEstimateState = if (est != null) JpegSizeEstimateState.Ready(est) else JpegSizeEstimateState.Unavailable
    }
    var destination by rememberSaveable(state.job.id) { mutableStateOf<Uri?>(state.job.destination?.let(Uri::parse)) }
    val files = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { model.addUris(it) }
    val directory = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocumentTree()) { uri ->
        if (uri != null) {
            runCatching { context.contentResolver.takePersistableUriPermission(uri, android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION or android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION) }
            destination = uri
            model.setDestination(uri)
        }
    }
    BackHandler { if (state.phase !in setOf(BatchPhase.RUNNING, BatchPhase.PREPARING)) onBack() }

    if (album) {
        var selected by rememberSaveable { mutableStateOf(state.job.rows.map { it.id }) }
        AlbumScreen(storage, onBack = { album = false }, onFile = { album = false; files.launch(arrayOf("*/*")) },
            onPhoto = { uri -> selected = if (uri.toString() in selected) selected - uri.toString() else selected + uri.toString() },
            selectedPhotos = selected.toSet(), onDone = {
                state.job.rows.filter { it.id !in selected }.forEach { model.remove(it.id) }
                model.addUris(selected.filter { id -> state.job.rows.none { it.id == id } }.map(Uri::parse))
                album = false
            })
        return
    }

    Scaffold(topBar = {
        TopAppBar(title = { Text(stringResource(R.string.batch_export)) }, navigationIcon = {
            IconButton(onClick = onBack, enabled = state.phase != BatchPhase.RUNNING && state.phase != BatchPhase.PREPARING) {
                Icon(Icons.AutoMirrored.Outlined.ArrowBack, stringResource(R.string.back))
            }
        })
    }) { padding ->
        Column(Modifier.fillMaxSize().padding(padding)) {
            when (state.phase) {
                BatchPhase.SELECTING -> if (state.job.settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
                    FrozenBatchContent(state, { effectTarget = it }, model::continueUnfinished, { discard = true })
                else BatchConfirmContent(state, storage, format, destination,
                    ExportSizeChoice.fromKey(exportSizeKey), exportCustomSize, outputSharpening,
                    tiffCompression, exportColorSpace, jpegQuality, sizeEstimateState, includeLocation, includeSerialNumbers,
                    onAlbum = { album = true }, onFiles = { files.launch(arrayOf("*/*")) },
                    onDirectory = { directory.launch(null) }, onAlbumOutput = { destination = null; model.setDestination(null) },
                    onFormat = { next ->
                        format = next
                        if (!next.supportsExportColorSpace) exportColorSpace = ExportColorSpace.SRGB
                    },
                    onSize = { choice -> exportSizeKey = choice.key }, onCustomSize = { exportCustomSize = it },
                    onOutputSharpening = { outputSharpening = it },
                    onTiffCompression = { tiffCompression = it },
                    onExportColorSpace = { exportColorSpace = it },
                    onJpegQuality = { jpegQuality = ExportJpegQuality.clamped(it) },
                    onIncludeLocation = { includeLocation = it },
                    onIncludeSerialNumbers = { includeSerialNumbers = it },
                    onRemove = model::remove, onInspect = { effectTarget = it },
                    onStart = {
                        model.start(
                            format,
                            destination,
                            ExportSize.parse(ExportSizeChoice.fromKey(exportSizeKey), exportCustomSize),
                            if (format == ExportFormat.DNG) OutputSharpening.OFF else outputSharpening,
                            if (format == ExportFormat.TIFF) tiffCompression else TiffCompression.DEFLATE,
                            if (!state.job.source.settings.isHDREditing && format.supportsExportColorSpace) {
                                exportColorSpace
                            } else {
                                ExportColorSpace.SRGB
                            },
                            format != ExportFormat.DNG && includeLocation,
                            format != ExportFormat.DNG && includeSerialNumbers,
                            if (format.supportsJpegQuality) jpegQuality else ExportJpegQuality.DEFAULT,
                        )
                    })
                BatchPhase.PREPARING, BatchPhase.RUNNING -> BatchProgressContent(state, model::cancel)
                BatchPhase.COMPLETE, BatchPhase.CANCELLED, BatchPhase.FAILED -> BatchResultContent(state,
                    onRetry = model::retryFailed, onContinue = model::continueUnfinished, onClose = onBack, onDirectory = { directory.launch(state.destination) },
                    onConfirm = model::confirmOutput, onDiscard = { discard = true })
            }
        }
    }
    if (discard) AlertDialog(onDismissRequest = { discard = false }, title = { Text(AppStrings.text(R.string.message_discard_batch_task)) },
        text = { Text(AppStrings.text(R.string.message_saved_photos_will_be_kept)) },
        confirmButton = { TextButton(onClick = { if (model.discard()) onBack(); discard = false }) { Text(AppStrings.text(R.string.message_discard_task)) } },
        dismissButton = { TextButton(onClick = { discard = false }) { Text(AppStrings.text(R.string.message_cancel)) } })
    effectTarget?.let { row ->
        var preview by remember(row.id) { mutableStateOf<android.graphics.Bitmap?>(null) }
        var error by remember(row.id) { mutableStateOf<String?>(null) }
        LaunchedEffect(row.id) {
            try { preview = model.preview(row.target) }
            catch (failure: Exception) { error = failure.message }
        }
        AlertDialog(onDismissRequest = { effectTarget = null }, title = { Text(row.target.displayName) },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Box(Modifier.fillMaxWidth().aspectRatio(1f), contentAlignment = Alignment.Center) {
                        preview?.let { Image(it.asImageBitmap(), row.target.displayName, Modifier.fillMaxSize(), contentScale = ContentScale.Fit) }
                        if (preview == null && error == null) CircularProgressIndicator()
                        error?.let { Text(it, color = MaterialTheme.colorScheme.error) }
                    }
                }
            }, confirmButton = { TextButton(onClick = { effectTarget = null }) { Text(stringResource(R.string.confirm)) } })
    }
}

@Composable
private fun BatchConfirmContent(
    state: BatchExportState,
    storage: PhotoStorage,
    format: ExportFormat,
    destination: Uri?,
    sizeChoice: ExportSizeChoice,
    customSize: String,
    outputSharpening: OutputSharpening,
    tiffCompression: TiffCompression,
    exportColorSpace: ExportColorSpace,
    jpegQuality: Int,
    sizeEstimateState: JpegSizeEstimateState,
    includeLocation: Boolean,
    includeSerialNumbers: Boolean,
    onAlbum: () -> Unit,
    onFiles: () -> Unit,
    onDirectory: () -> Unit,
    onAlbumOutput: () -> Unit,
    onFormat: (ExportFormat) -> Unit,
    onSize: (ExportSizeChoice) -> Unit,
    onCustomSize: (String) -> Unit,
    onOutputSharpening: (OutputSharpening) -> Unit,
    onTiffCompression: (TiffCompression) -> Unit,
    onExportColorSpace: (ExportColorSpace) -> Unit,
    onJpegQuality: (Int) -> Unit,
    onIncludeLocation: (Boolean) -> Unit,
    onIncludeSerialNumbers: (Boolean) -> Unit,
    onRemove: (String) -> Unit,
    onInspect: (BatchRow) -> Unit,
    onStart: () -> Unit,
) {
    var showSettings by rememberSaveable { mutableStateOf(false) }
    val context = LocalContext.current
    val recipes = remember(context) { MasterRecipe.load(context) }
    val bundledFilms = remember(context) { Film.all + BundledLooks.load(context) }
    val sourceSettings = state.job.source.settings
    val sourceLookName = recipes.firstOrNull { it.id == sourceSettings.recipeID }?.localizedName
        ?: if (sourceSettings.film == "neutral") stringResource(R.string.neutral_look)
        else bundledFilms.firstOrNull { it.id == sourceSettings.film }?.name ?: sourceSettings.film
    Column(Modifier.fillMaxSize()) {
    LazyColumn(Modifier.fillMaxWidth().weight(1f), contentPadding = PaddingValues(bottom = 12.dp)) {
        item {
            Text(AppStrings.text(R.string.message_adjustment_source), style = MaterialTheme.typography.titleLarge, modifier = Modifier.padding(20.dp, 16.dp, 20.dp, 8.dp))
            Row(Modifier.padding(horizontal = 20.dp, vertical = 12.dp), verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                Box(Modifier.size(80.dp)) { BatchThumbnail(storage, state.job.source.identity.value, state.job.source.sourceFile) }
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(state.job.source.displayName, maxLines = 2, overflow = TextOverflow.Ellipsis)
                    val settings = state.job.source.settings
                    Text("$sourceLookName · ${String.format(java.util.Locale.ROOT, "%.0f", settings.strength * 100f)}%",
                        color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodySmall)
                    Text(AppStrings.format(R.string.message_exposure_ev, settings.exposure), style = MaterialTheme.typography.bodySmall)
                }
            }
        }
        item {
            Row(Modifier.fillMaxWidth().padding(horizontal = 20.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(onClick = onAlbum, modifier = Modifier.weight(1f)) { Icon(AppIcons.Outlined.PhotoLibrary, null); Spacer(Modifier.width(6.dp)); Text(AppStrings.text(R.string.message_select_multiple_from_album)) }
                OutlinedButton(onClick = onFiles, modifier = Modifier.weight(1f)) { Icon(AppIcons.Outlined.FolderOpen, null); Spacer(Modifier.width(6.dp)); Text(AppStrings.text(R.string.message_select_multiple_files)) }
            }
        }
        item {
            Text(AppStrings.format(R.string.message_target_photos_selected, state.selectedCount.toString()), style = MaterialTheme.typography.titleMedium,
                modifier = Modifier.padding(20.dp, 20.dp, 20.dp, 8.dp))
        }
        if (state.job.rows.isEmpty()) item {
            Text(AppStrings.text(R.string.message_select_raw_photos_to_apply_the_current), color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp))
        }
        items(state.job.rows, key = { it.id }) { row ->
            Row(Modifier.fillMaxWidth().clickable { onInspect(row) }.padding(horizontal = 20.dp, vertical = 8.dp),
                verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.size(56.dp)) { BatchThumbnail(storage, row.target.sourceUri, row.target.sourceFile) }
                Spacer(Modifier.width(12.dp))
                Text(row.target.displayName, Modifier.weight(1f), maxLines = 1, overflow = TextOverflow.Ellipsis)
                TextButton(onClick = { onInspect(row) }) { Text(AppStrings.text(R.string.message_view)) }
                IconButton(onClick = { onRemove(row.id) }) { Icon(Icons.Outlined.Close, AppStrings.text(R.string.message_remove)) }
            }
        }
        item {
            Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp)) {
                Text(AppStrings.text(R.string.message_all_adjustments), style = MaterialTheme.typography.titleMedium, modifier = Modifier.weight(1f))
                TextButton(onClick = { showSettings = !showSettings }) { Text(if (showSettings) AppStrings.text(R.string.message_collapse) else AppStrings.text(R.string.message_expand)) }
            }
            if (showSettings) SettingsSummary(state.job.source.settings, sourceLookName, state.job.source.inputKind == com.rawlab.android.format.PhotoInputKind.RAW)
        }
        item {
            Text(AppStrings.text(R.string.message_output), style = MaterialTheme.typography.titleMedium, modifier = Modifier.padding(20.dp, 16.dp, 20.dp, 4.dp))
            ExportFormatControls(format, onFormat, Modifier.padding(horizontal = 20.dp), hdrEditing = state.job.source.settings.isHDREditing)
            if (format.supportsJpegQuality) {
                JpegQualityControls(
                    quality = jpegQuality,
                    onQualityChange = onJpegQuality,
                    estimateState = if (format.supportsJpegSizeEstimation) sizeEstimateState else null,
                    isBatch = true,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
                )
            }
            Column(Modifier.padding(horizontal = 20.dp, vertical = 8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                if (Build.VERSION.SDK_INT >= 29 && format.allowsGallery) {
                    FilterChip(selected = destination == null, onClick = onAlbumOutput, label = { Text(AppStrings.text(R.string.message_photo_gallery)) })
                }
                OutlinedButton(onClick = onDirectory) { Icon(AppIcons.Outlined.FolderOpen, null); Spacer(Modifier.width(4.dp)); Text(AppStrings.text(R.string.message_choose_directory)) }
            }
            ExportSizeControls(
                selected = sizeChoice,
                customText = customSize,
                onSelected = onSize,
                onCustomText = onCustomSize,
                modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
            )
            OutputSharpeningControls(
                selected = outputSharpening,
                onSelected = onOutputSharpening,
                modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
                enabled = format != ExportFormat.DNG,
            )
            if (format == ExportFormat.TIFF) {
                TiffCompressionControls(
                    selected = tiffCompression,
                    onSelected = onTiffCompression,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
                )
            }
            if (!state.job.source.settings.isHDREditing && format.supportsExportColorSpace) {
                ExportColorSpaceControls(
                    selected = exportColorSpace,
                    onSelected = onExportColorSpace,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
                    hdrEditing = state.job.source.settings.isHDREditing,
                    format = format,
                )
            }
            if (format != ExportFormat.DNG) {
                ExportPrivacyControls(
                    includeLocation = includeLocation,
                    includeSerialNumbers = includeSerialNumbers,
                    onIncludeLocationChange = onIncludeLocation,
                    onIncludeSerialNumbersChange = onIncludeSerialNumbers,
                    modifier = Modifier.padding(horizontal = 20.dp, vertical = 8.dp),
                )
            }
            Text(destination?.lastPathSegment ?: if (format.allowsGallery) AppStrings.text(R.string.message_photo_gallery)
                else AppStrings.text(R.string.message_choose_directory),
                Modifier.padding(horizontal = 20.dp), maxLines = 2, overflow = TextOverflow.Ellipsis)
            state.error?.let { Text(it, Modifier.padding(20.dp), color = MaterialTheme.colorScheme.error) }
        }
    }
    Text(AppStrings.text(R.string.message_for_this_export_only_each_photo_s), Modifier.padding(start = 20.dp, end = 20.dp, top = 8.dp),
        style = MaterialTheme.typography.bodySmall)
    val longEdge = ExportSize.parse(sizeChoice, customSize)
    val sizeValid = sizeChoice != ExportSizeChoice.CUSTOM || longEdge != null
    Button(onClick = onStart, enabled = sizeValid && state.job.rows.isNotEmpty() && (destination != null || (Build.VERSION.SDK_INT >= 29 && format.allowsGallery)), modifier = Modifier.fillMaxWidth().padding(20.dp)) {
        Text(AppStrings.format(R.string.message_export_photos, state.job.rows.size.toString()))
    }
    }
}

private fun exportSizeChoice(longEdge: Int?): ExportSizeChoice = when (longEdge) {
    null -> ExportSizeChoice.ORIGINAL
    2048 -> ExportSizeChoice.EDGE_2048
    3000 -> ExportSizeChoice.EDGE_3000
    4096 -> ExportSizeChoice.EDGE_4096
    else -> ExportSizeChoice.CUSTOM
}

@Composable
private fun BatchProgressContent(state: BatchExportState, onCancel: () -> Unit) {
    val context = LocalContext.current
    val reduceMotion = Settings.Global.getFloat(context.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f
    val fraction = state.completionFraction.coerceIn(0f, 1f)
    val animatedFraction by animateFloatAsState(targetValue = fraction, label = "batchExportProgress")
    Column(Modifier.fillMaxSize().padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            if (!reduceMotion) {
                CircularProgressIndicator(modifier = Modifier.size(18.dp), strokeWidth = 2.dp)
            }
            Text(if (state.stopping) AppStrings.text(R.string.message_stopping) else if (state.phase == BatchPhase.PREPARING) AppStrings.text(R.string.message_preparing) else AppStrings.text(R.string.message_exporting), style = MaterialTheme.typography.titleLarge)
        }
        if (!reduceMotion && (state.phase == BatchPhase.PREPARING || (fraction <= 0f && !state.stopping))) {
            LinearProgressIndicator(modifier = Modifier.fillMaxWidth())
        } else {
            LinearProgressIndicator(progress = { if (reduceMotion) fraction else animatedFraction }, modifier = Modifier.fillMaxWidth())
        }
        Text(AppStrings.format(R.string.message_completed, state.successCount.toString(), state.job.rows.size.toString()))
        LazyColumn(Modifier.weight(1f)) { items(state.job.rows, key = { it.id }) { row -> BatchRowLine(row, reduceMotion = reduceMotion) } }
        OutlinedButton(onClick = onCancel, enabled = !state.stopping, modifier = Modifier.fillMaxWidth()) { Text(if (state.stopping) AppStrings.text(R.string.message_stopping) else stringResource(R.string.cancel)) }
    }
}

@Composable
private fun BatchResultContent(state: BatchExportState, onRetry: () -> Unit, onContinue: () -> Unit, onClose: () -> Unit,
    onDirectory: () -> Unit, onConfirm: (String, Boolean) -> Unit, onDiscard: () -> Unit) {
    Column(Modifier.fillMaxSize().padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Text(if (state.phase == BatchPhase.COMPLETE) AppStrings.text(R.string.message_export_complete) else if (state.failedCount > 0) AppStrings.text(R.string.message_some_exports_failed) else AppStrings.text(R.string.message_export_result), style = MaterialTheme.typography.titleLarge)
        Text(AppStrings.format(R.string.message_succeeded_failed_not_processed, state.successCount.toString(), state.failedCount.toString(), (state.unfinishedCount - state.failedCount).toString()))
        if (state.confirmationCount > 0) Text(stringResource(R.string.batch_confirmation_count, state.confirmationCount))
        state.error?.let { Text(it, color = MaterialTheme.colorScheme.error) }
        LazyColumn(Modifier.weight(1f)) { items(state.job.rows, key = { it.id }) { row ->
            BatchRowLine(row)
            if (row.status == BatchRowStatus.NEEDS_CONFIRMATION) {
                Text(AppStrings.text(R.string.message_the_previous_save_result_is_uncertain_check), style = MaterialTheme.typography.bodySmall)
                Row {
                    TextButton(onClick = { onConfirm(row.id, true) }) { Text(AppStrings.text(R.string.message_output_found)) }
                    TextButton(onClick = { onConfirm(row.id, false) }) { Text(AppStrings.text(R.string.message_not_saved_export_again)) }
                }
            }
        } }
        if (state.unfinishedCount > 0 && state.job.settingsMode == BatchSettingsMode.UNIFORM_FROZEN) OutlinedButton(onClick = onDirectory, modifier = Modifier.fillMaxWidth()) { Icon(AppIcons.Outlined.FolderOpen, null); Text(AppStrings.text(R.string.message_choose_output_directory_again)) }
        if (state.failedCount > 0) Button(onClick = onRetry, modifier = Modifier.fillMaxWidth()) {
            Text(AppStrings.text(R.string.message_retry_failed_items))
        }
        if (state.unfinishedCount > state.failedCount) Button(onClick = onContinue, modifier = Modifier.fillMaxWidth()) {
            Text(AppStrings.format(R.string.message_continue_unfinished_items, state.unfinishedCount.toString()))
        }
        OutlinedButton(onClick = onClose, modifier = Modifier.fillMaxWidth()) { Text(AppStrings.text(R.string.message_close)) }
        if (state.phase != BatchPhase.COMPLETE) TextButton(onClick = onDiscard, modifier = Modifier.fillMaxWidth()) { Text(AppStrings.text(R.string.message_discard_task)) }
    }
}

@Composable
private fun BatchRowLine(row: BatchRow, reduceMotion: Boolean = false) {
    Row(Modifier.fillMaxWidth().padding(vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
        if ((row.status == BatchRowStatus.PROCESSING || row.status == BatchRowStatus.PUBLISHING) && !reduceMotion) {
            CircularProgressIndicator(modifier = Modifier.size(18.dp), strokeWidth = 2.dp)
        } else {
            val icon = when (row.status) {
                BatchRowStatus.SUCCESS -> Icons.Outlined.CheckCircle
                BatchRowStatus.FAILED -> Icons.Outlined.Close
                else -> Icons.Outlined.Refresh
            }
            Icon(icon, null, tint = if (row.status == BatchRowStatus.FAILED) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.primary)
        }
        Spacer(Modifier.width(8.dp))
        Column(Modifier.weight(1f)) {
            Text(row.target.displayName, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(when (row.status) {
                BatchRowStatus.PENDING -> AppStrings.text(R.string.message_waiting_to_export)
                BatchRowStatus.PROCESSING -> AppStrings.text(R.string.message_processing)
                BatchRowStatus.PUBLISHING -> AppStrings.text(R.string.message_saving)
                BatchRowStatus.NEEDS_CONFIRMATION -> AppStrings.text(R.string.message_awaiting_confirmation)
                BatchRowStatus.SUCCESS -> AppStrings.text(R.string.message_saved)
                BatchRowStatus.FAILED -> AppStrings.text(R.string.message_failed)
                BatchRowStatus.CANCELLED -> AppStrings.text(R.string.message_cancelled)
            }, style = MaterialTheme.typography.labelSmall)
            row.error?.let { Text(it, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall) }
        }
    }
}

@Composable
internal fun SettingsSummary(settings: EditSettings, lookName: String, isRaw: Boolean = true) {
    Column(Modifier.padding(horizontal = 20.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
        SettingLine(AppStrings.text(R.string.message_film), lookName)
        SettingLine(AppStrings.text(R.string.grain_amount), String.format(java.util.Locale.ROOT, "%.0f%%", settings.strength * 100))
        SettingLine(AppStrings.text(R.string.message_exposure), String.format(java.util.Locale.ROOT, "%+.2f EV", settings.exposure))
        val exposureLabels = listOf(
            AppStrings.text(R.string.exposure_scene),
            AppStrings.text(R.string.exposure_preview),
            AppStrings.text(R.string.exposure_sensor),
            AppStrings.text(R.string.exposure_preview_legacy),
        )
        SettingLine(AppStrings.text(R.string.exposure_basis), exposureLabels[com.rawlab.android.settings.ExposureModeOrder.displayIndexForMode(settings.exposureMode)])
        com.rawlab.android.settings.ColorGradingZone.entries.forEach { zone ->
            val title = AppStrings.text(R.string.color_grading) + " · " + AppStrings.text(com.rawlab.android.editor.ui.gradingZoneTitle(zone))
            SettingLine(title, String.format(androidx.compose.ui.platform.LocalConfiguration.current.locales[0], "%.1f° · %.1f%%",
                settings.colorGrading[zone].hue, settings.colorGrading[zone].saturation))
        }
        val hslChannels = listOf(R.string.hsl_red, R.string.hsl_orange, R.string.hsl_yellow, R.string.hsl_green,
            R.string.hsl_aqua, R.string.hsl_blue, R.string.hsl_purple, R.string.hsl_magenta)
        val hslAxes = listOf(R.string.hsl_hue, R.string.saturation, R.string.hsl_lightness)
        hslChannels.forEachIndexed { channel, title ->
            SettingLine("HSL · ${stringResource(title)}", hslAxes.mapIndexed { axis, label ->
                "${stringResource(label)} ${String.format(java.util.Locale.ROOT, "%+.1f", settings.hsl.value(axis, channel))}"
            }.joinToString(" · "))
        }
        SettingLine(AppStrings.text(R.string.message_highlights), String.format(java.util.Locale.ROOT, "%+.0f%%", (-settings.highlights * 100).canonicalZero()))
        SettingLine(AppStrings.text(R.string.message_shadows), String.format(java.util.Locale.ROOT, "%+.0f%%", settings.shadows * 100))
        SettingLine(AppStrings.text(R.string.message_contrast), String.format(java.util.Locale.ROOT, "%+.0f%%", ((settings.contrast - 1f) * 100).canonicalZero()))
        if (settings.curve.mode == com.rawlab.android.settings.ToneCurveMode.LEGACY) {
            SettingLine(AppStrings.text(R.string.message_s_curve), String.format(java.util.Locale.ROOT, "%+.0f%%", settings.toneCurve * 100))
        }
        com.rawlab.android.settings.ToneCurveChannel.entries.forEach { channel ->
            val shape = settings.curve.shape(channel)
            if (shape.mode == com.rawlab.android.settings.ToneCurveMode.CUSTOM) {
                val name = if (channel == com.rawlab.android.settings.ToneCurveChannel.RGB) "RGB" else channel.name.take(1)
                SettingLine(name, stringResource(R.string.curve_summary, shape.points.size))
                shape.points.forEachIndexed { index, point ->
                    SettingLine(stringResource(R.string.curve_point_number, index + 1), String.format(androidx.compose.ui.platform.LocalConfiguration.current.locales[0], "%.2f → %.2f", point.x, point.y))
                }
            }
        }
        SettingLine(AppStrings.text(R.string.black_point), String.format(java.util.Locale.ROOT, "%+.0f%%", settings.blackPoint))
        SettingLine(AppStrings.text(R.string.white_point), String.format(java.util.Locale.ROOT, "%+.0f%%", settings.whitePoint))
        SettingLine(AppStrings.text(R.string.vibrance), String.format(java.util.Locale.ROOT, "%+.0f%%", settings.vibrance))
        SettingLine(AppStrings.text(R.string.clarity), formatAdjustment(settings.clarity, 1f) + "%")
        SettingLine(AppStrings.text(R.string.dehaze), formatAdjustment(settings.dehaze, 1f) + "%")
        SettingLine(AppStrings.text(R.string.message_saturation), String.format(java.util.Locale.ROOT, "%+.0f%%", ((settings.saturation - 1f) * 100).canonicalZero()))
        val isV5RelativeWb = com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance.usesRelativeSlider(settings, isRaw)
        if (isV5RelativeWb) {
            val wb = com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance
            SettingLine(AppStrings.text(R.string.message_white_balance), AppStrings.text(R.string.adjustment_summary_relative_white_balance))
            SettingLine(AppStrings.text(R.string.message_temperature), wb.formattedSlider(wb.sliderFromKelvin(settings.temperature)))
            SettingLine(AppStrings.text(R.string.message_tint), wb.formattedSlider(wb.clampedTint(settings.tint)))
        } else {
            SettingLine(AppStrings.text(R.string.message_white_balance), if (settings.customWb) AppStrings.text(R.string.message_custom) else AppStrings.text(R.string.message_as_shot_for_each_photo))
            if (settings.customWb) {
                SettingLine(AppStrings.text(R.string.message_temperature), String.format(java.util.Locale.ROOT, "%.0f K", settings.temperature))
                SettingLine(AppStrings.text(R.string.message_tint), String.format(java.util.Locale.ROOT, "%+.0f", settings.tint))
            }
        }
        SettingLine(AppStrings.text(R.string.message_sharpening), String.format(java.util.Locale.ROOT, "%.0f%%", settings.sharpening * 100))
        SettingLine(AppStrings.text(R.string.message_denoise), if (settings.denoise.enabled) AppStrings.text(R.string.message_on) else AppStrings.text(R.string.disabled))
        SettingLine(AppStrings.text(R.string.message_luma_denoise), String.format(java.util.Locale.ROOT, "%.0f", settings.denoise.luma))
        SettingLine(AppStrings.text(R.string.message_chroma_denoise), String.format(java.util.Locale.ROOT, "%.0f", settings.denoise.chroma))
        SettingLine(AppStrings.text(R.string.message_coarse_grain_denoise), String.format(java.util.Locale.ROOT, "%.0f", settings.denoise.coarse))
        SettingLine(AppStrings.text(R.string.lens_matching), if (settings.lens.manual) AppStrings.text(R.string.lens_manual) else AppStrings.text(R.string.lens_automatic))
        SettingLine(AppStrings.text(R.string.lens_distortion_short), if (settings.lens.distortion) AppStrings.text(R.string.message_on) else AppStrings.text(R.string.disabled))
        SettingLine(AppStrings.text(R.string.lens_tca), if (settings.lens.tca) AppStrings.text(R.string.message_on) else AppStrings.text(R.string.disabled))
        SettingLine(AppStrings.text(R.string.lens_vignetting), if (settings.lens.vignetting) AppStrings.text(R.string.message_on) else AppStrings.text(R.string.disabled))
        SettingLine(AppStrings.text(R.string.lens_auto_crop), if (settings.lens.autoCrop) AppStrings.text(R.string.message_on) else AppStrings.text(R.string.disabled))
        Text(AppStrings.text(R.string.geometry), style = MaterialTheme.typography.labelLarge)
        Text(AppStrings.format(R.string.geometry_summary,
            settings.geometry.cropX * 100f, settings.geometry.cropY * 100f,
            settings.geometry.cropWidth * 100f, settings.geometry.cropHeight * 100f,
            settings.geometry.quarterTurns * 90, settings.geometry.straightenDegrees),
            style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        SettingLine(AppStrings.text(R.string.geometry_flip_horizontal), if (settings.geometry.flipHorizontal) AppStrings.text(R.string.message_on) else AppStrings.text(R.string.disabled))
        SettingLine(AppStrings.text(R.string.geometry_flip_vertical), if (settings.geometry.flipVertical) AppStrings.text(R.string.message_on) else AppStrings.text(R.string.disabled))
        SettingLine(AppStrings.text(R.string.geometry_perspective_horizontal), String.format(java.util.Locale.ROOT, "%+.0f", (settings.geometry.perspectiveHorizontal * 100f).canonicalZero()))
        SettingLine(AppStrings.text(R.string.geometry_perspective_vertical), String.format(java.util.Locale.ROOT, "%+.0f", (settings.geometry.perspectiveVertical * 100f).canonicalZero()))
        SettingLine(AppStrings.text(R.string.display_chroma_denoise), AppStrings.text(when (settings.displayChromaDenoise) {
            1 -> R.string.denoise_detail
            2 -> R.string.denoise_clean
            else -> R.string.disabled
        }))
        SettingLine(AppStrings.text(R.string.vignette), AppStrings.format(R.string.vignette_summary,
            settings.effects.vignetteAmount, settings.effects.vignetteMidpoint, settings.effects.vignetteRoundness,
            settings.effects.vignetteFeather, settings.effects.vignetteHighlights))
        SettingLine(AppStrings.text(R.string.grain), AppStrings.format(R.string.grain_summary,
            settings.effects.grainAmount, settings.effects.grainSize, settings.effects.grainRoughness))
    }
}

@Composable
private fun SettingLine(title: String, value: String) {
    Row(Modifier.fillMaxWidth().padding(vertical = 4.dp)) { Text(title, Modifier.weight(1f)); Text(value, color = MaterialTheme.colorScheme.onSurfaceVariant) }
}

@Composable
internal fun BatchThumbnail(storage: PhotoStorage, uri: String?, file: java.io.File) {
    val thumbnail by produceState<android.graphics.Bitmap?>(null, uri) {
        value = uri?.let {
            kotlinx.coroutines.withContext(kotlinx.coroutines.Dispatchers.IO) { storage.thumbnail(Uri.parse(it)) }
        } ?: readSourceThumbnail(file, ::orientedExifThumbnail)
    }
    Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
        thumbnail?.let { Image(it.asImageBitmap(), null, Modifier.fillMaxSize(), contentScale = ContentScale.Fit) }
            ?: Icon(AppIcons.Outlined.PhotoLibrary, null)
    }
}

internal suspend fun <T> readSourceThumbnail(
    file: java.io.File,
    convert: (androidx.exifinterface.media.ExifInterface) -> T?,
): T? = kotlinx.coroutines.runInterruptible(kotlinx.coroutines.Dispatchers.IO) {
    try {
        com.rawlab.android.format.SourceExif.read(file, "batchThumbnail") { convert(it) }
    } catch (cancelled: kotlinx.coroutines.CancellationException) {
        throw cancelled
    } catch (_: Throwable) {
        null
    }
}

private fun orientedExifThumbnail(exif: androidx.exifinterface.media.ExifInterface): android.graphics.Bitmap? {
    val original = exif.thumbnailBitmap ?: return null
    val matrix = android.graphics.Matrix().apply {
        if (exif.isFlipped) postScale(-1f, 1f)
        postRotate(exif.rotationDegrees.toFloat())
    }
    return android.graphics.Bitmap.createBitmap(original, 0, 0, original.width, original.height, matrix, true)
}

@Composable
private fun FrozenBatchContent(state: BatchExportState, onInspect: (BatchRow) -> Unit, onStart: () -> Unit, onDiscard: () -> Unit) {
    Column(Modifier.fillMaxSize().padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Text(stringResource(R.string.collection_frozen), style = MaterialTheme.typography.titleLarge)
        Text(stringResource(R.string.collection_frozen_summary, state.job.rows.size, state.job.outputFormat.name, state.job.outputLongEdge?.toString() ?: stringResource(R.string.info_original_dimensions)))
        Text(state.job.destination ?: stringResource(R.string.save_album))
        LazyColumn(Modifier.weight(1f)) {
            items(state.job.rows, key = { it.id }) { row ->
                var expanded by remember { mutableStateOf(false) }
                TextButton(onClick = { expanded = !expanded }) { Text(row.target.displayName) }
                if (expanded) SettingsSummary(row.target.frozen!!.settings, row.target.frozen!!.settings.film, row.target.inputKind == com.rawlab.android.format.PhotoInputKind.RAW)
                TextButton(onClick = { onInspect(row) }) { Text(AppStrings.text(R.string.message_view)) }
            }
        }
        state.error?.let { Text(com.rawlab.android.editor.collectionMessage(it), color = MaterialTheme.colorScheme.error) }
        Button(onClick = onStart, modifier = Modifier.fillMaxWidth()) { Text(stringResource(R.string.batch_export)) }
        TextButton(onClick = onDiscard, modifier = Modifier.fillMaxWidth()) { Text(AppStrings.text(R.string.message_discard_task)) }
    }
}
