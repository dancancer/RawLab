package com.rawlab.android.editor

import com.rawlab.android.settings.asNewRaw
import android.graphics.Bitmap
import android.net.TestUri
import com.rawlab.android.editor.canvas.NormalizedRect
import com.rawlab.android.editor.canvas.ViewportRoiRequest
import com.rawlab.android.editor.render.EditorRenderer
import com.rawlab.android.editor.render.HDRPreviewFrame
import com.rawlab.android.editor.render.HDRReferenceCoordinator
import com.rawlab.android.editor.render.RenderCancellation
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.editor.render.buildHDRRenderPlan
import com.rawlab.android.editor.render.resolveOpenBaselineCaptureSharpening
import com.rawlab.android.engine.HDRProgressListener
import com.rawlab.android.engine.HDRStatistics
import com.rawlab.android.engine.LookFormat
import com.rawlab.android.engine.LookValidation
import com.rawlab.android.engine.NativeFrame
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.NativeRoiBounds
import com.rawlab.android.engine.NativeRoiFrame
import com.rawlab.android.engine.toHdrSessionStateJson
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.looks.LookValidator
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.CaptureSharpeningAutoSource
import com.rawlab.android.settings.CaptureSharpeningRadiusMode
import com.rawlab.android.settings.CaptureSharpeningReport
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.CaptureSharpeningThresholdMode
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.HslTargetSample
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.withHDRMode
import kotlinx.coroutines.Dispatchers
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.util.concurrent.CopyOnWriteArrayList

class CaptureSharpeningEditorFixesTest {
    private fun hdrCameraSourceInfo(isProRAW: Boolean = false): HDRSourceInfo = HDRSourceInfo(
        width = 4000,
        height = 3000,
        orientation = 1,
        container = if (isProRAW) HDRSourceInfo.CONTAINER_PRORAW else HDRSourceInfo.CONTAINER_CAMERA_RAW,
        protocol = 0,
        colorDescription = 1,
        contentHeadroom = 0f,
        headroomKind = 0,
        fingerprint = ByteArray(32) { 7 },
        supportsBayerDevelopment = !isProRAW,
        supportsRawDetail = !isProRAW,
        cameraProcessingVersion = 4,
    )

    private fun stubHdrImageHandle(info: HDRSourceInfo): EditorRenderer.HdrImageHandle =
        object : EditorRenderer.HdrImageHandle {
            override val sourceInfo: HDRSourceInfo = info
            override val outputNativeWidth: Int = info.width
            override val outputNativeHeight: Int = info.height
            override fun snapshot(): HDRPreviewFrame = HDRPreviewFrame(
                width = 16,
                height = 16,
                hdr = FloatArray(16 * 16 * 3),
                sdr = FloatArray(16 * 16 * 3),
                contentHeadroom = 1.5f,
                sourceHeadroom = 1.5f,
                nativeWidth = info.width,
                nativeHeight = info.height,
                statistics = HDRStatistics(IntArray(256), 0, 1.5f, 16 * 16),
            )
            override fun sdrBitmap(): Bitmap = TestBitmaps.stub()
            override fun close() = Unit
        }

