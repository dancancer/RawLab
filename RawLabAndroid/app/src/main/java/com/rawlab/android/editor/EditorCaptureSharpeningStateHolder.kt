package com.rawlab.android.editor

import android.graphics.Bitmap
import com.rawlab.android.format.PhotoInputKind
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

internal class EditorCaptureSharpeningStateHolder(
    private val session: EditorDocumentSession,
    private val scope: CoroutineScope,
    private val maskDispatcher: CoroutineDispatcher = Dispatchers.Default,
    private val onMaskBitmap: (Bitmap?) -> Unit,
) {
    private val mutableMaskActive = MutableStateFlow(false)
    val maskPreviewActive: StateFlow<Boolean> = mutableMaskActive.asStateFlow()

    private var maskEpoch = 0L
    private var maskJob: Job? = null

    init {
        scope.launch {
            session.events.collect { event ->
                when (event) {
                    is EditorSessionEvent.SourceChanged -> clear()
                    is EditorSessionEvent.PreviewAccepted -> if (mutableMaskActive.value) refreshMaskPreview()
                    else -> Unit
                }
            }
        }
    }

    private fun isMaskPreviewEligible(state: EditorState): Boolean {
        val photo = state.photo ?: return false
        val edits = state.visibleEdits
        return photo.inputKind == PhotoInputKind.RAW &&
            !photo.isX3f &&
            photo.hdrSource?.isProRAW != true &&
            (!edits.isHDREditing || photo.isCameraRawHDR) &&
            edits.processing.supportsRawFrontEndV4 &&
            edits.effectiveCaptureSharpening.enabled
    }

    fun setMaskPreview(active: Boolean) {
        if (!active) {
            clear()
            return
        }
        if (!isMaskPreviewEligible(session.state.value)) {
            clear()
            return
        }
        mutableMaskActive.value = true
        refreshMaskPreview()
    }

    fun clear() {
        maskEpoch += 1L
        maskJob?.cancel()
        maskJob = null
        if (mutableMaskActive.value) {
            mutableMaskActive.value = false
            onMaskBitmap(null)
        }
    }

    private fun refreshMaskPreview() {
        val current = session.state.value
        val photo = current.photo
        val edits = current.visibleEdits
        if (!mutableMaskActive.value || photo == null || !isMaskPreviewEligible(current) ||
            current.draft?.group == AdjustmentGroup.GEOMETRY
        ) {
            if (mutableMaskActive.value) onMaskBitmap(null)
            return
        }
        val expectedSource = session.sourceRevision
        val edge = minOf(1600, maxOf(current.preview?.nativeWidth ?: 1200, current.preview?.nativeHeight ?: 1200)).coerceAtLeast(256)
        val epoch = ++maskEpoch
        maskJob?.cancel()
        maskJob = scope.launch {
            val mask = withContext(maskDispatcher) {
                session.dependencies.renderGateway.renderCaptureSharpeningMaskPreview(
                    photo = photo,
                    edits = edits,
                    maxOutputLongEdge = edge,
                )
            }
            if (!session.disposed && session.sourceRevision == expectedSource &&
                maskEpoch == epoch && mutableMaskActive.value
            ) {
                onMaskBitmap(mask)
            }
        }
    }
}
