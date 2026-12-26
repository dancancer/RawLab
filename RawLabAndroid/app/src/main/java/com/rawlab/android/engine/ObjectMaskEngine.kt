package com.rawlab.android.engine

import android.content.Context
import android.graphics.Bitmap
import android.util.Log
import com.rawlab.android.editor.objectmask.ObjectMaskException
import com.rawlab.android.editor.objectmask.ObjectMaskFailure
import com.rawlab.android.editor.objectmask.ObjectPrompt
import com.rawlab.android.editor.objectmask.ObjectSelection
import com.rawlab.android.settings.RasterMask
import com.rawlab.android.settings.RasterMaskRect
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withContext
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer

private const val OBJECT_TAG = "RawLabObjectMask"

/** 单次请求的取消令牌；直接缓冲区同时传给 JNI 核心，取消回调用于中断出图协程。 */
internal class ObjectMaskRequest {
    val cancelFlag: ByteBuffer = ByteBuffer.allocateDirect(1)
    @Volatile var isCancelled: Boolean = false
        private set
    private val lock = Any()
    private val onCancel = mutableListOf<() -> Unit>()

    fun attachCancel(action: () -> Unit) {
        val runNow = synchronized(lock) {
            if (isCancelled) true else {
                onCancel += action
                false
            }
        }
        if (runNow) action()
    }

    fun cancel() {
        val actions = synchronized(lock) {
            if (isCancelled) return
            isCancelled = true
            cancelFlag.put(0, 1)
            onCancel.toList().also { onCancel.clear() }
        }
        actions.forEach { it() }
    }

    fun checkCancelled() {
        if (isCancelled) throw ObjectMaskException(ObjectMaskFailure.CANCELLED)
    }
}

/** 识别本身。所有调用都来自 [com.rawlab.android.editor.objectmask.ObjectMaskRunner] 的同一个串行后台线程，一次一个；失败时抛 [ObjectMaskException]。 */
internal interface ObjectMaskCore {
    /** 装在哪里。没有装好或文件坏了时抛 [ObjectMaskFailure.MODEL_MISSING]。 */
    fun modelDirectory(): File
    /** 看一遍照片。前一个会话在这里关掉。 */
    fun open(bitmap: Bitmap, modelDirectory: File, request: ObjectMaskRequest)
    fun select(prompt: ObjectPrompt, request: ObjectMaskRequest): ObjectSelection?
    fun refine(prompt: ObjectPrompt, freePixels: Long, freeChars: Long, request: ObjectMaskRequest): ObjectSelection?
    fun idle()
    fun close()
}

/**
 * 「选择物体」原生引擎与模型包管理。所有会话操作都应由调用方放在同一条串行后台线程上执行。
 * 精修边缘时可选借用「选择主体」已下载的 BiRefNet 目录；一档都没装时核心自动用 SAM 裁切精修，不强制依赖主体模型。
 */
