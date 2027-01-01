package com.rawlab.android.adjustments

import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.*

internal object AdjustmentTransferWB {
    private data class Resolved(val camera: Boolean, val temperature: Float = 6500f, val tint: Float = 0f)
    private fun camera(context: AdjustmentTransferContext): Resolved {
        var temperature = context.cameraTemperature
        var tint = context.cameraTint
        if (temperature == null || tint == null) {
            val resolved = context.cameraWhiteBalanceProvider?.invoke()
            if (resolved != null) {
                temperature = resolved.first
                tint = resolved.second
            }
        }
        if (temperature == null || tint == null || !temperature.isFinite() || !tint.isFinite() ||
            temperature !in 2000f..50000f || tint !in -150f..150f)
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "target camera white balance unavailable")
        return Resolved(false, nativeRound(temperature), nativeRound(tint))
    }
    private fun render(settings: EditSettings, context: AdjustmentTransferContext): Resolved {
        val effective = settings.effectiveFor(if (context.isRaw) PhotoInputKind.RAW else PhotoInputKind.RASTER)
        val calibration = if (context.isRaw && effective.isLegacyMasterRecipe && (effective.customWb || effective.tint * effective.strength != 0f)) {
            camera(context)
        } else null
        val values = settings.resetRenderValues(
            if (context.isRaw) PhotoInputKind.RAW else PhotoInputKind.RASTER,
            calibration?.temperature ?: context.cameraTemperature,
            calibration?.tint ?: context.cameraTint,
        ) ?: throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "target camera white balance unavailable")
        return Resolved(values.core[8] == 0f, values.core[9], values.core[10])
    }
    private fun representable(condition: Boolean, field: String = "color.white_balance") {
        if (!condition) throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, field)
    }
    private fun resolved(cameraMode: Boolean, temperature: Double?, tint: Double, relative: Boolean,
        recipe: AdjustmentRecipeContext?, context: AdjustmentTransferContext): Resolved {
        if (!context.isRaw) return Resolved(true)
        val tintFloat = tint.toFloat().canonicalZero()
        val offset = if (relative) tintFloat * (recipe?.strength?.toFloat()?.canonicalZero() ?: 1f) else tintFloat
        if (cameraMode && offset == 0f) return Resolved(true)
        val calibration = if (cameraMode || relative) camera(context) else null
        val finalTint = if (relative) calibration!!.tint + offset else offset
        representable(finalTint in -150f..150f, AdjustmentField.TINT.id)
        return Resolved(false, if (cameraMode) calibration!!.temperature else temperature!!.toFloat(), finalTint)
    }
    private fun applyResolved(desired: Resolved, original: EditSettings, context: AdjustmentTransferContext): EditSettings {
        if (desired.camera) return original.copy(customWb = false, temperature = 6500f, tint = 0f)
        var result = original.copy(customWb = true, temperature = desired.temperature)
        if (!result.isLegacyMasterRecipe) {
            result = result.copy(tint = desired.tint)
            representable(render(result, context) == desired)
            return result
        }
        val delta = desired.tint.toDouble() - camera(context).tint
        val scale = result.recipeScale.toDouble()
        representable(scale != 0.0 || delta == 0.0)
        val range = AdjustmentField.TINT.spec.androidModel.floatRange!!
        val initial = if (scale == 0.0) 0f else (delta / scale).toFloat()
        val solved = AdjustmentTransfer.solveScaledFloat(desired.tint.canonicalZero(), initial, range) { x ->
            render(result.copy(tint = x), context).tint.canonicalZero()
        }
        representable(solved != null)
        result = result.copy(tint = solved!!)
        val actual = render(result, context)
        representable(actual.camera == desired.camera && actual.temperature == desired.temperature)
        return result
    }

    fun apply(payload: AdjustmentPayload, target: EditSettings, original: EditSettings,
        context: AdjustmentTransferContext, fullRecipe: Boolean, contextChanged: Boolean): EditSettings {
        val srcLegacyRecipe = payload.source.recipe != null && !payload.source.recipe.stacksBase
        val selected = payload.fields.intersect(AdjustmentField.WHITE_BALANCE).toMutableSet()
        if (!payload.source.isRaw && context.isRaw) {
            val wbMode = payload[AdjustmentField.WHITE_BALANCE_MODE]?.text
            val relTemp = payload[AdjustmentField.TEMPERATURE]?.number
            val relTint = payload[AdjustmentField.TINT]?.number
            if (wbMode == "relative" || relTemp != null) {
                if (kotlin.math.abs((relTemp ?: 6500.0) - 6500.0) > 1e-6 || kotlin.math.abs(relTint ?: 0.0) > 1e-6) {
                    context.onTransferNotice?.invoke(AdjustmentTransferNotice.IGNORED_RELATIVE_WHITE_BALANCE)
                }
                selected.clear()
            } else if (!srcLegacyRecipe || AdjustmentField.TINT !in selected) {
                selected.clear()
            }
        }
        var result = original
        if (selected.isEmpty()) {
            if (target.isLegacyMasterRecipe && result.hasActiveRecipeOverlay) {
                return if (context.isRaw && target.customWb) {
                    result.copy(customWb = true, temperature = target.temperature, tint = 0f)
                } else {
                    result.copy(customWb = false, temperature = 6500f, tint = 0f)
                }
            }
            if (context.isRaw && contextChanged && (target.isLegacyMasterRecipe || result.isLegacyMasterRecipe) &&
                render(result, context) != render(target, context)
            ) {
                val desired = render(target, context)
                result = applyResolved(desired, result, context)
                if (!target.customWb && result.isLegacyMasterRecipe) {
                    val camera = result.copy(customWb = false, temperature = target.temperature)
                    if (render(camera, context) == desired) result = camera
                }
            }
            return result
        }
        if (!context.isRaw && payload.source.isRaw) {
            val recipe = payload.source.recipe
            val recipeTint = recipe?.id?.let { context.recipeTintDefaults[it]?.toDouble() }
            val legacyTint = if ((recipe?.settingsVersion ?: 5) <= 4) {
                recipe?.id?.let { context.recipeLegacyTintDefaults[it]?.toDouble() }
            } else null
            val payloadTint = payload[AdjustmentField.TINT]?.number
            val defaultRecipeTint = fullRecipe && ((recipeTint != null && payloadTint == recipeTint) ||
                (legacyTint != null && payloadTint == legacyTint))
            val neutral = selected.all { field -> when (field) {
                AdjustmentField.WHITE_BALANCE_MODE -> payload[field]?.text == "camera"
                AdjustmentField.TEMPERATURE -> payload[field] == AdjustmentValue.Null
                AdjustmentField.TINT -> if (!srcLegacyRecipe) payload[field] == AdjustmentValue.Null
                    else payload[field]?.number == 0.0 || defaultRecipeTint
                else -> false
            } }
            if (!neutral) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "color.white_balance")
            if (!fullRecipe) return result
        }
        val previousValues = AdjustmentTransferValues.values(target, context)
        if (!contextChanged && context.isRaw == payload.source.isRaw && AdjustmentTransfer.recipe(target) == payload.source.recipe &&
            selected.all { payload[it] == previousValues[it] }) return result
        val mode = payload[AdjustmentField.WHITE_BALANCE_MODE]?.text
        val temperature = payload[AdjustmentField.TEMPERATURE]
        val tint = payload[AdjustmentField.TINT]
        if (selected == AdjustmentField.WHITE_BALANCE) {
            if (!context.isRaw && !payload.source.isRaw) {
                val temp = temperature?.number?.toFloat()
                val t = tint?.number?.toFloat()
                return if (mode == "relative" && temp != null && t != null) {
                    result.copy(customWb = false, temperature = temp, tint = t)
                } else {
                    result.copy(customWb = false, temperature = 6500f, tint = 0f)
                }
            }
            val cameraMode = mode == "camera" || mode == "none" && payload.source.recipe != null
            val desired = resolved(cameraMode, temperature!!.number, tint!!.number ?: 0.0,
                srcLegacyRecipe || (mode == "camera" && srcLegacyRecipe), payload.source.recipe, context)
            if (fullRecipe) {
                result = result.copy(customWb = mode == "temperature", temperature = temperature.number?.toFloat() ?: 6500f,
                    tint = tint.number?.toFloat() ?: 0f)
                if (context.isRaw && render(result, context) != desired) {
                    result = applyResolved(desired, result, context)
                    if (cameraMode) result = result.copy(customWb = false)
                }
            } else if (context.isRaw) result = applyResolved(desired, result, context)
            return result
        }
        if (!context.isRaw) {
            if (payload.source.isRaw) return result
            if (mode == "none") {
                if (temperature?.number != null || tint?.number != null) {
                    throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "select white balance mode with temperature/tint")
                }
                return result.copy(customWb = false, temperature = 6500f, tint = 0f)
            }
            return result.copy(
                customWb = false,
                temperature = temperature?.number?.toFloat() ?: result.temperature,
                tint = tint?.number?.toFloat() ?: result.tint,
            )
        }
        val cameraMode = mode?.let { it != "temperature" } ?: !target.customWb
        if (temperature != null && if (cameraMode) temperature != AdjustmentValue.Null else temperature.number == null)
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "select white balance mode with temperature")
        if (tint != null && if (cameraMode) tint.number != null && !srcLegacyRecipe else tint == AdjustmentValue.Null)
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "select white balance mode with tint")
        val previous = render(target, context)
        val desired: Resolved
        if (cameraMode) {
            val offset = when {
                tint != null -> if (srcLegacyRecipe) (tint.number?.toFloat() ?: 0f).canonicalZero() * payload.source.recipe!!.strength.toFloat().canonicalZero() else 0f
                target.isLegacyMasterRecipe -> target.tint * target.recipeScale
                !target.customWb -> 0f
                else -> previous.tint - camera(context).tint
            }
            if (temperature == null && target.customWb) representable(previous.temperature == camera(context).temperature, "unselected white balance temperature")
            desired = if (offset == 0f) Resolved(true) else {
                val calibration = camera(context)
                val finalTint = if (tint == null && !target.isLegacyMasterRecipe && target.customWb) previous.tint else calibration.tint + offset
                representable(finalTint in -150f..150f, AdjustmentField.TINT.id)
                Resolved(false, calibration.temperature, finalTint)
            }
            if (!result.isLegacyMasterRecipe && offset != 0f && mode == null && !contextChanged)
                throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "select white balance mode with relative tint")
            if (!result.isLegacyMasterRecipe && offset != 0f && mode != null && tint == null)
                throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, "unselected white balance tint")
        } else {
            val fixedTemperature = temperature?.number?.toFloat() ?: if (previous.camera) camera(context).temperature else previous.temperature
            val fixedTint = tint?.number?.let { value ->
                val v = value.toFloat().canonicalZero()
                if (srcLegacyRecipe) camera(context).tint + v * payload.source.recipe!!.strength.toFloat().canonicalZero() else v
            } ?: if (previous.camera) camera(context).tint else previous.tint
            representable(fixedTint in -150f..150f, AdjustmentField.TINT.id)
            desired = Resolved(false, fixedTemperature, fixedTint)
        }
        result = applyResolved(desired, result, context)
        val solved = render(result, context)
        if (cameraMode && result.isLegacyMasterRecipe) result = result.copy(customWb = false)
        if (!contextChanged) result = result.copy(temperature = if (temperature == null) target.temperature else result.temperature,
            tint = if (tint == null) target.tint else result.tint, customWb = if (mode == null) target.customWb else result.customWb)
        representable(render(result, context) == solved)
        return result
    }
}
