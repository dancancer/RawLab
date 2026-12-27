package com.rawlab.android.photo

import java.io.ByteArrayInputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Test

class SystemPhotoStoreTest {
    @Test fun sharedBytesHaveAStablePrivateIdentityAcrossNamesAndStoreInstances() {
        val root = Files.createTempDirectory("rawlab-system-photo").toFile()
        try {
            val bytes = byteArrayOf(-119, 80, 78, 71, 13, 10, 26, 10, 1, 2, 3)
            val first = SystemPhotoStore.retain(root, ByteArrayInputStream(bytes), "../../one.png", "image/png")
            val reopened = SystemPhotoStore.retain(root, ByteArrayInputStream(bytes), "renamed.bin", "application/octet-stream")
            assertEquals(first, reopened)
            assertEquals(root.canonicalFile, first.parentFile!!.canonicalFile)
            assertArrayEquals(bytes, reopened.readBytes())
            assertEquals("one.png", SystemPhotoStore.originalName(reopened))
            first.writeText("changed source")
            assertThrows(IOException::class.java) { SystemPhotoStore.validate(first) }
            assertThrows(IOException::class.java) {
                SystemPhotoStore.retain(root, ByteArrayInputStream(bytes), "one.png", "image/png")
            }
        } finally { root.deleteRecursively() }
    }
    @Test fun octetStreamUsesSupportedSuffixOrContentWithoutAdmittingGifOrTiff() {
        val root = Files.createTempDirectory("rawlab-system-kinds").toFile()
        try {
            val x3f = SystemPhotoStore.retain(root, ByteArrayInputStream("FOVb-source".toByteArray()), "unknown.bin", "application/octet-stream")
            assertEquals("x3f", x3f.extension)
            val tiffRaw = byteArrayOf(73, 73, 42, 0, 8, 0, 0, 0, 1, 2, 3)
            val raw = SystemPhotoStore.retain(root, ByteArrayInputStream(tiffRaw), "camera.NEF", "application/octet-stream")
            assertEquals("raw", raw.extension)
            assertThrows(IOException::class.java) {
                SystemPhotoStore.retain(root, ByteArrayInputStream("camera data".toByteArray()), "camera.NEF", "application/octet-stream")
            }
            for (name in listOf("animation.gif", "scan.tiff")) assertThrows(IOException::class.java) {
                SystemPhotoStore.retain(root, ByteArrayInputStream("unsupported".toByteArray()), name, "application/octet-stream")
            }
        } finally { root.deleteRecursively() }
    }

    @Test fun unknownContentIsRejectedBeforeTheWholeInputIsRead() {
        val root = Files.createTempDirectory("rawlab-system-header").toFile()
        try {
            val total = 1_000_000
            var read = 0
            val input = object : InputStream() {
                override fun read(buffer: ByteArray, offset: Int, length: Int): Int {
                    if (read == total) return -1
                    val count = minOf(length, total - read)
                    java.util.Arrays.fill(buffer, offset, offset + count, 7)
                    read += count
                    return count
                }
                override fun read(): Int = if (read == total) -1 else { read++; 7 }
            }
            assertThrows(IOException::class.java) {
                SystemPhotoStore.retain(root, input, "unknown.bin", "application/octet-stream")
            }
            assertTrue("unknown input was copied in full: $read bytes", read < total)
        } finally { root.deleteRecursively() }
    }

    @Test fun rawContainerHeadersAreRecognizedOnlyWithTheirRawNames() {
        val root = Files.createTempDirectory("rawlab-system-raw-headers").toFile()
        try {
            val headers = listOf(
                "photo.ORF" to "IIRO".toByteArray(),
                "photo.RW2" to byteArrayOf(73, 73, 85, 0),
                "photo.MRW" to byteArrayOf(0, 77, 82, 77),
                "photo.RAF" to "FUJIFILMCCD-RAW".toByteArray(),
                "photo.CR3" to byteArrayOf(0, 0, 0, 0, 102, 116, 121, 112, 99, 114, 120, 32),
                "photo.CRW" to byteArrayOf(73, 73, 26, 0, 0, 0, 72, 69, 65, 80, 67, 67, 68, 82),
            )
            headers.forEach { (name, header) ->
                val file = SystemPhotoStore.retain(root, ByteArrayInputStream(header + byteArrayOf(1)), name, "application/octet-stream")
                assertEquals("raw", file.extension)
            }
        } finally { root.deleteRecursively() }
    }

