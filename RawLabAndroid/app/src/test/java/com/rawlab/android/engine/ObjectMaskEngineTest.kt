package com.rawlab.android.engine

import android.graphics.Bitmap
import com.rawlab.android.editor.TestBitmaps
import com.rawlab.android.editor.objectmask.ObjectBox
import com.rawlab.android.editor.objectmask.ObjectMaskException
import com.rawlab.android.editor.objectmask.ObjectMaskFailure
import com.rawlab.android.editor.objectmask.ObjectPrompt
import com.rawlab.android.settings.RasterMaskRect
import kotlinx.coroutines.runBlocking
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.file.Files

class ObjectMaskEngineTest {
    private class FakeCalls : ObjectMaskCalls {
        var isAvailable = true
        var key: String? = "object-mask-onnx-mixed"
        var openResult = ObjectMaskNativeResult(42L, 0, 0, 0, 0, null, null, null, null, null)
        var selectResult = ObjectMaskNativeResult(0L, 0, 0, 2, 2, floatArrayOf(0f, 0f, 1f, 1f), "AAAA", "sam2.1-small/object/1", byteArrayOf(255.toByte(), 0, 0, 0), null)
        var refineResult = ObjectMaskNativeResult(0L, 0, 1, 4, 4, floatArrayOf(0.25f, 0.25f, 0.75f, 0.75f), "AAAA", "sam2.1-small/object/1;edge=sam", ByteArray(16) { 200.toByte() }, null)
        var lastFineDirs: Array<String?>? = null
        var lastFineLevel: Int = -1
        var lastFreePixels: Long = -1
        var lastFreeChars: Long = -1
        val closed = mutableListOf<Long>()
        val idled = mutableListOf<Long>()

        override fun available() = isAvailable
        override fun catalogKey() = key
        override fun open(bitmap: Bitmap, width: Int, height: Int, modelDirectory: String?, cancelled: ByteBuffer) = openResult
        override fun select(handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?, cancelled: ByteBuffer) = selectResult
        override fun refine(
            handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?,
            fineDirectories: Array<String?>, fineLevel: Int, freePixels: Long, freeChars: Long, cancelled: ByteBuffer,
        ): ObjectMaskNativeResult {
            lastFineDirs = fineDirectories
            lastFineLevel = fineLevel
            lastFreePixels = freePixels
            lastFreeChars = freeChars
            return refineResult
        }
        override fun idle(handle: Long) { idled += handle }
        override fun close(handle: Long) { closed += handle }
    }

    @Test
    fun refineWithoutBiRefNetUsesSamEdgeAndMarksFine() {
        val calls = FakeCalls()
        val engine = ObjectMaskEngine(calls, store = null)
        val request = ObjectMaskRequest()
        engine.open(TestBitmaps.stub(), File("/model"), request)

        val coarse = engine.select(ObjectPrompt(box = ObjectBox(0.1, 0.2, 0.8, 0.9)), request)
        assertNotNull(coarse)
        assertFalse("EDGE_COARSE must report hasFineEdge=false", coarse!!.hasFineEdge)

        val refined = engine.refine(ObjectPrompt(box = ObjectBox(0.1, 0.2, 0.8, 0.9)), 1_000_000L, 100_000L, request)
        assertNotNull(refined)
        assertTrue("EDGE_SAM counts as refined without BiRefNet", refined!!.hasFineEdge)
        assertEquals(RasterMaskRect(0.25, 0.25, 0.75, 0.75), refined.raster.rect)
        assertTrue(calls.lastFineDirs!!.all { it == null })
        assertEquals(1_000_000L, calls.lastFreePixels)
        assertEquals(100_000L, calls.lastFreeChars)

        engine.idle()
        assertEquals(listOf(42L), calls.idled)
        engine.close()
        assertEquals(listOf(42L), calls.closed)
    }

