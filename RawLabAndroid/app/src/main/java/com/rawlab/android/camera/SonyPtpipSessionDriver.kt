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
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import javax.net.SocketFactory
import kotlin.concurrent.withLock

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
 *
 * Production `SonyMobileSession` / `SonyLegacyImportSession` / `SonyTetherSession` driver cutover
 * is deferred pending streaming C ABI download/getters and physical Sony camera hardware verification
 * (while `sony2fuji_sony_{ptpip,ssh,import}_*` primitives are wired in production).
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
    private val stateLock = ReentrantLock()
    private val stateChanged = stateLock.newCondition()
    private var inFlight = 0
    @Volatile
    private var closed = false
    private var destroyed = false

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

    fun handshake() = withActiveHandle { h ->
        try {
            SonySessionNative.nativeBeginHandshake(h, System.currentTimeMillis())
            drive(h)
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(h, err), err)
        }
    }

    fun keepAlive() = withActiveHandle { h ->
        try {
            SonySessionNative.nativeBeginKeepAlive(h)
            drive(h)
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(h, err), err)
        }
    }

    fun listAssets(): List<SonyPtpipListedAsset> = withActiveHandle { h ->
        try {
            SonySessionNative.nativeBeginListAssets(h)
            drive(h)
            val arr = JSONArray(SonySessionNative.nativeGetAssetsJson(h))
            buildList(arr.length()) {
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
            throw IOException(lastError(h, err), err)
        }
    }

    fun preview(content: Int, file: Int, slot: Int, large: Boolean): ByteArray = withActiveHandle { h ->
        try {
            SonySessionNative.nativeBeginPreview(h, content, file, slot, large)
            drive(h)
            SonySessionNative.nativeGetResultBlob(h)
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(h, err), err)
        }
    }

    fun download(content: Int, file: Int, slot: Int, sizeBytes: Long): ByteArray = withActiveHandle { h ->
        try {
            SonySessionNative.nativeBeginDownload(h, content, file, slot, sizeBytes)
            drive(h)
            SonySessionNative.nativeGetResultBlob(h)
        } catch (err: SonySessionNativeException) {
            throw IOException(lastError(h, err), err)
        }
    }

    fun finish() {
        val h = acquireActiveHandleOrNull() ?: return
        try {
            try {
                SonySessionNative.nativeBeginFinish(h)
                drive(h)
            } catch (err: SonySessionNativeException) {
                throw IOException(lastError(h, err), err)
            }
        } finally {
            releaseActiveHandle()
        }
    }

    private fun drive(h: Long) {
        while (!closed) {
            val step = SonySessionNative.nativeStep(h, System.currentTimeMillis())
            when (step[0].toInt()) {
                SonySessionNative.ACTION_DONE -> return
                SonySessionNative.ACTION_SEND_CMD -> {
                    val out = SonySessionNative.nativeTakeCmdOutgoing(h)
                    if (out.isNotEmpty()) {
                        val os = cmdSocket.getOutputStream()
                        os.write(out)
                        os.flush()
                    }
                }
                SonySessionNative.ACTION_RECV_CMD -> {
                    val needed = step[1].toInt().coerceAtLeast(1)
                    val chunk = readUpTo(cmdSocket.getInputStream(), needed)
                    SonySessionNative.nativeFeedCmd(h, chunk, 0, chunk.size)
                }
                SonySessionNative.ACTION_OPEN_EVT -> {
                    val evt = socketFactory.createSocket()
                    stateLock.withLock {
                        if (closed) {
                            runCatching { evt.close() }
                            throw IOException("Session is closed")
                        }
                        evtSocket = evt
                    }
                    try {
                        evt.connect(InetSocketAddress(address, port), connectTimeoutMs)
                        evt.soTimeout = readTimeoutMs
                        evt.tcpNoDelay = true
                    } catch (err: IOException) {
                        stateLock.withLock {
                            if (evtSocket === evt) evtSocket = null
                        }
                        runCatching { evt.close() }
                        throw err
                    }
                    if (closed) throw IOException("Session is closed")
                    SonySessionNative.nativeNotifyEvtOpened(h)
                }
                SonySessionNative.ACTION_SEND_EVT -> {
                    val out = SonySessionNative.nativeTakeEvtOutgoing(h)
                    val evt = activeEvtSocket()
                    if (out.isNotEmpty()) {
                        val os = evt.getOutputStream()
                        os.write(out)
                        os.flush()
                    }
                }
                SonySessionNative.ACTION_RECV_EVT -> {
                    val evt = activeEvtSocket()
                    val needed = step[1].toInt().coerceAtLeast(1)
                    val chunk = readUpTo(evt.getInputStream(), needed)
                    SonySessionNative.nativeFeedEvt(h, chunk, 0, chunk.size)
                }
                SonySessionNative.ACTION_SLEEP_MS -> {
                    val sleepMs = step[2].coerceAtLeast(1L)
                    try {
                        stateLock.withLock {
                            if (closed) throw IOException("Session is closed")
                            stateChanged.await(sleepMs, TimeUnit.MILLISECONDS)
                        }
                    } catch (e: InterruptedException) {
                        Thread.currentThread().interrupt()
                        throw IOException("Session step interrupted", e)
                    }
                }
                else -> throw IOException(lastError(h, null))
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

    private fun activeEvtSocket(): Socket = stateLock.withLock {
        if (closed) throw IOException("Session is closed")
        evtSocket ?: throw IOException("Event socket is not open")
    }

    private fun acquireActiveHandleOrNull(): Long? = stateLock.withLock {
        if (closed || destroyed || handle == 0L) return null
        inFlight += 1
        handle
    }

    private fun releaseActiveHandle() {
        var handleToDestroy = 0L
        stateLock.withLock {
            inFlight -= 1
            if (closed && inFlight == 0 && !destroyed && handle != 0L) {
                destroyed = true
                handleToDestroy = handle
            }
        }
        if (handleToDestroy != 0L) {
            SonySessionNative.nativeDestroy(handleToDestroy)
        }
    }

    private inline fun <T> withActiveHandle(block: (Long) -> T): T {
        val h = acquireActiveHandleOrNull() ?: throw IOException("SonyPtpipSessionDriver is closed")
        try {
            return block(h)
        } finally {
            releaseActiveHandle()
        }
    }

    private fun lastError(h: Long, fallback: Throwable?): String {
        val msg = runCatching { SonySessionNative.nativeLastError(h) }.getOrNull()
        return msg?.takeIf { it.isNotEmpty() } ?: fallback?.message ?: "Sony PTP/IP session error"
    }

    override fun close() {
        val cmdToClose: Socket
        val evtToClose: Socket?
        var handleToDestroy = 0L
        stateLock.withLock {
            if (closed) return
            closed = true
            stateChanged.signalAll()
            cmdToClose = cmdSocket
            evtToClose = evtSocket
            evtSocket = null
            if (inFlight == 0 && !destroyed && handle != 0L) {
                destroyed = true
                handleToDestroy = handle
            }
        }
        runCatching { cmdToClose.close() }
        runCatching { evtToClose?.close() }
        if (handleToDestroy != 0L) {
            SonySessionNative.nativeDestroy(handleToDestroy)
        }
    }
}
