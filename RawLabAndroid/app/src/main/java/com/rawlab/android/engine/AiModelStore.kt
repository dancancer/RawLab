package com.rawlab.android.engine

import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import okhttp3.OkHttpClient
import okhttp3.Request
import org.json.JSONObject
import java.io.EOFException
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.InputStream
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.TimeUnit
import java.util.zip.GZIPInputStream

/** [SERVER] 是连上了服务器但拿不到文件，检查网络没有用；[NETWORK] 才是连不上或中途断开。 */
enum class AiModelFailure { INVALID_CATALOG, DISK_SPACE, NETWORK, SERVER, DAMAGED, FILE_SYSTEM }

/** [requiredBytes] 只在 [AiModelFailure.DISK_SPACE] 时有值；[message] 是写日志用的英文细节。 */
class AiModelException(
    val failure: AiModelFailure,
    message: String,
    val requiredBytes: Long = 0,
    cause: Throwable? = null,
) : IOException(message, cause)

/**
 * 一个按需下载的 AI 模型包。下载地址和校验值固定在随应用打包的 catalog.json 里，
 * 装好的包在 `<root>/<清单 SHA-256>/`，与桌面端相同。每个包用自己的 [root]。
 */
class AiModelStore internal constructor(
    private val root: File,
    private val catalogJson: String,
    private val platform: String,
    private val allowLoopbackHttp: Boolean = false,  // 只给测试里的本机服务器用
) {
    private data class Entry(val directory: Boolean, val bytes: Long)

    private val descriptorJson by lazy {
        wrapping(AiModelFailure.INVALID_CATALOG) {
            DomainNative.nativeAiModelDescriptorJson(catalogJson, platform, allowLoopbackHttp)
        }
    }
    private val descriptor by lazy { JSONObject(descriptorJson) }
    // 同一个目录可能有几个 store（每次 SubjectMaskEngine.create 都新建），锁按目录共用，
    // 否则后开始的下载会把前一个的临时文件当成残留删掉。
    private val installing = folderLocks.computeIfAbsent(root.absoluteFile.normalize()) { Mutex() }

    val downloadBytes: Long get() = descriptor.getLong("archiveBytes")

    /** 装好的目录，没有时返回 null。只核对文件和大小，摘要在安装时已经核对过。会读磁盘，不要放在界面线程。 */
    fun installedDirectory(): File? = verifiedDirectory(verifyHashes = false)

    /** 模型和没下完的临时文件一共占用的空间，没有时为 0。会读磁盘，不要放在界面线程。 */
    fun usedBytes(): Long = root.walkTopDown().filter(File::isFile).sumOf(File::length)

    private fun verifiedDirectory(verifyHashes: Boolean): File? = try {
        packageDirectory().also { DomainNative.nativeAiModelVerifyPackage(it.path, descriptorJson, verifyHashes) }
    } catch (_: IOException) {
        null
    }

    /** 下载、核对并安装；已经完好地装着时直接返回。取消或失败时不留下半成品，原来装好的包不受影响。 */
    suspend fun download(onProgress: (completedBytes: Long) -> Unit = {}) = installing.withLock {
        withContext(Dispatchers.IO) {
            // 排队时别处可能已经装好。再装一次要换掉目录，会打断正在读它的识别。
            if (verifiedDirectory(verifyHashes = true) != null) {
                try {
                    discardLeftovers()
                } catch (_: IOException) {
                    // 清不掉也不影响使用。
                }
                return@withContext
            }
            wrapping(AiModelFailure.FILE_SYSTEM) { prepareRoot() }
            val archive = temporary(".download-")
            val staging = temporary(".staging-")
            try {
                fetch(archive, onProgress)
                wrapping(AiModelFailure.DAMAGED) {
                    DomainNative.nativeAiModelVerifyArchive(archive.path, descriptorJson)
                }
                extract(archive, staging)
                wrapping(AiModelFailure.DAMAGED) {
                    DomainNative.nativeAiModelVerifyPackage(staging.path, descriptorJson, true)
                }
                ensureActive()
                publish(staging)
            } finally {
                archive.delete()
                staging.deleteRecursively()
            }
        }
    }

    /** 清掉上次升级没来得及删的旧包。与 [download] 不同，绝不联网：包已损坏时也不会悄悄重新下载。 */
    suspend fun finishUpgrade() = installing.withLock {
        withContext(Dispatchers.IO) { if (installedDirectory() != null) discardLeftovers() }
    }

    suspend fun remove() = installing.withLock {
        withContext(Dispatchers.IO) {
            // 下载途中进程被杀会留下几十 MB 的临时文件，用户删除模型时也要一起清掉。
            wrapping(AiModelFailure.FILE_SYSTEM) { DomainNative.nativeAiModelCleanupStaleTemp(root.path) }
            packageDirectories().forEach(::discard)
        }
    }

    private fun packageDirectory() = File(root, descriptor.getString("manifestSha256"))

    private fun packageDirectories(): List<File> =
        root.listFiles { file -> file.name.matches(Regex("[0-9a-f]{64}")) }.orEmpty().toList()

    private fun temporary(prefix: String) = File(root, prefix + UUID.randomUUID())

    private fun prepareRoot() {
        if (!root.isDirectory && !root.mkdirs()) throw IOException("Unable to create $root")
        // 上次异常退出留下的临时文件先清掉，再计算剩余空间。
        DomainNative.nativeAiModelCleanupStaleTemp(root.path)
        val missing = DomainNative.nativeAiModelMissingDiskSpace(root.path, descriptorJson, DISK_SPACE_MARGIN_BYTES)
        if (missing > 0) throw AiModelException(AiModelFailure.DISK_SPACE, "Not enough disk space", missing)
    }

    private suspend fun fetch(archive: File, onProgress: (Long) -> Unit) {
        // 不在 http 和 https 之间跳转；GitHub 会跳到另一个 https 地址。
        val client = OkHttpClient.Builder().followSslRedirects(false)
            .connectTimeout(30, TimeUnit.SECONDS).readTimeout(60, TimeUnit.SECONDS).build()
        val request = Request.Builder().url(descriptor.getString("url")).header("Accept-Encoding", "identity").build()
        val call = client.newCall(request)
        blockingWithCancel(call::cancel) {
            // 文件先建好再联网，建不了或写不完都是磁盘的问题，不能说成网络问题。
            wrapping(AiModelFailure.FILE_SYSTEM) {
                FileOutputStream(archive).use { output ->
                    wrapping(AiModelFailure.NETWORK) {
                        call.execute().use { response ->
                            if (response.code != 200) throw AiModelException(AiModelFailure.SERVER, "HTTP ${response.code}")
                            val body = response.body ?: throw IOException("Empty response")
                            copyLimited(body.byteStream(), output, onProgress)
                        }
                    }
                }
            }
        }
    }

    private fun copyLimited(input: InputStream, output: FileOutputStream, onProgress: (Long) -> Unit) {
        val buffer = ByteArray(256 * 1024)
        var completed = 0L
        while (true) {
            val count = input.read(buffer)
            if (count < 0) break
            completed += count
            if (completed > downloadBytes) throw AiModelException(AiModelFailure.DAMAGED, "The archive is too long")
            wrapping(AiModelFailure.FILE_SYSTEM) { output.write(buffer, 0, count) }
            onProgress(completed)
        }
    }

    // 压缩包的摘要已经核对过，这里只防止目录表和压缩包内容不一致：没有登记的名字一律拒绝，
    // 登记的名字由核心确认过是安全的相对路径。漏掉的文件由随后的逐个核对发现。
    private suspend fun extract(archive: File, destination: File) {
        val expected = descriptor.getJSONArray("entries").let { entries ->
            (0 until entries.length()).map(entries::getJSONObject).associate {
                it.getString("path") to Entry(it.getString("kind") == "directory", it.optLong("bytes"))
            }
        }
        val context = currentCoroutineContext()
        wrapping(AiModelFailure.FILE_SYSTEM) {
            if (!destination.mkdir()) throw IOException("Unable to create $destination")
            GZIPInputStream(archive.inputStream(), 64 * 1024).use { input ->
                val header = ByteArray(TAR_BLOCK)
                val buffer = ByteArray(256 * 1024)
                while (true) {
                    input.readFully(header, TAR_BLOCK)
                    if (header.all { it == 0.toByte() }) break
                    val directory = header[156] == '5'.code.toByte()
                    val name = tarText(header, 345, 155).let { if (it.isEmpty()) "" else "$it/" } + tarText(header, 0, 100)
                    val path = if (directory) name.removeSuffix("/") else name
                    val bytes = tarText(header, 124, 12).trim().toLongOrNull(8)
                    val entry = expected[path]
                    if (entry == null || entry != Entry(directory, bytes ?: -1))
                        throw AiModelException(AiModelFailure.DAMAGED, "Unexpected archive member: $path")
                    val target = File(destination, path)
                    if (directory) {
                        if (!target.mkdir()) throw IOException("Unable to create $target")
                        continue
                    }
                    if (!target.createNewFile()) throw AiModelException(AiModelFailure.DAMAGED, "Duplicate archive member: $path")
                    FileOutputStream(target).use { output ->
                        var remaining = entry.bytes
                        while (remaining > 0) {
                            context.ensureActive()
                            val count = minOf(remaining, buffer.size.toLong()).toInt()
                            input.readFully(buffer, count)
                            output.write(buffer, 0, count)
                            remaining -= count
                        }
                    }
                    input.readFully(header, ((TAR_BLOCK - entry.bytes % TAR_BLOCK) % TAR_BLOCK).toInt())
                }
            }
        }
    }

    private fun publish(staging: File) {
        val destination = packageDirectory()
        if (destination.exists()) discard(destination)
        if (!staging.renameTo(destination)) throw AiModelException(AiModelFailure.FILE_SYSTEM, "Unable to publish $destination")
        // 新包生效后才删。
        discardOtherVersions()
    }

    // 上次刚装好就被杀的话，旧包和临时文件还占着空间。
    private fun discardLeftovers() {
        DomainNative.nativeAiModelCleanupStaleTemp(root.path)
        discardOtherVersions()
    }

    private fun discardOtherVersions() = packageDirectories().filter { it != packageDirectory() }.forEach(::discard)

    // 先改名再删：删到一半失败时，剩下的目录不会被当成可用模型。
    private fun discard(directory: File) {
        val removing = temporary(".removing-")
        if (!directory.renameTo(removing) || !removing.deleteRecursively())
            throw AiModelException(AiModelFailure.FILE_SYSTEM, "Unable to remove $directory")
    }

    private companion object {
        const val DISK_SPACE_MARGIN_BYTES = 64L * 1024 * 1024
        const val TAR_BLOCK = 512
        val folderLocks = ConcurrentHashMap<File, Mutex>()

        fun tarText(header: ByteArray, offset: Int, length: Int): String {
            val end = (offset until offset + length).firstOrNull { header[it] == 0.toByte() } ?: (offset + length)
            return String(header, offset, end - offset, Charsets.UTF_8)
        }

        fun InputStream.readFully(buffer: ByteArray, count: Int) {
            var done = 0
            while (done < count) {
                val read = read(buffer, done, count - done)
                if (read < 0) throw EOFException("The archive is truncated")
                done += read
            }
        }

        inline fun <T> wrapping(failure: AiModelFailure, block: () -> T): T = try {
            block()
        } catch (error: AiModelException) {
            throw error
        } catch (error: IOException) {
            throw AiModelException(failure, error.message ?: failure.name, cause = error)
        }
    }
}

/**
 * 在 IO 线程上执行阻塞的 [block]。协程被取消时立即调用 [cancel] 让它尽快返回；
 * [block] 真正返回后才抛出取消，所以它用到的资源不会提前释放。
 */
internal suspend fun <T> blockingWithCancel(cancel: () -> Unit, block: () -> T): T = coroutineScope {
    val watcher = launch(Dispatchers.Default, CoroutineStart.UNDISPATCHED) {
        try { awaitCancellation() } finally { cancel() }
    }
    try {
        withContext(Dispatchers.IO) {
            try {
                block()
            } catch (error: Exception) {
                ensureActive()
                throw error
            }
        }
    } finally {
        watcher.cancel()
    }
}
