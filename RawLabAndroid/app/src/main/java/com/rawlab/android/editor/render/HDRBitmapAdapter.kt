package com.rawlab.android.editor.render

import android.graphics.Bitmap
import android.graphics.ColorSpace
import android.hardware.HardwareBuffer
import android.os.Build
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import com.rawlab.android.engine.HDRDisplayParameters
import com.rawlab.android.engine.HDRPreviewMode
import com.rawlab.android.engine.NativeHDRBridge
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.withContext
import kotlin.math.abs

internal fun canRetainBitmap(
    previousWidth: Int,
    previousHeight: Int,
    nextWidth: Int,
    nextHeight: Int,
): Boolean {
    if (previousWidth <= 0 || previousHeight <= 0 || nextWidth <= 0 || nextHeight <= 0) return false
    val prevAspect = previousWidth.toDouble() / previousHeight.toDouble()
    val nextAspect = nextWidth.toDouble() / nextHeight.toDouble()
    return abs(prevAspect - nextAspect) <= 0.02 * maxOf(prevAspect, nextAspect)
}

// sony2fuji_hdr.h 中 sony2fuji_hdr_display_flag 的取值；AbiEnumMirrorTest 对照 ABI fixture 核对。
internal const val SONY2FUJI_HDR_DISPLAY_SDR = 1
internal const val SONY2FUJI_HDR_DISPLAY_FALSE_COLOR = 2
private const val DISPLAY_ROW_BAND = 16

internal fun shouldAttemptHardwareBuffer(
    sdkInt: Int,
    preferHardwareBuffer: Boolean,
    hasNativePair: Boolean,
): Boolean = preferHardwareBuffer && sdkInt >= Build.VERSION_CODES.Q && hasNativePair

internal fun displayFlags(parameters: HDRDisplayParameters): Int =
    (if (parameters.mode == HDRPreviewMode.SDR) SONY2FUJI_HDR_DISPLAY_SDR else 0) or
        (if (parameters.falseColor) SONY2FUJI_HDR_DISPLAY_FALSE_COLOR else 0)

/** Packs the float pair into an extended-range bitmap; it never labels ARGB_8888 as HDR. */
internal object HDRBitmapAdapter {
    @Composable
    fun rememberBitmap(
        frame: HDRPreviewFrame?,
        parameters: HDRDisplayParameters,
        enabled: Boolean,
        resetKey: Any? = null,
        preferHardwareBuffer: Boolean = false,
    ): Bitmap? {
        var retained by remember(resetKey) { mutableStateOf<Bitmap?>(null) }
        LaunchedEffect(frame, parameters, enabled, resetKey, preferHardwareBuffer) {
            if (!enabled || frame == null) {
                retained = null
                return@LaunchedEffect
            }
            retained?.let { previous ->
                if (!canRetainBitmap(previous.width, previous.height, frame.width, frame.height)) {
                    retained = null
                }
            }
            retained = withContext(Dispatchers.Default) {
                val context = coroutineContext
                HDRBitmapAdapter.bitmap(frame, parameters, preferHardwareBuffer = preferHardwareBuffer) {
                    context.ensureActive()
                }
            }
        }
        return if (enabled && frame != null) retained else null
    }

    fun bitmap(
        frame: HDRPreviewFrame,
        parameters: HDRDisplayParameters,
        preferHardwareBuffer: Boolean = false,
        checkCancellation: () -> Unit = {},
    ): Bitmap? {
        if (Build.VERSION.SDK_INT < 26) return null
        // 线性扩展 sRGB、SDR 平面不夹取：与共享核心的默认显示约定一致；硬件加速预览优先零拷贝 HardwareBuffer，
        // API < 29 或不可用时回退到 RGBA_F16 Bitmap，并按行段检查取消。
        val flags = displayFlags(parameters)
        val colorSpace = ColorSpace.get(ColorSpace.Named.LINEAR_EXTENDED_SRGB)
        val cancelRunnable = Runnable { checkCancellation() }
        val nativePair = frame.nativePair
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q &&
            shouldAttemptHardwareBuffer(Build.VERSION.SDK_INT, preferHardwareBuffer, nativePair != null) &&
            nativePair != null
        ) {
            val hwBuffer: HardwareBuffer? = nativePair.withHandle { handle ->
                NativeHDRBridge.displayPairHardwareBuffer(
                    handle, parameters.safeHeadroom, frame.contentHeadroom, flags, cancelRunnable,
                )
            }
            if (hwBuffer != null) {
                try {
                    val wrapped = runCatching { Bitmap.wrapHardwareBuffer(hwBuffer, colorSpace) }.getOrNull()
                    if (wrapped != null) return wrapped
                } finally {
                    hwBuffer.close()
                }
            }
        }
        val bitmap = runCatching {
            Bitmap.createBitmap(frame.width, frame.height, Bitmap.Config.RGBA_F16, true, colorSpace)
        }.getOrNull() ?: return null
        return try {
            val mapped = when {
                frame.nativePair != null -> frame.nativePair.withHandle { handle ->
                    NativeHDRBridge.displayPairBitmap(
                        handle, parameters.safeHeadroom, frame.contentHeadroom, flags, bitmap, cancelRunnable,
                    )
                }
                frame.hdr != null && frame.sdr != null -> NativeHDRBridge.displayFloatBitmap(
                    frame.hdr, frame.sdr, frame.width, frame.height,
                    parameters.safeHeadroom, frame.contentHeadroom, flags, bitmap, cancelRunnable,
                )
                else -> false
            }
            if (!mapped) {
                bitmap.recycle()
                null
            } else {
                bitmap
            }
        } catch (error: Throwable) {
            bitmap.recycle()
            throw error
        }
    }
}
