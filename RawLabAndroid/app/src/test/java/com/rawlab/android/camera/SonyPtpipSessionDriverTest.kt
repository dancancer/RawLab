package com.rawlab.android.camera

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.IOException
import java.io.InputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.UUID
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.ExecutionException
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import javax.net.SocketFactory

class SonyPtpipSessionDriverTest {
    private enum class ConcurrentCloseStage {
        DURING_INIT,
        DURING_DEVICE_INFO,
        DURING_REMOTE_SETUP,
    }

    @Test
    fun handshakeListAssetsKeepAlivePreviewDownloadAndFinishOverLoopbackSockets() {
        val sampleJpeg = ByteArray(192) { 0xAB.toByte() }.apply {
            this[0] = 0xFF.toByte()
            this[1] = 0xD8.toByte()
            this[2] = 0xFF.toByte()
        }
        val recordedOps = CopyOnWriteArrayList<Int>()
        val serverDone = CountDownLatch(1)

        ServerSocket(0, 8, InetAddress.getLoopbackAddress()).use { server ->
            val thread = Thread {
                try {
                    server.soTimeout = 10_000
                    server.accept().use { cmd ->
                        cmd.tcpNoDelay = true
                        val cmdIn = cmd.getInputStream()
                        val cmdOut = cmd.getOutputStream()

                        val initPkt = readPtpipPacket(cmdIn)
                        assertEquals(1, readU32LE(initPkt, 4))
                        cmdOut.write(makePtpipPacket(2, ByteArray(26).apply {
                            putU32LE(this, 0, 77)
                            putU32LE(this, 22, 0x10000)
                        }))
                        cmdOut.flush()

                        server.accept().use { evt ->
                            evt.tcpNoDelay = true
                            val evtIn = evt.getInputStream()
                            val evtOut = evt.getOutputStream()
                            val openEvt = readPtpipPacket(evtIn)
                            assertEquals(3, readU32LE(openEvt, 4))
                            evtOut.write(makePtpipPacket(4, ByteArray(0)))
                            evtOut.flush()

                            var slot1Probes = 0
                            while (true) {
                                val pkt = try {
                                    readPtpipPacket(cmdIn)
                                } catch (_: EOFException) {
                                    break
                                }
                                val type = readU32LE(pkt, 4)
                                if (type == 13) {
                                    recordedOps.add(13)
                                    cmdOut.write(makePtpipPacket(14, ByteArray(0)))
                                    cmdOut.flush()
                                    continue
                                }
                                assertEquals(6, type)
                                val opCode = readU16LE(pkt, 12)
                                val tid = readU32LE(pkt, 14)
                                val param0 = if (pkt.size >= 22) readU32LE(pkt, 18) else 0
                                recordedOps.add(opCode)

                                when (opCode) {
                                    0x1001 -> cmdOut.write(makeDataResponse(tid, buildMobileDeviceInfo()))
                                    0x1002, 0x9201, 0x9209 -> cmdOut.write(makeDataResponse(tid, ByteArray(0)))
                                    0x9202 -> cmdOut.write(makeDataResponse(tid, buildRemoteDescriptorPayload()))
                                    0x923B -> {
                                        if (param0 == 1) {
                                            slot1Probes += 1
                                            if (slot1Probes == 1) {
                                                cmdOut.write(makeDataResponse(tid, ByteArray(0), 0x2005))
                                            } else {
                                                val cnt = ByteArray(4).also { putU32LE(it, 0, 1) }
                                                cmdOut.write(makeDataResponse(tid, cnt))
                                            }
                                        } else {
                                            cmdOut.write(makeDataResponse(tid, ByteArray(0), 0x201D))
                                        }
                                    }
                                    0x923C -> cmdOut.write(
                                        makeDataResponse(
                                            tid,
                                            buildMobilePagePayload(1001, "DSC00001.JPG", sampleJpeg.size.toLong(), 1_700_000_123_000L),
                                        ),
                                    )
                                    0x923D, 0x923E -> cmdOut.write(makeDataResponse(tid, sampleJpeg))
                                    0x1003 -> {
                                        cmdOut.write(makeDataResponse(tid, ByteArray(0)))
                                        cmdOut.flush()
                                        break
                                    }
                                    else -> cmdOut.write(makeDataResponse(tid, ByteArray(0), 0x2005))
                                }
                                cmdOut.flush()
                            }
                        }
                    }
                } finally {
                    serverDone.countDown()
                }
            }.apply {
                isDaemon = true
                start()
            }

            val guid = UUID.fromString("01234567-89ab-cdef-0123-456789abcdef")
            SonyPtpipSessionDriver(
                purpose = SonySessionNative.PURPOSE_IMPORTING,
                guid = guid,
                clientName = "RawLab-Android-Test",
                socketFactory = SocketFactory.getDefault(),
                address = server.inetAddress,
                port = server.localPort,
                connectTimeoutMs = 5_000,
                readTimeoutMs = 5_000,
            ).use { driver ->
                driver.handshake()
                val assets = driver.listAssets()
                assertEquals(1, assets.size)
                assertEquals("DSC00001.JPG", assets[0].name)
                assertEquals(1001, assets[0].content)
                assertEquals(sampleJpeg.size.toLong(), assets[0].size)

                driver.keepAlive()
                val preview = driver.preview(assets[0].content, assets[0].file, assets[0].slot, large = false)
                assertArrayEquals(sampleJpeg, preview)

                val downloaded = driver.download(assets[0].content, assets[0].file, assets[0].slot, assets[0].size)
                assertArrayEquals(sampleJpeg, downloaded)

                driver.finish()
            }

            assertTrue(serverDone.await(5, TimeUnit.SECONDS))
            assertTrue(recordedOps.contains(0x1001))
            assertTrue(recordedOps.contains(0x1002))
            assertTrue(recordedOps.contains(0x923C))
            assertTrue(recordedOps.contains(0x923E))
            assertTrue(recordedOps.contains(0x923D))
        }
    }

