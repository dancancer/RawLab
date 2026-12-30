package com.rawlab.android.photo

import com.rawlab.android.editor.TestBitmaps
import com.rawlab.android.editor.TestEditorApplication
import com.rawlab.android.editor.render.EditorRenderer
import com.rawlab.android.editor.render.HDRPreviewFrame
import com.rawlab.android.editor.render.RenderCancellation
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.engine.NativeFrame
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.*
import com.rawlab.android.geometry.GeometrySettings
import android.net.TestUri
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.*
import com.rawlab.android.engine.FilmEmulsionSettings
import com.rawlab.android.engine.OpticalDiffusionSettings
import org.junit.Assert.*
import org.junit.Test
import java.io.File
import java.nio.file.Files

class EditedPhotoPreviewTest {
    @Test fun savedDefaultsAndResetHaveNoMarker() {
        assertFalse(EditedPhotoPreviewKey.isEdited(null, PhotoInputKind.RAW, isX3f = false))
        assertFalse(EditedPhotoPreviewKey.isEdited(EditSettings().asNewRaw(), PhotoInputKind.RAW, isX3f = false))
        assertFalse(EditedPhotoPreviewKey.isEdited(EditSettings(exposureMode = 2), PhotoInputKind.RASTER, isX3f = false))
        assertTrue(EditedPhotoPreviewKey.isEdited(EditSettings(exposure = .5f).asNewRaw(), PhotoInputKind.RAW, isX3f = false))
        assertTrue(EditedPhotoPreviewKey.isEdited(EditSettings(geometry = GeometrySettings(quarterTurns = 1)).asNewRaw(), PhotoInputKind.RAW, isX3f = false))
        assertTrue(PhotoEditFilter.EDITED.includes(true))
        assertFalse(PhotoEditFilter.UNEDITED.includes(null))
        assertTrue(PhotoEditFilter.ALL.includes(null))
    }
    @Test fun cacheUsesSourceSettingsResourcesAndSize() {
        val settings = EditSettings(exposure = .5f)
        val key = EditedPhotoPreviewKey.create("source-a", settings, "look-a")
        assertEquals(key, EditedPhotoPreviewKey.create("source-a", settings.copy(), "look-a"))
        assertNotEquals(key, EditedPhotoPreviewKey.create("source-b", settings, "look-a"))
        assertNotEquals(key, EditedPhotoPreviewKey.create("source-a", settings.copy(exposure = 1f), "look-a"))
        assertNotEquals(key, EditedPhotoPreviewKey.create("source-a", settings, "look-b"))
        assertNotEquals(key, EditedPhotoPreviewKey.create("source-a", settings, "look-a", edge = 128))
        val root = Files.createTempDirectory("rawlab-preview-cache").toFile()
        try {
            val cache = EditedPhotoPreviewCache(root, maximumEntries = 2, maximumBytes = 5)
            cache.write(key, jpegBytes(1))
            assertArrayEquals(jpegBytes(1), EditedPhotoPreviewCache(root).read(key))
            val next = EditedPhotoPreviewKey.create("source-b", settings, "look-a")
            cache.write(next, jpegBytes(2))
            assertNull(cache.read(key)); assertNotNull(cache.read(next))
            cache.write(key, ByteArray(10)); assertNull(cache.read(key))
        } finally { root.deleteRecursively() }
    }
    @Test fun cacheKeyTracksEngineAvailabilityOnlyWhenAnalogIsEnabled() {
        val analog = EditSettings(exposure = .5f, opticalDiffusionJson = OpticalDiffusionSettings(enabled = true).toJson())
        assertNotEquals(EditedPhotoPreviewKey.create("s", analog, "r", analogAvailable = true),
            EditedPhotoPreviewKey.create("s", analog, "r", analogAvailable = false))
        val film = EditSettings(filmEmulsionJson = FilmEmulsionSettings(enabled = true).toJson())
        assertNotEquals(EditedPhotoPreviewKey.create("s", film, "r", analogAvailable = true),
            EditedPhotoPreviewKey.create("s", film, "r", analogAvailable = false))
        val plain = EditSettings(exposure = .5f)
        assertEquals(EditedPhotoPreviewKey.create("s", plain, "r", analogAvailable = true),
            EditedPhotoPreviewKey.create("s", plain, "r", analogAvailable = false))
        val dormant = EditSettings(opticalDiffusionJson = OpticalDiffusionSettings(enabled = false, intensity = 1.7).toJson())
        assertEquals(EditedPhotoPreviewKey.create("s", dormant, "r", analogAvailable = true),
            EditedPhotoPreviewKey.create("s", dormant, "r", analogAvailable = false))
    }
    @Test fun cacheUsesLruIndexWithoutReEnumeratingDirectory() {
        val root = Files.createTempDirectory("rawlab-preview-lru").toFile()
        try {
            var listCalls = 0
            var readCalls = 0
            val storage = HashMap<String, ByteArray>()
            val fakeFs = object : PreviewCacheFileSystem {
                override fun listEntries(directory: File): List<PreviewCacheEntry> {
                    listCalls++
                    return emptyList()
                }
                override fun readBytes(file: File): ByteArray? {
                    readCalls++
                    return storage[file.name]
                }
                override fun writeAtomic(directory: File, target: File, data: ByteArray) {
                    storage[target.name] = data
                }
                override fun delete(file: File): Boolean = storage.remove(file.name) != null
            }
            val settings = EditSettings(exposure = .5f)
            val keyA = EditedPhotoPreviewKey.create("source-a", settings, "look-a")
            val keyB = EditedPhotoPreviewKey.create("source-b", settings, "look-a")
            val keyC = EditedPhotoPreviewKey.create("source-c", settings, "look-a")
            val cache = EditedPhotoPreviewCache(root, maximumEntries = 2, maximumBytes = 1024, fileSystem = fakeFs)
            cache.write(keyA, jpegBytes(1))
            cache.write(keyB, jpegBytes(2))
            assertEquals(1, listCalls)
            assertArrayEquals(jpegBytes(1), cache.read(keyA))
            assertEquals(1, readCalls)
            assertNull(cache.read(keyC))
            assertEquals(1, readCalls)
            cache.write(keyC, jpegBytes(3))
            assertEquals(1, listCalls)
            assertNotNull(cache.read(keyA))
            assertNull(cache.read(keyB))
            assertNotNull(cache.read(keyC))
        } finally { root.deleteRecursively() }
    }
    @Test fun sharedCacheKeepsOneIndexAndEvictionBudgetPerDirectory() {
        val root = Files.createTempDirectory("rawlab-preview-shared").toFile()
        try {
            var listCalls = 0
            var readCalls = 0
            val storage = HashMap<String, ByteArray>()
            val fakeFs = object : PreviewCacheFileSystem {
                override fun listEntries(directory: File): List<PreviewCacheEntry> {
                    listCalls++
                    return storage.entries.map { PreviewCacheEntry(it.key.removeSuffix(".preview"), it.value.size.toLong(), 0) }
                }
                override fun readBytes(file: File): ByteArray? {
                    readCalls++
                    return storage[file.name]
                }
                override fun writeAtomic(directory: File, target: File, data: ByteArray) {
                    storage[target.name] = data
                }
                override fun delete(file: File): Boolean = storage.remove(file.name) != null
            }
            val settings = EditSettings(exposure = .5f)
            val keyA = EditedPhotoPreviewKey.create("source-a", settings, "look-a")
            val keyB = EditedPhotoPreviewKey.create("source-b", settings, "look-a")
            val keyC = EditedPhotoPreviewKey.create("source-c", settings, "look-a")
            val editor = EditedPhotoPreviewCache.shared(root, maximumEntries = 2, maximumBytes = 1024, fileSystem = fakeFs)
            val album = EditedPhotoPreviewCache.shared(root, maximumEntries = 2, maximumBytes = 1024, fileSystem = fakeFs)
            assertSame(editor, album)
            album.read(keyC)
            assertEquals(1, listCalls)
            editor.write(keyA, jpegBytes(1))
            assertArrayEquals(jpegBytes(1), album.read(keyA))
            assertEquals(1, readCalls)
            editor.write(keyB, jpegBytes(2))
            album.write(keyC, jpegBytes(3))
            assertEquals(2, storage.size)
            assertNull(album.read(keyA))
            assertNotNull(editor.read(keyC))
        } finally { root.deleteRecursively() }
    }
    @Test fun truncatedJpegReadsAsMissAndIsOverwrittenAfterReRender() {
        val root = Files.createTempDirectory("rawlab-preview-truncated").toFile()
        try {
            val storage = HashMap<String, ByteArray>()
            val fakeFs = object : PreviewCacheFileSystem {
                override fun listEntries(directory: File): List<PreviewCacheEntry> =
                    storage.entries.map { PreviewCacheEntry(it.key.removeSuffix(".preview"), it.value.size.toLong(), 0) }
                override fun readBytes(file: File): ByteArray? = storage[file.name]
                override fun writeAtomic(directory: File, target: File, data: ByteArray) {
                    storage[target.name] = data
                }
                override fun delete(file: File): Boolean = storage.remove(file.name) != null
            }
            val settings = EditSettings(exposure = .5f)
            val key = EditedPhotoPreviewKey.create("source-a", settings, "look-a")
            val fileName = "$key.preview"
            val cache = EditedPhotoPreviewCache.shared(root, fileSystem = fakeFs)
            storage[fileName] = byteArrayOf(0xFF.toByte(), 0xD8.toByte(), 0x11, 0x22, 0xFF.toByte(), 0xDA.toByte(), 0x33)
            assertNull(cache.read(key))
            assertNull(storage[fileName])
            cache.write(key, jpegBytes(9))
            assertArrayEquals(jpegBytes(9), cache.read(key))
        } finally { root.deleteRecursively() }
    }
    @Test fun successfulSaveAndResetNotifyAllStoreInstances() = runBlocking {
        val root = Files.createTempDirectory("rawlab-preview-events").toFile()
        try {
            val store = EditStore(root)
            val changes = async(start = CoroutineStart.UNDISPATCHED) {
                EditStore.changes.filter { it.directory == root.canonicalPath }.take(2).toList()
            }
            val id = PhotoIdentity("photo")
            store.save(id, EditSettings(exposure = 1f))
            EditStore(root).reset(id)
            val result = withTimeout(2000) { changes.await() }
            assertEquals(1f, result[0].state.settings?.exposure)
            assertNull(result[1].state.settings)
        } finally { root.deleteRecursively() }
    }
    @Test fun thumbnailPreviewSkipsNeutralReferenceRenderForSdrAndGeometryEdits() {
        val root = Files.createTempDirectory("rawlab-thumb-sdr").toFile()
        try {
            val app = TestEditorApplication(root)
            val looksDir = File(root, "looks")
            val validator = com.rawlab.android.looks.LookValidator {
                com.rawlab.android.engine.LookValidation(com.rawlab.android.engine.LookFormat.CUBE, 0)
            }
            val storage = PhotoStorage(app, looksDir, lookValidator = validator, bundledFilms = emptyList())
            val cubeFile = File(root, "velvia-test.cube").apply {
                writeText("LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n")
            }
            val managedLook = com.rawlab.android.looks.LookLibrary(looksDir, validator).importLook(cubeFile)
            val sourceFile = File(root, "photo.arw").apply { writeText("raw") }
            val photo = ImportedPhoto(TestUri.of("/1", authority = "photos"), "photo.arw", sourceFile, inputKind = PhotoInputKind.RAW)
            val edits = EditSettings(
                film = managedLook.id,
                exposure = 0.7f,
                geometry = GeometrySettings(cropWidth = 0.8f),
                lens = LensSettings(distortion = true),
            )
            val previewEdges = mutableListOf<Int>()
            val previewLutNames = mutableListOf<String?>()
            var neutralPreviewCalls = 0
            val engine = object : EditorRenderer.RenderEngine {
                override fun setGpuMode(mode: Int) = Unit
                override fun cancellationGeneration(): Long = 0L
                override fun cancelPreview() = Unit
                override fun releaseRasterCache() = Unit
                override fun preview(
                    input: File,
                    lut: File?,
                    settings: EditSettings,
                    edge: Int,
                    interactive: Boolean,
                    inputKind: PhotoInputKind,
                    cancellationGeneration: Long,
                ): NativeFrame {
                    previewEdges += edge
                    previewLutNames += lut?.name
                    if (lut == null && settings.film == "neutral") neutralPreviewCalls++
                    return NativeFrame(edge, edge, TestBitmaps.stub(), 5500f, 0f, NativeProcessor.CPU, IntArray(768))
                }
                override fun sampleHsl(input: File, lut: File?, settings: EditSettings, edge: Int, interactive: Boolean, inputKind: PhotoInputKind, revision: HslTargetRevision, x: Float, y: Float, cancellationGeneration: Long) = error("unused")
                override fun export(input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat, longEdge: Int?, inputKind: PhotoInputKind, cancellationGeneration: Long) = error("unused")
                override fun autoExposure(input: File, settings: EditSettings, inputKind: PhotoInputKind) = error("unused")
                override fun decodeHDRCamera(file: File, info: HDRSourceInfo, edge: Int, cancellationGeneration: Long, camera: HDRCameraDevelopmentSettings, profileDirectory: File?) = error("unused")
                override fun renderHDR(source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int, cancellationGeneration: Long, lookDirectory: File?) = error("unused")
                override fun sampleHDRHsl(source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int, revision: HslTargetRevision, x: Float, y: Float, cancellationGeneration: Long, lookDirectory: File?) = error("unused")
                override fun estimateHDRExposure(source: EditorRenderer.HdrImageHandle, settings: HDRSettings, cancellationGeneration: Long) = error("unused")
                override fun exportProRAW(file: File, info: HDRSourceInfo, edits: EditSettings, output: File, keepHDR: Boolean, edge: Int, cancellationGeneration: Long, lookDirectory: File?) = error("unused")
                override fun close() = Unit
            }
            val renderer = EditorRenderer(storage, { _, _ -> null }, false, engineFactory = { engine })
            val thumbWork = EditedPhotoPreviews.thumbnailPreviewWork(photo, edits)
            assertFalse(thumbWork.includeNeutral)
            assertEquals(EditedPhotoPreviewKey.EDGE, thumbWork.edge)
            val result = renderer.perform(thumbWork, RenderCancellation()) as WorkResult.Preview
            assertEquals(0, neutralPreviewCalls)
            assertEquals(listOf(EditedPhotoPreviewKey.EDGE), previewEdges)
            assertSame(result.pair.result, result.pair.neutral)

            previewEdges.clear()
            renderer.perform(Work.Preview(photo, edits, false, NativeProcessor.AUTO, edge = EditedPhotoPreviewKey.EDGE), RenderCancellation())
            assertTrue("Editor preview must render 1600px neutral reference", neutralPreviewCalls >= 1 && 1600 in previewEdges)
            storage.close()
        } finally { root.deleteRecursively() }
    }

