package com.rawlab.android.about

import android.content.ActivityNotFoundException
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.text.format.Formatter
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Refresh
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.DialogProperties
import com.rawlab.android.R
import com.rawlab.android.analytics.UsageAnalyticsState
import com.rawlab.android.camera.CameraOriginalsSummary
import com.rawlab.android.diagnostics.DiagnosticUiState
import com.rawlab.android.photo.RetainedCopiesSummary
import com.rawlab.android.photo.SettingsCacheCleaner
import com.rawlab.android.photo.SystemPhotoStore
import com.rawlab.android.ui.AppIcons
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.io.IOException

internal enum class SettingsTab(val titleRes: Int, val tag: String) {
    GENERAL(R.string.settings_tab_general, "settings.tab.general"),
    STORAGE(R.string.settings_tab_storage, "settings.tab.storage"),
    PRIVACY(R.string.settings_tab_privacy, "settings.tab.privacy"),
    ASSISTANT(R.string.settings_tab_assistant, "settings.tab.assistant"),
}

@Composable
internal fun SettingsDialog(
    updateState: UpdateState,
    onAutomaticUpdate: (Boolean) -> Unit,
    onCheckUpdates: () -> Unit,
    onClose: () -> Unit,
    gpuEnabled: Boolean = true, canChangeGpu: Boolean = true,
    onGpuChange: (Boolean) -> Unit = {},
    hapticsEnabled: Boolean = true,
    onHapticsChange: (Boolean) -> Unit = {},
    canClearLocalImportedCopies: Boolean = true,
    inspectLocalImportedCopies: suspend () -> Long = { 0L },
    clearLocalImportedCopies: suspend () -> Long = { 0L },
    cameraTransferring: Boolean = false,
    inspectCameraTransferCache: suspend () -> Long = { 0L },
    clearCameraTransferCache: suspend () -> Long? = { 0L },
    canManageRetainedStorage: Boolean = true,
    cameraOriginalsInspect: suspend () -> CameraOriginalsSummary? = { null },
    cameraOriginalsPending: suspend () -> CameraOriginalsSummary? = { null },
    cameraOriginalsPrune: suspend () -> CameraOriginalsSummary? = { null }, subjectModels: @Composable () -> Unit = {},
    usageState: UsageAnalyticsState = UsageAnalyticsState(available = false, enabled = false),
    onUsage: (Boolean) -> Unit = {},
    diagnosticState: DiagnosticUiState = DiagnosticUiState(),
    onDiagnosticRecording: (Boolean) -> Unit = {},
    onDiagnosticNote: (String) -> Unit = {},
    onDiagnosticSaveToUri: (Uri) -> Unit = {},
    onDiagnosticShare: () -> Unit = {},
    onDiagnosticUpload: () -> Unit = {},
    onDiagnosticTogglePreview: () -> Unit = {},
    onDiagnosticClear: () -> Unit = {},
    onDiagnosticCodeCopied: () -> Unit = {},
) {
    val context = LocalContext.current
    var selectedTabIndex by rememberSaveable { mutableIntStateOf(0) }
    val selectedTab = SettingsTab.entries.getOrElse(selectedTabIndex) { SettingsTab.GENERAL }
    var linkFailed by remember { mutableStateOf(false) }

    val saveZipLauncher = rememberLauncherForActivityResult(
        ActivityResultContracts.CreateDocument("application/zip")
    ) { uri ->
        if (uri != null) onDiagnosticSaveToUri(uri)
    }

    fun open(url: String) {
        try { context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url))) }
        catch (_: ActivityNotFoundException) { linkFailed = true }
    }

    AlertDialog(
        onDismissRequest = onClose,
        properties = DialogProperties(usePlatformDefaultWidth = false),
        modifier = Modifier
            .padding(horizontal = 20.dp, vertical = 16.dp)
            .widthIn(max = 580.dp)
            .testTag("settings.dialog"),
        title = { Text(stringResource(R.string.app_settings)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Row(
                    modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    SettingsTab.entries.forEachIndexed { index, tab ->
                        FilterChip(
                            selected = index == selectedTabIndex,
                            onClick = { selectedTabIndex = index },
                            label = { Text(stringResource(tab.titleRes)) },
                            modifier = Modifier.testTag(tab.tag),
                        )
                    }
                }
                HorizontalDivider()
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .heightIn(min = 240.dp, max = 440.dp)
                        .verticalScroll(rememberScrollState()),
                    verticalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    when (selectedTab) {
                        SettingsTab.GENERAL -> GeneralSettingsSection(
                            updateState = updateState,
                            onAutomaticUpdate = onAutomaticUpdate,
                            onCheckUpdates = onCheckUpdates,
                            gpuEnabled = gpuEnabled,
                            canChangeGpu = canChangeGpu,
                            onGpuChange = onGpuChange,
                            hapticsEnabled = hapticsEnabled,
                            onHapticsChange = onHapticsChange,
                            onOpenLink = ::open,
                            linkFailed = linkFailed,
                        )
                        SettingsTab.STORAGE -> StorageSettingsSection(
                            canClearLocalImportedCopies = canClearLocalImportedCopies,
                            inspectLocalImportedCopies = inspectLocalImportedCopies,
                            clearLocalImportedCopies = clearLocalImportedCopies,
                            cameraTransferring = cameraTransferring,
                            inspectCameraTransferCache = inspectCameraTransferCache,
                            clearCameraTransferCache = clearCameraTransferCache,
                            canManageRetainedStorage = canManageRetainedStorage,
                            cameraOriginalsInspect = cameraOriginalsInspect,
                            cameraOriginalsPending = cameraOriginalsPending,
                            cameraOriginalsPrune = cameraOriginalsPrune,
                        )
                        SettingsTab.PRIVACY -> PrivacyAndDiagnosticsSection(
                            usageState = usageState,
                            onUsage = onUsage,
                            diagnosticState = diagnosticState,
                            onDiagnosticRecording = onDiagnosticRecording,
                            onDiagnosticNote = onDiagnosticNote,
                            onDiagnosticSaveZip = { saveZipLauncher.launch("RawLab-Diagnostics.zip") },
                            onDiagnosticShare = onDiagnosticShare,
                            onDiagnosticUpload = onDiagnosticUpload,
                            onDiagnosticTogglePreview = onDiagnosticTogglePreview,
                            onDiagnosticClear = onDiagnosticClear,
                            onDiagnosticCodeCopied = onDiagnosticCodeCopied,
                            onOpenLink = ::open,
                            linkFailed = linkFailed,
                        )
                        SettingsTab.ASSISTANT -> AssistantSettingsSection()
                    }
                    if (selectedTab == SettingsTab.STORAGE) subjectModels()
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onClose, modifier = Modifier.testTag("settings.confirm")) {
                Text(stringResource(R.string.confirm))
            }
        },
    )
}

