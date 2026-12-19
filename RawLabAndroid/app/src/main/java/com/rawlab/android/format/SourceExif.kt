package com.rawlab.android.format

import android.util.Log
import androidx.exifinterface.media.ExifInterface
import com.rawlab.android.diagnostics.DiagnosticRegistry
import com.rawlab.android.engine.NativeProcessor
import kotlinx.coroutines.CancellationException
import java.io.File
import java.io.FileInputStream
import java.util.concurrent.Semaphore

/**
 * 读用户源文件（可能是一两百 MB 的 RAW）EXIF 的唯一入口：导出元数据、照片信息、相机导入日期、批量缩略图都走这里。
 *
 * androidx ExifInterface 读 TIFF 类 RAW 时，用 mark(Integer.MAX_VALUE) 的 BufferedInputStream 模拟 seek：
 * 读到的最远位置之前的字节全部留在 Java 堆里，缓冲区从 5000 字节起按两倍扩容。IFD 在文件末尾的 IQ4 IIQ、
 * 第二帧 SubIFD 在 46 MB 处的 K-1 像素位移 PEF 因此一次申请 330 / 160 MB（#923）。超过 [READ_LIMIT] 的文件只交给它
 * 前 [READ_LIMIT] 字节，读到上限处得到 EOF，ExifInterface 吞掉这个 IOException 并保留已经解析的标签。多数 RAW 的
 * IFD0、Exif、GPS 都在开头，结果与整读一致；存放在上限之后、或排在越界指针之后的标签会丢失，上面两种
 * 文件就只剩少数 IFD0 标签（也读不到内嵌缩略图），这时记一条诊断。
 */
internal object SourceExif {
    /**
     * 解析 [file] 的 EXIF 并在文件仍打开时执行 [block]：ExifInterface 的缩略图字节是之后按文件描述符读的，
     * 要取缩略图就得在 [block] 里取。解析失败照常抛出（包括 OutOfMemoryError），由调用方按各自语义兜底。
     * 超过上限的文件逐个排队读，[block] 里不能再读另一个超过上限的文件。
     */
    fun <T> read(file: File, purpose: String, block: (ExifInterface) -> T): T =
        parse(file, purpose) { exif, _ -> block(exif) }

    /** 只读标签。返回的 [SourceTags] 不能取缩略图，要缩略图用 [read]。 */
    fun readTags(file: File, purpose: String): SourceTags =
        readTags(file, purpose, ::readNativeCaptureTags)

    internal fun readTags(
        file: File,
        purpose: String,
        nativeFallback: (File) -> Map<String, String>?,
    ): SourceTags {
        val (exif, truncated) = parse(file, purpose) { parsed, wasTruncated -> parsed to wasTruncated }
        val nativeTags = if (truncated) {
            try {
                nativeFallback(file).orEmpty()
            } catch (error: Throwable) {
                if (error is CancellationException) throw error
                Log.w(TAG, "Native capture metadata fallback failed for $purpose: ${error.javaClass.simpleName}")
                emptyMap()
            }
        } else {
            emptyMap()
        }
        val lensSerialNumber = exif.getAttribute(ExifInterface.TAG_LENS_SERIAL_NUMBER)
            ?: nativeTags[ExifInterface.TAG_LENS_SERIAL_NUMBER]
            ?: ExifLensSerial.read(file)
        return SourceTags(exif, truncated, lensSerialNumber, nativeTags)
    }

    private fun readNativeCaptureTags(file: File): Map<String, String>? =
        NativeProcessor.extractCaptureMetadata(file)

