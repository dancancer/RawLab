package com.rawlab.android.editor.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.outlined.Close
import androidx.compose.material.icons.outlined.Delete
import androidx.compose.material.icons.outlined.Edit
import androidx.compose.material.icons.outlined.Warning
import com.rawlab.android.ui.AppIcons
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.AssistChip
import androidx.compose.material3.Button
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.OutlinedCard
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.rawlab.android.R
import com.rawlab.android.editor.SnapshotLibraryUiState
import com.rawlab.android.settings.EditSnapshot
import com.rawlab.android.settings.EditSnapshotRendition
import com.rawlab.android.settings.QuarantinedSnapshot
import java.text.DateFormat
import java.util.Date

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun SnapshotSheet(
    state: SnapshotLibraryUiState,
    controlsEnabled: Boolean,
    onDismiss: () -> Unit,
    onCreateSnapshot: (String) -> Unit,
    onApplySnapshot: (EditSnapshot) -> Unit,
    onCompareSnapshotInReference: (EditSnapshot) -> Unit,
    onRenameSnapshot: (EditSnapshot, String) -> Unit,
    onDeleteSnapshot: (String) -> Unit,
) {
    var draftName by rememberSaveable(state.photoKey, state.rendition) { mutableStateOf("") }
    var renamingTarget by rememberSaveable { mutableStateOf<String?>(null) }
    var renameText by rememberSaveable { mutableStateOf("") }
    val renameSnapshotObj = renamingTarget?.let { id -> state.snapshots.firstOrNull { it.snapshotId == id } }

    renameSnapshotObj?.let { target ->
        AlertDialog(
            onDismissRequest = { renamingTarget = null },
            title = { Text(stringResource(R.string.preset_rename_action)) },
            text = {
                OutlinedTextField(
                    value = renameText,
                    onValueChange = { renameText = it },
                    singleLine = true,
                    placeholder = { Text(stringResource(R.string.snapshot_name_placeholder)) },
                    modifier = Modifier.fillMaxWidth().testTag("snapshot-rename-input"),
                )
            },
            confirmButton = {
                TextButton(
                    enabled = !state.busy && EditSnapshot.normalizedName(renameText).isNotEmpty(),
                    onClick = {
                        val desired = renameText
                        renamingTarget = null
                        onRenameSnapshot(target, desired)
                    },
                    modifier = Modifier.testTag("snapshot-rename-confirm"),
                ) {
                    Text(stringResource(R.string.confirm))
                }
            },
            dismissButton = {
                TextButton(onClick = { renamingTarget = null }) {
                    Text(stringResource(R.string.cancel))
                }
            },
        )
    }

    ModalBottomSheet(onDismissRequest = onDismiss) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 20.dp, vertical = 8.dp)
                .testTag("snapshot-sheet"),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Text(
                    text = stringResource(R.string.edit_snapshots_title),
                    style = MaterialTheme.typography.titleLarge,
                    modifier = Modifier.weight(1f),
                )
                AssistChip(
                    onClick = {},
                    enabled = false,
                    label = {
                        Text(if (state.rendition == EditSnapshotRendition.HDR) "HDR" else "SDR")
                    },
                )
                IconButton(onClick = onDismiss) {
                    Icon(Icons.Outlined.Close, stringResource(R.string.message_close))
                }
            }

            if (state.loading || state.busy) {
                LinearProgressIndicator(Modifier.fillMaxWidth())
            }

            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                OutlinedTextField(
                    value = draftName,
                    onValueChange = { draftName = it },
                    singleLine = true,
                    enabled = controlsEnabled && !state.busy,
                    placeholder = { Text(stringResource(R.string.snapshot_name_placeholder)) },
                    modifier = Modifier.weight(1f).testTag("snapshot-name-input"),
                )
                Button(
                    onClick = {
                        val toSave = draftName
                        draftName = ""
                        onCreateSnapshot(toSave)
                    },
                    enabled = controlsEnabled && !state.busy && EditSnapshot.normalizedName(draftName).isNotEmpty(),
                    modifier = Modifier.testTag("snapshot-save-button"),
                ) {
                    Text(stringResource(R.string.snapshot_save))
                }
            }

            state.errorMessage?.let { err ->
                Text(
                    text = err,
                    color = MaterialTheme.colorScheme.error,
                    style = MaterialTheme.typography.bodySmall,
                    modifier = Modifier.testTag("snapshot-error-message"),
                )
            }
            state.statusMessage?.let { status ->
                Text(
                    text = status,
                    color = MaterialTheme.colorScheme.primary,
                    style = MaterialTheme.typography.bodySmall,
                    modifier = Modifier.testTag("snapshot-status-message"),
                )
            }

            if (state.quarantined.isNotEmpty()) {
                QuarantinedSnapshotsCard(
                    quarantined = state.quarantined,
                    busy = state.busy,
                    onDeleteQuarantined = onDeleteSnapshot,
                )
            }

            if (!state.loading && state.snapshots.isEmpty()) {
                Surface(
                    color = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.45f),
                    shape = MaterialTheme.shapes.medium,
                    modifier = Modifier.fillMaxWidth().testTag("snapshot-empty-state"),
                ) {
                    Column(
                        modifier = Modifier.padding(16.dp),
                        verticalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        Text(
                            text = stringResource(R.string.snapshots_empty_title),
                            style = MaterialTheme.typography.titleMedium,
                        )
                        Text(
                            text = stringResource(R.string.snapshots_empty_hint),
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
            } else {
                LazyColumn(
                    modifier = Modifier.fillMaxWidth().weight(1f, fill = false),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    items(state.snapshots, key = { it.snapshotId }) { snapshot ->
                        val isActive = state.activeSnapshotId == snapshot.snapshotId
                        OutlinedCard(
                            modifier = Modifier
                                .fillMaxWidth()
                                .testTag("snapshot-row-${snapshot.snapshotId}"),
                        ) {
                            Column(
                                modifier = Modifier.padding(12.dp),
                                verticalArrangement = Arrangement.spacedBy(8.dp),
                            ) {
                                Row(
                                    verticalAlignment = Alignment.CenterVertically,
                                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                                ) {
                                    Column(Modifier.weight(1f)) {
                                        Text(
                                            text = snapshot.name,
                                            style = MaterialTheme.typography.titleMedium,
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis,
                                        )
                                        Text(
                                            text = DateFormat.getDateTimeInstance(
                                                DateFormat.SHORT,
                                                DateFormat.SHORT,
                                            ).format(Date(snapshot.updatedAt)),
                                            style = MaterialTheme.typography.labelSmall,
                                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                                        )
                                    }
                                    if (isActive) {
                                        AssistChip(
                                            onClick = {},
                                            enabled = false,
                                            label = { Text(stringResource(R.string.active_short)) },
                                        )
                                    }
                                }
                                Row(
                                    modifier = Modifier.fillMaxWidth(),
                                    horizontalArrangement = Arrangement.spacedBy(4.dp),
                                    verticalAlignment = Alignment.CenterVertically,
                                ) {
                                    Button(
                                        onClick = { onApplySnapshot(snapshot) },
                                        enabled = controlsEnabled && !state.busy,
                                        modifier = Modifier.testTag("snapshot-apply-${snapshot.snapshotId}"),
                                    ) {
                                        Text(stringResource(R.string.adjustment_apply))
                                    }
                                    TextButton(
                                        onClick = {
                                            onCompareSnapshotInReference(snapshot)
                                            onDismiss()
                                        },
                                        enabled = !state.busy,
                                        modifier = Modifier.testTag("snapshot-compare-${snapshot.snapshotId}"),
                                    ) {
                                        Icon(
                                            AppIcons.Outlined.Compare,
                                            contentDescription = null,
                                            modifier = Modifier.padding(end = 4.dp),
                                        )
                                        Text(
                                            text = stringResource(R.string.reference_short),
                                            maxLines = 1,
                                            overflow = TextOverflow.Ellipsis,
                                        )
                                    }
                                    Spacer(Modifier.weight(1f))
                                    IconButton(
                                        onClick = {
                                            renameText = snapshot.name
                                            renamingTarget = snapshot.snapshotId
                                        },
                                        enabled = !state.busy,
                                        modifier = Modifier.testTag("snapshot-rename-${snapshot.snapshotId}"),
                                    ) {
                                        Icon(Icons.Outlined.Edit, stringResource(R.string.preset_rename_action))
                                    }
                                    IconButton(
                                        onClick = { onDeleteSnapshot(snapshot.snapshotId) },
                                        enabled = !state.busy,
                                        modifier = Modifier.testTag("snapshot-delete-${snapshot.snapshotId}"),
                                    ) {
                                        Icon(Icons.Outlined.Delete, stringResource(R.string.preset_delete))
                                    }
                                }
                            }
                        }
                    }
                }
            }
            Spacer(Modifier.height(12.dp))
        }
    }
}

