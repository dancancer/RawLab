package com.rawlab.android.engine

import android.graphics.Bitmap
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import java.io.File

/** 局部蒙版的坐标在镜头校正之后、裁剪旋转透视之前，识别用的图也必须停在这一步。降噪、柔光和风格对识别没有用，一并去掉。 */
internal fun subjectPictureSettings(settings: EditSettings, inputKind: PhotoInputKind): EditSettings =
    stage4ProbeSettings(settings, inputKind).copy(
        geometry = GeometrySettings(),
        denoise = DenoiseSettings(),
        displayChromaDenoise = 0,
        opticalDiffusionJson = null,
    )

/**
 * 识别主体用的图。取消协程会中断出图。
 * [createProcessor] 每次新建一个处理器，返回前就关闭：识别要占 1 GB 以上内存。
 * 不能借用编辑器的处理器，调整滑块或刷新蒙版区域都会取消它们正在做的事。
 */
internal suspend fun renderSubjectPicture(
    photo: File, inputKind: PhotoInputKind, settings: EditSettings, createProcessor: () -> NativeProcessor,
): Bitmap = withContext(Dispatchers.IO) {
    createProcessor().use { processor ->
        val generation = processor.cancellationGeneration()
        blockingWithCancel(processor::cancelPreview) {
            // interactive 是拖动滑块时的快速出图：尺寸和位置相同，只是 RAW 按一半分辨率解码，时间是完整出图的五分之一。
            processor.preview(
                photo, null, subjectPictureSettings(settings, inputKind), SubjectMaskEngine.MAX_LONG_EDGE,
                interactive = true, inputKind = inputKind, cancellationGeneration = generation,
            ).bitmap()
        }
    }
}