@Composable
private fun GeneralSettingsSection(
    updateState: UpdateState,
    onAutomaticUpdate: (Boolean) -> Unit,
    onCheckUpdates: () -> Unit,
    gpuEnabled: Boolean,
    canChangeGpu: Boolean,
    onGpuChange: (Boolean) -> Unit,
    hapticsEnabled: Boolean,
    onHapticsChange: (Boolean) -> Unit,
    onOpenLink: (String) -> Unit,
    linkFailed: Boolean,
) {
    LanguageMenu()
    val gpuLabel = stringResource(R.string.gpu_auto)
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(gpuLabel, Modifier.weight(1f))
        Switch(
            checked = gpuEnabled,
            onCheckedChange = onGpuChange,
            enabled = canChangeGpu,
            modifier = Modifier.testTag("settings.gpuAuto").semantics { contentDescription = gpuLabel },
        )
    }
    val hapticsLabel = stringResource(R.string.adjustment_haptics)
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(hapticsLabel, Modifier.weight(1f))
        Switch(
            checked = hapticsEnabled,
            onCheckedChange = onHapticsChange,
            modifier = Modifier.testTag("settings.haptics").semantics { contentDescription = hapticsLabel },
        )
    }
    CaptureSharpeningPreferencesSection()
    val automaticLabel = stringResource(R.string.auto_update_check)
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(automaticLabel, Modifier.weight(1f))
        Switch(
            checked = updateState.automatic,
            onCheckedChange = onAutomaticUpdate,
            modifier = Modifier.testTag("settings.autoUpdate").semantics { contentDescription = automaticLabel },
        )
    }
    Text(
        when (updateState.status) {
            UpdateStatus.UNCHECKED -> stringResource(R.string.update_unchecked)
            UpdateStatus.CHECKING -> stringResource(R.string.update_checking)
            UpdateStatus.CURRENT -> stringResource(R.string.update_current)
            UpdateStatus.AVAILABLE -> stringResource(R.string.update_available, updateState.available?.version.orEmpty())
            UpdateStatus.FAILED -> stringResource(R.string.update_failed)
        },
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
    TextButton(
        onClick = onCheckUpdates,
        enabled = updateState.status != UpdateStatus.CHECKING,
        modifier = Modifier.testTag("settings.checkUpdates"),
    ) {
        Icon(Icons.Outlined.Refresh, null)
        Spacer(Modifier.width(8.dp))
        Text(stringResource(R.string.check_updates))
    }
    updateState.available?.let { release ->
        Button(onClick = { onOpenLink(release.url) }) {
            Text(stringResource(R.string.update_download, release.version))
        }
        if (release.notes.isNotBlank()) {
            Text(release.notes, style = MaterialTheme.typography.bodySmall)
        }
    }
    if (linkFailed) {
        Text(stringResource(R.string.browser_unavailable), color = MaterialTheme.colorScheme.error)
    }
}

