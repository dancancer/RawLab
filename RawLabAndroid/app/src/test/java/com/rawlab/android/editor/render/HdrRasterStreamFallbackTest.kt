package com.rawlab.android.editor.render

import android.net.TestUri
import com.rawlab.android.editor.TestEditorApplication
import com.rawlab.android.engine.HDRProcessingException
import com.rawlab.android.engine.HDRProgressListener
import com.rawlab.android.engine.LookFormat
import com.rawlab.android.engine.LookValidation
import com.rawlab.android.engine.NativeFrame
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.looks.LookValidator
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRMode
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.HslTargetSample
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files

class HdrRasterStreamFallbackTest {
    private class StreamFallbackInvoked : RuntimeException("stream fallback invoked")

    private data class ExportOutcome(
        val cacheClears: Int,
        val streamCalls: Int,
        val keptHdr: Boolean?,
        val error: Throwable?,
    )

    private fun runRasterHdrExport(
        decodeFailure: Throwable,
        streamFailure: Throwable? = null,
    ): ExportOutcome {
        val root = Files.createTempDirectory("rawlab-h3-raster-stream-fallback").toFile()
        try {
            val app = TestEditorApplication(root)
            val storage = PhotoStorage(
                app,
                File(root, "looks"),
                lookValidator = LookValidator { LookValidation(LookFormat.CUBE, 0) },
                bundledFilms = emptyList(),
            )
            val sourceFile = File(root, "hdr-source.jpg").apply { writeBytes(byteArrayOf(0xFF.toByte(), 0xD8.toByte())) }
            val hdrInfo = HDRSourceInfo(
                width = 4000,
                height = 3000,
                orientation = 1,
                container = 1,
                protocol = 1,
                colorDescription = 1,
                contentHeadroom = 3.0f,
                headroomKind = 1,
                fingerprint = ByteArray(32) { 7 },
            )
            val photo = ImportedPhoto(
                uri = TestUri.of("/sources/hdr-source.jpg", authority = "photos"),
                name = "hdr-source.jpg",
                file = sourceFile,
                inputKind = PhotoInputKind.RASTER,
                hdrSource = hdrInfo,
            )
            val edits = EditSettings(hdr = HDRSettings(mode = HDRMode.HDR))
            var cacheClears = 0
            var cacheClearsAtDecode = 0
            var streamCalls = 0
            var keptHdr: Boolean? = null
            val hdrBridge = object : EditorRenderer.HdrRenderBridge {
                override fun cameraFraming(file: File, info: HDRSourceInfo, processingVersion: Int) = info
                override fun geometrySize(info: HDRSourceInfo, geometry: GeometrySettings) = intArrayOf(info.width, info.height)
                override fun acquireCamera(
                    file: File, info: HDRSourceInfo, edge: Int,
                    camera: HDRCameraDevelopmentSettings?, lensDatabase: File?,
                    decode: () -> EditorRenderer.HdrImageHandle,
                ) = error("unused")
                override fun acquireGainMap(file: File, info: HDRSourceInfo, edge: Int) = error("unused")
                override fun decodeGainMap(file: File, info: HDRSourceInfo, edge: Int): EditorRenderer.HdrImageHandle {
                    cacheClearsAtDecode = cacheClears
                    throw decodeFailure
                }
                override fun exportJpeg(rendered: EditorRenderer.HdrImageHandle, metadataSource: File?, output: File) = error("unused")
                override fun exportSdr(rendered: EditorRenderer.HdrImageHandle, metadataSource: File?, output: File, format: Int) = error("unused")
                override fun clearCache() { cacheClears++ }
            }
            val engine = object : EditorRenderer.RenderEngine {
                override fun setGpuMode(mode: Int) = Unit
                override fun cancellationGeneration(): Long = 1L
                override fun cancelPreview() = Unit
                override fun releaseRasterCache() = Unit
                override fun preview(
                    input: File, lut: File?, settings: EditSettings, edge: Int,
                    interactive: Boolean, inputKind: PhotoInputKind, cancellationGeneration: Long,
                ): NativeFrame = error("unused")
                override fun sampleHsl(
                    input: File, lut: File?, settings: EditSettings, edge: Int, interactive: Boolean,
                    inputKind: PhotoInputKind, revision: HslTargetRevision, x: Float, y: Float, cancellationGeneration: Long,
                ): HslTargetSample = error("unused")
                override fun export(
                    input: File, lut: File?, settings: EditSettings, output: File, format: ExportFormat,
                    longEdge: Int?, inputKind: PhotoInputKind, cancellationGeneration: Long,
                ): Int = error("unused")
                override fun autoExposure(input: File, settings: EditSettings, inputKind: PhotoInputKind): Float = error("unused")
                override fun decodeHDRCamera(
                    file: File, info: HDRSourceInfo, edge: Int, cancellationGeneration: Long,
                    camera: HDRCameraDevelopmentSettings, profileDirectory: File?,
                ): EditorRenderer.HdrImageHandle = error("unused")
                override fun renderHDR(
                    source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int,
                    cancellationGeneration: Long, lookDirectory: File?,
                ): EditorRenderer.HdrImageHandle = error("unused")
                override fun sampleHDRHsl(
                    source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int,
                    revision: HslTargetRevision, x: Float, y: Float, cancellationGeneration: Long, lookDirectory: File?,
                ): HslTargetSample = error("unused")
                override fun estimateHDRExposure(
                    source: EditorRenderer.HdrImageHandle, settings: HDRSettings, cancellationGeneration: Long,
                ): Float = error("unused")
                override fun exportProRAW(
                    file: File, info: HDRSourceInfo, edits: EditSettings, output: File, keepHDR: Boolean,
                    edge: Int, cancellationGeneration: Long, lookDirectory: File?,
                ) = error("unused")
                override fun exportRasterStream(
                    file: File,
                    info: HDRSourceInfo,
                    edits: EditSettings,
                    output: File,
                    keepHDR: Boolean,
                    edge: Int,
                    cancellationGeneration: Long,
                    lookDirectory: File?,
                    progress: HDRProgressListener?,
                    outputSharpening: OutputSharpening,
                    jpegQuality: Int,
                    includeLocation: Boolean,
                    includeSerialNumbers: Boolean,
                ) {
                    streamCalls++
                    keptHdr = keepHDR
                    assertEquals(sourceFile, file)
                    assertEquals(hdrInfo, info)
                    if (streamFailure != null) throw streamFailure
                    throw StreamFallbackInvoked()
                }
                override fun close() = Unit
            }
            val renderer = EditorRenderer(
                storage = storage,
                restore = { _, _ -> null },
                debuggable = false,
                engineFactory = { engine },
                hdrBridge = hdrBridge,
            )
            val destination = TestUri.of("/exports/streamed-hdr.jpg")
            val work = Work.Export(photo, edits, destination, ExportFormat.HDR_JPEG, null, NativeProcessor.AUTO)
            val fallbackCacheClears: Int
            val thrown = try {
                renderer.perform(work, RenderCancellation())
                null
            } catch (t: Throwable) {
                t
            } finally {
                fallbackCacheClears = cacheClears - cacheClearsAtDecode
                renderer.close()
                storage.close()
            }
            return ExportOutcome(fallbackCacheClears, streamCalls, keptHdr, thrown)
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun oomPredicateMatchesStatus5AndReason10AndRejectsProcessingErrorStatus4() {
        AppStrings.withResolverForTests(text = { "msg-$it" }, format = { id, args -> "fmt-$id-${args.joinToString()}" }) {
            assertEquals(5, HDRProcessingException.STATUS_OUT_OF_MEMORY)
            assertEquals(10, HDRProcessingException.REASON_OUT_OF_MEMORY)
            assertTrue(HDRProcessingException.isOutOfMemory(OutOfMemoryError("oom")))
            assertTrue(HDRProcessingException.isOutOfMemory(HDRProcessingException(5, 0, 0)))
            assertTrue(HDRProcessingException.isOutOfMemory(HDRProcessingException(4, 10, 0)))
            assertFalse(HDRProcessingException.isOutOfMemory(HDRProcessingException(4, 5, 0)))
        }
    }

    @Test
    fun status5TriggersStreamingFallbackWhileStatus4ProcessingErrorRethrows() {
        AppStrings.withResolverForTests(text = { "msg-$it" }, format = { id, args -> "fmt-$id-${args.joinToString()}" }) {
            // Status 5 (SONY2FUJI_STATUS_OUT_OF_MEMORY) must clear cache and fall back to exportRasterStream.
            val oom5 = runRasterHdrExport(HDRProcessingException(5, 0, 0))
            assertTrue(oom5.error is StreamFallbackInvoked)
            assertEquals(1, oom5.cacheClears)
            assertEquals(1, oom5.streamCalls)
            assertEquals(true, oom5.keptHdr)

            // Reason 10 (SONY2FUJI_HDR_REASON_OUT_OF_MEMORY) must also trigger streaming fallback.
            val oom10 = runRasterHdrExport(HDRProcessingException(4, 10, 0))
            assertTrue(oom10.error is StreamFallbackInvoked)
            assertEquals(1, oom10.cacheClears)
            assertEquals(1, oom10.streamCalls)
            assertEquals(true, oom10.keptHdr)

            // Status 4 (SONY2FUJI_STATUS_PROCESSING_ERROR) with non-OOM reason must rethrow without streaming or clearing cache.
            val proc4 = runRasterHdrExport(HDRProcessingException(4, 5, 0))
            val procError = proc4.error as? HDRProcessingException
                ?: throw AssertionError("Expected HDRProcessingException, got ${proc4.error}")
            assertEquals(4, procError.status)
            assertEquals(5, procError.reason)
            assertEquals(0, proc4.cacheClears)
            assertEquals(0, proc4.streamCalls)

            // When streaming itself fails with OOM, propagate the H2 OOM exception with shortfall intact.
            val exhausted = runRasterHdrExport(
                decodeFailure = HDRProcessingException(5, 10, 0),
                streamFailure = HDRProcessingException(
                    status = 5,
                    reason = 10,
                    field = 0,
                    hasMemoryShortfall = true,
                    neededBytes = 6_442_450_944L,
                    availableBytes = 4_187_593_114L,
                    neededLabel = "6.0 GiB",
                    availableLabel = "3.9 GiB",
                ),
            )
            val exhaustedError = exhausted.error as? HDRProcessingException
                ?: throw AssertionError("Expected HDRProcessingException, got ${exhausted.error}")
            assertEquals(5, exhaustedError.status)
            assertEquals(10, exhaustedError.reason)
            assertEquals("6.0 GiB", exhaustedError.neededLabel)
            assertEquals("3.9 GiB", exhaustedError.availableLabel)
            assertEquals(1, exhausted.cacheClears)
            assertEquals(1, exhausted.streamCalls)
        }
    }
}
