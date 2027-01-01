package com.rawlab.android.engine

import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.canonicalZero

internal data class SdrWbAndMasterRecipeTlv(
    val wbMode: Long,
    val wbTemp: Float,
    val wbTint: Float,
    val mrActive: Boolean,
    val mrStrength: Float,
    val mrCustomWb: Boolean,
    val mrTemp: Float,
    val mrTint: Float,
    val mrStacksBase: Boolean,
    val mrExposureDelta: Float,
    val mrHighlightsDelta: Float,
    val mrShadowsDelta: Float,
    val mrTintDelta: Float,
) {
    val hasNonDefaultOverlayTags: Boolean
        get() = mrStacksBase || mrExposureDelta != 0f || mrHighlightsDelta != 0f ||
            mrShadowsDelta != 0f || mrTintDelta != 0f
}

internal fun resolveSdrWbAndMasterRecipeTlv(
    settings: EditSettings,
    isRaster: Boolean,
): SdrWbAndMasterRecipeTlv {
    val clampedStrength = settings.strength.coerceIn(0f, 2f)
    val overlay = settings.activeRecipeOverlay
    val rasterRelativeWb = isRaster && !settings.isLegacyMasterRecipe &&
        (settings.temperature != 6500f || settings.tint != 0f)
    if (overlay != null) {
        val wbMode: Long
        val wbTemp: Float
        val wbTint: Float
        when {
            rasterRelativeWb -> {
                wbMode = 4L; wbTemp = settings.temperature; wbTint = settings.tint
            }
            isRaster -> {
                wbMode = 0L; wbTemp = 6500f; wbTint = 0f
            }
            settings.customWb -> {
                wbMode = 3L; wbTemp = settings.temperature; wbTint = settings.tint
            }
            else -> {
                wbMode = 0L; wbTemp = 6500f; wbTint = 0f
            }
        }
        return SdrWbAndMasterRecipeTlv(
            wbMode = wbMode,
            wbTemp = wbTemp,
            wbTint = wbTint,
            mrActive = true,
            mrStrength = clampedStrength,
            mrCustomWb = !isRaster && settings.customWb,
            mrTemp = if (!isRaster && settings.customWb) settings.temperature else 6500f,
            mrTint = if (!isRaster && settings.customWb) settings.tint else 0f,
            mrStacksBase = true,
            mrExposureDelta = overlay.exposure.canonicalZero(),
            mrHighlightsDelta = overlay.highlights.canonicalZero(),
            mrShadowsDelta = overlay.shadows.canonicalZero(),
            mrTintDelta = overlay.tint.canonicalZero(),
        )
    }
    return when {
        rasterRelativeWb -> SdrWbAndMasterRecipeTlv(
            4L, settings.temperature, settings.tint,
            false, 1f, false, 6500f, 0f, false, 0f, 0f, 0f, 0f,
        )
        isRaster -> SdrWbAndMasterRecipeTlv(
            0L, 6500f, 0f,
            false, 1f, false, 6500f, 0f, false, 0f, 0f, 0f, 0f,
        )
        settings.recipeID != null -> {
            val effectiveTemp = if (settings.customWb) settings.temperature else 6500f
            val effectiveTint = if (!settings.customWb && (clampedStrength == 0f || settings.tint == 0f)) 0f else settings.tint
            SdrWbAndMasterRecipeTlv(
                0L, 6500f, 0f,
                true, clampedStrength, settings.customWb, effectiveTemp, effectiveTint,
                false, 0f, 0f, 0f, 0f,
            )
        }
        settings.customWb -> SdrWbAndMasterRecipeTlv(
            3L, settings.temperature, settings.tint,
            false, 1f, false, 6500f, 0f, false, 0f, 0f, 0f, 0f,
        )
        else -> SdrWbAndMasterRecipeTlv(
            0L, 6500f, 0f,
            false, 1f, false, 6500f, 0f, false, 0f, 0f, 0f, 0f,
        )
    }
}
