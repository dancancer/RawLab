package com.rawlab.android.editor.objectmask

import com.rawlab.android.settings.RasterMask
import com.rawlab.android.settings.SubjectMaskLensMark
import com.rawlab.android.settings.X3fMode
import kotlin.math.max
import kotlin.math.min

/** 归一化的矩形框，蒙版坐标 0..1，左上原点。不依赖 Android 类，方便纯 JVM 规则测试。 */
data class ObjectBox(val x0: Double, val y0: Double, val x1: Double, val y1: Double) {
    val width: Double get() = x1 - x0
    val height: Double get() = y1 - y0

    /** 标准化并裁剪到 0..1 照片范围；无面积时返回 null。 */
    fun clampedToUnit(): ObjectBox? {
        val left = max(0.0, min(x0, x1))
        val top = max(0.0, min(y0, y1))
        val right = min(1.0, max(x0, x1))
        val bottom = min(1.0, max(y0, y1))
        return if (right > left && bottom > top) ObjectBox(left, top, right, bottom) else null
    }
}

/** 用户画的框和点的点。坐标是蒙版坐标 0..1：镜头校正之后、裁剪旋转透视之前，左上原点。 */
data class ObjectPrompt(
    val box: ObjectBox? = null,
    val points: List<Point> = emptyList(),
) {
    data class Point(val x: Double, val y: Double, val add: Boolean) {
        companion object {
            fun clamped(x: Double, y: Double, add: Boolean): Point =
                Point(x.coerceIn(0.0, 1.0), y.coerceIn(0.0, 1.0), add)
        }
    }

    /** 只有“去”点时模型会选到不相干的地方，当作还没有开始。 */
    val isEmpty: Boolean get() = box == null && points.none(Point::add)

    companion object {
        /** 模型一次最多接受这么多点（模型有 32 个位置，框占 2 个）。 */
        const val MAX_POINTS = 30
    }
}

/** 识别出来的一张蒙版。[coverage] 为单字节数组，手写 equals/hashCode/toString 避免引用比较与大文本泄漏。 */
class ObjectSelection(
    val raster: RasterMask,
    val coverage: ByteArray,
    val hasFineEdge: Boolean,
) {
    /** 蒙版坐标里的这一点选中了没有。界面按它决定下一次点是加还是去。 */
    fun contains(x: Double, y: Double): Boolean {
        val edges = raster.rect.edges
        val spanX = edges[2] - edges[0]
        val spanY = edges[3] - edges[1]
        if (spanX <= 0.0 || spanY <= 0.0) return false
        val u = (x - edges[0]) / spanX
        val v = (y - edges[1]) / spanY
        if (u !in 0.0..1.0 || v !in 0.0..1.0) return false
        val column = min((u * raster.width).toInt(), raster.width - 1)
        val row = min((v * raster.height).toInt(), raster.height - 1)
        val index = row * raster.width + column
        return index in coverage.indices && (coverage[index].toInt() and 0xFF) >= 128
    }

    override fun equals(other: Any?): Boolean =
        this === other || (other is ObjectSelection && raster == other.raster &&
            hasFineEdge == other.hasFineEdge && coverage.contentEquals(other.coverage))

    override fun hashCode(): Int {
        var result = raster.hashCode()
        result = 31 * result + coverage.contentHashCode()
        result = 31 * result + hasFineEdge.hashCode()
        return result
    }

    override fun toString(): String =
        "ObjectSelection(raster=$raster, coverageBytes=${coverage.size}, hasFineEdge=$hasFineEdge)"
}

/** 识别用的是哪张照片的哪种画面。其中一项变了，画面内容就会移动，旧的框、点和蒙版都对不上。 */
internal data class ObjectMaskPhoto(
    val revision: Long,
    val lens: SubjectMaskLensMark,
    val x3fMode: X3fMode,
)

enum class ObjectMaskFailure {
    MODEL_MISSING,
    UNSUPPORTED,
    OUT_OF_MEMORY,
    MASK_TOO_LARGE,
    CANCELLED,
    FAILED,
}

class ObjectMaskException(
    val failure: ObjectMaskFailure,
    message: String? = null,
    cause: Throwable? = null,
) : RuntimeException(message ?: failure.name, cause)
