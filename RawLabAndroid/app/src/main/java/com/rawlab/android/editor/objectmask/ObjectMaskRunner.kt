package com.rawlab.android.editor.objectmask

import android.graphics.Bitmap
import com.rawlab.android.engine.DomainNative
import com.rawlab.android.engine.DomainNativeException
import com.rawlab.android.engine.ObjectMaskCore
import com.rawlab.android.engine.ObjectMaskRequest
import com.rawlab.android.settings.RasterMaskBudget
import kotlinx.coroutines.CompletableDeferred
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit

/**
 * 照着 [ObjectSelectState] 的要求在单条串行后台线程上排队、取消、计时，再把结果报告给状态机。
 * 除 [picture] 的回调外，都在主线程上调用。
 */
internal class ObjectMaskRunner(
    private val core: ObjectMaskCore,
    private val mainDelivery: (() -> Unit) -> Unit,
    private val settleDelayMs: Long = DEFAULT_SETTLE_DELAY_MS,
    private val report: ((ObjectSelectState) -> List<ObjectSelectState.Effect>) -> Unit,
) {
    /** 准备识别用的图，可以在任何线程上交回来，但一定要交回来一次。 */
    fun interface PictureProvider {
        fun load(request: ObjectMaskRequest, deliver: (Result<Bitmap>) -> Unit)
    }

    private val worker = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "rawlab-object-mask").apply { isDaemon = true }
    }
    private val scheduler: ScheduledExecutorService = Executors.newSingleThreadScheduledExecutor { runnable ->
        Thread(runnable, "rawlab-object-settle").apply { isDaemon = true }
    }
    private val running = CopyOnWriteArrayList<ObjectMaskRequest>()
    @Volatile private var refining: ObjectMaskRequest? = null
    @Volatile private var pendingSettle: ScheduledFuture<*>? = null
    @Volatile private var closed = false

    /** [ObjectSelectState.Effect.Write] 由客户端自己做，不能传进来。 */
    fun perform(effect: ObjectSelectState.Effect, picture: PictureProvider, free: RasterMaskBudget) {
        when (effect) {
            is ObjectSelectState.Effect.Open -> open(effect.ticket, picture)
            is ObjectSelectState.Effect.Select -> {
                val request = begin()
                submit {
                    val outcome = runSelection(request) { core.select(effect.prompt, request) }
                    finish(request) { it.selected(effect.ticket, outcome) }
                }
            }
            is ObjectSelectState.Effect.Settle -> {
                pendingSettle?.cancel(false)
                if (!closed) {
                    pendingSettle = scheduler.schedule({
                        mainDelivery {
                            if (!closed) report { it.settled(effect.ticket) }
                        }
                    }, settleDelayMs, TimeUnit.MILLISECONDS)
                }
            }
            is ObjectSelectState.Effect.Refine -> {
                val request = begin()
                refining = request
                submit {
                    val outcome = runSelection(request) {
                        core.refine(effect.prompt, free.pixels, free.characters.toLong(), request)?.let { found ->
                            ObjectSelection(
                                raster = effect.ticket.photo.lens.addTo(found.raster),
                                coverage = found.coverage,
                                hasFineEdge = found.hasFineEdge,
                            )
                        }
                    }
                    finish(request) { it.refined(effect.ticket, outcome) }
                }
            }
            ObjectSelectState.Effect.CancelRefine -> refining?.cancel()
            ObjectSelectState.Effect.Cancel -> {
                pendingSettle?.cancel(false)
                pendingSettle = null
                running.forEach(ObjectMaskRequest::cancel)
            }
            ObjectSelectState.Effect.Idle -> submit { core.idle() }
            ObjectSelectState.Effect.Close -> submit { core.close() }
            is ObjectSelectState.Effect.Write -> error("the client writes the layer")
        }
    }

    /** 等待串行后台线程上已排队的所有任务（含 close / refine / select）执行完毕，供设置页删模型前调用。 */
    suspend fun awaitQueueIdle() {
        if (closed) return
        val done = CompletableDeferred<Unit>()
        try {
            worker.execute { done.complete(Unit) }
        } catch (_: RejectedExecutionException) {
            done.complete(Unit)
        }
        done.await()
    }

    /** 释放后台线程并关闭底层会话。调用后此 Runner 不可复用。 */
    fun shutdown() {
        if (closed) return
        closed = true
        pendingSettle?.cancel(false)
        pendingSettle = null
        running.forEach(ObjectMaskRequest::cancel)
        scheduler.shutdownNow()
        try {
            worker.execute { core.close() }
        } catch (_: RejectedExecutionException) {
            // 已关闭。
        }
        worker.shutdown()
    }

    private fun open(ticket: ObjectSelectState.Ticket, picture: PictureProvider) {
        val request = begin()
        // 只在串行队列上读写。核对模型和出图同时进行；没有模型时不用等图出来。
        val modelBox = arrayOfNulls<File>(1)
        submit {
            val failure = runUnit(request) { modelBox[0] = core.modelDirectory() }
            if (failure != null) {
                request.cancel()
                finish(request) { it.opened(ticket, failure) }
            }
        }
        picture.load(request) { image ->
            submit {
                val failure = runUnit(request) {
                    val directory = modelBox[0] ?: throw ObjectMaskException(ObjectMaskFailure.MODEL_MISSING)
                    core.open(image.getOrThrow(), directory, request)
                }
                finish(request) { it.opened(ticket, failure) }
            }
        }
    }

    private fun begin(): ObjectMaskRequest {
        val request = ObjectMaskRequest()
        running += request
        return request
    }

    private fun finish(request: ObjectMaskRequest, change: (ObjectSelectState) -> List<ObjectSelectState.Effect>) {
        mainDelivery {
            running.remove(request)
            if (refining === request) refining = null
            if (!closed) report(change)
        }
    }

    private fun submit(task: () -> Unit) {
        if (closed) return
        try {
            worker.execute(task)
        } catch (_: RejectedExecutionException) {
            // 正在关闭。
        }
    }

    private inline fun runUnit(request: ObjectMaskRequest, body: () -> Unit): ObjectMaskFailure? {
        if (request.isCancelled) return ObjectMaskFailure.CANCELLED
        return try {
            body()
            null
        } catch (error: Throwable) {
            classify(request, error)
        }
    }

    private inline fun runSelection(request: ObjectMaskRequest, body: () -> ObjectSelection?): ObjectSelectState.Outcome {
        if (request.isCancelled) return ObjectSelectState.Outcome.Failure(ObjectMaskFailure.CANCELLED)
        return try {
            ObjectSelectState.Outcome.Success(body())
        } catch (error: Throwable) {
            ObjectSelectState.Outcome.Failure(classify(request, error))
        }
    }

    private fun classify(request: ObjectMaskRequest, error: Throwable): ObjectMaskFailure = when {
        request.isCancelled -> ObjectMaskFailure.CANCELLED
        error is ObjectMaskException -> error.failure
        error is DomainNativeException && error.status == DomainNative.STATUS_OUT_OF_MEMORY -> ObjectMaskFailure.OUT_OF_MEMORY
        error is OutOfMemoryError -> ObjectMaskFailure.OUT_OF_MEMORY
        else -> ObjectMaskFailure.FAILED
    }

    companion object {
        /**
         * 平板实测（点击间隔 1.5/2.5/4 s × settle 1/2/3 s）：BiRefNet 精修中途取消需等当前推理结束（1.4–2.1 s），
         * settle 设为 3 s 时 1.5 s 与 2.5 s 连续点选均 0.17 s 立即响应且 0 次无效取消。
         */
        const val DEFAULT_SETTLE_DELAY_MS = 3_000L
    }
}
