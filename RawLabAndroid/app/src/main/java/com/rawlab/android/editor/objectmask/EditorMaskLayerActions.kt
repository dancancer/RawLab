package com.rawlab.android.editor

/** 局部蒙版图层菜单操作入口：复制、复制并反转与临时「只看这一层」。 */
fun EditorViewModel.duplicateMaskLayer(layerId: String, invert: Boolean): Boolean =
    draftHolder.duplicateMaskLayer(
        layerId = layerId,
        invert = invert,
        onBeforeWrite = {
            objectMask.closeWithoutStoppingDownload()
            maskColorEyedropperState.value = false
        },
        onStackFull = subjectMask::reportStackFull,
        onSuccess = {
            subjectMask.clearStackFullNotice()
            maskOverlayHolder.refresh()
        },
    )

/** 切换「只看这一层」临时预览；只影响画布与 100% 清晰小块。 */
fun EditorViewModel.toggleIsolateMaskLayer(layerId: String) =
    draftHolder.toggleIsolateMaskLayer(layerId)

/** 退出「只看这一层」临时预览，恢复完整图层栈显示。 */
fun EditorViewModel.clearMaskLayerIsolation() =
    draftHolder.clearMaskLayerIsolation()
