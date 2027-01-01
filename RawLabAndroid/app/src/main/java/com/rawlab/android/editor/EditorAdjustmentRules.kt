package com.rawlab.android.editor

import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRLookSettings
import com.rawlab.android.settings.hdrDefaults
import com.rawlab.android.settings.synchronizeHDR
import com.rawlab.android.settings.HslSettings
import com.rawlab.android.settings.ColorGradingZone
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.SpotHealSettings
import com.rawlab.android.settings.canonicalZeros
import com.rawlab.android.settings.clearMasterRecipeOverlay
import com.rawlab.android.settings.independentForReset
import com.rawlab.android.settings.editingBlackPoint
import com.rawlab.android.settings.editingWhitePoint
import com.rawlab.android.settings.editingGrading
import com.rawlab.android.settings.editingHsl
import com.rawlab.android.settings.editingVibrance
import com.rawlab.android.settings.withEditingGrading
import com.rawlab.android.settings.withEditingHsl
import com.rawlab.android.settings.withEditingVibrance
import com.rawlab.android.settings.editingCurve
import com.rawlab.android.settings.editingCurveStrength
import com.rawlab.android.settings.withEditingBlackPoint
import com.rawlab.android.settings.withEditingWhitePoint
import com.rawlab.android.settings.withEditingCurve
import com.rawlab.android.settings.withEditingCurveStrength
import com.rawlab.android.settings.editingEffects
import com.rawlab.android.settings.withEditingEffects
import com.rawlab.android.settings.editingSharpening
import com.rawlab.android.settings.editingClarity
import com.rawlab.android.settings.editingDehaze
import com.rawlab.android.settings.withEditingSharpening
import com.rawlab.android.settings.withEditingClarity
import com.rawlab.android.settings.withEditingDehaze
import com.rawlab.android.settings.withHDRDenoise

enum class EditorAdjustmentGroup(val id: String) {
    LOOKS("looks"), LIGHT("light"), COLOR("color"), EFFECTS("effects"), DETAIL("detail"), GEOMETRY("geometry"), LOCAL("local"), HDR_RENDITION("hdrRendition")
}

sealed interface EditorResetScope {
    data class Tool(val id: Int) : EditorResetScope
    data class Group(val group: EditorAdjustmentGroup) : EditorResetScope
    data class HslChannel(val channel: Int) : EditorResetScope
    data class GradingZone(val zone: ColorGradingZone) : EditorResetScope
    data object GradingGlobal : EditorResetScope
    data object AllGrading : EditorResetScope
    data object AllHsl : EditorResetScope
    data object All : EditorResetScope
}

data class AsShotWhiteBalance(val temperature: Float, val tint: Float)

data class EditorResetContext(
    val input: PhotoInputKind,
    val defaults: EditSettings,
    val asShot: AsShotWhiteBalance? = null,
    val knownRecipeIds: Set<String> = emptySet(),
    val analogAvailable: Boolean = true,
    val isX3f: Boolean = false,
    val isProRAW: Boolean = false,
    val isCameraRawHDR: Boolean = input == PhotoInputKind.RAW && !isX3f && !isProRAW,
)

sealed interface EditorResetResult {
    data object NoChange : EditorResetResult
    data class Blocked(val reason: String) : EditorResetResult
    data class Ready(
        val candidate: EditSettings,
        val requiresConfirmation: Boolean,
        val convertedFields: Set<String>,
    ) : EditorResetResult
}

