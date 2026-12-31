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
import com.rawlab.android.settings.canonicalZero

internal data class MasterRecipePreviewKey(
    val sourceKey: String,
    val exposure: Float,
    val highlights: Float,
    val shadows: Float,
    val customWb: Boolean,
    val temperature: Float,
    val tint: Float,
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

    private data class BaseFive(
        val exposure: Float,
        val highlights: Float,
        val shadows: Float,
        val customWb: Boolean,
        val temperature: Float,
        val tint: Float,
    )

    private fun resolveBaseFive(settings: EditSettings, inputKind: PhotoInputKind): BaseFive {
        if (settings.isLegacyMasterRecipe) {
            val keepCustomTemp = inputKind == PhotoInputKind.RAW && settings.customWb
            return BaseFive(
                exposure = 0f,
                highlights = 0f,
                shadows = 0f,
                customWb = keepCustomTemp,
                temperature = if (keepCustomTemp) settings.temperature.canonicalZero() else 6500f,
                tint = 0f,
            )
        }
        return if (inputKind == PhotoInputKind.RAW) {
            BaseFive(
                exposure = settings.exposure.canonicalZero(),
                highlights = settings.highlights.canonicalZero(),
                shadows = settings.shadows.canonicalZero(),
                customWb = settings.customWb,
                temperature = if (settings.customWb) settings.temperature.canonicalZero() else 6500f,
                tint = if (settings.customWb) settings.tint.canonicalZero() else 0f,
            )
        } else {
            val keepRel = !settings.customWb
            BaseFive(
                exposure = settings.exposure.canonicalZero(),
                highlights = settings.highlights.canonicalZero(),
                shadows = settings.shadows.canonicalZero(),
                customWb = false,
                temperature = if (keepRel) settings.temperature.canonicalZero() else 6500f,
                tint = if (keepRel) settings.tint.canonicalZero() else 0f,
            )
        }
    }

    fun makeKey(
        sourceKey: String?,
        settings: EditSettings,
        inputKind: PhotoInputKind,
    ): MasterRecipePreviewKey? {
        if (sourceKey.isNullOrBlank() || settings.isHDREditing) return null
        val base = resolveBaseFive(settings, inputKind)
        return if (inputKind == PhotoInputKind.RAW) {
            val activeCs = if (settings.processing.supportsRawFrontEndV4) settings.effectiveCaptureSharpening.canonicalZeros() else CaptureSharpeningSettings()
            MasterRecipePreviewKey(
                sourceKey = sourceKey,
                exposure = base.exposure,
                highlights = base.highlights,
                shadows = base.shadows,
                customWb = base.customWb,
                temperature = base.temperature,
                tint = base.tint,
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
                exposure = base.exposure,
                highlights = base.highlights,
                shadows = base.shadows,
                customWb = false,
                temperature = base.temperature,
                tint = base.tint,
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

    fun previewSettings(
        base: EditSettings,
        recipe: MasterRecipe,
        inputKind: PhotoInputKind = PhotoInputKind.RAW,
    ): EditSettings {
        val b = resolveBaseFive(base, inputKind)
        val cleaned = EditSettings(
            exposure = b.exposure,
            highlights = b.highlights,
            shadows = b.shadows,
            customWb = b.customWb,
            temperature = b.temperature,
            tint = b.tint,
            exposureMode = if (inputKind == PhotoInputKind.RAW) base.exposureMode else EXPOSURE_MODE_SENSOR,
            lens = if (inputKind == PhotoInputKind.RAW) base.lens else LensSettings(),
            geometry = base.geometry,
            processing = base.processing,
            rawDetail = base.effectiveCaptureSharpening.enabled,
            inputProfile = if (inputKind == PhotoInputKind.RAW) base.inputProfile else null,
            x3fMode = if (inputKind == PhotoInputKind.RAW) base.x3fMode else X3fMode.LEGACY,
            captureSharpening = base.effectiveCaptureSharpening,
        )
        return cleaned.applyRecipe(recipe, isRaw = inputKind == PhotoInputKind.RAW)
    }
}