    @Test
    fun concurrentCloseDuringDriveDoesNotCrashOrDeadlock() {
        val executor = Executors.newFixedThreadPool(3)
        try {
            val iterations = 40
            for (iter in 0 until iterations) {
                val stage = ConcurrentCloseStage.entries[iter % ConcurrentCloseStage.entries.size]
                val inFlightLatch = CountDownLatch(1)
                val releaseServerLatch = CountDownLatch(1)
                val serverDone = CountDownLatch(1)

                ServerSocket(0, 8, InetAddress.getLoopbackAddress()).use { server ->
                    val serverThread = Thread {
                        try {
                            server.soTimeout = 5_000
                            server.accept().use { cmd ->
                                cmd.tcpNoDelay = true
                                val cmdIn = cmd.getInputStream()
                                val cmdOut = cmd.getOutputStream()

                                val initPkt = readPtpipPacket(cmdIn)
                                assertEquals(1, readU32LE(initPkt, 4))
                                if (stage == ConcurrentCloseStage.DURING_INIT) {
                                    inFlightLatch.countDown()
                                    releaseServerLatch.await(5, TimeUnit.SECONDS)
                                    return@use
                                }

                                cmdOut.write(makePtpipPacket(2, ByteArray(26).apply {
                                    putU32LE(this, 0, 77)
                                    putU32LE(this, 22, 0x10000)
                                }))
                                cmdOut.flush()

                                server.accept().use { evt ->
                                    evt.tcpNoDelay = true
                                    val openEvt = readPtpipPacket(evt.getInputStream())
                                    assertEquals(3, readU32LE(openEvt, 4))
                                    evt.getOutputStream().write(makePtpipPacket(4, ByteArray(0)))
                                    evt.getOutputStream().flush()

                                    while (true) {
                                        val pkt = try {
                                            readPtpipPacket(cmdIn)
                                        } catch (_: IOException) {
                                            break
                                        }
                                        val opCode = readU16LE(pkt, 12)
                                        val tid = readU32LE(pkt, 14)
                                        if (stage == ConcurrentCloseStage.DURING_DEVICE_INFO && opCode == 0x1001) {
                                            inFlightLatch.countDown()
                                            releaseServerLatch.await(5, TimeUnit.SECONDS)
                                            break
                                        }
                                        when (opCode) {
                                            0x1001 -> cmdOut.write(makeDataResponse(tid, buildMobileDeviceInfo()))
                                            0x1002, 0x9201 -> cmdOut.write(makeDataResponse(tid, ByteArray(0)))
                                            0x9202 -> {
                                                cmdOut.write(makeDataResponse(tid, ByteArray(0)))
                                                cmdOut.flush()
                                                inFlightLatch.countDown()
                                                releaseServerLatch.await(5, TimeUnit.SECONDS)
                                                return@use
                                            }
                                            else -> cmdOut.write(makeDataResponse(tid, ByteArray(0), 0x2005))
                                        }
                                        cmdOut.flush()
                                    }
                                }
                            }
                        } catch (_: IOException) {
                            inFlightLatch.countDown()
                        } finally {
                            serverDone.countDown()
                        }
                    }.apply {
                        isDaemon = true
                        start()
                    }

                    val purpose = if (stage == ConcurrentCloseStage.DURING_REMOTE_SETUP) {
                        SonySessionNative.PURPOSE_TETHERING
                    } else {
                        SonySessionNative.PURPOSE_IMPORTING
                    }
                    val driver = SonyPtpipSessionDriver(
                        purpose = purpose,
                        guid = UUID.randomUUID(),
                        clientName = "RawLab-Stress-$iter",
                        socketFactory = SocketFactory.getDefault(),
                        address = server.inetAddress,
                        port = server.localPort,
                        connectTimeoutMs = 5_000,
                        readTimeoutMs = 5_000,
                    )
                    try {
                        val driveFuture = executor.submit<Unit> {
                            driver.handshake()
                        }
                        assertTrue("drive() did not reach in-flight barrier on iter=$iter", inFlightLatch.await(5, TimeUnit.SECONDS))

                        val closeA = executor.submit<Unit> { driver.close() }
                        val closeB = executor.submit<Unit> { driver.close() }
                        closeA.get(5, TimeUnit.SECONDS)
                        closeB.get(5, TimeUnit.SECONDS)
                        releaseServerLatch.countDown()

                        val thrown = try {
                            driveFuture.get(5, TimeUnit.SECONDS)
                            null
                        } catch (ex: ExecutionException) {
                            ex.cause
                        }
                        assertTrue("Expected IOException from closed drive() on iter=$iter, got $thrown", thrown is IOException)

                        val postCloseErr = try {
                            driver.keepAlive()
                            null
                        } catch (err: IOException) {
                            err
                        }
                        assertTrue("Expected IOException from keepAlive() after close()", postCloseErr != null)
                        driver.finish()
                        driver.close()
                    } finally {
                        releaseServerLatch.countDown()
                        driver.close()
                        assertTrue("Server thread did not finish on iter=$iter", serverDone.await(5, TimeUnit.SECONDS))
                    }
                }
            }
        } finally {
            executor.shutdownNow()
        }
    }

