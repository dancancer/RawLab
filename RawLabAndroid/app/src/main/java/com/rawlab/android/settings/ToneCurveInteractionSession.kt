package com.rawlab.android.settings

import kotlin.math.abs
import kotlin.math.hypot

/** 曲线面板顶栏五个标签（参数曲线 / 白色点曲线 / 红 / 绿 / 蓝）的状态与默认页判定。 */
enum class ToneCurveTab {
    PARAMETRIC,
    RGB,
    RED,
    GREEN,
    BLUE;

    val isParametric: Boolean get() = this == PARAMETRIC

    val channel: ToneCurveChannel
        get() = when (this) {
            PARAMETRIC, RGB -> ToneCurveChannel.RGB
            RED -> ToneCurveChannel.RED
            GREEN -> ToneCurveChannel.GREEN
            BLUE -> ToneCurveChannel.BLUE
        }

    companion object {
        fun preferredInitialTab(settings: ToneCurveSettings, legacyPercent: Double): ToneCurveTab {
            val pointModified = !settings.shape(ToneCurveChannel.RGB).isIdentity ||
                (settings.mode == ToneCurveMode.LEGACY && abs(legacyPercent) > 1e-6)
            val parametricModified = !settings.parametric.isDefault
            return if (parametricModified && !pointModified && settings.channels.isDefault) {
                PARAMETRIC
            } else {
                RGB
            }
        }

        fun isTabModified(tab: ToneCurveTab, settings: ToneCurveSettings, legacyPercent: Double): Boolean = when (tab) {
            PARAMETRIC -> !settings.parametric.isDefault
            RGB -> !settings.shape(ToneCurveChannel.RGB).isIdentity ||
                (settings.mode == ToneCurveMode.LEGACY && abs(legacyPercent) > 1e-6)
            RED -> !settings.shape(ToneCurveChannel.RED).isIdentity
            GREEN -> !settings.shape(ToneCurveChannel.GREEN).isIdentity
            BLUE -> !settings.shape(ToneCurveChannel.BLUE).isIdentity
        }
    }
}

class ToneCurveInputConfiguration(
    val read: () -> ToneCurveSettings,
    val selected: Int?,
    val scope: String,
    val fine: Boolean,
    val enabled: Boolean,
    val isHdr: Boolean = false,
    val readLegacyPercent: () -> Double = { 0.0 },
    val clearLegacy: () -> Unit = {},
    val evaluateY: ((ToneCurveSettings, Double) -> Double)? = null,
    val isCurrent: () -> Boolean = { true },
    val prepare: () -> Boolean = { true },
    val begin: () -> Boolean = { true },
    val select: (Int?) -> Unit = {},
    val change: (ToneCurveSettings) -> Unit = {},
    val end: () -> Unit = {},
    val cancel: () -> Unit = {},
)

