package com.rawlab.android.photo

import com.rawlab.android.format.ExportFormat
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.io.IOException
import java.nio.file.Files

class MediaStoreTiffFallbackTest {
    private class FakeAlbumMediaStore(
        private val insertErrorOnImages: (() -> Throwable)? = null,
        private val returnNullOnImages: Boolean = false,
        private val writeError: IOException? = null,
    ) : AlbumMediaStore<String> {
        val insertedCalls = mutableListOf<InsertCall>()
        val written = mutableMapOf<String, ByteArray>()
        val clearedPending = mutableSetOf<String>()
        val deleted = mutableListOf<String>()
        private val existingByCollection = mutableMapOf<AlbumMediaCollection, Set<String>>()
        private var nextId = 1

        data class InsertCall(
            val collection: AlbumMediaCollection,
            val displayName: String,
            val mimeType: String,
            val relativePath: String,
        )

        fun seedExisting(collection: AlbumMediaCollection, vararg names: String) {
            existingByCollection[collection] = names.map { it.lowercase() }.toSet()
        }

        override fun queryDisplayNames(collection: AlbumMediaCollection, relativePathPrefix: String): Set<String> =
            existingByCollection[collection].orEmpty()

        override fun insertPending(
            collection: AlbumMediaCollection,
            displayName: String,
            mimeType: String,
            relativePath: String,
        ): String? {
            insertedCalls += InsertCall(collection, displayName, mimeType, relativePath)
            if (collection == AlbumMediaCollection.IMAGES) {
                insertErrorOnImages?.let { throw it() }
                if (returnNullOnImages) return null
            }
            return "${collection.name.lowercase()}-${nextId++}"
        }

        override fun writeFile(handle: String, source: File) {
            writeError?.let { throw it }
            written[handle] = source.readBytes()
        }

        override fun clearPending(handle: String): Boolean {
            clearedPending += handle
            return true
        }

        override fun delete(handle: String): Int {
            deleted += handle
            return 1
        }
    }

    @Test
    fun tiffSavesToImagesCollectionWhenSupported() {
        val dir = Files.createTempDirectory("rawlab-ms-tiff").toFile()
        try {
            val payload = File(dir, "sample.tif").apply { writeBytes(byteArrayOf(0x49, 0x49, 0x2A, 0x00)) }
            val store = FakeAlbumMediaStore().apply {
                seedExisting(AlbumMediaCollection.IMAGES, "shot.tif")
            }

            val handle = saveAlbumToMediaStore(
                store = store,
                file = payload,
                format = ExportFormat.TIFF,
                outputName = "shot.tif",
                picturesDirectory = "Pictures",
                downloadsDirectory = "Download",
            )

            assertEquals("images-1", handle)
            assertEquals(1, store.insertedCalls.size)
            val call = store.insertedCalls.single()
            assertEquals(AlbumMediaCollection.IMAGES, call.collection)
            assertEquals("shot-2.tif", call.displayName)
            assertEquals("image/tiff", call.mimeType)
            assertEquals("Pictures/RawLab", call.relativePath)
            assertTrue(handle in store.clearedPending)
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun tiffFallsBackToDownloadsWhenImagesCollectionRejectsOrReturnsNull() {
        val dir = Files.createTempDirectory("rawlab-ms-fallback").toFile()
        try {
            val payload = File(dir, "sample.tif").apply { writeBytes(byteArrayOf(1, 2, 3, 4)) }
            for (store in listOf(
                FakeAlbumMediaStore(insertErrorOnImages = { IllegalArgumentException("image/tiff unsupported") }),
                FakeAlbumMediaStore(insertErrorOnImages = { UnsupportedOperationException("mime rejected") }),
                FakeAlbumMediaStore(returnNullOnImages = true),
            )) {
                val handle = saveAlbumToMediaStore(
                    store = store,
                    file = payload,
                    format = ExportFormat.TIFF,
                    outputName = "shot.tif",
                    picturesDirectory = "Pictures",
                    downloadsDirectory = "Download",
                )
                assertEquals("downloads-1", handle)
                assertEquals(2, store.insertedCalls.size)
                assertEquals(AlbumMediaCollection.IMAGES, store.insertedCalls[0].collection)
                assertEquals(AlbumMediaCollection.DOWNLOADS, store.insertedCalls[1].collection)
                assertEquals("image/tiff", store.insertedCalls[1].mimeType)
                assertEquals("Download/RawLab", store.insertedCalls[1].relativePath)
                assertTrue(handle in store.clearedPending)
            }
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun jpegDoesNotFallbackToDownloadsAndWriteFailureDeletesPendingRow() {
        val dir = Files.createTempDirectory("rawlab-ms-fail").toFile()
        try {
            val payload = File(dir, "sample.jpg").apply { writeBytes(byteArrayOf(1, 2, 3)) }
            val rejectStore = FakeAlbumMediaStore(insertErrorOnImages = { IllegalArgumentException("bad") })
            assertThrows(IllegalArgumentException::class.java) {
                saveAlbumToMediaStore(
                    store = rejectStore,
                    file = payload,
                    format = ExportFormat.JPEG,
                    outputName = "shot.jpg",
                    picturesDirectory = "Pictures",
                    downloadsDirectory = "Download",
                )
            }
            assertEquals(1, rejectStore.insertedCalls.size)

            val tiffPayload = File(dir, "sample.tif").apply { writeBytes(byteArrayOf(5, 6, 7)) }
            val failingWriteStore = FakeAlbumMediaStore(
                returnNullOnImages = true,
                writeError = IOException("disk full"),
            )
            assertThrows(IOException::class.java) {
                saveAlbumToMediaStore(
                    store = failingWriteStore,
                    file = tiffPayload,
                    format = ExportFormat.TIFF,
                    outputName = "shot.tif",
                    picturesDirectory = "Pictures",
                    downloadsDirectory = "Download",
                )
            }
            assertEquals(listOf("downloads-1"), failingWriteStore.deleted)
        } finally {
            dir.deleteRecursively()
        }
    }
}
