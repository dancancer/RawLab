package com.rawlab.android.engine

import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.delay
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
import java.io.RandomAccessFile
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.TimeUnit
import kotlin.random.Random

class AiModelStoreTest {
    @get:Rule val folder = TemporaryFolder()

    private val servers = mutableListOf<TestModelServer>()

    @After fun stopServers() = servers.forEach { it.close() }

    private fun Server(body: ByteArray, status: Int = 200, limit: Int = body.size, stall: Boolean = false) =
        TestModelServer(body, status, limit, stall).also { servers += it }

    private fun Server(reply: (from: Int?) -> TestModelReply?) = TestModelServer(reply).also { servers += it }

    private fun archive(version: Int, extra: Map<String, ByteArray> = emptyMap()) = TestModelArchive(
        linkedMapOf(
            "manifest.json" to """{"version":$version}""".toByteArray(),
            "model.onnx" to ByteArray(700_001) { (it * 31 + it / 251 + version).toByte() },
        ), extra,
    )

    private val root get() = File(folder.root, "models")

    private fun store(
        archive: TestModelArchive, server: TestModelServer, root: File = this.root,
        stallMs: Long = 20_000, pauses: List<Long> = listOf(1, 1, 1, 1),
    ) = AiModelStore(root, archive.catalog(server.url), TestModelArchive.KEY, allowLoopbackHttp = true, stallMs, pauses)

    private fun leftovers() = root.list().orEmpty().filter { it.startsWith(".") }

