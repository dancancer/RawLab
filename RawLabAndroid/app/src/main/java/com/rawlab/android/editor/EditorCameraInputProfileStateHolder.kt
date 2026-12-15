package com.rawlab.android.editor

import android.app.Application
import android.net.Uri
import com.rawlab.android.R
import com.rawlab.android.engine.CameraInputProfileErrorCode
import com.rawlab.android.engine.CameraInputProfileNativeException
import com.rawlab.android.engine.CameraInputProfileStore
import com.rawlab.android.engine.CameraInputProfileStoreError
import com.rawlab.android.engine.DngEmbeddedProfileEntry
import com.rawlab.android.engine.StoredCameraInputProfileRecord
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.CameraInputProfileSource
import com.rawlab.android.settings.EditSettings
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

internal class EditorCameraInputProfileStateHolder(
    private val appContext: Application,
    private val session: EditorDocumentSession,
) {
    private val mutable get() = session.mutable
    private val scope get() = session.scope
    private val ioDispatcher get() = session.dependencies.ioDispatcher
    private val strings get() = session.strings
    private val storage get() = session.storage
    private val gateway get() = session.dependencies.cameraInputProfileGateway

    private var statusEpoch = 0L
    private var optionsEpoch = 0L
    private var catalogSourceRevision: Long? = null
    private var pendingImport: Pair<Long, Long>? = null
    private var statusJob: Job? = null
    private var optionsJob: Job? = null
    private var selectJob: Job? = null

    fun onPhotoSwitch() {
        statusEpoch += 1L
        optionsEpoch += 1L
        catalogSourceRevision = null
        pendingImport = null
        statusJob?.cancel()
        statusJob = null
        optionsJob?.cancel()
        optionsJob = null
        selectJob?.cancel()
        selectJob = null
        mutable.value = mutable.value.copy(
            dngEmbeddedProfiles = emptyList(),
            importedInputProfiles = emptyList(),
            inputProfileMissing = false,
            inputProfileError = null,
            importingInputProfile = false,
        )
    }

    fun refreshStatus(edits: EditSettings = mutable.value.edits) {
        val current = mutable.value
        val photo = current.photo
        val profile = edits.inputProfile
        if (photo == null ||
            profile == null ||
            profile.source != CameraInputProfileSource.DCP_FILE ||
            !EditorAdjustmentRules.showsCameraInputProfileControls(
                input = photo.inputKind,
                isX3f = photo.isX3f,
                edits = edits,
            )
        ) {
            statusEpoch += 1L
            statusJob?.cancel()
            statusJob = null
            if (current.inputProfileMissing || current.inputProfileError != null) {
                mutable.value = current.copy(inputProfileMissing = false, inputProfileError = null)
            }
            return
        }
        val expectedSource = session.sourceRevision
        val expectedIdentity = photo.identity
        val epoch = ++statusEpoch
        statusJob?.cancel()
        statusJob = scope.launch {
            val resolved = withContext(ioDispatcher) {
                CameraInputProfileStore.resolveFileIfValid(profile, storage.cameraInputProfileDirectory)
            }
            if (session.disposed ||
                expectedSource != session.sourceRevision ||
                epoch != statusEpoch ||
                mutable.value.photo?.identity != expectedIdentity
            ) return@launch
            mutable.value = mutable.value.copy(inputProfileMissing = resolved == null)
        }
    }

    fun refreshOptions(force: Boolean = false) {
        val current = mutable.value
        val photo = current.photo ?: return
        if (!force && catalogSourceRevision == session.sourceRevision) return
        val expectedSource = session.sourceRevision
        val expectedIdentity = photo.identity
        val epoch = ++optionsEpoch
        optionsJob?.cancel()
        optionsJob = scope.launch {
            val dngEntries = withContext(ioDispatcher) {
                if (photo.inputKind == PhotoInputKind.RAW && !photo.isX3f) {
                    runCatching { gateway.listDngEmbeddedProfiles(photo.file.absolutePath) }
                        .getOrDefault(emptyList())
                } else {
                    emptyList()
                }
            }
            val importedEntries = withContext(ioDispatcher) {
                runCatching { CameraInputProfileStore.listImportedProfiles(directory = storage.cameraInputProfileDirectory) }
                    .getOrDefault(emptyList())
            }
            if (session.disposed ||
                expectedSource != session.sourceRevision ||
                epoch != optionsEpoch ||
                mutable.value.photo?.identity != expectedIdentity
            ) return@launch
            catalogSourceRevision = expectedSource
            mutable.value = mutable.value.copy(
                dngEmbeddedProfiles = dngEntries,
                importedInputProfiles = importedEntries,
            )
            refreshStatus(mutable.value.edits)
        }
    }

    fun selectEmbeddedMatrix() {
        val current = mutable.value
        if (!canEdit(current)) return
        selectJob?.cancel()
        selectJob = null
        mutable.value = current.copy(inputProfileMissing = false, inputProfileError = null)
        if (current.edits.inputProfile != null) {
            session.actions.edit(current.edits.copy(inputProfile = null), false, false)
        }
    }

    fun selectDngEmbedded(entry: DngEmbeddedProfileEntry) {
        val current = mutable.value
        if (!canEdit(current)) return
        selectJob?.cancel()
        selectJob = null
        val existing = current.edits.inputProfile
        val next = CameraInputProfileSettings(
            source = CameraInputProfileSource.DNG_EMBEDDED,
            dngProfileIndex = entry.dngProfileIndex,
            profileName = entry.displayName,
            uniqueCameraModel = entry.uniqueCameraModel.trim().takeIf { it.isNotEmpty() },
            hueSatMap = existing?.hueSatMap ?: true,
            lookTable = existing?.lookTable ?: true,
            toneCurve = existing?.toneCurve ?: false,
        )
        mutable.value = current.copy(inputProfileMissing = false, inputProfileError = null)
        if (current.edits.inputProfile != next) {
            session.actions.edit(current.edits.copy(inputProfile = next), false, false)
        }
    }

    fun selectImportedProfile(record: StoredCameraInputProfileRecord) {
        val current = mutable.value
        val photo = current.photo ?: return
        if (!canEdit(current)) return
        val existing = current.edits.inputProfile
        val candidate = CameraInputProfileSettings(
            source = CameraInputProfileSource.DCP_FILE,
            sha256 = record.sha256,
            profileName = record.displayName,
            uniqueCameraModel = record.uniqueCameraModel.trim().takeIf { it.isNotEmpty() },
            hueSatMap = existing?.hueSatMap ?: true,
            lookTable = existing?.lookTable ?: true,
            toneCurve = existing?.toneCurve ?: false,
        )
        val expectedSource = session.sourceRevision
        val expectedEdit = session.editRevision
        val epoch = ++statusEpoch
        mutable.value = current.copy(inputProfileError = null)
        selectJob?.cancel()
        selectJob = scope.launch {
            val outcome = runCatching {
                withContext(ioDispatcher) {
                    val file = CameraInputProfileStore.verifiedFile(candidate, storage.cameraInputProfileDirectory)
                    val info = gateway.probe(file.absolutePath, photo.file.absolutePath)
                    if (info.errorCode != CameraInputProfileErrorCode.OK.code) {
                        throw CameraInputProfileStoreError.Incompatible(info.parsedErrorCode)
                    }
                    if (!info.matchesRaw) {
                        val rawErr = if (info.rawErrorCode != CameraInputProfileErrorCode.OK.code) {
                            info.parsedRawErrorCode
                        } else {
                            CameraInputProfileErrorCode.CAMERA_MODEL_MISMATCH
                        }
                        throw CameraInputProfileStoreError.Incompatible(rawErr)
                    }
                    candidate
                }
            }
            if (session.disposed ||
                expectedSource != session.sourceRevision ||
                expectedEdit != session.editRevision ||
                epoch != statusEpoch
            ) return@launch
            val latest = mutable.value
            if (!canEdit(latest)) return@launch
            outcome.onSuccess { verified ->
                mutable.value = latest.copy(inputProfileMissing = false, inputProfileError = null)
                if (latest.edits.inputProfile == verified) {
                    session.actions.renderCommittedForNavigation()
                } else {
                    session.actions.edit(latest.edits.copy(inputProfile = verified), false, false)
                }
            }.onFailure { error ->
                mutable.value = latest.copy(inputProfileError = formatError(error))
            }
        }
    }

    fun setHueSatMap(enabled: Boolean) {
        updateActiveProfile { it.copy(hueSatMap = enabled) }
    }

    fun setLookTable(enabled: Boolean) {
        updateActiveProfile { it.copy(lookTable = enabled) }
    }

    fun setToneCurve(enabled: Boolean) {
        updateActiveProfile { it.copy(toneCurve = enabled) }
    }

    fun beginImport(): Boolean {
        val current = mutable.value
        if (!canEdit(current) || current.importingInputProfile || pendingImport != null) return false
        pendingImport = session.sourceRevision to session.editRevision
        return true
    }

    fun finishImport(uri: Uri?) {
        val expected = pendingImport
        pendingImport = null
        if (uri == null || expected == null) return
        val current = mutable.value
        val photo = current.photo ?: return
        if (expected != (session.sourceRevision to session.editRevision) || !canEdit(current)) return
        val existing = current.edits.inputProfile
        mutable.value = current.copy(importingInputProfile = true, inputProfileError = null)
        scope.launch {
            try {
                val outcome = runCatching {
                    withContext(ioDispatcher) {
                        val installed = CameraInputProfileStore.importFromUri(
                            resolver = appContext.contentResolver,
                            uri = uri,
                            rawFile = photo.file,
                            directory = storage.cameraInputProfileDirectory,
                            gateway = gateway,
                        )
                        val refreshedList = runCatching {
                            CameraInputProfileStore.listImportedProfiles(directory = storage.cameraInputProfileDirectory)
                        }.getOrDefault(emptyList())
                        installed to refreshedList
                    }
                }
                if (session.disposed) return@launch
                if (expected != (session.sourceRevision to session.editRevision)) {
                    mutable.value = mutable.value.copy(importingInputProfile = false)
                    return@launch
                }
                val latest = mutable.value
                if (!canEdit(latest, ignoreImporting = true)) {
                    mutable.value = latest.copy(importingInputProfile = false)
                    return@launch
                }
                outcome.onSuccess { (installed, refreshedList) ->
                    val next = installed.settings.copy(
                        hueSatMap = existing?.hueSatMap ?: true,
                        lookTable = existing?.lookTable ?: true,
                        toneCurve = existing?.toneCurve ?: false,
                    )
                    mutable.value = latest.copy(
                        importedInputProfiles = refreshedList,
                        inputProfileMissing = false,
                        inputProfileError = null,
                        importingInputProfile = false,
                    )
                    if (latest.edits.inputProfile == next) {
                        session.actions.renderCommittedForNavigation()
                    } else {
                        session.actions.edit(latest.edits.copy(inputProfile = next), false, false)
                    }
                }.onFailure { error ->
                    mutable.value = latest.copy(
                        inputProfileError = formatError(error),
                        importingInputProfile = false,
                    )
                }
            } catch (_: Throwable) {
                if (!session.disposed) {
                    mutable.value = mutable.value.copy(importingInputProfile = false)
                }
            }
        }
    }

    private fun updateActiveProfile(transform: (CameraInputProfileSettings) -> CameraInputProfileSettings) {
        val current = mutable.value
        if (!canEdit(current)) return
        val active = current.edits.inputProfile ?: return
        val next = transform(active)
        if (next != active) {
            mutable.value = current.copy(inputProfileError = null)
            session.actions.edit(current.edits.copy(inputProfile = next), false, false)
        }
    }

    private fun canEdit(state: EditorState, ignoreImporting: Boolean = false): Boolean {
        val photo = state.photo ?: return false
        return state.controlsEnabled &&
            state.draft == null &&
            !state.matchingProcessing &&
            (ignoreImporting || !state.importingInputProfile) &&
            EditorAdjustmentRules.canEditCameraInputProfile(
                input = photo.inputKind,
                isX3f = photo.isX3f,
                edits = state.edits,
                locked = false,
            )
    }

    private fun formatError(error: Throwable): String = when (error) {
        is CameraInputProfileStoreError -> strings.text(error.stringResId)
        is CameraInputProfileNativeException -> strings.text(CameraInputProfileErrorCode.fromCode(error.errorCode).stringResId)
        else -> strings.text(R.string.camera_input_profile_error_validation_failed)
    }
}
