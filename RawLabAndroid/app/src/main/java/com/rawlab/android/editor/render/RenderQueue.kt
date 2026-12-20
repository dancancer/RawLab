package com.rawlab.android.editor.render

import java.util.concurrent.Executors

internal class RenderQueue<T, R>(
    private val render: (T, RenderCancellation) -> R,
    private val publish: (Long, Result<R>) -> Unit,
    private val release: () -> Unit,
    private val discard: (R) -> Unit = {},
    private val discardPending: (T) -> Unit = {},
    private val isCancellation: (Throwable) -> Boolean = { isExportCancellation(it) },
    private val canFinishInFlight: (T, T) -> Boolean = { _, _ -> false },
) : AutoCloseable {
    constructor(render: (T) -> R, publish: (Long, Result<R>) -> Unit, release: () -> Unit,
        discard: (R) -> Unit = {}, discardPending: (T) -> Unit = {},
        isCancellation: (Throwable) -> Boolean = { isExportCancellation(it) }) :
        this({ value, _ -> render(value) }, publish, release, discard, discardPending, isCancellation)

    private val worker = Executors.newSingleThreadExecutor { Thread(it, "rawlab-render") }
    private val lock = Any()
    private data class Task<T>(val revision: Long, val value: T, val cancellation: RenderCancellation = RenderCancellation())
    private var pending: Task<T>? = null
    private var revision = 0L
    private var running = false
    private var closed = false
    private var active: Task<T>? = null

    fun submit(value: T): Long = synchronized(lock) {
        check(!closed)
        revision += 1
        active?.let { if (!canFinishInFlight(it.value, value)) it.cancellation.cancel() }
        pending?.value?.let(discardPending)
        pending = Task(revision, value)
        if (!running) {
            running = true
            worker.execute(::drain)
        }
        revision
    }

    fun invalidate(): Long = synchronized(lock) {
        check(!closed)
        revision += 1
        active?.cancellation?.cancel()
        pending?.value?.let(discardPending)
        pending = null
        revision
    }

    private fun drain() {
        while (true) {
            val task = synchronized(lock) {
                val next = pending
                pending = null
                if (next == null || closed) { running = false; return }
                active = next
                next
            }
            val result = runCatching { render(task.value, task.cancellation) }
            val accepted = synchronized(lock) {
                active = null
                val progress = result.isSuccess && !task.cancellation.isCancelled &&
                    pending?.let { canFinishInFlight(task.value, it.value) } == true
                if (!closed && (task.revision == revision || progress)) { publish(task.revision, result); true } else false
            }
            if (!accepted) result.fold({ discard(it) },
                { error -> if (!closed && !isCancellation(error)) publish(task.revision, result) })
        }
    }

    fun performAfterPending(work: () -> Unit) = synchronized(lock) {
        check(!closed)
        worker.execute(work)
    }

    override fun close() = synchronized(lock) {
        if (!closed) {
            closed = true
            pending?.value?.let(discardPending)
            pending = null
            active?.cancellation?.cancel()
            worker.execute { try { release() } finally { worker.shutdown() } }
        }
    }
}