    private fun failure(store: AiModelStore, mayReconnect: () -> Boolean = { true }) =
        assertThrows(AiModelException::class.java) { runBlocking { store.download(mayReconnect) } }.failure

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
        assertEquals("only the new package stays", listOf(newer.installedDirectory()!!.name), root.list()!!.toList())
        newer.remove()
        assertNull(newer.installedDirectory())
        assertEquals(emptyList<String>(), root.list()!!.toList())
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
            runBlocking { store(next, Server { TestModelReply(next.bytes + ByteArray(2_000_000), length = null) }).download { received = it } }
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
        val root = root.apply { mkdirs(); setWritable(false) }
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
        for (name in listOf("0".repeat(64), ".removing-dead")) File(root, name).apply { mkdirs() }.resolve("model.onnx").writeBytes(ByteArray(1000))
        store.download()
        assertEquals("only the current package stays", listOf(store.installedDirectory()!!.name), root.list()!!.toList())
    }

    @Test
    fun finishingAnUpgradeNeverDownloads() = runBlocking {
        val archive = archive(1)
        val server = Server(archive.bytes)
        val store = store(archive, server)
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
        val store = AiModelStore(root, archive.catalog("http://127.0.0.1:1/model.tar.gz"), TestModelArchive.KEY)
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

    // 接着下

    /** 压不动的内容，压缩包约 400 KB。 */
    private fun large(version: Int) = TestModelArchive(linkedMapOf(
        "manifest.json" to """{"version":$version}""".toByteArray(), "model.onnx" to Random(version).nextBytes(400_000),
    ))

    /** 认得“从第几个字节开始”的服务器会给的回答，发 [bytes] 个字节。 */
    private fun rest(body: ByteArray, from: Int?, bytes: Int = body.size, stall: Boolean = false, shift: Int = 0): TestModelReply {
        val start = from ?: 0
        return TestModelReply(body.copyOfRange(start, minOf(start + bytes, body.size)), if (from == null) 200 else 206, body.size - start,
            from?.let { "bytes ${it + shift}-${body.size - 1}/${body.size}" }, stall)
    }

    /** 先下到 100000 个字节，之后再也连不上。 */
    private fun interrupt(archive: TestModelArchive) {
        val server = Server { if (it == null) rest(archive.bytes, null, 100_000) else null }
        assertEquals(AiModelFailure.NETWORK, failure(store(archive, server)))
        assertEquals("what arrived is kept", 100_000L, store(archive, server).usedBytes())
    }

    private fun assertInstalled(archive: TestModelArchive, root: File = this.root) {
        assertEquals("nothing else stays", listOf(sha256(archive.files.getValue("manifest.json"))), root.list()!!.toList())
        assertArrayEquals(archive.files.getValue("model.onnx"), File(root.listFiles()!!.single(), "model.onnx").readBytes())
    }

    @Test
    fun aBrokenConnectionContinuesByItselfAndNothingIsSentTwice() = runBlocking {
        val archive = large(1)
        var sent = 0
        val server = Server { from -> rest(archive.bytes, from, 50_000).also { sent += it.sent.size } }
        val progress = mutableListOf<Long>()
        store(archive, server).download { progress += it }
        assertInstalled(archive)
        assertEquals(listOf(null) + (50_000 until archive.bytes.size step 50_000), server.requests.toList())
        assertEquals(archive.bytes.size, sent)
        assertEquals("the progress never jumps back", progress.sorted(), progress)
    }

    @Test
    fun aStalledConnectionIsReplacedButASlowOneIsKept() = runBlocking {
        val archive = large(1)
        val stalling = Server { from -> rest(archive.bytes, from, if (from == null) 100_000 else archive.bytes.size, stall = from == null) }
        withTimeout(15_000) { store(archive, stalling, stallMs = 1_500).download() }
        assertInstalled(archive)
        assertEquals(listOf(null, 100_000), stalling.requests.toList())

        val next = large(2)
        // 总时长超过 stallMs（约 2.5 s > 2.0 s），但每 100 ms 都有新字节，单段空闲余量充足，不应因机器忙而误断。
        val slow = Server { TestModelReply(next.bytes, everyMs = 100, chunks = 26) }
        store(next, slow, stallMs = 2_000).download()
        assertInstalled(next)
        assertEquals("longer than stallMs in all, but never silent for long", 1, slow.requests.size)
    }

    @Test
    fun itGivesUpWhenNothingArrivesAnyMoreAndTheNextTryContinues() = runBlocking {
        val archive = large(1)
        val offline = Server { null }
        assertEquals(AiModelFailure.NETWORK, failure(store(archive, offline)))
        assertEquals("no long wait without any network", 3, offline.requests.size)

        val fading = Server { from -> if (from == null || from == 100_000) rest(archive.bytes, from, 100_000) else null }
        assertEquals(AiModelFailure.NETWORK, failure(store(archive, fading)))
        assertEquals(listOf(null, 100_000) + List(4) { 200_000 }, fading.requests.toList())

        val server = Server { rest(archive.bytes, it) }
        val progress = mutableListOf<Long>()
        store(archive, server).download { progress += it }
        assertInstalled(archive)
        assertEquals(listOf<Int?>(200_000), server.requests.toList())
        assertEquals("the progress starts where it stopped", 200_000L, progress.first())
    }

    @Test
    fun itOnlyReconnectsWhenAllowed() {
        val archive = large(1)
        val server = Server { rest(archive.bytes, it, 100_000) }
        assertEquals(AiModelFailure.NETWORK, failure(store(archive, server)) { false })
        assertEquals(1, server.requests.size)
        assertEquals(100_000L, store(archive, server).usedBytes())
    }

    @Test
    fun cancellingAtAnyMomentKeepsWhatArrived() = runBlocking {
        val archive = large(1)
        for (pausing in listOf(false, true)) {
            val start = store(archive, Server(archive.bytes)).usedBytes()
            val server = Server { rest(archive.bytes, it, 100_000, stall = !pausing) }
            val download = async(Dispatchers.Default) { store(archive, server, pauses = listOf(3_600_000L)).download() }
            withTimeout(10_000) { while (store(archive, server).usedBytes() < start + 100_000) delay(10) }
            if (pausing) delay(300)  // 断开之后就在等下一次重接
            download.cancel()
            withTimeout(5_000) { download.join() }
            assertTrue(download.isCancelled)
            assertEquals("pausing: $pausing", start + 100_000, store(archive, server).usedBytes())
            assertEquals(emptyList<String>(), leftovers())
        }
        val server = Server { rest(archive.bytes, it) }
        store(archive, server).download()
        assertInstalled(archive)
        assertEquals(listOf<Int?>(200_000), server.requests.toList())
    }

    @Test
    fun aServerWithoutRangesStartsOver() = runBlocking {
        val archive = large(1)
        interrupt(archive)
        val server = Server(archive.bytes)
        val store = store(archive, server)
        store.download()
        assertInstalled(archive)
        assertEquals(listOf<Int?>(100_000), server.requests.toList())
        store.remove()

        interrupt(archive)
        val broken = Server(archive.bytes, limit = 50_000)
        assertEquals("it never gets further", AiModelFailure.NETWORK, failure(store(archive, broken)))
        assertEquals(50_000L, store(archive, broken).usedBytes())
    }

    /** 每次都从头发、又在不同的地方断开：留着的部分有时变长，但没有一个字节是新的。 */
    @Test
    fun aServerThatKeepsStartingOverIsGivenUpSoon() {
        val archive = large(1)
        for ((name, breaks) in mapOf<String, (Int) -> Int>(
            "back and forth" to { if (it % 2 == 1) 60_000 else 90_000 },
            "a little further each time" to { it * 5_000 },
        )) {
            var request = 0
            // 一直不放弃的话，第 40 次会下完。
            val server = Server { TestModelReply(archive.bytes.copyOf(if (++request < 40) breaks(request) else archive.bytes.size), length = archive.bytes.size) }
            val store = store(archive, server)
            assertEquals(name, AiModelFailure.NETWORK, failure(store))
            assertEquals(name, 5, server.requests.size)
            runBlocking { store.remove() }
        }
    }

    @Test
    fun aRestThatDoesNotFitIsThrownAway() = runBlocking {
        val archive = large(1)
        val body = archive.bytes
        for ((name, reply) in mapOf<String, (Int?) -> TestModelReply>(
            "starts somewhere else" to { rest(body, it, shift = 7) },
            "no range in the answer" to { TestModelReply(body.copyOfRange(it!!, body.size), 206) },
            "not satisfiable" to { TestModelReply(ByteArray(0), 416, range = "bytes */${body.size}") },
            // 不必等内容来了才知道。
            "the wrong length" to { TestModelReply(ByteArray(0), 206, length = body.size, range = "bytes $it-", stall = true) },
            "too short without a length" to { TestModelReply(body.copyOfRange(it!!, body.size - 1), 206, length = null, range = "bytes $it-") },
            "too long without a length" to { TestModelReply(body.copyOfRange(it!!, body.size) + ByteArray(900_000), 206, length = null, range = "bytes $it-") },
            "damaged" to { TestModelReply(body.copyOfRange(it!!, body.size).also { rest -> rest[9]++ }, 206, range = "bytes $it-") },
        )) {
            interrupt(archive)
            val server = Server(reply)
            assertEquals(name, AiModelFailure.DAMAGED, failure(store(archive, server, stallMs = 1_000)))
            assertEquals("$name: asked once", listOf<Int?>(100_000), server.requests.toList())
            assertEquals("$name: nothing stays", emptyList<String>(), root.list()!!.toList())
        }
        val server = Server { rest(body, it) }
        store(archive, server).download()
        assertInstalled(archive)
        assertEquals(listOf<Int?>(null), server.requests.toList())
    }

    @Test
    fun noConnectionStaysOpen() = runBlocking {
        val archive = large(1)
        val server = Server { TestModelReply(archive.bytes, keepOpen = true) }
        store(archive, server).download()
        assertTrue(server.hungUp.await(5, TimeUnit.SECONDS))
    }

    @Test
    fun aServerProblemKeepsThePartAndIsReportedAtOnce() {
        val archive = large(1)
        interrupt(archive)
        for (status in listOf(404, 503)) {
            val server = Server { TestModelReply(ByteArray(0), status) }
            assertEquals("HTTP $status", AiModelFailure.SERVER, failure(store(archive, server)))
            assertEquals(1, server.requests.size)
            assertEquals(100_000L, store(archive, server).usedBytes())
        }
    }

    @Test
    fun aFinishedDownloadIsNotRequestedAgain() = runBlocking {
        val archive = large(1)
        val hanging = Server { TestModelReply(archive.bytes, length = null, stall = true) }
        val download = async(Dispatchers.Default) { store(archive, hanging).download() }
        withTimeout(10_000) { while (store(archive, hanging).usedBytes() < archive.bytes.size) delay(10) }
        download.cancel()
        download.join()
        val server = Server { null }
        store(archive, server).download()
        assertInstalled(archive)
        assertEquals(0, server.requests.size)
    }

    @Test
    fun aPartThatIsNoLongerWantedIsRemoved() = runBlocking {
        val old = large(1)
        val new = large(2)
        interrupt(old)
        store(old, Server(old.bytes)).finishUpgrade()
        assertEquals("still wanted", 100_000L, store(old, Server(old.bytes)).usedBytes())
        store(new, Server(new.bytes)).finishUpgrade()
        assertEquals("the catalog names another package", emptyList<String>(), root.list()!!.toList())

        interrupt(old)
        val server = Server { rest(new.bytes, it, 1000) }
        assertEquals(AiModelFailure.NETWORK, failure(store(new, server)) { false })
        assertEquals("not continued with another package", listOf<Int?>(null), server.requests.toList())
        assertEquals(1000L, store(new, server).usedBytes())
        store(new, server).remove()
        assertEquals("removed with the models", emptyList<String>(), root.list()!!.toList())

        interrupt(old)
        val part = root.listFiles()!!.single()
        part.appendBytes(ByteArray(old.bytes.size))
        val fresh = Server(old.bytes)
        store(old, fresh).download()
        assertEquals("longer than the whole package", listOf<Int?>(null), fresh.requests.toList())
        part.writeBytes(ByteArray(1000))
        store(old, fresh).finishUpgrade()
        assertInstalled(old)
    }

    @Test
    fun theSpaceCheckCountsWhatIsAlreadyThere() {
        val archive = large(1)
        val gigabyte = 1L shl 30
        val size = root.apply { mkdirs() }.usableSpace + 50 * gigabyte
        val server = Server { null }
        val store = AiModelStore(root, archive.catalog(server.url, archiveBytes = size), TestModelArchive.KEY, allowLoopbackHttp = true)
        fun missing() = assertThrows(AiModelException::class.java) { runBlocking { store.download() } }.run { failure to requiredBytes }
        val (failure, required) = missing()
        assertEquals(AiModelFailure.DISK_SPACE, failure)
        assertTrue("$required of $size", required > size)

        // 只占名义大小的空文件，不真的写几十 GB。
        val part = File(root, "partial-${sha256(archive.bytes)}")
        RandomAccessFile(part, "rw").use { it.setLength(10 * gigabyte) }
        assertEquals(AiModelFailure.DISK_SPACE to required - 10 * gigabyte, missing())
        RandomAccessFile(part, "rw").use { it.setLength(size - 1) }
        assertEquals("enough for what is missing", AiModelFailure.NETWORK, missing().first)
    }

    private enum class Luck { FINE, BREAKS, STALLS, SILENT, NO_RANGES, SHIFTED, REFUSED, MISSING, BUSY, TOO_MUCH, DAMAGED }

    /** 每次请求随机出一种情况，还会随时取消。每次下载要么装好，要么说出真正的原因；直到装好为止。 */
    @Test
    fun unluckyDownloadsEndWithTheRightFileOrATrueMessage() = runBlocking {
        val ends = ConcurrentHashMap<String, Int>()
        for (batch in (1..60).chunked(4)) {
            batch.map { seed ->
                async(Dispatchers.IO) {
                    val random = Random(seed)
                    val cancelRandom = Random(seed * 1_000_003)
                    val archive = large(seed)
                    val body = archive.bytes
                    val root = File(folder.root, "unlucky-$seed")
                    fun parts() = root.listFiles { file -> file.name.startsWith("partial-") }.orEmpty()
                    fun kept() = parts().sumOf { it.length() }
                    val seen = CopyOnWriteArrayList<Luck>()
                    val misplaced = CopyOnWriteArrayList<String>()
                    TestModelServer { from ->
                        if (kept() != (from ?: 0).toLong()) misplaced += "asked for $from, kept ${kept()}"
                        val luck = Luck.entries.random(random)
                        seen += luck
                        val bytes = random.nextInt(1, body.size)
                        when (luck) {
                            Luck.FINE -> rest(body, from)
                            Luck.BREAKS -> rest(body, from, bytes)
                            Luck.STALLS -> rest(body, from, bytes, stall = true)
                            Luck.SILENT -> null
                            Luck.NO_RANGES -> TestModelReply(body.copyOf(bytes), length = body.size)
                            Luck.SHIFTED -> rest(body, from, shift = 1)
                            Luck.REFUSED -> TestModelReply(ByteArray(0), 416)
                            Luck.MISSING -> TestModelReply(ByteArray(0), 404)
                            Luck.BUSY -> TestModelReply(ByteArray(0), 503)
                            Luck.TOO_MUCH -> rest(body + ByteArray(99_999), from).run { TestModelReply(sent, status, null, range) }
                            Luck.DAMAGED -> rest(body, from, bytes).also { it.sent[0]++ }
                        }
                    }.use { server ->
                        val store = store(archive, server, root, stallMs = 1_500, pauses = listOf(1, 1))
                        var tries = 0
                        while (store.installedDirectory() == null) {
                            assertTrue("seed $seed never ends", tries++ < 100)
                            seen.clear()
                            // 直接看文件：服务器发出过坏的内容，客户端不一定收到，取消可能更早。
                            val spoiled = parts().any { part -> part.readBytes().let { !it.contentEquals(body.copyOf(it.size)) } }
                            val download = async(Dispatchers.IO) { runCatching { store.download() } }
                            if (cancelRandom.nextInt(5) == 0) {
                                delay(cancelRandom.nextLong(30))
                                download.cancel()
                            }
                            val error = try { download.await().exceptionOrNull() } catch (cancelled: CancellationException) { cancelled }
                            assertTrue("seed $seed: server finished cancelled request", server.awaitIdle())
                            val failure = (error as? AiModelException)?.failure
                            val last = seen.lastOrNull()
                            val honest = when (failure) {
                                null -> error == null || error is CancellationException
                                AiModelFailure.NETWORK -> last in setOf(Luck.BREAKS, Luck.STALLS, Luck.SILENT, Luck.NO_RANGES, Luck.DAMAGED)
                                AiModelFailure.SERVER -> last in setOf(Luck.MISSING, Luck.BUSY, Luck.REFUSED)
                                AiModelFailure.DAMAGED -> spoiled || Luck.DAMAGED in seen || last in setOf(Luck.SHIFTED, Luck.REFUSED, Luck.TOO_MUCH)
                                else -> false
                            }
                            assertTrue("seed $seed: $error after $seen", honest)
                            if (failure == AiModelFailure.DAMAGED) assertEquals("seed $seed", 0L, kept())
                            assertTrue("seed $seed: ${root.list()?.toList()}", root.list().orEmpty().none { it.startsWith(".") })
                            ends.merge(failure?.name ?: if (error == null) "INSTALLED" else "CANCELLED", 1, Int::plus)
                        }
                        assertInstalled(archive, root)
                        assertEquals("seed $seed: only what is missing is asked for", emptyList<String>(), misplaced.toList())
                    }
                }
            }.awaitAll()
        }
        assertEquals("every kind of end was seen: $ends", setOf("INSTALLED", "CANCELLED", "NETWORK", "SERVER", "DAMAGED"), ends.keys)
    }
}