/** 点曲线画布无界面交互会话：椭圆容差命中、原地零跳变插点、相对位移与中途切慢速、拖出与双击删点、延迟旧 S 曲线五点换算及键盘/无障碍动作。 */
class ToneCurveInputSession(
    private val nowSeconds: () -> Double = { System.nanoTime() / 1_000_000_000.0 },
) {
    var configuration: ToneCurveInputConfiguration? = null
        private set

    private data class Drag(
        val config: ToneCurveInputConfiguration,
        val rawOriginal: ToneCurveSettings,
        val initial: ToneCurveSettings,
        val index: Int,
        val startX: Double,
        val startY: Double,
        var anchorPoint: ToneCurvePoint,
        var anchorPointerX: Double,
        var anchorPointerY: Double,
        var lastPointerX: Double,
        var lastPointerY: Double,
        var isFine: Boolean,
        val hitExistingInterior: Boolean,
        val startTime: Double,
        var latestPoint: ToneCurvePoint,
        var movedSignificantly: Boolean = false,
        var removedByDragOut: Boolean = false,
        var pendingLegacyMaterialization: Boolean = false,
        var transactionBegun: Boolean = true,
    ) {
        val scale: Double get() = if (isFine) FINE_SCALE else NORMAL_SCALE
    }

    private data class ArmedDelete(
        val scope: String,
        val index: Int,
        val point: ToneCurvePoint,
        val time: Double,
    )

    private var active: Drag? = null
    private var armedDelete: ArmedDelete? = null

    val isActive: Boolean get() = active != null

    fun configure(next: ToneCurveInputConfiguration) {
        val old = configuration
        if (old != null) {
            if (old.scope != next.scope || !next.enabled) {
                armedDelete = null
                cancel()
            } else if (old.fine != next.fine && active != null) {
                setFine(next.fine)
            }
        }
        configuration = next
    }

    /** 拖动中途按下或松开 Alt / Shift 时仅重设锚点并切换速度，不取消拖动也不跳变。 */
    fun setFine(fine: Boolean) {
        val drag = active ?: return
        val effectiveFine = fine || drag.config.fine
        if (drag.isFine == effectiveFine) return
        if (!drag.removedByDragOut) {
            drag.anchorPoint = drag.latestPoint
            drag.anchorPointerX = drag.lastPointerX
            drag.anchorPointerY = drag.lastPointerY
        }
        drag.isFine = effectiveFine
    }

    fun hitPointIndex(x: Double, y: Double, toleranceX: Double, toleranceY: Double): Int? {
        val config = configuration ?: return null
        if (!x.isFinite() || !y.isFinite() || toleranceX <= 0.0 || toleranceY <= 0.0) return null
        val current = config.read()
        if (current.mode != ToneCurveMode.CUSTOM || current.points.isEmpty()) return null
        val nearest = current.points.indices.minByOrNull { idx ->
            distanceSq(current.points[idx], x, y, toleranceX, toleranceY)
        } ?: return null
        return nearest.takeIf { distanceSq(current.points[it], x, y, toleranceX, toleranceY) <= 1.0 }
    }

    fun hitInteriorPointIndex(x: Double, y: Double, toleranceX: Double, toleranceY: Double): Int? {
        val config = configuration ?: return null
        val idx = hitPointIndex(x, y, toleranceX, toleranceY) ?: return null
        return idx.takeIf { config.read().isInterior(it) }
    }

    fun begin(
        x: Double,
        y: Double,
        toleranceX: Double,
        toleranceY: Double,
        fine: Boolean = false,
        timestampSeconds: Double? = null,
    ): Boolean {
        val config = configuration ?: return false
        if (active != null || !config.enabled || !config.isCurrent() ||
            !x.isFinite() || !y.isFinite() || toleranceX <= 0.0 || toleranceY <= 0.0 ||
            !config.prepare()
        ) return false
        val timestamp = timestampSeconds ?: nowSeconds()
        val armed = armedDelete
        armedDelete = null

        val rawOriginal = config.read()
        val legacyPct = if (rawOriginal.mode == ToneCurveMode.LEGACY) config.readLegacyPercent() else 0.0
        val convertedLegacy = rawOriginal.mode == ToneCurveMode.LEGACY && abs(legacyPct) > 1e-6
        val original = if (rawOriginal.mode == ToneCurveMode.LEGACY) {
            val shape = if (convertedLegacy) {
                ToneCurveShape.fromLegacySCurve(legacyPct, isHdr = config.isHdr)
            } else {
                ToneCurveShape.identity
            }
            rawOriginal.replacing(ToneCurveChannel.RGB, shape)
        } else {
            rawOriginal
        }

        if (!convertedLegacy &&
            armed != null && armed.scope == config.scope &&
            timestamp >= armed.time && timestamp - armed.time <= DOUBLE_TAP_DELETE_INTERVAL &&
            armed.index in original.points.indices &&
            original.isInterior(armed.index) &&
            original.points[armed.index] == armed.point &&
            distanceSq(armed.point, x, y, toleranceX, toleranceY) <= 1.0
        ) {
            val removed = original.removing(armed.index)
            if (removed == original || !config.begin()) {
                config.cancel()
                return false
            }
            config.change(removed)
            config.select(selectionAfterRemoving(armed.index, removed))
            config.end()
            return false
        }

        val nearest = original.points.indices.minByOrNull { idx ->
            distanceSq(original.points[idx], x, y, toleranceX, toleranceY)
        }
        var initial = original
        val index: Int
        val hitExistingNode: Boolean
        val hitExistingInterior: Boolean
        if (nearest != null && distanceSq(original.points[nearest], x, y, toleranceX, toleranceY) <= 1.0) {
            index = nearest
            hitExistingNode = true
            hitExistingInterior = !convertedLegacy && original.isInterior(index)
        } else {
            val clampedX = x.coerceIn(0.0, 1.0)
            val evaluator = config.evaluateY
            val curveY = when {
                evaluator != null -> evaluator(rawOriginal, clampedX)
                convertedLegacy && !config.isHdr -> ToneCurveShape.evaluateSdrLegacySCurve(clampedX, legacyPct)
                else -> fallbackEvaluateY(original, clampedX)
            }
            initial = initial.inserting(clampedX, curveY)
            val inserted = initial.points.indexOfFirst { it.x == clampedX }
            if (initial == original || inserted < 0) return false
            index = inserted
            hitExistingNode = false
            hitExistingInterior = false
        }

        val startPoint = initial.points[index]
        val effectiveFine = fine || config.fine
        if (convertedLegacy && hitExistingNode) {
            active = Drag(
                config = config,
                rawOriginal = rawOriginal,
                initial = initial,
                index = index,
                startX = x,
                startY = y,
                anchorPoint = startPoint,
                anchorPointerX = x,
                anchorPointerY = y,
                lastPointerX = x,
                lastPointerY = y,
                isFine = effectiveFine,
                hitExistingInterior = false,
                startTime = timestamp,
                latestPoint = startPoint,
                pendingLegacyMaterialization = true,
                transactionBegun = false,
            )
            return true
        }

        if (!config.begin()) {
            config.cancel()
            return false
        }
        if (convertedLegacy) {
            config.clearLegacy()
        }
        config.select(index)
        active = Drag(
            config = config,
            rawOriginal = rawOriginal,
            initial = initial,
            index = index,
            startX = x,
            startY = y,
            anchorPoint = startPoint,
            anchorPointerX = x,
            anchorPointerY = y,
            lastPointerX = x,
            lastPointerY = y,
            isFine = effectiveFine,
            hitExistingInterior = hitExistingInterior,
            startTime = timestamp,
            latestPoint = startPoint,
            pendingLegacyMaterialization = false,
            transactionBegun = true,
        )
        if (initial != rawOriginal) {
            config.change(initial)
        }
        return true
    }

    fun move(x: Double, y: Double, fine: Boolean? = null) {
        val drag = active ?: return
        if (!drag.config.isCurrent()) {
            cancel()
            return
        }
        if (fine != null) {
            val effectiveFine = fine || drag.config.fine
            if (drag.isFine != effectiveFine) {
                if (!drag.removedByDragOut) {
                    drag.anchorPoint = drag.latestPoint
                    drag.anchorPointerX = drag.lastPointerX
                    drag.anchorPointerY = drag.lastPointerY
                }
                drag.isFine = effectiveFine
            }
        }
        drag.lastPointerX = x
        drag.lastPointerY = y
        if (hypot(x - drag.startX, y - drag.startY) > SIGNIFICANT_MOVE_THRESHOLD) {
            drag.movedSignificantly = true
        }
        if (drag.pendingLegacyMaterialization) {
            if (x == drag.startX && y == drag.startY) return
            if (!drag.config.begin()) {
                active = null
                drag.config.cancel()
                return
            }
            drag.config.clearLegacy()
            drag.config.select(drag.index)
            drag.pendingLegacyMaterialization = false
            drag.transactionBegun = true
        }
        if (drag.initial.isInterior(drag.index) && isOutsideDeleteBounds(x, y)) {
            val removed = drag.initial.removing(drag.index)
            drag.removedByDragOut = true
            drag.config.select(selectionAfterRemoving(drag.index, removed))
            drag.config.change(removed)
            return
        }
        val wasRemoved = drag.removedByDragOut
        drag.removedByDragOut = false
        val targetX = drag.anchorPoint.x + (x - drag.anchorPointerX) * drag.scale
        val targetY = drag.anchorPoint.y + (y - drag.anchorPointerY) * drag.scale
        val moved = drag.initial.moving(drag.index, targetX, targetY)
        drag.latestPoint = moved.points[drag.index]
        if (wasRemoved) drag.config.select(drag.index)
        drag.config.change(moved)
    }

    fun end() {
        val drag = active ?: return
        active = null
        if (!drag.transactionBegun) {
            armedDelete = null
            return
        }
        armedDelete = if (drag.hitExistingInterior && !drag.movedSignificantly && !drag.removedByDragOut) {
            ArmedDelete(drag.config.scope, drag.index, drag.latestPoint, drag.startTime)
        } else {
            null
        }
        if (drag.config.isCurrent()) drag.config.end()
    }

    fun cancel() {
        armedDelete = null
        val drag = active ?: return
        active = null
        if (drag.transactionBegun && drag.config.isCurrent()) {
            drag.config.cancel()
        }
    }

    fun removePoint(index: Int): Boolean {
        cancel()
        armedDelete = null
        val config = configuration ?: return false
        if (!config.enabled || !config.isCurrent() || !config.prepare()) return false
        val original = config.read()
        if (original.mode != ToneCurveMode.CUSTOM || !original.isInterior(index)) return false
        val removed = original.removing(index)
        if (removed == original || !config.begin()) {
            config.cancel()
            return false
        }
        config.change(removed)
        config.select(selectionAfterRemoving(index, removed))
        config.end()
        return true
    }

    fun removePoint(x: Double, y: Double, toleranceX: Double, toleranceY: Double): Boolean {
        val idx = hitInteriorPointIndex(x, y, toleranceX, toleranceY) ?: return false
        return removePoint(idx)
    }

    /** 键盘方向键与 Delete / Backspace：普通步长 1/255，Shift 粗步长 10/255；无选中点时无动作。 */
    fun key(
        horizontal: Double = 0.0,
        vertical: Double = 0.0,
        coarse: Boolean = false,
        remove: Boolean = false,
    ): Boolean {
        armedDelete = null
        val config = configuration ?: return false
        val selected = config.selected ?: return false
        if (active != null || !config.enabled || !config.isCurrent() || !config.prepare()) return false
        val rawOriginal = config.read()
        val original = if (rawOriginal.mode == ToneCurveMode.LEGACY) {
            if (abs(config.readLegacyPercent()) > 1e-6) return false
            rawOriginal.replacing(ToneCurveChannel.RGB, ToneCurveShape.identity)
        } else {
            rawOriginal
        }
        if (original.mode != ToneCurveMode.CUSTOM || selected !in original.points.indices) return false
        if (remove) {
            if (!original.isInterior(selected)) return false
        } else {
            if ((horizontal == 0.0 && vertical == 0.0) ||
                (horizontal != 0.0 && !original.canMoveX(selected)) ||
                (vertical != 0.0 && !original.canMoveY(selected))
            ) return false
        }
        val point = original.points[selected]
        val step = if (coarse) COARSE_KEY_STEP else NORMAL_KEY_STEP
        val next = if (remove) {
            original.removing(selected)
        } else {
            original.moving(selected, point.x + horizontal * step, point.y + vertical * step)
        }
        if (next == original || !config.begin()) return false
        config.change(next)
        if (remove) {
            config.select(selectionAfterRemoving(selected, next))
        }
        config.end()
        return true
    }

    /** TalkBack 操作：切换到下一个（step = +1）或上一个（step = -1）控制点。 */
    fun selectAdjacentPoint(step: Int): Boolean {
        val config = configuration ?: return false
        if (!config.enabled || !config.isCurrent()) return false
        val raw = config.read()
        if (raw.mode == ToneCurveMode.LEGACY && abs(config.readLegacyPercent()) > 1e-6) return false
        val pts = if (raw.mode == ToneCurveMode.CUSTOM) raw.points else ToneCurveShape.identity.points
        if (pts.isEmpty()) return false
        val current = config.selected
        val nextIdx = if (current != null && current in pts.indices) {
            ((current + step) % pts.size + pts.size) % pts.size
        } else {
            if (step >= 0) 0 else pts.lastIndex
        }
        config.select(nextIdx)
        return true
    }

    /** TalkBack 操作：在相邻控制点最大横坐标空当的中点处原地插点并选中。 */
    fun insertPointInLargestGap(): Boolean {
        cancel()
        val config = configuration ?: return false
        if (!config.enabled || !config.isCurrent() || !config.prepare()) return false
        val raw = config.read()
        val legacyPct = if (raw.mode == ToneCurveMode.LEGACY) config.readLegacyPercent() else 0.0
        val hasActiveLegacy = raw.mode == ToneCurveMode.LEGACY && abs(legacyPct) > 1e-6
        val baseShape = when {
            raw.mode == ToneCurveMode.CUSTOM -> raw.master
            hasActiveLegacy -> ToneCurveShape.fromLegacySCurve(legacyPct, isHdr = config.isHdr)
            else -> ToneCurveShape.identity
        }
        if (baseShape.points.size !in 2..32) return false
        val gapEnd = (1 until baseShape.points.size).maxByOrNull { idx ->
            baseShape.points[idx].x - baseShape.points[idx - 1].x
        } ?: return false
        val midX = (baseShape.points[gapEnd - 1].x + baseShape.points[gapEnd].x) * 0.5
        val baseSettings = raw.replacing(ToneCurveChannel.RGB, baseShape)
        val evaluator = config.evaluateY
        val curveY = evaluator?.invoke(baseSettings, midX) ?: fallbackEvaluateY(baseSettings, midX)
        val updatedShape = baseShape.inserting(midX, curveY)
        val insertedIdx = updatedShape.points.indexOfFirst { it.x == midX }
        if (updatedShape == baseShape || insertedIdx < 0 || !config.begin()) {
            config.cancel()
            return false
        }
        if (hasActiveLegacy) config.clearLegacy()
        config.change(raw.replacing(ToneCurveChannel.RGB, updatedShape))
        config.select(insertedIdx)
        config.end()
        return true
    }

    private fun distanceSq(point: ToneCurvePoint, x: Double, y: Double, tx: Double, ty: Double): Double {
        val dx = (point.x - x) / tx
        val dy = (point.y - y) / ty
        return dx * dx + dy * dy
    }

    companion object {
        const val DRAG_OUT_DELETE_MARGIN = 0.12
        const val DOUBLE_TAP_DELETE_INTERVAL = 0.35
        const val SIGNIFICANT_MOVE_THRESHOLD = 0.02
        const val NORMAL_KEY_STEP = 1.0 / 255.0
        const val COARSE_KEY_STEP = 10.0 / 255.0
        const val NORMAL_SCALE = 1.0
        const val FINE_SCALE = 0.25

        fun isOutsideDeleteBounds(x: Double, y: Double): Boolean {
            val m = DRAG_OUT_DELETE_MARGIN
            return x < -m || x > 1.0 + m || y < -m || y > 1.0 + m
        }

        fun selectionAfterRemoving(removedIndex: Int, next: ToneCurveSettings): Int? {
            if (next.master.isIdentity || next.points.isEmpty()) return null
            return minOf(removedIndex, (next.points.size - 1).coerceAtLeast(0))
        }

        fun fallbackEvaluateY(curve: ToneCurveSettings, x: Double): Double {
            val clampedX = x.coerceIn(0.0, 1.0)
            val pts = if (curve.mode == ToneCurveMode.CUSTOM) curve.points else ToneCurveShape.identity.points
            if (pts.size < 2) return clampedX
            if (clampedX <= pts.first().x) return pts.first().y
            if (clampedX >= pts.last().x) return pts.last().y
            for (i in 0 until pts.lastIndex) {
                val a = pts[i]
                val b = pts[i + 1]
                if (clampedX <= b.x) {
                    val span = b.x - a.x
                    if (span <= 1e-12) return a.y
                    return (a.y + (b.y - a.y) * ((clampedX - a.x) / span)).coerceIn(a.y, b.y)
                }
            }
            return clampedX
        }
    }
}

