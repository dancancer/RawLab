package com.rawlab.android.editor

import android.util.Log
import com.rawlab.android.R
import com.rawlab.android.editor.render.InteractivePreviewSize
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.storage.EditSaveResult
import com.rawlab.android.geometry.GeometryRatio
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LocalMaskDuplicateFailure
import com.rawlab.android.settings.LocalMaskDuplicateOutcome
import com.rawlab.android.settings.duplicatingLayer
import com.rawlab.android.settings.rendersSamePhotoAs
import com.rawlab.android.settings.synchronizeHDR
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

private const val DRAFT_TAG = "com.rawlab.EditorViewModel"

internal class EditorDraftStateHolder(
    private val session: EditorDocumentSession,
) {
    private val mutable get() = session.mutable
    private val draftStore get() = session.draftStore
    private val scope get() = session.scope
    private val strings get() = session.strings
    private val uptimeMillis get() = session.dependencies.uptimeMillis
    private val previewResizeDelayMs get() = session.dependencies.previewResizedDelayMs
    private val uncroppedGeometrySize get() = session.dependencies.uncroppedGeometrySize

    var draftRevision: Long = 0L
        private set
    var failedDraftSave: Boolean = false
        private set
    private var draftSaveBaseline: Pair<EditSaveState, String?>? = null
    private var draftRenderInteractive = false
    private var durablePreview: EditorDurablePreview? = null
    private var navigationPreview: EditorDurablePreview? = null
    var requestedPreviewLongEdge: Int = 1600
        private set
    private var previewResizeJob: Job? = null
    private val interactivePreviewSize = InteractivePreviewSize()
    private val resetRecipeIds by lazy { session.dependencies.masterRecipesLoader().map { it.id }.toSet() }

    fun interactiveEdge(maxEdge: Int, interactive: Boolean): Int =
        interactivePreviewSize.edge(maxEdge, interactive, uptimeMillis())

    fun cancelResize() {
        previewResizeJob?.cancel()
        previewResizeJob = null
    }

    fun hasResizePending(): Boolean = previewResizeJob != null

    fun clearDurableAndNavigationPreview() {
        durablePreview = null
        navigationPreview = null
    }

    fun clearDurablePreview() {
        durablePreview = null
    }

    fun resetForImport() {
        durablePreview = null
        cancelResize()
        session.previewLongEdge = 1600
        requestedPreviewLongEdge = 1600
    }

    fun consumeDurableMatch(photo: ImportedPhoto, sourceRev: Long, renderRev: Long, settings: EditSettings): Boolean {
        val matched = durablePreview?.matches(photo.identity, photo.file.absolutePath, sourceRev, renderRev, settings) == true
        durablePreview = null
        return matched
    }

    fun consumeNavigationMatch(photo: ImportedPhoto, sourceRev: Long, renderRev: Long, settings: EditSettings): Boolean {
        val matched = navigationPreview?.matches(photo.identity, photo.file.absolutePath, sourceRev, renderRev, settings) == true
        navigationPreview = null
        return matched
    }

    fun updatePreviewSize(edge: Int) {
        var current = mutable.value
        if (session.disposed || current.photo == null || edge !in 1..1600) return
        if (current.draft != null) {
            if (edge == requestedPreviewLongEdge) return
            requestedPreviewLongEdge = edge
            if (current.draft?.group == AdjustmentGroup.HSL || current.draft?.group == AdjustmentGroup.CURVE) {
                session.actions.cancelHslTarget()
            }
            return
        }
        if (edge == requestedPreviewLongEdge && (edge == session.previewLongEdge || previewResizeJob != null)) return
        if (session.actions.isCameraHDRPreflightPending()) {
            requestedPreviewLongEdge = edge
            return
        }
        session.actions.cancelHslTarget()
        current = mutable.value
        requestedPreviewLongEdge = edge
        if (!current.controlsEnabled) return
        cancelResize()
        mutable.value = current.copy(previewResizePending = false)
        if (edge == session.previewLongEdge) return
        if (!current.edits.denoise.enabled) {
            session.previewLongEdge = edge
            renderCommittedForNavigation()
            return
        }
        mutable.value = mutable.value.copy(previewResizePending = true)
        previewResizeJob = scope.launch {
            delay(previewResizeDelayMs)
            previewResizeJob = null
            mutable.value = mutable.value.copy(previewResizePending = false)
            if (!mutable.value.controlsEnabled) return@launch
            session.previewLongEdge = requestedPreviewLongEdge
            renderCommittedForNavigation()
        }
    }

    fun beginDraft(group: AdjustmentGroup) {
        if (session.actions.isQuickPresetPreparing()) session.actions.cancelQuickPreset()
        val current = mutable.value
        if (!current.canBeginDraft) return
        cancelResize()
        val pair = current.preview ?: return
        draftRevision += 1
        failedDraftSave = false
        draftSaveBaseline = current.saveState to current.saveError
        mutable.value = current.copy(
            draft = AdjustmentDraft.begin(group, current.edits, pair.originalAspect, pair.comparisonWidth / pair.comparisonHeight),
            previewResizePending = false,
            error = if (current.lookDegraded) current.error else null,
            isolatedMaskLayerId = null,
        )
        if (group == AdjustmentGroup.GEOMETRY && !current.edits.geometry.isIdentity) renderDraft(false)
    }

    fun changeDraft(edits: EditSettings, interactive: Boolean = false) {
        val current = mutable.value
        val previous = current.draft ?: return
        if (!current.controlsEnabled) {
            Log.w(DRAFT_TAG, "edit-dropped method=changeDraft reason=controlsDisabled op=${current.operation}")
            return
        }
        val next = previous.update(edits, interactive)
        if (next == previous && (interactive || current.exact)) return
        updateDraft(current, next, interactive)
    }

    fun updateDraftDirect(draft: AdjustmentDraft, interactive: Boolean = false) {
        val current = mutable.value
        val previous = current.draft ?: return
        val endsGesture = !interactive && !draft.interacting && previous.interacting &&
            draft.group == previous.group && current.photo != null && current.operation == Operation.NONE
        if (!current.controlsEnabled && !endsGesture) {
            Log.w(DRAFT_TAG, "edit-dropped method=updateDraftDirect reason=controlsDisabled op=${current.operation}")
            return
        }
        if (draft == previous && (interactive || current.exact)) return
        if (draft.value != previous.value || (interactive != previous.interacting && !interactive)) {
            updateDraft(current, draft, interactive)
        } else {
            draftRevision += 1
            val updated = current.copy(draft = draft)
            mutable.value = updated.copy(isolatedMaskLayerId = updated.activeIsolatedMaskLayerId)
        }
        if (endsGesture && !session.editorActive) preserveEditorDraft()
    }

    fun updateDraft(current: EditorState, draft: AdjustmentDraft, interactive: Boolean = false) {
        val candidate = current.copy(draft = if (interactive) draft else fitGeometryDraft(draft, current.preview))
        val next = candidate.copy(isolatedMaskLayerId = candidate.activeIsolatedMaskLayerId)
        val isolationChanged = current.activeIsolatedMaskLayerId != next.activeIsolatedMaskLayerId
        draftRevision += 1
        mutable.value = next
        if (isolationChanged) session.actions.clearDetailTiles()
        // 停手时照片没有变，但屏幕上还是拖动中的低清画面，也要补一张清楚的；已经在画清楚的就不打断它。
        val needsFinal = !interactive && !current.exact && (!current.rendering || draftRenderInteractive)
        if (!current.draftRenderEdits().rendersSamePhotoAs(next.draftRenderEdits()) ||
            (needsFinal && draft.group != AdjustmentGroup.GEOMETRY)
        ) {
            renderDraft(interactive)
        } else if (isolationChanged && next.exact && draft.group != AdjustmentGroup.GEOMETRY) {
            session.actions.scheduleDetailIfNeeded()
        }
    }

    fun fitGeometryDraft(draft: AdjustmentDraft, pair: PreviewPair?): AdjustmentDraft {
        if (draft.group != AdjustmentGroup.GEOMETRY || pair == null || !pair.renderedGeometry.isIdentity) return draft
        val (width, height) = uncroppedGeometrySize(pair, draft.value.geometry)
        return draft.acceptGeometryCanvas(width.toFloat() / height)
    }

    private fun EditorState.draftRenderEdits(): EditSettings =
        if (draft?.group == AdjustmentGroup.GEOMETRY) visibleEdits.copy(geometry = GeometrySettings()).synchronizeHDR()
        else canvasPreviewEdits

    fun renderDraft(interactive: Boolean) {
        val current = mutable.value
        val photo = current.photo ?: return
        if (current.draft == null) return
        draftRenderInteractive = interactive
        val edits = current.draftRenderEdits()
        val retainDegraded = current.lookDegraded && !edits.isHDREditing &&
            edits.film == current.edits.film && edits.recipeID == current.edits.recipeID
        mutable.value = current.copy(
            rendering = true,
            exact = false,
            lookDegraded = retainDegraded,
            error = if (retainDegraded) current.error else null,
        )
        session.actions.submitRender(
            Work.Preview(photo, edits, interactive, session.gpuMode(), edge = interactiveEdge(1600, interactive),
                draft = true, baselineCaptureSharpening = current.baselineCaptureSharpening,
                isolatedMaskLayerId = current.activeIsolatedMaskLayerId),
        )
    }

    /** 切换「只看这一层」临时预览；再次点击同一图层退出，点击另一图层直接切换。 */
    fun toggleIsolateMaskLayer(layerId: String) {
        val current = mutable.value
        val draft = current.draft ?: return
        if (!current.controlsEnabled || draft.group != AdjustmentGroup.LOCAL_MASKS ||
            current.visibleEdits.isHDREditing || draft.interacting
        ) return
        if (draft.value.localMasks.layers.none { it.id == layerId }) return
        setIsolatedMaskLayerId(if (current.activeIsolatedMaskLayerId == layerId) null else layerId)
    }

    /** 退出「只看这一层」并按需恢复完整画布与清晰小块。 */
    fun clearMaskLayerIsolation() {
        if (mutable.value.isolatedMaskLayerId == null) return
        setIsolatedMaskLayerId(null)
    }

    private fun setIsolatedMaskLayerId(nextId: String?) {
        val current = mutable.value
        if (current.isolatedMaskLayerId == nextId) return
        val beforeEdits = current.draftRenderEdits()
        val next = current.copy(isolatedMaskLayerId = nextId)
        val afterEdits = next.draftRenderEdits()
        draftRevision += 1
        mutable.value = next
        session.actions.clearDetailTiles()
        if (next.draft != null && next.photo != null && !beforeEdits.rendersSamePhotoAs(afterEdits)) {
            renderDraft(false)
        } else if (next.draft != null && next.photo != null && next.exact) {
            session.actions.scheduleDetailIfNeeded()
        }
    }

    /** 复制或复制并反转指定蒙版图层，作为单独一步撤销写入当前草稿。 */
    fun duplicateMaskLayer(
        layerId: String,
        invert: Boolean,
        onBeforeWrite: () -> Unit = {},
        onStackFull: () -> Unit = {},
        onSuccess: () -> Unit = {},
    ): Boolean {
        val current = mutable.value
        val draft = current.draft ?: return false
        if (!current.controlsEnabled || draft.group != AdjustmentGroup.LOCAL_MASKS ||
            current.visibleEdits.isHDREditing || draft.interacting
        ) return false
        val outcome = draft.value.localMasks.duplicatingLayer(
            id = layerId,
            invert = invert,
            copySuffix = strings.text(R.string.mask_layer_copy_suffix),
            fallbackName = { idx -> strings.format(R.string.mask_layer_default_name, arrayOf(idx + 1)) },
        )
        return when (outcome) {
            is LocalMaskDuplicateOutcome.Success -> {
                onBeforeWrite()
                val copied = outcome.result.layer
                val firstComp = copied.components.firstOrNull()
                val nextDraft = draft.update(
                    draft.value.copy(localMasks = outcome.result.stack),
                    interactive = false,
                ).withMaskSelection(
                    layerId = copied.id,
                    componentId = firstComp?.id,
                    toolMode = firstComp?.kind?.wireValue ?: draft.maskToolMode,
                )
                updateDraftDirect(nextDraft, interactive = false)
                onSuccess()
                true
            }
            is LocalMaskDuplicateOutcome.Failure -> {
                if (outcome.reason == LocalMaskDuplicateFailure.STACK_BUDGET_EXCEEDED) {
                    mutable.value = mutable.value.copy(message = strings.text(R.string.subject_stack_full))
                    onStackFull()
                }
                false
            }
        }
    }

    fun undoDraft() = changeDraftHistory { it.undo() }
    fun redoDraft() = changeDraftHistory { it.redo() }

    private fun changeDraftHistory(change: (AdjustmentDraft) -> AdjustmentDraft) {
        val current = mutable.value
        val draft = current.draft ?: return
        if (!current.controlsEnabled) return
        val next = change(draft)
        if (next != draft) updateDraft(current, next)
    }

    fun chooseGeometryRatio(ratio: GeometryRatio, portrait: Boolean) {
        val current = mutable.value
        val draft = current.draft ?: return
        if (!current.controlsEnabled || (ratio != GeometryRatio.FREE && !current.draftReady)) return
        val next = draft.selectGeometryRatio(ratio, portrait)
        if (next == draft) return
        draftRevision += 1
        mutable.value = current.copy(draft = next)
    }

    fun toggleGeometryLock() = updateGeometrySelection { it.toggleGeometryLock() }
    fun swapGeometryRatio() = updateGeometrySelection { it.swapGeometryRatio() }
    fun toggleGeometryGrid() = updateGeometrySelection { it.copy(geometryGrid = !it.geometryGrid) }

    private fun updateGeometrySelection(edit: (AdjustmentDraft) -> AdjustmentDraft) {
        val current = mutable.value
        val draft = current.draft ?: return
        if (!current.controlsEnabled || !current.draftReady || draft.group != AdjustmentGroup.GEOMETRY) return
        val next = edit(draft)
        if (next == draft) return
        draftRevision += 1
        mutable.value = current.copy(draft = next)
    }

    fun applyDraft(completed: (Boolean) -> Unit = {}) {
        val current = mutable.value
        if (session.disposed || !current.draftReady) return completed(false)
        if (current.draft?.changed != true) {
            discardDraft()
            completed(true)
            return
        }
        val photo = current.photo ?: return completed(false)
        val edits = current.draft!!.project(current.edits)
        cancelResize()
        session.actions.clearPendingResetMigration(null, null)
        session.actions.persist(photo, edits, false) { saved ->
            if (saved.state == EditSaveState.FAILED) {
                failedDraftSave = true
                mutable.value = mutable.value.copy(saveState = saved.state, saveError = saved.formatMessage(strings))
                completed(false)
            } else {
                failedDraftSave = false
                draftSaveBaseline = null
                if (current.draft.group == AdjustmentGroup.HSL || current.draft.group == AdjustmentGroup.CURVE) {
                    session.actions.clearHslTarget(true)
                }
                if (current.draft.group == AdjustmentGroup.WHITE_BALANCE) session.actions.clearWbProbe(true)
                runCatching { draftStore.clear(photo.identity) }
                session.incrementEditRevision()
                draftRevision += 1
                session.previewLongEdge = requestedPreviewLongEdge
                val retainDegraded = current.lookDegraded && !edits.isHDREditing &&
                    edits.film == current.edits.film && edits.recipeID == current.edits.recipeID
                mutable.value = mutable.value.copy(
                    edits = edits, draft = null, isolatedMaskLayerId = null, rendering = true, exact = false, previewResizePending = false,
                    lookDegraded = retainDegraded,
                    error = if (retainDegraded) strings.text(R.string.look_degraded_neutral_preview) else null,
                    saveState = saved.state, saveError = saved.formatMessage(strings),
                )
                val renderRev = session.actions.submitRender(Work.Preview(photo, edits, false, session.gpuMode(),
                    edge = session.previewLongEdge, baselineCaptureSharpening = current.baselineCaptureSharpening))
                durablePreview = EditorDurablePreview(photo.identity, photo.file.absolutePath, session.sourceRevision, renderRev, edits)
                completed(true)
            }
        }
    }

    fun discardDraft() {
        if (mutable.value.committingAdjustments) return
        val current = mutable.value
        val draft = current.draft ?: return
        if (draft.group == AdjustmentGroup.HSL || draft.group == AdjustmentGroup.CURVE) session.actions.clearHslTarget(true)
        if (draft.group == AdjustmentGroup.WHITE_BALANCE) session.actions.clearWbProbe(true)
        current.photo?.let { runCatching { draftStore.clear(it.identity) } }
        val saved = draftSaveBaseline.takeIf { failedDraftSave }
        failedDraftSave = false
        draftSaveBaseline = null
        val wasIsolated = current.activeIsolatedMaskLayerId != null
        val shown = current.draftRenderEdits()
        draftRevision += 1
        mutable.value = current.copy(
            draft = null,
            isolatedMaskLayerId = null,
            saveState = saved?.first ?: current.saveState,
            saveError = if (saved != null) saved.second else current.saveError,
        )
        if (wasIsolated) session.actions.clearDetailTiles()
        if (!wasIsolated && shown == current.edits && current.exact && !current.rendering && !current.hasBlockingError) {
            updatePreviewSize(requestedPreviewLongEdge)
            return
        }
        renderCommittedForNavigation()
    }

    fun renderCommittedForNavigation() {
        session.actions.cancelHslTarget()
        session.actions.cancelWbProbe()
        val current = mutable.value
        val photo = current.photo ?: return
        session.actions.clearDeferredMigrationPreview()
        session.previewLongEdge = requestedPreviewLongEdge
        mutable.value = current.copy(rendering = true, exact = false, error = if (current.lookDegraded) current.error else null)
        val renderRev = session.actions.submitRender(Work.Preview(photo, current.edits, false, session.gpuMode(),
            edge = session.previewLongEdge, baselineCaptureSharpening = current.baselineCaptureSharpening))
        navigationPreview = EditorDurablePreview(
            photo.identity, photo.file.absolutePath, session.sourceRevision, renderRev, current.edits,
        )
    }

    fun preserveEditorDraft() {
        val current = mutable.value
        val photo = current.photo ?: return
        val fingerprint = photo.sourceFingerprint ?: return
        val draft = current.draft ?: return
        runCatching { draftStore.save(photo.identity, fingerprint, draft.copy(interacting = false)) }
            .onFailure { mutable.value = mutable.value.copy(message = EditSaveResult(EditSaveState.FAILED, it).formatMessage(strings)) }
    }

    fun restoreEditorDraft() {
        val current = mutable.value
        val photo = current.photo ?: return
        val fingerprint = photo.sourceFingerprint ?: return
        val draft = runCatching { draftStore.load(photo.identity, fingerprint, current.edits) }
            .getOrElse {
                mutable.value = current.copy(message = EditSaveResult(EditSaveState.FAILED, it).formatMessage(strings))
                null
            } ?: return
        draftRevision += 1
        draftSaveBaseline = current.saveState to current.saveError
        // 关掉的蒙版区域只对当时打开的照片有效；重新打开后先显示出来，免得以为选区没了；「只看这一层」不跨重开保留。
        mutable.value = current.copy(
            draft = draft.copy(interacting = false, maskOverlayVisible = true),
            isolatedMaskLayerId = null,
        )
        renderDraft(false)
    }

    fun prepareReset(scope: EditorResetScope): EditorResetPreparation {
        val current = mutable.value
        val resetSession = resetSession()
        if (session.disposed || resetSession == null || !current.controlsEnabled || !current.exact ||
            current.rendering || current.previewResizePending || current.hasBlockingError
        ) {
            return EditorResetPreparation(EditorResetResult.Blocked("The current preview is not ready"))
        }
        return EditorResetTransaction.prepare(scope, resetSession)
    }

    fun commitReset(prepared: PreparedEditorReset): Boolean {
        val current = mutable.value
        val resetSession = resetSession() ?: return false
        if (session.disposed || !current.controlsEnabled || !current.exact || current.rendering ||
            current.previewResizePending || current.hasBlockingError || !prepared.matches(resetSession)
        ) return false
        prepared.draftCandidate?.let { next ->
            if (next != current.draft) updateDraft(current, next)
            return next != current.draft
        }
        val previousRequest = session.currentRevision
        session.actions.edit(prepared.result.candidate, false, prepared.scope == EditorResetScope.All)
        return session.currentRevision != previousRequest
    }

    private fun resetSession(): EditorResetSession? {
        val current = mutable.value
        val photo = current.photo ?: return null
        val shot = current.preview?.takeIf { it.temperature.isFinite() && it.tint.isFinite() }
            ?.let { AsShotWhiteBalance(it.temperature, it.tint) }
        val defaults = EditSettings().effectiveFor(photo.inputKind).let { base ->
            if (photo.inputKind == com.rawlab.android.format.PhotoInputKind.RAW &&
                !photo.isX3f && photo.hdrSource?.isProRAW != true
            ) base.withCaptureSharpening(current.defaultCaptureSharpening) else base
        }
        val context = EditorResetContext(photo.inputKind, defaults, shot, resetRecipeIds,
            com.rawlab.android.engine.AnalogBridge.isAvailable(),
            isX3f = photo.isX3f, isProRAW = photo.hdrSource?.isProRAW == true,
            isCameraRawHDR = photo.isCameraRawHDR && photo.hdrSource?.isProRAW != true)
        return EditorResetSession(
            photo.identity, photo.file.absolutePath, session.sourceRevision, session.editRevision,
            current.edits, current.draft, draftRevision, context,
        )
    }

    fun incrementDraftRevision() {
        draftRevision += 1
    }
}