object EditorAdjustmentRules {
    private val toolGroups = mapOf(
        EditorAdjustmentGroup.LOOKS to listOf(0, 15, 1),
        EditorAdjustmentGroup.LIGHT to listOf(2, 3, 4, 18, 19, 5, 6),
        EditorAdjustmentGroup.COLOR to listOf(8, 7, 20, 14, 29, 30, 31, 21, 32),
        EditorAdjustmentGroup.EFFECTS to listOf(22, 23, 28, 12, 13, 35, 36),
        EditorAdjustmentGroup.DETAIL to listOf(37, 11, 10),
        EditorAdjustmentGroup.GEOMETRY to listOf(17, 16),
        EditorAdjustmentGroup.LOCAL to listOf(33, 34),
        EditorAdjustmentGroup.HDR_RENDITION to listOf(24, 25, 26, 27),
    )
    fun isGroupVisible(group: EditorAdjustmentGroup, isHDREditing: Boolean): Boolean =
        group != EditorAdjustmentGroup.HDR_RENDITION || isHDREditing
    fun showsProcessingVersionPicker(
        input: PhotoInputKind,
        isX3f: Boolean,
        edits: EditSettings,
        isCameraRawHDR: Boolean = false,
    ): Boolean =
        !isX3f && (!edits.isHDREditing || (input == PhotoInputKind.RAW && isCameraRawHDR))
    fun showsRawDetailToggle(
        input: PhotoInputKind,
        isX3f: Boolean,
        edits: EditSettings,
        sourceSupportsRawDetail: Boolean = true,
        isCameraRawHDR: Boolean = false,
    ): Boolean =
        input == PhotoInputKind.RAW &&
            showsProcessingVersionPicker(input, isX3f, edits, isCameraRawHDR) &&
            edits.processing.supportsRawFrontEndV4 &&
            sourceSupportsRawDetail
    fun showsCaptureSharpeningCard(
        input: PhotoInputKind,
        isX3f: Boolean,
        edits: EditSettings,
        sourceSupportsRawDetail: Boolean = true,
        isCameraRawHDR: Boolean = false,
    ): Boolean =
        input == PhotoInputKind.RAW &&
            showsProcessingVersionPicker(input, isX3f, edits, isCameraRawHDR) &&
            (edits.processing.version < 4 || sourceSupportsRawDetail)
    fun isGroupAvailable(group: EditorAdjustmentGroup, isHDREditing: Boolean): Boolean =
        !isHDREditing || tools(group).any(::supportsHDR)
    fun visibleGroups(isHDREditing: Boolean): List<EditorAdjustmentGroup> =
        EditorAdjustmentGroup.entries.filter { isGroupVisible(it, isHDREditing) }
    fun defaultTool(group: EditorAdjustmentGroup): Int = tools(group).first()
    fun tools(group: EditorAdjustmentGroup): List<Int> = toolGroups.getValue(group)
    fun groupFor(tool: Int): EditorAdjustmentGroup? = if (tool == 9) EditorAdjustmentGroup.COLOR
        else toolGroups.entries.firstOrNull { tool in it.value }?.key
    fun normalizeTool(tool: Int, isHDREditing: Boolean): Int {
        val group = groupFor(tool)
        return when {
            !isHDREditing && group == EditorAdjustmentGroup.HDR_RENDITION -> 2
            isHDREditing && (group == null || !isGroupAvailable(group, true)) -> 2
            else -> tool
        }
    }
    fun supportsHDR(tool: Int) = tool == 0 || tool in 2..14 || tool in 17..27 || tool == 37

    fun isModified(scope: EditorResetScope, snapshot: EditSettings, context: EditorResetContext): Boolean =
        valid(scope, snapshot, context) && markerSnapshot(snapshot, context).ignoringUnavailableAnalog(context) !=
            markerSnapshot(resetStored(scope, snapshot, defaults(scope, snapshot, context)), context).ignoringUnavailableAnalog(context)

    private fun EditSettings.ignoringUnavailableAnalog(context: EditorResetContext): EditSettings =
        if (context.analogAvailable) this else copy(opticalDiffusionJson = null, filmEmulsionJson = null)

    fun prepareReset(scope: EditorResetScope, snapshot: EditSettings, context: EditorResetContext): EditorResetResult {
        if (!snapshot.isHDREditing && scope != EditorResetScope.All && snapshot.recipeID != null && snapshot.recipeID !in context.knownRecipeIds)
            return EditorResetResult.Blocked("Unknown recipe")
        if (!valid(scope, snapshot, context)) return EditorResetResult.Blocked("Invalid scope, recipe or white balance defaults")
        if (!isModified(scope, snapshot, context)) return EditorResetResult.NoChange
        val clearsRecipe = !snapshot.isHDREditing && snapshot.recipeID != null && (scope == EditorResetScope.Group(EditorAdjustmentGroup.LOOKS) ||
            scope == EditorResetScope.Tool(15) || scope == EditorResetScope.Tool(0))
        val independent = if (clearsRecipe) {
            if (snapshot.hasActiveRecipeOverlay) {
                snapshot.clearMasterRecipeOverlay()
            } else {
                snapshot.independentForReset(context.input, context.asShot?.temperature, context.asShot?.tint)
                    ?: return EditorResetResult.Blocked(if (context.input == PhotoInputKind.RAW && context.asShot == null &&
                        (snapshot.customWb || snapshot.tint != 0f)) "Missing white balance calibration"
                        else "Recipe values cannot be represented without loss")
            }
        } else snapshot
        val baseCandidate = if (clearsRecipe) {
            if (scope == EditorResetScope.Group(EditorAdjustmentGroup.LOOKS)) {
                independent.copy(opticalDiffusionJson = null, filmEmulsionJson = null)
            } else {
                independent
            }
        } else {
            resetStored(scope, snapshot, defaults(scope, snapshot, context))
        }
        val candidate = baseCandidate.canonicalZeros().let {
            if (context.analogAvailable || snapshot.isHDREditing) it
            else it.copy(opticalDiffusionJson = snapshot.opticalDiffusionJson, filmEmulsionJson = snapshot.filmEmulsionJson)
        }
        val converted = if (clearsRecipe && snapshot.isLegacyMasterRecipe) changedFields(snapshot, candidate) else emptySet()
        return EditorResetResult.Ready(candidate,
            scope is EditorResetScope.Group || scope == EditorResetScope.All || scope == EditorResetScope.AllHsl || scope == EditorResetScope.Tool(14) || scope == EditorResetScope.AllGrading || scope == EditorResetScope.Tool(21) ||
                converted.isNotEmpty(), converted)
    }

