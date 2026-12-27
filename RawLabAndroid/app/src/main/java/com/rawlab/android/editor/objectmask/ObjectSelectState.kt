package com.rawlab.android.editor.objectmask

/**
 * 「选择物体」工具的状态。只有规则，不碰界面、线程和模型：每件事是一个方法，返回接下来要做的事，由客户端照做，
 * 做完再用同一张 [Ticket] 报告结果。与 Mac 的 ObjectSelectState.swift 逐条对应（C1–C14）。
 */
class ObjectSelectState {
    /** 一次请求的身份。返回时 [opening] 和 [ask] 都还是现在的才接受：只比步数不够，退一步再点一个新点，步数相同但提示不同。 */
    internal data class Ticket(
        val opening: Int,
        val ask: Int,
        val photo: ObjectMaskPhoto,
    )

    internal sealed interface Effect {
        data class Open(val ticket: Ticket) : Effect
        data class Select(val ticket: Ticket, val prompt: ObjectPrompt) : Effect
        /** 停手一会儿以后调用 [settled]。 */
        data class Settle(val ticket: Ticket) : Effect
        data class Refine(val ticket: Ticket, val prompt: ObjectPrompt) : Effect
        /** 等到可以写入时，用 [mayWrite] 核对，加一层，再报告 [written] 或 [notWritten]。 */
        data class Write(val ticket: Ticket, val selection: ObjectSelection) : Effect
        data object CancelRefine : Effect
        /** 中断所有正在做和排队的事。 */
        data object Cancel : Effect
        /** 放掉模型，留照片和特征。 */
        data object Idle : Effect
        data object Close : Effect
    }

    enum class Notice {
        NOTHING_FOUND,
        EDGES_NOT_REFINED,
        PHOTO_CHANGED,
        TOO_MANY_POINTS,
        FAILED,
        UNSUPPORTED,
        MASK_TOO_LARGE,
        OUT_OF_MEMORY,
        STACK_FULL,
    }

    sealed interface Hint {
        data object ModelMissing : Hint
        data object Preparing : Hint
        data object Draw : Hint
        data object Finding : Hint
        data object Correct : Hint
        data object StillWrong : Hint
        data object Refining : Hint
        data class NoticeHint(val notice: Notice) : Hint
    }

    sealed interface Outcome {
        data class Success(val selection: ObjectSelection?) : Outcome
        data class Failure(val failure: ObjectMaskFailure) : Outcome
    }

    private enum class Session { CLOSED, OPENING, READY, MODEL_MISSING }

    private enum class Stage {
        IDLE,      // 没有要做的：还没有提示，或上一次没成，等用户的下一个动作
        ASKING,    // 现在的提示还没有答案
        COARSE,    // 有选区，边缘还是粗的
        SETTLING,
        REFINING,
        REFINED,
        WRITING,
    }

    private class Shown(var ask: Int, var selection: ObjectSelection?)

    private class Tool(
        var photo: ObjectMaskPhoto,
        val steps: MutableList<ObjectPrompt> = mutableListOf(),
        var shown: Shown? = null,
        var stage: Stage = Stage.IDLE,
        var finishing: Boolean = false,
        var reopened: Boolean = false,
        var stalled: Boolean = false,
    )

    private var tool: Tool? = null
    private var session = Session.CLOSED
    private var sessionPhoto: ObjectMaskPhoto? = null
    private var opening = 0
    private var ask = 0
    private var selecting: Int? = null
    private var suspended = false

    /** 工具关掉以后也留着，直到下一个动作：不支持、边缘没修细都要在工具关闭后还看得到。 */
    var notice: Notice? = null
        private set

    // 给界面看

    val isOpen: Boolean get() = tool != null
    val prompt: ObjectPrompt get() = tool?.steps?.lastOrNull() ?: ObjectPrompt()
    val selection: ObjectSelection? get() = tool?.shown?.selection
    val canStepBack: Boolean get() = tool?.steps?.isNotEmpty() == true
    val isFinishing: Boolean get() = tool?.finishing == true
    /** 现在的提示正在识别。 */
    val isFinding: Boolean get() = tool?.stage == Stage.ASKING && session != Session.MODEL_MISSING
    /** 现在的提示有蒙版，或还在识别。 */
    val canFinish: Boolean
        get() {
            val current = tool ?: return false
            if (current.finishing) return false
            return isFinding || (current.shown?.ask == ask && current.shown?.selection != null)
        }

