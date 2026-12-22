package com.rawlab.android.editor.render

import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.EditSettings
import java.io.File

internal object RawOpenPolicy {
    fun shouldUseProgressiveRawOpen(photo: ImportedPhoto, edits: EditSettings): Boolean =
        photo.inputKind == PhotoInputKind.RAW &&
            !photo.isX3f &&
            !edits.isHDREditing &&
            edits.geometry.isIdentity

    fun neutralSettingsFor(
        edits: EditSettings,
        effectiveInputProfile: CameraInputProfileSettings? = edits.inputProfile,
    ): EditSettings = EditSettings(
        geometry = edits.geometry,
        lens = edits.lens,
        processing = edits.processing,
        rawDetail = edits.rawDetail,
        inputProfile = effectiveInputProfile,
        x3fMode = edits.x3fMode,
    )

    fun matchesNeutralIdentitySdr(
        inputKind: PhotoInputKind,
        edits: EditSettings,
        effectiveLut: File?,
        effectiveInputProfile: CameraInputProfileSettings?,
    ): Boolean {
        if (effectiveLut != null || edits.isHDREditing || !edits.geometry.isIdentity || edits.lens.enabled || edits.lens.hasDefringe) {
            return false
        }
        val neutral = neutralSettingsFor(edits, effectiveInputProfile)
        val normalized = if (inputKind == PhotoInputKind.RAW && !edits.customWb && edits.recipeID == null) {
            edits.copy(temperature = 6500f, tint = 0f, inputProfile = effectiveInputProfile)
        } else {
            edits.copy(inputProfile = effectiveInputProfile)
        }
        return normalized == neutral
    }

    fun rawCacheDiffersFromNeutral(
        inputKind: PhotoInputKind,
        edits: EditSettings,
        neutral: EditSettings = neutralSettingsFor(edits),
    ): Boolean {
        if (inputKind != PhotoInputKind.RAW || edits.isHDREditing) return false
        val recipeTintOffset = edits.recipeID != null && (edits.tint * edits.strength) != 0f
        return edits.customWb ||
            recipeTintOffset ||
            edits.exposureMode != neutral.exposureMode
    }
}
