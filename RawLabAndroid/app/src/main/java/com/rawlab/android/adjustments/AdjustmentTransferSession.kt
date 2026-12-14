package com.rawlab.android.adjustments

import com.rawlab.android.settings.*
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap

data class AdjustmentTransferTarget(val identity: PhotoIdentity, val displayName: String,
    val defaultSettings: EditSettings, val context: AdjustmentTransferContext,
    val isCurrent: () -> Boolean = { true }, val validateSource: (() -> Unit)? = null,
    val validateHistorySource: (() -> Unit)? = validateSource, val isX3f: Boolean = false)
enum class AdjustmentStatus { APPLIED, UNCHANGED, SKIPPED, BLOCKED, CONFLICT, FAILED }
data class AdjustmentOutcome(val targetID: String, val status: AdjustmentStatus,
    val saved: PhotoEditState? = null, val error: Throwable? = null, val requiresHistoryDecision: Boolean = false)
data class PreparedAdjustmentTransfer(val id: UUID, val payload: AdjustmentPayload, val targets: List<Target>,
    val action: AdjustmentHistoryTransaction.Action = AdjustmentHistoryTransaction.Action.PASTE,
    val notices: List<AdjustmentTransferNotice> = emptyList()) {
    data class Target(val id: String, val displayName: String, val original: PhotoEditState?, val candidate: EditSettings?,
        val unchanged: Boolean, val isCurrent: () -> Boolean, val validateSource: (() -> Unit)?, val error: Throwable?,
        val validateHistorySource: (() -> Unit)? = validateSource, val editGeneration: Long = 0L,
        val notices: List<AdjustmentTransferNotice> = emptyList())
}
data class AdjustmentHistoryTransaction(val id: UUID, val action: Action, val fields: Set<AdjustmentField>, val parts: List<Part>) {
    enum class Action { PASTE, EDIT, PRESET, SYNCHRONIZE, SNAPSHOT }
    enum class State { APPLIED, UNDONE, REDO_INVALIDATED }
    data class Part(val id: UUID, val priorHead: UUID?, val identity: PhotoIdentity, val displayName: String,
        val before: EditSettings?, val after: EditSettings?, val state: State)
}

/** prepare 只读；提交和历史在同一后台队列执行，界面只读取已发布的历史快照。 */
class AdjustmentTransferSession(private val store: EditStore) {
    private val stateLock = Any()
    private val outcomes = mutableMapOf<UUID, MutableMap<String, AdjustmentOutcome>>()
    /** 本会话最后一次成功提交的记录，不写入磁盘。 */
    private val knownRecords = ConcurrentHashMap<String, PhotoEditState>()
    /** 预检结果的本会话代次；用于拒绝过期 prepared 操作。 */
    private val editGenerations = ConcurrentHashMap<String, Long>()
    private val historyHeads = mutableMapOf<String, UUID?>()
    private val sourceValidators = ConcurrentHashMap<String, () -> Unit>()
    @Volatile private var history = emptyList<AdjustmentHistoryTransaction>()
    val transactions: List<AdjustmentHistoryTransaction> get() = synchronized(stateLock) { history.toList() }
    var clipboard: AdjustmentPayload? = null
        private set

    fun editGeneration(identity: PhotoIdentity): Long = synchronized(stateLock) { editGenerations[identity.value] ?: 0L }
    fun isCurrentSave(saved: PhotoEditState): Boolean = synchronized(stateLock) { saved.sameAs(knownRecords[saved.identity.value]) }

    fun adoptProcessingMigration(saved: PhotoEditState) {
        synchronized(stateLock) {
            history = history.map { transaction ->
                transaction.copy(parts = transaction.parts.filter { it.identity != saved.identity })
            }.filter { it.parts.isNotEmpty() }
            historyHeads.remove(saved.identity.value)
            remember(saved)
        }
    }

    fun resetToUnmodified(identity: PhotoIdentity): PhotoEditState =
        store.resetToUnmodified(identity).also(::adoptProcessingMigration)