@Composable
private fun QuarantinedSnapshotsCard(
    quarantined: List<QuarantinedSnapshot>,
    busy: Boolean,
    onDeleteQuarantined: (String) -> Unit,
) {
    Surface(
        color = MaterialTheme.colorScheme.errorContainer.copy(alpha = 0.55f),
        contentColor = MaterialTheme.colorScheme.onErrorContainer,
        shape = MaterialTheme.shapes.medium,
        modifier = Modifier.fillMaxWidth().testTag("snapshot-quarantined-banner"),
    ) {
        Column(
            modifier = Modifier.padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                Icon(Icons.Outlined.Warning, null)
                Text(
                    text = stringResource(R.string.snapshots_quarantined_count, quarantined.size.toString()),
                    style = MaterialTheme.typography.titleSmall,
                )
            }
            Text(
                text = stringResource(R.string.snapshot_quarantined_unusable),
                style = MaterialTheme.typography.bodySmall,
            )
            HorizontalDivider()
            for (item in quarantined) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    Column(Modifier.weight(1f)) {
                        Text(
                            text = item.name ?: item.snapshotId.ifEmpty { stringResource(R.string.snapshot_damaged_title) },
                            style = MaterialTheme.typography.labelLarge,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        Text(
                            text = item.reason,
                            style = MaterialTheme.typography.labelSmall,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    TextButton(
                        onClick = { onDeleteQuarantined(item.snapshotId) },
                        enabled = !busy && item.snapshotId.isNotEmpty(),
                        modifier = Modifier.testTag("snapshot-quarantined-delete-${item.snapshotId}"),
                    ) {
                        Text(stringResource(R.string.preset_delete))
                    }
                }
            }
        }
    }
}
