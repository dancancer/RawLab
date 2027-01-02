package com.rawlab.android.editor.objectmask

import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorDocumentSession
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.RasterMask
import kotlinx.coroutines.FlowPreview
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.combine
import kotlinx.coroutines.flow.debounce
import kotlinx.coroutines.flow.distinctUntilChanged
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.flow.update

/**
 * 「选择主体」与「选择物体」共用的写入协调器：跟踪触摸与窗口焦点、等待操作空闲，
 * 并在校验额度后把新的栅格蒙版图层作为一步撤销写入当前草稿。
 */
internal class DetectedMaskWriter(
    private val session: EditorDocumentSession,
    private val updateDraft: (AdjustmentDraft, Boolean) -> Unit,
) {
    data class Hands(val touching: Boolean = false, val windowReady: Boolean = false)

    sealed interface AddResult {
        data class Added(
            val layer: LocalMaskLayer,
            val component: LocalMaskComponent,
            val selected: Boolean,
            val overlayHidden: Boolean,
        ) : AddResult
        data object StackFull : AddResult
        data object Discarded : AddResult
    }

    val hands = MutableStateFlow(Hands())

    /** 屏幕上有没有按着的手指。画布在按下时就记住整份草稿，抬手前加上的图层会被这一笔盖掉。 */
    fun setTouching(touching: Boolean) = hands.update { it.copy(touching = touching) }

    /** 编辑窗口在最前面，也没有待确认的离开。菜单和输入框是另外的窗口，开着时用户的操作还没有做完。 */
    fun setWindowReady(ready: Boolean) = hands.update { it.copy(windowReady = ready) }

    /** 只有界面空闲且控件可用时，[updateDraft] 才不会静默丢弃改动。 */
    fun canAddLayer(): Boolean {
        val state = session.state.value
        val maskOpen = state.draft?.group == AdjustmentGroup.LOCAL_MASKS && !state.edits.isHDREditing
        return hands.value == Hands(touching = false, windowReady = true) &&
            maskOpen && state.controlsEnabled && state.draft?.interacting == false
    }

    /** 等待手指抬起、窗口回到前台且控件稳定可用。 */
    @OptIn(FlowPreview::class)
    suspend fun awaitReadyToAddLayer(settleMs: Long = SETTLE_MS) {
        do {
            // 抬手之后画布才写入这一笔，按钮打开的菜单也要过几帧才成为最前面的窗口，所以要空闲一小会儿才算做完。
            combine(session.state, hands) { _, _ -> canAddLayer() }.distinctUntilChanged().debounce(settleMs).first { it }
        } while (!canAddLayer())
    }

    /**
     * 立即把 [raster] 写成新图层。调用方需先通过 [awaitReadyToAddLayer] 等待空闲；
     * 若此时控件已关闭或已切换照片则返回 [AddResult.Discarded]，避免静默丢失。
     */
    fun addLayer(
        layerName: String,
        raster: RasterMask,
        source: Long,
        inverted: Boolean = false,
        beforeWrite: () -> Unit = {},
        selectLayer: (AdjustmentDraft) -> Boolean,
    ): AddResult {
        if (!canAddLayer()) return AddResult.Discarded
        val draft = session.state.value.draft ?: return AddResult.Discarded
        if (session.sourceRevision != source) return AddResult.Discarded
        val component = LocalMaskComponent(kind = MaskComponentKind.RASTER, raster = raster)
        val layer = LocalMaskLayer(name = layerName, inverted = inverted, components = listOf(component))
        val stack = try {
            LocalMaskStackSettings(draft.value.localMasks.layers + layer)
        } catch (_: IllegalArgumentException) {
            return AddResult.StackFull
        }
        val select = selectLayer(draft)
        beforeWrite()
        val next = draft.update(draft.value.copy(localMasks = stack))
        updateDraft(if (select) next.withMaskSelection(layer.id, component.id, component.kind.wireValue) else next, false)
        return AddResult.Added(layer, component, select, !draft.maskOverlayVisible)
    }

    companion object {
        const val SETTLE_MS = 300L
    }
}