    private fun valid(scope: EditorResetScope, snapshot: EditSettings, context: EditorResetContext): Boolean =
        (snapshot.isHDREditing || scope == EditorResetScope.All || snapshot.recipeID == null || snapshot.recipeID in context.knownRecipeIds) &&
            (snapshot.isHDREditing || context.input != PhotoInputKind.RAW || !includesWhiteBalance(scope) || context.asShot == null ||
                (context.asShot.temperature.isFinite() && context.asShot.temperature in 2000f..50000f &&
                    context.asShot.tint.isFinite() && context.asShot.tint in -150f..150f)) &&
            when (scope) {
                is EditorResetScope.Tool -> groupFor(scope.id) != null
                is EditorResetScope.HslChannel -> scope.channel in 0..7
                else -> true
            }

    private fun markerSnapshot(snapshot: EditSettings, context: EditorResetContext): EditSettings = when {
        snapshot.isHDREditing -> snapshot.synchronizeHDR()
        context.input == PhotoInputKind.RASTER -> snapshot.copy(
            exposureMode = 2,
            customWb = false,
            temperature = if (!snapshot.customWb && !snapshot.isLegacyMasterRecipe) snapshot.temperature else 6500f,
            tint = if (!snapshot.customWb || snapshot.isLegacyMasterRecipe) snapshot.tint else 0f,
            inputProfile = null,
            rawDetail = true,
            captureSharpening = CaptureSharpeningSettings(),
        )
        !snapshot.customWb -> snapshot.copy(temperature = 6500f,
            tint = if (snapshot.isLegacyMasterRecipe) snapshot.tint else 0f)
        else -> snapshot
    }

    private fun includesWhiteBalance(scope: EditorResetScope): Boolean = scope == EditorResetScope.All ||
        scope == EditorResetScope.Group(EditorAdjustmentGroup.COLOR) ||
        scope == EditorResetScope.Tool(8) || scope == EditorResetScope.Tool(9)

    private fun defaults(scope: EditorResetScope, snapshot: EditSettings, context: EditorResetContext): EditSettings {
        val snapshotCs = snapshot.effectiveCaptureSharpening
        val resetCs = scope == EditorResetScope.Tool(37) ||
            scope == EditorResetScope.Group(EditorAdjustmentGroup.DETAIL) ||
            (scope == EditorResetScope.All && !snapshotCs.isLegacyV4SimpleOff())
        if (snapshot.isHDREditing) {
            val hdrBase = snapshot.hdrDefaults()
            val eligibleHdrCs = context.input == PhotoInputKind.RAW && !context.isX3f && !context.isProRAW &&
                context.isCameraRawHDR && snapshot.proRAWDecodeVersion == null && snapshot.processing.supportsRawFrontEndV4
            val cs = if (eligibleHdrCs && resetCs) {
                context.defaults.effectiveCaptureSharpening
            } else snapshotCs
            return hdrBase.withCaptureSharpening(cs)
        }
        val eligibleSdrCs = context.input == PhotoInputKind.RAW && !context.isX3f && !context.isProRAW &&
            snapshot.processing.supportsRawFrontEndV4
        val defaultCs = if (eligibleSdrCs && resetCs) {
            context.defaults.effectiveCaptureSharpening
        } else snapshotCs
        val defaults = context.defaults.effectiveFor(context.input).copy(
            processing = snapshot.processing,
            rawDetail = defaultCs.enabled,
            captureSharpening = defaultCs,
            denoise = com.rawlab.android.settings.DenoiseSettings.baseline(
                snapshot.processing.version, context.input, context.isX3f, false,
            ),
            inputProfile = if (context.input == PhotoInputKind.RASTER) null else snapshot.inputProfile,
            x3fMode = snapshot.x3fMode,
        )
        if (context.input == PhotoInputKind.RAW && includesWhiteBalance(scope) && context.asShot != null) {
            val source = if (scope == EditorResetScope.All) snapshot.copy(recipeID = null, recipeOverlay = null) else snapshot
            val wb = source.resetWhiteBalance(context.asShot.temperature, context.asShot.tint)
            return defaults.copy(customWb = wb.customWb, temperature = wb.temperature, tint = wb.tint)
        }
        return if (scope != EditorResetScope.All && snapshot.isLegacyMasterRecipe) defaults.copy(tint = 0f) else defaults
    }