    private fun readPtpipPacket(input: InputStream): ByteArray {
        val lenBytes = readExact(input, 4)
        val totalLen = readU32LE(lenBytes, 0)
        val rest = readExact(input, totalLen - 4)
        return lenBytes + rest
    }

    private fun readExact(input: InputStream, count: Int): ByteArray {
        val buf = ByteArray(count)
        var off = 0
        while (off < count) {
            val n = input.read(buf, off, count - off)
            if (n < 0) throw EOFException("Unexpected EOF")
            off += n
        }
        return buf
    }

    private fun makePtpipPacket(type: Int, payload: ByteArray): ByteArray {
        val out = ByteArray(8 + payload.size)
        putU32LE(out, 0, out.size)
        putU32LE(out, 4, type)
        System.arraycopy(payload, 0, out, 8, payload.size)
        return out
    }

    private fun makeDataResponse(tid: Int, data: ByteArray, respCode: Int = 0x2001): ByteArray {
        val out = ByteArrayOutputStream()
        if (data.isNotEmpty()) {
            val start = ByteArray(12)
            putU32LE(start, 0, tid)
            putU64LE(start, 4, data.size.toLong())
            out.write(makePtpipPacket(9, start))

            val mid = data.size / 2
            if (mid > 0) {
                val d1 = ByteArray(4 + mid)
                putU32LE(d1, 0, tid)
                System.arraycopy(data, 0, d1, 4, mid)
                out.write(makePtpipPacket(10, d1))
            }
            val rem = data.size - mid
            val d2 = ByteArray(4 + rem)
            putU32LE(d2, 0, tid)
            System.arraycopy(data, mid, d2, 4, rem)
            out.write(makePtpipPacket(12, d2))
        }
        val resp = ByteArray(6)
        putU16LE(resp, 0, respCode)
        putU32LE(resp, 2, tid)
        out.write(makePtpipPacket(7, resp))
        return out.toByteArray()
    }