    /** [slow]：现在的提示已经识别了一会儿还没有结果。 */
    fun hint(slow: Boolean): Hint? {
        val current = tool ?: return notice?.let(Hint::NoticeHint)
        if (session == Session.MODEL_MISSING) return Hint.ModelMissing
        if (current.finishing) return Hint.Refining
        notice?.let { return Hint.NoticeHint(it) }
        if (isFinding && slow) return Hint.Finding
        if (current.shown?.selection == null) return if (session == Session.READY) Hint.Draw else Hint.Preparing
        // 从一个点开始时，第一个点不是修改。
        return if (prompt.points.size - (if (prompt.box == null) 1 else 0) >= 3) Hint.StillWrong else Hint.Correct
    }

    // 用户的动作

    /** [hasRoom]：额度里还放得下一个物体。放不下就不打开，免得做完了才说存不下。 */
    internal fun open(photo: ObjectMaskPhoto, hasRoom: Boolean = true): List<Effect> {
        if (tool != null) return emptyList()
        if (!hasRoom) {
            notice = Notice.STACK_FULL
            return emptyList()
        }
        // 上一个物体留下的照片特征还能用，就不用重新看一遍。
        if (session != Session.READY || sessionPhoto != photo) session = Session.CLOSED
        ask += 1
        notice = null
        tool = Tool(photo)
        return advance()
    }

    /** 画框也是重新开始。 */
    internal fun draw(box: ObjectBox): List<Effect> {
        val whole = box.clampedToUnit() ?: return emptyList()
        return change { it.add(ObjectPrompt(box = whole)) }
    }

    /** [hit]：点在屏幕上的哪个已有的点上。 */
    internal fun click(x: Double, y: Double, hit: Int? = null): List<Effect> {
        val current = tool ?: return emptyList()
        var next = prompt
        val points = next.points.toMutableList()
        if (hit != null && hit in points.indices) {
            points.removeAt(hit)
            val candidate = next.copy(points = points)
            next = if (candidate.isEmpty) ObjectPrompt() else candidate
        } else if (next.isEmpty || (current.shown?.ask == ask && current.shown?.selection == null)) {
            next = ObjectPrompt(points = listOf(ObjectPrompt.Point.clamped(x, y, add = true)))
        } else if (points.size >= ObjectPrompt.MAX_POINTS) {
            notice = Notice.TOO_MANY_POINTS
            return emptyList()
        } else {
            points.add(ObjectPrompt.Point.clamped(x, y, add = selection?.contains(x, y) != true))
            next = next.copy(points = points)
        }
        return change { it.add(next) }
    }

    internal fun stepBack(): List<Effect> {
        if (!canStepBack) return emptyList()
        return change { it.removeAt(it.lastIndex) }
    }

    internal fun finish(): List<Effect> {
        val current = tool ?: return emptyList()
        if (!canFinish) return emptyList()
        current.finishing = true
        if (current.stage == Stage.IDLE) {  // 上一次修边缘没成
            current.stage = Stage.COARSE
            current.reopened = false
            current.stalled = false
        }
        if (notice != Notice.EDGES_NOT_REFINED) notice = null
        return advance()
    }

    internal fun cancel(): List<Effect> {
        if (tool == null) return emptyList()
        endTool()
        notice = null
        if (session != Session.READY) {
            session = Session.CLOSED
            return listOf(Effect.Cancel, Effect.Close)
        }
        return listOf(Effect.Cancel, Effect.Idle)
    }

    // 照片、窗口和模型的变化

    /** 换照片、离开蒙版面板、进入 HDR 编辑、删除模型。 */
    internal fun leave(): List<Effect> {
        if (tool == null && session == Session.CLOSED) {
            notice = null
            return emptyList()
        }
        endTool()
        notice = null
        session = Session.CLOSED
        return listOf(Effect.Cancel, Effect.Close)
    }

