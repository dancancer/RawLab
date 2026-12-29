package com.rawlab.android.editor

import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentStatus
import com.rawlab.android.editor.render.Work
import com.rawlab.android.settings.EditSnapshot
import com.rawlab.android.settings.EditSnapshotException
import com.rawlab.android.settings.EditSnapshotFailure
import com.rawlab.android.settings.EditSnapshotRendition
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.QuarantinedSnapshot
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

data class SnapshotLibraryUiState(
    val photoKey: String? = null,
    val rendition: EditSnapshotRendition = EditSnapshotRendition.SDR,
    val snapshots: List<EditSnapshot> = emptyList(),
    val quarantined: List<QuarantinedSnapshot> = emptyList(),
    val notifySequence: Long = 0L,
    val loading: Boolean = false,
    val busy: Boolean = false,
    val errorMessage: String? = null,
    val statusMessage: String? = null,
    val activeSnapshotId: String? = null,
    val activeSnapshotName: String? = null,
)

internal class EditorSnapshotStateHolder(
    private val session: EditorDocumentSession,
    private val onSnapshotDeleted: (String) -> Unit = {},
) {
    private val mutable get() = session.mutable
    private val editStore get() = session.editStore
    private val scope get() = session.scope
    private val ioDispatcher get() = session.dependencies.ioDispatcher
    private val strings get() = session.strings

    private val _state = MutableStateFlow(SnapshotLibraryUiState())
    val state: StateFlow<SnapshotLibraryUiState> = _state.asStateFlow()

    private var loadJob: Job? = null
    private var mutationEpoch = 0L
    @Volatile private var applyingSnapshot = false

    fun onPhotoChanged() {
        loadJob?.cancel()
        loadJob = null
        mutationEpoch += 1L
        val current = mutable.value
        val photo = current.photo
        if (photo == null) {
            _state.value = SnapshotLibraryUiState()
        } else {
            val rendition = EditSnapshotRendition.forEdits(current.visibleEdits)
            _state.value = SnapshotLibraryUiState(
                photoKey = photo.identity.value,
                rendition = rendition,
            )
            reload()
        }
    }

    fun onHdrModeChanged() {
        val current = mutable.value
        val photo = current.photo ?: return
        val rendition = EditSnapshotRendition.forEdits(current.visibleEdits)
        if (_state.value.photoKey != photo.identity.value || _state.value.rendition != rendition) {
            _state.value = _state.value.copy(
                photoKey = photo.identity.value,
                rendition = rendition,
                activeSnapshotId = null,
                activeSnapshotName = null,
                errorMessage = null,
                statusMessage = null,
            )
            reload()
        }
    }

    fun onManualEdit() {
        if (applyingSnapshot) return
        if (_state.value.activeSnapshotId != null || _state.value.statusMessage != null) {
            _state.value = _state.value.copy(activeSnapshotId = null, activeSnapshotName = null)
        }
    }

    fun clearNotices() {
        if (_state.value.errorMessage != null || _state.value.statusMessage != null) {
            _state.value = _state.value.copy(errorMessage = null, statusMessage = null)
        }
    }

    fun reload() {
        val current = mutable.value
        val photo = current.photo ?: run {
            _state.value = SnapshotLibraryUiState()
            return
        }
        val rendition = EditSnapshotRendition.forEdits(current.visibleEdits)
        val expectedSource = session.sourceRevision
        loadJob?.cancel()
        _state.value = _state.value.copy(
            photoKey = photo.identity.value,
            rendition = rendition,
            loading = true,
            errorMessage = null,
        )
        loadJob = scope.launch {
            val outcome = runCatching {
                withContext(ioDispatcher) {
                    editStore.listSnapshots(photo.identity, rendition)
                }
            }
            if (session.disposed || session.sourceRevision != expectedSource) return@launch
            val latest = mutable.value
            if (latest.photo?.identity != photo.identity ||
                EditSnapshotRendition.forEdits(latest.visibleEdits) != rendition
            ) {
                return@launch
            }
            outcome.fold(
                onSuccess = { listed ->
                    _state.value = _state.value.copy(
                        photoKey = listed.photoKey,
                        rendition = rendition,
                        snapshots = listed.snapshots,
                        quarantined = listed.quarantined,
                        notifySequence = listed.notifySequence,
                        loading = false,
                        errorMessage = null,
                    )
                },
                onFailure = { error ->
                    if (error is CancellationException) throw error
                    _state.value = _state.value.copy(
                        loading = false,
                        errorMessage = formatSnapshotError(error),
                    )
                },
            )
        }
    }

    fun createSnapshot(name: String, completed: (Boolean) -> Unit = {}) {
        val current = mutable.value
        val photo = current.photo
        if (photo == null || !current.controlsEnabled) {
            completed(false)
            return
        }
        val normalized = EditSnapshot.normalizedName(name)
        if (normalized.isEmpty()) {
            _state.value = _state.value.copy(errorMessage = strings.text(R.string.snapshot_enter_name_prompt))
            completed(false)
            return
        }
        val rendition = EditSnapshotRendition.forEdits(current.visibleEdits)
        val editsToSave = current.visibleEdits
        val expectedSource = session.sourceRevision
        val epoch = ++mutationEpoch
        _state.value = _state.value.copy(busy = true, errorMessage = null, statusMessage = null)
        scope.launch {
            val outcome = runCatching {
                withContext(ioDispatcher) {
                    val created = editStore.createSnapshot(photo.identity, rendition, normalized, editsToSave)
                    val listed = editStore.listSnapshots(photo.identity, rendition)
                    created to listed
                }
            }
            if (session.disposed || session.sourceRevision != expectedSource || mutationEpoch != epoch) {
                completed(false)
                return@launch
            }
            outcome.fold(
                onSuccess = { (created, listed) ->
                    _state.value = _state.value.copy(
                        photoKey = listed.photoKey,
                        rendition = rendition,
                        snapshots = listed.snapshots,
                        quarantined = listed.quarantined,
                        notifySequence = listed.notifySequence,
                        loading = false,
                        busy = false,
                        errorMessage = null,
                        statusMessage = strings.text(R.string.snapshot_saved_status),
                        activeSnapshotId = created.snapshotId,
                        activeSnapshotName = created.name,
                    )
                    completed(true)
                },
                onFailure = { error ->
                    if (error is CancellationException) throw error
                    _state.value = _state.value.copy(
                        busy = false,
                        errorMessage = formatSnapshotError(error),
                    )
                    completed(false)
                },
            )
        }
    }

    fun renameSnapshot(snapshot: EditSnapshot, newName: String, completed: (Boolean) -> Unit = {}) {
        val current = mutable.value
        val photo = current.photo ?: return completed(false)
        val normalized = EditSnapshot.normalizedName(newName)
        if (normalized.isEmpty()) {
            _state.value = _state.value.copy(errorMessage = strings.text(R.string.snapshot_enter_name_prompt))
            return completed(false)
        }
        val rendition = EditSnapshotRendition.forEdits(current.visibleEdits)
        val expectedSource = session.sourceRevision
        val epoch = ++mutationEpoch
        _state.value = _state.value.copy(busy = true, errorMessage = null, statusMessage = null)
        scope.launch {
            val outcome = runCatching {
                withContext(ioDispatcher) {
                    val renamed = editStore.renameSnapshot(snapshot.snapshotId, normalized)
                    val listed = editStore.listSnapshots(photo.identity, rendition)
                    renamed to listed
                }
            }
            if (session.disposed || session.sourceRevision != expectedSource || mutationEpoch != epoch) {
                completed(false)
                return@launch
            }
            outcome.fold(
                onSuccess = { (renamed, listed) ->
                    val currentActive = _state.value.activeSnapshotId == renamed.snapshotId
                    _state.value = _state.value.copy(
                        photoKey = listed.photoKey,
                        rendition = rendition,
                        snapshots = listed.snapshots,
                        quarantined = listed.quarantined,
                        notifySequence = listed.notifySequence,
                        busy = false,
                        errorMessage = null,
                        activeSnapshotName = if (currentActive) renamed.name else _state.value.activeSnapshotName,
                    )
                    completed(true)
                },
                onFailure = { error ->
                    if (error is CancellationException) throw error
                    _state.value = _state.value.copy(busy = false, errorMessage = formatSnapshotError(error))
                    refreshListQuietly(photo.identity, rendition, expectedSource)
                    completed(false)
                },
            )
        }
    }

    fun deleteSnapshot(snapshotId: String, completed: (Boolean) -> Unit = {}) {
        val current = mutable.value
        val photo = current.photo ?: return completed(false)
        val rendition = EditSnapshotRendition.forEdits(current.visibleEdits)
        val expectedSource = session.sourceRevision
        val epoch = ++mutationEpoch
        _state.value = _state.value.copy(busy = true, errorMessage = null, statusMessage = null)
        scope.launch {
            val outcome = runCatching {
                withContext(ioDispatcher) {
                    val deleted = editStore.deleteSnapshot(snapshotId)
                    val listed = editStore.listSnapshots(photo.identity, rendition)
                    deleted to listed
                }
            }
            if (session.disposed || session.sourceRevision != expectedSource || mutationEpoch != epoch) {
                completed(false)
                return@launch
            }
            outcome.fold(
                onSuccess = { (deleted, listed) ->
                    val wasActive = _state.value.activeSnapshotId == snapshotId
                    _state.value = _state.value.copy(
                        photoKey = listed.photoKey,
                        rendition = rendition,
                        snapshots = listed.snapshots,
                        quarantined = listed.quarantined,
                        notifySequence = listed.notifySequence,
                        busy = false,
                        errorMessage = if (deleted) null else strings.text(R.string.snapshot_not_found),
                        activeSnapshotId = if (wasActive) null else _state.value.activeSnapshotId,
                        activeSnapshotName = if (wasActive) null else _state.value.activeSnapshotName,
                    )
                    onSnapshotDeleted(snapshotId)
                    completed(deleted)
                },
                onFailure = { error ->
                    if (error is CancellationException) throw error
                    _state.value = _state.value.copy(busy = false, errorMessage = formatSnapshotError(error))
                    completed(false)
                },
            )
        }
    }

    fun applySnapshot(snapshot: EditSnapshot, completed: (Boolean) -> Unit = {}) {
        val current = mutable.value
        val photo = current.photo
        if (photo == null || !current.controlsEnabled || current.draft != null) {
            completed(false)
            return
        }
        val activeRendition = EditSnapshotRendition.forEdits(current.edits)
        if (activeRendition != snapshot.rendition) {
            _state.value = _state.value.copy(errorMessage = strings.text(R.string.snapshot_rendition_mismatch))
            completed(false)
            return
        }
        val expectedSource = session.sourceRevision
        val epoch = ++mutationEpoch
        _state.value = _state.value.copy(busy = true, errorMessage = null, statusMessage = null)
        scope.launch {
            val fetchOutcome = runCatching {
                withContext(ioDispatcher) {
                    editStore.getSnapshot(snapshot.snapshotId)
                }
            }
            if (session.disposed || session.sourceRevision != expectedSource || mutationEpoch != epoch) {
                completed(false)
                return@launch
            }
            val fresh = fetchOutcome.getOrElse { error ->
                if (error is CancellationException) throw error
                _state.value = _state.value.copy(busy = false, errorMessage = formatSnapshotError(error))
                refreshListQuietly(photo.identity, activeRendition, expectedSource)
                completed(false)
                return@launch
            }
            if (fresh == null) {
                _state.value = _state.value.copy(busy = false, errorMessage = strings.text(R.string.snapshot_not_found))
                refreshListQuietly(photo.identity, activeRendition, expectedSource)
                completed(false)
                return@launch
            }
            if (fresh.rendition != activeRendition) {
                _state.value = _state.value.copy(busy = false, errorMessage = strings.text(R.string.snapshot_rendition_mismatch))
                completed(false)
                return@launch
            }
            session.commitAdjustments({ session.adjustmentHistory.applySnapshot(photo, fresh) }, false) { commitResult ->
                if (session.disposed || session.sourceRevision != expectedSource || mutationEpoch != epoch) {
                    completed(false)
                    return@commitAdjustments
                }
                val applied = commitResult.getOrNull()
                val appliedSettings = applied?.appliedState?.settings
                if (applied == null || applied.saveResult.state == EditSaveState.FAILED || appliedSettings == null) {
                    val err = commitResult.exceptionOrNull() ?: applied?.saveResult?.error
                    _state.value = _state.value.copy(
                        busy = false,
                        errorMessage = formatSnapshotError(err),
                    )
                    completed(false)
                    return@commitAdjustments
                }
                val latest = mutable.value
                if (latest.photo?.identity != photo.identity || latest.draft != null) {
                    _state.value = _state.value.copy(busy = false)
                    completed(false)
                    return@commitAdjustments
                }
                val look = latest.looks.firstOrNull { it.id == appliedSettings.film }
                val lookMissing = !appliedSettings.isHDREditing && look?.managed == true && !look.available
                applyingSnapshot = true
                try {
                    session.actions.clearDurablePreview()
                    if (appliedSettings != latest.edits) session.incrementEditRevision()
                    mutable.value = latest.copy(
                        edits = appliedSettings,
                        rendering = true,
                        exact = false,
                        lookDegraded = lookMissing,
                        error = if (lookMissing) strings.text(R.string.look_degraded_neutral_preview) else null,
                        saveState = applied.saveResult.state,
                        saveError = null,
                        message = strings.text(R.string.snapshot_applied_status),
                        hdrCameraDraft = latest.hdrCameraDraft?.retainedFor(appliedSettings.hdr?.cameraSettings),
                    )
                    session.actions.submitRender(
                        Work.Preview(
                            photo = photo,
                            edits = appliedSettings,
                            interactive = false,
                            gpuMode = session.gpuMode(),
                            edge = session.actions.requestedPreviewLongEdge(),
                            baselineCaptureSharpening = latest.baselineCaptureSharpening,
                            defaultWaveletDenoise = latest.defaultWaveletDenoise,
                        ),
                    )
                    if (applied.status == AdjustmentStatus.APPLIED) {
                        session.actions.fadeSaveNotice()
                    }
                } finally {
                    applyingSnapshot = false
                }
                _state.value = _state.value.copy(
                    busy = false,
                    errorMessage = null,
                    statusMessage = strings.text(R.string.snapshot_applied_status),
                    activeSnapshotId = fresh.snapshotId,
                    activeSnapshotName = fresh.name,
                )
                completed(true)
            }
        }
    }

    private suspend fun refreshListQuietly(
        identity: PhotoIdentity,
        rendition: EditSnapshotRendition,
        expectedSource: Long,
    ) {
        val refreshed = runCatching {
            withContext(ioDispatcher) { editStore.listSnapshots(identity, rendition) }
        }.getOrNull() ?: return
        if (session.disposed || session.sourceRevision != expectedSource) return
        _state.value = _state.value.copy(
            snapshots = refreshed.snapshots,
            quarantined = refreshed.quarantined,
            notifySequence = refreshed.notifySequence,
        )
    }

    private fun formatSnapshotError(error: Throwable?): String {
        val snapshotErr = error as? EditSnapshotException
        return when (snapshotErr?.reason) {
            EditSnapshotFailure.EMPTY_NAME -> strings.text(R.string.snapshot_enter_name_prompt)
            EditSnapshotFailure.DUPLICATE_NAME -> strings.text(R.string.snapshot_duplicate_name_error)
            EditSnapshotFailure.NOT_FOUND -> strings.text(R.string.snapshot_not_found)
            EditSnapshotFailure.CORRUPT_OR_QUARANTINED -> strings.text(R.string.snapshot_quarantined_unusable)
            EditSnapshotFailure.INVALID_PAYLOAD -> strings.text(R.string.snapshot_invalid_payload)
            EditSnapshotFailure.RENDITION_MISMATCH -> strings.text(R.string.snapshot_rendition_mismatch)
            EditSnapshotFailure.UNSUPPORTED -> strings.text(R.string.snapshot_store_unsupported)
            EditSnapshotFailure.STORE_IO, null -> strings.text(R.string.snapshot_operation_failed)
        }
    }

    fun close() {
        loadJob?.cancel()
        loadJob = null
    }
}
