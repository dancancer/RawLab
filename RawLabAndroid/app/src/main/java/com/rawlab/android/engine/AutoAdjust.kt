package com.rawlab.android.engine

import androidx.annotation.StringRes
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentFieldSpec
import com.rawlab.android.adjustments.DisplayV5RelativeWhiteBalance
import com.rawlab.android.editor.AsShotWhiteBalance
import com.rawlab.android.editor.EditorStrings
import com.rawlab.android.format.PhotoFiles
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.X3fMode
import com.rawlab.android.settings.canonicalZeros
import java.io.File
import java.io.IOException
import kotlin.math.floor

internal object AutoAdjustScene {
    const val AUTO = 0
}

/** 自动调整建议的白平衡状态，与核心 C 接口枚举一一对应。 */
sealed interface AutoAdjustWhiteBalance {
    data object Unavailable : AutoAdjustWhiteBalance
    data class AsShot(val temperature: Double, val tint: Double) : AutoAdjustWhiteBalance
    data class Temperature(val temperature: Double, val tint: Double) : AutoAdjustWhiteBalance
    data class Relative(val temperature: Double, val tint: Double) : AutoAdjustWhiteBalance
}

/** 自动调整核心估算结果（界面方向与单位）。 */
data class AutoAdjustEstimate(
    val exposure: Double,
    val whiteBalance: AutoAdjustWhiteBalance,
    val contrast: Double,
    val highlights: Double,
    val shadows: Double,
    val blackPoint: Double,
    val whitePoint: Double,
    val vibrance: Double,
) {
    companion object {
        internal const val WB_UNAVAILABLE = 0
        internal const val WB_AS_SHOT = 1
        internal const val WB_TEMPERATURE = 2
        internal const val WB_RELATIVE = 3
        internal const val NATIVE_FLOAT_COUNT = 11

        /** 从 JNI 固定顺序数组和白平衡状态集中还原结果。 */
        fun fromNative(values: FloatArray, wbStatus: Int): AutoAdjustEstimate {
            require(values.size >= NATIVE_FLOAT_COUNT) {
                "Invalid auto-adjust payload size: ${values.size}"
            }
            for (index in 0 until NATIVE_FLOAT_COUNT) {
                require(values[index].isFinite()) {
                    "Non-finite auto-adjust value at index $index"
                }
            }
            val wb = when (wbStatus) {
                WB_AS_SHOT -> AutoAdjustWhiteBalance.AsShot(
                    temperature = values[3].toDouble(),
                    tint = values[4].toDouble(),
                )
                WB_TEMPERATURE -> AutoAdjustWhiteBalance.Temperature(
                    temperature = values[1].toDouble(),
                    tint = values[2].toDouble(),
                )
                WB_RELATIVE -> AutoAdjustWhiteBalance.Relative(
                    temperature = values[1].toDouble(),
                    tint = values[2].toDouble(),
                )
                else -> AutoAdjustWhiteBalance.Unavailable
            }
            return AutoAdjustEstimate(
                exposure = values[0].toDouble(),
                whiteBalance = wb,
                contrast = values[5].toDouble(),
                highlights = values[6].toDouble(),
                shadows = values[7].toDouble(),
                blackPoint = values[8].toDouble(),
                whitePoint = values[9].toDouble(),
                vibrance = values[10].toDouble(),
            )
        }
    }
}

/** 当前照片暂不支持自动调整的原因。 */
enum class AutoAdjustDisabledReason(@StringRes val messageRes: Int) {
    HDR(R.string.auto_adjust_unsupported_hdr),
    PROCESSING_VERSION(R.string.auto_adjust_unsupported_processing_version),
    LEGACY_X3F(R.string.auto_adjust_unsupported_legacy_x3f),
}

internal class AutoAdjustUnsupportedException(
    val reason: AutoAdjustDisabledReason,
    message: String = if (AppStrings.isInitialized()) AppStrings.text(reason.messageRes) else reason.name,
) : IOException(message)

internal fun autoAdjustDisabledReason(
    isHDREditing: Boolean,
    processingVersion: Int,
    isX3f: Boolean,
    x3fMode: X3fMode,
): AutoAdjustDisabledReason? = when {
    isHDREditing -> AutoAdjustDisabledReason.HDR
    processingVersion < 3 -> AutoAdjustDisabledReason.PROCESSING_VERSION
    isX3f && x3fMode == X3fMode.LEGACY -> AutoAdjustDisabledReason.LEGACY_X3F
    else -> null
}

internal fun autoAdjustDisabledReason(
    photo: ImportedPhoto?,
    edits: EditSettings,
): AutoAdjustDisabledReason? {
    if (photo == null) return null
    return autoAdjustDisabledReason(
        isHDREditing = edits.isHDREditing,
        processingVersion = edits.processing.version,
        isX3f = photo.isX3f,
        x3fMode = edits.x3fMode,
    )
}