@Composable
private fun StorageSettingsSection(
    canClearLocalImportedCopies: Boolean,
    inspectLocalImportedCopies: suspend () -> Long,
    clearLocalImportedCopies: suspend () -> Long,
    cameraTransferring: Boolean,
    inspectCameraTransferCache: suspend () -> Long,
    clearCameraTransferCache: suspend () -> Long?,
    canManageRetainedStorage: Boolean,
    cameraOriginalsInspect: suspend () -> CameraOriginalsSummary?,
    cameraOriginalsPending: suspend () -> CameraOriginalsSummary?,
    cameraOriginalsPrune: suspend () -> CameraOriginalsSummary?,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val editedPreviewsDir = remember(context) { SettingsCacheCleaner.editedThumbnailsDirectory(context.cacheDir) }

    var editedThumbnailsBytes by remember { mutableLongStateOf(0L) }
    var editedThumbnailsCleared by remember { mutableStateOf(false) }
    var clearingEditedThumbnails by remember { mutableStateOf(false) }

    var localImportedBytes by remember { mutableLongStateOf(0L) }
    var localImportedCleared by remember { mutableStateOf(false) }
    var clearingLocalImported by remember { mutableStateOf(false) }

    var cameraCacheBytes by remember { mutableLongStateOf(0L) }
    var cameraCacheCleared by remember { mutableStateOf(false) }
    var clearingCameraCache by remember { mutableStateOf(false) }

    LaunchedEffect(editedPreviewsDir) {
        editedThumbnailsBytes = withContext(Dispatchers.IO) {
            SettingsCacheCleaner.inspectEditedThumbnailCacheBytes(editedPreviewsDir)
        }
        localImportedBytes = withContext(Dispatchers.IO) { inspectLocalImportedCopies() }
        cameraCacheBytes = withContext(Dispatchers.IO) { inspectCameraTransferCache() }
    }

    CacheItemRow(
        title = stringResource(R.string.settings_edited_thumbnail_cache),
        sizeText = Formatter.formatShortFileSize(context, editedThumbnailsBytes),
        buttonLabel = stringResource(R.string.settings_clear_cache),
        buttonTag = "settings.clearEditedThumbnails",
        sizeTag = "settings.editedThumbnailsSize",
        enabled = !clearingEditedThumbnails,
        cleared = editedThumbnailsCleared,
        onClear = {
            scope.launch {
                clearingEditedThumbnails = true
                try {
                    withContext(Dispatchers.IO) {
                        SettingsCacheCleaner.clearEditedThumbnailCache(editedPreviewsDir)
                    }
                    editedThumbnailsBytes = withContext(Dispatchers.IO) {
                        SettingsCacheCleaner.inspectEditedThumbnailCacheBytes(editedPreviewsDir)
                    }
                    editedThumbnailsCleared = true
                } finally {
                    clearingEditedThumbnails = false
                }
            }
        },
    )

    CacheItemRow(
        title = stringResource(R.string.settings_local_imported_copies),
        sizeText = Formatter.formatShortFileSize(context, localImportedBytes),
        buttonLabel = stringResource(R.string.settings_clear_cache),
        buttonTag = "settings.clearLocalImportedCopies",
        sizeTag = "settings.localImportedCopiesSize",
        enabled = canClearLocalImportedCopies && !clearingLocalImported,
        cleared = localImportedCleared,
        onClear = {
            scope.launch {
                clearingLocalImported = true
                try {
                    withContext(Dispatchers.IO) { clearLocalImportedCopies() }
                    localImportedBytes = withContext(Dispatchers.IO) { inspectLocalImportedCopies() }
                    localImportedCleared = true
                } finally {
                    clearingLocalImported = false
                }
            }
        },
    )

    CacheItemRow(
        title = stringResource(R.string.settings_camera_transfer_cache),
        sizeText = Formatter.formatShortFileSize(context, cameraCacheBytes),
        buttonLabel = stringResource(R.string.settings_clear_cache),
        buttonTag = "settings.clearCameraTransferCache",
        sizeTag = "settings.cameraTransferCacheSize",
        enabled = !cameraTransferring && !clearingCameraCache,
        cleared = cameraCacheCleared,
        onClear = {
            scope.launch {
                clearingCameraCache = true
                try {
                    val result = withContext(Dispatchers.IO) { clearCameraTransferCache() }
                    cameraCacheBytes = withContext(Dispatchers.IO) { inspectCameraTransferCache() }
                    if (result != null) cameraCacheCleared = true
                } finally {
                    clearingCameraCache = false
                }
            }
        },
    )

    Text(
        stringResource(R.string.settings_cache_reassurance),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )

    HorizontalDivider()
    SystemPhotoStorageSection(
        enabled = canManageRetainedStorage,
        directory = remember(context) { File(context.filesDir, "system-photos") },
    )
    CameraOriginalsStorageSection(
        enabled = canManageRetainedStorage && !cameraTransferring,
        inspect = cameraOriginalsInspect,
        pending = cameraOriginalsPending,
        prune = cameraOriginalsPrune,
    )
}

