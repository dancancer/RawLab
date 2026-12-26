package com.rawlab.android.engine

import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import okhttp3.ConnectionPool
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.Response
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
    // 这么久一个字节都没来就当作断了。慢但一直有内容的不受影响；重接从断开的地方继续，所以不必等很久。
    private val stallTimeoutMs: Long = 15_000,
    // 断了以后隔多久重接。连着这么多次都没有新内容才放弃，最多大约两分钟。
    private val reconnectPausesMs: List<Long> = listOf(2_000, 5_000, 10_000, 20_000),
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

    /**
     * 完整核对全部文件摘要，对不上时返回 null。每次启动后首次装载前调用，拦住外部损坏导致的推理报错。会读磁盘，不要放在界面线程。
     * 文件一时读不出来或内存不够都不算损坏，把 [DomainNativeException] 抛出去，免得好的模型包被删掉。
     */
    fun verifiedDirectory(): File? = verifiedDirectory { path, descriptor ->
        DomainNative.nativeAiModelVerifyPackage(path, descriptor, true)
    }

    internal fun verifiedDirectory(verify: (String, String) -> Unit): File? = try {
        packageDirectory().also { verify(it.path, descriptorJson) }
    } catch (error: DomainNativeException) {
        if (isConfirmedPackageDamage(error)) null else throw error
    }

    private fun isConfirmedPackageDamage(error: DomainNativeException): Boolean =
        error.status == DomainNative.STATUS_INVALID_ARGUMENT &&
            runCatching { JSONObject(error.message.orEmpty()).optString("reason") }.getOrNull() == "ai_model_error"

    /** 模型和没下完的部分一共占用的空间，没有时为 0。会读磁盘，不要放在界面线程。 */
    fun usedBytes(): Long = root.walkTopDown().filter(File::isFile).sumOf(File::length)

    private fun verifiedDirectory(verifyHashes: Boolean): File? = try {
        packageDirectory().also { DomainNative.nativeAiModelVerifyPackage(it.path, descriptorJson, verifyHashes) }
    } catch (_: IOException) {
        null
    }

    /**
     * 下载、核对并安装；已经完好地装着时直接返回。连接断了会自己重接，每次重接前问一下 [mayReconnect]。
     * 取消或网络不通时留下已经下好的部分，下一次从那里继续。原来装好的包不受影响。
     */
    suspend fun download(
        mayReconnect: () -> Boolean = { true }, onProgress: (completedBytes: Long) -> Unit = {},
    ) = installing.withLock {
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
            val archive = partialArchive()
            wrapping(AiModelFailure.FILE_SYSTEM) { prepareRoot(archive) }
            val staging = temporary(".staging-")
            try {
                fetch(archive, mayReconnect, onProgress)
                wrapping(AiModelFailure.DAMAGED) {
                    DomainNative.nativeAiModelVerifyArchive(archive.path, descriptorJson)
                }
                extract(archive, staging)
                wrapping(AiModelFailure.DAMAGED) {
                    DomainNative.nativeAiModelVerifyPackage(staging.path, descriptorJson, true)
                }
                ensureActive()
                publish(staging)
                archive.delete()
            } catch (error: AiModelException) {
                // 内容不对、磁盘写满的留着没有用。
                if (error.failure != AiModelFailure.NETWORK && error.failure != AiModelFailure.SERVER) archive.delete()
                throw error
            } finally {
                staging.deleteRecursively()
            }
        }
    }

    /** 清掉上次升级没来得及删的旧包，和旧包没下完的部分。与 [download] 不同，绝不联网：包已损坏时也不会悄悄重新下载。 */
    suspend fun finishUpgrade() = installing.withLock {
        withContext(Dispatchers.IO) { if (installedDirectory() != null) discardLeftovers() else discardPartials(partialArchive()) }
    }

    suspend fun remove() = installing.withLock {
        withContext(Dispatchers.IO) {
            // 没下完的部分有几十 MB，用户删除模型时也要一起清掉。
            wrapping(AiModelFailure.FILE_SYSTEM) { DomainNative.nativeAiModelCleanupStaleTemp(root.path) }
            discardPartials()
            packageDirectories().forEach(::discard)
        }
    }

    private fun packageDirectory() = File(root, descriptor.getString("manifestSha256"))

    private fun packageDirectories(): List<File> =
        root.listFiles { file -> file.name.matches(Regex("[0-9a-f]{64}")) }.orEmpty().toList()

    private fun temporary(prefix: String) = File(root, prefix + UUID.randomUUID())

    // 和 Linux、Windows 同名：带校验值，换了模型包不会接错；没有点开头，核心清理残留时不会删掉它。
    private fun partialArchive() = File(root, PARTIAL_PREFIX + descriptor.getString("archiveSha256"))

    private fun prepareRoot(archive: File) {
        if (!root.isDirectory && !root.mkdirs()) throw IOException("Unable to create $root")
        // 上次异常退出留下的临时文件先清掉，再计算剩余空间。
        DomainNative.nativeAiModelCleanupStaleTemp(root.path)
        discardPartials(archive)
        if (archive.length() > downloadBytes) archive.delete()
        // 已经下好的部分不用再占空间。
        val rest = JSONObject(descriptorJson).put("archiveBytes", downloadBytes - archive.length()).toString()
        val missing = DomainNative.nativeAiModelMissingDiskSpace(root.path, rest, DISK_SPACE_MARGIN_BYTES)
        if (missing > 0) throw AiModelException(AiModelFailure.DISK_SPACE, "Not enough disk space", missing)
    }

    private suspend fun fetch(archive: File, mayReconnect: () -> Boolean, onProgress: (Long) -> Unit) {
        // 一开始就连不上的只再试两次，没有网络时很快就能看到原因。
        var pauses = reconnectPausesMs.take(2)
        var fruitless = 0
        // 服务器不肯接着给、又从头发来时，之后收到的都是重复的，不能算有进展，否则可能没完没了地下。
        var restarted = false
        while (true) {
            val done = archive.length()
            onProgress(done)
            if (done == downloadBytes) return
            try {
                return fetchRest(archive, done, { restarted = true }, onProgress)
            } catch (error: AiModelException) {
                if (error.failure != AiModelFailure.NETWORK) throw error
                if (archive.length() > done && !restarted) {
                    pauses = reconnectPausesMs
                    fruitless = 0
                }
                delay(pauses.getOrNull(fruitless++) ?: throw error)
                if (!mayReconnect()) throw error
            }
        }
    }

    private suspend fun fetchRest(archive: File, done: Long, onRestart: () -> Unit, onProgress: (Long) -> Unit) {
        // 不在 http 和 https 之间跳转；GitHub 会跳到另一个 https 地址。
        // 不留空闲连接：换掉的旧连接若还开着，网络恢复后会把已经在路上的内容再收一遍。
        val client = OkHttpClient.Builder().followSslRedirects(false).connectionPool(ConnectionPool(0, 1, TimeUnit.SECONDS))
            .connectTimeout(stallTimeoutMs, TimeUnit.MILLISECONDS).readTimeout(stallTimeoutMs, TimeUnit.MILLISECONDS).build()
        val request = Request.Builder().url(descriptor.getString("url")).header("Accept-Encoding", "identity")
        if (done > 0) request.header("Range", "bytes=$done-")
        val call = client.newCall(request.build())
        blockingWithCancel(call::cancel) {
            // 文件先建好再联网，建不了或写不完都是磁盘的问题，不能说成网络问题。
            wrapping(AiModelFailure.FILE_SYSTEM) {
                FileOutputStream(archive, true).use { output ->
                    wrapping(AiModelFailure.NETWORK) {
                        call.execute().use { response ->
                            val start = startOf(response, done)
                            val body = response.body ?: throw IOException("Empty response")
                            val length = body.contentLength()
                            if (length >= 0 && start + length != downloadBytes)
                                throw AiModelException(AiModelFailure.DAMAGED, "The archive has the wrong size")
                            if (start < done) {
                                onRestart()
                                wrapping(AiModelFailure.FILE_SYSTEM) { output.channel.truncate(start) }
                            }
                            copyLimited(body.byteStream(), output, start, onProgress)
                        }
                    }
                }
            }
        }
    }

    /** 服务器从哪里开始给。不支持从中间给的会从头给；给错地方时，留着的部分接不上，要删掉重来。 */
    private fun startOf(response: Response, wanted: Long): Long = when {
        response.code == 200 -> 0
        wanted == 0L || response.code != 206 && response.code != 416 ->
            throw AiModelException(AiModelFailure.SERVER, "HTTP ${response.code}")
        response.header("Content-Range").orEmpty().startsWith("bytes $wanted-") -> wanted
        else -> throw AiModelException(AiModelFailure.DAMAGED, "The server cannot continue at $wanted")
    }

    private fun copyLimited(input: InputStream, output: FileOutputStream, start: Long, onProgress: (Long) -> Unit) {
        val buffer = ByteArray(256 * 1024)
        var completed = start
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
        discardPartials()
        discardOtherVersions()
    }

    private fun discardPartials(keep: File? = null) {
        for (file in root.listFiles { file -> file.name.startsWith(PARTIAL_PREFIX) && file != keep }.orEmpty())
            if (!file.delete()) throw AiModelException(AiModelFailure.FILE_SYSTEM, "Unable to remove $file")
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
        const val PARTIAL_PREFIX = "partial-"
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
