package com.rawlab.android.editor.objectmask

import androidx.compose.ui.geometry.Offset
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.SubjectMaskNotice
import com.rawlab.android.settings.LocalMaskConstants

/** 画布上正在拖动的框（画布像素坐标）。[moved] 一旦置位就不再算点。 */
data class ObjectDrag(
    val start: Offset,
    val end: Offset,
    val moved: Boolean = false,
)

/** [doneMb] 到了 [totalMb] 表示已经下完，正在检查和安装。 */
data class ObjectModelDownload(val doneMb: Int, val totalMb: Int)

/**
 * 「选择物体」给 Compose 界面看的轻量状态。
 * 不存放蒙版像素数组或长 base64 文本，避免重组比较与日志开销。
 */
data class ObjectSelectUiState(
    val available: Boolean = false,
    val isOpen: Boolean = false,
    val isFinishing: Boolean = false,
    val canStepBack: Boolean = false,
    val canFinish: Boolean = false,
    val hint: ObjectSelectState.Hint? = null,
    /** 工具关闭后仍保留的提示（如边缘未修细、设备不支持、额度已满），直到下一次动作。 */
    val closedNotice: ObjectSelectState.Notice? = null,
    val prompt: ObjectPrompt = ObjectPrompt(),
    val drag: ObjectDrag? = null,
    val megabytes: Int = 0,
    val download: ObjectModelDownload? = null,
    val meteredPrompt: Boolean = false,
    val damagedModel: Boolean = false,
    val downloadFailure: SubjectMaskNotice.DownloadFailed? = null,
    /** 这次打开后「怎样移动照片」的提示还没关。 */
    val panTipOpen: Boolean = false,
) {
    /** 模型还没装好时工具用不了，先不显示。 */
    val showsPanTip: Boolean get() = isOpen && panTipOpen && hint != ObjectSelectState.Hint.ModelMissing

    /** 工具打开或正在下载时不允许在设置页删除模型。 */
    val busy: Boolean get() = isOpen || download != null

    /** 返回键先取消拖动，再取消工具。 */
    val handlesBack: Boolean get() = isOpen

    fun canOpen(draft: AdjustmentDraft, comparing: Boolean, subjectDetecting: Boolean): Boolean =
        available && !isOpen && !comparing && !subjectDetecting &&
            draft.value.localMasks.layers.size < LocalMaskConstants.MAX_LAYERS
}

/** 挂在 SubjectMaskActions 上的单一入口字段，避免给已达上限的页面函数增加新参数。 */
data class ObjectSelectActions(
    val state: ObjectSelectUiState = ObjectSelectUiState(),
    val open: () -> Unit = {},
    val draw: (ObjectBox) -> Unit = {},
    val click: (Double, Double, Int?) -> Unit = { _, _, _ -> },
    val setDrag: (ObjectDrag?) -> Unit = {},
    val isDragging: () -> Boolean = { state.drag != null },
    val stepBack: () -> Unit = {},
    val finish: () -> Unit = {},
    val cancel: () -> Unit = {},
    val back: () -> Unit = {},
    val download: () -> Unit = {},
    val cancelDownload: () -> Unit = {},
    /** 参数为 true 时以后都不再提醒。 */
    val closePanTip: (Boolean) -> Unit = {},
)