internal open class ObjectMaskEngine internal constructor(
    private val native: ObjectMaskCalls,
    val store: AiModelStore?,
    private val fineDirectories: () -> Array<String?> = { arrayOfNulls(SubjectLevel.entries.size) },
    private val fineLevel: () -> SubjectLevel = { SubjectLevel.BALANCED },
    private val verifyOverride: ((String, String) -> Unit)? = null,
) : ObjectMaskCore {

    private var sessionHandle: Long = 0L
    // 每次应用启动后第一次装载前核对完整 SHA-256 摘要，防止坏权重导致推理报错或闪退。
    @Volatile private var verifiedThisLaunch = false
    @Volatile var damagedOnVerify = false
        private set

    /** 第一次调用会加载推理运行库，不要放在界面线程。 */
    open suspend fun isSupported(): Boolean = withContext(Dispatchers.IO) { store != null && native.available() }

    val downloadBytes: Long get() = store?.downloadBytes ?: 0L

    /** 模型和未完成下载一共占用的空间，没有时为 0。 */
    suspend fun modelBytes(): Long = withContext(Dispatchers.IO) { store?.usedBytes() ?: 0L }

    /** 删除物体模型包与断点续传临时文件。调用前必须先关闭会话并等待后台线程空闲。 */
    suspend fun removeModel() {
        verifiedThisLaunch = false
        damagedOnVerify = false
        store?.remove()
    }

    /** 清理上次升级残留，不联网。 */
    suspend fun finishUpgrade() {
        try {
            store?.finishUpgrade()
        } catch (error: IOException) {
            Log.w(OBJECT_TAG, "Unable to remove an old object model", error)
        }
    }

    fun clearDamagedFlag() {
        damagedOnVerify = false
    }

    override fun modelDirectory(): File {
        val modelStore = store ?: throw ObjectMaskException(ObjectMaskFailure.UNSUPPORTED)
        if (!verifiedThisLaunch) {
            val present = modelStore.installedDirectory()
            if (present == null) {
                damagedOnVerify = false
                throw ObjectMaskException(ObjectMaskFailure.MODEL_MISSING)
            }
            val verified = try {
                val customVerify = verifyOverride
                if (customVerify != null) modelStore.verifiedDirectory(customVerify) else modelStore.verifiedDirectory()
            } catch (error: DomainNativeException) {
                if (error.status == DomainNative.STATUS_OUT_OF_MEMORY) {
                    throw ObjectMaskException(ObjectMaskFailure.OUT_OF_MEMORY, error.message)
                }
                throw error
            }
            if (verified == null) {
                Log.w(OBJECT_TAG, "Object model failed SHA-256 verification; removing damaged files")
                runCatching { runBlocking { modelStore.remove() } }
                damagedOnVerify = true
                throw ObjectMaskException(ObjectMaskFailure.MODEL_MISSING, "Damaged model removed")
            }
            verifiedThisLaunch = true
            damagedOnVerify = false
            return verified
        }
        val directory = modelStore.installedDirectory()
        if (directory == null) {
            // 文件在运行期间被外部删掉，下一次重装后重新核对一次。
            verifiedThisLaunch = false
            damagedOnVerify = false
            throw ObjectMaskException(ObjectMaskFailure.MODEL_MISSING)
        }
        return directory
    }

    override fun open(bitmap: Bitmap, modelDirectory: File, request: ObjectMaskRequest) {
        close()
        request.checkCancelled()
        val result = native.open(bitmap, bitmap.width, bitmap.height, modelDirectory.path, request.cancelFlag)
        result.message?.let { Log.w(OBJECT_TAG, "open: $it") }
        if (result.outcome != 0) {
            if (result.sessionHandle != 0L) native.close(result.sessionHandle)
            throw ObjectMaskException(failureForOutcome(result.outcome), result.message)
        }
        if (result.sessionHandle == 0L) throw ObjectMaskException(ObjectMaskFailure.FAILED, "Missing session handle")
        sessionHandle = result.sessionHandle
    }

    override fun select(prompt: ObjectPrompt, request: ObjectMaskRequest): ObjectSelection? {
        request.checkCancelled()
        val handle = sessionHandle
        if (handle == 0L) throw ObjectMaskException(ObjectMaskFailure.FAILED, "Object session is not open")
        val (box, coords, adds) = encodePrompt(prompt)
        val result = native.select(handle, box, coords, adds, request.cancelFlag)
        return decodeSelection("select", result)
    }

    override fun refine(prompt: ObjectPrompt, freePixels: Long, freeChars: Long, request: ObjectMaskRequest): ObjectSelection? {
        request.checkCancelled()
        val handle = sessionHandle
        if (handle == 0L) throw ObjectMaskException(ObjectMaskFailure.FAILED, "Object session is not open")
        val (box, coords, adds) = encodePrompt(prompt)
        val result = native.refine(
            handle, box, coords, adds, fineDirectories(), fineLevel().ordinal, freePixels, freeChars, request.cancelFlag,
        )
        return decodeSelection("refine", result)
    }

    override fun idle() {
        if (sessionHandle != 0L) native.idle(sessionHandle)
    }

    override fun close() {
        val handle = sessionHandle
        if (handle != 0L) {
            sessionHandle = 0L
            native.close(handle)
        }
    }

    private fun decodeSelection(stage: String, result: ObjectMaskNativeResult): ObjectSelection? {
        result.message?.let { Log.w(OBJECT_TAG, "$stage: $it") }
        return when (result.outcome) {
            0 -> {
                val data = result.data ?: throw ObjectMaskException(ObjectMaskFailure.FAILED, "Missing raster data")
                val pixels = result.pixels ?: throw ObjectMaskException(ObjectMaskFailure.FAILED, "Missing coverage pixels")
                val rect = result.rect?.takeIf { it.size == 4 }?.let {
                    RasterMaskRect(it[0].toDouble(), it[1].toDouble(), it[2].toDouble(), it[3].toDouble())
                } ?: RasterMaskRect.WHOLE
                // C8：只有 EDGE_COARSE(0) 算未精修；EDGE_SAM(1) 和 EDGE_FINE(2) 都算已精修，不提示未修细。
                ObjectSelection(
                    raster = RasterMask(result.width, result.height, data, result.source, rect = rect),
                    coverage = pixels,
                    hasFineEdge = result.edge != 0,
                )
            }
            1 -> null
            else -> throw ObjectMaskException(failureForOutcome(result.outcome), result.message)
        }
    }

    private fun encodePrompt(prompt: ObjectPrompt): Triple<FloatArray?, FloatArray?, IntArray?> {
        val box = prompt.box?.let { floatArrayOf(it.x0.toFloat(), it.y0.toFloat(), it.x1.toFloat(), it.y1.toFloat()) }
        val points = prompt.points.take(ObjectPrompt.MAX_POINTS)
        if (points.isEmpty()) return Triple(box, null, null)
        val coords = FloatArray(points.size * 2)
        val adds = IntArray(points.size)
        for (index in points.indices) {
            coords[index * 2] = points[index].x.toFloat()
            coords[index * 2 + 1] = points[index].y.toFloat()
            adds[index] = if (points[index].add) 1 else 0
        }
        return Triple(box, coords, adds)
    }

    private fun failureForOutcome(outcome: Int): ObjectMaskFailure = when (outcome) {
        2 -> ObjectMaskFailure.UNSUPPORTED
        3 -> ObjectMaskFailure.MODEL_MISSING
        4 -> ObjectMaskFailure.OUT_OF_MEMORY
        5 -> ObjectMaskFailure.CANCELLED
        6 -> ObjectMaskFailure.MASK_TOO_LARGE
        else -> ObjectMaskFailure.FAILED
    }

    companion object {
        const val MAX_LONG_EDGE = SubjectMaskEngine.MAX_LONG_EDGE

        fun create(
            context: Context,
            fineDirectories: () -> Array<String?> = { arrayOfNulls(SubjectLevel.entries.size) },
            fineLevel: () -> SubjectLevel = { SubjectLevel.BALANCED },
        ): ObjectMaskEngine {
            val key = ObjectMaskNative.catalogKey()
            val store = key?.let { catalogKey ->
                val catalog = context.assets.open("ai-models.json").bufferedReader().use { it.readText() }
                val root = File(context.noBackupFilesDir, "AiModels")
                AiModelStore(File(root, catalogKey), catalog, catalogKey)
            }
            return ObjectMaskEngine(ObjectMaskNative, store, fineDirectories, fineLevel)
        }
    }
}