    fun refreshSource(
        identity: PhotoIdentity,
        validate: () -> Unit,
        record: PhotoEditState? = null,
        isCurrent: () -> Boolean = { true },
    ) {
        synchronized(stateLock) {
            if (!isCurrent()) return
            val key = identity.value
            val known = knownRecords[key] ?: return
            if (record != null && !record.sameAs(known)) {
                knownRecords[key] = record.copySettings()
                editGenerations.merge(key, 1L, Long::plus)
                historyHeads.remove(key)
            }
            sourceValidators[key] = validate
        }
    }
    fun retainsSource(identity: PhotoIdentity) = synchronized(stateLock) { knownRecords.containsKey(identity.value) }
    fun copy(scope: AdjustmentScope, settings: EditSettings, context: AdjustmentTransferContext): AdjustmentPayload {
        val captured = AdjustmentTransfer.capture(scope, settings, context)
        clipboard = captured
        return captured
    }
    fun prepare(payload: AdjustmentPayload, targets: List<AdjustmentTransferTarget>,
        action: AdjustmentHistoryTransaction.Action = AdjustmentHistoryTransaction.Action.PASTE,
        checkCancelled: () -> Unit = {}): PreparedAdjustmentTransfer {
        checkCancelled()
        payload.validate()
        val prepared = targets.distinctBy { it.identity }
            .filterNot { action == AdjustmentHistoryTransaction.Action.SYNCHRONIZE && it.identity.value == payload.source.identifier }
            .map { target ->
                checkCancelled()
                try {
                    if (!target.isCurrent()) throw draftError()
                    target.validateSource?.invoke()
                    val generation = editGeneration(target.identity)
                    val original = store.readState(target.identity, target.isX3f)
                    val before = (original.settings ?: target.defaultSettings).repairLegacyNormalX3f(target.isX3f)
                    val notices = mutableListOf<AdjustmentTransferNotice>()
                    val candidate = AdjustmentTransfer.prepare(payload, before, target.context.copy(
                        onTransferNotice = { notices.add(it) }))
                    PreparedAdjustmentTransfer.Target(target.identity.value, target.displayName, original, candidate,
                        candidate == before, target.isCurrent, target.validateSource, null, target.validateHistorySource, generation,
                        notices.toList())
                } catch (error: Exception) {
                    PreparedAdjustmentTransfer.Target(target.identity.value, target.displayName, null, null,
                        false, target.isCurrent, target.validateSource, error, target.validateHistorySource)
                }
            }
        return PreparedAdjustmentTransfer(UUID.randomUUID(), payload, prepared, action,
            prepared.flatMap { it.notices }.distinct())
    }
    fun apply(operation: PreparedAdjustmentTransfer, skipping: Set<String> = emptySet()): List<AdjustmentOutcome> {
        if (operation.targets.any { it.error != null && it.id !in skipping }) return operation.targets.map {
            AdjustmentOutcome(it.id, AdjustmentStatus.BLOCKED, error = it.error ?: unresolved("target preflight"))
        }
        return operation.targets.map { target ->
            val cached = outcomes[operation.id]?.get(target.id)
            if (cached?.status in setOf(AdjustmentStatus.APPLIED, AdjustmentStatus.UNCHANGED, AdjustmentStatus.SKIPPED)) return@map cached!!
            val result = when {
                operation.action == AdjustmentHistoryTransaction.Action.SYNCHRONIZE && target.id == operation.payload.source.identifier ->
                    AdjustmentOutcome(target.id, AdjustmentStatus.BLOCKED, error = unresolved("synchronization source"))
                target.id in skipping -> AdjustmentOutcome(target.id, AdjustmentStatus.SKIPPED)
                !target.isCurrent() -> AdjustmentOutcome(target.id, AdjustmentStatus.BLOCKED, error = draftError())
                target.original != null && target.candidate != null -> try {
                    target.validateSource?.invoke()
                    if (editGeneration(target.original.identity) != target.editGeneration)
                        throw AdjustmentOperationExpiredException()
                    if (target.unchanged) AdjustmentOutcome(target.id, AdjustmentStatus.UNCHANGED, saved = target.original)
                    else {
                        val saved = store.save(target.original.identity, target.candidate)
                        synchronized(stateLock) {
                            record(operation.id, operation.action, operation.payload.fields, target.displayName,
                                target.original, saved, target.validateHistorySource)
                        }
                        AdjustmentOutcome(target.id, AdjustmentStatus.APPLIED, saved = saved)
                    }
                } catch (error: PhotoChangedException) {
                    AdjustmentOutcome(target.id, AdjustmentStatus.CONFLICT, error = error)
                } catch (error: AdjustmentOperationExpiredException) {
                    AdjustmentOutcome(target.id, AdjustmentStatus.CONFLICT, error = error)
                } catch (error: Exception) { AdjustmentOutcome(target.id, AdjustmentStatus.FAILED, error = error) }
                else -> AdjustmentOutcome(target.id, AdjustmentStatus.BLOCKED, error = target.error)
            }
            outcomes.getOrPut(operation.id) { mutableMapOf() }[target.id] = result
            result
        }
    }
    // 显式全部重置在落盘时单向清除处理迁移回执；调整历史只保存编辑值快照，undo 恢复重置前参数但不恢复迁移回执。
    fun commitEdit(before: PhotoEditState, settings: EditSettings, displayName: String = before.identity.value,
        defaultSettings: EditSettings? = null, isCurrent: () -> Boolean = { true }, validateSource: (() -> Unit)? = null,
        validateHistorySource: (() -> Unit)? = validateSource,
        clearProcessingMigration: Boolean = false,
        acceptCommit: (PhotoEditState) -> Boolean = { true }): AdjustmentOutcome {
        val id = before.identity.value
        if (!isCurrent()) return AdjustmentOutcome(id, AdjustmentStatus.BLOCKED, error = draftError())
        return try {
            validateSource?.invoke()
            if (!isCurrent()) return AdjustmentOutcome(id, AdjustmentStatus.BLOCKED, error = draftError())
            // 普通保存优先使用本会话最新已提交记录，不被旧快照阻挡。
            val current = synchronized(stateLock) { knownRecords[id]?.takeIf { it.identity == before.identity } ?: before }
            val desired = if (current.settings == null && settings == defaultSettings) null else settings
            if (desired == current.settings) {
                val saved = if (clearProcessingMigration) store.save(current.identity, desired, clearProcessingMigration = true) else current
                synchronized(stateLock) {
                    if (acceptCommit(saved)) {
                        if (validateHistorySource != null) sourceValidators[id] = validateHistorySource
                        if (clearProcessingMigration) knownRecords[id] = saved else knownRecords.putIfAbsent(id, current)
                    }
                }
                AdjustmentOutcome(id, AdjustmentStatus.UNCHANGED, saved = saved)
            } else {
                val saved = store.save(current.identity, desired, clearProcessingMigration = clearProcessingMigration)
                synchronized(stateLock) {
                    if (acceptCommit(saved)) {
                        record(UUID.randomUUID(), AdjustmentHistoryTransaction.Action.EDIT, emptySet(), displayName, current, saved,
                            validateHistorySource)
                    }
                }
                AdjustmentOutcome(id, AdjustmentStatus.APPLIED, saved = saved)
            }
        } catch (error: PhotoChangedException) { AdjustmentOutcome(id, AdjustmentStatus.CONFLICT, error = error) }
          catch (error: Exception) { AdjustmentOutcome(id, AdjustmentStatus.FAILED, error = error) }
    }

