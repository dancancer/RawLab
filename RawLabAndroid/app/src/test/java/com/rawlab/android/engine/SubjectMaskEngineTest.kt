package com.rawlab.android.engine

import android.graphics.Bitmap
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.runBlocking
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.nio.ByteBuffer
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

class SubjectMaskEngineTest {
    @get:Rule val folder = TemporaryFolder()

    private class Fake(val run: (Int, FloatArray?, ByteBuffer) -> SubjectMaskNativeResult) : SubjectMaskCalls {
        override fun available() = true
        override fun detect(
            bitmap: Bitmap, width: Int, height: Int, level: Int, box: FloatArray?,
            modelDirectories: Array<String?>, cancelled: ByteBuffer,
        ): SubjectMaskNativeResult {
            assertEquals(3, modelDirectories.size)
            return run(level, box, cancelled)
        }
    }

    // 只传递引用，不访问像素。
    private val picture: Bitmap = Bitmap::class.java.getDeclaredConstructor().apply { isAccessible = true }.newInstance()

    private fun engine(run: (Int, FloatArray?, ByteBuffer) -> SubjectMaskNativeResult) =
        SubjectMaskEngine(Fake(run), List(3) { AiModelStore(folder.root, "{}", "missing") })

    @Test
    fun reportsEveryOutcome() = runBlocking {
        fun detect(outcome: Int, level: Int = 1) = runBlocking {
            engine { _, _, _ -> SubjectMaskNativeResult(outcome, level, 8, 4, "data", "source", "detail") }
                .detect(picture, SubjectLevel.FINE)
        }
        assertEquals(SubjectMaskResult.Found(SubjectLevel.BALANCED, 8, 4, "data", "source"), detect(0))
        assertEquals(SubjectMaskResult.NoSubject, detect(1))
        assertEquals(SubjectMaskResult.Unsupported, detect(2))
        assertEquals(SubjectMaskResult.ModelMissing(SubjectLevel.FAST), detect(3, level = 0))
        assertEquals(SubjectMaskResult.OutOfMemory, detect(4))
        assertEquals(SubjectMaskResult.TooComplex, detect(6))
        assertEquals(SubjectMaskResult.Failed("detail"), detect(7))
    }

    @Test
    fun passesTheLevelAndTheBox() = runBlocking<Unit> {
        engine { level, box, _ ->
            assertEquals(2, level)
            assertEquals(listOf(0.1f, 0.2f, 0.3f, 0.4f), box!!.toList())
            SubjectMaskNativeResult(1, 2, 0, 0, null, null, null)
        }.detect(picture, SubjectLevel.FINE, SubjectBox(0.1f, 0.2f, 0.3f, 0.4f))
    }

    @Test
    fun cancellingReachesTheNativeCallAndWaitsForIt() = runBlocking {
        val started = CountDownLatch(1)
        var finished = false
        val engine = engine { _, _, cancelled ->
            started.countDown()
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(10)
            while (cancelled.get(0) == 0.toByte() && System.nanoTime() < deadline) Thread.sleep(5)
            Thread.sleep(100)  // 收到取消后还要收尾，这段时间照片仍在使用
            finished = cancelled.get(0) == 1.toByte()
            SubjectMaskNativeResult(5, 0, 0, 0, null, null, null)
        }
        val detection = async(Dispatchers.Default) { engine.detect(picture, SubjectLevel.FAST) }
        assertTrue(started.await(10, TimeUnit.SECONDS))
        detection.cancel()
        detection.join()
        assertTrue(detection.isCancelled)
        assertTrue("the picture is still in use until the native call returns", finished)
    }

    @Test
    fun removesTheModelsOfEveryLevel() = runBlocking {
        val roots = SubjectLevel.entries.map { File(folder.root, it.name) }
        val engine = SubjectMaskEngine(Fake { _, _, _ -> error("not used") }, roots.map { AiModelStore(it, "{}", "missing") })
        assertEquals("nothing was downloaded yet", 0L, engine.modelBytes())
        for ((index, root) in roots.withIndex().drop(1))
            File(root, "0".repeat(64)).apply { mkdirs() }.resolve("model.onnx").writeBytes(ByteArray(1000 * index))
        assertEquals(3000L, engine.modelBytes())
        engine.removeModels()
        assertEquals(0L, engine.modelBytes())
    }
}
