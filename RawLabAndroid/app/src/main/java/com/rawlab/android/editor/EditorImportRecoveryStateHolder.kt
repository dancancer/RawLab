package com.rawlab.android.editor

import android.net.Uri
import com.rawlab.android.R
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.editor.render.discardOwnedInput
import com.rawlab.android.editor.render.isExportCancellation
import com.rawlab.android.editor.storage.EditSaveResult
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.HDRModeError
import com.rawlab.android.settings.PhotoIdentity
import java.io.File

internal class EditorImportRecoveryStateHolder(
    private val session: EditorDocumentSession,
) {
    private val mutable get() = session.mutable
    private val editStore get() = session.editStore
    private val draftStore get() = session.draftStore
    private val strings get() = session.strings

    private val pendingPhotoImport = PendingPhotoImport()
    @Volatile private var failedX3fImport: Work.Import? = null
    @Volatile private var failedUnusableImport: Pair<Work.Import, PhotoIdentity>? = null

    fun ownsFailedRecovery(file: File): Boolean =
        failedX3fImport?.retained?.file == file || failedUnusableImport?.first?.retained?.file == file

    fun ownedFiles(): Set<File> = buildSet {
        failedX3fImport?.retained?.file?.let(::add)
        failedUnusableImport?.first?.retained?.file?.let(::add)
    }

    fun completePendingImport(identity: PhotoIdentity): Boolean = pendingPhotoImport.complete(identity)

    fun handleOpenFailure(error: Throwable) {
        pendingPhotoImport.clear()
        keepShownPhoto(if (isExportCancellation(error)) null else session.openFailure(error))
    }

    fun dismissOpenFailure() {
        val current = mutable.value
        if (current.openFailure == null) {
            if (!current.lookDegraded && !current.previewOutdated) mutable.value = current.copy(error = null)
            return
        }
        clearX3fRecovery()
        mutable.value = mutable.value.copy(openFailure = null, retryLegacyX3f = false)
    }

    /** 原来的照片留着继续编辑。它的精细预览若被这次打开打断，要重画一遍，否则工具打开后一直是空的。 */
    private fun keepShownPhoto(openFailure: String?, retryLegacyX3f: Boolean = false, recoverUnusableRecord: Boolean = false) {
        mutable.value = EditorStateReducer.renderFinished(mutable.value).copy(
            openFailure = openFailure,
            retryLegacyX3f = retryLegacyX3f,
            recoverUnusableRecord = recoverUnusableRecord,
        )
        if (!mutable.value.exact) session.actions.renderCommittedForNavigation()
    }

    fun importPhoto(uri: Uri?, completed: (Boolean) -> Unit = {}) {
        if (mutable.value.committingAdjustments) return completed(false)
        if (uri == null) {
            pendingPhotoImport.clear()
            return completed(false)
        }
        if (mutable.value.operation != Operation.NONE || mutable.value.draft != null) return completed(false)
        session.actions.cancelAdjustmentInteraction()
        val current = mutable.value
        if (current.photo != null) {
            session.actions.persist(current.photo, current.edits, false) { saved ->
                if (saved.state == EditSaveState.FAILED) {
                    mutable.value = mutable.value.copy(saveState = saved.state, saveError = saved.message)
                    completed(false)
                } else {
                    startPhotoImport(uri)
                    completed(true)
                }
            }
        } else {
            startPhotoImport(uri)
            completed(true)
        }
    }

    fun clearX3fRecovery() {
        failedX3fImport?.let { if (it.ownsRetained) it.retained?.file?.delete() }
        failedX3fImport = null
        session.actions.releaseDeferredCollections()
    }

    fun clearUnusableImportRecovery() {
        failedUnusableImport?.first?.discardOwnedInput()
        failedUnusableImport = null
        session.actions.releaseDeferredCollections()
    }

    fun dismissUnusableImportRecovery() {
        clearUnusableImportRecovery()
        if (mutable.value.recoverUnusableRecord) {
            mutable.value = mutable.value.copy(recoverUnusableRecord = false)
        }
    }

    fun resetUnusableImportRecord() {
        val pending = failedUnusableImport ?: return
        if (session.disposed || mutable.value.committingAdjustments || mutable.value.operation != Operation.NONE) return
        val (retry, identity) = pending
        session.commitAdjustments({
            runCatching { draftStore.clear(identity) }
            editStore.resetToUnmodified(identity)
        }, false) { result ->
            result.fold({
                if (failedUnusableImport?.first === retry) {
                    startPhotoImport(retry.uri, retry)
                }
            }, { error ->
                clearUnusableImportRecovery()
                val saveResult = EditSaveResult(EditSaveState.FAILED, error)
                val formatted = saveResult.formatMessage(strings)
                mutable.value = session.withFailure(
                    mutable.value.copy(
                        recoverUnusableRecord = false,
                        saveState = saveResult.state,
                        saveError = formatted,
                    ),
                    error,
                    errorMessage = formatted ?: session.failure(error),
                )
            })
        }
    }

    fun retryX3fIfPresent(): Boolean {
        val pending = failedX3fImport ?: return false
        startPhotoImport(pending.uri, pending)
        return true
    }

    fun startPhotoImport(uri: Uri, retry: Work.Import? = null) {
        if (retry !== failedX3fImport) clearX3fRecovery()
        if (retry !== failedUnusableImport?.first) clearUnusableImportRecovery()
        session.actions.closeQuickPresets()
        session.incrementSourceRevision()
        session.actions.closeAdjustmentOperation()
        session.actions.resetDraftForImport()
        pendingPhotoImport.begin(PhotoIdentity(uri.toString()))
        mutable.value = mutable.value.copy(
            operation = Operation.IMPORT,
            exportStep = SingleExportStep.NONE,
            rendering = true,
            // 清掉的提示要靠重画才能恢复，打开失败时不能当作已经画好。
            exact = mutable.value.exact && !mutable.value.lookDegraded,
            lookDegraded = false,
            error = null,
            openFailure = null,
            retryLegacyX3f = false,
            recoverUnusableRecord = false,
            hdrCameraDraft = null,
            previewResizePending = false,
        )
        failedX3fImport = null
        failedUnusableImport = null
        val retained = session.actions.collectionPhoto(uri.toString())
        session.actions.submitRender(retry?.copy(gpuMode = session.gpuMode()) ?: Work.Import(uri, session.gpuMode(), retained))
    }

    fun handleX3fFailure(value: WorkResult.X3fImportFailure) {
        clearX3fRecovery()
        clearUnusableImportRecovery()
        failedX3fImport = value.retry
        pendingPhotoImport.clear()
        session.actions.onImportFailed()
        keepShownPhoto(session.openFailure(value.error), retryLegacyX3f = true)
    }

    fun handleUnusableFailure(value: WorkResult.UnusableEditImportFailure) {
        clearX3fRecovery()
        clearUnusableImportRecovery()
        failedUnusableImport = value.retry to value.identity
        pendingPhotoImport.clear()
        session.actions.onImportFailed()
        val message = if (value.error is HDRModeError.InvalidSettings)
            strings.text(R.string.hdr_unsupported)
        else EditSaveResult(EditSaveState.FAILED, value.error, reading = true).formatMessage(strings) ?: session.failure(value.error)
        keepShownPhoto(session.keptPhoto(message), recoverUnusableRecord = true)
    }

    fun handleMissingLook(value: WorkResult.MissingLook) {
        releasePreviousPhoto(value.photo)
        session.adjustmentHistory.acceptSource(value.photo, value.importedRecord)
        session.actions.collectionOpened(value.photo.identity.value)
        mutable.value = EditorStateReducer.renderFinished(mutable.value).copy(
            photo = value.photo,
            edits = value.edits,
            preview = value.pair,
            exact = value.pair != null,
            lookDegraded = true,
            saveState = EditSaveState.RESTORED,
            error = strings.text(R.string.look_degraded_neutral_preview),
            processingMigration = runCatching { editStore.processingMigration(value.photo.identity) }.getOrNull(),
            baselineCaptureSharpening = com.rawlab.android.editor.render.resolveOpenBaselineCaptureSharpening(
                value.photo, value.importedRecord?.settings, mutable.value.defaultCaptureSharpening,
            ),
            defaultWaveletDenoise = com.rawlab.android.settings.DenoiseSettings.resolveOpenBaseline(
                value.photo.inputKind, value.photo.isX3f, value.edits.isHDREditing, value.importedRecord?.settings?.denoise,
            ),
        )
        session.actions.includeIndependentRecipeLook(value.edits)
        if (value.persistOnImport) session.actions.persist(value.photo, value.edits, false) { saved ->
            mutable.value = mutable.value.copy(saveState = saved.state, saveError = saved.message)
        }
    }

    fun releasePreviousPhoto(next: ImportedPhoto) {
        val previous = mutable.value.photo ?: return
        if (previous.file != next.file && !session.actions.collectionOwns(previous.file)) previous.file.delete()
    }

    fun clearAll() {
        clearX3fRecovery()
        clearUnusableImportRecovery()
    }
}
