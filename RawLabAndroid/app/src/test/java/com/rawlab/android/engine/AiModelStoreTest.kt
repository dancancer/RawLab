package com.rawlab.android.engine

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Assert.assertThrows
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.util.concurrent.TimeUnit

class AiModelStoreTest {
    @get:Rule val folder = TemporaryFolder()

    private val servers = mutableListOf<TestModelServer>()

    @After fun stopServers() = servers.forEach { it.close() }

    private fun Server(body: ByteArray, status: Int = 200, limit: Int = body.size, stall: Boolean = false) =
        TestModelServer(body, status, limit, stall).also { servers += it }

    private fun archive(version: Int, extra: Map<String, ByteArray> = emptyMap()) = TestModelArchive(
        linkedMapOf(
            "manifest.json" to """{"version":$version}""".toByteArray(),
            "model.onnx" to ByteArray(700_001) { (it * 31 + it / 251 + version).toByte() },
        ), extra,
    )

    private fun store(archive: TestModelArchive, server: TestModelServer) =
        AiModelStore(File(folder.root, "models"), archive.catalog(server.url), TestModelArchive.KEY, allowLoopbackHttp = true)

    private fun leftovers() = File(folder.root, "models").list().orEmpty().filter { it.startsWith(".") }

    private fun failure(store: AiModelStore) =
        assertThrows(AiModelException::class.java) { runBlocking { store.download() } }.failure

    @Test
    fun downloadsInstallsUpgradesAndRemoves() = runBlocking {
        val first = archive(1)
        val store = store(first, Server(first.bytes))
        assertNull(store.installedDirectory())
        assertEquals(first.bytes.size.toLong(), store.downloadBytes)
        val progress = mutableListOf<Long>()
        store.download { progress += it }
        assertEquals(first.bytes.size.toLong(), progress.last())
        val installed = store.installedDirectory()!!
        assertEquals(sha256(first.files.getValue("manifest.json")), installed.name)
        assertArrayEquals(first.files.getValue("model.onnx"), File(installed, "model.onnx").readBytes())

        val second = archive(2)
        val newer = store(second, Server(second.bytes))
        assertNull("an older package is not the new one", newer.installedDirectory())
        newer.download()
        assertEquals("only the new package stays", listOf(newer.installedDirectory()!!.name), File(folder.root, "models").list()!!.toList())
        newer.remove()
        assertNull(newer.installedDirectory())
        assertEquals(emptyList<String>(), File(folder.root, "models").list()!!.toList())
    }

    @Test
    fun badDownloadsLeaveTheInstalledPackageAlone() {
        val good = archive(1)
        val installed = store(good, Server(good.bytes)).apply { runBlocking { download() } }
        val next = archive(2)
        val damaged = next.bytes.clone().also { it[it.size / 2] = (it[it.size / 2] + 1).toByte() }
        assertEquals(AiModelFailure.DAMAGED, failure(store(next, Server(damaged))))
        // 解包后内容相同、只有 gzip 头不同，也不是登记的那个文件。
        val repacked = next.bytes.clone().also { it[4] = 1 }
        assertEquals(AiModelFailure.DAMAGED, failure(store(next, Server(repacked))))
        var received = 0L
        assertThrows(AiModelException::class.java) {
            runBlocking { store(next, Server(next.bytes + ByteArray(2_000_000))).download { received = it } }
        }
        assertTrue("stops at the pinned size", received <= next.bytes.size)
        assertEquals(AiModelFailure.NETWORK, failure(store(next, Server(next.bytes, limit = 1000))))
        for (status in listOf(404, 503)) assertEquals("HTTP $status", AiModelFailure.SERVER, failure(store(next, Server(next.bytes, status = status))))
        val sneaky = archive(2, mapOf("../escaped" to byteArrayOf(1)))
        assertEquals(AiModelFailure.DAMAGED, failure(store(sneaky, Server(sneaky.bytes))))
        assertTrue(!File(folder.root, "escaped").exists() && !File(folder.root, "models/escaped").exists())
        assertEquals(emptyList<String>(), leftovers())
        assertTrue(installed.installedDirectory() != null)
    }

    @Test
    fun aFileThatCannotBeCreatedIsNotANetworkFailure() {
        val archive = archive(1)
        val root = File(folder.root, "models").apply { mkdirs(); setWritable(false) }
        try {
            assertEquals(AiModelFailure.FILE_SYSTEM, failure(store(archive, Server(archive.bytes))))
        } finally {
            root.setWritable(true)
        }
    }