    @Test fun successfulCopyUsesSeparateTemporaryDirectoryAndStartupRemovesOwnedParts() {
        val store = Files.createTempDirectory("rawlab-system-store").toFile()
        val temporary = Files.createTempDirectory("rawlab-system-cache").toFile()
        try {
            val bytes = byteArrayOf(-1, -40, -1, 1, 2, 3)
            val file = SystemPhotoStore.retain(store, ByteArrayInputStream(bytes), "photo.jpg", "image/jpeg", temporary)
            assertEquals(store.canonicalFile, file.parentFile!!.canonicalFile)
            assertTrue(temporary.listFiles().orEmpty().isEmpty())
            val hash = "a".repeat(64)
            File(temporary, "raw-left.input").writeText("stale")
            File(store, "raw-old.input").writeText("stale")
            File(store, "raw-old.x3f").writeText("stale")
            File(store, ".$hash.jpg.part").writeText("stale")
            File(store, ".$hash.tif.part").writeText("stale")
            File(store, ".$hash.name.part").writeText("stale")
            File(store, "keep.txt").writeText("keep")
            SystemPhotoStore.cleanupTemporary(temporary, store)
            assertTrue(temporary.listFiles().orEmpty().none { it.name == "raw-left.input" })
            assertTrue(store.listFiles().orEmpty().none { it.name == "raw-old.input" || it.name == "raw-old.x3f" })
            assertTrue(store.listFiles().orEmpty().none {
                it.name == ".$hash.jpg.part" || it.name == ".$hash.tif.part" || it.name == ".$hash.name.part"
            })
            assertTrue(File(store, "keep.txt").isFile)
        } finally {
            store.deleteRecursively()
            temporary.deleteRecursively()
        }
    }

    @Test fun declaredInputLargerThanOneGiBIsRejectedBeforeCopy() {
        val root = Files.createTempDirectory("rawlab-system-limit").toFile()
        try {
            val jpeg = byteArrayOf(-1, -40, -1, 1)
            assertThrows(SystemPhotoTooLarge::class.java) {
                SystemPhotoStore.retain(root, ByteArrayInputStream(jpeg), "photo.jpg", "image/jpeg",
                    expectedBytes = SystemPhotoStore.MAX_BYTES + 1)
            }
            assertTrue(root.listFiles().orEmpty().isEmpty())
        } finally { root.deleteRecursively() }
    }
    @Test fun failedProvidersAndEmptyInputLeaveNoPartialSnapshot() {
        val root = Files.createTempDirectory("rawlab-system-failure").toFile()
        try {
            assertThrows(IOException::class.java) { SystemPhotoStore.retain(root, ByteArrayInputStream(byteArrayOf()), "empty.png", "image/png") }
            val broken = object : InputStream() { override fun read(): Int = throw IOException("grant revoked") }
            assertThrows(IOException::class.java) { SystemPhotoStore.retain(root, broken, "photo.jpg", "image/jpeg") }
            assertEquals(0, root.listFiles()!!.size)
        } finally { root.deleteRecursively() }
    }

