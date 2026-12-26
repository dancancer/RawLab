package com.rawlab.android.editor.objectmask

import android.graphics.Bitmap
import com.rawlab.android.editor.TestBitmaps
import com.rawlab.android.engine.ObjectMaskCore
import com.rawlab.android.engine.ObjectMaskRequest
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.RasterMask
import com.rawlab.android.settings.RasterMaskBudget
import com.rawlab.android.settings.SubjectMaskLensMark
import com.rawlab.android.settings.X3fMode
import kotlinx.coroutines.runBlocking
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

/** 移植 Mac 的 ObjectMaskRunnerTests.swift，验证串行队列、取消语义、并发出图与模型核对。 */
class ObjectMaskRunnerTest {
    private class FakeCore : ObjectMaskCore {
        private val lock = Any()
        private val log = mutableListOf<String>()
        private val gates = mutableMapOf<String, CountDownLatch>()
        private val activeCalls = AtomicInteger(0)
        val maxConcurrency = AtomicInteger(0)

        @Volatile var directory: File? = File("/model")
        @Volatile var failure: Throwable? = null

        val calls: List<String> get() = synchronized(lock) { log.toList() }

        fun hold(name: String): CountDownLatch {
            val gate = CountDownLatch(1)
            synchronized(lock) { gates[name] = gate }
            return gate
        }

        private fun note(name: String, detail: String = "") {
            val concurrent = activeCalls.incrementAndGet()
            maxConcurrency.accumulateAndGet(concurrent, ::maxOf)
            val gate = synchronized(lock) {
                log += name + detail
                gates.remove(name)
            }
            try {
                gate?.await(10, TimeUnit.SECONDS)
            } finally {
                activeCalls.decrementAndGet()
            }
        }

        override fun modelDirectory(): File {
            note("model")
            return directory ?: throw ObjectMaskException(ObjectMaskFailure.MODEL_MISSING)
        }

        override fun open(bitmap: Bitmap, modelDirectory: File, request: ObjectMaskRequest) {
            note("open", " ${modelDirectory.path}")
            failure?.let { throw it }
        }

        private fun selection(request: ObjectMaskRequest): ObjectSelection {
            request.checkCancelled()
            return ObjectSelection(
                raster = RasterMask(1, 1, "eA==", source = "sam"),
                coverage = byteArrayOf(255.toByte()),
                hasFineEdge = true,
            )
        }

        override fun select(prompt: ObjectPrompt, request: ObjectMaskRequest): ObjectSelection? {
            note("select", " ${prompt.points.size}")
            return selection(request)
        }

        override fun refine(prompt: ObjectPrompt, freePixels: Long, freeChars: Long, request: ObjectMaskRequest): ObjectSelection? {
            note("refine", " $freePixels $freeChars")
            return selection(request)
        }

        override fun idle() = note("idle")
        override fun close() = note("close")
    }

    private class Client(val core: FakeCore, settleDelayMs: Long = 80L) : AutoCloseable {
        val main = Executors.newSingleThreadExecutor { Thread(it, "test-main") }
        val state = ObjectSelectState()
        val writes = CopyOnWriteArrayList<ObjectSelection>()
        val pictures = CopyOnWriteArrayList<Pair<ObjectMaskRequest, (Result<Bitmap>) -> Unit>>()
        val photo = ObjectMaskPhoto(1L, SubjectMaskLensMark(EditSettings(), isX3f = false), X3fMode.NORMAL)
        val runner = ObjectMaskRunner(core, { block -> main.execute(block) }, settleDelayMs) { change -> applyOnMain(change) }

        fun apply(change: (ObjectSelectState) -> List<ObjectSelectState.Effect>) {
            val done = CountDownLatch(1)
            main.execute {
                applyOnMain(change)
                done.countDown()
            }
            assertTrue(done.await(5, TimeUnit.SECONDS))
        }

        private fun applyOnMain(change: (ObjectSelectState) -> List<ObjectSelectState.Effect>) {
            for (effect in change(state)) {
                if (effect is ObjectSelectState.Effect.Write) {
                    writes += effect.selection
                    applyOnMain { it.written(effect.ticket) }
                } else {
                    runner.perform(
                        effect,
                        picture = ObjectMaskRunner.PictureProvider { req, deliver -> pictures += req to deliver },
                        free = RasterMaskBudget(7L, 9),
                    )
                }
            }
        }

        fun deliverPicture() {
            wait("picture requested") { pictures.isNotEmpty() }
            val (_, deliver) = pictures.removeAt(0)
            Thread { deliver(Result.success(TestBitmaps.stub())) }.start()
        }

        fun <T> read(block: () -> T): T {
            var value: T? = null
            val done = CountDownLatch(1)
            main.execute {
                value = block()
                done.countDown()
            }
            assertTrue(done.await(5, TimeUnit.SECONDS))
            @Suppress("UNCHECKED_CAST")
            return value as T
        }

        fun wait(message: String, condition: () -> Boolean) {
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5)
            while (!read(condition)) {
                if (System.nanoTime() > deadline) fail("$message; calls=${core.calls}")
                Thread.sleep(5)
            }
        }

