package com.rawlab.android.editor.canvas

import android.graphics.Bitmap
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.BrushMask
import com.rawlab.android.settings.BrushStroke
import com.rawlab.android.settings.ImageMaskBrush
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.LocalMaskConstants
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskBoolOp
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.MaskPoint
import com.rawlab.android.settings.SpotHealItem
import com.rawlab.android.settings.SpotHealMode
import com.rawlab.android.settings.SpotHealShape
import com.rawlab.android.settings.SpotHealSourceMode
import com.rawlab.android.settings.appendBrushPoint
import com.rawlab.android.settings.decimateMaskPoints
import com.rawlab.android.settings.newMaskComponentId
import com.rawlab.android.settings.newMaskLayerId
import com.rawlab.android.settings.newSpotHealId
import kotlin.math.PI
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.roundToInt
import kotlin.math.sin

internal data class MaskCanvasState(
    val draft: AdjustmentDraft,
    val overlayBitmap: Bitmap? = null,
    val colorEyedropperActive: Boolean = false,
    val onUpdateDraft: (AdjustmentDraft, Boolean) -> Unit = { _, _ -> },
    val onPickColorRange: (Float, Float) -> Unit = { _, _ -> },
    /** 图像蒙版的手动笔画已到上限，这一笔没有画上去。 */
    val onBrushFull: () -> Unit = {},
    val subject: SubjectMaskActions = SubjectMaskActions(),
)

internal interface MaskCanvasGesture {
    val blocksDefaultPanOnDrag: Boolean
    fun tryBegin(downPosition: Offset): Boolean
    fun onMove(canvasPoint: Offset, pastSlop: Boolean)
    fun onUp(canvasPoint: Offset, dragged: Boolean)
    fun cancelOnMultiTouchOrAbort()
}

internal object MaskProjection {
    fun sourceToCanvas(
        src: MaskPoint,
        image: PhotoImageRect,
        srcW: Int,
        srcH: Int,
        geometry: GeometrySettings,
    ): Offset? {
        val out = InspectionGeometryMapper.sourceNormToOutputNorm(
            src.x,
            src.y,
            srcW,
            srcH,
            geometry,
        ) ?: return null
        return Offset(image.left + out.first * image.width, image.top + out.second * image.height)
    }

    fun canvasToOutputNorm(point: Offset, image: PhotoImageRect): Pair<Float, Float>? {
        if (image.width <= 0f || image.height <= 0f) return null
        val ox = (point.x - image.left) / image.width
        val oy = (point.y - image.top) / image.height
        if (!ox.isFinite() || !oy.isFinite()) return null
        return ox to oy
    }

    fun canvasToSource(
        point: Offset,
        image: PhotoImageRect,
        srcW: Int,
        srcH: Int,
        geometry: GeometrySettings,
        clampToUnit: Boolean,
    ): MaskPoint? {
        val (rawOx, rawOy) = canvasToOutputNorm(point, image) ?: return null
        val ox = if (clampToUnit) rawOx.coerceIn(0f, 1f) else rawOx
        val oy = if (clampToUnit) rawOy.coerceIn(0f, 1f) else rawOy
        val mapped = InspectionGeometryMapper.outputNormToSourceNorm(
            ox,
            oy,
            srcW,
            srcH,
            geometry,
        )
        return if (mapped != null) {
            val sx = if (clampToUnit) mapped.first.coerceIn(0f, 1f) else mapped.first.coerceIn(-2f, 3f)
            val sy = if (clampToUnit) mapped.second.coerceIn(0f, 1f) else mapped.second.coerceIn(-2f, 3f)
            MaskPoint(sx, sy)
        } else null
    }
}

internal object MaskGeometryMath {
    fun radialMidFactor(feather: Float, midpoint: Float): Float {
        val inner = 1f - (feather / 100f).coerceIn(0f, 1f)
        val midNorm = (midpoint / 100f).coerceIn(0f, 1f)
        return (inner + (1f - inner) * midNorm).coerceIn(0.02f, 1f)
    }

    fun spotHealSourceRadiusDx(radius: Float, srcW: Int, srcH: Int): Float =
        radius * maxOf(srcW, srcH).toFloat() / maxOf(1, srcW).toFloat()

