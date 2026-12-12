package com.rawlab.android.editor

import kotlin.math.abs
import com.rawlab.android.geometry.GeometryCropMath
import com.rawlab.android.geometry.GeometryRatio
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.synchronizeHDR

data class AdjustmentDraftStep(
    val value: EditSettings,
    val ratio: GeometryRatio,
    val portrait: Boolean,
    val lockedRatio: Float?,
    val grid: Boolean,
    val includesPair: Boolean,
    val activeMaskLayerId: String? = null,
    val activeMaskComponentId: String? = null,
    val maskToolMode: String = "linear_gradient",
    val activeSpotHealId: String? = null,
)

data class AdjustmentDraft(
    val group: AdjustmentGroup,
    val original: EditSettings,
    val value: EditSettings,
    val geometryRatio: GeometryRatio = GeometryRatio.FREE,
    val geometryPortrait: Boolean = false,
    val geometryOriginalAspect: Float = 1f,
    val geometryCanvasAspect: Float = 1f,
    val geometryLockedRatio: Float? = null,
    val geometryGrid: Boolean = true,
    val includesPair: Boolean = false,
    val undoSteps: List<AdjustmentDraftStep> = emptyList(),
    val redoSteps: List<AdjustmentDraftStep> = emptyList(),
    val interacting: Boolean = false,
    val activeMaskLayerId: String? = null,
    val activeMaskComponentId: String? = null,
    val maskToolMode: String = "linear_gradient",
    val maskOverlayVisible: Boolean = true,
    val brushRadius: Float = 0.05f,
    val brushFeather: Float = 50f,
    val brushFlow: Float = 100f,
    val brushDensity: Float = 100f,
    val brushAutoMask: Boolean = false,
    val brushErase: Boolean = false,
    val activeSpotHealId: String? = null,
    val spotHealMode: String = "heal",
    val spotHealShape: String = "circle",
    val spotHealSourceMode: String = "auto",
    val spotHealRadius: Float = 0.03f,
    val spotHealFeather: Float = 50f,
    val spotHealOpacity: Float = 100f,
) {
    val geometryAspect: Float? get() = geometryLockedRatio?.let { if (geometryPortrait) 1f / it else it }
        ?: geometryRatio.ratio(geometryOriginalAspect, geometryPortrait)
    val changed: Boolean get() = project(original) != original
    fun project(settings: EditSettings): EditSettings = if (value == original) settings else if (includesPair)
        settings.copy(geometry = value.geometry, lens = value.lens).synchronizeHDR()
    else group.project(value, original, settings)
    val undoValues get() = undoSteps.map { it.value }
    val canUndo get() = undoSteps.isNotEmpty()
    val canRedo get() = redoSteps.isNotEmpty()
    private fun step() = AdjustmentDraftStep(
        value, geometryRatio, geometryPortrait, geometryLockedRatio, geometryGrid, includesPair,
        activeMaskLayerId, activeMaskComponentId, maskToolMode, activeSpotHealId,
    )
    private fun restoring(step: AdjustmentDraftStep) = copy(
        value = step.value, geometryRatio = step.ratio,
        geometryPortrait = step.portrait, geometryLockedRatio = step.lockedRatio, geometryGrid = step.grid,
        includesPair = step.includesPair,
        activeMaskLayerId = step.activeMaskLayerId,
        activeMaskComponentId = step.activeMaskComponentId,
        maskToolMode = step.maskToolMode,
        activeSpotHealId = step.activeSpotHealId,
    )
    fun undo(): AdjustmentDraft = undoSteps.lastOrNull()?.let {
        restoring(it).copy(undoSteps = undoSteps.dropLast(1), redoSteps = redoSteps + step(), interacting = false)
    } ?: this
    fun redo(): AdjustmentDraft = redoSteps.lastOrNull()?.let {
        restoring(it).copy(undoSteps = undoSteps + step(), redoSteps = redoSteps.dropLast(1), interacting = false)
    } ?: this
    private fun recording(next: AdjustmentDraft, interactive: Boolean = false): AdjustmentDraft {
        val changed = step() != next.step()
        var history = if (changed && !interacting) (undoSteps + step()).takeLast(100) else undoSteps
        if (!interactive && interacting && history.lastOrNull() == next.step()) history = history.dropLast(1)
        return next.copy(undoSteps = history, redoSteps = if (changed) emptyList() else redoSteps, interacting = interactive)
    }
    fun update(settings: EditSettings, interactive: Boolean = false): AdjustmentDraft {
        val base = if (group == AdjustmentGroup.LOOK || group == AdjustmentGroup.RECIPE) original else value
        val next = group.project(settings, original, base)
        val resized = next.geometry.cropWidth != value.geometry.cropWidth || next.geometry.cropHeight != value.geometry.cropHeight
        val breaksRatio = geometryAspect?.let { ratio ->
            abs(next.geometry.cropWidth * geometryCanvasAspect / next.geometry.cropHeight - ratio) > .0001f
        } ?: false
        val changedCanvas = next.geometry.quarterTurns != value.geometry.quarterTurns ||
            next.geometry.straightenDegrees != value.geometry.straightenDegrees
        val unlock = resized && breaksRatio && !changedCanvas
        val originalTurned = geometryRatio == GeometryRatio.ORIGINAL && geometryLockedRatio == null &&
            next.geometry.quarterTurns % 2 != value.geometry.quarterTurns % 2
        return recording(copy(value = next, geometryRatio = if (unlock) GeometryRatio.FREE else geometryRatio,
            geometryLockedRatio = if (unlock) null else geometryLockedRatio,
            geometryPortrait = if (originalTurned) !geometryPortrait else geometryPortrait), interactive)
    }
    fun reset() = update(EditSettings()).copy(geometryRatio = GeometryRatio.FREE, geometryLockedRatio = null)

    internal fun resetPair(settings: EditSettings) = recording(copy(
        value = value.copy(geometry = settings.geometry, lens = settings.lens),
        includesPair = true, geometryRatio = GeometryRatio.FREE, geometryLockedRatio = null))

    fun selectGeometryRatio(ratio: GeometryRatio, portrait: Boolean): AdjustmentDraft {
        if (group != AdjustmentGroup.GEOMETRY) return this
        val next = copy(geometryRatio = ratio, geometryPortrait = portrait, geometryLockedRatio = null)
        return recording(next.copy(value = value.copy(geometry = GeometryCropMath.preset(value.geometry, next.geometryAspect, geometryCanvasAspect))))
    }

    fun toggleGeometryLock(): AdjustmentDraft {
        if (group != AdjustmentGroup.GEOMETRY) return this
        if (geometryAspect != null) return recording(copy(geometryRatio = GeometryRatio.FREE, geometryLockedRatio = null, geometryPortrait = false))
        return recording(copy(geometryRatio = GeometryRatio.FREE, geometryPortrait = false,
            geometryLockedRatio = value.geometry.cropWidth * geometryCanvasAspect / value.geometry.cropHeight))
    }

    fun swapGeometryRatio(): AdjustmentDraft {
        if (group != AdjustmentGroup.GEOMETRY || geometryAspect == null) return this
        val next = copy(geometryPortrait = !geometryPortrait)
        return recording(next.copy(value = value.copy(geometry = GeometryCropMath.preset(value.geometry, next.geometryAspect, geometryCanvasAspect))))
    }

    fun acceptGeometryCanvas(canvasAspect: Float): AdjustmentDraft {
        if (group != AdjustmentGroup.GEOMETRY || canvasAspect == geometryCanvasAspect) return this
        return copy(geometryCanvasAspect = canvasAspect,
            value = value.copy(geometry = GeometryCropMath.refit(value.geometry, geometryAspect, canvasAspect)))
    }

    fun withMaskSelection(
        layerId: String? = activeMaskLayerId,
        componentId: String? = activeMaskComponentId,
        toolMode: String = maskToolMode,
        overlayVisible: Boolean = maskOverlayVisible,
    ): AdjustmentDraft = copy(
        activeMaskLayerId = layerId,
        activeMaskComponentId = componentId,
        maskToolMode = toolMode,
        maskOverlayVisible = overlayVisible,
    )

    fun withMaskBrushWorkspace(
        radius: Float = brushRadius,
        feather: Float = brushFeather,
        flow: Float = brushFlow,
        density: Float = brushDensity,
        autoMask: Boolean = brushAutoMask,
        erase: Boolean = brushErase,
    ): AdjustmentDraft = copy(
        brushRadius = radius.coerceIn(0.0005f, 0.5f),
        brushFeather = feather.coerceIn(0f, 100f),
        brushFlow = flow.coerceIn(0f, 100f),
        brushDensity = density.coerceIn(0f, 100f),
        brushAutoMask = autoMask,
        brushErase = erase,
    )

    fun withSpotHealWorkspace(
        activeId: String? = activeSpotHealId,
        mode: String = spotHealMode,
        shape: String = spotHealShape,
        sourceMode: String = spotHealSourceMode,
        radius: Float = spotHealRadius,
        feather: Float = spotHealFeather,
        opacity: Float = spotHealOpacity,
    ): AdjustmentDraft = copy(
        activeSpotHealId = activeId,
        spotHealMode = mode,
        spotHealShape = shape,
        spotHealSourceMode = sourceMode,
        spotHealRadius = radius.coerceIn(0.0005f, 0.25f),
        spotHealFeather = feather.coerceIn(0f, 100f),
        spotHealOpacity = opacity.coerceIn(0f, 100f),
    )

    companion object {
        fun begin(group: AdjustmentGroup, settings: EditSettings, originalAspect: Float = 1f, canvasAspect: Float = 1f): AdjustmentDraft {
            val firstLayer = settings.localMasks.layers.firstOrNull()
            val firstComp = firstLayer?.components?.firstOrNull()
            val firstBrushStroke = firstComp?.brush?.strokes?.lastOrNull()
            val firstSpot = settings.spotHeal.items.firstOrNull()
            return AdjustmentDraft(
                group = group,
                original = settings,
                value = settings,
                geometryPortrait = (originalAspect < 1f) != (settings.geometry.quarterTurns % 2 == 1),
                geometryOriginalAspect = originalAspect,
                geometryCanvasAspect = canvasAspect,
                activeMaskLayerId = if (group == AdjustmentGroup.LOCAL_MASKS) firstLayer?.id else null,
                activeMaskComponentId = if (group == AdjustmentGroup.LOCAL_MASKS) firstComp?.id else null,
                maskToolMode = if (group == AdjustmentGroup.LOCAL_MASKS) (firstComp?.kind?.wireValue ?: "linear_gradient") else "linear_gradient",
                maskOverlayVisible = true,
                brushRadius = (firstBrushStroke?.radius ?: 0.05f).coerceIn(0.0005f, 0.5f),
                brushFeather = (firstBrushStroke?.feather ?: 50f).coerceIn(0f, 100f),
                brushFlow = (firstBrushStroke?.flow ?: 100f).coerceIn(0f, 100f),
                brushDensity = (firstBrushStroke?.density ?: 100f).coerceIn(0f, 100f),
                brushAutoMask = firstBrushStroke?.autoMask ?: false,
                brushErase = firstBrushStroke?.erase ?: false,
                activeSpotHealId = if (group == AdjustmentGroup.SPOT_HEAL) firstSpot?.id else null,
                spotHealMode = firstSpot?.mode?.wireValue ?: "heal",
                spotHealShape = firstSpot?.shape?.wireValue ?: "circle",
                spotHealSourceMode = firstSpot?.sourceMode?.wireValue ?: "auto",
                spotHealRadius = firstSpot?.radius ?: 0.03f,
                spotHealFeather = firstSpot?.feather ?: 50f,
                spotHealOpacity = firstSpot?.opacity ?: 100f,
            )
        }
    }
}