@Composable
internal fun CacheItemRow(
    title: String,
    sizeText: String,
    buttonLabel: String,
    buttonTag: String,
    sizeTag: String,
    enabled: Boolean,
    cleared: Boolean,
    onClear: () -> Unit,
) {
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Column(Modifier.weight(1f)) {
                Text(title, style = MaterialTheme.typography.titleSmall)
                Text(
                    sizeText,
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.testTag(sizeTag),
                )
            }
            OutlinedButton(
                onClick = onClear,
                enabled = enabled,
                modifier = Modifier.testTag(buttonTag),
            ) {
                Text(buttonLabel)
            }
        }
        if (cleared) {
            Text(
                stringResource(R.string.settings_cache_cleared),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
private fun PrivacyAndDiagnosticsSection(
    usageState: UsageAnalyticsState,
    onUsage: (Boolean) -> Unit,
    diagnosticState: DiagnosticUiState,
    onDiagnosticRecording: (Boolean) -> Unit,
    onDiagnosticNote: (String) -> Unit,
    onDiagnosticSaveZip: () -> Unit,
    onDiagnosticShare: () -> Unit,
    onDiagnosticUpload: () -> Unit,
    onDiagnosticTogglePreview: () -> Unit,
    onDiagnosticClear: () -> Unit,
    onDiagnosticCodeCopied: () -> Unit,
    onOpenLink: (String) -> Unit,
    linkFailed: Boolean,
) {
    val context = LocalContext.current
    val usageLabel = stringResource(R.string.usage_analytics)
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(usageLabel, Modifier.weight(1f))
        Switch(
            checked = usageState.enabled,
            onCheckedChange = onUsage,
            enabled = usageState.available || usageState.enabled,
            modifier = Modifier.testTag("settings.usageAnalytics").semantics { contentDescription = usageLabel },
        )
    }
    Text(stringResource(usageState.statusMessage()), style = MaterialTheme.typography.bodySmall)
    Text(
        stringResource(R.string.usage_privacy),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
    Text(
        stringResource(R.string.usage_install_id),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
    TextButton(onClick = { onOpenLink("https://terms.alicdn.com/legal-agreement/terms/privacy_policy_full/20240308104330389/20240308104330389.html") }) {
        Icon(AppIcons.AutoMirrored.Outlined.OpenInNew, null)
        Spacer(Modifier.width(8.dp))
        Text(stringResource(R.string.usage_privacy_policy))
    }
    if (linkFailed) {
        Text(stringResource(R.string.browser_unavailable), color = MaterialTheme.colorScheme.error)
    }

    HorizontalDivider()
    Text(stringResource(R.string.diagnostics_title), style = MaterialTheme.typography.titleSmall)
    val recordingLabel = stringResource(R.string.diagnostics_recording)
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(recordingLabel, Modifier.weight(1f))
        Switch(
            checked = diagnosticState.isRecording,
            onCheckedChange = onDiagnosticRecording,
            modifier = Modifier.testTag("diagnostics.recording").semantics { contentDescription = recordingLabel },
        )
    }
    Text(stringResource(diagnosticState.statusRes), style = MaterialTheme.typography.bodySmall)
    Text(
        stringResource(R.string.diagnostics_privacy_notice),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
    OutlinedTextField(
        value = diagnosticState.userNote,
        onValueChange = onDiagnosticNote,
        label = { Text(stringResource(R.string.diagnostics_note_label)) },
        singleLine = true,
        modifier = Modifier.fillMaxWidth().testTag("diagnostics.note"),
    )
    diagnosticState.lastUploadedReportID?.let { code ->
        Row(
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text(
                stringResource(R.string.diagnostics_code_format, code),
                fontFamily = FontFamily.Monospace,
                modifier = Modifier.weight(1f),
            )
            OutlinedButton(
                onClick = {
                    val clipboard = context.getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
                    clipboard?.setPrimaryClip(ClipData.newPlainText("RawLab Diagnostic Code", code))
                    onDiagnosticCodeCopied()
                },
                modifier = Modifier.testTag("diagnostics.copyCode"),
            ) {
                Text(stringResource(if (diagnosticState.copiedCode) R.string.diagnostics_copied else R.string.diagnostics_copy_code))
            }
        }
    }
    diagnosticState.feedbackRes?.let { resId ->
        Text(
            stringResource(resId),
            style = MaterialTheme.typography.bodySmall,
            color = if (diagnosticState.feedbackIsError) MaterialTheme.colorScheme.error else MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }
    val canAct = (diagnosticState.hasExportableLogs || diagnosticState.isRecording) && !diagnosticState.isUploading
    Row(
        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
        horizontalArrangement = Arrangement.spacedBy(8.dp),
    ) {
        OutlinedButton(
            onClick = onDiagnosticSaveZip,
            enabled = canAct,
            modifier = Modifier.testTag("diagnostics.saveZip"),
        ) {
            Text(stringResource(R.string.diagnostics_save_device))
        }
        OutlinedButton(
            onClick = onDiagnosticShare,
            enabled = canAct,
            modifier = Modifier.testTag("diagnostics.shareZip"),
        ) {
            Text(stringResource(R.string.diagnostics_share_zip))
        }
        Button(
            onClick = onDiagnosticUpload,
            enabled = canAct,
            modifier = Modifier.testTag("diagnostics.upload"),
        ) {
            Text(stringResource(if (diagnosticState.isUploading) R.string.diagnostics_uploading else R.string.diagnostics_upload))
        }
    }
    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        TextButton(
            onClick = onDiagnosticTogglePreview,
            enabled = diagnosticState.hasExportableLogs || diagnosticState.isRecording,
            modifier = Modifier.testTag("diagnostics.preview"),
        ) {
            Text(stringResource(R.string.diagnostics_preview))
        }
        if (diagnosticState.hasExportableLogs) {
            TextButton(
                onClick = onDiagnosticClear,
                enabled = !diagnosticState.isUploading,
                modifier = Modifier.testTag("diagnostics.clear"),
            ) {
                Text(stringResource(R.string.diagnostics_clear), color = MaterialTheme.colorScheme.error)
            }
        }
    }
    diagnosticState.previewText?.let { preview ->
        Surface(
            color = MaterialTheme.colorScheme.surfaceContainerLow,
            shape = MaterialTheme.shapes.small,
            modifier = Modifier.fillMaxWidth().heightIn(max = 180.dp),
        ) {
            Text(
                preview,
                fontFamily = FontFamily.Monospace,
                style = MaterialTheme.typography.bodySmall,
                modifier = Modifier.padding(8.dp).verticalScroll(rememberScrollState()),
            )
        }
    }
}

@Composable
private fun AssistantSettingsSection() {
    Text(
        stringResource(R.string.settings_assistant_reserved_title),
        style = MaterialTheme.typography.titleSmall,
    )
    Text(
        stringResource(R.string.settings_assistant_reserved_desc),
        style = MaterialTheme.typography.bodySmall,
        color = MaterialTheme.colorScheme.onSurfaceVariant,
    )
}

private fun UsageAnalyticsState.statusMessage(): Int = issue?.message ?: when {
    !available -> R.string.usage_unavailable
    enabled -> R.string.usage_enabled
    else -> R.string.usage_disabled
}

private sealed interface StorageCleanupFeedback {
    data class Cleared(val fileCount: Int, val totalBytes: Long) : StorageCleanupFeedback
    data object Failed : StorageCleanupFeedback
}

@Composable
private fun SystemPhotoStorageSection(enabled: Boolean, directory: File) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var summary by remember(directory) { mutableStateOf<RetainedCopiesSummary?>(null) }
    var loading by remember(directory) { mutableStateOf(true) }
    var clearing by remember(directory) { mutableStateOf(false) }
    var confirmTarget by remember(directory) { mutableStateOf<RetainedCopiesSummary?>(null) }
    var feedback by remember(directory) { mutableStateOf<StorageCleanupFeedback?>(null) }
    LaunchedEffect(directory) {
        loading = true
        try {
            summary = withContext(Dispatchers.IO) { SystemPhotoStore.inspectRetainedCopies(directory) }
        } catch (_: IOException) {
            summary = null
            feedback = StorageCleanupFeedback.Failed
        } finally {
            loading = false
        }
    }
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        Text(stringResource(R.string.storage_section_title), style = MaterialTheme.typography.titleSmall)
        summary?.let { current ->
            Text(
                stringResource(
                    R.string.storage_system_photo_copies_summary,
                    current.fileCount,
                    Formatter.formatShortFileSize(context, current.totalBytes),
                ),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.testTag("settings-system-photos-summary"),
            )
        }
        OutlinedButton(
            onClick = {
                scope.launch {
                    loading = true
                    feedback = null
                    try {
                        val latest = withContext(Dispatchers.IO) { SystemPhotoStore.inspectRetainedCopies(directory) }
                        summary = latest
                        confirmTarget = latest
                    } catch (_: IOException) {
                        feedback = StorageCleanupFeedback.Failed
                    } finally {
                        loading = false
                    }
                }
            },
            enabled = enabled && !loading && !clearing,
            modifier = Modifier.testTag("settings-clear-system-photos"),
        ) {
            Text(stringResource(R.string.storage_clear_system_photo_copies))
        }
        when (val currentFeedback = feedback) {
            is StorageCleanupFeedback.Cleared -> Text(
                stringResource(
                    R.string.storage_clear_system_photo_copies_done,
                    currentFeedback.fileCount,
                    Formatter.formatShortFileSize(context, currentFeedback.totalBytes),
                ),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.testTag("settings-system-photos-feedback"),
            )
            StorageCleanupFeedback.Failed -> Text(
                stringResource(R.string.storage_clear_system_photo_copies_failed),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.error,
                modifier = Modifier.testTag("settings-system-photos-feedback"),
            )
            null -> Unit
        }
    }
    confirmTarget?.let { target ->
        AlertDialog(
            onDismissRequest = { if (!clearing) confirmTarget = null },
            title = { Text(stringResource(R.string.storage_clear_system_photo_copies)) },
            text = {
                Text(
                    stringResource(
                        R.string.storage_clear_system_photo_copies_confirm,
                        target.fileCount,
                        Formatter.formatShortFileSize(context, target.totalBytes),
                    )
                )
            },
            confirmButton = {
                TextButton(
                    onClick = {
                        scope.launch {
                            clearing = true
                            try {
                                val cleared = withContext(Dispatchers.IO) { SystemPhotoStore.clearRetainedCopies(directory) }
                                val refreshed = withContext(Dispatchers.IO) {
                                    runCatching { SystemPhotoStore.inspectRetainedCopies(directory) }
                                        .getOrDefault(RetainedCopiesSummary(0, 0L))
                                }
                                summary = refreshed
                                feedback = StorageCleanupFeedback.Cleared(cleared.fileCount, cleared.totalBytes)
                            } catch (_: IOException) {
                                val refreshed = withContext(Dispatchers.IO) {
                                    runCatching { SystemPhotoStore.inspectRetainedCopies(directory) }.getOrNull()
                                }
                                if (refreshed != null) summary = refreshed
                                feedback = StorageCleanupFeedback.Failed
                            } finally {
                                clearing = false
                                confirmTarget = null
                            }
                        }
                    },
                    enabled = !clearing,
                    modifier = Modifier.testTag("settings-clear-system-photos-confirm"),
                ) {
                    Text(stringResource(R.string.storage_clear_confirm_action))
                }
            },
            dismissButton = {
                TextButton(
                    onClick = { confirmTarget = null },
                    enabled = !clearing,
                    modifier = Modifier.testTag("settings-clear-system-photos-cancel"),
                ) {
                    Text(stringResource(R.string.cancel))
                }
            },
        )
    }
}

@Composable
private fun CameraOriginalsStorageSection(
    enabled: Boolean,
    inspect: suspend () -> CameraOriginalsSummary?,
    pending: suspend () -> CameraOriginalsSummary?,
    prune: suspend () -> CameraOriginalsSummary?,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var summary by remember { mutableStateOf<CameraOriginalsSummary?>(null) }
    var loading by remember { mutableStateOf(true) }
    var clearing by remember { mutableStateOf(false) }
    var confirmTarget by remember { mutableStateOf<CameraOriginalsSummary?>(null) }
    var feedback by remember { mutableStateOf<StorageCleanupFeedback?>(null) }
    LaunchedEffect(Unit) {
        loading = true
        summary = inspect()
        if (summary == null) feedback = StorageCleanupFeedback.Failed
        loading = false
    }
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        summary?.let { current ->
            Text(
                stringResource(
                    R.string.storage_camera_originals_summary,
                    current.fileCount,
                    Formatter.formatShortFileSize(context, current.totalBytes),
                ),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.testTag("settings-camera-originals-summary"),
            )
        }
        OutlinedButton(
            onClick = {
                scope.launch {
                    loading = true
                    feedback = null
                    val latest = inspect()
                    val target = pending()
                    summary = latest
                    confirmTarget = if (latest == null || target == null) null else target
                    if (latest == null || target == null) feedback = StorageCleanupFeedback.Failed
                    loading = false
                }
            },
            enabled = enabled && !loading && !clearing,
            modifier = Modifier.testTag("settings-clear-camera-originals"),
        ) {
            Text(stringResource(R.string.storage_clear_camera_originals))
        }
        when (val currentFeedback = feedback) {
            is StorageCleanupFeedback.Cleared -> Text(
                stringResource(
                    R.string.storage_clear_camera_originals_done,
                    currentFeedback.fileCount,
                    Formatter.formatShortFileSize(context, currentFeedback.totalBytes),
                ),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.testTag("settings-camera-originals-feedback"),
            )
            StorageCleanupFeedback.Failed -> Text(
                stringResource(R.string.storage_clear_camera_originals_failed),
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.error,
                modifier = Modifier.testTag("settings-camera-originals-feedback"),
            )
            null -> Unit
        }
    }
    confirmTarget?.let { target ->
        AlertDialog(
            onDismissRequest = { if (!clearing) confirmTarget = null },
            title = { Text(stringResource(R.string.storage_clear_camera_originals)) },
            text = {
                Text(
                    stringResource(
                        R.string.storage_clear_camera_originals_confirm,
                        target.fileCount,
                        Formatter.formatShortFileSize(context, target.totalBytes),
                    )
                )
            },
            confirmButton = {
                TextButton(
                    onClick = {
                        scope.launch {
                            clearing = true
                            val cleared = prune()
                            val refreshed = inspect()
                            if (refreshed != null) summary = refreshed
                            feedback = if (cleared == null) StorageCleanupFeedback.Failed
                            else StorageCleanupFeedback.Cleared(cleared.fileCount, cleared.totalBytes)
                            clearing = false
                            confirmTarget = null
                        }
                    },
                    enabled = !clearing,
                    modifier = Modifier.testTag("settings-clear-camera-originals-confirm"),
                ) {
                    Text(stringResource(R.string.storage_clear_confirm_action))
                }
            },
            dismissButton = {
                TextButton(
                    onClick = { confirmTarget = null },
                    enabled = !clearing,
                    modifier = Modifier.testTag("settings-clear-camera-originals-cancel"),
                ) {
                    Text(stringResource(R.string.cancel))
                }
            },
        )
    }
}
