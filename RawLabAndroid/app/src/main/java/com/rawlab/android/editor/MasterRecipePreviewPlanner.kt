package com.rawlab.android.editor

import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.applyRecipe
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.X3fMode

internal data class MasterRecipePreviewKey(
    val sourceKey: String,
    val customTemperature: Float?,
    val exposureMode: Int,
    val processing: ProcessingIdentity,
    val rawDetail: Boolean = true,
    val inputProfile: CameraInputProfileSettings? = null,
    val x3fMode: X3fMode,
    val rawDenoise: Int,
    val geometry: GeometrySettings,
    val lens: LensSettings,
    val captureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(enabled = rawDetail),
)

internal object MasterRecipePreviewPlanner {
    const val THUMBNAIL_LONG_EDGE = 192
    const val REFRESH_DEBOUNCE_MS = 200L
    const val EXPOSURE_MODE_SENSOR = 2

    fun sourceKeyFor(photo: ImportedPhoto?): String? =
        photo?.let { "${it.identity.value}:${it.file.absolutePath}" }

    fun makeKey(
        sourceKey: String?,
        settings: EditSettings,
        inputKind: PhotoInputKind,
    ): MasterRecipePreviewKey? {
        if (sourceKey.isNullOrBlank() || settings.isHDREditing) return null
        return if (inputKind == PhotoInputKind.RAW) {
            val activeCs = if (settings.processing.supportsRawFrontEndV4) settings.effectiveCaptureSharpening.canonicalZeros() else CaptureSharpeningSettings()
            MasterRecipePreviewKey(
                sourceKey = sourceKey,
                customTemperature = if (!settings.customWb) null else settings.temperature,
                exposureMode = settings.exposureMode,
                processing = settings.processing,
                rawDetail = activeCs.enabled,
                inputProfile = if (settings.processing.supportsRawFrontEndV4) settings.inputProfile else null,
                x3fMode = settings.x3fMode,
                rawDenoise = 0,
                geometry = settings.geometry,
                lens = settings.lens,
                captureSharpening = activeCs,
            )
        } else {
            MasterRecipePreviewKey(
                sourceKey = sourceKey,
                customTemperature = if (settings.temperature != 6500f) settings.temperature else null,
                exposureMode = EXPOSURE_MODE_SENSOR,
                processing = settings.processing,
                rawDetail = true,
                x3fMode = X3fMode.LEGACY,
                rawDenoise = 0,
                geometry = settings.geometry,
                lens = LensSettings(),
            )
        }
    }

    fun previewSettings(base: EditSettings, recipe: MasterRecipe): EditSettings {
        val cleaned = EditSettings(
            customWb = base.customWb,
            temperature = if (base.customWb) base.temperature else 6500f,
            exposureMode = base.exposureMode,
            lens = base.lens,
            geometry = base.geometry,
            processing = base.processing,
            rawDetail = base.effectiveCaptureSharpening.enabled,
            inputProfile = base.inputProfile,
            x3fMode = base.x3fMode,
            captureSharpening = base.effectiveCaptureSharpening,
        )
        return cleaned.applyRecipe(recipe)
    }
}