    /**
     * Atomically applies an [EditSnapshot] onto the photo's latest committed settings as a single
     * undoable/redoable [AdjustmentHistoryTransaction.Action.SNAPSHOT] step.
     * Applying an SDR snapshot preserves any dormant HDR settings on the target photo.
     */
    fun applySnapshotOperation(
        before: PhotoEditState,
        snapshot: EditSnapshot,
        displayName: String = before.identity.value,
        defaultSettings: EditSettings? = null,
        isCurrent: () -> Boolean = { true },
        validateSource: (() -> Unit)? = null,
        validateHistorySource: (() -> Unit)? = validateSource,
        acceptCommit: (PhotoEditState) -> Boolean = { true },
    ): AdjustmentOutcome {
        val id = before.identity.value
        if (!isCurrent()) return AdjustmentOutcome(id, AdjustmentStatus.BLOCKED, error = draftError())
        return try {
            validateSource?.invoke()
            if (!isCurrent()) return AdjustmentOutcome(id, AdjustmentStatus.BLOCKED, error = draftError())
            val current = synchronized(stateLock) { knownRecords[id]?.takeIf { it.identity == before.identity } ?: before }
            val currentSettings = current.settings ?: defaultSettings
                ?: return AdjustmentOutcome(id, AdjustmentStatus.BLOCKED, error = AdjustmentNotReadyException())
            val desired = snapshot.applyOnto(currentSettings)
            if (desired == current.settings) {
                synchronized(stateLock) {
                    if (acceptCommit(current)) {
                        if (validateHistorySource != null) sourceValidators[id] = validateHistorySource
                        knownRecords.putIfAbsent(id, current)
                    }
                }
                AdjustmentOutcome(id, AdjustmentStatus.UNCHANGED, saved = current)
            } else {
                val saved = store.save(current.identity, desired)
                synchronized(stateLock) {
                    if (acceptCommit(saved)) {
                        record(
                            id = UUID.randomUUID(),
                            action = AdjustmentHistoryTransaction.Action.SNAPSHOT,
                            fields = AdjustmentField.entries.toSet(),
                            displayName = displayName,
                            before = current,
                            after = saved,
                            validateSource = validateHistorySource,
                        )
                    }
                }
                AdjustmentOutcome(id, AdjustmentStatus.APPLIED, saved = saved)
            }
        } catch (error: PhotoChangedException) {
            AdjustmentOutcome(id, AdjustmentStatus.CONFLICT, error = error)
        } catch (error: Exception) {
            AdjustmentOutcome(id, AdjustmentStatus.FAILED, error = error)
        }
    }