    private fun resetStored(scope: EditorResetScope, s: EditSettings, d: EditSettings): EditSettings = when (scope) {
        EditorResetScope.All -> if (s.isHDREditing) d else d.copy(film = "neutral", recipeID = null, recipeOverlay = null, strength = 1f,
            hdr = s.hdr, sdrSnapshot = s.sdrSnapshot, proRAWDecodeVersion = s.proRAWDecodeVersion)
        EditorResetScope.AllGrading -> s.withEditingGrading(d.editingGrading)
        EditorResetScope.GradingGlobal -> s.withEditingGrading(s.editingGrading.copy(global = d.editingGrading.global))
        is EditorResetScope.GradingZone -> s.withEditingGrading(s.editingGrading.with(scope.zone, d.editingGrading[scope.zone]))
        EditorResetScope.AllHsl -> s.withEditingHsl(d.editingHsl)
        is EditorResetScope.HslChannel -> s.withEditingHsl(HslSettings(s.editingHsl.packed().mapIndexed { index, value ->
            if (index % 8 == scope.channel) d.editingHsl.value(index / 8, scope.channel) else value
        }))
        is EditorResetScope.Group -> {
            val base = tools(scope.group).fold(s) { state, id -> resetTool(id, state, d) }
            if (s.isHDREditing) base else when (scope.group) {
                EditorAdjustmentGroup.LOOKS -> base.copy(opticalDiffusionJson = null, filmEmulsionJson = null)
                EditorAdjustmentGroup.COLOR -> base.copy(calibration = d.calibration, pointColor = d.pointColor,
                    selectiveColor = d.selectiveColor, bwMixer = d.bwMixer)
                EditorAdjustmentGroup.EFFECTS -> base.copy(texture = d.texture, filmOptics = d.filmOptics)
                EditorAdjustmentGroup.DETAIL -> base.copy(sharpenV2 = d.sharpenV2)
                EditorAdjustmentGroup.LOCAL -> base.copy(localMasks = d.localMasks, spotHeal = d.spotHeal)
                else -> base
            }
        }
        is EditorResetScope.Tool -> resetTool(scope.id, s, d)
    }