/** 由 jni_object_mask.cpp 创建，[outcome] 是 sony2fuji_subject_outcome，[edge] 是 sony2fuji_object_edge。 */
internal class ObjectMaskNativeResult(
    val sessionHandle: Long,
    val outcome: Int,
    val edge: Int,
    val width: Int,
    val height: Int,
    val rect: FloatArray?,
    val data: String?,
    val source: String?,
    val pixels: ByteArray?,
    val message: String?,
)

internal interface ObjectMaskCalls {
    fun available(): Boolean
    fun catalogKey(): String?
    fun open(bitmap: Bitmap, width: Int, height: Int, modelDirectory: String?, cancelled: ByteBuffer): ObjectMaskNativeResult
    fun select(
        handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?, cancelled: ByteBuffer,
    ): ObjectMaskNativeResult
    fun refine(
        handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?,
        fineDirectories: Array<String?>, fineLevel: Int, freePixels: Long, freeChars: Long, cancelled: ByteBuffer,
    ): ObjectMaskNativeResult
    fun idle(handle: Long)
    fun close(handle: Long)
}

internal object ObjectMaskNative : ObjectMaskCalls {
    init {
        System.loadLibrary("rawlab-jni")
    }

    override fun available(): Boolean = nativeAvailable()
    override fun catalogKey(): String? = nativeCatalogKey()
    override fun open(
        bitmap: Bitmap, width: Int, height: Int, modelDirectory: String?, cancelled: ByteBuffer,
    ): ObjectMaskNativeResult = nativeOpen(bitmap, width, height, modelDirectory, cancelled)
    override fun select(
        handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?, cancelled: ByteBuffer,
    ): ObjectMaskNativeResult = nativeSelect(handle, box, pointCoords, pointAdds, cancelled)
    override fun refine(
        handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?,
        fineDirectories: Array<String?>, fineLevel: Int, freePixels: Long, freeChars: Long, cancelled: ByteBuffer,
    ): ObjectMaskNativeResult =
        nativeRefine(handle, box, pointCoords, pointAdds, fineDirectories, fineLevel, freePixels, freeChars, cancelled)
    override fun idle(handle: Long) = nativeIdle(handle)
    override fun close(handle: Long) = nativeClose(handle)

    @JvmStatic private external fun nativeAvailable(): Boolean
    @JvmStatic private external fun nativeCatalogKey(): String?
    @JvmStatic private external fun nativeOpen(
        bitmap: Bitmap, width: Int, height: Int, modelDirectory: String?, cancelled: ByteBuffer,
    ): ObjectMaskNativeResult
    @JvmStatic private external fun nativeSelect(
        handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?, cancelled: ByteBuffer,
    ): ObjectMaskNativeResult
    @JvmStatic private external fun nativeRefine(
        handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?,
        fineDirectories: Array<String?>, fineLevel: Int, freePixels: Long, freeChars: Long, cancelled: ByteBuffer,
    ): ObjectMaskNativeResult
    @JvmStatic private external fun nativeIdle(handle: Long)
    @JvmStatic private external fun nativeClose(handle: Long)
}
