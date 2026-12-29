package com.rawlab.android.editor.render

import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import java.io.File

internal object RawOpenPolicy {
    fun shouldUseProgressiveRawOpen(photo: ImportedPhoto, edits: EditSettings): Boolean =
        photo.inputKind == PhotoInputKind.RAW &&
            !photo.isX3f &&
            !edits.isHDREditing &&
            edits.geometry.isIdentity

    fun neutralExposureModeFor(inputKind: PhotoInputKind, edits: EditSettings): Int =
        if (inputKind == PhotoInputKind.RAW && edits.exposureMode == 1) 1 else EditSettings().exposureMode

    fun neutralSettingsFor(
        edits: EditSettings,
        effectiveInputProfile: CameraInputProfileSettings? = edits.inputProfile,
        baselineCaptureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(),
        inputKind: PhotoInputKind = PhotoInputKind.RAW,
        isX3f: Boolean = false,
        baselineWaveletDenoise: DenoiseSettings = DenoiseSettings(),
    ): EditSettings {
        val neutralCs = if (inputKind == PhotoInputKind.RAW && !isX3f && edits.processing.supportsRawFrontEndV4) {
            baselineCaptureSharpening.canonicalZeros()
        } else {
            CaptureSharpeningSettings()
        }
        val neutralWavelet = if (inputKind == PhotoInputKind.RAW && !isX3f && !edits.isHDREditing) {
            baselineWaveletDenoise
        } else {
            DenoiseSettings()
        }
        return EditSettings(
            exposureMode = neutralExposureModeFor(inputKind, edits),
            denoise = neutralWavelet,
            geometry = edits.geometry,
            lens = edits.lens,
            processing = edits.processing,
            inputProfile = effectiveInputProfile,
            x3fMode = edits.x3fMode,
        ).withCaptureSharpening(neutralCs)
    }

    fun matchesNeutralIdentitySdr(
        inputKind: PhotoInputKind,
        edits: EditSettings,
        effectiveLut: File?,
        effectiveInputProfile: CameraInputProfileSettings?,
        baselineCaptureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(),
        isX3f: Boolean = false,
        baselineWaveletDenoise: DenoiseSettings = DenoiseSettings(),
    ): Boolean {
        if (effectiveLut != null || edits.isHDREditing || !edits.geometry.isIdentity || edits.lens.enabled || edits.lens.hasDefringe) {
            return false
        }
        val neutral = neutralSettingsFor(edits, effectiveInputProfile, baselineCaptureSharpening, inputKind, isX3f, baselineWaveletDenoise)
        val normalized = if (inputKind == PhotoInputKind.RAW && !edits.customWb && edits.recipeID == null) {
            edits.copy(temperature = 6500f, tint = 0f, inputProfile = effectiveInputProfile)
        } else {
            edits.copy(inputProfile = effectiveInputProfile)
        }.withCaptureSharpening(edits.effectiveCaptureSharpening)
        return normalized == neutral
    }

    fun rawCacheDiffersFromNeutral(
        inputKind: PhotoInputKind,
        edits: EditSettings,
        neutral: EditSettings = neutralSettingsFor(edits, inputKind = inputKind),
    ): Boolean {
        if (inputKind != PhotoInputKind.RAW || edits.isHDREditing) return false
        val recipeTintOffset = edits.recipeID != null && (edits.tint * edits.strength) != 0f
        val csDiffers = edits.processing.supportsRawFrontEndV4 &&
            edits.effectiveCaptureSharpening.canonicalZeros() != neutral.effectiveCaptureSharpening.canonicalZeros()
        return edits.customWb ||
            recipeTintOffset ||
            edits.exposureMode != neutral.exposureMode ||
            csDiffers
    }
}
