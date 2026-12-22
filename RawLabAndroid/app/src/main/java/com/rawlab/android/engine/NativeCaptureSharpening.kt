package com.rawlab.android.engine

import android.graphics.Bitmap
import com.rawlab.android.settings.CaptureSharpeningAutoSource
import com.rawlab.android.settings.CaptureSharpeningReport
import java.io.File

data class NativeCaptureSharpeningReport(
    val requested: Boolean,
    val eligible: Boolean,
    val applied: Boolean,
    val autoSource: Int,
    val noiseTiles: Int,
    val iterations: Int,
    val clippedPixels: Long,
    val appliedSigma: Float,
    val estimatedAutoSigma: Float,
    val diffractionSigma: Float,
    val imageSigma: Float,
    val pixelPitchUm: Float,
    val aperture: Float,
    val cornerBoost: Float,
    val meanMask: Float,
) {
    fun toDomain(): CaptureSharpeningReport = CaptureSharpeningReport(
        requested = requested,
        eligible = eligible,
        applied = applied,
        autoSource = CaptureSharpeningAutoSource.fromNativeCode(autoSource),
        noiseTiles = noiseTiles,
        iterations = iterations,
        clippedPixels = clippedPixels,
        appliedSigma = appliedSigma,
        estimatedAutoSigma = estimatedAutoSigma,
        diffractionSigma = diffractionSigma,
        imageSigma = imageSigma,
        pixelPitchUm = pixelPitchUm,
        aperture = aperture,
        cornerBoost = cornerBoost,
        meanMask = meanMask,
    )
}

internal object CaptureSharpeningNative {
    fun getReport(sessionHandle: Long): CaptureSharpeningReport? {
        if (sessionHandle == 0L) return null
        return runCatching {
            NativeProcessor.nativeGetCaptureSharpeningReport(sessionHandle)?.toDomain()
        }.getOrNull()
    }

    fun renderMaskPreview(
        sessionHandle: Long,
        inputFile: File,
        normX0: Float = 0f,
        normY0: Float = 0f,
        normX1: Float = 1f,
        normY1: Float = 1f,
        maxOutputLongEdge: Int = 1600,
        reusableBitmap: Bitmap? = null,
    ): Bitmap? {
        if (sessionHandle == 0L || maxOutputLongEdge <= 0) return null
        return runCatching {
            NativeProcessor.nativeRenderCaptureSharpeningMaskPreview(
                sessionHandle,
                inputFile.absolutePath,
                normX0.coerceIn(0f, 1f),
                normY0.coerceIn(0f, 1f),
                normX1.coerceIn(0f, 1f),
                normY1.coerceIn(0f, 1f),
                maxOutputLongEdge.coerceIn(1, 2048),
                reusableBitmap,
            )
        }.getOrNull()
    }
}
