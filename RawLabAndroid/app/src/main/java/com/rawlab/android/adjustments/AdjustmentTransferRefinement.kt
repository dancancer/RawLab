package com.rawlab.android.adjustments

import com.rawlab.android.settings.*
import kotlin.math.abs

internal object AdjustmentTransferRefinement {
    fun apply(payload: AdjustmentPayload, original: EditSettings, target: EditSettings, fullRecipe: Boolean): EditSettings {
        val sourceScaleFloat = if ((payload.source.recipe?.settingsVersion ?: 3) >= 4) payload.source.recipe!!.strength.toFloat().canonicalZero() else 1f
        val sourceScale = sourceScaleFloat.toDouble()
        val selectedCurve = payload[AdjustmentField.CURVE]?.let(AdjustmentPayload::curve)
        val selectedApply = payload[AdjustmentField.CURVE_APPLY_TO_LUMINOSITY]?.boolean
        val selectedParametric = payload[AdjustmentField.CURVE_PARAMETRIC]?.let(AdjustmentPayload::parametricCurve)
        val baseDesiredCurve = selectedCurve?.scaled(sourceScale) ?: original.renderCurve
        val desiredCurve = ToneCurveSettings(
            baseDesiredCurve.mode,
            baseDesiredCurve.points,
            baseDesiredCurve.channels,
            selectedApply ?: original.renderCurve.applyToLuminosity,
            selectedParametric?.scaled(sourceScale) ?: original.renderCurve.parametric,
        )
        var curve = if (fullRecipe && selectedCurve != null) {
            ToneCurveSettings(
                selectedCurve.mode,
                selectedCurve.points,
                selectedCurve.channels,
                selectedApply ?: original.curve.applyToLuminosity,
                selectedParametric ?: original.curve.parametric,
            )
        } else {
            ToneCurveSettings(
                original.curve.mode,
                original.curve.points,
                original.curve.channels,
                selectedApply ?: original.curve.applyToLuminosity,
                selectedParametric ?: original.curve.parametric,
            )
        }
        if (!equivalent(curve.scaled(target.refinementScale), desiredCurve))
            curve = logicalCurve(desiredCurve, target.refinementScale.toDouble())
        if (!equivalent(curve.scaled(target.refinementScale), desiredCurve)) unrepresentable(AdjustmentField.CURVE)
        var grading = original.colorGrading
        fun wheelFromObject(selected: Map<String, AdjustmentValue>): ColorGradingWheel = ColorGradingWheel.fromNumbers(
            selected["hue"]!!.number!!,
            selected["saturation"]!!.number!!,
            selected["luminance"]?.number ?: 0.0,
        )
        fun desiredWheel(selected: Map<String, AdjustmentValue>?, fallback: ColorGradingWheel): ColorGradingWheel =
            if (selected == null) fallback else wheelFromObject(selected).scaled(sourceScaleFloat)
        for (field in AdjustmentField.REFINEMENT_OBJECTS) {
            val zone = field.gradingZone ?: continue
            val selected = payload[field]?.objectValue
            val desired = desiredWheel(selected, original.renderColorGrading[zone])
            val current = if (fullRecipe && selected != null) wheelFromObject(selected) else grading[zone]
            val logical = if (scaled(current, target.refinementScale) == desired) current else logicalWheel(desired, target.refinementScale, field)
            grading = grading.with(zone, logical)
        }
        val selectedGlobal = payload[AdjustmentField.GRADING_GLOBAL]?.objectValue
        val desiredGlobal = desiredWheel(selectedGlobal, original.renderColorGrading.global)
        val currentGlobal = if (fullRecipe && selectedGlobal != null) wheelFromObject(selectedGlobal) else grading.global
        val logicalGlobal = if (scaled(currentGlobal, target.refinementScale) == desiredGlobal) currentGlobal
            else logicalWheel(desiredGlobal, target.refinementScale, AdjustmentField.GRADING_GLOBAL)
        grading = grading.copy(
            global = logicalGlobal,
            blending = payload[AdjustmentField.GRADING_BLENDING]?.number?.toFloat() ?: grading.blending,
            balance = payload[AdjustmentField.GRADING_BALANCE]?.number?.toFloat() ?: grading.balance,
        )
        val sourceV5ScaleFloat = if ((payload.source.recipe?.settingsVersion ?: 3) >= 5) {
            payload.source.recipe!!.strength.toFloat().canonicalZero()
        } else 1f
        val selectedSC = payload[AdjustmentField.SELECTIVE_COLOR]?.selectiveColor()
        val desiredSC = selectedSC?.scaled(sourceV5ScaleFloat) ?: original.renderSelectiveColor
        val preferredSC = if (fullRecipe && selectedSC != null) selectedSC else original.selectiveColor
        val selectiveColor = if (equivalent(preferredSC.scaled(target.v5RefinementScale), desiredSC)) preferredSC
            else logicalSelectiveColor(desiredSC, target.v5RefinementScale)
        if (!equivalent(selectiveColor.scaled(target.v5RefinementScale), desiredSC)) {
            unrepresentable(AdjustmentField.SELECTIVE_COLOR)
        }
        return target.copy(curve = curve, colorGrading = grading, selectiveColor = selectiveColor)
    }

