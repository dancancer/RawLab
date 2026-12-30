package com.rawlab.android.settings

import com.rawlab.android.format.PhotoInputKind

/** 没有编辑记录的 RAW 打开时带默认彩色降噪；空白的 [EditSettings] 不带，会被当成改过。 */
internal fun EditSettings.asNewRaw(): EditSettings =
    copy(denoise = DenoiseSettings.baseline(processing.version, PhotoInputKind.RAW, false, false))