    private open class StubRenderEngine : EditorRenderer.RenderEngine {
        override fun setGpuMode(mode: Int) = Unit
        override fun cancellationGeneration(): Long = 0L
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
        ): Int = 0
        override fun autoExposure(input: File, settings: EditSettings, inputKind: PhotoInputKind): Float = 0f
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
        ): Float = 0f
        override fun exportProRAW(
            file: File, info: HDRSourceInfo, edits: EditSettings, output: File, keepHDR: Boolean,
            edge: Int, cancellationGeneration: Long, lookDirectory: File?,
        ) = error("unused")
        override fun close() = Unit
    }

    @Test
    fun openBaselineCaptureSharpeningUsesDefaultsForNewRawAndSavedEffectiveCsForRestoredRaw() {
        val rawPhoto = ImportedPhoto(TestUri.of("/raw", authority = "photos"), "shot.arw", File("/tmp/shot.arw"), inputKind = PhotoInputKind.RAW)
        val x3fPhoto = ImportedPhoto(TestUri.of("/x3f", authority = "photos"), "shot.x3f", File("/tmp/shot.x3f"), inputKind = PhotoInputKind.RAW)
        val rasterPhoto = ImportedPhoto(TestUri.of("/jpg", authority = "photos"), "shot.jpg", File("/tmp/shot.jpg"), inputKind = PhotoInputKind.RASTER)
        val proRawPhoto = rawPhoto.copy(name = "shot.dng", hdrSource = hdrCameraSourceInfo(isProRAW = true))

        val autoDefault = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.AUTO)
        val savedCustom = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.25f, iterations = 6)

        assertEquals(autoDefault, resolveOpenBaselineCaptureSharpening(rawPhoto, savedSettings = null, defaultCaptureSharpening = autoDefault))
        // Saved v27 CS edits keep the configured default baseline so Before/After compares edited vs baseline and matches Reset.
        assertEquals(
            autoDefault,
            resolveOpenBaselineCaptureSharpening(rawPhoto, savedSettings = EditSettings().withCaptureSharpening(savedCustom), defaultCaptureSharpening = autoDefault),
        )
        assertEquals(
            CaptureSharpeningSettings(),
            resolveOpenBaselineCaptureSharpening(rawPhoto, savedSettings = EditSettings(), defaultCaptureSharpening = autoDefault),
        )
        assertEquals(
            CaptureSharpeningSettings(),
            resolveOpenBaselineCaptureSharpening(rawPhoto, savedSettings = EditSettings().withRawDetail(false), defaultCaptureSharpening = autoDefault),
        )
        assertEquals(
            CaptureSharpeningSettings(),
            resolveOpenBaselineCaptureSharpening(rawPhoto, savedSettings = EditSettings(processing = ProcessingIdentity.V3), defaultCaptureSharpening = autoDefault),
        )
        assertEquals(CaptureSharpeningSettings(), resolveOpenBaselineCaptureSharpening(x3fPhoto, savedSettings = null, defaultCaptureSharpening = autoDefault))
        assertEquals(CaptureSharpeningSettings(), resolveOpenBaselineCaptureSharpening(rasterPhoto, savedSettings = null, defaultCaptureSharpening = autoDefault))
        assertEquals(CaptureSharpeningSettings(), resolveOpenBaselineCaptureSharpening(proRawPhoto, savedSettings = null, defaultCaptureSharpening = autoDefault))
    }

    @Test
    fun sdrBeforeAfterUsesBaselineCaptureSharpeningAndSkipsNeutralRerenderDuringCsDrag() {
        val root = Files.createTempDirectory("rawlab-h10-sdr").toFile()
        try {
            val app = TestEditorApplication(root)
            val storage = PhotoStorage(
                app,
                File(root, "looks"),
                lookValidator = LookValidator { LookValidation(LookFormat.CUBE, 0) },
                bundledFilms = emptyList(),
            )
            val raw = File(root, "sample.arw").apply { writeText("raw") }
            val photo = ImportedPhoto(TestUri.of("/1", authority = "photos"), "sample.arw", raw, inputKind = PhotoInputKind.RAW)

            val previewSettings = mutableListOf<EditSettings>()
            val roiSettings = mutableListOf<EditSettings>()
            val expectedReport = CaptureSharpeningReport(
                requested = true,
                eligible = true,
                applied = true,
                autoSource = CaptureSharpeningAutoSource.EXIF_AND_IMAGE,
                iterations = 3,
                appliedSigma = 0.74f,
                estimatedAutoSigma = 0.74f,
            )
            val fakeEngine = object : StubRenderEngine() {
                override fun preview(
                    input: File, lut: File?, settings: EditSettings, edge: Int,
                    interactive: Boolean, inputKind: PhotoInputKind, cancellationGeneration: Long,
                    preferHardwareBuffer: Boolean,
                ): NativeFrame {
                    previewSettings += settings
                    return NativeFrame(16, 16, TestBitmaps.stub(), 6500f, 0f, 1, IntArray(768)).apply {
                        supportsRawDetail = true
                        captureSharpeningReport = expectedReport
                    }
                }

                override fun previewRoi(
                    input: File, lut: File?, settings: EditSettings,
                    x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int,
                    inputKind: PhotoInputKind, cancellationGeneration: Long,
                ): NativeRoiFrame {
                    roiSettings += settings
                    return NativeRoiFrame(
                        NativeFrame(16, 16, TestBitmaps.stub(), 6500f, 0f, 1, IntArray(768)),
                        NativeRoiBounds(0, 0, 16, 16, 100, 100),
                    )
                }
            }
            val renderer = EditorRenderer(storage, { _, _ -> null }, debuggable = false, engineFactory = { fakeEngine })

            val baselineCs = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.AUTO)
            val dragCs1 = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.15f, iterations = 5)
            val dragCs2 = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.40f, iterations = 8)

            // 1. Initial open render: unedited Auto baseline hits Stage-2 neutral dedup (1 call, preserves CS report).
            val openResult = renderer.perform(
                Work.Preview(
                    photo, EditSettings().asNewRaw().withCaptureSharpening(baselineCs), interactive = false,
                    gpuMode = NativeProcessor.AUTO, defaultCaptureSharpening = baselineCs, baselineCaptureSharpening = baselineCs,
                ),
                RenderCancellation(),
            ) as WorkResult.Preview
            assertEquals(1, previewSettings.size)
            assertEquals(baselineCs, previewSettings[0].captureSharpening)
            assertSame(openResult.pair.neutral, openResult.pair.result)
            assertEquals(expectedReport, openResult.pair.captureSharpeningReport)

            // 2. Drag CS to dragCs1: neutral cache MUST hit (only 1 new call: result with dragCs1).
            renderer.perform(
                Work.Preview(
                    photo, EditSettings().withCaptureSharpening(dragCs1), interactive = true,
                    gpuMode = NativeProcessor.AUTO, baselineCaptureSharpening = baselineCs,
                ),
                RenderCancellation(),
            )
            assertEquals(2, previewSettings.size)
            assertEquals(dragCs1, previewSettings[1].captureSharpening)

            // 3. Drag CS to dragCs2: neutral cache STILL hits (only 1 new call: result with dragCs2).
            renderer.perform(
                Work.Preview(
                    photo, EditSettings().withCaptureSharpening(dragCs2), interactive = true,
                    gpuMode = NativeProcessor.AUTO, baselineCaptureSharpening = baselineCs,
                ),
                RenderCancellation(),
            )
            assertEquals(3, previewSettings.size)
            assertEquals(dragCs2, previewSettings[2].captureSharpening)

            // 4. Detail ROI Before/After at 100% zoom renders after (dragCs2) and neutral (baselineCs).
            val roi = ViewportRoiRequest(
                visibleRect = NormalizedRect(0f, 0f, 0.5f, 0.5f),
                overscanRect = NormalizedRect(0f, 0f, 0.5f, 0.5f),
                zoomScale = 1f,
                baseScale = 0.25f,
                maxOutputLongEdge = 512,
            )
            val detail = renderer.perform(
                Work.DetailPreview(
                    photo = photo,
                    edits = EditSettings().withCaptureSharpening(dragCs2),
                    roi = roi,
                    gpuMode = NativeProcessor.AUTO,
                    sourceRevision = 1L,
                    editRevision = 2L,
                    includeNeutral = true,
                    baselineCaptureSharpening = baselineCs,
                ),
                RenderCancellation(),
            ) as WorkResult.DetailPreview
            assertNotNull(detail.overlay?.neutral)
            assertEquals(2, roiSettings.size)
            assertEquals(dragCs2, roiSettings[0].captureSharpening)
            assertEquals(baselineCs, roiSettings[1].captureSharpening)

            renderer.close()
            storage.close()
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun hdrBeforeAfterUsesBaselineCaptureSharpeningAndKeepsNeutralCachedAcrossCsDrags() {
        val root = Files.createTempDirectory("rawlab-h10-hdr").toFile()
        try {
            val app = TestEditorApplication(root)
            val storage = PhotoStorage(
                app,
                File(root, "looks"),
                lookValidator = LookValidator { LookValidation(LookFormat.CUBE, 0) },
                bundledFilms = emptyList(),
            )
            val raw = File(root, "hdr.dng").apply { writeText("raw") }
            val info = hdrCameraSourceInfo(isProRAW = false)
            val photo = ImportedPhoto(
                TestUri.of("/hdr", authority = "photos"),
                "hdr.dng",
                raw,
                inputKind = PhotoInputKind.RAW,
                hdrSource = info,
            )

            val decodedCs = mutableListOf<CaptureSharpeningSettings?>()
            val renderedHdrSettings = mutableListOf<HDRSettings>()
            val roiCs = mutableListOf<CaptureSharpeningSettings?>()
            val fakeEngine = object : StubRenderEngine() {
                override fun decodeHDRCamera(
                    file: File, info: HDRSourceInfo, edge: Int, cancellationGeneration: Long,
                    camera: HDRCameraDevelopmentSettings, profileDirectory: File?,
                    progress: HDRProgressListener?, rawDetail: Boolean,
                    captureSharpening: CaptureSharpeningSettings?,
                ): EditorRenderer.HdrImageHandle {
                    decodedCs += captureSharpening
                    return stubHdrImageHandle(info)
                }

                override fun renderHDR(
                    source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int,
                    cancellationGeneration: Long, lookDirectory: File?,
                ): EditorRenderer.HdrImageHandle {
                    renderedHdrSettings += settings
                    return stubHdrImageHandle(info)
                }

                override fun renderHDR(
                    source: EditorRenderer.HdrImageHandle, settings: HDRSettings, edge: Int,
                    cancellationGeneration: Long, lookDirectory: File?,
                    progress: HDRProgressListener?, outputSharpening: com.rawlab.android.format.OutputSharpening,
                    interactive: Boolean,
                ): EditorRenderer.HdrImageHandle = renderHDR(source, settings, edge, cancellationGeneration, lookDirectory)

                override fun renderHDRCameraRawRoi(
                    file: File, info: HDRSourceInfo, settings: HDRSettings,
                    x0: Float, y0: Float, x1: Float, y1: Float, maxOutputLongEdge: Int, baseContentHeadroom: Float,
                    cancellationGeneration: Long, lookDirectory: File?, profileDirectory: File?,
                    rawDetail: Boolean, captureSharpening: CaptureSharpeningSettings?,
                ): EditorRenderer.HdrRoiHandle {
                    roiCs += captureSharpening
                    return EditorRenderer.HdrRoiHandle(
                        stubHdrImageHandle(info),
                        NativeRoiBounds(0, 0, 16, 16, info.width, info.height),
                    )
                }
            }
            val fakeBridge = object : EditorRenderer.HdrRenderBridge {
                override fun cameraFraming(file: File, info: HDRSourceInfo, processingVersion: Int): HDRSourceInfo = info
                override fun geometrySize(info: HDRSourceInfo, geometry: GeometrySettings): IntArray = intArrayOf(info.width, info.height)
                override fun acquireCamera(
                    file: File, info: HDRSourceInfo, edge: Int, camera: HDRCameraDevelopmentSettings?,
                    lensDatabase: File?, decode: () -> EditorRenderer.HdrImageHandle,
                ): EditorRenderer.HdrSourceHandle = acquireCamera(file, info, edge, camera, lensDatabase, true, null, decode)
                override fun acquireCamera(
                    file: File, info: HDRSourceInfo, edge: Int, camera: HDRCameraDevelopmentSettings?,
                    lensDatabase: File?, rawDetail: Boolean, captureSharpening: CaptureSharpeningSettings?,
                    decode: () -> EditorRenderer.HdrImageHandle,
                ): EditorRenderer.HdrSourceHandle {
                    val img = decode()
                    return object : EditorRenderer.HdrSourceHandle {
                        override val image: EditorRenderer.HdrImageHandle = img
                        override fun close() = img.close()
                    }
                }
                override fun acquireGainMap(file: File, info: HDRSourceInfo, edge: Int): EditorRenderer.HdrSourceHandle = error("unused")
                override fun decodeGainMap(file: File, info: HDRSourceInfo, edge: Int): EditorRenderer.HdrImageHandle = error("unused")
                override fun exportJpeg(rendered: EditorRenderer.HdrImageHandle, metadataSource: File?, output: File) = error("unused")
                override fun exportSdr(rendered: EditorRenderer.HdrImageHandle, metadataSource: File?, output: File, format: Int) = error("unused")
                override fun clearCache() = Unit
            }
            val renderer = EditorRenderer(
                storage = storage,
                restore = { _, _ -> null },
                debuggable = false,
                engineFactory = { fakeEngine },
                hdrBridge = fakeBridge,
            )

            val baselineCs = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.AUTO)
            val dragCs1 = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.18f, iterations = 5)
            val dragCs2 = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.44f, iterations = 7)

            val hdrEdits1 = EditSettings(processing = ProcessingIdentity.V4).withCaptureSharpening(dragCs1)
                .withHDRMode(true, false, cameraRaw = true)
            val hdrEdits2 = EditSettings(processing = ProcessingIdentity.V4).withCaptureSharpening(dragCs2)
                .withHDRMode(true, false, cameraRaw = true)

            // Verify neutral decode gets baselineCs and result gets dragCs1.
            renderer.perform(
                Work.Preview(
                    photo, hdrEdits1, interactive = true, gpuMode = NativeProcessor.AUTO,
                    baselineCaptureSharpening = baselineCs,
                ),
                RenderCancellation(),
            )
            assertEquals(listOf(baselineCs, dragCs1), decodedCs)

            // Verify HDRReferenceCoordinator hits cached neutral across CS drags when keyed on baselineCs.
            val coordinator = HDRReferenceCoordinator<String, String>()
            var neutralRenders = 0
            val plan1 = buildHDRRenderPlan("stamp-1", photo, hdrEdits1, GeometrySettings(), 1200, 4, baselineCs.enabled, baselineCs)
            val plan2 = buildHDRRenderPlan("stamp-1", photo, hdrEdits2, GeometrySettings(), 1200, 4, baselineCs.enabled, baselineCs)
            val ref1 = coordinator.resolveReference(plan1) { _, _ -> "ref-${++neutralRenders}" }
            val ref2 = coordinator.resolveReference(plan2) { _, _ -> "ref-${++neutralRenders}" }
            assertEquals("ref-1", ref1)
            assertEquals("ref-1", ref2)
            assertEquals(1, neutralRenders)

            // HDR Detail ROI with only CS modified must render BOTH after (dragCs2) and neutral (baselineCs).
            val roi = ViewportRoiRequest(
                visibleRect = NormalizedRect(0f, 0f, 0.5f, 0.5f),
                overscanRect = NormalizedRect(0f, 0f, 0.5f, 0.5f),
                zoomScale = 1f,
                baseScale = 0.25f,
                maxOutputLongEdge = 512,
            )
            val detail = renderer.perform(
                Work.DetailPreview(
                    photo = photo,
                    edits = hdrEdits2,
                    roi = roi,
                    gpuMode = NativeProcessor.AUTO,
                    sourceRevision = 1L,
                    editRevision = 2L,
                    includeNeutral = true,
                    baselineCaptureSharpening = baselineCs,
                ),
                RenderCancellation(),
            ) as WorkResult.DetailPreview
            assertNotNull(detail.overlay?.hdrNeutral)
            assertEquals(listOf(dragCs2, baselineCs), roiCs)

            renderer.close()
            storage.close()
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun maskPreviewCommitsCurrentSdrAndHdrEditStateIncludingCaptureSharpeningAndGeometry() {
        val root = Files.createTempDirectory("rawlab-m7-mask").toFile()
        try {
            val app = TestEditorApplication(root)
            val storage = PhotoStorage(
                app,
                File(root, "looks"),
                lookValidator = LookValidator { LookValidation(LookFormat.CUBE, 0) },
                bundledFilms = emptyList(),
            )
            val raw = File(root, "bayer.dng").apply { writeText("raw") }
            val bayerHdrPhoto = ImportedPhoto(
                TestUri.of("/bayer", authority = "photos"),
                "bayer.dng",
                raw,
                inputKind = PhotoInputKind.RAW,
                hdrSource = hdrCameraSourceInfo(isProRAW = false),
            )
            val proRawPhoto = bayerHdrPhoto.copy(hdrSource = hdrCameraSourceInfo(isProRAW = true))
            val x3fPhoto = ImportedPhoto(TestUri.of("/x3f", authority = "photos"), "foveon.x3f", File(root, "foveon.x3f").apply { writeText("x3f") }, inputKind = PhotoInputKind.RAW)

            val capturedMaskRequests = mutableListOf<EditSettings>()
            val expectedBitmap = TestBitmaps.stub()
            val fakeEngine = object : StubRenderEngine() {
                override fun renderCaptureSharpeningMaskPreview(
                    input: File, lut: File?, settings: EditSettings, maxOutputLongEdge: Int,
                    hdrLookDirectory: File?, hdrCameraProfileDirectory: File?,
                ): Bitmap? {
                    capturedMaskRequests += settings
                    return expectedBitmap
                }
            }
            val renderer = EditorRenderer(storage, { _, _ -> null }, debuggable = false, engineFactory = { fakeEngine })

            val customCs = CaptureSharpeningSettings(
                enabled = true,
                radiusMode = CaptureSharpeningRadiusMode.MANUAL,
                radius = 1.28f,
                thresholdMode = CaptureSharpeningThresholdMode.MANUAL,
                threshold = 44f,
                iterations = 6,
                antiRinging = false,
                cornerBoost = 0.25f,
            )
            val customGeometry = GeometrySettings(cropX = 0.1f, cropY = 0.1f, cropWidth = 0.8f, cropHeight = 0.8f, quarterTurns = 1)
            val hdrEdits = EditSettings(processing = ProcessingIdentity.V4)
                .withCaptureSharpening(customCs)
                .withHDRMode(true, false, cameraRaw = true)
                .copy(geometry = customGeometry)
                .let { it.copy(hdr = it.hdr!!.copy(geometry = customGeometry)) }

            // 1. Renderer forwards current HDR edits (with CS + geometry) for native session commit before mask preview.
            val hdrMask = renderer.renderCaptureSharpeningMaskPreview(bayerHdrPhoto, hdrEdits, 1200)
            assertSame(expectedBitmap, hdrMask)
            assertEquals(1, capturedMaskRequests.size)
            assertTrue(capturedMaskRequests.single().isHDREditing)
            assertEquals(customCs, capturedMaskRequests.single().captureSharpening)
            assertEquals(customGeometry, capturedMaskRequests.single().geometry)

            // 2. Verify HDR session state JSON committed for mask preview carries both geometry and camera_development CS.
            val hdrForCommit = requireNotNull(hdrEdits.hdr).copy(geometry = hdrEdits.geometry)
            val committedHdrJson = JSONObject(
                hdrForCommit.toHdrSessionStateJson(
                    camera = hdrForCommit.cameraSettings,
                    cameraProcessingVersion = 4,
                    cameraRawDetail = customCs.enabled,
                    cameraCaptureSharpening = customCs,
                ),
            )
            assertEquals(1, committedHdrJson.getJSONObject("edits").getJSONObject("geometry").getInt("quarter_turns"))
            val camDev = committedHdrJson.getJSONObject("camera_development")
            assertEquals(4, camDev.getInt("processing_version"))
            assertEquals(1.28, camDev.getJSONObject("capture_sharpening").getDouble("radius"), 1e-4)
            assertEquals(44.0, camDev.getJSONObject("capture_sharpening").getDouble("threshold"), 1e-4)

            // 3. ProRAW HDR, X3F, v3, and disabled CS are rejected without invoking native mask preview.
            assertNull(renderer.renderCaptureSharpeningMaskPreview(proRawPhoto, hdrEdits, 1200))
            assertNull(renderer.renderCaptureSharpeningMaskPreview(x3fPhoto, EditSettings().withCaptureSharpening(customCs), 1200))
            assertNull(renderer.renderCaptureSharpeningMaskPreview(bayerHdrPhoto, EditSettings(processing = ProcessingIdentity.V3), 1200))
            assertNull(renderer.renderCaptureSharpeningMaskPreview(bayerHdrPhoto, hdrEdits.withRawDetail(false), 1200))
            assertEquals(1, capturedMaskRequests.size)

            // 4. StateHolder routes HDR/SDR mask previews through renderGateway with live edits (not raw stale handle).
            EditorViewModelTestHarness().use { harness ->
                val gatewayEdits = CopyOnWriteArrayList<EditSettings>()
                val deliveredBitmaps = CopyOnWriteArrayList<Bitmap?>()
                val maskGateway = object : EditorRenderGateway {
                    override fun perform(work: Work, cancellation: RenderCancellation): WorkResult = error("unused")
                    override fun sessionHandle(): Long = 0L // Must NOT depend on raw sessionHandle bypassing commit!
                    override fun renderCaptureSharpeningMaskPreview(
                        photo: ImportedPhoto,
                        edits: EditSettings,
                        maxOutputLongEdge: Int,
                    ): Bitmap? {
                        gatewayEdits += edits
                        return expectedBitmap
                    }
                    override fun releaseDecodedRaster() = Unit
                    override fun close() = Unit
                }
                val session = EditorDocumentSession(
                    harness.createDependencies(renderGateway = maskGateway),
                    harness.scope,
                )
                try {
                    session.mutable.value = EditorState(photo = bayerHdrPhoto, edits = hdrEdits)
                    val holder = EditorCaptureSharpeningStateHolder(
                        session = session,
                        scope = harness.scope,
                        maskDispatcher = Dispatchers.Unconfined,
                    ) { deliveredBitmaps += it }

                    holder.setMaskPreview(true)
                    harness.drainMain()
                    assertTrue(holder.maskPreviewActive.value)
                    assertEquals(1, gatewayEdits.size)
                    assertEquals(customCs, gatewayEdits[0].captureSharpening)
                    assertEquals(customGeometry, gatewayEdits[0].geometry)
                    assertSame(expectedBitmap, deliveredBitmaps.last())

                    // Reject ProRAW HDR in StateHolder.
                    session.mutable.value = EditorState(photo = proRawPhoto, edits = hdrEdits)
                    holder.setMaskPreview(true)
                    harness.drainMain()
                    assertFalse(holder.maskPreviewActive.value)
                    assertEquals(1, gatewayEdits.size)
                } finally {
                    session.disposed = true
                    session.adjustmentQueue.close()
                }
            }

            renderer.close()
            storage.close()
        } finally {
            root.deleteRecursively()
        }
    }
}
