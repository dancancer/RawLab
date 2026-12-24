package com.rawlab.android.settings

import kotlin.math.hypot

/**
 * 在图像蒙版上涂抹的一笔。识别出的蒙版数据不变，笔画存进图层末尾的“添加”和“减去”画笔组件：
 * 放在最后才能保证新的一笔总是生效，画笔满了就在后面再接一个。
 * 规则与 Shared/RawLabKit/LocalMaskBrushTarget.swift 相同，两边都按 Shared/fixtures/image-mask-strokes-v1.json 检查。
 */
internal class ImageMaskBrush private constructor(
    private val stack: LocalMaskStackSettings,
    private val layerId: String,
    private val componentId: String,
    /** 同一笔还要从这个“减去”组件里擦掉，让先前去掉的区域重新可见。 */
    private val restoreComponentId: String?,
) {
    /** 每个写入位置还能放下的点数。 */
    private val pointBudget =
        (LocalMaskConstants.MAX_TOTAL_BRUSH_POINTS - stack.totalBrushPoints) / (if (restoreComponentId == null) 1 else 2)

    /** 从起笔前的蒙版重新写入整笔，所以画的过程中看到的就是最后保存的。[style] 只提供画笔参数。 */
    fun paint(points: List<MaskPoint>, style: BrushStroke): LocalMaskStackSettings {
        val kept = decimateMaskPoints(points, minOf(LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE, pointBudget))
        fun LocalMaskComponent.adding(erase: Boolean) =
            copy(brush = BrushMask(brush.strokes + style.copy(points = kept, erase = erase)))
        return stack.mapLayer(layerId) { layer ->
            layer.copy(
                components = layer.components.map {
                    when (it.id) {
                        componentId -> it.adding(erase = false)
                        restoreComponentId -> it.adding(erase = true)
                        else -> it
                    }
                },
            )
        }
    }

    companion object {
        /** 组件或点数已到上限、不能再画时返回 null。 */
        fun begin(stack: LocalMaskStackSettings, layerId: String, erase: Boolean): ImageMaskBrush? {
            val layer = stack.layers.firstOrNull { it.id == layerId } ?: return null
            fun plainBrush(index: Int, op: MaskBoolOp) = layer.components.getOrNull(index)?.takeIf {
                it.kind == MaskComponentKind.BRUSH && it.op == op && it.enabled && !it.inverted && it.opacity == 100f
            }
            fun hasRoom(component: LocalMaskComponent) =
                component.brush.strokes.size < LocalMaskConstants.MAX_BRUSH_STROKES_PER_COMPONENT
            fun appended(op: MaskBoolOp): ImageMaskBrush? {
                if (layer.components.size >= LocalMaskConstants.MAX_COMPONENTS_PER_LAYER) return null
                val brush = LocalMaskComponent(kind = MaskComponentKind.BRUSH, op = op)
                val next = stack.mapLayer(layerId) { it.copy(components = it.components + brush) }
                return ImageMaskBrush(next, layerId, brush.id, restoreComponentId = null)
            }

            val last = layer.components.lastIndex
            val removal = plainBrush(last, MaskBoolOp.SUBTRACT)
            val brush = if (erase != layer.inverted) {
                // 图层反转后，扩大选区要靠“减去”组件。
                if (removal != null && hasRoom(removal)) ImageMaskBrush(stack, layerId, removal.id, null)
                else appended(MaskBoolOp.SUBTRACT)
            } else {
                val addition = plainBrush(if (removal == null) last else last - 1, MaskBoolOp.ADD)
                if (addition == null || !hasRoom(addition) || removal?.let(::hasRoom) == false) appended(MaskBoolOp.ADD)
                else ImageMaskBrush(stack, layerId, addition.id, removal?.takeIf { it.brush.strokes.isNotEmpty() }?.id)
            }
            // 少于 2 个点时，一笔没法精简到剩余额度以内。
            return brush?.takeIf { it.pointBudget >= 2 }
        }
    }
}

private fun LocalMaskStackSettings.mapLayer(id: String, transform: (LocalMaskLayer) -> LocalMaskLayer) =
    LocalMaskStackSettings(layers.map { if (it.id == id) transform(it) else it })

/** 正在画的一笔接上新点；离上一点太近时不记，返回 false。 */
internal fun MutableList<MaskPoint>.appendBrushPoint(point: MaskPoint, radius: Float): Boolean {
    lastOrNull()?.let { if (hypot(it.x - point.x, it.y - point.y) < maxOf(0.0012f, radius * 0.1f)) return false }
    add(point)
    // 点太多时先抽稀一次，一笔画得再长也不会越来越慢。
    if (size > LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE * 4) {
        val thinned = decimateMaskPoints(toList(), LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE * 2)
        clear()
        addAll(thinned)
    }
    return true
}