/** 将自动调整估算值换算并仅写入八个基础滑杆，其余外观、配方、曲线、蒙版、裁切、降噪、锐化均保持不变。 */
internal fun applyingAutoAdjust(
    estimate: AutoAdjustEstimate,
    current: EditSettings,
    isRaw: Boolean,
    asShotWhiteBalance: AsShotWhiteBalance? = null,
): EditSettings {
    fun cleanZero(value: Double): Double = if (value == 0.0) 0.0 else value
    // 对齐 Mac 端 Swift Double.rounded()（向远离零方向四舍五入）。
    fun roundAwayFromZero(value: Double): Double {
        if (!value.isFinite() || value == 0.0) return 0.0
        return if (value > 0.0) floor(value + 0.5) else -floor(-value + 0.5)
    }
    fun round2(value: Double): Double = cleanZero(roundAwayFromZero(value * 100.0) / 100.0)
    fun clamp(value: Double, range: ClosedFloatingPointRange<Float>): Float =
        value.coerceIn(range.start.toDouble(), range.endInclusive.toDouble()).toFloat()

    val fields = AdjustmentFieldSpec.Fields
    val expRange = fields.LIGHT_EXPOSURE.androidModel.floatRange!!
    val contrastRange = fields.LIGHT_CONTRAST.androidModel.floatRange!!
    val highlightsRange = fields.LIGHT_HIGHLIGHTS.androidModel.floatRange!!
    val shadowsRange = fields.LIGHT_SHADOWS.androidModel.floatRange!!
    val blackPointRange = fields.TONE_BLACK_POINT.androidModel.floatRange!!
    val whitePointRange = fields.TONE_WHITE_POINT.androidModel.floatRange!!
    val vibranceRange = fields.COLOR_VIBRANCE.androidModel.floatRange!!
    val tempRange = fields.COLOR_WHITE_BALANCE_TEMPERATURE_KELVIN.androidModel.floatRange!!
    val rawTintRange = fields.COLOR_WHITE_BALANCE_TINT.androidModel.floatRange!!

    val nextExposure = clamp(round2(estimate.exposure), expRange)
    // 对比度：核心输出界面增量（0 为不变），模型存 1 + 增量。
    val nextContrast = clamp(round2(1.0 + estimate.contrast), contrastRange)
    // 高光：核心输出界面方向（负值压暗），模型取反存储。
    val nextHighlights = clamp(round2(-estimate.highlights), highlightsRange)
    val nextShadows = clamp(round2(estimate.shadows), shadowsRange)
    // 黑点、白点、自然饱和度：核心输出 -1..1，模型存 -100..100。
    val nextBlackPoint = clamp(cleanZero(roundAwayFromZero(estimate.blackPoint * 100.0)), blackPointRange)
    val nextWhitePoint = clamp(cleanZero(roundAwayFromZero(estimate.whitePoint * 100.0)), whitePointRange)
    val nextVibrance = clamp(cleanZero(roundAwayFromZero(estimate.vibrance * 100.0)), vibranceRange)

    var nextCustomWb = current.customWb
    var nextTemperature = current.temperature
    var nextTint = current.tint

    when (val wb = estimate.whiteBalance) {
        AutoAdjustWhiteBalance.Unavailable -> Unit
        is AutoAdjustWhiteBalance.AsShot -> {
            if (isRaw) {
                nextCustomWb = false
                if (asShotWhiteBalance != null) {
                    nextTemperature = clamp(asShotWhiteBalance.temperature.toDouble(), tempRange)
                    if (!current.isLegacyMasterRecipe) {
                        nextTint = clamp(asShotWhiteBalance.tint.toDouble(), rawTintRange)
                    }
                } else {
                    if (wb.temperature > 0.0) {
                        nextTemperature = clamp(roundAwayFromZero(wb.temperature), tempRange)
                    }
                    if (!current.isLegacyMasterRecipe) {
                        nextTint = clamp(cleanZero(roundAwayFromZero(wb.tint)), rawTintRange)
                    }
                }
            }
        }
        is AutoAdjustWhiteBalance.Temperature -> {
            if (isRaw) {
                nextCustomWb = true
                nextTemperature = clamp(roundAwayFromZero(wb.temperature), tempRange)
                if (!current.isLegacyMasterRecipe) {
                    nextTint = clamp(cleanZero(roundAwayFromZero(wb.tint)), rawTintRange)
                }
            }
        }
        is AutoAdjustWhiteBalance.Relative -> {
            if (!isRaw && !current.isLegacyMasterRecipe) {
                val relativeTintRange = if (DisplayV5RelativeWhiteBalance.usesRelativeSlider(current, isRaw = false)) {
                    DisplayV5RelativeWhiteBalance.tintFloatRange
                } else {
                    rawTintRange
                }
                nextCustomWb = false
                nextTemperature = clamp(roundAwayFromZero(wb.temperature), tempRange)
                nextTint = clamp(cleanZero(roundAwayFromZero(wb.tint)), relativeTintRange)
            }
        }
    }

    return current.copy(
        exposure = nextExposure,
        contrast = nextContrast,
        highlights = nextHighlights,
        shadows = nextShadows,
        blackPoint = nextBlackPoint,
        whitePoint = nextWhitePoint,
        vibrance = nextVibrance,
        customWb = nextCustomWb,
        temperature = nextTemperature,
        tint = nextTint,
    ).canonicalZeros()
}