    private fun logicalCurve(desired: ToneCurveSettings, strength: Double): ToneCurveSettings {
        if (desired.isDefault || strength == 0.0 && desired.isIdentity) return desired
        if (strength == 0.0) unrepresentable(
            if (desired.master.isIdentity && desired.channels.isIdentity && !desired.parametric.isIdentity) {
                AdjustmentField.CURVE_PARAMETRIC
            } else {
                AdjustmentField.CURVE
            },
        )
        val scaledShape = ToneCurveChannel.entries.fold(desired) { result, channel ->
            val shape = desired.shape(channel)
            if (shape.mode == ToneCurveMode.LEGACY) result else {
                val last = shape.points.lastIndex
                val inverted = try {
                    ToneCurveShape(ToneCurveMode.CUSTOM, shape.points.mapIndexed { idx, pt ->
                        when (idx) {
                            0 -> ToneCurvePoint((pt.x / strength).coerceIn(0.0, 1.0), (pt.y / strength).coerceIn(0.0, 1.0))
                            last -> ToneCurvePoint((1.0 + (pt.x - 1.0) / strength).coerceIn(0.0, 1.0), (1.0 + (pt.y - 1.0) / strength).coerceIn(0.0, 1.0))
                            else -> ToneCurvePoint(pt.x, (pt.x + (pt.y - pt.x) / strength).coerceIn(0.0, 1.0))
                        }
                    })
                } catch (_: IllegalArgumentException) {
                    unrepresentable(AdjustmentField.CURVE)
                }
                result.replacing(channel, inverted)
            }
        }
        val p = desired.parametric
        val logicalParametric = if (p.isIdentity || strength == 1.0) p else {
            val sub = AdjustmentFieldSpec.SubFields.LightCurveParametric
            val raw = listOf(p.highlights, p.lights, p.darks, p.shadows).map { it / strength }
            if (raw.any { !it.isFinite() }) unrepresentable(AdjustmentField.CURVE_PARAMETRIC)
            val clamped = raw.map { it.coerceIn(sub.bandMin, sub.bandMax) }
            val candidate = ToneCurveParametric(clamped[0], clamped[1], clamped[2], clamped[3], p.splitShadow, p.splitMidtone, p.splitHighlight)
            val scaled = candidate.scaled(strength)
            if (abs(scaled.highlights - p.highlights) > 1e-12 ||
                abs(scaled.lights - p.lights) > 1e-12 ||
                abs(scaled.darks - p.darks) > 1e-12 ||
                abs(scaled.shadows - p.shadows) > 1e-12) {
                unrepresentable(AdjustmentField.CURVE_PARAMETRIC)
            }
            candidate
        }
        return ToneCurveSettings(scaledShape.mode, scaledShape.points, scaledShape.channels, desired.applyToLuminosity, logicalParametric)
    }

    private fun logicalWheel(desired: ColorGradingWheel, strength: Float, field: AdjustmentField): ColorGradingWheel {
        if (strength == 0f) {
            if (!desired.isIdentity) unrepresentable(field)
            return desired
        }
        val sub = AdjustmentFieldSpec.SubFields.ColorGradingWheel
        val satRange = sub.saturationMin.toFloat()..sub.saturationMax.toFloat()
        val lumRange = sub.luminanceMin.toFloat()..sub.luminanceMax.toFloat()
        val sat = AdjustmentTransfer.solveScaledFloat(
            desired.saturation.canonicalZero(),
            (desired.saturation.toDouble() / strength.toDouble()).toFloat(),
            satRange,
        ) { x -> scaled(desired.copy(saturation = x), strength).saturation }
            ?: unrepresentable(field)
        val lum = AdjustmentTransfer.solveScaledFloat(
            desired.luminance.canonicalZero(),
            (desired.luminance.toDouble() / strength.toDouble()).toFloat(),
            lumRange,
        ) { x -> scaled(desired.copy(luminance = x), strength).luminance }
            ?: unrepresentable(field)
        return desired.copy(saturation = sat, luminance = lum)
    }

