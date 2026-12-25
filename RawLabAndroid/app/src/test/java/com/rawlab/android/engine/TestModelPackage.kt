package com.rawlab.android.engine

import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.security.MessageDigest
import java.util.concurrent.CountDownLatch
import java.util.zip.GZIPOutputStream
import kotlin.concurrent.thread

/** 只认一个地址的本机服务器。[stall] 时发到 [limit] 就停住，直到 [resume]。 */
internal class TestModelServer(
    val body: ByteArray, val status: Int = 200, val limit: Int = body.size, val stall: Boolean = false,
) : AutoCloseable {
    private val socket = ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"))
    val started = CountDownLatch(1)
    private val resumed = CountDownLatch(1)
    val url get() = "http://127.0.0.1:${socket.localPort}/model.tar.gz"

    init {
        thread(isDaemon = true) {
            runCatching {
                while (true) {
                    val client = socket.accept()
                    runCatching { client.use(::answer) }  // 客户端可能中途断开
                }
            }
        }
    }

    private fun answer(client: Socket) {
        client.getInputStream().bufferedReader().let { while (it.readLine().isNotEmpty()) Unit }
        val output = client.getOutputStream()
        output.write("HTTP/1.1 $status x\r\nContent-Length: ${body.size}\r\nConnection: close\r\n\r\n".toByteArray())
        output.write(body, 0, limit)
        output.flush()
        started.countDown()
        if (stall) {
            resumed.await()
            output.write(body, limit, body.size - limit)
        }
    }

    fun resume() = resumed.countDown()
    override fun close() { resume(); socket.close() }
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

    /** [claimedBytes] 让清单里的文件看起来比实际大，用来装不下。 */
    fun catalog(url: String, claimedBytes: Long = 0): String {
        val entries = files.map { (name, content) ->
            JSONObject().put("path", name).put("kind", "file").put("bytes", content.size + claimedBytes).put("sha256", sha256(content))
        }
        val descriptor = JSONObject().put("schemaVersion", 1).put("platform", KEY).put("url", url)
            .put("archiveName", "model.tar.gz").put("archiveSha256", sha256(bytes)).put("archiveBytes", bytes.size)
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
