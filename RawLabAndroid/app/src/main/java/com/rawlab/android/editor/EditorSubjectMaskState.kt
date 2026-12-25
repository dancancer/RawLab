package com.rawlab.android.editor

import com.rawlab.android.engine.AiModelFailure
import com.rawlab.android.engine.SubjectBox
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.settings.LocalMaskConstants

/** 识别的进展。下载单独记在 [SubjectMaskUiState.download]，两者互不影响。 */
sealed interface SubjectMaskPhase {
    data object Idle : SubjectMaskPhase
    data object Detecting : SubjectMaskPhase

    /** 要先下载 [level]。[insteadOf] 是这次用不了的那一档；就是要用 [level] 时为 null。 */
    data class NeedsModel(
        val level: SubjectLevel, val insteadOf: SubjectLevel?, val megabytes: Int, val metered: Boolean,
    ) : SubjectMaskPhase
}

/** [doneMb] 到了 [totalMb] 表示已经下完，正在检查和安装。 */
data class SubjectMaskDownload(val level: SubjectLevel, val doneMb: Int, val totalMb: Int)

/** 按钮下方的说明，留到下一次操作。 */
sealed interface SubjectMaskNotice {
    /** 已经新建图层，但用户不一定看得出来：没有选中它、蒙版叠加关着，或者实际用的 [used] 低于想用的 [chosen]。 */
    data class Added(
        val selected: Boolean, val overlayHidden: Boolean, val chosen: SubjectLevel, val used: SubjectLevel,
    ) : SubjectMaskNotice

    /** [finest] 时没有更细的档位可以换。 */
    data class NoSubject(val inBox: Boolean, val finest: Boolean) : SubjectMaskNotice

    /** [requiredMb] 只在 [AiModelFailure.DISK_SPACE] 时有值。 */
    data class DownloadFailed(val failure: AiModelFailure, val requiredMb: Int) : SubjectMaskNotice
    data object OutOfMemory : SubjectMaskNotice
    data object TooComplex : SubjectMaskNotice
    data object StackFull : SubjectMaskNotice
    data object Failed : SubjectMaskNotice
}

/** 默认值表示不显示「选择主体」。 */
data class SubjectMaskUiState(
    val available: Boolean = false,
    /** 识别时才发现显卡不能用，这次运行内不再让用户试。 */
    val unsupported: Boolean = false,
    val level: SubjectLevel = SubjectLevel.BALANCED,
    val installed: Set<SubjectLevel> = emptySet(),
    /** 每一档要下载多少。 */
    val megabytes: Map<SubjectLevel, Int> = emptyMap(),
    val boxMode: Boolean = false,
    /** 只在 [boxMode] 时有值，蒙版坐标。 */
    val box: SubjectBox? = null,
    val phase: SubjectMaskPhase = SubjectMaskPhase.Idle,
    val download: SubjectMaskDownload? = null,
    val notice: SubjectMaskNotice? = null,
    /** 照片上的图像蒙版是用别的镜头校正设置做的，边缘可能错开。 */
    val lensChanged: Boolean = false,
) {
    /** 识别或下载中不能删除模型。 */
    val busy: Boolean get() = phase == SubjectMaskPhase.Detecting || download != null

    /** 返回键要停下识别或退出框选。下载中按返回键就是离开，下载继续。 */
    val handlesBack: Boolean get() = phase == SubjectMaskPhase.Detecting || (boxMode && download == null)

    fun canSelect(draft: AdjustmentDraft): Boolean = available && !unsupported &&
        phase != SubjectMaskPhase.Detecting && (!boxMode || box != null) &&
        draft.value.localMasks.layers.size < LocalMaskConstants.MAX_LAYERS
}