    fun canUndoPhoto(identity: PhotoIdentity) = photoHistoryID(identity, true) != null
    fun canRedoPhoto(identity: PhotoIdentity) = photoHistoryID(identity, false) != null
    fun photoHistoryID(identity: PhotoIdentity, undo: Boolean): UUID? {
        val desired = if (undo) AdjustmentHistoryTransaction.State.APPLIED else AdjustmentHistoryTransaction.State.UNDONE
        return (if (undo) history.asReversed() else history).firstOrNull { transaction ->
            transaction.parts.any { it.identity == identity && it.state == desired }
        }?.id
    }
    fun undoPhoto(identity: PhotoIdentity, transactionID: UUID? = null, isCurrent: (String) -> Boolean = { true }) =
        historyPhoto(identity, transactionID, true, isCurrent)
    fun redoPhoto(identity: PhotoIdentity, transactionID: UUID? = null, isCurrent: (String) -> Boolean = { true }) =
        historyPhoto(identity, transactionID, false, isCurrent)
    fun undoTransaction(id: UUID, skipping: Set<String> = emptySet(), isCurrent: (String) -> Boolean = { true }) =
        runHistory(id, null, true, skipping, isCurrent)
    fun redoTransaction(id: UUID, skipping: Set<String> = emptySet(), isCurrent: (String) -> Boolean = { true }) =
        runHistory(id, null, false, skipping, isCurrent)
    private fun historyPhoto(identity: PhotoIdentity, id: UUID?, undo: Boolean, isCurrent: (String) -> Boolean): List<AdjustmentOutcome> {
        val transactionID = id ?: photoHistoryID(identity, undo) ?: return emptyList()
        return runHistory(transactionID, identity, undo, emptySet(), isCurrent)
    }
    private fun runHistory(id: UUID, photo: PhotoIdentity?, undo: Boolean, skipping: Set<String>,
        isCurrent: (String) -> Boolean): List<AdjustmentOutcome> {
        val transaction = history.indexOfFirst { it.id == id }
        if (transaction < 0) return emptyList()
        val desired = if (undo) AdjustmentHistoryTransaction.State.APPLIED else AdjustmentHistoryTransaction.State.UNDONE
        val selected = history[transaction].parts.withIndex().filter { (_, part) ->
            part.state == desired && (photo == null || part.identity == photo)
        }
        val prepared = mutableMapOf<Int, PhotoEditState>()
        val rejected = mutableMapOf<Int, AdjustmentOutcome>()
        for ((index, part) in selected) {
            val key = part.identity.value
            if (key in skipping) continue
            try {
                if (!isCurrent(key)) throw draftError()
                val (validate, current, head) = synchronized(stateLock) {
                    Triple(sourceValidators[key], knownRecords[key], historyHeads[key])
                }
                validate?.invoke()
                if (current == null) throw PhotoChangedException()
                if (current.identity != part.identity ||
                    head != (if (undo) part.id else part.priorHead) ||
                    current.settings != (if (undo) part.after else part.before)) throw AdjustmentHistoryOrderException()
                prepared[index] = current
            } catch (error: Exception) {
                val conflict = error is PhotoChangedException || error is AdjustmentHistoryOrderException
                rejected[index] = AdjustmentOutcome(key, if (conflict) AdjustmentStatus.CONFLICT else AdjustmentStatus.BLOCKED,
                    error = error, requiresHistoryDecision = true)
            }
        }
        if (rejected.isNotEmpty()) return selected.map { (index, part) ->
            rejected[index] ?: AdjustmentOutcome(part.identity.value,
                if (part.identity.value in skipping) AdjustmentStatus.SKIPPED else AdjustmentStatus.BLOCKED,
                error = unresolved("history conflict"))
        }
        return selected.map { (index, part) ->
            val key = part.identity.value
            val current = prepared[index] ?: return@map AdjustmentOutcome(key, AdjustmentStatus.SKIPPED)
            if (!isCurrent(key)) return@map AdjustmentOutcome(key, AdjustmentStatus.BLOCKED,
                error = draftError(), requiresHistoryDecision = true)
            try {
                val validate = synchronized(stateLock) { sourceValidators[key] }
                validate?.invoke()
                val saved = store.save(current.identity, if (undo) part.before else part.after)
                synchronized(stateLock) {
                    remember(saved); historyHeads[key] = if (undo) part.priorHead else part.id
                    val parts = history[transaction].parts.toMutableList()
                    parts[index] = part.copy(state = if (undo) AdjustmentHistoryTransaction.State.UNDONE else AdjustmentHistoryTransaction.State.APPLIED)
                    history = history.mapIndexed { i, item -> if (i == transaction) item.copy(parts = parts) else item }
                }
                AdjustmentOutcome(key, AdjustmentStatus.APPLIED, saved = saved)
            } catch (error: PhotoChangedException) {
                AdjustmentOutcome(key, AdjustmentStatus.CONFLICT, error = error, requiresHistoryDecision = true)
            } catch (error: Exception) { AdjustmentOutcome(key, AdjustmentStatus.FAILED, error = error) }
        }
    }