    @Test fun clearRetainedCopiesDeletesAllOwnedCopiesWithExactCountsWhilePreservingOtherFilesAndSubdirectories() {
        val workspace = Files.createTempDirectory("rawlab-system-clear").toFile()
        try {
            val store = File(workspace, "system-photos")
            val missing = File(workspace, "never-created")
            assertEquals(RetainedCopiesSummary(0, 0L), SystemPhotoStore.inspectRetainedCopies(missing))
            assertEquals(RetainedCopiesSummary(0, 0L), SystemPhotoStore.clearRetainedCopies(missing))
            assertFalse(missing.exists())

            val jpeg = SystemPhotoStore.retain(store, ByteArrayInputStream(byteArrayOf(-1, -40, -1, 10, 20, 30, 40)), "first.jpg", "image/jpeg")
            val png = SystemPhotoStore.retain(store, ByteArrayInputStream(byteArrayOf(-119, 80, 78, 71, 13, 10, 26, 10, 5, 6)), "second.png", "image/png")
            val x3f = SystemPhotoStore.retain(store, ByteArrayInputStream("FOVb-payload".toByteArray()), "third.x3f", "application/octet-stream")
            val raw = SystemPhotoStore.retain(store, ByteArrayInputStream("FUJIFILMCCD-RAW-payload".toByteArray()), "fourth.RAF", "application/octet-stream")
            val heicHeader = byteArrayOf(0, 0, 0, 16) + "ftypheic".toByteArray() + byteArrayOf(1, 2, 3, 4)
            val heic = SystemPhotoStore.retain(store, ByteArrayInputStream(heicHeader), "fifth.heic", "image/heic")
            val tifBytes = byteArrayOf(73, 73, 42, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0)
            val tif = SystemPhotoStore.retain(store, ByteArrayInputStream(tifBytes), "sixth.tif", "image/tiff")
            val upperHash = "A1B2C3D4".repeat(8)
            val upperCopy = File(store, "$upperHash.jpg").apply { writeBytes(byteArrayOf(-1, -40, -1, 99)) }
            val upperName = File(store, "$upperHash.name").apply { writeText("upper.jpg") }

            val ownedFiles = listOf(
                jpeg, File(store, "${jpeg.nameWithoutExtension}.name"),
                png, File(store, "${png.nameWithoutExtension}.name"),
                x3f, File(store, "${x3f.nameWithoutExtension}.name"),
                raw, File(store, "${raw.nameWithoutExtension}.name"),
                heic, File(store, "${heic.nameWithoutExtension}.name"),
                tif, File(store, "${tif.nameWithoutExtension}.name"),
                upperCopy, upperName,
            )
            ownedFiles.forEach { assertTrue("expected owned file: ${it.name}", it.isFile) }
            val expectedBytes = ownedFiles.sumOf { it.length() }

            val keepTxt = File(store, "keep.txt").apply { writeText("unrelated note") }
            val rawTemp = File(store, "raw-staging.input").apply { writeText("staging") }
            val partPhoto = File(store, ".${"a".repeat(64)}.jpg.part").apply { writeText("partial-photo") }
            val partName = File(store, ".${"a".repeat(64)}.name.part").apply { writeText("partial-name") }
            val hexWrongExt = File(store, "${"b".repeat(64)}.txt").apply { writeText("not-a-photo-copy") }
            val shortHex = File(store, "${"c".repeat(63)}.jpg").apply { writeText("short-hash") }
            val externalTarget = File(workspace, "external.jpg").apply { writeText("outside-store") }
            val symlinkInStore = File(store, "${"d".repeat(64)}.jpg")
            Files.createSymbolicLink(symlinkInStore.toPath(), externalTarget.toPath())

            val nestedDir = File(store, "nested").apply { mkdirs() }
            val nestedCopyNamedFile = File(nestedDir, "${"e".repeat(64)}.jpg").apply { writeText("nested-file") }
            val nestedNameFile = File(nestedDir, "${"e".repeat(64)}.name").apply { writeText("nested.jpg") }
            val copyNamedSubdir = File(store, "${"f".repeat(64)}.jpg").apply { mkdirs() }
            val insideCopyNamedSubdir = File(copyNamedSubdir, "marker.txt").apply { writeText("dir-not-file") }

            assertEquals(RetainedCopiesSummary(ownedFiles.size, expectedBytes), SystemPhotoStore.inspectRetainedCopies(store))

            val cleared = SystemPhotoStore.clearRetainedCopies(store)
            assertEquals(RetainedCopiesSummary(ownedFiles.size, expectedBytes), cleared)
            ownedFiles.forEach { assertFalse("owned file should be deleted: ${it.name}", it.exists()) }
            assertTrue(store.isDirectory)

            assertTrue(keepTxt.isFile)
            assertTrue(rawTemp.isFile)
            assertTrue(partPhoto.isFile)
            assertTrue(partName.isFile)
            assertTrue(hexWrongExt.isFile)
            assertTrue(shortHex.isFile)
            assertTrue(Files.isSymbolicLink(symlinkInStore.toPath()))
            assertEquals("outside-store", externalTarget.readText())
            assertTrue(nestedDir.isDirectory)
            assertEquals("nested-file", nestedCopyNamedFile.readText())
            assertEquals("nested.jpg", nestedNameFile.readText())
            assertTrue(copyNamedSubdir.isDirectory)
            assertEquals("dir-not-file", insideCopyNamedSubdir.readText())

            assertEquals(RetainedCopiesSummary(0, 0L), SystemPhotoStore.inspectRetainedCopies(store))
            assertEquals(RetainedCopiesSummary(0, 0L), SystemPhotoStore.clearRetainedCopies(store))
        } finally {
            workspace.deleteRecursively()
        }
    }