class ToneCurveParametricInputConfiguration(
    val read: () -> ToneCurveParametric,
    val selectedSplit: ToneCurveParametricSplit?,
    val scope: String,
    val fine: Boolean,
    val enabled: Boolean,
    val isCurrent: () -> Boolean = { true },
    val prepare: () -> Boolean = { true },
    val begin: () -> Boolean = { true },
    val selectSplit: (ToneCurveParametricSplit?) -> Unit = {},
    val activeBandChanged: (ToneCurveParametricBand?) -> Unit = {},
    val change: (ToneCurveParametric) -> Unit = {},
    val end: () -> Unit = {},
    val cancel: () -> Unit = {},
)

/** 参数曲线画布无界面交互会话：四段上下拖动、底边三分割小三角左右拖动与双击复位、中途切慢速与方向键微调。 */
class ToneCurveParametricSession(
    private val nowSeconds: () -> Double = { System.nanoTime() / 1_000_000_000.0 },
) {
    var configuration: ToneCurveParametricInputConfiguration? = null
        private set

    private sealed interface DragTarget {
        data class Band(val band: ToneCurveParametricBand) : DragTarget
        data class Split(val split: ToneCurveParametricSplit) : DragTarget
    }

    private data class Drag(
        val config: ToneCurveParametricInputConfiguration,
        val initial: ToneCurveParametric,
        val target: DragTarget,
        val startX: Double,
        val startY: Double,
        var anchorValue: Double,
        var anchorPointer: Double,
        var lastPointerX: Double,
        var lastPointerY: Double,
        var latestValue: Double,
        var isFine: Boolean,
        val startTime: Double,
        var movedSignificantly: Boolean = false,
    ) {
        val scale: Double get() = if (isFine) ToneCurveInputSession.FINE_SCALE else ToneCurveInputSession.NORMAL_SCALE
    }

    private data class ArmedSplitReset(
        val scope: String,
        val split: ToneCurveParametricSplit,
        val time: Double,
    )

    private var active: Drag? = null
    private var armedReset: ArmedSplitReset? = null

    val isActive: Boolean get() = active != null
    val draggingBand: ToneCurveParametricBand?
        get() = (active?.target as? DragTarget.Band)?.band
    val draggingSplit: ToneCurveParametricSplit?
        get() = (active?.target as? DragTarget.Split)?.split

    fun configure(next: ToneCurveParametricInputConfiguration) {
        val old = configuration
        if (old != null) {
            if (old.scope != next.scope || !next.enabled) {
                armedReset = null
                cancel()
            } else if (old.fine != next.fine && active != null) {
                setFine(next.fine)
            }
        }
        configuration = next
    }

    fun setFine(fine: Boolean) {
        val drag = active ?: return
        val effectiveFine = fine || drag.config.fine
        if (drag.isFine == effectiveFine) return
        drag.anchorValue = drag.latestValue
        drag.anchorPointer = when (drag.target) {
            is DragTarget.Band -> drag.lastPointerY
            is DragTarget.Split -> drag.lastPointerX
        }
        drag.isFine = effectiveFine
    }

    fun hitSplit(x: Double, y: Double, toleranceX: Double, splitHitMaxY: Double): ToneCurveParametricSplit? {
        val config = configuration ?: return null
        if (!x.isFinite() || !y.isFinite() || toleranceX <= 0.0 || y > splitHitMaxY) return null
        val param = config.read()
        val nearest = ToneCurveParametricSplit.entries.minByOrNull { abs(param.valueFor(it) - x) } ?: return null
        return nearest.takeIf { abs(param.valueFor(it) - x) <= toleranceX }
    }

    fun begin(
        x: Double,
        y: Double,
        toleranceX: Double,
        splitHitMaxY: Double,
        fine: Boolean = false,
        timestampSeconds: Double? = null,
    ): Boolean {
        val config = configuration ?: return false
        if (active != null || !config.enabled || !config.isCurrent() ||
            !x.isFinite() || !y.isFinite() || toleranceX <= 0.0 ||
            !config.prepare()
        ) return false
        val timestamp = timestampSeconds ?: nowSeconds()
        val armed = armedReset
        armedReset = null
        val original = config.read()
        val effectiveFine = fine || config.fine

        val split = hitSplit(x, y, toleranceX, splitHitMaxY)
        if (split != null) {
            if (armed != null && armed.scope == config.scope && armed.split == split &&
                timestamp >= armed.time && timestamp - armed.time <= DOUBLE_TAP_RESET_INTERVAL
            ) {
                val reset = original.resettingSplit(split)
                config.selectSplit(split)
                if (reset != original) {
                    if (!config.begin()) {
                        config.cancel()
                        return false
                    }
                    config.change(reset)
                    config.end()
                }
                return false
            }
            if (!config.begin()) {
                config.cancel()
                return false
            }
            config.selectSplit(split)
            config.activeBandChanged(null)
            val startVal = original.valueFor(split)
            active = Drag(
                config = config,
                initial = original,
                target = DragTarget.Split(split),
                startX = x,
                startY = y,
                anchorValue = startVal,
                anchorPointer = x,
                lastPointerX = x,
                lastPointerY = y,
                latestValue = startVal,
                isFine = effectiveFine,
                startTime = timestamp,
            )
            return true
        }

        val clampedX = x.coerceIn(0.0, 1.0)
        val band = original.bandAt(clampedX)
        if (!config.begin()) {
            config.cancel()
            return false
        }
        config.selectSplit(null)
        config.activeBandChanged(band)
        val startVal = original.valueFor(band)
        active = Drag(
            config = config,
            initial = original,
            target = DragTarget.Band(band),
            startX = x,
            startY = y,
            anchorValue = startVal,
            anchorPointer = y,
            lastPointerX = x,
            lastPointerY = y,
            latestValue = startVal,
            isFine = effectiveFine,
            startTime = timestamp,
        )
        return true
    }

    fun move(x: Double, y: Double, fine: Boolean? = null) {
        val drag = active ?: return
        if (!drag.config.isCurrent()) {
            cancel()
            return
        }
        if (fine != null) {
            val effectiveFine = fine || drag.config.fine
            if (drag.isFine != effectiveFine) {
                drag.anchorValue = drag.latestValue
                drag.anchorPointer = when (drag.target) {
                    is DragTarget.Band -> drag.lastPointerY
                    is DragTarget.Split -> drag.lastPointerX
                }
                drag.isFine = effectiveFine
            }
        }
        drag.lastPointerX = x
        drag.lastPointerY = y
        if (hypot(x - drag.startX, y - drag.startY) > SIGNIFICANT_MOVE_THRESHOLD) {
            drag.movedSignificantly = true
        }

        when (val target = drag.target) {
            is DragTarget.Band -> {
                val deltaBand = ((y - drag.anchorPointer) / target.band.nominalAmplitude) * 100.0 * drag.scale
                val next = drag.initial.settingBand(target.band, drag.anchorValue + deltaBand)
                drag.latestValue = next.valueFor(target.band)
                drag.config.change(next)
            }
            is DragTarget.Split -> {
                val deltaSplit = (x - drag.anchorPointer) * drag.scale
                val next = drag.initial.settingSplit(target.split, drag.anchorValue + deltaSplit)
                drag.latestValue = next.valueFor(target.split)
                drag.config.change(next)
            }
        }
    }

    fun end() {
        val drag = active ?: return
        active = null
        val splitTarget = drag.target as? DragTarget.Split
        armedReset = if (splitTarget != null && !drag.movedSignificantly) {
            ArmedSplitReset(drag.config.scope, splitTarget.split, drag.startTime)
        } else {
            null
        }
        drag.config.activeBandChanged(null)
        if (drag.config.isCurrent()) drag.config.end()
    }

    fun cancel() {
        armedReset = null
        val drag = active ?: return
        active = null
        drag.config.activeBandChanged(null)
        if (drag.config.isCurrent()) drag.config.cancel()
    }

    fun key(horizontal: Double, coarse: Boolean = false): Boolean {
        armedReset = null
        val config = configuration ?: return false
        val split = config.selectedSplit ?: return false
        if (active != null || horizontal == 0.0 || !config.enabled || !config.isCurrent() || !config.prepare()) {
            return false
        }
        val original = config.read()
        val step = if (coarse) COARSE_SPLIT_KEY_STEP else NORMAL_SPLIT_KEY_STEP
        val next = original.settingSplit(split, original.valueFor(split) + horizontal * step)
        if (next == original || !config.begin()) return false
        config.change(next)
        config.end()
        return true
    }

    companion object {
        const val DOUBLE_TAP_RESET_INTERVAL = 0.35
        const val SIGNIFICANT_MOVE_THRESHOLD = 0.015
        const val NORMAL_SPLIT_KEY_STEP = 0.01
        const val COARSE_SPLIT_KEY_STEP = 0.05
    }
}