    fun spotHealRadiusPx(
        target: MaskPoint,
        targetPx: Offset,
        radius: Float,
        srcW: Int,
        srcH: Int,
        minPx: Float,
        projectSource: (MaskPoint) -> Offset?,
    ): Float {
        val dx = spotHealSourceRadiusDx(radius, srcW, srcH)
        if (dx <= 0f) return minPx
        if (target.x + dx <= 1f) {
            projectSource(MaskPoint(target.x + dx, target.y))?.let { edgePx ->
                return (edgePx - targetPx).getDistance().coerceAtLeast(minPx)
            }
        }
        if (target.x - dx >= 0f) {
            projectSource(MaskPoint(target.x - dx, target.y))?.let { edgePx ->
                return (edgePx - targetPx).getDistance().coerceAtLeast(minPx)
            }
        }
        val eps = minOf(dx, 0.02f).coerceAtLeast(1e-4f)
        val stepRight = if (target.x + eps <= 1f) projectSource(MaskPoint(target.x + eps, target.y)) else null
        if (stepRight != null) {
            return (((stepRight - targetPx).getDistance() / eps) * dx).coerceAtLeast(minPx)
        }
        val stepLeft = if (target.x - eps >= 0f) projectSource(MaskPoint(target.x - eps, target.y)) else null
        if (stepLeft != null) {
            return (((stepLeft - targetPx).getDistance() / eps) * dx).coerceAtLeast(minPx)
        }
        return minPx
    }
}

private enum class MaskHandleTarget {
    LINEAR_START,
    LINEAR_END,
    RADIAL_CENTER,
    RADIAL_RX,
    RADIAL_RY,
    SPOT_TARGET,
    SPOT_SOURCE,
}