    @Test fun invalidStoreTargetReportsFailureInsteadOfReturningZero() {
        val workspace = Files.createTempDirectory("rawlab-system-invalid-target").toFile()
        try {
            val notADirectory = File(workspace, "system-photos").apply { writeText("corrupt") }
            assertThrows(IOException::class.java) { SystemPhotoStore.inspectRetainedCopies(notADirectory) }
            assertThrows(IOException::class.java) { SystemPhotoStore.clearRetainedCopies(notADirectory) }
        } finally {
            workspace.deleteRecursively()
        }
    }

    @Test fun r1_a1_concurrentRetain128KiBJpegAndRunStartupCleanupPreservesRetainedFile() {
        val workspace = Files.createTempDirectory("rawlab-a1-repro").toFile()
        try {
            val files = File(workspace, "files").apply { mkdirs() }
            val cache = File(workspace, "cache").apply { mkdirs() }
            val storeDir = File(files, "system-photos").apply { mkdirs() }
            val tempDir = File(cache, "system-photo-imports").apply { mkdirs() }
            val jpeg128KiB = byteArrayOf(-1, -40, -1, -32) + ByteArray(128 * 1024 - 4) { (it % 251).toByte() }
            val retainWriting = java.util.concurrent.CountDownLatch(1)
            val cleanupEntered = java.util.concurrent.CountDownLatch(1)
            val cleanupErrors = java.util.concurrent.CopyOnWriteArrayList<Throwable>()
            val stopCleanup = java.util.concurrent.atomic.AtomicBoolean(false)
            val cleanupRuns = java.util.concurrent.atomic.AtomicInteger(0)
            val cleanupThread = Thread({
                if (!retainWriting.await(10, java.util.concurrent.TimeUnit.SECONDS)) return@Thread
                cleanupEntered.countDown()
                while (!stopCleanup.get() || cleanupRuns.get() == 0) {
                    try {
                        com.rawlab.android.runStartupCleanup(files, cache)
                        cleanupRuns.incrementAndGet()
                    } catch (t: Throwable) {
                        cleanupErrors += t
                        break
                    }
                }
            }, "test-a1-cleanup").apply { start() }
            val reads = java.util.concurrent.atomic.AtomicInteger(0)
            val slowStream = object : ByteArrayInputStream(jpeg128KiB) {
                override fun read(b: ByteArray, off: Int, len: Int): Int {
                    val read = super.read(b, off, minOf(len, 8192))
                    // 第 2 次读取时 WorkingCopy.import 已在 tempDir 建好临时文件；放行清理线程并等到它跑过未加锁的清理阶段。
                    if (read > 0 && reads.incrementAndGet() == 2) {
                        retainWriting.countDown()
                        assertTrue("cleanup thread did not start during retain",
                            cleanupEntered.await(10, java.util.concurrent.TimeUnit.SECONDS))
                        val deadline = System.nanoTime() + java.util.concurrent.TimeUnit.SECONDS.toNanos(5)
                        while (cleanupThread.state != Thread.State.BLOCKED && cleanupRuns.get() == 0 &&
                            cleanupErrors.isEmpty() && System.nanoTime() < deadline) {
                            Thread.yield()
                        }
                    }
                    return read
                }
            }
            val retained = try {
                SystemPhotoStore.retain(storeDir, slowStream, "coldstart.jpg", "image/jpeg", temporaryDirectory = tempDir)
            } finally {
                stopCleanup.set(true)
                retainWriting.countDown()
                cleanupThread.join(10_000)
            }
            assertFalse("cleanup thread did not exit", cleanupThread.isAlive)
            assertTrue("cleanup thread must run during retain, ran ${cleanupRuns.get()}", cleanupRuns.get() > 0)
            assertTrue("Unexpected cleanup error: $cleanupErrors", cleanupErrors.isEmpty())
            assertTrue(retained.isFile)
            assertEquals(jpeg128KiB.size.toLong(), retained.length())
            SystemPhotoStore.validate(retained)
        } finally {
            workspace.deleteRecursively()
        }
    }