    private fun resetTool(id: Int, s: EditSettings, d: EditSettings): EditSettings = if (s.isHDREditing && !supportsHDR(id)) s else when (id) {
        0 -> if (s.isHDREditing) s.copy(hdr = s.hdr!!.withLook(HDRLookSettings())) else s.copy(film = "neutral")
        15 -> s.copy(recipeID = null, recipeOverlay = null)
        1 -> s.copy(strength = d.strength)
        2 -> s.copy(exposure = d.exposure, exposureMode = d.exposureMode)
        3 -> s.copy(highlights = d.highlights)
        4 -> s.copy(shadows = d.shadows)
        5 -> s.copy(contrast = d.contrast)
        6 -> s.withEditingCurveStrength(d.editingCurveStrength).withEditingCurve(d.editingCurve)
        7 -> s.copy(saturation = d.saturation)
        8, 9 -> s.copy(customWb = d.customWb, temperature = d.temperature, tint = d.tint)
        10 -> if (s.isHDREditing) s.withEditingSharpening(d.editingSharpening)
            else s.withEditingSharpening(d.editingSharpening).copy(sharpenV2 = d.sharpenV2)
        11 -> if (s.isHDREditing) s.withHDRDenoise(0f)
            else s.copy(denoise = d.denoise, displayChromaDenoise = d.displayChromaDenoise)
        12 -> s.withEditingEffects(s.editingEffects.resetEffects(vignette = true))
        13 -> s.withEditingEffects(s.editingEffects.resetEffects(vignette = false))
        14 -> s.withEditingHsl(d.editingHsl)
        16 -> s.copy(lens = d.lens)
        17 -> s.copy(geometry = d.geometry)
        18 -> s.withEditingBlackPoint(d.editingBlackPoint)
        19 -> s.withEditingWhitePoint(d.editingWhitePoint)
        20 -> s.withEditingVibrance(d.editingVibrance)
        21 -> s.withEditingGrading(d.editingGrading)
        22 -> s.withEditingClarity(d.editingClarity)
        23 -> s.withEditingDehaze(d.editingDehaze)
        28 -> if (s.isHDREditing) s else s.copy(texture = d.texture)
        24 -> if (s.isHDREditing) s.copy(hdr = s.hdr!!.withRendition(s.hdr.renditionSettings.copy(peakLimitEV = 0f))) else s
        25 -> if (s.isHDREditing) s.copy(hdr = s.hdr!!.withRendition(s.hdr.renditionSettings.copy(sdrExposureEV = 0f))) else s
        26 -> if (s.isHDREditing) s.copy(hdr = s.hdr!!.withRendition(s.hdr.renditionSettings.copy(sdrContrast = 0f))) else s
        27 -> if (s.isHDREditing) s.copy(hdr = s.hdr!!.withRendition(s.hdr.renditionSettings.copy(sdrSaturation = 0f))) else s
        29 -> s.copy(pointColor = d.pointColor)
        30 -> s.copy(selectiveColor = d.selectiveColor)
        31 -> s.copy(bwMixer = d.bwMixer)
        32 -> s.copy(calibration = d.calibration)
        33 -> if (s.isHDREditing) s else s.copy(localMasks = d.localMasks)
        34 -> if (s.isHDREditing) s else s.copy(spotHeal = d.spotHeal)
        35 -> if (s.isHDREditing) s else s.copy(filmOptics = s.filmOptics.resetHalation())
        36 -> if (s.isHDREditing) s else s.copy(filmOptics = s.filmOptics.resetBloom())
        37 -> s.withCaptureSharpening(d.effectiveCaptureSharpening)
        else -> s
    }

    private fun changedFields(before: EditSettings, after: EditSettings): Set<String> = buildSet {
        if (before.exposure != after.exposure) add("exposure")
        if (before.highlights != after.highlights) add("highlights")
        if (before.shadows != after.shadows) add("shadows")
        if (before.contrast != after.contrast) add("contrast")
        if (before.saturation != after.saturation) add("saturation")
        if (before.hsl != after.hsl) add("hsl")
        if (before.customWb != after.customWb) add("whiteBalanceMode")
        if (before.temperature != after.temperature) add("temperature")
        if (before.tint != after.tint) add("tint")
        if (before.blackPoint != after.blackPoint) add("blackPoint")
        if (before.whitePoint != after.whitePoint) add("whitePoint")
        if (before.vibrance != after.vibrance) add("vibrance")
        if (before.clarity != after.clarity) add("clarity")
        if (before.dehaze != after.dehaze) add("dehaze")
        if (before.texture != after.texture) add("texture")
        if (before.toneCurve != after.toneCurve || before.curve != after.curve) add("curve")
        if (before.colorGrading != after.colorGrading) add("colorGrading")
        if (before.calibration != after.calibration) add("calibration")
        if (before.selectiveColor != after.selectiveColor) add("selectiveColor")
        if (before.filmOptics.halationAmount != after.filmOptics.halationAmount ||
            before.filmOptics.halationThreshold != after.filmOptics.halationThreshold ||
            before.filmOptics.halationRadius != after.filmOptics.halationRadius ||
            before.filmOptics.halationHue != after.filmOptics.halationHue) add("halation")
        if (before.filmOptics.bloomAmount != after.filmOptics.bloomAmount ||
            before.filmOptics.bloomThreshold != after.filmOptics.bloomThreshold ||
            before.filmOptics.bloomRadius != after.filmOptics.bloomRadius) add("bloom")
        if (before.effects.grainAmount != after.effects.grainAmount) add("grain")
    }

    fun showsCameraInputProfileControls(
        input: PhotoInputKind,
        isX3f: Boolean,
        edits: EditSettings,
        sourceSupportsInputProfile: Boolean = true,
    ): Boolean = input == PhotoInputKind.RAW &&
        !isX3f &&
        !edits.isHDREditing &&
        edits.processing.supportsRawFrontEndV4 &&
        sourceSupportsInputProfile

    fun canEditCameraInputProfile(
        input: PhotoInputKind,
        isX3f: Boolean,
        edits: EditSettings,
        locked: Boolean,
        sourceSupportsInputProfile: Boolean = true,
    ): Boolean = showsCameraInputProfileControls(
        input = input,
        isX3f = isX3f,
        edits = edits,
        sourceSupportsInputProfile = sourceSupportsInputProfile,
    ) && !locked
}