    @Test
    fun cancellingAStalledDownloadReturnsAtOnce() = runBlocking {
        val archive = archive(1)
        val server = Server(archive.bytes, limit = 1000, stall = true)
        val download = async(Dispatchers.Default) { store(archive, server).download() }
        assertTrue(server.started.await(10, TimeUnit.SECONDS))
        download.cancel()
        withTimeout(5_000) {
            try { download.await() } catch (_: CancellationException) { }
            download.join()
        }
        assertTrue(download.isCancelled)
        assertEquals(emptyList<String>(), leftovers())
    }

    @Test
    fun aSecondDownloadIntoTheSameFolderWaits() = runBlocking {
        val archive = archive(1)
        val slow = Server(archive.bytes, limit = 1000, stall = true)
        val first = async(Dispatchers.Default) { store(archive, slow).download() }
        assertTrue(slow.started.await(10, TimeUnit.SECONDS))
        val other = Server(archive.bytes)
        val second = async(Dispatchers.Default) { store(archive, other).download() }
        assertFalse("the second download waits", other.started.await(500, TimeUnit.MILLISECONDS))
        slow.resume()
        withTimeout(10_000) { first.await(); second.await() }
        assertTrue(store(archive, other).installedDirectory() != null)
        assertEquals("and then has nothing left to fetch", 1L, other.started.count)
        assertEquals(emptyList<String>(), leftovers())
    }

    @Test
    fun removingAlsoDeletesWhatAKilledDownloadLeft() = runBlocking {
        val archive = archive(1)
        val store = store(archive, Server(archive.bytes))
        store.download()
        val root = File(folder.root, "models")
        File(root, ".download-dead").writeBytes(ByteArray(1000))
        File(root, ".staging-dead").apply { mkdirs() }.resolve("model.onnx").writeBytes(ByteArray(1000))
        assertEquals("leftovers take space too", archive.files.values.sumOf { it.size } + 2000L, store.usedBytes())
        store.remove()
        assertEquals(emptyList<String>(), root.list()!!.toList())
        assertEquals(0L, store.usedBytes())
    }

    @Test
    fun downloadingAgainFinishesAnUpgradeThatWasKilled() = runBlocking {
        val archive = archive(1)
        val store = store(archive, Server(archive.bytes))
        store.download()
        val root = File(folder.root, "models")
        for (name in listOf("0".repeat(64), ".removing-dead")) File(root, name).apply { mkdirs() }.resolve("model.onnx").writeBytes(ByteArray(1000))
        store.download()
        assertEquals("only the current package stays", listOf(store.installedDirectory()!!.name), root.list()!!.toList())
    }

    @Test
    fun finishingAnUpgradeNeverDownloads() = runBlocking {
        val archive = archive(1)
        val server = Server(archive.bytes)
        val store = store(archive, server)
        val root = File(folder.root, "models")
        val old = File(root, "0".repeat(64))
        fun leaveOldPackage() = old.apply { mkdirs() }.resolve("model.onnx").writeBytes(ByteArray(1000))

        leaveOldPackage()
        store.finishUpgrade()
        assertTrue("the new package is not there yet", old.exists())
        assertEquals(1L, server.started.count)

        store.download()
        leaveOldPackage()
        val model = File(store.installedDirectory()!!, "model.onnx")
        model.writeBytes(ByteArray(model.length().toInt()))
        server.close()
        store.finishUpgrade()
        assertEquals("the old package is gone, the damaged one was not fetched again",
            listOf(store.installedDirectory()!!.name), root.list()!!.toList())
        assertEquals(0, model.readBytes().first().toInt())
    }

    @Test
    fun downloadingAgainRepairsADamagedPackage() = runBlocking {
        val archive = archive(1)
        val store = store(archive, Server(archive.bytes))
        store.download()
        val model = File(store.installedDirectory()!!, "model.onnx")
        model.writeBytes(ByteArray(model.length().toInt()))
        store.download()
        assertArrayEquals(archive.files.getValue("model.onnx"), model.readBytes())
    }

    @Test
    fun onlyTheTestServerMayUsePlainHttp() {
        val archive = archive(1)
        val store = AiModelStore(File(folder.root, "models"), archive.catalog("http://127.0.0.1:1/model.tar.gz"), TestModelArchive.KEY)
        assertEquals(AiModelFailure.INVALID_CATALOG, failure(store))
    }

    @Test
    fun shippedCatalogHasEveryLevel() {
        val root = generateSequence(File("").absoluteFile) { it.parentFile }.first { File(it, "Shared/ai-models/catalog.json").isFile }
        val catalog = File(root, "Shared/ai-models/catalog.json").readText()
        for (size in listOf(512, 768, 1024)) {
            val store = AiModelStore(File(folder.root, "$size"), catalog, "subject-mask-webgpu-$size")
            assertTrue(store.downloadBytes in 50_000_000L..150_000_000L)
        }
    }
}