        fun open() {
            apply { it.open(photo) }
            deliverPicture()
            wait("ready") { state.hint(slow = true) == ObjectSelectState.Hint.Draw }
        }

        override fun close() {
            runner.shutdown()
            main.shutdownNow()
        }
    }

    @Test
    fun fromOpenToDone() {
        val core = FakeCore()
        Client(core).use { client ->
            client.open()
            client.apply { it.draw(ObjectBox(0.0, 0.0, 1.0, 1.0)) }
            client.wait("the coarse selection") { client.state.selection != null }
            assertEquals(listOf("model", "open /model", "select 0"), core.calls)
            client.wait("refined after the pause") { core.calls.lastOrNull() == "refine 7 9" }
            client.apply { it.finish() }
            client.wait("one layer") { client.writes.size == 1 && core.calls.lastOrNull() == "idle" }
            assertEquals("sam;lens=off", client.writes[0].raster.source)
            client.runner.shutdown()
            client.wait("nothing stays open") { core.calls.lastOrNull() == "close" }
            assertEquals("never two native calls at once", 1, core.maxConcurrency.get())
        }
    }

    @Test
    fun missingModelIsKnownBeforeThePicture() {
        val core = FakeCore().apply { directory = null }
        Client(core).use { client ->
            client.apply { it.open(client.photo) }
            client.wait("told at once") { client.state.hint(slow = true) == ObjectSelectState.Hint.ModelMissing }
            assertTrue("the picture is not needed any more", client.pictures[0].first.isCancelled)
            client.pictures[0].second(Result.failure(RuntimeException("cancelled")))
            core.directory = File("/model")
            client.pictures.clear()
            client.apply { it.modelInstalled() }
            client.deliverPicture()
            client.wait("ready") { client.state.hint(slow = true) == ObjectSelectState.Hint.Draw }
            assertEquals(listOf("model", "model", "open /model"), core.calls)
        }
    }

    @Test
    fun pictureThatComesTooLateOpensNothing() {
        val core = FakeCore()
        Client(core).use { client ->
            client.apply { it.open(client.photo) }
            client.apply { it.cancel() }
            assertTrue(client.pictures[0].first.isCancelled)
            client.deliverPicture()
            client.wait("closed") { "close" in core.calls }
            Thread.sleep(100)
            assertFalse(core.calls.any { it.startsWith("open") })
        }
    }

    @Test
    fun onlyTheNewestPromptIsAskedWhileOneRuns() {
        val core = FakeCore()
        Client(core).use { client ->
            client.open()
            val gate = core.hold("select")
            client.apply { it.click(0.1, 0.1) }
            for (index in 2..6) client.apply { it.click(0.1 * index, 0.1) }
            gate.countDown()
            client.wait("the newest") { client.state.selection != null && !client.state.isFinding }
            assertEquals(listOf("select 1", "select 6"), core.calls.filter { it.startsWith("select") })
        }
    }

    @Test
    fun newPromptStopsRefinementAndCancelStopsEverything() {
        val core = FakeCore()
        Client(core).use { client ->
            client.open()
            val gate = core.hold("refine")
            client.apply { it.click(0.1, 0.1) }
            client.wait("refining") { core.calls.any { it.startsWith("refine") } }
            client.apply { it.click(0.2, 0.1) }
            gate.countDown()
            client.wait("asked again") { core.calls.count { it.startsWith("select") } == 2 }
            client.wait("answered") { !client.state.isFinding }

            val second = core.hold("refine")
            client.apply { it.finish() }
            client.wait("refining second") { core.calls.count { it.startsWith("refine") } == 2 }
            client.apply { it.cancel() }
            second.countDown()
            client.wait("models released") { core.calls.lastOrNull() == "idle" }
            assertEquals(0, client.writes.size)
            assertFalse(client.read { client.state.isOpen })
        }
    }

    @Test
    fun unknownErrorRetriesOnceThenReportsFailed() {
        val core = FakeCore().apply { failure = IllegalStateException("broken") }
        Client(core).use { client ->
            client.apply { it.open(client.photo) }
            client.deliverPicture()
            client.wait("opened once more by itself") { client.pictures.size == 1 }
            client.deliverPicture()
            client.wait("then says so") { client.state.hint(slow = true) == ObjectSelectState.Hint.NoticeHint(ObjectSelectState.Notice.FAILED) }
        }
    }

    @Test
    fun awaitQueueIdleWaitsForInFlightRefine() {
        val core = FakeCore()
        Client(core).use { client ->
            client.open()
            val gate = core.hold("refine")
            client.apply { it.click(0.1, 0.1) }
            client.wait("refining") { core.calls.any { it.startsWith("refine") } }
            var resumed = false
            val waiter = Thread {
                runBlocking { client.runner.awaitQueueIdle() }
                resumed = true
            }
            waiter.start()
            Thread.sleep(60)
            assertFalse("must wait for in-flight refine before deleting model files", resumed)
            gate.countDown()
            waiter.join(5_000)
            assertTrue(resumed)
        }
    }
}