    /** 工具关着时系统回收内存：放掉留下的照片特征，但保留刚结束时的提示供用户回来查看。 */
    internal fun releaseClosedSession(): List<Effect> {
        if (tool != null || session == Session.CLOSED) return emptyList()
        session = Session.CLOSED
        return listOf(Effect.Cancel, Effect.Close)
    }

    internal fun photoChanged(photo: ObjectMaskPhoto): List<Effect> {
        val current = tool ?: return emptyList()
        if (current.photo == photo) return emptyList()
        val lost = current.steps.isNotEmpty()
        endTool()
        ask += 1
        session = Session.CLOSED
        tool = Tool(photo)
        notice = if (lost) Notice.PHOTO_CHANGED else null
        return listOf(Effect.Cancel, Effect.Close) + advance()
    }

    internal fun modelInstalled(): List<Effect> {
        if (session != Session.MODEL_MISSING) return emptyList()
        session = Session.CLOSED
        return advance()
    }

    /** 退到后台、内存不足：步骤和选区留着，[resume] 以后接着做。 */
    internal fun suspend(): List<Effect> {
        if (suspended) return emptyList()
        suspended = true
        if (tool == null && session == Session.CLOSED) return emptyList()
        selecting = null
        // 换一个编号，中断前发出的请求就都作废。
        val current = tool
        val matchesCurrent = current?.shown?.ask == ask
        ask += 1
        if (matchesCurrent) current?.shown?.ask = ask
        when (current?.stage) {
            Stage.SETTLING, Stage.REFINING -> current.stage = Stage.COARSE
            Stage.WRITING -> current.stage = Stage.REFINED
            else -> Unit
        }
        if (session == Session.OPENING) session = Session.CLOSED
        return listOf(Effect.Cancel, if (session == Session.READY) Effect.Idle else Effect.Close)
    }

    internal fun resume(): List<Effect> {
        suspended = false
        return advance()
    }

    // 结果

    internal fun opened(ticket: Ticket, failure: ObjectMaskFailure?): List<Effect> {
        if (ticket.opening != opening || session != Session.OPENING) return emptyList()
        session = Session.CLOSED
        when (failure) {
            null -> {
                session = Session.READY
                sessionPhoto = ticket.photo
            }
            ObjectMaskFailure.MODEL_MISSING -> {
                session = Session.MODEL_MISSING
                tool?.finishing = false
            }
            else -> return fail(failure)
        }
        return advance()
    }

    /** [Outcome.Success] 里 selection 为 null 表示什么都没选中。 */
    internal fun selected(ticket: Ticket, result: Outcome): List<Effect> {
        if (ticket.opening != opening || selecting != ticket.ask) return emptyList()
        selecting = null
        if (ticket.ask != ask || tool?.stage != Stage.ASKING) return advance()
        return accept(result, Stage.COARSE)
    }

    internal fun settled(ticket: Ticket): List<Effect> {
        if (!isCurrent(ticket) || tool?.stage != Stage.SETTLING) return emptyList()
        tool?.stage = Stage.REFINING
        return listOf(Effect.Refine(ticket, prompt))
    }

    internal fun refined(ticket: Ticket, result: Outcome): List<Effect> {
        if (!isCurrent(ticket) || tool?.stage != Stage.REFINING) return emptyList()
        return accept(result, Stage.REFINED)
    }

    /** [photo] 是现在的照片。只有正好等着这一次写入时才返回 true。 */
    internal fun mayWrite(ticket: Ticket, photo: ObjectMaskPhoto): Boolean =
        isCurrent(ticket) && tool?.stage == Stage.WRITING && ticket.photo == photo && !suspended

    internal fun written(ticket: Ticket): List<Effect> {
        if (!isCurrent(ticket) || tool?.stage != Stage.WRITING) return emptyList()
        endTool()
        return listOf(Effect.Idle)
    }

    /** 蒙版额度满了。选区留着，删掉别的蒙版后可以再按完成。 */
    internal fun notWritten(ticket: Ticket): List<Effect> {
        if (!isCurrent(ticket) || tool?.stage != Stage.WRITING) return emptyList()
        tool?.stage = Stage.REFINED
        tool?.finishing = false
        notice = Notice.STACK_FULL
        return emptyList()
    }

    // 内部

    private val currentTicket: Ticket?
        get() = tool?.let { Ticket(opening, ask, it.photo) }