    @Test fun thumbnailPreviewSkipsNeutralReferenceRenderForHdr() {
        val root = Files.createTempDirectory("rawlab-thumb-hdr").toFile()
        try {
            val app = TestEditorApplication(root)
            val storage = PhotoStorage(app, File(root, "looks"), bundledFilms = Film.all.map { it.copy(file = null) })
            val sourceFile = File(root, "photo.jpg").apply { writeText("hdr") }
            val hdrInfo = HDRSourceInfo(
                width = 4000,
                height = 3000,
                orientation = 1,
                container = 1,
                protocol = 1,
                colorDescription = 1,
                contentHeadroom = 2f,
                headroomKind = 1,
                fingerprint = ByteArray(32) { 1 },
            )
            val photo = ImportedPhoto(TestUri.of("/hdr", authority = "photos"), "photo.jpg", sourceFile, inputKind = PhotoInputKind.RASTER, hdrSource = hdrInfo)
            val edits = EditSettings(exposure = 0.5f).withHDRMode(true, sourceIsHDR = true)
            var neutralHdrRenderCalls = 0
            var resultHdrRenderCalls = 0
            val fakeHdrHandle = object : EditorRenderer.HdrImageHandle {
                override val sourceInfo: HDRSourceInfo = hdrInfo
                override val outputNativeWidth: Int = 4000
                override val outputNativeHeight: Int = 3000
                override fun snapshot(): HDRPreviewFrame = HDRPreviewFrame(
                    2, 2, FloatArray(12), FloatArray(12), 2.0f, 2.0f, 4000, 3000,
                    com.rawlab.android.engine.HDRStatistics(IntArray(256), 0, 1f, 4),
                )
                override fun sdrBitmap() = TestBitmaps.stub()
                override fun close() = Unit
            }
            val fakeHdrBridge = object : EditorRenderer.HdrRenderBridge {
                override fun cameraFraming(file: File, info: HDRSourceInfo, processingVersion: Int): HDRSourceInfo = info
                override fun geometrySize(info: HDRSourceInfo, geometry: GeometrySettings): IntArray = intArrayOf(4000, 3000)
                override fun acquireCamera(file: File, info: HDRSourceInfo, edge: Int, camera: HDRCameraDevelopmentSettings?, lensDatabase: File?, decode: () -> EditorRenderer.HdrImageHandle) = error("unused")
                override fun acquireGainMap(file: File, info: HDRSourceInfo, edge: Int) = object : EditorRenderer.HdrSourceHandle {
                    override val image = fakeHdrHandle
                    override fun close() = Unit
                }
                override fun decodeGainMap(file: File, info: HDRSourceInfo, edge: Int) = fakeHdrHandle
                override fun exportJpeg(rendered: EditorRenderer.HdrImageHandle, metadataSource: File?, output: File) = Unit
                override fun exportSdr(rendered: EditorRenderer.HdrImageHandle, metadataSource: File?, output: File, format: Int) = Unit
                override fun clearCache() = Unit
            }
            val engine = object : EditorRenderer.RenderEngine {
                override fun setGpuMode(mode: Int) = Unit
                override fun cancellationGeneration(): Long = 0L
                override fun cancelPreview() = Unit
                override fun releaseRasterCache() = Unit
                override fun preview(input: File, lut: File?, settings: EditSettings, edge: Int, interactive: Boolean, inputKind: PhotoInputKind, cancellationGeneration: Long) = error("unused")
                override fun sampleHsl(input: File, lut: File?, settings: EditSettings, edge: Int, interactive: Boolean, inputKind: PhotoInputKind, revision: HslTargetRevision, x: Float, y: Float, cancellationGeneration: Long) = error("unused")
                override fun export(input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat, longEdge: Int?, inputKind: PhotoInputKind, cancellationGeneration: Long) = error("unused")
                override fun autoExposure(input: File, settings: EditSettings, inputKind: PhotoInputKind) = error("unused")
                override fun decodeHDRCamera(file: File, info: HDRSourceInfo, edge: Int, cancellationGeneration: Long, camera: HDRCameraDevelopmentSettings, profileDirectory: File?) = error("unused")
                override fun renderHDR(source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int, cancellationGeneration: Long, lookDirectory: File?): EditorRenderer.HdrImageHandle {
                    if (lookDirectory == null) neutralHdrRenderCalls++ else resultHdrRenderCalls++
                    return fakeHdrHandle
                }
                override fun sampleHDRHsl(source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int, revision: HslTargetRevision, x: Float, y: Float, cancellationGeneration: Long, lookDirectory: File?) = error("unused")
                override fun estimateHDRExposure(source: EditorRenderer.HdrImageHandle, settings: HDRSettings, cancellationGeneration: Long) = error("unused")
                override fun exportProRAW(file: File, info: HDRSourceInfo, edits: EditSettings, output: File, keepHDR: Boolean, edge: Int, cancellationGeneration: Long, lookDirectory: File?) = error("unused")
                override fun close() = Unit
            }
            val renderer = EditorRenderer(storage, { _, _ -> null }, false, engineFactory = { engine }, hdrBridge = fakeHdrBridge)
            val result = renderer.perform(EditedPhotoPreviews.thumbnailPreviewWork(photo, edits), RenderCancellation()) as WorkResult.Preview
            assertEquals(0, neutralHdrRenderCalls)
            assertEquals(1, resultHdrRenderCalls)
            assertNull(result.pair.hdr)

            renderer.perform(Work.Preview(photo, edits, false, NativeProcessor.AUTO, edge = EditedPhotoPreviewKey.EDGE), RenderCancellation())
            assertEquals(1, neutralHdrRenderCalls)
            assertEquals(2, resultHdrRenderCalls)
            storage.close()
        } finally { root.deleteRecursively() }
    }

