package com.rawlab.android.editor.objectmask

import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.rawlab.android.about.SubjectModelsStorageRow
import com.rawlab.android.editor.EditorViewModel
import com.rawlab.android.editor.controls.SubjectMaskActions

/** 打包「选择主体」与「选择物体」的 UI 状态与动作，避免给 MainActivity.RawLabApp 增加行数。 */
@Composable
internal fun rememberSubjectMaskActions(model: EditorViewModel): SubjectMaskActions {
    val subjectState by model.subjectMask.state.collectAsStateWithLifecycle()
    val objectState by model.objectMask.state.collectAsStateWithLifecycle()
    val objectActions = model.objectMask.run {
        ObjectSelectActions(
            state = objectState,
            open = ::open,
            draw = ::draw,
            click = ::click,
            setDrag = ::setDrag,
            isDragging = { model.objectMask.state.value.drag != null },
            stepBack = ::stepBack,
            finish = ::finish,
            cancel = ::cancel,
            back = ::back,
            download = ::download,
            cancelDownload = ::cancelDownload,
            closePanTip = ::closePanTip,
        )
    }
    return model.subjectMask.run {
        SubjectMaskActions(
            state = subjectState,
            select = ::select,
            cancel = ::cancel,
            download = ::download,
            cancelDownload = ::cancelDownload,
            setLevel = ::setLevel,
            setBoxMode = ::setBoxMode,
            setBox = ::setBox,
            back = ::back,
            setWindowReady = ::setWindowReady,
            latestDraft = { model.state.value.draft },
            objectSelect = objectActions,
        )
    }
}

/** 设置页里的识别模型存储行：合并显示主体与物体模型总大小，删除时先等待后台识别与精修线程空闲。 */
@Composable
internal fun AiModelsStorageRow(model: EditorViewModel) {
    val subjectBusy = model.subjectMask.state.collectAsStateWithLifecycle().value.busy
    val objectBusy = model.objectMask.state.collectAsStateWithLifecycle().value.busy
    SubjectModelsStorageRow(
        busy = subjectBusy || objectBusy,
        inspect = model::aiModelBytes,
        remove = model::removeAiModels,
    )
}