internal class MaskCanvasGestureSession(
    private val state: MaskCanvasState,
    private val image: PhotoImageRect,
    private val pair: PreviewPair,
    private val hitRadiusPx: Float,
) : MaskCanvasGesture {
    private val srcSize = InspectionGeometryMapper.inferSourceSize(
        pair.nativeWidth,
        pair.nativeHeight,
        pair.renderedGeometry,
    )
    private val beforeDraft: AdjustmentDraft = state.draft
    private var activeHandle: MaskHandleTarget? = null
    private var activeSpotIdForDrag: String? = null
    private var brushStrokeActive = false
    private var imageMaskStroke = false
    private var imageMaskBrush: ImageMaskBrush? = null
    private var brushFullReported = false
    private var spotStrokeActive = false
    private var spotCirclePending = false
    private var eyedropperPending = false
    /** 上一个记下的点在屏幕上的位置。点的疏密按屏幕算，放大后画的短笔画才不会变粗糙或丢掉。 */
    private var lastCanvasPoint: Offset = Offset.Zero
    private var downSourcePoint: MaskPoint? = null
    private var pendingBrushPoints = mutableListOf<MaskPoint>()
    private var pendingSpotPoints = mutableListOf<MaskPoint>()
    private var mutatedDraft = false

    val liveStrokePoints: List<MaskPoint>
        get() = when {
            brushStrokeActive -> pendingBrushPoints
            spotStrokeActive -> pendingSpotPoints
            else -> emptyList()
        }

    override fun tryBegin(downPosition: Offset): Boolean {
        if (beforeDraft.value.isHDREditing) return false
        lastCanvasPoint = downPosition
        val outNorm = MaskProjection.canvasToOutputNorm(downPosition, image) ?: return false
        val insidePhoto = outNorm.first in 0f..1f && outNorm.second in 0f..1f
        if (beforeDraft.group == AdjustmentGroup.LOCAL_MASKS) {
            if (state.colorEyedropperActive) {
                if (!insidePhoto) return false
                eyedropperPending = true
                return true
            }
            val activeComp = activeComponent(beforeDraft)
            if (activeComp?.kind == MaskComponentKind.RASTER) {
                if (!beginBrushStroke(downPosition, insidePhoto)) return false
                imageMaskStroke = true
                imageMaskBrush = activeLayer(beforeDraft)?.let {
                    ImageMaskBrush.begin(beforeDraft.value.localMasks, it.id, beforeDraft.brushErase)
                }
                return true
            }
            if (activeComp != null && activeComp.enabled) {
                when (activeComp.kind) {
                    MaskComponentKind.LINEAR_GRADIENT -> {
                        val sPt = MaskProjection.sourceToCanvas(
                            activeComp.linear.start, image, srcSize.first, srcSize.second, pair.renderedGeometry
                        )
                        val ePt = MaskProjection.sourceToCanvas(
                            activeComp.linear.end, image, srcSize.first, srcSize.second, pair.renderedGeometry
                        )
                        val sDist = sPt?.let { (it - downPosition).getDistance() } ?: Float.MAX_VALUE
                        val eDist = ePt?.let { (it - downPosition).getDistance() } ?: Float.MAX_VALUE
                        if (minOf(sDist, eDist) <= hitRadiusPx) {
                            activeHandle = if (sDist <= eDist) MaskHandleTarget.LINEAR_START else MaskHandleTarget.LINEAR_END
                            return true
                        }
                    }
                    MaskComponentKind.RADIAL_GRADIENT -> {
                        val r = activeComp.radial
                        val rad = r.rotationDeg * PI / 180.0
                        val cosR = cos(rad).toFloat()
                        val sinR = sin(rad).toFloat()
                        val rxSrc = MaskPoint(r.center.x + r.radiusX * cosR, r.center.y + r.radiusX * sinR)
                        val rySrc = MaskPoint(r.center.x - r.radiusY * sinR, r.center.y + r.radiusY * cosR)
                        val cPt = MaskProjection.sourceToCanvas(r.center, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        val rxPt = MaskProjection.sourceToCanvas(rxSrc, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        val ryPt = MaskProjection.sourceToCanvas(rySrc, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        val cDist = cPt?.let { (it - downPosition).getDistance() } ?: Float.MAX_VALUE
                        val xDist = rxPt?.let { (it - downPosition).getDistance() } ?: Float.MAX_VALUE
                        val yDist = ryPt?.let { (it - downPosition).getDistance() } ?: Float.MAX_VALUE
                        val best = minOf(cDist, xDist, yDist)
                        if (best <= hitRadiusPx) {
                            activeHandle = when (best) {
                                xDist -> MaskHandleTarget.RADIAL_RX
                                yDist -> MaskHandleTarget.RADIAL_RY
                                else -> MaskHandleTarget.RADIAL_CENTER
                            }
                            return true
                        }
                    }
                    MaskComponentKind.BRUSH -> return beginBrushStroke(downPosition, insidePhoto)
                    else -> Unit
                }
            }
            return false
        }

        if (beforeDraft.group == AdjustmentGroup.SPOT_HEAL) {
            val selected = beforeDraft.value.spotHeal.items.firstOrNull { it.id == beforeDraft.activeSpotHealId }
            if (selected != null && selected.sourceMode == SpotHealSourceMode.MANUAL && selected.source != null) {
                val srcHandle = MaskProjection.sourceToCanvas(
                    selected.source, image, srcSize.first, srcSize.second, pair.renderedGeometry
                )
                if (srcHandle != null && (srcHandle - downPosition).getDistance() <= hitRadiusPx) {
                    activeHandle = MaskHandleTarget.SPOT_SOURCE
                    activeSpotIdForDrag = selected.id
                    return true
                }
            }
            for (item in beforeDraft.value.spotHeal.items.asReversed()) {
                val tHandle = MaskProjection.sourceToCanvas(
                    item.target, image, srcSize.first, srcSize.second, pair.renderedGeometry
                )
                if (tHandle != null && (tHandle - downPosition).getDistance() <= hitRadiusPx) {
                    activeHandle = MaskHandleTarget.SPOT_TARGET
                    activeSpotIdForDrag = item.id
                    return true
                }
            }
            if (!insidePhoto) return false
            val srcPt = MaskProjection.canvasToSource(
                downPosition, image, srcSize.first, srcSize.second, pair.renderedGeometry, clampToUnit = true
            ) ?: return false
            downSourcePoint = srcPt
            if (beforeDraft.spotHealShape == SpotHealShape.STROKE.wireValue) {
                spotStrokeActive = true
                pendingSpotPoints.add(srcPt)
                return true
            }
            spotCirclePending = true
            return true
        }
        return false
    }

    private fun beginBrushStroke(downPosition: Offset, insidePhoto: Boolean): Boolean {
        if (!insidePhoto) return false
        val srcPt = MaskProjection.canvasToSource(
            downPosition, image, srcSize.first, srcSize.second, pair.renderedGeometry, clampToUnit = false
        ) ?: return false
        if (srcPt.x !in -1f..2f || srcPt.y !in -1f..2f) return false
        brushStrokeActive = true
        pendingBrushPoints.add(srcPt)
        return true
    }

    override val blocksDefaultPanOnDrag: Boolean
        get() = activeHandle != null || brushStrokeActive || spotStrokeActive

    override fun onMove(canvasPoint: Offset, pastSlop: Boolean) {
        if (eyedropperPending || spotCirclePending) return
        val clamp = activeHandle == MaskHandleTarget.SPOT_TARGET || activeHandle == MaskHandleTarget.SPOT_SOURCE || spotStrokeActive
        val srcPt = MaskProjection.canvasToSource(
            canvasPoint, image, srcSize.first, srcSize.second, pair.renderedGeometry, clampToUnit = clamp
        ) ?: return

        if (activeHandle != null) {
            val updated = applyHandleMove(beforeDraft, activeHandle!!, activeSpotIdForDrag, srcPt, inProgress = true)
            if (updated != null) {
                mutatedDraft = true
                state.onUpdateDraft(updated, true)
            }
            return
        }

        if (brushStrokeActive && pastSlop) {
            if (srcPt.x in -1f..2f && srcPt.y in -1f..2f) {
                if (imageMaskStroke) {
                    pendingBrushPoints.appendBrushPoint(srcPt, beforeDraft.brushRadius)
                } else if ((canvasPoint - lastCanvasPoint).getDistance() >= 2f) {
                    pendingBrushPoints.add(srcPt)
                    lastCanvasPoint = canvasPoint
                }
                val updated = commitBrushStroke(beforeDraft, pendingBrushPoints, inProgress = true)
                if (updated != null) {
                    mutatedDraft = true
                    state.onUpdateDraft(updated, true)
                }
            }
            return
        }

        if (spotStrokeActive && pastSlop) {
            if ((canvasPoint - lastCanvasPoint).getDistance() >= 2f) {
                pendingSpotPoints.add(srcPt)
                lastCanvasPoint = canvasPoint
            }
            if (pendingSpotPoints.size >= 2) {
                val updated = commitSpotStroke(beforeDraft, pendingSpotPoints, inProgress = true)
                if (updated != null) {
                    mutatedDraft = true
                    state.onUpdateDraft(updated, true)
                }
            }
        }
    }

    override fun onUp(canvasPoint: Offset, dragged: Boolean) {
        if (eyedropperPending) {
            if (!dragged) {
                val out = MaskProjection.canvasToOutputNorm(lastCanvasPoint, image)
                if (out != null && out.first in 0f..1f && out.second in 0f..1f) {
                    state.onPickColorRange(out.first, out.second)
                }
            }
            return
        }
        if (spotCirclePending) {
            if (!dragged) {
                val pt = downSourcePoint ?: return
                val updated = addSpotCircle(beforeDraft, pt)
                if (updated != null) {
                    state.onUpdateDraft(updated, false)
                }
            }
            return
        }
        if (activeHandle != null) {
            if (activeHandle == MaskHandleTarget.SPOT_TARGET && !dragged) {
                val id = activeSpotIdForDrag ?: return
                val item = beforeDraft.value.spotHeal.items.firstOrNull { it.id == id } ?: return
                state.onUpdateDraft(
                    beforeDraft.withSpotHealWorkspace(
                        activeId = item.id,
                        mode = item.mode.wireValue,
                        shape = item.shape.wireValue,
                        sourceMode = item.sourceMode.wireValue,
                        radius = item.radius,
                        feather = item.feather,
                        opacity = item.opacity,
                    ),
                    false,
                )
                return
            }
            val clamp = activeHandle == MaskHandleTarget.SPOT_TARGET || activeHandle == MaskHandleTarget.SPOT_SOURCE
            val srcPt = MaskProjection.canvasToSource(
                canvasPoint, image, srcSize.first, srcSize.second, pair.renderedGeometry, clampToUnit = clamp
            )
            val finalDraft = if (srcPt != null) applyHandleMove(beforeDraft, activeHandle!!, activeSpotIdForDrag, srcPt, inProgress = false) else null
            if (finalDraft != null) {
                state.onUpdateDraft(finalDraft, false)
            } else if (mutatedDraft) {
                state.onUpdateDraft(beforeDraft, false)
            }
            return
        }
        if (brushStrokeActive) {
            val srcPt = MaskProjection.canvasToSource(
                canvasPoint, image, srcSize.first, srcSize.second, pair.renderedGeometry, clampToUnit = false
            )
            if (srcPt != null && srcPt.x in -1f..2f && srcPt.y in -1f..2f && pendingBrushPoints.isEmpty()) {
                pendingBrushPoints.add(srcPt)
            }
            val updated = commitBrushStroke(beforeDraft, pendingBrushPoints, inProgress = false)
            if (updated != null) {
                state.onUpdateDraft(updated, false)
            } else if (mutatedDraft) {
                state.onUpdateDraft(beforeDraft, false)
            }
            return
        }
        if (spotStrokeActive) {
            val srcPt = MaskProjection.canvasToSource(
                canvasPoint, image, srcSize.first, srcSize.second, pair.renderedGeometry, clampToUnit = true
            )
            if (srcPt != null && pendingSpotPoints.size == 1 && (canvasPoint - lastCanvasPoint).getDistance() >= 1f) {
                pendingSpotPoints.add(srcPt)
            }
            if (pendingSpotPoints.size >= 2) {
                val updated = commitSpotStroke(beforeDraft, pendingSpotPoints, inProgress = false)
                if (updated != null) state.onUpdateDraft(updated, false)
            } else if (mutatedDraft) {
                state.onUpdateDraft(beforeDraft, false)
            }
        }
    }

    override fun cancelOnMultiTouchOrAbort() {
        activeHandle = null; activeSpotIdForDrag = null; downSourcePoint = null
        brushStrokeActive = false; imageMaskStroke = false; imageMaskBrush = null; brushFullReported = false
        spotStrokeActive = false; spotCirclePending = false; eyedropperPending = false
        pendingBrushPoints.clear(); pendingSpotPoints.clear()
        if (mutatedDraft) {
            mutatedDraft = false
            state.onUpdateDraft(beforeDraft, false)
        }
    }

    private fun activeLayer(draft: AdjustmentDraft): LocalMaskLayer? =
        draft.value.localMasks.layers.firstOrNull { it.id == draft.activeMaskLayerId }
            ?: draft.value.localMasks.layers.firstOrNull()

    private fun activeComponent(draft: AdjustmentDraft): LocalMaskComponent? {
        val layer = activeLayer(draft) ?: return null
        return layer.components.firstOrNull { it.id == draft.activeMaskComponentId }
            ?: layer.components.firstOrNull()
    }

    private fun applyHandleMove(
        base: AdjustmentDraft,
        handle: MaskHandleTarget,
        spotId: String?,
        srcPt: MaskPoint, inProgress: Boolean,
    ): AdjustmentDraft? {
        if (handle == MaskHandleTarget.SPOT_TARGET || handle == MaskHandleTarget.SPOT_SOURCE) {
            val id = spotId ?: return null
            val items = base.value.spotHeal.items.map { item ->
                if (item.id != id) item else if (handle == MaskHandleTarget.SPOT_SOURCE) {
                    item.copy(sourceMode = SpotHealSourceMode.MANUAL, source = srcPt)
                } else {
                    val dx = srcPt.x - item.target.x
                    val dy = srcPt.y - item.target.y
                    val movedPts = if (item.shape == SpotHealShape.STROKE) {
                        item.points.map { p -> MaskPoint((p.x + dx).coerceIn(0f, 1f), (p.y + dy).coerceIn(0f, 1f)) }
                    } else item.points
                    item.copy(target = srcPt, points = movedPts)
                }
            }
            val nextEdits = base.value.copy(spotHeal = base.value.spotHeal.copy(items = items))
            return base.update(nextEdits, interactive = inProgress).withSpotHealWorkspace(activeId = id)
        }

        val layer = base.value.localMasks.layers.firstOrNull { it.id == base.activeMaskLayerId }
            ?: base.value.localMasks.layers.firstOrNull()
            ?: return null
        val comp = layer.components.firstOrNull { it.id == base.activeMaskComponentId }
            ?: layer.components.firstOrNull()
            ?: return null
        val nextComp = when (handle) {
            MaskHandleTarget.LINEAR_START -> comp.copy(
                linear = comp.linear.copy(start = MaskPoint(srcPt.x.coerceIn(-2f, 3f), srcPt.y.coerceIn(-2f, 3f)))
            )
            MaskHandleTarget.LINEAR_END -> comp.copy(
                linear = comp.linear.copy(end = MaskPoint(srcPt.x.coerceIn(-2f, 3f), srcPt.y.coerceIn(-2f, 3f)))
            )
            MaskHandleTarget.RADIAL_CENTER -> comp.copy(
                radial = comp.radial.copy(center = MaskPoint(srcPt.x.coerceIn(-2f, 3f), srcPt.y.coerceIn(-2f, 3f)))
            )
            MaskHandleTarget.RADIAL_RX -> {
                val dx = srcPt.x - comp.radial.center.x
                val dy = srcPt.y - comp.radial.center.y
                val dist = hypot(dx, dy).coerceIn(0.0001f, 4f)
                val deg = (atan2(dy.toDouble(), dx.toDouble()) * 180.0 / PI).toFloat().coerceIn(-180f, 180f)
                comp.copy(radial = comp.radial.copy(radiusX = dist, rotationDeg = deg))
            }
            MaskHandleTarget.RADIAL_RY -> {
                val dx = srcPt.x - comp.radial.center.x
                val dy = srcPt.y - comp.radial.center.y
                val dist = hypot(dx, dy).coerceIn(0.0001f, 4f)
                comp.copy(radial = comp.radial.copy(radiusY = dist))
            }
            else -> comp
        }
        val nextLayers = base.value.localMasks.layers.map { l ->
            if (l.id != layer.id) l else l.copy(components = l.components.map { if (it.id == comp.id) nextComp else it })
        }
        val nextEdits = base.value.copy(localMasks = base.value.localMasks.copy(layers = nextLayers))
        return base.update(nextEdits, interactive = inProgress)
    }

    private fun commitBrushStroke(
        base: AdjustmentDraft,
        rawPoints: List<MaskPoint>,
        inProgress: Boolean,
    ): AdjustmentDraft? {
        if (rawPoints.isEmpty()) return null
        val stroke = BrushStroke(
            radius = base.brushRadius.coerceIn(0.0005f, 0.5f),
            feather = base.brushFeather.coerceIn(0f, 100f),
            flow = base.brushFlow.coerceIn(0f, 100f),
            density = base.brushDensity.coerceIn(0f, 100f),
            autoMask = base.brushAutoMask,
            erase = base.brushErase,
            points = decimateMaskPoints(rawPoints, LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE),
        )
        val masks = if (imageMaskStroke) imageMaskBrush?.paint(rawPoints, stroke) else addingToBrush(base, stroke)
        if (masks == null) {
            if (imageMaskStroke && !brushFullReported) state.onBrushFull()
            brushFullReported = true
            return null
        }
        return base.update(base.value.copy(localMasks = masks), interactive = inProgress)
    }

    private fun addingToBrush(base: AdjustmentDraft, stroke: BrushStroke): LocalMaskStackSettings? {
        val masks = base.value.localMasks
        val layer = activeLayer(base) ?: return null
        val comp = layer.components.firstOrNull { it.id == base.activeMaskComponentId && it.kind == MaskComponentKind.BRUSH }
            ?: layer.components.firstOrNull { it.kind == MaskComponentKind.BRUSH }
            ?: return null
        if (comp.brush.strokes.size >= LocalMaskConstants.MAX_BRUSH_STROKES_PER_COMPONENT ||
            masks.totalBrushPoints + stroke.points.size > LocalMaskConstants.MAX_TOTAL_BRUSH_POINTS
        ) {
            return null
        }
        val nextComp = comp.copy(brush = BrushMask(comp.brush.strokes + stroke))
        return masks.copy(layers = masks.layers.map { l ->
            if (l.id != layer.id) l else l.copy(components = l.components.map { if (it.id == comp.id) nextComp else it })
        })
    }

    private fun addSpotCircle(base: AdjustmentDraft, pt: MaskPoint): AdjustmentDraft? {
        val currentItems = base.value.spotHeal.items
        if (currentItems.size >= LocalMaskConstants.MAX_SPOT_ITEMS) return null
        val mode = runCatching { SpotHealMode.fromWire(base.spotHealMode) }.getOrDefault(SpotHealMode.HEAL)
        val srcMode = runCatching { SpotHealSourceMode.fromWire(base.spotHealSourceMode) }.getOrDefault(SpotHealSourceMode.AUTO)
        val source = if (srcMode == SpotHealSourceMode.MANUAL) {
            MaskPoint((pt.x + 0.08f).coerceIn(0.02f, 0.98f), (pt.y - 0.05f).coerceIn(0.02f, 0.98f))
        } else null
        val item = SpotHealItem(
            id = newSpotHealId(),
            mode = mode,
            shape = SpotHealShape.CIRCLE,
            sourceMode = srcMode,
            enabled = true,
            radius = base.spotHealRadius.coerceIn(0.0005f, 0.25f),
            feather = base.spotHealFeather.coerceIn(0f, 100f),
            opacity = base.spotHealOpacity.coerceIn(0f, 100f),
            target = pt,
            source = source,
            points = emptyList(),
        )
        val nextEdits = base.value.copy(spotHeal = base.value.spotHeal.copy(items = currentItems + item))
        return base.update(nextEdits, interactive = false).withSpotHealWorkspace(activeId = item.id)
    }

    private fun commitSpotStroke(base: AdjustmentDraft, rawPoints: List<MaskPoint>, inProgress: Boolean): AdjustmentDraft? {
        if (rawPoints.size < 2) return null
        val decimated = decimateMaskPoints(rawPoints, LocalMaskConstants.MAX_SPOT_STROKE_POINTS)
        val currentItems = base.value.spotHeal.items
        val totalPts = currentItems.sumOf { if (it.shape == SpotHealShape.STROKE) it.points.size else 0 }
        if (currentItems.size >= LocalMaskConstants.MAX_SPOT_ITEMS ||
            totalPts + decimated.size > LocalMaskConstants.MAX_TOTAL_SPOT_STROKE_POINTS
        ) {
            return null
        }
        val mode = runCatching { SpotHealMode.fromWire(base.spotHealMode) }.getOrDefault(SpotHealMode.HEAL)
        val srcMode = runCatching { SpotHealSourceMode.fromWire(base.spotHealSourceMode) }.getOrDefault(SpotHealSourceMode.AUTO)
        val target = decimated.first()
        val source = if (srcMode == SpotHealSourceMode.MANUAL) {
            MaskPoint((target.x + 0.08f).coerceIn(0.02f, 0.98f), (target.y - 0.05f).coerceIn(0.02f, 0.98f))
        } else null
        val item = SpotHealItem(
            id = newSpotHealId(),
            mode = mode,
            shape = SpotHealShape.STROKE,
            sourceMode = srcMode,
            enabled = true,
            radius = base.spotHealRadius.coerceIn(0.0005f, 0.25f),
            feather = base.spotHealFeather.coerceIn(0f, 100f),
            opacity = base.spotHealOpacity.coerceIn(0f, 100f),
            target = target,
            source = source,
            points = decimated,
        )
        val nextEdits = base.value.copy(spotHeal = base.value.spotHeal.copy(items = currentItems + item))
        return base.update(nextEdits, interactive = inProgress).withSpotHealWorkspace(activeId = item.id)
    }
}

@Composable
internal fun MaskSpotCanvasOverlay(
    maskCanvas: MaskCanvasState,
    image: PhotoImageRect,
    pair: PreviewPair,
) {
    val draft = maskCanvas.draft
    val srcSize = InspectionGeometryMapper.inferSourceSize(
        pair.nativeWidth,
        pair.nativeHeight,
        pair.renderedGeometry,
    )
    Canvas(Modifier.fillMaxSize().testTag("mask-spot-canvas-overlay")) {
        if (draft.group == AdjustmentGroup.LOCAL_MASKS) {
            val overlay = maskCanvas.overlayBitmap
            if (draft.maskOverlayVisible && overlay != null && !overlay.isRecycled) {
                drawImage(
                    image = overlay.asImageBitmap(),
                    dstOffset = IntOffset(image.left.roundToInt(), image.top.roundToInt()),
                    dstSize = IntSize(image.width.roundToInt().coerceAtLeast(1), image.height.roundToInt().coerceAtLeast(1)),
                )
            }
            val layer = draft.value.localMasks.layers.firstOrNull { it.id == draft.activeMaskLayerId }
                ?: draft.value.localMasks.layers.firstOrNull()
            val comp = layer?.components?.firstOrNull { it.id == draft.activeMaskComponentId }
                ?: layer?.components?.firstOrNull()
            if (comp != null && comp.enabled) {
                when (comp.kind) {
                    MaskComponentKind.LINEAR_GRADIENT -> {
                        val s = MaskProjection.sourceToCanvas(comp.linear.start, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        val e = MaskProjection.sourceToCanvas(comp.linear.end, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        if (s != null && e != null) {
                            drawLine(Color.White.copy(alpha = 0.85f), s, e, strokeWidth = 2.dp.toPx())
                            drawCircle(Color.Black, 10.dp.toPx(), s, style = Stroke(3.dp.toPx()))
                            drawCircle(Color.White, 10.dp.toPx(), s, style = Stroke(1.8.dp.toPx()))
                            drawCircle(Color.Black, 10.dp.toPx(), e, style = Stroke(3.dp.toPx()))
                            drawCircle(Color.Cyan, 10.dp.toPx(), e, style = Stroke(1.8.dp.toPx()))
                        }
                    }
                    MaskComponentKind.RADIAL_GRADIENT -> {
                        val r = comp.radial
                        val rad = r.rotationDeg * PI / 180.0
                        val cosR = cos(rad).toFloat()
                        val sinR = sin(rad).toFloat()
                        val ellipsePath = Path()
                        var started = false
                        for (i in 0..48) {
                            val a = (i.toDouble() / 48.0) * 2.0 * PI
                            val lx = r.radiusX * cos(a).toFloat()
                            val ly = r.radiusY * sin(a).toFloat()
                            val sx = r.center.x + lx * cosR - ly * sinR
                            val sy = r.center.y + lx * sinR + ly * cosR
                            val pt = MaskProjection.sourceToCanvas(MaskPoint(sx, sy), image, srcSize.first, srcSize.second, pair.renderedGeometry)
                            if (pt != null) {
                                if (!started) { ellipsePath.moveTo(pt.x, pt.y); started = true } else ellipsePath.lineTo(pt.x, pt.y)
                            }
                        }
                        if (started) {
                            drawPath(ellipsePath, Color.Black.copy(alpha = 0.65f), style = Stroke(3.dp.toPx()))
                            drawPath(ellipsePath, Color.White, style = Stroke(1.6.dp.toPx()))
                        }
                        val midFactor = MaskGeometryMath.radialMidFactor(r.feather, r.midpoint)
                        val innerPath = Path()
                        var innerStarted = false
                        for (i in 0..48) {
                            val a = (i.toDouble() / 48.0) * 2.0 * PI
                            val lx = r.radiusX * midFactor * cos(a).toFloat()
                            val ly = r.radiusY * midFactor * sin(a).toFloat()
                            val sx = r.center.x + lx * cosR - ly * sinR
                            val sy = r.center.y + lx * sinR + ly * cosR
                            val pt = MaskProjection.sourceToCanvas(MaskPoint(sx, sy), image, srcSize.first, srcSize.second, pair.renderedGeometry)
                            if (pt != null) {
                                if (!innerStarted) { innerPath.moveTo(pt.x, pt.y); innerStarted = true } else innerPath.lineTo(pt.x, pt.y)
                            }
                        }
                        if (innerStarted) {
                            drawPath(
                                innerPath,
                                Color.White.copy(alpha = 0.7f),
                                style = Stroke(1.2.dp.toPx(), pathEffect = PathEffect.dashPathEffect(floatArrayOf(10f, 8f))),
                            )
                        }
                        val c = MaskProjection.sourceToCanvas(r.center, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        val rx = MaskProjection.sourceToCanvas(MaskPoint(r.center.x + r.radiusX * cosR, r.center.y + r.radiusX * sinR), image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        val ry = MaskProjection.sourceToCanvas(MaskPoint(r.center.x - r.radiusY * sinR, r.center.y + r.radiusY * cosR), image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        c?.let {
                            drawCircle(Color.Black, 9.dp.toPx(), it, style = Stroke(3.dp.toPx()))
                            drawCircle(Color.White, 9.dp.toPx(), it, style = Stroke(1.8.dp.toPx()))
                        }
                        rx?.let {
                            drawCircle(Color.Black, 7.dp.toPx(), it, style = Stroke(2.8.dp.toPx()))
                            drawCircle(Color.Cyan, 7.dp.toPx(), it, style = Stroke(1.6.dp.toPx()))
                        }
                        ry?.let {
                            drawCircle(Color.Black, 7.dp.toPx(), it, style = Stroke(2.8.dp.toPx()))
                            drawCircle(Color.Cyan, 7.dp.toPx(), it, style = Stroke(1.6.dp.toPx()))
                        }
                    }
                    else -> Unit
                }
            }
        } else if (draft.group == AdjustmentGroup.SPOT_HEAL) {
            for (item in draft.value.spotHeal.items) {
                val selected = item.id == draft.activeSpotHealId
                val color = if (selected) Color(0xFF38BDF8) else Color.White.copy(alpha = 0.75f)
                val targetPx = MaskProjection.sourceToCanvas(item.target, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                val radiusPx = if (targetPx != null) {
                    MaskGeometryMath.spotHealRadiusPx(
                        target = item.target,
                        targetPx = targetPx,
                        radius = item.radius,
                        srcW = srcSize.first,
                        srcH = srcSize.second,
                        minPx = 6.dp.toPx(),
                    ) { pt ->
                        MaskProjection.sourceToCanvas(pt, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                    }
                } else {
                    16.dp.toPx()
                }
                if (item.shape == SpotHealShape.STROKE && item.points.size >= 2) {
                    val path = Path()
                    var started = false
                    for (pt in item.points) {
                        val px = MaskProjection.sourceToCanvas(pt, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                        if (px != null) {
                            if (!started) { path.moveTo(px.x, px.y); started = true } else path.lineTo(px.x, px.y)
                        }
                    }
                    if (started) {
                        drawPath(path, color.copy(alpha = 0.55f), style = Stroke(width = radiusPx * 2f, cap = StrokeCap.Round, join = StrokeJoin.Round))
                        drawPath(path, color, style = Stroke(width = 2.dp.toPx(), cap = StrokeCap.Round, join = StrokeJoin.Round))
                    }
                } else if (targetPx != null) {
                    drawCircle(Color.Black.copy(alpha = 0.5f), radiusPx, targetPx, style = Stroke(3.dp.toPx()))
                    drawCircle(color, radiusPx, targetPx, style = Stroke(1.6.dp.toPx()))
                }
                if (item.sourceMode == SpotHealSourceMode.MANUAL && item.source != null && targetPx != null) {
                    val srcPx = MaskProjection.sourceToCanvas(item.source, image, srcSize.first, srcSize.second, pair.renderedGeometry)
                    if (srcPx != null) {
                        drawLine(
                            color = color,
                            start = targetPx,
                            end = srcPx,
                            strokeWidth = 1.5.dp.toPx(),
                            pathEffect = PathEffect.dashPathEffect(floatArrayOf(10f, 8f)),
                        )
                        drawCircle(Color.Black.copy(alpha = 0.6f), radiusPx, srcPx, style = Stroke(2.8.dp.toPx()))
                        drawCircle(Color(0xFFFACC15), radiusPx, srcPx, style = Stroke(1.5.dp.toPx()))
                    }
                }
            }
        }
    }
}