    private fun record(id: UUID, action: AdjustmentHistoryTransaction.Action, fields: Set<AdjustmentField>, displayName: String,
        before: PhotoEditState, after: PhotoEditState, validateSource: (() -> Unit)?) {
        val key = after.identity.value
        val priorHead = if (before.sameAs(knownRecords[key])) historyHeads[key] else null
        remember(after)
        if (validateSource != null) sourceValidators[key] = validateSource
        history = history.map { transaction -> transaction.copy(parts = transaction.parts.map { part ->
            if (part.identity.value == key && part.state == AdjustmentHistoryTransaction.State.UNDONE)
                part.copy(state = AdjustmentHistoryTransaction.State.REDO_INVALIDATED) else part
        }) }
        val part = AdjustmentHistoryTransaction.Part(UUID.randomUUID(), priorHead, after.identity, displayName,
            before.settings, after.settings, AdjustmentHistoryTransaction.State.APPLIED)
        historyHeads[key] = part.id
        val index = history.indexOfFirst { it.id == id }
        if (index < 0) history += AdjustmentHistoryTransaction(id, action, fields.toSet(), listOf(part))
        else history = history.mapIndexed { i, transaction ->
            if (i == index) transaction.copy(parts = transaction.parts + part) else transaction
        }
    }

    private fun remember(saved: PhotoEditState) {
        val key = saved.identity.value
        knownRecords[key] = saved.copySettings()
        editGenerations.merge(key, 1L, Long::plus)
    }
    private fun draftError() = AdjustmentTransferException(AdjustmentFailure.DRAFT)
    private fun unresolved(detail: String) = AdjustmentTransferException(AdjustmentFailure.INCOMPATIBLE, "unresolved $detail")
}