    private fun buildMobileDeviceInfo(): ByteArray {
        val out = ByteArrayOutputStream()
        writeU16LE(out, 100)
        writeU32LE(out, 17)
        writeU16LE(out, 100)
        writePtpString(out, "Sony")
        writeU16LE(out, 0)
        val ops = intArrayOf(0x1001, 0x1002, 0x1003, 0x9201, 0x9202, 0x9209, 0x923B, 0x923C, 0x923D, 0x923E)
        writeU32LE(out, ops.size)
        ops.forEach { writeU16LE(out, it) }
        repeat(4) { writeU32LE(out, 0) }
        writePtpString(out, "Sony Corporation")
        writePtpString(out, "ILCE-7M5")
        writePtpString(out, "1.00")
        writePtpString(out, "0001")
        return out.toByteArray()
    }

    private fun buildRemoteDescriptorPayload(): ByteArray {
        val out = ByteArrayOutputStream()
        writeU16LE(out, 0x012C)
        writeU32LE(out, 1)
        writeU16LE(out, 0x500A)
        writeU32LE(out, 1)
        writeU16LE(out, 0xD2E4)
        return out.toByteArray()
    }

    private fun buildMobilePagePayload(contentId: Int, filename: String, fileSize: Long, createdMs: Long): ByteArray {
        val out = ByteArrayOutputStream()
        out.write(ByteArray(144))
        writeU32LE(out, 1)
        writeU32LE(out, 0)
        writeU32LE(out, contentId)
        out.write(ByteArray(20))
        writeU64LE(out, createdMs)
        out.write(ByteArray(36))
        writeU32LE(out, 0)
        writeU32LE(out, 1)
        writeU32LE(out, 1)
        val fullPath = "100MSDCF/$filename".toByteArray(Charsets.US_ASCII)
        writeU32LE(out, fullPath.size + 1)
        out.write(fullPath)
        out.write(0)
        writeU32LE(out, 0)
        writeU64LE(out, fileSize)
        out.write(ByteArray(32))
        writeU32LE(out, 0)
        writeU32LE(out, 0)
        writeU32LE(out, 0)
        return out.toByteArray()
    }

    private fun readU16LE(b: ByteArray, off: Int): Int =
        (b[off].toInt() and 0xFF) or ((b[off + 1].toInt() and 0xFF) shl 8)

    private fun readU32LE(b: ByteArray, off: Int): Int =
        ByteBuffer.wrap(b, off, 4).order(ByteOrder.LITTLE_ENDIAN).int

    private fun putU16LE(b: ByteArray, off: Int, v: Int) {
        b[off] = (v and 0xFF).toByte()
        b[off + 1] = ((v ushr 8) and 0xFF).toByte()
    }

    private fun putU32LE(b: ByteArray, off: Int, v: Int) {
        ByteBuffer.wrap(b, off, 4).order(ByteOrder.LITTLE_ENDIAN).putInt(v)
    }

    private fun putU64LE(b: ByteArray, off: Int, v: Long) {
        ByteBuffer.wrap(b, off, 8).order(ByteOrder.LITTLE_ENDIAN).putLong(v)
    }

    private fun writeU16LE(out: ByteArrayOutputStream, v: Int) {
        out.write(v and 0xFF)
        out.write((v ushr 8) and 0xFF)
    }

    private fun writeU32LE(out: ByteArrayOutputStream, v: Int) {
        val b = ByteArray(4)
        putU32LE(b, 0, v)
        out.write(b)
    }

    private fun writeU64LE(out: ByteArrayOutputStream, v: Long) {
        val b = ByteArray(8)
        putU64LE(b, 0, v)
        out.write(b)
    }

    private fun writePtpString(out: ByteArrayOutputStream, s: String) {
        if (s.isEmpty()) {
            out.write(0)
            return
        }
        out.write(s.length + 1)
        for (c in s) {
            out.write(c.code and 0xFF)
            out.write(0)
        }
        out.write(0)
        out.write(0)
    }
}
