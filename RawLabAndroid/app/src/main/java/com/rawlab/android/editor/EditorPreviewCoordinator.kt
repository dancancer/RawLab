package com.rawlab.android.editor

import android.util.Log
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentTransfer
import com.rawlab.android.analytics.UsageEvent
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.render.ViewportRenderEngine
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.editor.render.isExportCancellation
import com.rawlab.android.editor.storage.EditSaveResult
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.canonicalZeros
import com.rawlab.android.settings.rendersSamePhotoAs
import com.rawlab.android.settings.synchronizeHDR
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

private const val PREVIEW_TAG = "com.rawlab.EditorViewModel"

internal class EditorPreviewCoordinator(
    private val session: EditorDocumentSession,
    private val viewport: ViewportRenderEngine,
) {
    private val mutable get() = session.mutable
    private val scope get() = session.scope
    private val strings get() = session.strings
    private val editStore get() = session.editStore
    private val adjustmentHistory get() = session.adjustmentHistory
    private val previewCache get() = session.previewCache
    private val saveNoticeFadeDelayMs get() = session.dependencies.saveNoticeFadeDelayMs
    private val recordUsage get() = session.dependencies.recordUsage

    private var saveNotice: Job? = null

    fun accept(result: Result<WorkResult>) {
        (result.getOrNull() as? WorkResult.DetailPreview)?.let {
            acceptDetailPreview(it)
            return
        }
        session.actions.onRenderResultForHdr()
        result.fold({ value ->
            when (value) {
                is WorkResult.X3fImportFailure -> {
                    com.rawlab.android.diagnostics.DiagnosticRegistry.peek()?.recordError(
                        operation = "import",
                        stage = "x3fImportFailure",
                        error = value.error,
                    )
                    session.actions.handleX3fFailure(value)
                }
                is WorkResult.UnusableEditImportFailure -> {
                    com.rawlab.android.diagnostics.DiagnosticRegistry.peek()?.recordError(
                        operation = "import",
                        stage = "unusableEditRecord",
                        error = value.error,
                    )
                    session.actions.handleUnusableFailure(value)
                }
                is WorkResult.MissingLook -> {
                    com.rawlab.android.diagnostics.DiagnosticRegistry.peek()?.recordBreadcrumb(
                        level = "warn",
                        category = "look",
                        stage = "missingLook",
                        message = "Referenced look is unavailable on import",
                    )
                    session.actions.handleMissingLook(value)
                }
                is WorkResult.HslProbe -> session.actions.acceptHslProbe(value)
                is WorkResult.WbProbe -> session.actions.acceptWbProbe(value)
                is WorkResult.CameraHDRPreflight -> session.actions.onCameraHDRPreflight(value)
                is WorkResult.Preview -> acceptPreview(value)
                is WorkResult.DetailPreview -> acceptDetailPreview(value)
                WorkResult.Export -> session.actions.onExportCompleted()
                is WorkResult.AutoAdjust -> acceptAutoAdjust(value)
            }
            fadeSaveNotice()
        }, { error ->
            if (mutable.value.operation == Operation.IMPORT) session.actions.handleOpenFailure(error)
            else {
                val wasAutoAdjust = mutable.value.autoAdjusting
                val finished = EditorStateReducer.renderFinished(mutable.value)
                mutable.value = when {
                    isExportCancellation(error) -> finished
                    wasAutoAdjust && !session.editorActive -> finished
                    wasAutoAdjust -> session.withFailure(finished, error, session.autoAdjustFailure(error))
                    else -> session.withFailure(finished.copy(lookDegraded = false), error)
                }
            }
        })
        session.actions.releaseDeferredCollections()
        session.actions.updatePreviewSize(session.actions.requestedPreviewLongEdge())
    }

    private fun acceptDetailPreview(value: WorkResult.DetailPreview) {
        val current = mutable.value
        val request = value.request
        if (current.photo != request.photo ||
            request.isolatedMaskLayerId != current.activeIsolatedMaskLayerId ||
            !current.canvasPreviewEdits.rendersSamePhotoAs(request.edits) ||
            session.sourceRevision != request.sourceRevision ||
            session.editRevision != request.editRevision ||
            !current.controlsEnabled ||
            !current.exact ||
            current.rendering ||
            current.previewResizePending ||
            current.draft?.group == AdjustmentGroup.GEOMETRY
        ) {
            return
        }
        viewport.handleDetailAccepted(value)
    }

    private fun acceptPreview(value: WorkResult.Preview) {
        val request = value.request
        if (request.draft) {
            val current = mutable.value
            val draft = current.draft ?: return
            val refitted = session.actions.fitGeometryDraft(draft, value.pair)
            if (refitted != draft) session.actions.incrementDraftRevision()
            val projected = refitted.project(current.edits)
            val draftPair = preserveInteractiveMetadata(request, current, value.pair, projected)
            mutable.value = EditorStateReducer.renderFinished(current).copy(
                draft = refitted,
                preview = draftPair,
                exact = !request.interactive,
                lookDegraded = value.lookDegraded,
                inputProfileMissing = value.inputProfileDegraded,
                error = if (value.lookDegraded) strings.text(R.string.look_degraded_neutral_preview) else null,
            )
            session.actions.recordHslAcceptedPreview(request, projected, session.sourceRevision, session.currentRevision)
            session.actions.recordWbAcceptedPreview(request, projected, session.sourceRevision, session.currentRevision)
            session.emit(EditorSessionEvent.PreviewAccepted(request, projected, session.sourceRevision, session.currentRevision))
            if (!request.interactive && refitted.group != AdjustmentGroup.GEOMETRY) viewport.scheduleDetailIfNeeded()
            return
        }
        if (request.importing && value.lookDegraded) {
            com.rawlab.android.diagnostics.DiagnosticRegistry.peek()?.recordBreadcrumb(
                category = "look",
                stage = "missingLook",
                message = "Referenced look is unavailable on import",
            )
        }
        val imported = session.actions.completePendingImport(request.photo.identity)
        if (request.importing) {
            session.actions.releasePreviousPhoto(request.photo)
            adjustmentHistory.acceptSource(request.photo, request.importedRecord)
            session.actions.collectionOpened(request.photo.identity.value)
        }
        if (imported) {
            recordUsage(UsageEvent.PhotoImported)
            com.rawlab.android.diagnostics.DiagnosticRegistry.peek()?.recordBreadcrumb(
                category = "import",
                stage = "photoImported",
                message = "Photo imported and initial preview delivered",
                context = mapOf(
                    "extension" to request.photo.file.extension,
                    "hdr" to request.edits.isHDREditing.toString(),
                ),
            )
        }
        val settings = if (!request.edits.customWb && value.pair.temperature.isFinite()) {
            request.edits.copy(
                temperature = value.pair.temperature.coerceIn(2000f, 50000f),
                tint = if (!request.edits.isLegacyMasterRecipe) value.pair.tint.coerceIn(-150f, 150f) else request.edits.tint,
            )
        } else request.edits
        val alreadyDurable = session.actions.consumeDurableMatch(
            request.photo, session.sourceRevision, session.currentRevision, settings,
        )
        val navigationOnly = session.actions.consumeNavigationMatch(
            request.photo, session.sourceRevision, session.currentRevision, settings,
        )
        if (settings != mutable.value.edits) session.incrementEditRevision()
        val saved = when {
            navigationOnly -> null
            alreadyDurable -> EditSaveResult(EditSaveState.SAVED)
            request.importing -> if (!editStore.available) editStore.initialResult else
                EditSaveResult(if (request.restored) EditSaveState.RESTORED else EditSaveState.NONE)
            else -> null
        }
        val processingMigration = if (request.importing) {
            runCatching { editStore.processingMigration(request.photo.identity) }.getOrNull()
        } else mutable.value.processingMigration
        val preservedPair = preserveInteractiveMetadata(request, mutable.value, value.pair, settings)
        mutable.value = EditorStateReducer.renderFinished(mutable.value).copy(
            photo = request.photo,
            edits = settings,
            preview = preservedPair,
            exact = !request.interactive,
            lookDegraded = value.lookDegraded,
            inputProfileMissing = value.inputProfileDegraded,
            error = if (value.lookDegraded) strings.text(R.string.look_degraded_neutral_preview) else null,
            saveState = if (request.restored && saved?.state == EditSaveState.SAVED) EditSaveState.RESTORED else saved?.state ?: mutable.value.saveState,
            saveError = if (saved == null) mutable.value.saveError else saved.formatMessage(strings),
            processingMigration = processingMigration,
            defaultCaptureSharpening = if (request.importing) request.defaultCaptureSharpening else mutable.value.defaultCaptureSharpening,
            baselineCaptureSharpening = if (request.importing) request.baselineCaptureSharpening else mutable.value.baselineCaptureSharpening,
        )
        session.actions.recordHslAcceptedPreview(request, settings, session.sourceRevision, session.currentRevision)
        session.actions.recordWbAcceptedPreview(request, settings, session.sourceRevision, session.currentRevision)
        session.emit(EditorSessionEvent.PreviewAccepted(request, settings, session.sourceRevision, session.currentRevision))
        if (!request.interactive && !value.lookDegraded && !value.inputProfileDegraded && request.isolatedMaskLayerId == null) scope.launch {
            runCatching { previewCache.accept(request.photo, request.edits, value.pair.result) }
        }
        session.actions.includeIndependentRecipeLook(settings)
        if (request.persistOnImport) persist(request.photo, settings) { result ->
            mutable.value = mutable.value.copy(saveState = result.state, saveError = result.formatMessage(strings))
        }
        if (request.importing && mutable.value.draft == null) session.actions.restoreEditorDraft()
        session.actions.startMigrationIfNeeded()
        if (request.refineOnAccept && !session.disposed &&
            mutable.value.photo?.identity == request.photo.identity &&
            mutable.value.draft == null
        ) {
            val stage2Edge = if (!settings.denoise.enabled) {
                session.actions.requestedPreviewLongEdge().takeIf { it in 1..1600 } ?: session.previewLongEdge
            } else {
                session.previewLongEdge
            }
            if (!settings.denoise.enabled) session.previewLongEdge = stage2Edge
            mutable.value = mutable.value.copy(rendering = true, exact = false)
            viewport.submitPreview(
                Work.Preview(
                    photo = request.photo,
                    edits = settings,
                    interactive = false,
                    gpuMode = request.gpuMode,
                    edge = stage2Edge,
                    includeNeutral = true,
                    refineOnAccept = false,
                    defaultCaptureSharpening = request.defaultCaptureSharpening,
                    baselineCaptureSharpening = request.baselineCaptureSharpening,
                ),
            )
        }
        if (!request.interactive) {
            com.rawlab.android.diagnostics.DiagnosticRegistry.peek()?.recordBreadcrumb(
                category = "preview",
                stage = "exactPreviewRendered",
                message = "Exact preview rendered",
                context = mapOf(
                    "width" to value.pair.result.width.toString(),
                    "height" to value.pair.result.height.toString(),
                    "gpuMode" to request.gpuMode.toString(),
                    "hdr" to request.edits.isHDREditing.toString(),
                ),
            )
            viewport.scheduleDetailIfNeeded()
        }
    }

    private fun preserveInteractiveMetadata(
        request: Work.Preview,
        current: EditorState,
        pair: PreviewPair,
        effectiveEdits: EditSettings,
    ): PreviewPair {
        val prior = current.preview?.takeIf { current.photo?.identity == request.photo.identity } ?: return pair
        val lens = if (request.interactive && !request.importing && pair.lens == null) prior.lens else pair.lens
        val unsettledReport = request.refineOnAccept ||
            (request.interactive && !request.importing &&
                current.edits.effectiveCaptureSharpening == effectiveEdits.effectiveCaptureSharpening &&
                (pair.captureSharpeningReport == null ||
                    (pair.captureSharpeningReport.requested && !pair.captureSharpeningReport.applied)))
        val report = if (unsettledReport && pair.captureSharpeningReport?.applied != true) {
            prior.captureSharpeningReport
        } else {
            pair.captureSharpeningReport
        }
        return if (lens === pair.lens && report === pair.captureSharpeningReport) pair
        else pair.copy(lens = lens, captureSharpeningReport = report)
    }

    fun cancelAutoAdjust() {
        if (!mutable.value.autoAdjusting) return
        viewport.invalidate()
        mutable.value = mutable.value.copy(autoAdjusting = false)
    }

    private fun acceptAutoAdjust(value: WorkResult.AutoAdjust) {
        val current = mutable.value
        mutable.value = EditorStateReducer.renderFinished(current)
        if (session.disposed || !session.editorActive ||
            value.request.sourceRevision != session.sourceRevision ||
            value.request.editRevision != session.editRevision ||
            value.request.draftRevision != session.actions.draftRevision() ||
            value.request.activationRevision != session.activationRevision ||
            current.photo?.identity != value.request.photo.identity ||
            current.edits != value.request.edits ||
            current.draft != null ||
            current.operation != Operation.NONE ||
            current.committingAdjustments ||
            adjustmentHistory.snapshot().interacting ||
            current.autoAdjustDisabledReason != null
        ) return
        val asShot = current.preview?.takeIf { it.temperature.isFinite() && it.tint.isFinite() }
            ?.let { AsShotWhiteBalance(it.temperature, it.tint) }
        val next = com.rawlab.android.engine.applyingAutoAdjust(
            estimate = value.estimate,
            current = current.edits,
            isRaw = current.photo.inputKind == PhotoInputKind.RAW,
            asShotWhiteBalance = asShot,
        )
        if (next != current.edits) edit(next)
    }

    fun edit(requested: EditSettings, interactive: Boolean = false, clearProcessingMigration: Boolean = false) {
        val edits = requested.canonicalZeros().synchronizeHDR()
        session.actions.cancelHslTarget()
        session.actions.cancelWbProbe()
        val current = mutable.value
        if (!current.controlsEnabled) {
            Log.w(PREVIEW_TAG, "edit-dropped method=edit reason=controlsDisabled op=${current.operation}")
            return
        }
        if (current.draft != null) {
            session.actions.changeDraft(edits, interactive)
            return
        }
        if (session.actions.isQuickPresetPreparing()) {
            session.actions.cancelQuickPreset()
        }
        if (interactive) {
            val saved = adjustmentHistory.begin(current.photo!!, current.edits, session.sourceRevision)
            if (saved.state == EditSaveState.FAILED) {
                mutable.value = current.copy(saveState = saved.state, saveError = saved.formatMessage(strings))
                return
            }
        } else if (!adjustmentHistory.finish(current.photo!!, session.sourceRevision)) return
        val look = current.looks.firstOrNull { it.id == edits.film }
        val targetLookUnavailable = !edits.isHDREditing && look?.managed == true && !look.available
        if (targetLookUnavailable && edits.film != current.edits.film) {
            mutable.value = current.copy(error = strings.text(R.string.look_unavailable))
            return
        }
        if (!edits.denoise.enabled && session.actions.hasPreviewResizePending()) {
            session.actions.cancelPreviewResize()
            session.previewLongEdge = session.actions.requestedPreviewLongEdge()
        }
        session.actions.clearDurablePreview()
        if (edits != current.edits) session.incrementEditRevision()
        if (edits.processing != current.edits.processing) session.actions.cancelMigration(true)
        if (!interactive && clearProcessingMigration) session.actions.scheduleResetClear(session.sourceRevision, edits)
        else session.actions.clearPendingResetMigration(null, null)
        val retainDegraded = !edits.isHDREditing && (targetLookUnavailable ||
            (current.lookDegraded && edits.film == current.edits.film && edits.recipeID == current.edits.recipeID))
        mutable.value = current.copy(
            edits = edits, rendering = true, autoAdjusting = false, exact = false,
            lookDegraded = retainDegraded,
            error = if (retainDegraded) strings.text(R.string.look_degraded_neutral_preview) else null,
            matchingProcessing = false,
            previewResizePending = session.actions.hasPreviewResizePending(),
            hdrCameraDraft = current.hdrCameraDraft?.retainedFor(edits.hdr?.cameraSettings),
        )
        viewport.submitPreview(
            Work.Preview(
                current.photo!!, edits, interactive, session.gpuMode(),
                edge = session.actions.interactiveEdge(session.previewLongEdge, interactive),
                baselineCaptureSharpening = current.baselineCaptureSharpening,
            ),
        )
        if (!interactive) persist(current.photo, edits, clearProcessingMigration = clearProcessingMigration) { saved ->
            mutable.value = mutable.value.copy(saveState = saved.state, saveError = saved.formatMessage(strings))
            fadeSaveNotice()
        }
    }

    fun persist(photo: ImportedPhoto, edits: EditSettings, clearProcessingMigration: Boolean = false, completed: (EditSaveResult) -> Unit) {
        val previousFilm = adjustmentHistory.snapshot().loaded?.settings?.film
        val source = session.sourceRevision
        val synced = edits.synchronizeHDR()
        val clearsMigration = clearProcessingMigration || session.actions.shouldClearMigrationOnPersist(source, synced)
        if (!clearsMigration) session.actions.clearPendingResetMigration(null, null)
        session.commitAdjustments({ adjustmentHistory.commit(photo, synced, clearProcessingMigration = clearsMigration) }, false) { result ->
            val saved = result.getOrElse { EditSaveResult(EditSaveState.FAILED, it) }
            if (saved.state == EditSaveState.SAVED) {
                session.actions.clearPendingResetMigration(source, synced)
                if (clearsMigration && source == session.sourceRevision && mutable.value.photo?.identity == photo.identity) {
                    mutable.value = mutable.value.copy(processingMigration = null)
                }
                if (source == session.sourceRevision && mutable.value.photo?.identity == photo.identity &&
                    mutable.value.visibleEdits.film == edits.film && edits.recipeID == null && previousFilm != edits.film
                ) session.actions.updateRecentLooks(edits.film)
            }
            completed(saved)
            if (saved.state == EditSaveState.SAVED && source == session.sourceRevision) cacheAcceptedPhotoPreview()
        }
    }

    private fun cacheAcceptedPhotoPreview() {
        val current = mutable.value
        val request = session.actions.acceptedHslPreviewRequest() ?: return
        val pair = current.preview ?: return
        if (!current.exact || current.lookDegraded || current.inputProfileMissing || current.draft != null ||
            current.activeIsolatedMaskLayerId != null || request.isolatedMaskLayerId != null ||
            request.interactive || current.photo?.identity != request.photo.identity
        ) return
        scope.launch { runCatching { previewCache.accept(request.photo, request.edits, pair.result) } }
    }

    fun retry() {
        if (session.actions.retryX3fIfPresent()) return
        if (mutable.value.draft != null) session.actions.renderDraft(false)
        else if (mutable.value.controlsEnabled) session.actions.renderCommittedForNavigation()
    }

    fun autoAdjust() {
        val current = mutable.value
        val photo = current.photo
        if (photo == null || !current.canAutoAdjust) {
            if (!current.controlsEnabled) Log.w(PREVIEW_TAG, "edit-dropped method=autoAdjust reason=controlsDisabled op=${current.operation}")
            return
        }
        val source = session.sourceRevision
        val snapshot = adjustmentHistory.snapshot()
        if (snapshot.interacting) {
            // 先把之前未落盘的交互改动保存，确保本次自动调整在撤销历史里独立成一步。
            if (!adjustmentHistory.finish(photo, source)) return
            val editsToSave = current.edits
            val editRev = session.editRevision
            val draftRev = session.actions.draftRevision()
            val activationRev = session.activationRevision
            mutable.value = current.copy(
                autoAdjusting = true,
                error = if (current.lookDegraded) current.error else null,
            )
            persist(photo, editsToSave) { saved ->
                mutable.value = mutable.value.copy(
                    saveState = saved.state,
                    saveError = saved.formatMessage(strings),
                )
                fadeSaveNotice()
                val latest = mutable.value
                val stillValid = saved.state != EditSaveState.FAILED &&
                    !session.disposed && session.editorActive &&
                    session.sourceRevision == source &&
                    session.editRevision == editRev &&
                    session.actions.draftRevision() == draftRev &&
                    session.activationRevision == activationRev &&
                    latest.photo?.identity == photo.identity &&
                    latest.edits == editsToSave &&
                    latest.draft == null &&
                    latest.operation == Operation.NONE &&
                    !latest.committingAdjustments &&
                    latest.autoAdjustDisabledReason == null
                if (stillValid) {
                    submitAutoAdjust(photo, editsToSave)
                } else if (latest.autoAdjusting) {
                    mutable.value = latest.copy(autoAdjusting = false)
                }
            }
            return
        }
        submitAutoAdjust(photo, current.edits)
    }

    private fun submitAutoAdjust(photo: ImportedPhoto, edits: EditSettings) {
        val current = mutable.value
        mutable.value = current.copy(
            autoAdjusting = true,
            error = if (current.lookDegraded) current.error else null,
        )
        viewport.submitPreview(
            Work.AutoAdjust(
                photo = photo,
                edits = edits,
                gpuMode = session.gpuMode(),
                sourceRevision = session.sourceRevision,
                editRevision = session.editRevision,
                draftRevision = session.actions.draftRevision(),
                activationRevision = session.activationRevision,
            ),
        )
    }

    fun retrySave(completed: (Boolean) -> Unit = {}) {
        if (mutable.value.committingAdjustments) return completed(false)
        val photo = mutable.value.photo
        fun accept(saved: EditSaveResult) {
            mutable.value = mutable.value.copy(saveState = saved.state, saveError = saved.formatMessage(strings))
            fadeSaveNotice()
            completed(saved.state != EditSaveState.FAILED)
        }
        if (photo != null && adjustmentHistory.snapshot().loaded == null) {
            val edits = mutable.value.edits
            session.commitAdjustments({ adjustmentHistory.recoverSource(photo) }, false) { result ->
                result.fold({ record ->
                    if (session.actions.failedDraftSave() && mutable.value.draft != null) {
                        session.actions.applyDraft(completed)
                        return@fold
                    }
                    if (AdjustmentTransfer.sameAdjustments(edits, photo.defaultEditSettings(), photo.inputKind == PhotoInputKind.RAW)) {
                        session.actions.clearPendingResetMigration(null, null)
                        val restored = record.settings ?: photo.defaultEditSettings()
                        val baselineCs = com.rawlab.android.editor.render.resolveOpenBaselineCaptureSharpening(
                            photo, record.settings, mutable.value.defaultCaptureSharpening,
                        )
                        if (restored != edits) session.incrementEditRevision()
                        mutable.value = mutable.value.copy(edits = restored, baselineCaptureSharpening = baselineCs)
                        session.actions.includeIndependentRecipeLook(restored)
                        session.actions.renderCommittedForNavigation()
                        accept(EditSaveResult(if (record.settings == null) EditSaveState.NONE else EditSaveState.RESTORED))
                    } else persist(photo, edits, completed = ::accept)
                }, { accept(EditSaveResult(EditSaveState.FAILED, it, reading = true)) })
            }
        } else if (session.actions.failedDraftSave() && mutable.value.draft != null) session.actions.applyDraft(completed)
        else if (photo != null) persist(photo, mutable.value.edits, completed = ::accept)
        else session.commitAdjustments(editStore::reopen, false) {
            accept(it.getOrElse { error -> EditSaveResult(EditSaveState.FAILED, error, reading = true) })
        }
    }

    fun setGpuEnabled(enabled: Boolean) {
        if (mutable.value.committingAdjustments || mutable.value.operation != Operation.NONE) return
        mutable.value = mutable.value.copy(gpuEnabled = enabled)
        if (mutable.value.draft != null) session.actions.renderDraft(false)
        else if (mutable.value.photo != null) edit(mutable.value.edits)
    }

    fun fadeSaveNotice() {
        saveNotice?.cancel()
        if (mutable.value.saveState !in setOf(EditSaveState.SAVED, EditSaveState.RESTORED)) return
        session.emit(EditorSessionEvent.FadeSaveNoticeRequested)
        saveNotice = scope.launch {
            delay(saveNoticeFadeDelayMs)
            if (mutable.value.saveState in setOf(EditSaveState.SAVED, EditSaveState.RESTORED)) {
                mutable.value = mutable.value.copy(saveState = EditSaveState.NONE)
            }
        }
    }

    fun onBackground() {
        cancelAutoAdjust()
        session.actions.clearMaskLayerIsolation()
        session.actions.preserveEditorDraft()
        session.actions.setEditorActive(false)
        session.emit(EditorSessionEvent.BackgroundRequested(active = false))
        session.actions.cancelCollectionExport()
        if (mutable.value.committingAdjustments) {
            session.actions.cancelBatchForBackground()
            return
        }
        session.actions.cancelAdjustmentInteraction()
        session.actions.cancelBatchForBackground()
        mutable.value.photo?.let { photo ->
            persist(photo, mutable.value.edits) { saved ->
                if (saved.state == EditSaveState.FAILED) {
                    mutable.value = mutable.value.copy(saveState = saved.state, saveError = saved.formatMessage(strings))
                }
            }
        }
    }
}
