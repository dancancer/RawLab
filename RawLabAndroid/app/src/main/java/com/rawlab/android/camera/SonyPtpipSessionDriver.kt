package com.rawlab.android.camera

import org.json.JSONArray
import java.io.Closeable
import java.io.IOException
import java.io.InputStream
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.Socket
import java.nio.ByteBuffer
import java.util.UUID
import javax.net.SocketFactory

internal data class SonyPtpipListedAsset(
    val content: Int,
    val file: Int,
    val storage: Long,
    val format: Int,
    val name: String,
    val size: Long,
    val created: String,
    val modified: String,
    val slot: Int,
    val kind: String,
)

/**
 * Thin OS Socket driver over lutools' unified Sony PTP/IP session state machine (`SonySessionNative`).
 * Sockets serve strictly as byte transports driven by `SonySessionNative.nativeStep`.
 */
internal class SonyPtpipSessionDriver(
    purpose: Int,
    guid: UUID,
    clientName: String,
    private val socketFactory: SocketFactory,
    private val address: InetAddress,
    private val port: Int = 15740,
    private val connectTimeoutMs: Int = 10_000,
    private val readTimeoutMs: Int = 15_000,
) : Closeable {
    private val handle: Long
    private val cmdSocket: Socket = socketFactory.createSocket()
    private var evtSocket: Socket? = null
    @Volatile
    private var closed = false

    init {
        val guid16 = ByteBuffer.allocate(16)
            .putLong(guid.mostSignificantBits)
            .putLong(guid.leastSignificantBits)
            .array()
        handle = SonySessionNative.nativeCreate(purpose, guid16, clientName)
        try {
            cmdSocket.connect(InetSocketAddress(address, port), connectTimeoutMs)
            cmdSocket.soTimeout = readTimeoutMs
            cmdSocket.tcpNoDelay = true
        } catch (err: IOException) {
            close()
            throw err
        }
    }

    fun handshake() {
        ensureOpen()
        try {
            SonySessionNative.nativeBeginHandshake(handle, System.currentTimeMillis())
            drive()
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(err), err)
        }
    }

    fun keepAlive() {
        ensureOpen()
        try {
            SonySessionNative.nativeBeginKeepAlive(handle)
            drive()
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(err), err)
        }
    }

    fun listAssets(): List<SonyPtpipListedAsset> {
        ensureOpen()
        try {
            SonySessionNative.nativeBeginListAssets(handle)
            drive()
            val arr = JSONArray(SonySessionNative.nativeGetAssetsJson(handle))
            return buildList(arr.length()) {
                for (i in 0 until arr.length()) {
                    val s = arr.getJSONObject(i).getJSONObject("snapshot")
                    add(
                        SonyPtpipListedAsset(
                            content = s.getLong("content").toInt(),
                            file = s.getLong("file").toInt(),
                            storage = s.getLong("storage"),
                            format = s.getInt("format"),
                            name = s.getString("name"),
                            size = s.getLong("size"),
                            created = s.optString("created", ""),
                            modified = s.optString("modified", ""),
                            slot = s.optInt("slot", 1),
                            kind = s.optString("kind", ""),
                        ),
                    )
                }
            }
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(err), err)
        }
    }

    fun preview(content: Int, file: Int, slot: Int, large: Boolean): ByteArray {
        ensureOpen()
        try {
            SonySessionNative.nativeBeginPreview(handle, content, file, slot, large)
            drive()
            return SonySessionNative.nativeGetResultBlob(handle)
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(err), err)
        }
    }

    fun download(content: Int, file: Int, slot: Int, sizeBytes: Long): ByteArray {
        ensureOpen()
        try {
            SonySessionNative.nativeBeginDownload(handle, content, file, slot, sizeBytes)
            drive()
            return SonySessionNative.nativeGetResultBlob(handle)
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(err), err)
        }
    }

    fun finish() {
        if (closed) return
        try {
            SonySessionNative.nativeBeginFinish(handle)
            drive()
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(err), err)
        }
    }

    private fun drive() {
        while (!closed) {
            val step = SonySessionNative.nativeStep(handle, System.currentTimeMillis())
            when (step[0].toInt()) {
                SonySessionNative.ACTION_DONE -> return
                SonySessionNative.ACTION_SEND_CMD -> {
                    val out = SonySessionNative.nativeTakeCmdOutgoing(handle)
                    if (out.isNotEmpty()) {
                        val os = cmdSocket.getOutputStream()
                        os.write(out)
                        os.flush()
                    }
                }
                SonySessionNative.ACTION_RECV_CMD -> {
                    val needed = step[1].toInt().coerceAtLeast(1)
                    val chunk = readUpTo(cmdSocket.getInputStream(), needed)
                    SonySessionNative.nativeFeedCmd(handle, chunk, 0, chunk.size)
                }
                SonySessionNative.ACTION_OPEN_EVT -> {
                    val evt = socketFactory.createSocket()
                    evt.connect(InetSocketAddress(address, port), connectTimeoutMs)
                    evt.soTimeout = readTimeoutMs
                    evt.tcpNoDelay = true
                    evtSocket = evt
                    SonySessionNative.nativeNotifyEvtOpened(handle)
                }
                SonySessionNative.ACTION_SEND_EVT -> {
                    val out = SonySessionNative.nativeTakeEvtOutgoing(handle)
                    val evt = evtSocket ?: throw IOException("Event socket is not open")
                    if (out.isNotEmpty()) {
                        val os = evt.getOutputStream()
                        os.write(out)
                        os.flush()
                    }
                }
                SonySessionNative.ACTION_RECV_EVT -> {
                    val evt = evtSocket ?: throw IOException("Event socket is not open")
                    val needed = step[1].toInt().coerceAtLeast(1)
                    val chunk = readUpTo(evt.getInputStream(), needed)
                    SonySessionNative.nativeFeedEvt(handle, chunk, 0, chunk.size)
                }
                SonySessionNative.ACTION_SLEEP_MS -> {
                    val sleepMs = step[2].coerceAtLeast(1L)
                    try {
                        Thread.sleep(sleepMs)
                    } catch (e: InterruptedException) {
                        Thread.currentThread().interrupt()
                        throw IOException("Session step interrupted", e)
                    }
                }
                else -> throw IOException(lastError(null))
            }
        }
        throw IOException("Session is closed")
    }

    private fun readUpTo(input: InputStream, maxBytes: Int): ByteArray {
        val buf = ByteArray(maxBytes)
        val n = input.read(buf, 0, maxBytes)
        if (n < 0) throw IOException("Unexpected EOF from camera socket")
        return if (n == buf.size) buf else buf.copyOf(n)
    }

    private fun ensureOpen() {
        if (closed) throw IOException("SonyPtpipSessionDriver is closed")
    }

    private fun lastError(fallback: Throwable?): String {
        val msg = runCatching { SonySessionNative.nativeLastError(handle) }.getOrNull()
        return msg?.takeIf { it.isNotEmpty() } ?: fallback?.message ?: "Sony PTP/IP session error"
    }

    override fun close() {
        if (closed) return
        closed = true
        runCatching { cmdSocket.close() }
        runCatching { evtSocket?.close() }
        evtSocket = null
        SonySessionNative.nativeDestroy(handle)
    }
}
