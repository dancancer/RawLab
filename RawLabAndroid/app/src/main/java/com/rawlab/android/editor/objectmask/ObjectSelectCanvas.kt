package com.rawlab.android.editor.objectmask

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.systemGestureExclusion
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.clipRect
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.IntSize
import androidx.compose.ui.unit.dp
import com.rawlab.android.editor.canvas.MaskCanvasGesture
import com.rawlab.android.editor.canvas.MaskCanvasGestureSession
import com.rawlab.android.editor.canvas.MaskCanvasState
import com.rawlab.android.editor.canvas.MaskProjection
import com.rawlab.android.editor.canvas.MaskSpotCanvasOverlay
import com.rawlab.android.editor.canvas.PhotoImageRect
import com.rawlab.android.editor.canvas.PhotoViewport
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.settings.MaskPoint
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

/**
 * 「选择物体」在画布上的手势：单指拖动框选，单指轻点加/去点，点到已有圆点 12 dp 内则删掉该点。
 * 双指缩放平移由上层 PhotoCanvas 通过 [cancelOnMultiTouchOrAbort] 取消本次拖动并接管。
 * [minimumBoxSidePx] 为 24 dp，点命中半径为其一半（12 dp）。
 */
internal class ObjectSelectGestureSession(
    private val actions: ObjectSelectActions,
    private val image: PhotoImageRect,
    private val pair: PreviewPair,
    private val minimumBoxSidePx: Float,
) : MaskCanvasGesture {
    private val sourceSize = InspectionGeometryMapper.inferSourceSize(pair.nativeWidth, pair.nativeHeight, pair.renderedGeometry)
    private val pointHitRadiusPx = minimumBoxSidePx * 0.5f
    private var down = Offset.Zero
    private var moved = false
    private var aborted = false

    override val blocksDefaultPanOnDrag: Boolean get() = true

    override fun tryBegin(downPosition: Offset): Boolean {
        // 允许从照片外但仍在照片面板内的区域开始拖框，抬手时裁切到照片内；轻点则要求落在照片内。
        down = downPosition
        moved = false
        aborted = false
        actions.setDrag(ObjectDrag(downPosition, downPosition, moved = false))
        return true
    }

    override fun onMove(canvasPoint: Offset, pastSlop: Boolean) {
        if (aborted || !actions.isDragging()) {
            aborted = true
            return
        }
        if (pastSlop) moved = true
        actions.setDrag(ObjectDrag(down, canvasPoint, moved))
    }

    override fun onUp(canvasPoint: Offset, dragged: Boolean) {
        // 返回键在拖动中途取消了拖动时，松手不得再提交框选或点击。
        if (aborted || !actions.isDragging()) {
            aborted = true
            actions.setDrag(null)
            return
        }
        val wasDrag = moved || dragged
        actions.setDrag(null)
        if (wasDrag) {
            val corners = clippedScreenCorners(down, canvasPoint, image) ?: return
            val width = corners[1].x - corners[0].x
            val height = corners[2].y - corners[0].y
            if (min(width, height) < minimumBoxSidePx) return
            val mapped = corners.mapNotNull(::toSource)
            if (mapped.size != 4) return
            val area = ObjectBox(
                x0 = mapped.minOf { it.x }.toDouble(),
                y0 = mapped.minOf { it.y }.toDouble(),
                x1 = mapped.maxOf { it.x }.toDouble(),
                y1 = mapped.maxOf { it.y }.toDouble(),
            )
            actions.draw(area)
        } else {
            // 轻点按落点判定，且只在照片内有效（C5）。
            if (down.x !in image.left..image.right || down.y !in image.top..image.bottom) return
            val clicked = toSource(down) ?: return
            val points = actions.state.prompt.points
            var bestIndex: Int? = null
            var bestDist = Float.POSITIVE_INFINITY
            for (index in points.indices) {
                val screen = toCanvas(MaskPoint(points[index].x.toFloat(), points[index].y.toFloat())) ?: continue
                val dist = (screen - down).getDistance()
                if (dist <= pointHitRadiusPx && dist < bestDist) {
                    bestDist = dist
                    bestIndex = index
                }
            }
            actions.click(clicked.x.toDouble(), clicked.y.toDouble(), bestIndex)
        }
    }

    override fun cancelOnMultiTouchOrAbort() {
        aborted = true
        actions.setDrag(null)
        moved = false
    }

    private fun toSource(point: Offset): MaskPoint? =
        MaskProjection.canvasToSource(point, image, sourceSize.first, sourceSize.second, pair.renderedGeometry, clampToUnit = true)

    private fun toCanvas(point: MaskPoint): Offset? =
        MaskProjection.sourceToCanvas(point, image, sourceSize.first, sourceSize.second, pair.renderedGeometry)
}

