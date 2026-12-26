package com.rawlab.android.editor.canvas

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.systemGestureExclusion
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Rect
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.unit.dp
import com.rawlab.android.editor.SubjectMaskPhase
import com.rawlab.android.editor.SubjectMaskUiState
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.inspection.InspectionGeometryMapper
import com.rawlab.android.editor.objectmask.ObjectSelectGestureSession
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.engine.SubjectBox
import com.rawlab.android.settings.MaskPoint

/**
 * 单指在照片上按下时开始的操作：框选打开时画框，识别中还给画笔。
 * 「主体」图层不是用户动手加的，屏幕晚一两帧才跟上。这时按下的一笔要从最新的草稿画起，否则写回时会盖掉它。
 */
internal fun MaskCanvasState.gesture(image: PhotoImageRect, pair: PreviewPair, hitRadiusPx: Float): MaskCanvasGesture =
    if (subject.objectSelect.state.isOpen) ObjectSelectGestureSession(subject.objectSelect, image, pair, hitRadiusPx)
    else if (subject.state.boxMode && subject.state.phase != SubjectMaskPhase.Detecting) SubjectBoxGestureSession(subject, image, pair, hitRadiusPx)
    else MaskCanvasGestureSession(copy(draft = subject.latestDraft() ?: draft), image, pair, hitRadiusPx)

/** 框记在蒙版坐标里，这里换成屏幕位置，或者反过来。 */
private class SubjectBoxProjection(private val image: PhotoImageRect, private val pair: PreviewPair) {
    private val source = InspectionGeometryMapper.inferSourceSize(pair.nativeWidth, pair.nativeHeight, pair.renderedGeometry)

    fun toSource(point: Offset): MaskPoint? =
        MaskProjection.canvasToSource(point, image, source.first, source.second, pair.renderedGeometry, clampToUnit = true)

    /** 四个角依次绕框一圈。照片拉直或做过透视时，屏幕上不是矩形。 */
    fun corners(box: SubjectBox): List<Offset>? =
        listOf(MaskPoint(box.x0, box.y0), MaskPoint(box.x1, box.y0), MaskPoint(box.x1, box.y1), MaskPoint(box.x0, box.y1))
            .mapNotNull { MaskProjection.sourceToCanvas(it, image, source.first, source.second, pair.renderedGeometry) }
            .takeIf { it.size == 4 }

    /** 屏幕上最短的那条边。 */
    fun shortestSide(corners: List<Offset>): Float = corners.indices.minOf { (corners[it] - corners[(it + 1) % 4]).getDistance() }
}

/** 拖四角改大小，拖中间移动，在框外拖就重画。任一边在屏幕上短于 [hitRadiusPx] 的框不算，保留原来的。 */
internal class SubjectBoxGestureSession(
    private val subject: SubjectMaskActions,
    image: PhotoImageRect,
    pair: PreviewPair,
    private val hitRadiusPx: Float,
) : MaskCanvasGesture {
    private val projection = SubjectBoxProjection(image, pair)
    private val before = subject.state.box
    private var down = Offset.Zero
    private var start = MaskPoint(0f, 0f)
    /** 改大小时跟着手指走的角原来的屏幕位置，对角 [fixed] 不动；重画时就是按下的位置。 */
    private var grabbed = Offset.Zero
    private var fixed = MaskPoint(0f, 0f)
    private var moving = false
    private var changed = false

    override fun tryBegin(downPosition: Offset): Boolean {
        start = projection.toSource(downPosition) ?: return false
        down = downPosition
        grabbed = downPosition
        fixed = start
        val box = before ?: return true
        val corners = projection.corners(box) ?: return true
        val nearest = corners.indices.minBy { (corners[it] - down).getDistance() }
        val inside = start.x in box.x0..box.x1 && start.y in box.y0..box.y1
        // 框很小时四个角的触点会盖住整个框，这时里面留给移动，从外面才能抓到角。
        val hitsCorner = (corners[nearest] - down).getDistance() <= hitRadiusPx &&
            !(inside && projection.shortestSide(corners) < hitRadiusPx * 2.5f)
        if (hitsCorner) {
            grabbed = corners[nearest]
            fixed = MaskPoint(if (nearest == 0 || nearest == 3) box.x1 else box.x0, if (nearest < 2) box.y1 else box.y0)
        } else moving = inside
        return true
    }

    override val blocksDefaultPanOnDrag get() = true

    private fun boxAt(point: Offset): SubjectBox? {
        if (moving) {
            val box = before ?: return null
            val now = projection.toSource(point) ?: return null
            val dx = (now.x - start.x).coerceIn(-box.x0, 1f - box.x1)
            val dy = (now.y - start.y).coerceIn(-box.y0, 1f - box.y1)
            return SubjectBox(box.x0 + dx, box.y0 + dy, box.x1 + dx, box.y1 + dy)
        }
        val corner = projection.toSource(grabbed + (point - down)) ?: return null
        return SubjectBox(minOf(fixed.x, corner.x), minOf(fixed.y, corner.y), maxOf(fixed.x, corner.x), maxOf(fixed.y, corner.y))
    }

    override fun onMove(canvasPoint: Offset, pastSlop: Boolean) {
        if (!pastSlop) return
        subject.setBox(boxAt(canvasPoint) ?: return)
        changed = true
    }

    override fun onUp(canvasPoint: Offset, dragged: Boolean) {
        if (!dragged) return
        val box = boxAt(canvasPoint)
        val large = moving || (box?.let(projection::corners)?.let(projection::shortestSide) ?: 0f) >= hitRadiusPx
        if (large && box != null) subject.setBox(box) else cancelOnMultiTouchOrAbort()
    }

    override fun cancelOnMultiTouchOrAbort() {
        if (changed) subject.setBox(before)
        changed = false
    }
}

/**
 * 画布 [area] 左右两边不要当成返回手势的地方，否则从那里往里拖会退出框选，框也就没了。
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

@Composable
internal fun SubjectBoxOverlay(state: SubjectMaskUiState, area: PhotoViewport, image: PhotoImageRect, pair: PreviewPair, hitRadiusPx: Float) {
    val corners = state.box?.let(SubjectBoxProjection(image, pair)::corners).orEmpty()
    if (state.boxMode && state.phase != SubjectMaskPhase.Detecting) {
        for (edge in edgesKeptFromBack(area, image, corners, hitRadiusPx, LocalDensity.current.density)) {
            Spacer(Modifier.fillMaxSize().systemGestureExclusion { edge })
        }
    }
    if (corners.isEmpty()) return
    Canvas(Modifier.fillMaxSize().testTag("subject.boxOutline")) {
        val outline = Path().apply {
            corners.forEachIndexed { index, corner -> if (index == 0) moveTo(corner.x, corner.y) else lineTo(corner.x, corner.y) }
            close()
        }
        val shade = Color.Black.copy(alpha = 0.65f)
        drawPath(outline, shade, style = Stroke(4.dp.toPx()))
        drawPath(outline, Color.White, style = Stroke(2.dp.toPx()))
        // 识别中不能改，只留框线。
        if (state.phase != SubjectMaskPhase.Detecting) for (corner in corners) {
            drawCircle(shade, 8.dp.toPx(), corner)
            drawCircle(Color.White, 6.dp.toPx(), corner)
        }
    }
}
