package com.rawlab.android.engine

import android.content.Context
import android.graphics.Bitmap
import android.util.Log
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** 选择主体的精细程度，顺序与 sony2fuji_subject_level 一致。 */
enum class SubjectLevel { FAST, BALANCED, FINE }

/** 归一化的框，左上原点，`x0 < x1`、`y0 < y1`。 */
data class SubjectBox(val x0: Float, val y0: Float, val x1: Float, val y1: Float)

sealed interface SubjectMaskResult {
    /** [data]、[width]、[height]、[source] 原样写进 Edit JSON v28 的 `raster` 组件；[level] 是实际用到的档位。 */
    data class Found(
        val level: SubjectLevel, val width: Int, val height: Int, val data: String, val source: String,
    ) : SubjectMaskResult

    data object NoSubject : SubjectMaskResult

    /** 没有可用的硬件显卡，或这个安装包不含推理运行库。 */
    data object Unsupported : SubjectMaskResult

    /** 需要先下载 [level]。内存紧张时可能比请求的低。 */
    data class ModelMissing(val level: SubjectLevel) : SubjectMaskResult

    /** 最低档也放不下。 */
    data object OutOfMemory : SubjectMaskResult

    /** 轮廓太碎，存不下。 */
    data object TooComplex : SubjectMaskResult

    /** [message] 是写日志用的英文细节。 */
    data class Failed(val message: String?) : SubjectMaskResult
}

/** 自动选择主体。识别、缩放和内存策略都在 lutools，这里只负责换线程、取消和找模型。 */
class SubjectMaskEngine internal constructor(
    private val native: SubjectMaskCalls,
    private val stores: List<AiModelStore>,
) {
    /** 第一次调用会加载推理运行库。 */
    suspend fun isSupported(): Boolean = withContext(Dispatchers.IO) { native.available() }

    fun model(level: SubjectLevel): AiModelStore = stores[level.ordinal]

    /** 所有档位的模型一共占用的空间，没有时为 0。 */
    suspend fun modelBytes(): Long = withContext(Dispatchers.IO) { stores.sumOf(AiModelStore::usedBytes) }

    /** 删除所有档位的模型。正在下载的那一档要等下载结束；不检查是否正在识别，由调用方避开。 */
    suspend fun removeModels() = stores.forEach { it.remove() }

    /** 补做上次升级没做完的清理，不联网。清不掉只是多占空间，不影响识别。 */
    suspend fun finishUpgrades() = stores.forEach {
        try {
            it.finishUpgrade()
        } catch (error: IOException) {
            Log.w("RawLabSubjectMask", "Unable to remove an old model", error)
        }
    }

    /**
     * [picture] 是蒙版坐标系里的 sRGB 图（镜头校正之后，裁剪旋转透视之前），`ARGB_8888`，长边不超过 [MAX_LONG_EDGE]。
     * [level] 是最多用到的档位，内存不够时自动降档。取消协程会中断识别，返回前不要回收 [picture]。
     */
    suspend fun detect(picture: Bitmap, level: SubjectLevel, box: SubjectBox? = null): SubjectMaskResult {
        val cancelled = ByteBuffer.allocateDirect(1)
        val result = blockingWithCancel({ cancelled.put(0, 1) }) {
            native.detect(
                picture, picture.width, picture.height, level.ordinal,
                box?.run { floatArrayOf(x0, y0, x1, y1) },
                Array(stores.size) { stores[it].installedDirectory()?.path }, cancelled,
            )
        }
        // 降档后成功也会有内容：高一档真有毛病时，要在日志里看得到。
        result.message?.let { Log.w("RawLabSubjectMask", "$level: $it") }
        val used = SubjectLevel.entries[result.level]
        return when (result.outcome) {
            0 -> SubjectMaskResult.Found(used, result.width, result.height, result.data!!, result.source!!)
            1 -> SubjectMaskResult.NoSubject
            2 -> SubjectMaskResult.Unsupported
            3 -> SubjectMaskResult.ModelMissing(used)
            4 -> SubjectMaskResult.OutOfMemory
            6 -> SubjectMaskResult.TooComplex
            else -> SubjectMaskResult.Failed(result.message)
        }
    }

    companion object {
        const val MAX_LONG_EDGE = 2048

        fun create(context: Context): SubjectMaskEngine {
            val catalog = context.assets.open("ai-models.json").bufferedReader().use { it.readText() }
            // 几百 MB 的模型不进系统备份。
            val root = File(context.noBackupFilesDir, "AiModels")
            return SubjectMaskEngine(SubjectMaskNative, SubjectLevel.entries.map { level ->
                val key = SubjectMaskNative.nativeCatalogKey(level.ordinal)
                AiModelStore(File(root, key), catalog, key)
            })
        }
    }
}

/** 由 jni_subject_mask.cpp 创建，[outcome] 是 sony2fuji_subject_outcome。 */
internal class SubjectMaskNativeResult(
    val outcome: Int, val level: Int, val width: Int, val height: Int,
    val data: String?, val source: String?, val message: String?,
)

internal interface SubjectMaskCalls {
    fun available(): Boolean
    fun detect(
        bitmap: Bitmap, width: Int, height: Int, level: Int, box: FloatArray?,
        modelDirectories: Array<String?>, cancelled: ByteBuffer,
    ): SubjectMaskNativeResult
}

internal object SubjectMaskNative : SubjectMaskCalls {
    init {
        System.loadLibrary("rawlab-jni")
    }

    override fun available() = nativeAvailable()
    override fun detect(
        bitmap: Bitmap, width: Int, height: Int, level: Int, box: FloatArray?,
        modelDirectories: Array<String?>, cancelled: ByteBuffer,
    ) = nativeDetect(bitmap, width, height, level, box, modelDirectories, cancelled)

    @JvmStatic private external fun nativeAvailable(): Boolean
    @JvmStatic external fun nativeCatalogKey(level: Int): String
    @JvmStatic private external fun nativeDetect(
        bitmap: Bitmap, width: Int, height: Int, level: Int, box: FloatArray?,
        modelDirectories: Array<String?>, cancelled: ByteBuffer,
    ): SubjectMaskNativeResult
}
