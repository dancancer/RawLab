package com.rawlab.android.adjustments

import com.rawlab.android.settings.*
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

data class AdjustmentTransferContext(val identifier: String, val isRaw: Boolean,
    val availableLookIDs: Set<String> = emptySet(), val builtinLookIDs: Map<String, String> = emptyMap(),
    val cameraTemperature: Float? = null, val cameraTint: Float? = null, val defaultExposureMode: Int = 3,
    val hasUncommittedDraft: Boolean = false, val validateLens: ((LensSettings) -> Unit)? = null,
    val sourceSupportsCameraHDR: Boolean = false, val sourceIsProRAW: Boolean = false, val hdrLookDirectory: File? = null,
    val validateHDRCamera: ((EditSettings) -> Unit)? = null, val recipeTintDefaults: Map<String, Float> = emptyMap(),
    val recipeLegacyTintDefaults: Map<String, Float> = emptyMap(),
    val onTransferNotice: ((AdjustmentTransferNotice) -> Unit)? = null,
    val cameraWhiteBalanceProvider: (() -> Pair<Float, Float>?)? = null,
    val analogAvailable: Boolean = true,
    val defaultCaptureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(),
    val supportsCaptureSharpening: Boolean = isRaw && !sourceIsProRAW,
    val isX3f: Boolean = false) {
    val supportsHDRCameraDevelopment get() = isRaw && sourceSupportsCameraHDR && !sourceIsProRAW
}

object AdjustmentTransfer {
    fun previewCapture(scope: AdjustmentScope, settings: EditSettings, committed: EditSettings,
        context: AdjustmentTransferContext): AdjustmentPayload {
        if (!sameAdjustments(settings, committed, context.isRaw)) throw AdjustmentTransferException(AdjustmentFailure.DRAFT)
        return capture(scope, committed, context)
    }

    fun captureHDRBatch(settings: EditSettings, context: AdjustmentTransferContext, targetIsHDR: Boolean): AdjustmentPayload {
        require(settings.isHDREditing)
        val active = settings.synchronizeHDR()
        val hdr = requireNotNull(active.hdr)
        val values = hdrValues(active)
        val req = JSONObject()
            .put("is_hdr", true)
            .put("scope", "batch")
            .put("target_is_hdr", targetIsHDR)
            .put("identifier", context.identifier)
            .put("processing_version", active.processing.version)
            .put("hdr_processing_version", hdr.processingVersion)
            .put("values", DomainTransferNative.valuesJsonObject(values))
        return AdjustmentPayload.decode(DomainTransferNative.captureHdrBatchJson(req.toString()))
    }
    fun sameAdjustments(left: EditSettings, right: EditSettings, isRaw: Boolean): Boolean {
        if (left.isHDREditing || right.isHDREditing) {
            return left.synchronizeHDR() == right.synchronizeHDR()
        }
        val context = AdjustmentTransferContext("comparison", isRaw)
        val leftInputProfile = if (isRaw) left.inputProfile else null
        val rightInputProfile = if (isRaw) right.inputProfile else null
        return left.processing == right.processing && left.rawDetail == right.rawDetail &&
            left.effectiveCaptureSharpening == right.effectiveCaptureSharpening && leftInputProfile == rightInputProfile &&
            left.x3fMode == right.x3fMode && left.masterRecipeSettingsVersion == right.masterRecipeSettingsVersion &&
            left.activeRecipeOverlay == right.activeRecipeOverlay &&
            left.localMasks == right.localMasks && left.spotHeal == right.spotHeal &&
            AdjustmentTransferValues.values(left, context) == AdjustmentTransferValues.values(right, context)
    }
    fun capture(scope: AdjustmentScope, settings: EditSettings, context: AdjustmentTransferContext): AdjustmentPayload {
        if (context.analogAvailable || settings.isHDREditing) return captureAll(scope, settings, context)
        val limited = if (scope is AdjustmentScope.Custom)
            scope.copy(fields = AdjustmentField.withoutUnavailableAnalog(scope.fields, false)) else scope
        return withoutAnalog(captureAll(limited, settings, context))
    }

    private fun withoutAnalog(payload: AdjustmentPayload): AdjustmentPayload {
        if (payload.fields.none { it in AdjustmentField.ANALOG }) return payload
        val kept = payload.values.filterKeys { it !in AdjustmentField.ANALOG }
        if (kept.isEmpty() && payload.localMasks == null && payload.spotHeal == null && payload.captureSharpening == null)
            throw AdjustmentTransferException(AdjustmentFailure.EMPTY_SCOPE)
        return AdjustmentPayload(payload.source, kept, payload.localMasks, payload.spotHeal, payload.captureSharpening)
    }

    private fun resolveCapturedCaptureSharpening(
        scope: AdjustmentScope,
        settings: EditSettings,
        context: AdjustmentTransferContext,
    ): CaptureSharpeningSettings? {
        if (!scope.includeCaptureSharpening || !context.isRaw || !context.supportsCaptureSharpening || !settings.processing.supportsRawFrontEndV4) {
            return null
        }
        val cs = settings.effectiveCaptureSharpening.canonicalZeros()
        val isModifiedScope = scope is AdjustmentScope.Modified || (scope is AdjustmentScope.Full && scope.modifiedOnly)
        return if (isModifiedScope && cs == context.defaultCaptureSharpening.canonicalZeros()) null else cs
    }