/** 屏幕拖动框裁切到照片范围后的四角（顺时针）。无面积时返回 null。 */
internal fun clippedScreenCorners(start: Offset, end: Offset, image: PhotoImageRect): List<Offset>? {
    val left = max(min(start.x, end.x), image.left)
    val top = max(min(start.y, end.y), image.top)
    val right = min(max(start.x, end.x), image.right)
    val bottom = min(max(start.y, end.y), image.bottom)
    if (right <= left || bottom <= top) return null
    return listOf(Offset(left, top), Offset(right, top), Offset(right, bottom), Offset(left, bottom))
}

/**
 * 画布 [area] 左右两边不要当成返回手势的地方，否则从那里往里拖会退出「选择物体」，框也就没了。
 * 系统每一边最多让出 200dp 高：先给手指能抓到 [corners] 的地方，剩下的从照片看得见的上沿往下给，因为框多半从上面的角画起。
 * [image] 是整张照片，放大后上沿在画布外。
 */
internal fun edgesKeptFromBack(area: PhotoViewport, image: PhotoImageRect, corners: List<Offset>, hitRadiusPx: Float, dp: Float): List<Rect> {
    val width = 40 * dp  // 返回手势的灵敏度调到最高时有这么宽
    return listOf(0f, area.width - width).flatMap { left ->
        val grips = corners.filter { it.x + hitRadiusPx > left && it.x - hitRadiusPx < left + width }
            .map { Rect(left, maxOf(it.y - hitRadiusPx, 0f), left + width, minOf(it.y + hitRadiusPx, area.height)) }
            .filter { it.height > 0f }
        val rest = 200 * dp - grips.map { it.height }.sum()
        val top = maxOf(image.top, 0f)
        val photo = Rect(left, top, left + width, minOf(top + rest, image.bottom, area.height))
        if (image.left < photo.right && image.right > left) grips + photo else grips
    }
}

/**
 * 单指在照片上按下时开始的操作：「选择物体」打开时画框和点选，其他时候给画笔和手柄。
 * 「主体」图层不是用户动手加的，屏幕晚一两帧才跟上。这时按下的一笔要从最新的草稿画起，否则写回时会盖掉它。
 */
internal fun MaskCanvasState.gesture(image: PhotoImageRect, pair: PreviewPair, hitRadiusPx: Float): MaskCanvasGesture =
    if (subject.objectSelect.state.isOpen) ObjectSelectGestureSession(subject.objectSelect, image, pair, hitRadiusPx)
    else MaskCanvasGestureSession(copy(draft = subject.latestDraft() ?: draft), image, pair, hitRadiusPx)

/** 根据当前是否打开「选择物体」，在照片上切换渲染物体选区或常规蒙版手柄，避免给 PhotoCanvas 增加行数。 */
@Composable
internal fun ActiveMaskCanvasOverlay(
    maskCanvas: MaskCanvasState,
    area: PhotoViewport,
    image: PhotoImageRect,
    pair: PreviewPair,
    hitRadiusPx: Float,
) {
    if (maskCanvas.subject.objectSelect.state.isOpen) {
        ObjectSelectOverlay(maskCanvas, area, image, pair, hitRadiusPx)
    } else {
        MaskSpotCanvasOverlay(maskCanvas, image, pair)
    }
}

