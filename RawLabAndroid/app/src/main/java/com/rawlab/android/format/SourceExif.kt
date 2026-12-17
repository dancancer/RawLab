package com.rawlab.android.format

import android.util.Log
import androidx.exifinterface.media.ExifInterface
import com.rawlab.android.diagnostics.DiagnosticRegistry
import java.io.File
import java.io.FileInputStream

/**
 * 读用户源文件（可能是一两百 MB 的 RAW）EXIF 的唯一入口：导出元数据、照片信息、相机导入日期、批量缩略图都走这里。
 *
 * androidx ExifInterface 读 TIFF 类 RAW 时，用 mark(Integer.MAX_VALUE) 的 BufferedInputStream 模拟 seek：
 * 读到的最远位置之前的字节全部留在 Java 堆里，缓冲区从 5000 字节起按两倍扩容。IFD 在文件末尾的 IQ4 IIQ、
 * 第二帧 SubIFD 在 46 MB 处的 K-1 像素位移 PEF 因此一次申请 330 / 160 MB（#923）。超过上限的文件只交给它
 * 前 limit 字节，读到上限处得到 EOF，ExifInterface 吞掉这个 IOException 并保留已经解析的标签。多数 RAW 的
 * IFD0、Exif、GPS 都在开头，结果与整读一致；存放在上限之后、或排在越界指针之后的标签会丢失，上面两种
 * 文件就只剩少数 IFD0 标签（也读不到内嵌缩略图），这时记一条诊断。
 */
internal object SourceExif {
    /**
     * 解析 [file] 的 EXIF 并在文件仍打开时执行 [block]：ExifInterface 的缩略图字节是之后按文件描述符读的，
     * 要取缩略图就得在 [block] 里取。解析失败照常抛出（包括 OutOfMemoryError），由调用方按各自语义兜底。
     */
    fun <T> read(
        file: File,
        purpose: String,
        maxHeapBytes: Long = Runtime.getRuntime().maxMemory(),
        block: (ExifInterface) -> T,
    ): T {
        val limit = readLimit(maxHeapBytes)
        val length = file.length()
        if (length <= limit) return block(ExifInterface(file))
        return BoundedFileInputStream(file, limit).use { stream ->
            val exif = ExifInterface(stream)
            if (stream.reachedLimit) reportTruncated(purpose, limit, length)
            block(exif)
        }
    }

    fun open(file: File, purpose: String, maxHeapBytes: Long = Runtime.getRuntime().maxMemory()): ExifInterface =
        read(file, purpose, maxHeapBytes) { it }

    /** 与 [open] 相同，但任何失败（包括 OutOfMemoryError）都当作“没有元数据”。 */
    fun openOrNull(file: File, purpose: String, maxHeapBytes: Long = Runtime.getRuntime().maxMemory()): ExifInterface? =
        try {
            open(file, purpose, maxHeapBytes)
        } catch (error: Throwable) {
            Log.w(TAG, "No source metadata for $purpose: ${error.javaClass.simpleName}")
            null
        }

    // 上限取堆上限的 1/8。缓冲区按两倍扩容，同时存活的新旧数组不超过上限的 3 倍（256 MiB 堆、上限 32 MiB 时约 61 MB）；
    // 扩容丢下的旧数组在下次 GC 前仍计入堆占用，平板上读一个超过上限的 RAW 时堆占用峰值实测约 80 MB。
    fun readLimit(maxHeapBytes: Long): Long = maxOf(MIN_READ_LIMIT, maxHeapBytes / 8)

    private fun reportTruncated(purpose: String, limit: Long, length: Long) {
        val message = "Source metadata read stopped at the ${limit shr 20} MiB limit of a ${length shr 20} MiB file; " +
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

    private const val MIN_READ_LIMIT = 16L shl 20
    private const val TAG = "SourceExif"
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