    private fun logicalSelectiveColor(desired: SelectiveColorSettings, strength: Float): SelectiveColorSettings {
        if (strength == 0f) {
            if (!desired.bands.isDefault) unrepresentable(AdjustmentField.SELECTIVE_COLOR)
            return desired
        }
        val range = -100f..100f
        fun solve(wanted: Float): Float {
            val w = wanted.canonicalZero()
            val initial = (w.toDouble() / strength.toDouble()).toFloat()
            return AdjustmentTransfer.solveScaledFloat(w, initial, range) { x ->
                (x * strength).coerceIn(-100f, 100f).canonicalZero()
            } ?: unrepresentable(AdjustmentField.SELECTIVE_COLOR)
        }
        fun solveBand(b: SelectiveColorBand) = SelectiveColorBand(
            cyan = solve(b.cyan),
            magenta = solve(b.magenta),
            yellow = solve(b.yellow),
            black = solve(b.black),
        )
        val b = desired.bands
        return SelectiveColorSettings(
            method = desired.method,
            bands = SelectiveColorBands(
                reds = solveBand(b.reds), yellows = solveBand(b.yellows), greens = solveBand(b.greens),
                cyans = solveBand(b.cyans), blues = solveBand(b.blues), magentas = solveBand(b.magentas),
                whites = solveBand(b.whites), neutrals = solveBand(b.neutrals), blacks = solveBand(b.blacks),
            ),
        )
    }

    private fun equivalent(a: SelectiveColorSettings, b: SelectiveColorSettings): Boolean {
        if (a.method != b.method) return false
        val ba = a.bands.asMap()
        val bb = b.bands.asMap()
        return ba.keys.all { key ->
            val lhs = ba.getValue(key)
            val rhs = bb.getValue(key)
            lhs.cyan.canonicalZero() == rhs.cyan.canonicalZero() &&
                lhs.magenta.canonicalZero() == rhs.magenta.canonicalZero() &&
                lhs.yellow.canonicalZero() == rhs.yellow.canonicalZero() &&
                lhs.black.canonicalZero() == rhs.black.canonicalZero()
        }
    }

    private fun scaled(value: ColorGradingWheel, strength: Float) = value.scaled(strength)
    private fun equivalent(a: ToneCurveSettings, b: ToneCurveSettings) =
        a.applyToLuminosity == b.applyToLuminosity &&
        a.parametric.splitShadow == b.parametric.splitShadow &&
        a.parametric.splitMidtone == b.parametric.splitMidtone &&
        a.parametric.splitHighlight == b.parametric.splitHighlight &&
        abs(a.parametric.highlights - b.parametric.highlights) <= 1e-12 &&
        abs(a.parametric.lights - b.parametric.lights) <= 1e-12 &&
        abs(a.parametric.darks - b.parametric.darks) <= 1e-12 &&
        abs(a.parametric.shadows - b.parametric.shadows) <= 1e-12 &&
        ToneCurveChannel.entries.all { channel ->
            val first = a.shape(channel); val second = b.shape(channel)
            first.mode == second.mode && (first.isIdentity && second.isIdentity || first.points.size == second.points.size &&
                first.points.zip(second.points).all { abs(it.first.x - it.second.x) <= 1e-12 && abs(it.first.y - it.second.y) <= 1e-12 })
        }
    private fun unrepresentable(field: AdjustmentField): Nothing = throw AdjustmentTransferException(AdjustmentFailure.UNREPRESENTABLE, field.id)

    fun scaleRefinementValue(field: AdjustmentField, value: AdjustmentValue, strength: Double): String {
        val valueJson = DomainTransferNative.jsonFromValue(value).let {
            if (it === org.json.JSONObject.NULL) "null"
            else if (it is String) org.json.JSONObject.quote(it)
            else it.toString()
        }
        return DomainTransferNative.scaleRefinementJson(field.id, valueJson, strength)
    }
}
