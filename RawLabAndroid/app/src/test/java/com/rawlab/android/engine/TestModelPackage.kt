package com.rawlab.android.engine

import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.security.MessageDigest
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.zip.GZIPOutputStream
import kotlin.concurrent.thread

/**
 * 对一次请求的回答。发完 [sent] 就断开；[stall] 时改为停住，直到 [TestModelServer.resume]；[keepOpen] 时等客户端来断开。
 * [everyMs] 不为 0 时一小段一小段地发。
 */
internal class TestModelReply(
    val sent: ByteArray, val status: Int = 200, val length: Int? = sent.size, val range: String? = null,
    val stall: Boolean = false, val rest: ByteArray = ByteArray(0), val everyMs: Long = 0, val keepOpen: Boolean = false,
    val chunks: Int = 10,
)

/** 只认一个地址的本机服务器。[reply] 收到的是请求从第几个字节开始，没有要求时为 null；它返回 null 时不回答就断开。 */
internal class TestModelServer(private val reply: (from: Int?) -> TestModelReply?) : AutoCloseable {
    /** 不理会从哪里开始的要求，每次都从头发到 [limit]。 */
    constructor(body: ByteArray, status: Int = 200, limit: Int = body.size, stall: Boolean = false) : this({
        TestModelReply(body.copyOf(limit), status, body.size, stall = stall, rest = body.copyOfRange(limit, body.size))
    })

    private val socket = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
    private val idleLock = Object()
    private var inFlight = 0
    val started = CountDownLatch(1)
    private val resumed = CountDownLatch(1)
    /** [TestModelReply.keepOpen] 的连接被客户端断开了。 */
    val hungUp = CountDownLatch(1)
    val url get() = "http://127.0.0.1:${socket.localPort}/model.tar.gz"
    /** 每次请求从第几个字节开始。 */
    val requests = CopyOnWriteArrayList<Int?>()

    init {
        thread(isDaemon = true) {
            runCatching {
                while (true) {
                    val client = socket.accept()
                    synchronized(idleLock) { inFlight++ }
                    // 停住的那一次还占着连接时，也要能回答下一次。
                    thread(isDaemon = true) {
                        var handled = false
                        fun markHandled() {
                            if (handled) return
                            handled = true
                            synchronized(idleLock) {
                                inFlight--
                                if (inFlight == 0) idleLock.notifyAll()
                            }
                        }
                        try {
                            runCatching { client.use { answer(it, ::markHandled) } }  // 客户端可能中途断开
                        } finally {
                            markHandled()
                        }
                    }
                }
            }
        }
    }

    private fun answer(client: Socket, onHandled: () -> Unit) {
        val request = client.getInputStream().bufferedReader().let { input -> generateSequence { input.readLine()?.ifEmpty { null } }.toList() }
        if (request.isEmpty() || request.first() == IDLE_PROBE) return
        val from = request.firstOrNull { it.startsWith("Range: bytes=") }?.substringAfter('=')?.removeSuffix("-")?.toInt()
        requests += from
        val reply = reply(from) ?: return
        val output = client.getOutputStream()
        output.write("HTTP/1.1 ${reply.status} x\r\n".toByteArray())
        if (!reply.keepOpen) output.write("Connection: close\r\n".toByteArray())
        reply.length?.let { output.write("Content-Length: $it\r\n".toByteArray()) }
        reply.range?.let { output.write("Content-Range: $it\r\n".toByteArray()) }
        output.write("\r\n".toByteArray())
        if (reply.everyMs == 0L) {
            output.write(reply.sent)
        } else {
            val step = (reply.sent.size / reply.chunks.coerceAtLeast(1) + 1).coerceAtLeast(1)
            var offset = 0
            while (offset < reply.sent.size) {
                val count = minOf(step, reply.sent.size - offset)
                output.write(reply.sent, offset, count)
                output.flush()
                offset += count
                if (offset < reply.sent.size) Thread.sleep(reply.everyMs)
            }
        }
        output.flush()
        started.countDown()
        onHandled()
        if (reply.stall) {
            resumed.await()
            output.write(reply.rest)
        }
        if (reply.keepOpen && client.getInputStream().read() < 0) hungUp.countDown()
    }

    /** 等到之前发出、包括已经取消的请求都走完 [reply] 并写完首段内容。 */
    fun awaitIdle(timeoutMs: Long = 10_000): Boolean {
        // 先送一个探针连接穿过 accept 队列：探针被接受时，前面所有客户端连接都已经记入 inFlight。
        Socket(InetAddress.getByName("127.0.0.1"), socket.localPort).use { probe ->
            probe.soTimeout = timeoutMs.toInt()
            probe.getOutputStream().apply {
                write("$IDLE_PROBE\r\n\r\n".toByteArray())
                flush()
            }
            probe.getInputStream().read()
        }
        val deadline = System.nanoTime() + java.util.concurrent.TimeUnit.MILLISECONDS.toNanos(timeoutMs)
        synchronized(idleLock) {
            while (inFlight > 0) {
                val remainingMs = java.util.concurrent.TimeUnit.NANOSECONDS.toMillis(deadline - System.nanoTime())
                if (remainingMs <= 0) return false
                idleLock.wait(remainingMs)
            }
            return true
        }
    }

    fun resume() = resumed.countDown()
    override fun close() { resume(); socket.close() }

    private companion object {
        const val IDLE_PROBE = "IDLE-PROBE"
    }
}

internal class TestModelArchive(val files: Map<String, ByteArray>, extra: Map<String, ByteArray> = emptyMap()) {
    val bytes: ByteArray = ByteArrayOutputStream().also { buffer ->
        GZIPOutputStream(buffer).use { gzip ->
            for ((name, content) in files + extra) {
                val header = ByteArray(512)
                fun put(offset: Int, text: String) = text.toByteArray().copyInto(header, offset)
                put(0, name); put(100, "0000644\u0000"); put(108, "0000000\u0000"); put(116, "0000000\u0000")
                put(124, "%011o\u0000".format(content.size)); put(136, "00000000000\u0000"); put(148, "        ")
                put(156, "0"); put(257, "ustar\u000000")
                put(148, "%06o\u0000 ".format(header.sumOf { it.toInt() and 0xff }))
                gzip.write(header)
                gzip.write(content)
                gzip.write(ByteArray((512 - content.size % 512) % 512))
            }
            gzip.write(ByteArray(1024))
        }
    }.toByteArray()

    /** [claimedBytes] 让清单里的文件看起来比实际大，[archiveBytes] 让压缩包看起来更大，用来装不下。 */
    fun catalog(url: String, claimedBytes: Long = 0, archiveBytes: Long = bytes.size.toLong()): String {
        val entries = files.map { (name, content) ->
            JSONObject().put("path", name).put("kind", "file").put("bytes", content.size + claimedBytes).put("sha256", sha256(content))
        }
        val descriptor = JSONObject().put("schemaVersion", 1).put("platform", KEY).put("url", url)
            .put("archiveName", "model.tar.gz").put("archiveSha256", sha256(bytes)).put("archiveBytes", archiveBytes)
            .put("manifestSha256", sha256(files.getValue("manifest.json")))
            .put("unpackedBytes", files.values.sumOf { it.size + claimedBytes })
            .put("entries", JSONArray(entries))
        return JSONObject().put("schemaVersion", 1).put("platforms", JSONObject().put(KEY, descriptor)).toString()
    }

    companion object {
        const val KEY = "subject-mask-webgpu-512"
    }
}

internal fun sha256(bytes: ByteArray) =
    MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