    private fun captureAll(scope: AdjustmentScope, settings: EditSettings, context: AdjustmentTransferContext): AdjustmentPayload {
        if (context.hasUncommittedDraft) throw AdjustmentTransferException(AdjustmentFailure.DRAFT)
        if (settings.isHDREditing) {
            if (scope.includeMasks) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "local_masks")
            if (scope.includeHeal) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "spot_heal")
            if (scope.includeCaptureSharpening) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "capture_sharpening")
            return captureHDR(scope, settings.synchronizeHDR(), context)
        }
        val original = AdjustmentTransferValues.values(settings, context)
        val recipeCtx = recipe(settings)
        val capturedCs = resolveCapturedCaptureSharpening(scope, settings, context)
        if (scope is AdjustmentScope.Custom && scope.fields.isEmpty() && !scope.includeMasks && !scope.includeHeal) {
            if (capturedCs != null) {
                return AdjustmentPayload(
                    source = AdjustmentSource(context.identifier, context.isRaw, settings.processing.version, recipeCtx),
                    values = emptyMap(),
                    captureSharpening = capturedCs,
                )
            }
            throw AdjustmentTransferException(AdjustmentFailure.EMPTY_SCOPE)
        }
        val (scopeName, fieldIds) = when (scope) {
            AdjustmentScope.All -> "all" to null
            AdjustmentScope.Modified -> "modified" to null
            is AdjustmentScope.Full -> (if (scope.modifiedOnly) "modified" else "all") to null
            is AdjustmentScope.Custom -> {
                val filtered = scope.fields.filter { it in original }.ifEmpty { scope.fields }
                "custom" to JSONArray(filtered.map { it.id })
            }
        }
        val req = JSONObject()
            .put("is_hdr", false)
            .put("is_raw", context.isRaw)
            .put("identifier", context.identifier)
            .put("processing_version", settings.processing.version)
            .put("scope", scopeName)
            .put("values", DomainTransferNative.valuesJsonObject(original))
            .put("include_masks", scope.includeMasks)
            .put("include_heal", scope.includeHeal)
        if (scope.includeMasks) {
            req.put("local_masks", LocalMaskSpotHealJson.encodeLocalMasksJson(settings.localMasks))
        }
        if (scope.includeHeal) {
            req.put("spot_heal", LocalMaskSpotHealJson.encodeSpotHealJson(settings.spotHeal))
        }
        if (fieldIds != null) req.put("fields", fieldIds)
        if (recipeCtx != null) req.put("recipe", recipeCtx.toJson()) else req.put("recipe", JSONObject.NULL)
        val baselineWavelet = DenoiseSettings.baseline(
            settings.processing.version,
            if (context.isRaw) com.rawlab.android.format.PhotoInputKind.RAW else com.rawlab.android.format.PhotoInputKind.RASTER,
            context.isX3f,
            settings.isHDREditing,
        )
        val stripBaselineWavelet = scopeName == "modified" && baselineWavelet != DenoiseSettings() && settings.denoise == baselineWavelet
        val injectOffWavelet = scopeName == "modified" && baselineWavelet != DenoiseSettings() && settings.denoise == DenoiseSettings()
        val basePayload = try {
            AdjustmentPayload.decode(DomainTransferNative.captureTransferJson(req.toString()))
        } catch (error: AdjustmentTransferException) {
            if (error.reason == AdjustmentFailure.EMPTY_SCOPE && (capturedCs != null || injectOffWavelet)) {
                val injected = if (injectOffWavelet) {
                    mapOf(AdjustmentField.WAVELET_DENOISE to original.getValue(AdjustmentField.WAVELET_DENOISE))
                } else emptyMap()
                return AdjustmentPayload(
                    source = AdjustmentSource(context.identifier, context.isRaw, settings.processing.version, recipeCtx),
                    values = injected,
                    captureSharpening = capturedCs,
                )
            }
            throw error
        }
        val adjustedValues = when {
            stripBaselineWavelet -> basePayload.values - AdjustmentField.WAVELET_DENOISE
            injectOffWavelet && AdjustmentField.WAVELET_DENOISE !in basePayload.values ->
                basePayload.values + (AdjustmentField.WAVELET_DENOISE to original.getValue(AdjustmentField.WAVELET_DENOISE))
            else -> basePayload.values
        }
        if (adjustedValues.isEmpty() && basePayload.localMasks == null && basePayload.spotHeal == null && capturedCs == null) {
            throw AdjustmentTransferException(AdjustmentFailure.EMPTY_SCOPE)
        }
        return AdjustmentPayload(basePayload.source, adjustedValues, basePayload.localMasks, basePayload.spotHeal, capturedCs)
    }

    fun prepare(payload: AdjustmentPayload, target: EditSettings, context: AdjustmentTransferContext): EditSettings {
        val applied = if (context.analogAvailable || target.isHDREditing) payload else withoutAnalog(payload)
        return prepareUnfiltered(applied, target, context)
    }

    private fun prepareUnfiltered(payload: AdjustmentPayload, target: EditSettings, context: AdjustmentTransferContext): EditSettings {
        return try {
            if (context.hasUncommittedDraft) throw AdjustmentTransferException(AdjustmentFailure.DRAFT)
            if (target.isHDREditing) prepareHDR(payload, target, context) else {
                val legacy = if (payload.source.isHDR) {
                    payload.validate()
                    AdjustmentPayload.decode(DomainTransferNative.hdrLegacyPayloadJson(payload.encodeWithoutCaptureSharpening()))
                } else payload
                prepareChecked(legacy, target, context)
            }
        } catch (error: AdjustmentTransferException) { throw error }
          catch (error: IllegalArgumentException) { throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, error.message.orEmpty()) }
    }

    private fun prepareChecked(payload: AdjustmentPayload, target: EditSettings, context: AdjustmentTransferContext): EditSettings {
        if (context.hasUncommittedDraft) throw AdjustmentTransferException(AdjustmentFailure.DRAFT)
        payload.validate()
        val originalValues = AdjustmentTransferValues.values(target, context)
        val targetRecipe = recipe(target)
        val targetDoc = JSONObject()
            .put("kind", if (context.isRaw) "sdr_raw" else "sdr_raster")
            .put("platform", "android")
            .put("processing_version", target.processing.version)
            .put("has_uncommitted_draft", context.hasUncommittedDraft)
            .put("supports_raw_denoise", false)
            .put("supports_ai_denoise", false)
            .put("ai_denoise_enabled", false)
            .put("lens_valid", true)
            .put("values", DomainTransferNative.valuesJsonObject(originalValues))
        if (context.availableLookIDs.isNotEmpty() || payload[AdjustmentField.LOOK] != null) {
            targetDoc.put("available_looks", JSONArray(context.availableLookIDs.toList()))
        }
        val camTemp = context.cameraTemperature
        val camTint = context.cameraTint
        if (camTemp != null && camTint != null && camTemp.isFinite() && camTint.isFinite()) {
            targetDoc.put("as_shot_wb", JSONArray().put(camTemp.toDouble()).put(camTint.toDouble()))
        }
        if (targetRecipe != null) {
            val lookObj = payload[AdjustmentField.LOOK]?.objectValue
            val keepsRecipeContext = lookObj == null ||
                (lookObj["kind"]?.text == "recipe" &&
                    payload.fields.containsAll(AdjustmentField.recipeDependencies(payload.source.recipe?.settingsVersion ?: 3)))
            val seedStrength = payload.source.recipe
                ?.takeIf { it.strength.toFloat() == target.strength && keepsRecipeContext }
                ?.strength
                ?: targetRecipe.strength
            val seedValues = originalValues.toMutableMap().apply {
                put(AdjustmentField.STRENGTH, AdjustmentValue.Number(seedStrength))
            }
            targetDoc.put(
                "seed_payload",
                JSONObject()
                    .put("payload_version", 1)
                    .put("scope_version", 1)
                    .put(
                        "source",
                        JSONObject()
                            .put("identifier", "target:${context.identifier}")
                            .put("is_raw", context.isRaw)
                            .put("processing_version", target.processing.version)
                            .put("recipe", targetRecipe.copy(strength = seedStrength).toJson()),
                    )
                    .put("values", DomainTransferNative.valuesJsonObject(seedValues)),
            )
        }
        val anyLensEnabledAfter =
            (payload[AdjustmentField.LENS_DISTORTION]?.boolean ?: target.lens.distortion) ||
                (payload[AdjustmentField.LENS_TCA]?.boolean ?: target.lens.tca) ||
                (payload[AdjustmentField.LENS_VIGNETTING]?.boolean ?: target.lens.vignetting)
        val nativePayload = if (
            !anyLensEnabledAfter &&
            payload[AdjustmentField.LENS_PROFILE]?.text == "__rawlab_manual_selection_required__"
        ) {
            AdjustmentPayload(
                source = payload.source,
                values = payload.values.toMutableMap().apply { put(AdjustmentField.LENS_PROFILE, AdjustmentValue.Null) },
                localMasks = payload.localMasks,
                spotHeal = payload.spotHeal,
                captureSharpening = payload.captureSharpening,
            )
        } else {
            payload
        }
        if (nativePayload.values.isNotEmpty() || nativePayload.localMasks != null || nativePayload.spotHeal != null) {
            val resJson = DomainTransferNative.prepareTransferJson(nativePayload.encodeWithoutCaptureSharpening(), targetDoc.toString())
            val noticesArr = JSONObject(resJson).optJSONArray("notices")
            for (i in 0 until (noticesArr?.length() ?: 0)) {
                val fixtureId = noticesArr!!.optString(i)
                AdjustmentTransferNotice.entries.firstOrNull { it.fixtureId == fixtureId }?.let { context.onTransferNotice?.invoke(it) }
            }
        }
        var result = target
        val before = effectiveNumbers(target)
        val selected = payload.fields
        var fullRecipe = false
        payload[AdjustmentField.LOOK]?.objectValue?.let { look ->
            val kind = look["kind"]!!.text!!; val id = look["id"]!!.text
            val lookup = when (kind) { "recipe_lut" -> "recipe:$id"; "managed" -> id!!; else -> "$kind:${id.orEmpty()}" }
            if (kind != "neutral" && lookup !in context.availableLookIDs) throw AdjustmentTransferException(AdjustmentFailure.MISSING_LOOK, lookup)
            val sourceRecipeVersion = payload.source.recipe?.settingsVersion ?: 3
            fullRecipe = kind == "recipe" && selected.containsAll(AdjustmentField.recipeDependencies(sourceRecipeVersion))
            result = if (fullRecipe) result.copy(
                recipeID = id, film = "neutral",
                masterRecipeSettingsVersion = payload.source.recipe!!.settingsVersion,
                recipeOverlay = payload.source.recipe.overlay,
            ) else result.copy(recipeID = null, recipeOverlay = null, masterRecipeSettingsVersion = 3, film = when (kind) {
                "neutral" -> "neutral"
                "recipe" -> if (sourceRecipeVersion >= 5) "neutral" else "recipe-lut:$id"
                "recipe_lut" -> "recipe-lut:$id"
                "managed" -> id!!
                else -> context.builtinLookIDs[id] ?: throw AdjustmentTransferException(AdjustmentFailure.MISSING_LOOK, lookup)
            })
        }
        payload[AdjustmentField.STRENGTH]?.number?.let { result = result.copy(strength = it.toFloat()) }
        val contextChanged = result.recipeID != target.recipeID || result.recipeScale != target.recipeScale ||
            result.masterRecipeSettingsVersion != target.masterRecipeSettingsVersion ||
            result.activeRecipeOverlay != target.activeRecipeOverlay
        val legacyToV6 = target.isLegacyMasterRecipe && result.hasActiveRecipeOverlay
        val numericFields = AdjustmentTransferValues.scalars - AdjustmentField.STRENGTH +
            AdjustmentField.entries.filter { it.hslLocation != null }
        fun expected(field: AdjustmentField): Float {
            val value = payload[field]?.number ?: return before[field]!!
            if (!contextChanged && context.isRaw == payload.source.isRaw && recipe(target) == payload.source.recipe &&
                payload[field] == originalValues[field]) return before[field]!!
            return nativeSourceEffective(value, field, payload.source.recipe)
        }
        val solvedEffective = hashMapOf<AdjustmentField, Float>()
        for (field in numericFields) {
            val value = payload[field]?.number
            if (value != null) {
                if (fullRecipe) {
                    result = AdjustmentTransferValues.setLogical(result, field, value)
                } else {
                    result = assignEffective(result, field, expected(field))
                    solvedEffective[field] = effectiveNumbers(result)[field]!!
                }
            } else if (legacyToV6 && field in AdjustmentField.BASE_OVERLAY_SCALARS) {
                result = AdjustmentTransferValues.setLogical(result, field, 0.0)
                solvedEffective[field] = 0f
            } else if (contextChanged && effectiveNumbers(result)[field] != before[field]) {
                result = assignEffective(result, field, before[field]!!)
                solvedEffective[field] = effectiveNumbers(result)[field]!!
            }
        }
        for (field in numericFields) if (field !in solvedEffective && effectiveNumbers(result)[field] != expected(field)) {
            result = assignEffective(result, field, expected(field))
            solvedEffective[field] = effectiveNumbers(result)[field]!!
        }
        result = AdjustmentTransferWB.apply(payload, target, result, context.copy(onTransferNotice = null), fullRecipe, contextChanged)
        payload[AdjustmentField.EXPOSURE_MODE]?.text?.let { mode ->
            if (payload.source.isRaw || !context.isRaw) {
                result = result.copy(exposureMode = resolveTransferredExposureMode(mode, result.exposureMode, context.isRaw))
            }
        }
        result = AdjustmentTransferValues.applyObjects(payload, result, context.copy(onTransferNotice = null), fullRecipe)
        result = AdjustmentTransferRefinement.apply(payload, target, result, fullRecipe)
        val actual = effectiveNumbers(result)
        for (field in numericFields) {
            if (actual[field] != (solvedEffective[field] ?: expected(field))) {
                throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, field.id)
            }
        }
        payload.localMasks?.let { result = result.copy(localMasks = it.canonicalZeros()) }
        payload.spotHeal?.let { result = result.copy(spotHeal = it.canonicalZeros()) }
        result = applyCaptureSharpeningTransfer(payload, result, context.isRaw && context.supportsCaptureSharpening)
        return if (AdjustmentTransferValues.values(result, context) == originalValues &&
            result.masterRecipeSettingsVersion == target.masterRecipeSettingsVersion &&
            result.activeRecipeOverlay == target.activeRecipeOverlay &&
            result.localMasks == target.localMasks &&
            result.spotHeal == target.spotHeal &&
            result.effectiveCaptureSharpening == target.effectiveCaptureSharpening) target else result
    }

    private fun resolveTransferredExposureMode(sourceMode: String, targetMode: Int, targetIsRaw: Boolean): Int = when {
        !targetIsRaw -> 2
        sourceMode == "preview" || sourceMode == "preview_display" -> if (targetMode == 1 || targetMode == 3) targetMode else 3
        else -> listOf("scene", "preview", "sensor", "preview_display").indexOf(sourceMode)
    }

    private fun applyCaptureSharpeningTransfer(
        payload: AdjustmentPayload,
        current: EditSettings,
        targetEligibleRaw: Boolean,
    ): EditSettings {
        val incoming = payload.captureSharpening ?: return current
        if (!targetEligibleRaw || !current.processing.supportsRawFrontEndV4) return current
        return current.withCaptureSharpening(incoming)
    }

    internal fun recipe(settings: EditSettings) = settings.recipeID?.let {
        val ov = settings.activeRecipeOverlay
        val ver = if (ov != null) maxOf(settings.masterRecipeSettingsVersion, 6)
        else settings.masterRecipeSettingsVersion.coerceAtMost(5)
        AdjustmentRecipeContext(it, settings.strength.toDouble(), ver, ov)
    }
    fun effectiveNumbers(s: EditSettings): Map<AdjustmentField, Float> = buildMap {
        put(AdjustmentField.STRENGTH, s.strength); put(AdjustmentField.EXPOSURE, s.exposure * s.legacyRecipeBaseScale)
        put(AdjustmentField.CONTRAST, if (s.recipeScale == 1f) s.contrast else 1f + (s.contrast - 1f) * s.recipeScale); put(AdjustmentField.HIGHLIGHTS, s.highlights * s.legacyRecipeBaseScale)
        put(AdjustmentField.SHADOWS, s.shadows * s.legacyRecipeBaseScale); put(AdjustmentField.S_CURVE, (s.toneCurve * s.refinementScale).coerceIn(-1f, 1f))
        put(AdjustmentField.SATURATION, if (s.recipeScale == 1f) s.saturation else 1f + (s.saturation - 1f) * s.recipeScale); put(AdjustmentField.SHARPENING, s.sharpening)
        put(AdjustmentField.BLACK_POINT, s.renderBlackPoint); put(AdjustmentField.WHITE_POINT, s.renderWhitePoint)
        put(AdjustmentField.VIBRANCE, s.renderVibrance)
        put(AdjustmentField.CLARITY, s.renderClarity)
        put(AdjustmentField.DEHAZE, s.renderDehaze)
        put(AdjustmentField.TEXTURE, s.renderTexture)
        with(s.renderCalibration) {
            put(AdjustmentField.CALIBRATION_SHADOW_TINT, shadowTint)
            put(AdjustmentField.CALIBRATION_RED_HUE, redHue)
            put(AdjustmentField.CALIBRATION_RED_SATURATION, redSaturation)
            put(AdjustmentField.CALIBRATION_GREEN_HUE, greenHue)
            put(AdjustmentField.CALIBRATION_GREEN_SATURATION, greenSaturation)
            put(AdjustmentField.CALIBRATION_BLUE_HUE, blueHue)
            put(AdjustmentField.CALIBRATION_BLUE_SATURATION, blueSaturation)
        }
        put(AdjustmentField.HALATION_AMOUNT, s.renderFilmOptics.halationAmount)
        put(AdjustmentField.BLOOM_AMOUNT, s.renderFilmOptics.bloomAmount)
        put(AdjustmentField.GRAIN_AMOUNT, s.renderEffects.grainAmount)
        for (field in AdjustmentField.entries) field.hslLocation?.let { (axis, channel) -> put(field, s.renderHsl.value(axis, channel)) }
    }.mapValues { it.value.canonicalZero() }
    internal fun nativeSourceEffective(value: Double, field: AdjustmentField, recipe: AdjustmentRecipeContext?): Float {
        val v = value.toFloat().canonicalZero()
        if (recipe?.stacksBase == true && field in AdjustmentField.BASE_OVERLAY_SCALARS) return v
        val scale = (recipe?.strength?.toFloat() ?: 1f).canonicalZero()
        if (field.hslLocation != null) return (v * if ((recipe?.settingsVersion ?: 2) >= 3) scale else 1f).coerceIn(-100f, 100f).canonicalZero()
        if (field == AdjustmentField.CONTRAST || field == AdjustmentField.SATURATION)
            return (if (scale == 1f) v else 1f + (v - 1f) * scale).canonicalZero()
        if ((recipe?.settingsVersion ?: 3) >= 4 && field in AdjustmentField.REFINEMENT_SCALARS) {
            val limit = if (field == AdjustmentField.S_CURVE) 1f else 100f
            return (v * scale).coerceIn(-limit, limit).canonicalZero()
        }
        if ((recipe?.settingsVersion ?: 3) >= 5 && field in AdjustmentField.V5_REFINEMENT_SCALARS) {
            val lo = if (field in AdjustmentField.V5_UNSIGNED_SCALARS) 0f else -100f
            return (v * scale).coerceIn(lo, 100f).canonicalZero()
        }
        return (if (field in AdjustmentTransferValues.scaled) v * scale else v).canonicalZero()
    }
    private fun floatOrdinal(value: Float): Long {
        val bits = value.canonicalZero().toRawBits()
        return if (bits >= 0) bits.toLong() else -(bits and 0x7fffffff).toLong()
    }
    private fun ordinalToFloat(ordinal: Long): Float =
        Float.fromBits(if (ordinal >= 0L) ordinal.toInt() else ((-ordinal).toInt() or Int.MIN_VALUE)).canonicalZero()
    internal fun solveScaledFloat(
        wanted: Float,
        initial: Float,
        range: ClosedFloatingPointRange<Float>,
        render: (Float) -> Float,
    ): Float? {
        val clamped = initial.coerceIn(range.start, range.endInclusive).canonicalZero()
        val r0 = render(clamped)
        if (r0 == wanted) return clamped
        val down = Math.nextDown(clamped).takeIf { it >= range.start }?.canonicalZero()
        val rDown = down?.let(render)
        if (rDown == wanted) return down
        val up = Math.nextUp(clamped).takeIf { it <= range.endInclusive }?.canonicalZero()
        val rUp = up?.let(render)
        if (rUp == wanted) return up
        val lo: Float
        val hi: Float
        val rLo: Float
        val rHi: Float
        when {
            down != null && rDown!! < wanted && wanted < r0 -> {
                lo = down; rLo = rDown; hi = clamped; rHi = r0
            }
            up != null && r0 < wanted && wanted < rUp!! -> {
                lo = clamped; rLo = r0; hi = up; rHi = rUp
            }
            r0 < wanted -> {
                val rMax = render(range.endInclusive)
                if (wanted > rMax) return null
                if (wanted == rMax) return range.endInclusive.canonicalZero()
                var a = floatOrdinal(clamped)
                var b = floatOrdinal(range.endInclusive)
                while (a + 1L < b) {
                    val mid = (a + b) / 2L
                    if (render(ordinalToFloat(mid)) < wanted) a = mid else b = mid
                }
                lo = ordinalToFloat(a); hi = ordinalToFloat(b)
                rLo = render(lo); rHi = render(hi)
                if (rHi == wanted) return hi
            }
            else -> {
                val rMin = render(range.start)
                if (wanted < rMin) return null
                if (wanted == rMin) return range.start.canonicalZero()
                var a = floatOrdinal(range.start)
                var b = floatOrdinal(clamped)
                while (a + 1L < b) {
                    val mid = (a + b) / 2L
                    if (render(ordinalToFloat(mid)) <= wanted) a = mid else b = mid
                }
                lo = ordinalToFloat(a); hi = ordinalToFloat(b)
                rLo = render(lo); rHi = render(hi)
                if (rLo == wanted) return lo
            }
        }
        if (!(rLo < wanted && wanted < rHi)) return null
        val dLo = kotlin.math.abs(rLo.toDouble() - wanted.toDouble())
        val dHi = kotlin.math.abs(rHi.toDouble() - wanted.toDouble())
        return when {
            dLo < dHi -> if (r0 == rLo) clamped else lo
            dHi < dLo -> if (r0 == rHi) clamped else hi
            r0 == rLo || r0 == rHi -> clamped
            else -> lo
        }.canonicalZero()
    }
    private fun assignEffective(settings: EditSettings, field: AdjustmentField, value: Float): EditSettings {
        val scaled = settings.recipeID != null && (
            (field in AdjustmentField.BASE_OVERLAY_SCALARS && settings.isLegacyMasterRecipe) ||
            field == AdjustmentField.CONTRAST || field == AdjustmentField.SATURATION ||
            field.hslLocation != null && settings.masterRecipeSettingsVersion >= 3 ||
            settings.masterRecipeSettingsVersion >= 4 && field in AdjustmentField.REFINEMENT_SCALARS ||
            settings.masterRecipeSettingsVersion >= 5 && field in AdjustmentField.V5_REFINEMENT_SCALARS)
        val identity = if (field == AdjustmentField.CONTRAST || field == AdjustmentField.SATURATION) 1.0 else 0.0
        val scale = settings.recipeScale.toDouble()
        if (scaled && scale == 0.0 && value.toDouble() != identity) throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, field.id)
        val logical = if (!scaled) value.toDouble() else if (scale == 0.0) identity else identity + (value - identity) / scale
        val range = field.spec.androidModel.floatRange
        val clamped = if (range != null) logical.toFloat().coerceIn(range.start, range.endInclusive) else logical.toFloat()
        if (!scaled || range == null) {
            val candidate = runCatching { AdjustmentTransferValues.setLogical(settings, field, clamped.toDouble()) }.getOrNull()
            if (candidate != null && effectiveNumbers(candidate)[field] == value) return candidate
            val native = candidate?.let { AdjustmentTransferValues.logical(it, field).toFloat() } ?: clamped
            for (neighbor in listOf(Math.nextDown(native), Math.nextUp(native))) {
                val alternative = runCatching { AdjustmentTransferValues.setLogical(settings, field, neighbor.toDouble()) }.getOrNull()
                if (alternative != null && effectiveNumbers(alternative)[field] == value) return alternative
            }
            throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, field.id)
        }
        val solved = solveScaledFloat(value.canonicalZero(), clamped, range) { x ->
            effectiveNumbers(AdjustmentTransferValues.setLogical(settings, field, x.toDouble()))[field]!!
        } ?: throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, field.id)
        return AdjustmentTransferValues.setLogical(settings, field, solved.toDouble())
    }

    private fun captureHDR(scope: AdjustmentScope, settings: EditSettings, context: AdjustmentTransferContext): AdjustmentPayload {
        if (context.isRaw && !context.sourceSupportsCameraHDR) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "hdr.source")
        settings.requireHDRDecodeVersion(context.sourceIsProRAW)
        val values = hdrValues(settings).toMutableMap()
        val defaults = hdrValues(EditSettings().withHDRMode(true, true)).toMutableMap()
        val hdr = requireNotNull(settings.hdr)
        val version = hdr.processingVersion
        val camera = AdjustmentField.HDR_CAMERA_DEVELOPMENT
        val allowed = AdjustmentField.hdrTransferFields(context.supportsHDRCameraDevelopment)
        if (context.supportsHDRCameraDevelopment) {
            values[camera] = cameraValue(hdr.cameraSettings)
            defaults[camera] = cameraValue(HDRCameraDevelopmentSettings())
        }
        val selected = when (scope) {
            AdjustmentScope.All -> if (values[camera] != defaults[camera]) AdjustmentField.hdrSupported(version) + camera
                else AdjustmentField.hdrSupported(version)
            AdjustmentScope.Modified -> (allowed - AdjustmentField.HDR_GEOMETRY)
                .filterTo(linkedSetOf()) { values[it] != defaults[it] }
            is AdjustmentScope.Full -> if (scope.modifiedOnly) {
                (allowed - AdjustmentField.HDR_GEOMETRY).filterTo(linkedSetOf()) { values[it] != defaults[it] }
            } else {
                if (values[camera] != defaults[camera]) AdjustmentField.hdrSupported(version) + camera
                else AdjustmentField.hdrSupported(version)
            }
            is AdjustmentScope.Custom -> scope.fields
        }
        if (selected.isEmpty()) {
            throw AdjustmentTransferException(AdjustmentFailure.EMPTY_SCOPE)
        }
        if (!allowed.containsAll(selected))
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "hdr.fields")
        val requiredVersion = when {
            selected.any { it in AdjustmentField.HDR_V9_TONE_EXTENSIONS || it in AdjustmentField.HDR_V9_COLOR_EXTENSIONS } -> 9
            AdjustmentField.HDR_LOOK in selected -> 7
            selected.any { it in AdjustmentField.HDR_DETAIL } -> 6
            selected.any { it in AdjustmentField.HDR_EFFECTS } -> 5
            selected.any { it.isHDRRendition } -> 4
            selected.any { it in AdjustmentField.HDR_COLOR } -> 3
            selected.any { it in AdjustmentField.HDR_TONE } -> 2
            else -> 1
        }
        val req = JSONObject()
            .put("is_hdr", true)
            .put("is_raw", false)
            .put("camera_raw", context.supportsHDRCameraDevelopment)
            .put("identifier", context.identifier)
            .put("processing_version", settings.processing.version)
            .put("hdr_processing_version", maxOf(version, requiredVersion))
            .put("scope", "custom")
            .put("fields", JSONArray(selected.map { it.id }))
            .put("values", DomainTransferNative.valuesJsonObject(values))
        return AdjustmentPayload.decode(DomainTransferNative.captureTransferJson(req.toString()))
    }

    private fun prepareHDR(payload: AdjustmentPayload, target: EditSettings, context: AdjustmentTransferContext): EditSettings {
        if (!target.isHDREditing || context.isRaw && !context.sourceSupportsCameraHDR) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "hdr.target")
        if (payload.localMasks != null) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "local_masks")
        if (payload.spotHeal != null) throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "spot_heal")
        target.requireHDRDecodeVersion(context.sourceIsProRAW)
        payload.validate()
        val currentHdr = requireNotNull(target.synchronizeHDR().hdr)
        val targetDoc = JSONObject()
            .put("kind", "hdr")
            .put("platform", "android")
            .put("hdr_processing_version", maxOf(currentHdr.processingVersion, 10))
            .put("camera_raw", context.supportsHDRCameraDevelopment)
            .put("values", DomainTransferNative.valuesJsonObject(hdrValues(target.synchronizeHDR())))
        if (payload.values.isNotEmpty()) {
            DomainTransferNative.prepareHdrTransferJson(
                payload.encodeWithoutCaptureSharpening(),
                targetDoc.toString(),
                context.supportsHDRCameraDevelopment,
            )
        }
        if(!AdjustmentField.hdrTransferFields(context.supportsHDRCameraDevelopment).containsAll(payload.fields))
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE,"hdr.fields")
        if(!payload.source.isHDR && payload.fields.any {it in AdjustmentField.HDR_TONE || it in AdjustmentField.HDR_V9_TONE_EXTENSIONS})
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE,"hdr.tone")
        if(!payload.source.isHDR && payload.fields.any {it in AdjustmentField.HDR_COLOR || it in AdjustmentField.HDR_V9_COLOR_EXTENSIONS})
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE,"hdr.color")
        if(!payload.source.isHDR && payload.fields.any {it in AdjustmentField.HDR_EFFECTS})
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE,"hdr.effects")
        if(!payload.source.isHDR && payload.fields.any {it in AdjustmentField.HDR_DETAIL})
            throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE,"hdr.detail")
        var result = target.synchronizeHDR()
        var hdr = result.hdr ?: throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "hdr.target")
        fun number(field: AdjustmentField): Double? = payload[field]?.number
        val recipeStrength = payload.source.recipe?.strength
        val srcStacksBase = payload.source.recipe?.stacksBase == true
        fun scaled(field: AdjustmentField): Double? = number(field)?.let { raw ->
            if (recipeStrength != null && recipeStrength != 1.0 && field in AdjustmentTransferValues.scaled &&
                !(srcStacksBase && field in AdjustmentField.BASE_OVERLAY_SCALARS)
            ) {
                if (field == AdjustmentField.CONTRAST || field == AdjustmentField.SATURATION)
                    1.0 + (raw - 1.0) * recipeStrength
                else raw * recipeStrength
            } else raw
        }
        scaled(AdjustmentField.EXPOSURE)?.let { result = result.copy(exposure = it.toFloat()); hdr = hdr.copy(exposure = it.toFloat()) }
        scaled(AdjustmentField.CONTRAST)?.let { result = result.copy(contrast = it.toFloat()); hdr = hdr.copy(contrast = ((it - 1) * 100).toFloat()) }
        scaled(AdjustmentField.HIGHLIGHTS)?.let { result = result.copy(highlights = it.toFloat().canonicalZero()); hdr = hdr.copy(highlights = (-it * 100).toFloat().canonicalZero()) }
        scaled(AdjustmentField.SHADOWS)?.let { result = result.copy(shadows = it.toFloat()); hdr = hdr.copy(shadows = (it * 100).toFloat()) }
        scaled(AdjustmentField.SATURATION)?.let { result = result.copy(saturation = it.toFloat()); hdr = hdr.copy(saturation = ((it - 1) * 100).toFloat()) }
        number(AdjustmentField.HDR_TEMPERATURE)?.let { result = result.copy(temperature = it.toFloat()); hdr = hdr.copy(temperature = it.toFloat()) }
        number(AdjustmentField.HDR_TINT)?.let { result = result.copy(tint = it.toFloat()); hdr = hdr.copy(tint = it.toFloat()) }
        var geometry = result.geometry
        number(AdjustmentField.CROP_X)?.let { geometry = geometry.copy(cropX = it.toFloat()) }
        number(AdjustmentField.CROP_Y)?.let { geometry = geometry.copy(cropY = it.toFloat()) }
        number(AdjustmentField.CROP_WIDTH)?.let { geometry = geometry.copy(cropWidth = it.toFloat()) }
        number(AdjustmentField.CROP_HEIGHT)?.let { geometry = geometry.copy(cropHeight = it.toFloat()) }
        number(AdjustmentField.QUARTER_TURNS)?.let { geometry = geometry.copy(quarterTurns = it.toInt()) }
        payload[AdjustmentField.FLIP_HORIZONTAL]?.boolean?.let { geometry = geometry.copy(flipHorizontal = it) }
        payload[AdjustmentField.FLIP_VERTICAL]?.boolean?.let { geometry = geometry.copy(flipVertical = it) }
        number(AdjustmentField.STRAIGHTEN)?.let { geometry = geometry.copy(straightenDegrees = it.toFloat()) }
        number(AdjustmentField.PERSPECTIVE_HORIZONTAL)?.let { geometry = geometry.copy(perspectiveHorizontal = it.toFloat()) }
        number(AdjustmentField.PERSPECTIVE_VERTICAL)?.let { geometry = geometry.copy(perspectiveVertical = it.toFloat()) }
        val tone = hdr.toneSettings
        val parsedCurve = payload[AdjustmentField.CURVE]?.let { AdjustmentPayload.curve(it) }
        val nextApplyToLuminosity = payload[AdjustmentField.CURVE_APPLY_TO_LUMINOSITY]?.boolean ?: tone.curve.applyToLuminosity
        val nextParametric = payload[AdjustmentField.CURVE_PARAMETRIC]?.let { AdjustmentPayload.parametricCurve(it) } ?: tone.curve.parametric
        val nextCurve = ToneCurveSettings(
            parsedCurve?.mode ?: tone.curve.mode,
            parsedCurve?.points ?: tone.curve.points,
            parsedCurve?.channels ?: tone.curve.channels,
            nextApplyToLuminosity,
            nextParametric,
        )
        val nextTone = tone.copy(blackPoint = number(AdjustmentField.BLACK_POINT)?.toFloat() ?: tone.blackPoint,
            whitePoint = number(AdjustmentField.WHITE_POINT)?.toFloat() ?: tone.whitePoint,
            curveStrength = number(AdjustmentField.S_CURVE)?.let { (it * 100).toFloat() } ?: tone.curveStrength,
            curve = nextCurve)
        var color = hdr.colorSettings
        number(AdjustmentField.VIBRANCE)?.let { color = color.copy(vibrance = it.toFloat().canonicalZero()) }
        for (field in payload.fields) {
            field.hslLocation?.let { (axis, channel) ->
                color = color.copy(hsl = color.hsl.withValue(axis, channel, requireNotNull(number(field)).toFloat()))
            }
            field.gradingZone?.let { zone ->
                val wheel = requireNotNull(payload[field]?.objectValue)
                color = color.copy(grading = color.grading.with(zone, ColorGradingWheel.fromNumbers(
                    requireNotNull(wheel["hue"]?.number), requireNotNull(wheel["saturation"]?.number),
                    wheel["luminance"]?.number ?: 0.0)))
            }
        }
        payload[AdjustmentField.GRADING_GLOBAL]?.objectValue?.let { wheel ->
            color = color.copy(grading = color.grading.copy(global = ColorGradingWheel.fromNumbers(
                requireNotNull(wheel["hue"]?.number), requireNotNull(wheel["saturation"]?.number),
                wheel["luminance"]?.number ?: 0.0)))
        }
        number(AdjustmentField.GRADING_BLENDING)?.let { color = color.copy(grading = color.grading.copy(blending = it.toFloat().canonicalZero())) }
        number(AdjustmentField.GRADING_BALANCE)?.let { color = color.copy(grading = color.grading.copy(balance = it.toFloat().canonicalZero())) }
        val rendition = hdr.renditionSettings
        val nextRendition = rendition.copy(
            peakLimitEV = number(AdjustmentField.HDR_PEAK_LIMIT)?.toFloat()?.canonicalZero() ?: rendition.peakLimitEV,
            sdrExposureEV = number(AdjustmentField.HDR_SDR_EXPOSURE)?.toFloat()?.canonicalZero() ?: rendition.sdrExposureEV,
            sdrContrast = number(AdjustmentField.HDR_SDR_CONTRAST)?.toFloat()?.canonicalZero() ?: rendition.sdrContrast,
            sdrSaturation = number(AdjustmentField.HDR_SDR_SATURATION)?.toFloat()?.canonicalZero() ?: rendition.sdrSaturation)
        val fx = hdr.effectSettings
        val effects = fx.copy(
            vignetteAmount = number(AdjustmentField.VIGNETTE_AMOUNT)?.toFloat()?.canonicalZero() ?: fx.vignetteAmount,
            vignetteMidpoint = number(AdjustmentField.VIGNETTE_MIDPOINT)?.toFloat()?.canonicalZero() ?: fx.vignetteMidpoint,
            vignetteRoundness = number(AdjustmentField.VIGNETTE_ROUNDNESS)?.toFloat()?.canonicalZero() ?: fx.vignetteRoundness,
            vignetteFeather = number(AdjustmentField.VIGNETTE_FEATHER)?.toFloat()?.canonicalZero() ?: fx.vignetteFeather,
            vignetteHighlights = number(AdjustmentField.VIGNETTE_HIGHLIGHTS)?.toFloat()?.canonicalZero() ?: fx.vignetteHighlights,
            grainAmount = number(AdjustmentField.GRAIN_AMOUNT)?.toFloat()?.canonicalZero() ?: fx.grainAmount,
            grainSize = number(AdjustmentField.GRAIN_SIZE)?.toFloat()?.canonicalZero() ?: fx.grainSize,
            grainRoughness = number(AdjustmentField.GRAIN_ROUGHNESS)?.toFloat()?.canonicalZero() ?: fx.grainRoughness)
        val detail = hdr.detailSettings
        val nextDetail = detail.copy(
            sharpening = number(AdjustmentField.SHARPENING)?.toFloat()?.canonicalZero() ?: detail.sharpening,
            clarity = number(AdjustmentField.CLARITY)?.let { (it / 100).toFloat().canonicalZero() } ?: detail.clarity,
            dehaze = number(AdjustmentField.DEHAZE)?.let { (it / 100).toFloat().canonicalZero() } ?: detail.dehaze,
            denoise = number(AdjustmentField.POST_RGB_DENOISE)?.toFloat()?.canonicalZero() ?: detail.denoise)
        val look = payload[AdjustmentField.HDR_LOOK]?.hdrLook() ?: hdr.lookSettings
        if (!look.assetIsAvailable(context.hdrLookDirectory))
            throw AdjustmentTransferException(AdjustmentFailure.MISSING_LOOK, look.name ?: "HDR LUT")
        var editedHDR = hdr.withTone(nextTone).withColor(color).withRendition(nextRendition).withEffects(effects)
            .withDetail(nextDetail).withLook(look).copy(geometry = geometry)
        val camera = payload[AdjustmentField.HDR_CAMERA_DEVELOPMENT]?.hdrCameraDevelopment()
        if (camera != null) {
            val old = hdr.cameraSettings
            editedHDR = editedHDR.withCameraDevelopment(old.copy(customWhiteBalance = camera.customWhiteBalance,
                temperature = camera.temperature, tint = camera.tint, sensorExposure = camera.sensorExposure, fbddLevel = camera.fbddLevel))
        }
        result = applyCaptureSharpeningTransfer(
            payload,
            result.copy(geometry = geometry, hdr = editedHDR).synchronizeHDR(),
            context.supportsHDRCameraDevelopment && context.supportsCaptureSharpening,
        )
        if (camera != null) {
            val validate = context.validateHDRCamera ?: throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE,"hdr.camera_development")
            validate(result)
        }
        return result
    }

    private fun cameraValue(camera: HDRCameraDevelopmentSettings) = AdjustmentValue.Object(mapOf(
        "version" to AdjustmentValue.Number(1.0),
        "white_balance_mode" to AdjustmentValue.Text(if (camera.customWhiteBalance) "temperature" else "as_shot"),
        "temperature" to AdjustmentValue.Number(camera.temperature.canonicalZero().toDouble()),
        "tint" to AdjustmentValue.Number(camera.tint.canonicalZero().toDouble()),
        "exposure_reference" to AdjustmentValue.Text(if (camera.sensorExposure) "sensor" else "metadata"),
        "fbdd_level" to AdjustmentValue.Number(camera.fbddLevel.toDouble())))

    private fun hdrValues(settings: EditSettings): Map<AdjustmentField, AdjustmentValue> = buildMap {
        put(AdjustmentField.EXPOSURE, AdjustmentValue.Number(settings.exposure.toDouble()))
        val hdr = settings.hdr ?: throw AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "hdr.settings")
        val look = hdr.lookSettings
        put(AdjustmentField.HDR_LOOK, if (look.isDefault) AdjustmentValue.Null else AdjustmentValue.Object(mapOf(
            "name" to AdjustmentValue.Text(look.name!!), "sha256" to AdjustmentValue.Text(look.sha256!!),
            "strength" to AdjustmentValue.Number(look.strength.toDouble()))))
        val fx = hdr.effectSettings
        put(AdjustmentField.VIGNETTE_AMOUNT, AdjustmentValue.Number(fx.vignetteAmount.toDouble()))
        put(AdjustmentField.VIGNETTE_MIDPOINT, AdjustmentValue.Number(fx.vignetteMidpoint.toDouble()))
        put(AdjustmentField.VIGNETTE_ROUNDNESS, AdjustmentValue.Number(fx.vignetteRoundness.toDouble()))
        put(AdjustmentField.VIGNETTE_FEATHER, AdjustmentValue.Number(fx.vignetteFeather.toDouble()))
        put(AdjustmentField.VIGNETTE_HIGHLIGHTS, AdjustmentValue.Number(fx.vignetteHighlights.toDouble()))
        put(AdjustmentField.GRAIN_AMOUNT, AdjustmentValue.Number(fx.grainAmount.toDouble()))
        put(AdjustmentField.GRAIN_SIZE, AdjustmentValue.Number(fx.grainSize.toDouble()))
        put(AdjustmentField.GRAIN_ROUGHNESS, AdjustmentValue.Number(fx.grainRoughness.toDouble()))
        put(AdjustmentField.CONTRAST, AdjustmentValue.Number(1.0 + hdr.contrast / 100.0))
        put(AdjustmentField.HIGHLIGHTS, AdjustmentValue.Number(-hdr.highlights / 100.0))
        put(AdjustmentField.SHADOWS, AdjustmentValue.Number(hdr.shadows / 100.0))
        put(AdjustmentField.SATURATION, AdjustmentValue.Number(1.0 + hdr.saturation / 100.0))
        put(AdjustmentField.HDR_TEMPERATURE, AdjustmentValue.Number(hdr.temperature.toDouble()))
        put(AdjustmentField.HDR_TINT, AdjustmentValue.Number(hdr.tint.toDouble()))
        val geometry = hdr.geometry
        put(AdjustmentField.CROP_X, AdjustmentValue.Number(geometry.cropX.toDouble()))
        put(AdjustmentField.CROP_Y, AdjustmentValue.Number(geometry.cropY.toDouble()))
        put(AdjustmentField.CROP_WIDTH, AdjustmentValue.Number(geometry.cropWidth.toDouble()))
        put(AdjustmentField.CROP_HEIGHT, AdjustmentValue.Number(geometry.cropHeight.toDouble()))
        put(AdjustmentField.QUARTER_TURNS, AdjustmentValue.Number(geometry.quarterTurns.toDouble()))
        put(AdjustmentField.FLIP_HORIZONTAL, AdjustmentValue.Boolean(geometry.flipHorizontal))
        put(AdjustmentField.FLIP_VERTICAL, AdjustmentValue.Boolean(geometry.flipVertical))
        put(AdjustmentField.STRAIGHTEN, AdjustmentValue.Number(geometry.straightenDegrees.toDouble()))
        put(AdjustmentField.PERSPECTIVE_HORIZONTAL, AdjustmentValue.Number(geometry.perspectiveHorizontal.toDouble()))
        put(AdjustmentField.PERSPECTIVE_VERTICAL, AdjustmentValue.Number(geometry.perspectiveVertical.toDouble()))
        val tone = hdr.toneSettings
        put(AdjustmentField.BLACK_POINT, AdjustmentValue.Number(tone.blackPoint.toDouble()))
        put(AdjustmentField.WHITE_POINT, AdjustmentValue.Number(tone.whitePoint.toDouble()))
        put(AdjustmentField.S_CURVE, AdjustmentValue.Number(tone.curveStrength / 100.0))
        put(AdjustmentField.CURVE, AdjustmentPayload.curveValue(tone.curve))
        put(AdjustmentField.CURVE_APPLY_TO_LUMINOSITY, AdjustmentValue.Boolean(tone.curve.applyToLuminosity))
        put(AdjustmentField.CURVE_PARAMETRIC, AdjustmentPayload.parametricCurveValue(tone.curve.parametric))
        val color = hdr.colorSettings
        put(AdjustmentField.VIBRANCE, AdjustmentValue.Number(color.vibrance.toDouble()))
        fun hdrWheel(wheel: ColorGradingWheel) = AdjustmentValue.Object(buildMap {
            put("hue", AdjustmentValue.Number(wheel.hue.toDouble()))
            put("saturation", AdjustmentValue.Number(wheel.saturation.toDouble()))
            if (wheel.luminance != 0f) put("luminance", AdjustmentValue.Number(wheel.luminance.toDouble()))
        })
        for (field in AdjustmentField.HDR_COLOR) {
            field.hslLocation?.let { (axis, channel) ->
                put(field, AdjustmentValue.Number(color.hsl.value(axis, channel).toDouble()))
            }
            field.gradingZone?.let { zone ->
                put(field, hdrWheel(color.grading[zone]))
            }
        }
        put(AdjustmentField.GRADING_GLOBAL, hdrWheel(color.grading.global))
        put(AdjustmentField.GRADING_BLENDING, AdjustmentValue.Number(color.grading.blending.toDouble()))
        put(AdjustmentField.GRADING_BALANCE, AdjustmentValue.Number(color.grading.balance.toDouble()))
        val rendition = hdr.renditionSettings
        put(AdjustmentField.HDR_PEAK_LIMIT, AdjustmentValue.Number(rendition.peakLimitEV.toDouble()))
        put(AdjustmentField.HDR_SDR_EXPOSURE, AdjustmentValue.Number(rendition.sdrExposureEV.toDouble()))
        put(AdjustmentField.HDR_SDR_CONTRAST, AdjustmentValue.Number(rendition.sdrContrast.toDouble()))
        put(AdjustmentField.HDR_SDR_SATURATION, AdjustmentValue.Number(rendition.sdrSaturation.toDouble()))
        val detail = hdr.detailSettings
        put(AdjustmentField.SHARPENING, AdjustmentValue.Number(detail.sharpening.toDouble()))
        put(AdjustmentField.CLARITY, AdjustmentValue.Number(detail.clarity * 100.0))
        put(AdjustmentField.DEHAZE, AdjustmentValue.Number(detail.dehaze * 100.0))
        put(AdjustmentField.POST_RGB_DENOISE, AdjustmentValue.Number(detail.denoise.toDouble()))
    }
}