/** 工具打开时只画选区覆盖图、框和正负标记点，隐藏其他图层的手柄，并让出左右系统返回手势区。 */
@Composable
internal fun ObjectSelectOverlay(
    maskCanvas: MaskCanvasState,
    area: PhotoViewport,
    image: PhotoImageRect,
    pair: PreviewPair,
    hitRadiusPx: Float,
) {
    val objectState = maskCanvas.subject.objectSelect.state
    val srcSize = InspectionGeometryMapper.inferSourceSize(pair.nativeWidth, pair.nativeHeight, pair.renderedGeometry)
    fun toCanvas(point: MaskPoint): Offset? =
        MaskProjection.sourceToCanvas(point, image, srcSize.first, srcSize.second, pair.renderedGeometry)

    val boxCorners = objectState.drag?.takeIf { it.moved }?.let { clippedScreenCorners(it.start, it.end, image) }
        ?: objectState.prompt.box?.let { box ->
            listOf(
                MaskPoint(box.x0.toFloat(), box.y0.toFloat()),
                MaskPoint(box.x1.toFloat(), box.y0.toFloat()),
                MaskPoint(box.x1.toFloat(), box.y1.toFloat()),
                MaskPoint(box.x0.toFloat(), box.y1.toFloat()),
            ).mapNotNull(::toCanvas).takeIf { it.size == 4 }
        }.orEmpty()

    for (edge in edgesKeptFromBack(area, image, boxCorners, hitRadiusPx, LocalDensity.current.density)) {
        Spacer(Modifier.fillMaxSize().systemGestureExclusion { edge })
    }

    val overlayImage = remember(maskCanvas.overlayBitmap) {
        maskCanvas.overlayBitmap?.takeUnless { it.isRecycled }?.asImageBitmap()
    }
    Canvas(Modifier.fillMaxSize().testTag("object.overlay")) {
        clipRect(image.left, image.top, image.right, image.bottom) {
            if (overlayImage != null) {
                drawImage(
                    image = overlayImage,
                    dstOffset = IntOffset(image.left.roundToInt(), image.top.roundToInt()),
                    dstSize = IntSize(image.width.roundToInt().coerceAtLeast(1), image.height.roundToInt().coerceAtLeast(1)),
                )
            }
            if (boxCorners.size == 4) {
                val outline = Path().apply {
                    boxCorners.forEachIndexed { index, pt -> if (index == 0) moveTo(pt.x, pt.y) else lineTo(pt.x, pt.y) }
                    close()
                }
                drawPath(outline, Color.Black.copy(alpha = 0.65f), style = Stroke(3.dp.toPx()))
                drawPath(outline, Color.White, style = Stroke(1.5.dp.toPx()))
            }
            for (point in objectState.prompt.points) {
                val center = toCanvas(MaskPoint(point.x.toFloat(), point.y.toFloat())) ?: continue
                drawPointMark(center, add = point.add)
            }
        }
    }
}

private fun DrawScope.drawPointMark(center: Offset, add: Boolean) {
    val radius = 8.dp.toPx()
    val stroke = 1.5.dp.toPx()
    val halfArm = 4.5.dp.toPx()
    val barWidth = 2.dp.toPx()
    val fill = if (add) Color.White else Color.Black
    val ink = if (add) Color.Black else Color.White
    drawCircle(fill, radius, center)
    drawCircle(ink, radius, center, style = Stroke(stroke))
    drawRect(ink, Offset(center.x - halfArm, center.y - barWidth * 0.5f), Size(halfArm * 2f, barWidth))
    if (add) {
        drawRect(ink, Offset(center.x - barWidth * 0.5f, center.y - halfArm), Size(barWidth, halfArm * 2f))
    }
}