    @Test fun acceptRejectsStaleRasterWhiteBalanceAndAcceptsMatchingRasterAndRawAsShot() = runBlocking {
        val root = Files.createTempDirectory("rawlab-preview-raster-wb").toFile()
        try {
            val app = TestEditorApplication(root)
            val store = EditStore(File(app.filesDir, "edits"))
            val rasterFile = File(root, "photo.png").apply { writeText("png") }
            val rawFile = File(root, "photo.dng").apply { writeText("dng") }
            val previews = EditedPhotoPreviews(app)
            try {
                class ReachedCacheWrite : RuntimeException()
                val rasterUri = TestUri.of("/raster-wb", authority = "photos")
                val savedRaster = EditSettings(exposureMode = 2, temperature = 4000f, tint = 18f, customWb = false)
                store.save(PhotoIdentity(rasterUri.toString()), savedRaster)

                var reachedForStale = false
                val stalePhoto = ImportedPhoto(
                    rasterUri, "photo.png", rasterFile, inputKind = PhotoInputKind.RASTER,
                    validateOriginal = { reachedForStale = true; throw ReachedCacheWrite() },
                )
                val staleRendered = EditSettings(exposureMode = 2, temperature = 6500f, tint = 0f, customWb = false)
                runCatching { previews.accept(stalePhoto, staleRendered, TestBitmaps.stub()) }
                    .onFailure { if (it !is ReachedCacheWrite) throw it }
                assertFalse("stale 6500K raster preview must not be accepted for saved 4000K/+18 edit", reachedForStale)

                var reachedForMatching = false
                val matchingPhoto = ImportedPhoto(
                    rasterUri, "photo.png", rasterFile, inputKind = PhotoInputKind.RASTER,
                    validateOriginal = { reachedForMatching = true; throw ReachedCacheWrite() },
                )
                runCatching { previews.accept(matchingPhoto, savedRaster, TestBitmaps.stub()) }
                    .onFailure { if (it !is ReachedCacheWrite) throw it }
                assertTrue("matching 4000K/+18 raster preview must be accepted", reachedForMatching)

                // RAW in as-shot WB mode still normalizes camera temperature/tint metadata differences.
                val rawUri = TestUri.of("/raw-wb", authority = "photos")
                val savedRaw = EditSettings(exposure = 0.5f, temperature = 6500f, tint = 0f, customWb = false)
                store.save(PhotoIdentity(rawUri.toString()), savedRaw)
                var reachedForRaw = false
                val rawPhoto = ImportedPhoto(
                    rawUri, "photo.dng", rawFile, inputKind = PhotoInputKind.RAW,
                    validateOriginal = { reachedForRaw = true; throw ReachedCacheWrite() },
                )
                val renderedRaw = EditSettings(exposure = 0.5f, temperature = 5200f, tint = 8f, customWb = false)
                runCatching { previews.accept(rawPhoto, renderedRaw, TestBitmaps.stub()) }
                    .onFailure { if (it !is ReachedCacheWrite) throw it }
                assertTrue("RAW preview with resolved as-shot WB metadata must still be accepted", reachedForRaw)
            } finally {
                previews.close()
            }
        } finally { root.deleteRecursively() }
    }

    private fun jpegBytes(body: Int): ByteArray =
        byteArrayOf(0xFF.toByte(), 0xD8.toByte(), body.toByte(), 0xFF.toByte(), 0xD9.toByte())
}