    @Test fun oemMislabeledRawMimeExtensionlessDngAndTranscodedRawPreviewAreRetainedSafely() {
        val root = Files.createTempDirectory("rawlab-system-oem-raw").toFile()
        try {
            val tiffBody = byteArrayOf(73, 73, 42, 0, 8, 0, 0, 0, 1, 2, 3, 4)
            val pentaxDng = SystemPhotoStore.retain(root, ByteArrayInputStream(tiffBody), "IMGP0236.DNG", "image/jpeg")
            assertEquals("raw", pentaxDng.extension)

            val pentaxPef = SystemPhotoStore.retain(root, ByteArrayInputStream(tiffBody + byteArrayOf(5)), "IMGP8550.PEF", "image/jpeg")
            assertEquals("raw", pentaxPef.extension)

            val rw2Body = byteArrayOf(73, 73, 85, 0, 9, 8, 7, 6)
            val g9Rw2 = SystemPhotoStore.retain(root, ByteArrayInputStream(rw2Body), "P1000951.RW2", "image/x-panasonic-raw")
            assertEquals("raw", g9Rw2.extension)
            val g9Rw2JpegMime = SystemPhotoStore.retain(root, ByteArrayInputStream(rw2Body + byteArrayOf(1)), "P1000475.RW2", "image/jpeg")
            assertEquals("raw", g9Rw2JpegMime.extension)

            val extensionlessDngBytes = byteArrayOf(
                73, 73, 42, 0, 8, 0, 0, 0,
                1, 0,
                0x12, 0xC6.toByte(), 1, 0,
                4, 0, 0, 0,
                1, 4, 0, 0,
                0, 0, 0, 0,
            )
            val noExtDng = SystemPhotoStore.retain(root, ByteArrayInputStream(extensionlessDngBytes), "10009876", "application/octet-stream")
            assertEquals("raw", noExtDng.extension)

            val retainedTiff = SystemPhotoStore.retain(root, ByteArrayInputStream(tiffBody + byteArrayOf(7)), "scan.tiff", "image/tiff")
            assertEquals("tif", retainedTiff.extension)
            assertEquals("scan.tiff", SystemPhotoStore.originalName(retainedTiff))

            assertThrows(UnsupportedSystemPhoto::class.java) {
                SystemPhotoStore.retain(root, ByteArrayInputStream(tiffBody + byteArrayOf(9)), "unknown.bin", "application/octet-stream")
            }

            val jpegBody = byteArrayOf(-1, -40, -1, -32, 0, 16, 74, 70, 73, 70)
            val transcoded = SystemPhotoStore.retain(root, ByteArrayInputStream(jpegBody), "IMGP0236.DNG", "application/octet-stream")
            assertEquals("jpg", transcoded.extension)

            val hifMsf1 = byteArrayOf(0, 0, 0, 20) + "ftypmsf1".toByteArray() + byteArrayOf(0, 0, 0, 0)
            val retainedHif = SystemPhotoStore.retain(root, ByteArrayInputStream(hifMsf1), "DSC00001.HIF", "application/octet-stream")
            assertEquals("heic", retainedHif.extension)
            assertEquals("DSC00001.HIF", SystemPhotoStore.originalName(retainedHif))

            val eofIfdOffset = 100_000
            fun buildEofTiffBytes(includeDng: Boolean, seed: Byte): ByteArray {
                val buf = java.nio.ByteBuffer.allocate(eofIfdOffset + 18).order(java.nio.ByteOrder.LITTLE_ENDIAN)
                buf.put('I'.code.toByte()).put('I'.code.toByte()).putShort(42).putInt(eofIfdOffset)
                buf.put(8, seed)
                buf.position(eofIfdOffset)
                buf.putShort(1)
                buf.putShort((if (includeDng) 0xC612 else 0x0100).toShort())
                buf.putShort(1).putInt(4).put(byteArrayOf(1, 4, 0, 0)).putInt(0)
                return buf.array()
            }

            val eofExtensionlessDng = SystemPhotoStore.retain(
                root, ByteArrayInputStream(buildEofTiffBytes(includeDng = true, seed = 1)),
                "10008888", "application/octet-stream"
            )
            assertEquals("raw", eofExtensionlessDng.extension)

            val eofDngNamedTif = SystemPhotoStore.retain(
                root, ByteArrayInputStream(buildEofTiffBytes(includeDng = true, seed = 2)),
                "misnamed.tif", "image/tiff"
            )
            assertEquals("raw", eofDngNamedTif.extension)

            val eofScannerTiff = SystemPhotoStore.retain(
                root, ByteArrayInputStream(buildEofTiffBytes(includeDng = false, seed = 3)),
                "000122090009.tif", "image/tiff"
            )
            assertEquals("tif", eofScannerTiff.extension)

            val eofXTiffMime = SystemPhotoStore.retain(
                root, ByteArrayInputStream(buildEofTiffBytes(includeDng = false, seed = 4)),
                "10007777", "image/x-tiff"
            )
            assertEquals("tif", eofXTiffMime.extension)
        } finally {
            root.deleteRecursively()
        }
    }
}