    /** 与 [readTags] 相同，但读取失败（包括 OutOfMemoryError）都当作“没有元数据”；排队等待被取消时照常抛出。 */
    fun readTagsOrNull(file: File, purpose: String): SourceTags? =
        try {
            readTags(file, purpose)
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (error: Throwable) {
            Log.w(TAG, "No source metadata for $purpose: ${error.javaClass.simpleName}")
            null
        }

    private fun <T> parse(file: File, purpose: String, block: (ExifInterface, Boolean) -> T): T {
        val length = file.length()
        if (length <= READ_LIMIT) return block(ExifInterface(file), false)
        // 每次截断读取都有几十 MB 的堆峰值。批量列表在 IO 线程上并发读缩略图，几行同时读大文件时峰值会叠加，
        // OOM 可能落到别的线程（包括 UI 线程）上；排队逐个读，用时间换内存。小文件不排队。
        // 可中断等待：协程取消或线程中断时立即放弃排队，不再执行本次大文件读取，也不持有或泄漏许可。
        try {
            oversizedReads.acquire()
        } catch (interrupted: InterruptedException) {
            Thread.currentThread().interrupt()
            throw CancellationException("Source metadata read cancelled while queued for $purpose", interrupted)
        }
        try {
            return BoundedFileInputStream(file, READ_LIMIT).use { stream ->
                val exif = ExifInterface(stream)
                if (stream.reachedLimit) reportTruncated(purpose, length)
                block(exif, stream.reachedLimit)
            }
        } finally {
            oversizedReads.release()
        }
    }

    // 固定值，不按堆大小算：标签能不能读全取决于文件布局，不该因机型而变。29 个样本里有 24 个超过 16 MiB，
    // 用 16 MiB 和 32 MiB 读到的标签完全相同，读不全的只有上面两种文件。缓冲区按两倍扩容到约 20 MB，
    // 连同等待 GC 的旧数组，平板（256 MiB 堆）上一次截断读取的堆峰值实测约 41 MiB（32 MiB 上限时约 80 MiB）。
    private const val READ_LIMIT = 16L shl 20
    private val oversizedReads = Semaphore(1)

    private fun reportTruncated(purpose: String, length: Long) {
        val message = "Source metadata read stopped at the ${READ_LIMIT shr 20} MiB limit of a ${length shr 20} MiB file; " +
            "tags stored after it are not read"
        Log.w(TAG, "$purpose: $message")
        DiagnosticRegistry.peek()?.recordBreadcrumb(
            level = "warn",
            category = "metadata",
            stage = "sourceMetadataTruncated",
            message = message,
            context = mapOf("purpose" to purpose),
        )
    }

    private const val TAG = "SourceExif"
}

/**
 * 解析完、文件已经关闭后留下的源文件标签。只提供读标签的方法，故意不提供缩略图：超过上限的文件经流读取，
 * 返回时流已关闭，ExifInterface 再取缩略图会得到 null（getThumbnail）或抛 NullPointerException
 * （getThumbnailBitmap）。要缩略图用 [SourceExif.read]，在回调里取。
 */
internal class SourceTags(
    private val exif: ExifInterface,
    val truncated: Boolean,
    private val lensSerialNumber: String? = null,
    private val nativeTags: Map<String, String> = emptyMap(),
) {
    // truncated：ExifInterface 读到上限就停了。上限之后的拍摄/GPS 标签由原生核心按随机寻址补齐，
    // 但 ExifInterface 跳过了解析收尾（按尺寸挑出主图、改正尺寸），图像尺寸和方向仍不能当作原图的值。
    fun getAttribute(tag: String): String? {
        if (tag == ExifInterface.TAG_LIGHT_SOURCE) {
            nativeTags[tag]?.let { return it }
        }
        exif.getAttribute(tag)?.let { return it }
        nativeTags[tag]?.let { return it }
        return if (tag == ExifInterface.TAG_LENS_SERIAL_NUMBER) lensSerialNumber else null
    }

    fun getAttributeInt(tag: String, defaultValue: Int): Int {
        if (tag == ExifInterface.TAG_LIGHT_SOURCE) {
            nativeTags[tag]?.toIntOrNull()?.let { return it }
        }
        if (exif.getAttribute(tag) != null) return exif.getAttributeInt(tag, defaultValue)
        return nativeTags[tag]?.toIntOrNull() ?: defaultValue
    }

    fun getAttributeDouble(tag: String, defaultValue: Double): Double {
        if (tag == ExifInterface.TAG_LIGHT_SOURCE) {
            nativeTags[tag]?.let { parseExifDouble(it)?.let { value -> return value } }
        }
        if (exif.getAttribute(tag) != null) return exif.getAttributeDouble(tag, defaultValue)
        return nativeTags[tag]?.let(::parseExifDouble) ?: defaultValue
    }

    val rotationDegrees: Int get() = exif.rotationDegrees
    val isFlipped: Boolean get() = exif.isFlipped

    companion object {
        internal fun parseExifDouble(raw: String): Double? {
            val text = raw.trim()
            if (text.isEmpty()) return null
            val slash = text.indexOf('/')
            if (slash > 0 && slash < text.length - 1) {
                val num = text.substring(0, slash).trim().toDoubleOrNull() ?: return null
                val den = text.substring(slash + 1).trim().toDoubleOrNull() ?: return null
                if (!num.isFinite() || !den.isFinite() || den == 0.0) return null
                val value = num / den
                return if (value.isFinite()) value else null
            }
            return text.toDoubleOrNull()?.takeIf(Double::isFinite)
        }
    }
}

// 只暴露文件前 limit 字节，之后返回 EOF。继承 FileInputStream，ExifInterface 才会像直接读文件那样
// 只记缩略图位置、不把它读进内存。Android 的 FileInputStream.read() / read(ByteArray) 内部会再调
// read(ByteArray, Int, Int)，所以这两个方法不调 super，计数只在三参数版本里做一次。
internal class BoundedFileInputStream(file: File, private val limit: Long) : FileInputStream(file) {
    private var position = 0L

    // BufferedInputStream 按缓冲区容量预读，请求越过上限不代表真的需要那些字节；
    // 只有在上限处还要读、因而拿到截断造成的 EOF 时才算读不全。
    var reachedLimit = false
        private set

    override fun read(): Int {
        val one = ByteArray(1)
        return if (read(one, 0, 1) == 1) one[0].toInt() and 0xff else -1
    }

    override fun read(b: ByteArray): Int = read(b, 0, b.size)

    override fun read(b: ByteArray, off: Int, len: Int): Int {
        if (len == 0) return 0
        val remaining = limit - position
        if (remaining <= 0) {
            reachedLimit = true
            return -1
        }
        val count = super.read(b, off, minOf(len.toLong(), remaining).toInt())
        if (count > 0) position += count
        return count
    }

    override fun skip(n: Long): Long {
        if (n <= 0) return 0
        if (position >= limit) {
            reachedLimit = true
            return 0
        }
        val skipped = super.skip(minOf(n, limit - position))
        position += skipped
        return skipped
    }

    override fun available(): Int = minOf(super.available().toLong(), (limit - position).coerceAtLeast(0)).toInt()
}
