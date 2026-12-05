package com.rawlab.android.batch

import com.rawlab.android.batch.journal.BatchJournal
import com.rawlab.android.engine.NativeProcessingException
import com.rawlab.android.photo.BatchGlobalFailure
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.X3fMode
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.joinAll
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

// ============================================================================
//  批量导出的三阶段有界流水线（Stage 1 解码 -> Stage 2 显影 -> Stage 3 发布与日志）
// ============================================================================

object BatchRunner {
    internal const val PIPELINE_CAPACITY = 2

    private sealed interface Stage1Outcome {
        data class Ready(
            val index: Int,
            val target: BatchTarget,
            val outputName: String,
            val settings: EditSettings,
            val prepared: Any?,
        ) : Stage1Outcome

        data class HandledFailure(val index: Int) : Stage1Outcome
        data class Cancelled(val index: Int) : Stage1Outcome
    }

    private data class Stage1Slot(
        val index: Int,
        val row: BatchRow,
        val settingsMode: BatchSettingsMode,
        val settings: EditSettings,
        val result: CompletableDeferred<Stage1Outcome> = CompletableDeferred(),
    )

    private data class RenderedItem<T>(
        val index: Int,
        val outputName: String,
        val target: BatchTarget,
        val payload: T,
    )

    fun <T> run(
        job: BatchJob,
        render: (BatchTarget, EditSettings) -> T,
        write: (T, String, BatchTarget) -> Unit,
        shouldCancel: () -> Boolean = { false },
        journal: BatchJournal? = null,
        didUpdate: (BatchJob) -> Unit = {},
        publish: ((T, String, BatchTarget, (String) -> Unit) -> Unit)? = null,
        dispose: (T) -> Unit = {},
        onlyIDs: Set<String>? = null,
        resolveX3fMode: (BatchTarget) -> X3fMode = BatchJob.x3fModeResolver(),
        stage1Concurrency: Int = 2,
        stage2Concurrency: Int = 1,
        stage3Concurrency: Int = 2,
        prepare: ((BatchTarget, EditSettings) -> Any?)? = null,
        renderPrepared: ((BatchTarget, EditSettings, Any?) -> T)? = null,
        disposePrepared: ((Any?) -> Unit)? = null,
    ): BatchJob {
        job.validate()
        val stateLock = Any()
        var current = job.withRows(
            job.rows.map { if (it.status == BatchRowStatus.PROCESSING) it.copy(status = BatchRowStatus.PENDING) else it },
            null,
        )
        val terminalOutcomes = mutableSetOf<Int>()

        fun commitLocked(index: Int? = null, sync: Boolean = true) {
            if (index == null) journal?.save(current) else journal?.recordRow(current, index, sync = sync)
            didUpdate(current)
        }

        fun commit(index: Int? = null, sync: Boolean = true) = synchronized(stateLock) {
            commitLocked(index, sync)
        }

        fun updateRow(index: Int, sync: Boolean, transform: (BatchRow) -> BatchRow) = synchronized(stateLock) {
            val updated = current.rows.toMutableList()
            updated[index] = transform(updated[index])
            current = current.withRows(updated)
            commitLocked(index, sync)
        }

        val globalFailure = AtomicReference<BatchGlobalFailure?>(null)

        fun recordGlobalFailure(failedIndex: Int, error: BatchGlobalFailure) {
            globalFailure.compareAndSet(null, error)
            synchronized(stateLock) {
                val failed = current.rows.mapIndexed { idx, row ->
                    if (idx == failedIndex || row.status == BatchRowStatus.PROCESSING) {
                        row.copy(status = BatchRowStatus.FAILED, error = error.message)
                    } else {
                        row
                    }
                }
                terminalOutcomes += failedIndex
                current = current.withRows(failed, error.message)
                commitLocked(sync = true)
            }
        }

        val eligibleIndices = current.rows.indices.filter { index ->
            (onlyIDs == null || current.rows[index].id in onlyIDs) &&
                current.rows[index].status !in setOf(
                    BatchRowStatus.SUCCESS,
                    BatchRowStatus.NEEDS_CONFIRMATION,
                    BatchRowStatus.PUBLISHING,
                )
        }

        try {
            commit()
            if (eligibleIndices.isEmpty()) return current

            val s1Workers = stage1Concurrency.coerceIn(1, 8)
            val s2Workers = stage2Concurrency.coerceIn(1, 4)
            val s3Workers = stage3Concurrency.coerceIn(1, 4)

            runBlocking {
                val decodeChannel = Channel<Stage1Slot>(capacity = PIPELINE_CAPACITY)
                val slotChannel = Channel<Stage1Slot>(capacity = PIPELINE_CAPACITY)
                val renderedChannel = Channel<RenderedItem<T>>(capacity = PIPELINE_CAPACITY)
                val stage1Remaining = AtomicInteger(s1Workers)
                val stage2Remaining = AtomicInteger(s2Workers)

                fun isCancelledException(error: Throwable): Boolean =
                    error is CancellationException ||
                        (error is NativeProcessingException && error.status == NativeProcessingException.CANCELLED)

                fun recordPrePublishFailure(index: Int, error: Throwable) {
                    if (error is BatchGlobalFailure) {
                        recordGlobalFailure(index, error)
                        return
                    }
                    synchronized(stateLock) {
                        val updated = current.rows.toMutableList()
                        val cancelled = (shouldCancel() || isCancelledException(error)) &&
                            updated[index].status != BatchRowStatus.PUBLISHING
                        updated[index] = updated[index].copy(
                            status = if (cancelled) BatchRowStatus.CANCELLED
                            else if (updated[index].status == BatchRowStatus.PUBLISHING) BatchRowStatus.NEEDS_CONFIRMATION
                            else BatchRowStatus.FAILED,
                            error = if (cancelled) null else error.message ?: error.javaClass.simpleName,
                        )
                        terminalOutcomes += index
                        current = current.withRows(updated)
                        commitLocked(index, sync = true)
                    }
                }

                // Stage 0 Feeder: resolve settings in strict row order and feed bounded Stage 1 & slot queues.
                val feederJob = launch(Dispatchers.Default) {
                    try {
                        for (index in eligibleIndices) {
                            if (globalFailure.get() != null || shouldCancel()) break
                            val (row, mode, settings) = synchronized(stateLock) {
                                val r = current.rows[index]
                                Triple(r, current.settingsMode, current.settingsFor(r.target, resolveX3fMode))
                            }
                            val slot = Stage1Slot(index, row, mode, settings)
                            decodeChannel.send(slot)
                            slotChannel.send(slot)
                        }
                    } finally {
                        decodeChannel.close()
                        slotChannel.close()
                    }
                }

                // Stage 1: Bounded I/O + checksum verify + optional decode/probe workers.
                val stage1Jobs = (0 until s1Workers).map {
                    launch(Dispatchers.IO) {
                        try {
                            for (slot in decodeChannel) {
                                val index = slot.index
                                try {
                                    if (globalFailure.get() != null) {
                                        slot.result.complete(Stage1Outcome.HandledFailure(index))
                                        continue
                                    }
                                    if (shouldCancel()) {
                                        updateRow(index, sync = true) { it.copy(status = BatchRowStatus.CANCELLED, error = null) }
                                        synchronized(stateLock) { terminalOutcomes += index }
                                        slot.result.complete(Stage1Outcome.Cancelled(index))
                                        continue
                                    }
                                    if (slot.settingsMode == BatchSettingsMode.PER_TARGET_FROZEN) {
                                        slot.row.target.frozen!!.verifyFiles(slot.row.target.sourceFile)
                                    }
                                    val prepared = prepare?.invoke(slot.row.target, slot.settings)
                                    if (globalFailure.get() != null) {
                                        runCatching { disposePrepared?.invoke(prepared) }
                                        slot.result.complete(Stage1Outcome.HandledFailure(index))
                                        continue
                                    }
                                    if (shouldCancel()) {
                                        runCatching { disposePrepared?.invoke(prepared) }
                                        updateRow(index, sync = true) { it.copy(status = BatchRowStatus.CANCELLED, error = null) }
                                        synchronized(stateLock) { terminalOutcomes += index }
                                        slot.result.complete(Stage1Outcome.Cancelled(index))
                                        continue
                                    }
                                    slot.result.complete(
                                        Stage1Outcome.Ready(index, slot.row.target, slot.row.outputName, slot.settings, prepared),
                                    )
                                } catch (error: Throwable) {
                                    recordPrePublishFailure(index, error)
                                    slot.result.complete(Stage1Outcome.HandledFailure(index))
                                }
                            }
                        } finally {
                            stage1Remaining.decrementAndGet()
                        }
                    }
                }

                // Stage 2: Bounded develop/render worker(s) (1 dedicated GPU session by default).
                val stage2Jobs = (0 until s2Workers).map {
                    launch(Dispatchers.Default) {
                        try {
                            for (slot in slotChannel) {
                                val outcome = slot.result.await()
                                if (outcome !is Stage1Outcome.Ready) continue
                                if (globalFailure.get() != null) {
                                    runCatching { disposePrepared?.invoke(outcome.prepared) }
                                    continue
                                }
                                if (shouldCancel()) {
                                    runCatching { disposePrepared?.invoke(outcome.prepared) }
                                    updateRow(outcome.index, sync = true) {
                                        it.copy(status = BatchRowStatus.CANCELLED, error = null)
                                    }
                                    synchronized(stateLock) { terminalOutcomes += outcome.index }
                                    continue
                                }
                                updateRow(outcome.index, sync = false) {
                                    it.copy(status = BatchRowStatus.PROCESSING, error = null)
                                }
                                val payload: T = try {
                                    try {
                                        if (renderPrepared != null) {
                                            renderPrepared(outcome.target, outcome.settings, outcome.prepared)
                                        } else {
                                            render(outcome.target, outcome.settings)
                                        }
                                    } finally {
                                        runCatching { disposePrepared?.invoke(outcome.prepared) }
                                    }
                                } catch (error: Throwable) {
                                    recordPrePublishFailure(outcome.index, error)
                                    continue
                                }
                                // Q12: render 正常返回 ⇒ 该行已过提交点；置为 PUBLISHING 并送入 Stage 3 排空。
                                updateRow(outcome.index, sync = false) {
                                    it.copy(status = BatchRowStatus.PUBLISHING)
                                }
                                try {
                                    renderedChannel.send(
                                        RenderedItem(outcome.index, outcome.outputName, outcome.target, payload),
                                    )
                                } catch (error: Throwable) {
                                    runCatching { dispose(payload) }
                                    recordPrePublishFailure(outcome.index, error)
                                }
                            }
                        } finally {
                            if (stage2Remaining.decrementAndGet() == 0) {
                                renderedChannel.close()
                            }
                        }
                    }
                }

                // Stage 3: Bounded SAF/MediaStore publish + BatchJournal persistence (drains all PUBLISHING rows).
                val stage3Jobs = (0 until s3Workers).map {
                    launch(Dispatchers.IO) {
                        for (item in renderedChannel) {
                            try {
                                if (publish == null) {
                                    write(item.payload, item.outputName, item.target)
                                } else {
                                    publish(item.payload, item.outputName, item.target) { uri ->
                                        updateRow(item.index, sync = true) {
                                            it.copy(outputUri = uri, outputReady = false)
                                        }
                                    }
                                }
                                updateRow(item.index, sync = false) { it.copy(outputReady = true) }
                                updateRow(item.index, sync = true) { it.copy(status = BatchRowStatus.SUCCESS) }
                                synchronized(stateLock) { terminalOutcomes += item.index }
                            } catch (error: BatchGlobalFailure) {
                                recordGlobalFailure(item.index, error)
                            } catch (error: Throwable) {
                                updateRow(item.index, sync = true) {
                                    val cancelled = (shouldCancel() || isCancelledException(error)) &&
                                        it.status != BatchRowStatus.PUBLISHING
                                    it.copy(
                                        status = if (cancelled) BatchRowStatus.CANCELLED
                                        else if (it.status == BatchRowStatus.PUBLISHING) BatchRowStatus.NEEDS_CONFIRMATION
                                        else BatchRowStatus.FAILED,
                                        error = if (cancelled) null else error.message ?: error.javaClass.simpleName,
                                    )
                                }
                                synchronized(stateLock) { terminalOutcomes += item.index }
                            } finally {
                                dispose(item.payload)
                            }
                        }
                    }
                }

                feederJob.join()
                stage1Jobs.joinAll()
                stage2Jobs.joinAll()
                stage3Jobs.joinAll()
            }

            if (globalFailure.get() == null && shouldCancel()) {
                synchronized(stateLock) {
                    val cancellableStatuses = setOf(
                        BatchRowStatus.PENDING,
                        BatchRowStatus.PROCESSING,
                        BatchRowStatus.FAILED,
                        BatchRowStatus.CANCELLED,
                    )
                    var changed = false
                    val updated = current.rows.mapIndexed { i, row ->
                        if (i in eligibleIndices && i !in terminalOutcomes && row.status in cancellableStatuses) {
                            changed = true
                            row.copy(status = BatchRowStatus.CANCELLED)
                        } else {
                            row
                        }
                    }
                    if (changed) {
                        current = current.withRows(updated)
                        commitLocked(sync = true)
                    }
                }
            }
            return current
        } finally {
            journal?.close()
        }
    }

    fun <T> retryFailed(
        job: BatchJob,
        render: (BatchTarget, EditSettings) -> T,
        write: (T, String, BatchTarget) -> Unit,
        shouldCancel: () -> Boolean = { false },
        journal: BatchJournal? = null,
        dispose: (T) -> Unit = {},
        resolveX3fMode: (BatchTarget) -> X3fMode = BatchJob.x3fModeResolver(),
        stage1Concurrency: Int = 2,
        stage2Concurrency: Int = 1,
        stage3Concurrency: Int = 2,
    ): BatchJob = run(
        job.withRows(job.rows.map { if (it.status == BatchRowStatus.FAILED) it.copy(status = BatchRowStatus.PENDING, error = null) else it }),
        render,
        write,
        shouldCancel,
        journal,
        dispose = dispose,
        onlyIDs = job.rows.filter { it.status == BatchRowStatus.FAILED }.map { it.id }.toSet(),
        resolveX3fMode = resolveX3fMode,
        stage1Concurrency = stage1Concurrency,
        stage2Concurrency = stage2Concurrency,
        stage3Concurrency = stage3Concurrency,
    )
}