    @Test
    fun damagedModelIsVerifiedOnceRemovedAndReportedMissing() {
        val root = Files.createTempDirectory("object-engine-test").toFile()
        try {
            val archive = TestModelArchive(mapOf("manifest.json" to "{}".toByteArray(), "encoder.onnx" to "weights-data".toByteArray()))
            val store = TestModelServer(archive.bytes).use { server ->
                val s = AiModelStore(root, archive.catalog(server.url, 0), TestModelArchive.KEY, allowLoopbackHttp = true)
                runBlocking { s.download() }
                s
            }
            val installed = store.installedDirectory()
            assertNotNull(installed)
            // 一时读不出来或内存不够都不是损坏：按 status 与 reason 判定，报错但不删，恢复后照样能用。
            val oomEngine = ObjectMaskEngine(
                FakeCalls(),
                store,
                verifyOverride = { _, _ ->
                    throw DomainNativeException(
                        DomainNative.STATUS_OUT_OF_MEMORY,
                        """{"reason":"ai_model_error","message":"out of memory during sha256"}""",
                    )
                },
            )
            val oomErr = assertThrows(ObjectMaskException::class.java) { oomEngine.modelDirectory() }
            assertEquals(ObjectMaskFailure.OUT_OF_MEMORY, oomErr.failure)
            assertFalse("OOM must never mark model damaged", oomEngine.damagedOnVerify)
            assertNotNull("OOM must keep model files on disk", store.installedDirectory())

            val msgTextEngine = ObjectMaskEngine(
                FakeCalls(),
                store,
                verifyOverride = { _, _ ->
                    throw DomainNativeException(
                        DomainNative.STATUS_INVALID_ARGUMENT,
                        """{"reason":"invalid_argument","message":"text mentions ai_model_error but reason is not"}""",
                    )
                },
            )
            assertThrows(IOException::class.java) { msgTextEngine.modelDirectory() }
            assertFalse("must decide by status and reason, not message text", msgTextEngine.damagedOnVerify)
            assertNotNull("non-damage error keeps model files", store.installedDirectory())

            val busy = File(installed!!, "encoder.onnx")
            assertTrue(busy.setReadable(false, false) && !busy.canRead())
            val engineWhileBusy = ObjectMaskEngine(FakeCalls(), store)
            assertThrows(IOException::class.java) { engineWhileBusy.modelDirectory() }
            assertFalse("a good file is not called damaged", engineWhileBusy.damagedOnVerify)
            assertTrue(busy.setReadable(true, false))
            assertEquals(installed, engineWhileBusy.modelDirectory())

            // 保持长度不变，只篡改字节内容：installedDirectory() 看大小不会发现，verifiedDirectory() 必须拦住。
            val weights = File(installed!!, "encoder.onnx")
            weights.writeBytes("X".repeat(weights.length().toInt()).toByteArray())
            assertNotNull("size-only check still sees the file", store.installedDirectory())

            val engine = ObjectMaskEngine(FakeCalls(), store)
            val error = assertThrows(ObjectMaskException::class.java) { engine.modelDirectory() }
            assertEquals(ObjectMaskFailure.MODEL_MISSING, error.failure)
            assertTrue("damaged flag tells UI to show the damaged-file message", engine.damagedOnVerify)
            assertNull("damaged package must be removed", store.installedDirectory())
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun outcomeCodesMapToFailuresAndEmptySelection() {
        val calls = FakeCalls()
        val engine = ObjectMaskEngine(calls, store = null)
        val request = ObjectMaskRequest()
        engine.open(TestBitmaps.stub(), File("/model"), request)

        calls.selectResult = ObjectMaskNativeResult(0L, 1, 0, 0, 0, null, null, null, null, null)
        assertNull(engine.select(ObjectPrompt(box = ObjectBox(0.1, 0.1, 0.5, 0.5)), request))

        val cases = mapOf(
            2 to ObjectMaskFailure.UNSUPPORTED,
            3 to ObjectMaskFailure.MODEL_MISSING,
            4 to ObjectMaskFailure.OUT_OF_MEMORY,
            5 to ObjectMaskFailure.CANCELLED,
            6 to ObjectMaskFailure.MASK_TOO_LARGE,
            7 to ObjectMaskFailure.FAILED,
        )
        for ((code, expected) in cases) {
            calls.selectResult = ObjectMaskNativeResult(0L, code, 0, 0, 0, null, null, null, null, "err")
            val ex = assertThrows(ObjectMaskException::class.java) {
                engine.select(ObjectPrompt(box = ObjectBox(0.1, 0.1, 0.5, 0.5)), request)
            }
            assertEquals(expected, ex.failure)
        }
    }
}