    private fun isCurrent(ticket: Ticket): Boolean = ticket == currentTicket

    private fun endTool() {
        tool = null
        selecting = null
    }

    private fun change(edit: (MutableList<ObjectPrompt>) -> Unit): List<Effect> {
        val current = tool ?: return emptyList()
        val refining = current.stage == Stage.REFINING
        edit(current.steps)
        ask += 1
        notice = null
        current.finishing = false
        current.reopened = false
        current.stalled = false
        val empty = current.steps.lastOrNull()?.isEmpty ?: true
        current.stage = if (empty) Stage.IDLE else Stage.ASKING
        if (empty) current.shown = null
        return (if (refining) listOf(Effect.CancelRefine) else emptyList()) + advance()
    }

    private fun accept(result: Outcome, stage: Stage): List<Effect> {
        when (result) {
            is Outcome.Success -> {
                val found = result.selection
                if (found != null) {
                    tool?.shown = Shown(ask, found)
                    tool?.stage = stage
                    if (stage == Stage.REFINED && !found.hasFineEdge) notice = Notice.EDGES_NOT_REFINED
                } else {
                    tool?.shown = Shown(ask, null)
                    tool?.stage = Stage.IDLE
                    tool?.finishing = false
                    notice = Notice.NOTHING_FOUND
                }
            }
            is Outcome.Failure -> return fail(result.failure)
        }
        return advance()
    }

    private fun fail(failure: ObjectMaskFailure): List<Effect> {
        val current = tool ?: return emptyList()
        var effects: List<Effect> = emptyList()
        if (failure == ObjectMaskFailure.FAILED || failure == ObjectMaskFailure.MODEL_MISSING) {
            // 模型是打开以后才不见的，重开时再说。
            effects = if (session == Session.READY) listOf(Effect.Close) else emptyList()
            session = Session.CLOSED
            if (!current.reopened) {
                current.reopened = true
                current.stage = when {
                    prompt.isEmpty -> Stage.IDLE
                    current.shown?.ask == ask -> Stage.COARSE
                    else -> Stage.ASKING
                }
                return effects + advance()
            }
        }
        current.finishing = false
        current.stage = Stage.IDLE
        current.stalled = session == Session.CLOSED
        when (failure) {
            ObjectMaskFailure.FAILED, ObjectMaskFailure.MODEL_MISSING -> notice = Notice.FAILED
            ObjectMaskFailure.OUT_OF_MEMORY -> notice = Notice.OUT_OF_MEMORY
            ObjectMaskFailure.MASK_TOO_LARGE -> notice = Notice.MASK_TOO_LARGE
            ObjectMaskFailure.CANCELLED -> Unit
            ObjectMaskFailure.UNSUPPORTED -> {
                endTool()
                session = Session.CLOSED
                notice = Notice.UNSUPPORTED
                return listOf(Effect.Close)
            }
        }
        return effects
    }

    /** 决定下一步做什么。每次状态变化后都调用，所以不会有哪条路走到一半停下。 */
    private fun advance(): List<Effect> {
        val current = tool ?: return emptyList()
        if (suspended) return emptyList()
        if (session == Session.CLOSED) {
            if (current.stalled) return emptyList()
            opening += 1
            session = Session.OPENING
            selecting = null
            return currentTicket?.let { listOf(Effect.Open(it)) } ?: emptyList()
        }
        if (session != Session.READY) return emptyList()
        val ticket = currentTicket ?: return emptyList()
        val effect = when {
            current.stage == Stage.ASKING -> {
                if (selecting != null) return emptyList()
                selecting = ask
                return listOf(Effect.Select(ticket, prompt))
            }
            current.stage == Stage.COARSE && !current.finishing -> {
                current.stage = Stage.SETTLING
                Effect.Settle(ticket)
            }
            (current.stage == Stage.COARSE || current.stage == Stage.SETTLING) && current.finishing -> {
                current.stage = Stage.REFINING
                Effect.Refine(ticket, prompt)
            }
            current.stage == Stage.REFINED && current.finishing -> {
                val chosen = current.shown?.selection ?: return emptyList()
                current.stage = Stage.WRITING
                Effect.Write(ticket, chosen)
            }
            else -> return emptyList()
        }
        return listOf(effect)
    }
}