internal fun formatAutoAdjustFailure(strings: EditorStrings, error: Throwable): String = when {
    error is AutoAdjustUnsupportedException -> strings.text(error.reason.messageRes)
    error is OutOfMemoryError -> strings.text(R.string.memory_error)
    error is NativeProcessingException && error.isForceGpuUnsupported -> strings.text(R.string.force_gpu_unsupported)
    error is NativeProcessingException && error.status == NativeProcessingException.UNSUPPORTED ->
        strings.text(R.string.auto_adjust_nearly_black_or_unsupported)
    else -> strings.format(
        R.string.auto_adjust_failed,
        arrayOf(error.message?.takeIf(String::isNotBlank) ?: error.javaClass.simpleName),
    )
}

internal object NativeAutoAdjustBridge {
    @JvmStatic
    external fun nativeEstimateAutoAdjust(
        handle: Long,
        editStateJson: String,
        inputPath: String,
        pixels: Any?,
        width: Int,
        height: Int,
        pixelFormat: Int,
        scene: Int,
        wbStatusOut: IntArray,
        cancellationGeneration: Long,
    ): FloatArray?
}

/** 复用当前 NativeProcessor 会话估算自动调整；普通照片走导出全尺寸读图路径，支持原生取消回调。 */
internal fun NativeProcessor.estimateAutoAdjust(
    input: File,
    settings: EditSettings,
    inputKind: PhotoInputKind = PhotoFiles.classifyFile(input, input.name, null)
        ?: PhotoFiles.kind(input.name, null) ?: PhotoInputKind.RAW,
    cancellationGeneration: Long = -1L,
    isX3f: Boolean = input.extension.equals("x3f", ignoreCase = true),
    scene: Int = AutoAdjustScene.AUTO,
): AutoAdjustEstimate = synchronized(this) {
    val handle = sessionHandle()
    check(handle != 0L) { "Processor is closed" }
    val disabled = autoAdjustDisabledReason(
        isHDREditing = settings.isHDREditing,
        processingVersion = settings.processing.version,
        isX3f = isX3f,
        x3fMode = settings.x3fMode,
    )
    if (disabled != null) throw AutoAdjustUnsupportedException(disabled)
    if (cancellationGeneration >= 0L && cancellationGeneration() != cancellationGeneration) {
        throw NativeProcessingException(NativeProcessingException.CANCELLED, "Processing cancelled")
    }
    awaitAnalogReadyIfNeeded()
    val effective = settings.effectiveFor(inputKind)
    // 普通照片按原尺寸估算，走与导出一致的读图路径（edge = 0），不随预览长边改变结果。
    val pixels = rasterInput(input, inputKind)
    if (cancellationGeneration >= 0L && cancellationGeneration() != cancellationGeneration) {
        throw NativeProcessingException(NativeProcessingException.CANCELLED, "Processing cancelled")
    }
    configureDisplayLens(effective.lens)
    val isRaster = pixels != null || inputKind != PhotoInputKind.RAW
    val (ipPath, ipInclude) = resolveInputProfile(effective, isRaster = isRaster, isExport = false)
    val json = effective.toSdrSessionStateJson(
        isRaster = isRaster,
        lutPath = null,
        includeDenoise = false,
        inputProfilePath = ipPath,
        includeInputProfile = ipInclude,
    )
    paramShadow.reset()
    val wbStatusOut = IntArray(1)
    val values = checkNotNull(
        NativeAutoAdjustBridge.nativeEstimateAutoAdjust(
            handle = handle,
            editStateJson = json,
            inputPath = input.path,
            pixels = pixels?.pixels,
            width = pixels?.width ?: 0,
            height = pixels?.height ?: 0,
            pixelFormat = pixels?.pixelFormat ?: 0,
            scene = scene,
            wbStatusOut = wbStatusOut,
            cancellationGeneration = cancellationGeneration,
        ),
    ) { "Native auto-adjust returned null" }
    AutoAdjustEstimate.fromNative(values, wbStatusOut[0])
}
