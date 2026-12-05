package com.rawlab.android.engine

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.ColorSpace
import android.hardware.HardwareBuffer
import android.os.Build
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.camera.CameraJPEGGainMapAdjustmentException
import com.rawlab.android.camera.CameraJPEGOptions
import com.rawlab.android.camera.CameraJPEGProcessing
import com.rawlab.android.editor.render.HDRBitmapAdapter
import com.rawlab.android.editor.render.HDRPreviewFrame
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRSettings
import org.junit.Assert.*
import org.junit.Assume.assumeTrue
import org.junit.Test
import java.io.File
import java.util.UUID
import kotlin.math.abs

class HDRNativeInstrumentedTest {
    private fun withFixture(name: String, action: (File, File) -> Unit) {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        assumeTrue("Supply -PrawlabTestHDRJPEG/HEIC", instrumentation.context.assets.list("")!!.contains(name))
        val root = File(instrumentation.targetContext.cacheDir, "hdr-native-${UUID.randomUUID()}").apply { mkdirs() }
        try {
            // 应用的 WorkingCopy 使用不透明文件名，不能依赖扩展名选择 HDR 解码器。
            val source = File(root, "working-copy.RAW")
            instrumentation.context.assets.open(name).use { input -> source.outputStream().use { input.copyTo(it) } }
            action(source, root)
        } finally { root.deleteRecursively() }
    }

    @Test fun jpegPreviewIsBoundedAndFingerprintIsEnforced() = checkPreview("hdr-sample.jpg")
    @Test fun heicPreviewIsOrientedAndBounded() = checkPreview("hdr-sample.heic")

    @Test fun cameraRawBayerPreviewIsBoundedAndExportsHdrAndSdrWithoutCaptureMetadata() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        assumeTrue("Bayer DNG fixture is missing", instrumentation.context.assets.list("")!!.contains("bayer-demosaic.dng"))
        val root = File(instrumentation.targetContext.cacheDir, "camera-hdr-${UUID.randomUUID()}").apply { mkdirs() }
        val source = File(root, "camera.dng")
        instrumentation.context.assets.open("bayer-demosaic.dng").use { input -> source.outputStream().use { input.copyTo(it) } }
        try {
            val info = requireNotNull(NativeHDRBridge.probeCameraRaw(source))
            assertTrue(info.isCameraRaw)
            assertFalse("Camera RAW must not enter gain-map raster HDR routing",
                com.rawlab.android.photo.HDRSourceInfo.mayContainGainMap(source))
            NativeProcessor(NativeProcessor.CPU).use { processor ->
                val preview = processor.decodeHDRCamera(source, info, 64)
                try {
                    assertTrue(maxOf(preview.width, preview.height) <= 64)
                    assertEquals(info.width, preview.nativeWidth)
                    assertEquals(info.height, preview.nativeHeight)
                } finally { preview.close() }

                val full = processor.decodeHDRCamera(source, info, 0)
                try {
                    val redCurve = com.rawlab.android.settings.ToneCurveSettings().replacing(
                        com.rawlab.android.settings.ToneCurveChannel.RED,
                        com.rawlab.android.settings.ToneCurveShape.identity.inserting(.5, .6))
                    val settings = HDRSettings().withTone(com.rawlab.android.settings.HDRToneSettings(curve = redCurve))
                    processor.renderHDR(full, settings, 0).use { channelResult ->
                        val before = full.hdrPlane(); val after = channelResult.hdrPlane()
                        assertTrue("HDR independent red channel changes real pixels", before.indices.any { it % 3 == 0 && abs(before[it] - after[it]) > 1e-5 })
                        before.indices.filter { it % 3 != 0 }.forEach { assertEquals(before[it], after[it], 1e-6f) }
                        val channelPng = File(root, "channel-export.png")
                        NativeHDRBridge.exportSdr(channelResult, null, channelPng, ExportFormat.PNG.nativeValue)
                        assertTrue(channelPng.length() > 0)
                    }
                    processor.renderHDR(full, HDRSettings(), 0).use { rendered ->
                        val hdr = File(root, "camera-hdr.jpg")
                        val sdr = File(root, "camera-sdr.jpg")
                        NativeHDRBridge.exportJpeg(rendered, null, hdr)
                        NativeHDRBridge.exportSdr(rendered, null, sdr, ExportFormat.JPEG.nativeValue)
                        assertNotNull(NativeHDRBridge.probe(hdr))
                        assertNull(NativeHDRBridge.probe(sdr))
                        assertNull(NativeHDRBridge.probeCameraRaw(hdr))
                    }
                } finally { full.close() }
            }
        } finally { root.deleteRecursively() }
    }

    private fun checkPreview(name: String) = withFixture(name) { file, _ ->
        val info = requireNotNull(NativeHDRBridge.probe(file))
        assertEquals(32, info.fingerprint.size)
        NativeHDRBridge.decode(file, info, 256).use { pair ->
            assertTrue(maxOf(pair.width, pair.height) <= 256)
            val dimensions = NativeHDRBridge.geometrySize(info, GeometrySettings())
            assertEquals(dimensions[0], pair.outputNativeWidth)
            assertEquals(dimensions[1], pair.outputNativeHeight)
            assertTrue(pair.hdrPlane().all(Float::isFinite))
            assertTrue(pair.hdrPlane().zip(pair.sdrPlane()).any { abs(it.first - it.second) > .01f })
            val sdr=pair.sdrPlane();val sdrBitmap=pair.sdrBitmap()
            try {
                for((x,y) in listOf(0 to 0,pair.width/2 to pair.height/2,pair.width-1 to pair.height-1)) {
                    val pixel=sdrBitmap.getPixel(x,y);val offset=(y*pair.width+x)*3
                    for(channel in 0..2) {
                        val linear=sdr[offset+channel].coerceIn(0f,1f).toDouble()
                        val encoded=if(linear<=.0031308)12.92*linear else 1.055*Math.pow(linear,1.0/2.4)-.055
                        val expected=Math.round(encoded*255).toInt()
                        assertTrue(abs(expected-((pixel ushr (16-channel*8)) and 255))<=1)
                    }
                    assertEquals(255,pixel ushr 24)
                }
            } finally {sdrBitmap.recycle()}
            val frame = pair.snapshot()
            val bitmap = requireNotNull(HDRBitmapAdapter.bitmap(frame, HDRDisplayParameters(4f)))
            assertEquals(Bitmap.Config.RGBA_F16, bitmap.config)
            assertEquals(android.graphics.ColorSpace.Named.LINEAR_EXTENDED_SRGB.ordinal, bitmap.colorSpace!!.id)
            bitmap.recycle()
        }
        val changed = info.copy(fingerprint = info.fingerprint.copyOf().apply { this[0] = (this[0].toInt() xor 1).toByte() })
        assertThrows(IllegalArgumentException::class.java) { NativeHDRBridge.decode(file, changed, 64).close() }
    }

    @Test fun sourceCacheSharesBudgetAndProtectsActiveLeases() = withFixture("hdr-sample.jpg") { file, _ ->
        HDRSourceCache.clear()
        val info = requireNotNull(NativeHDRBridge.probe(file))
        val first = HDRSourceCache.acquire(file, info, 256)
        val second = HDRSourceCache.acquire(file, info, 128)
        try {
            assertSame(first.image, second.image)
            assertTrue(HDRSourceCache.cachedBytes() in 1..(128L * 1024 * 1024))
            HDRSourceCache.clear()
            assertEquals(0L, HDRSourceCache.cachedBytes())
            first.close()
            assertTrue(second.image.hdrPlane().isNotEmpty())
        } finally { first.close(); second.close(); HDRSourceCache.clear() }
    }

    @Test fun appleLegacyElementMetadataUsesTheAppleProtocol() = withFixture("apple-legacy-macos26.jpg") { file, _ ->
        val info = requireNotNull(NativeHDRBridge.probe(file))
        assertEquals(1,info.protocol)
        for(edge in listOf(32,0)) NativeHDRBridge.decode(file,info,edge).use { pair ->
            assertTrue(pair.hdrPlane().max() > 2f)
            assertEquals(if(edge==0)64 else edge,pair.width)
        }
    }

    @Test fun cameraJpegAdjustmentRejectsAppleGainMapBeforeWriting() {
        val fixture = "apple-legacy-macos26.jpg"
        assertTrue(InstrumentationRegistry.getInstrumentation().context.assets.list("")!!.contains(fixture))
        withFixture(fixture) { file, root ->
            val original = file.readBytes()
            val output = File(root, "adjusted.jpg")
            assertThrows(CameraJPEGGainMapAdjustmentException::class.java) {
                CameraJPEGProcessing.process(InstrumentationRegistry.getInstrumentation().targetContext,
                    file, output, CameraJPEGOptions(adjust = true, longEdge = 32))
            }
            assertFalse(output.exists())
            assertArrayEquals(original, file.readBytes())
        }
    }

    /** 33 MP 相机 JPEG 缩到 4096 需约 176 MB 像素内存，超过 Java 堆增长上限的一半，但 Bitmap 像素在 native 堆。 */
    @Test fun cameraJpegAdjustmentResizes33MegapixelSourceTo4096() {
        val root = File(InstrumentationRegistry.getInstrumentation().targetContext.cacheDir, "camera-jpeg-${UUID.randomUUID()}")
        try {
            root.mkdirs()
            val source = File(root, "DSC00001.JPG")
            val bitmap = Bitmap.createBitmap(7008, 4672, Bitmap.Config.ARGB_8888)
            try {
                bitmap.eraseColor(0xff808080.toInt())
                source.outputStream().use { assertTrue(bitmap.compress(Bitmap.CompressFormat.JPEG, 80, it)) }
            } finally { bitmap.recycle() }
            val output = File(root, "adjusted.jpg")
            val processed = CameraJPEGProcessing.process(InstrumentationRegistry.getInstrumentation().targetContext,
                source, output, CameraJPEGOptions(adjust = true, longEdge = 4096))
            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(output.path, bounds)
            assertEquals(4096, bounds.outWidth)
            assertEquals(2731, bounds.outHeight)
            assertEquals(output.length(), processed.size)
        } finally { root.deleteRecursively() }
    }

    @Test fun hdrToneUnitsProxyProtectionAndFinalExports() = withFixture("hdr-sample.jpg") { file, root ->
        val info = requireNotNull(NativeHDRBridge.probe(file))
        NativeProcessor(NativeProcessor.CPU).use { processor ->
            NativeHDRBridge.decode(file, info, 128).use { source ->
                processor.renderHDR(source, HDRSettings(), 128).use { neutral ->
                    processor.renderHDR(source, HDRSettings(contrast = 50f, highlights = -40f, shadows = 25f, saturation = 35f), 128).use { edited ->
                        assertTrue(neutral.hdrPlane().zip(edited.hdrPlane()).any { abs(it.first - it.second) > .02f })
                    }
                    assertThrows(java.io.IOException::class.java) {
                        NativeHDRBridge.exportJpeg(neutral, file, File(root, "proxy.jpg"))
                    }
                    assertThrows(java.io.IOException::class.java) {
                        NativeHDRBridge.exportSdr(neutral, file, File(root, "proxy.png"), ExportFormat.PNG.nativeValue)
                    }
                }
            }
            NativeHDRBridge.decode(file, info, 0).use { source ->
                processor.renderHDR(source, HDRSettings(exposure = .5f), 128).use { result ->
                    assertTrue(maxOf(result.width, result.height) <= 128)
                    val jpeg = File(root, "result-hdr.jpg")
                    NativeHDRBridge.exportJpeg(result, file, jpeg)
                    val roundtrip = requireNotNull(NativeHDRBridge.probe(jpeg))
                    assertEquals(result.width, roundtrip.width)
                    assertEquals(result.height, roundtrip.height)
                    assertTrue(roundtrip.contentHeadroom > 1f)
                    for (format in listOf(ExportFormat.JPEG, ExportFormat.PNG, ExportFormat.DNG)) {
                        val output = File(root, "result.${format.extension}")
                        NativeHDRBridge.exportSdr(result, file, output, format.nativeValue)
                        val bytes = output.readBytes()
                        assertTrue(bytes.size > 100)
                        if (format == ExportFormat.PNG) { assertEquals(16, bytes[24].toInt()); assertEquals(2, bytes[25].toInt()) }
                        if (format == ExportFormat.JPEG) {
                            assertNull(NativeHDRBridge.probe(output))
                            val bitmap = requireNotNull(BitmapFactory.decodeFile(output.path))
                            assertEquals(result.width, bitmap.width); assertEquals(result.height, bitmap.height); bitmap.recycle()
                        }
                    }
                }
            }
        }
    }

    @Test fun hdrSourceInSdrModeUsesLegacyEditsMeteringAndLutPreview() = withFixture("hdr-sample.jpg") { file, _ ->
        NativeProcessor(NativeProcessor.CPU).use { processor ->
            val baseline = processor.preview(file, null, EditSettings(), 256, false, PhotoInputKind.RASTER)
            val edited = processor.preview(file, null, EditSettings(exposure = 1f, contrast = 1.4f), 256, false, PhotoInputKind.RASTER)
            assertTrue(maxOf(edited.width, edited.height) <= 256)
            assertFalse(baseline.pixels.contentEquals(edited.pixels))
            assertTrue(processor.autoExposure(file, EditSettings(), PhotoInputKind.RASTER).isFinite())
            val wizard = processor.previewCompatibility(file, PhotoInputKind.RASTER, null, null)
            assertTrue(maxOf(wizard.width, wizard.height) <= 512)
            assertTrue(wizard.pixels.isNotEmpty())
        }
    }

    @Test fun hardwareBufferDisplayAndGpuAutoMatchesCpuOnBayerFixture() {
        assumeTrue(Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q)
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        assumeTrue("Bayer DNG fixture is missing", instrumentation.context.assets.list("")!!.contains("bayer-demosaic.dng"))
        val root = File(instrumentation.targetContext.cacheDir, "hdr-hwbuf-${UUID.randomUUID()}").apply { mkdirs() }
        val source = File(root, "camera.dng")
        instrumentation.context.assets.open("bayer-demosaic.dng").use { input -> source.outputStream().use { input.copyTo(it) } }
        try {
            val info = requireNotNull(NativeHDRBridge.probeCameraRaw(source))
            val settings = HDRSettings(
                exposure = 0.45f,
                contrast = 15f,
                highlights = -25f,
                shadows = 20f,
                saturation = 8f,
                tone = com.rawlab.android.settings.HDRToneSettings(),
                color = com.rawlab.android.settings.HDRColorSettings(vibrance = 18f),
            )
            NativeProcessor(NativeProcessor.CPU).use { cpu ->
                NativeProcessor(NativeProcessor.AUTO).use { auto ->
                    cpu.decodeHDRCamera(source, info, 160).use { decoded ->
                        cpu.renderHDR(decoded, settings, 160).use { cpuRendered ->
                            auto.renderHDR(decoded, settings, 160).use { autoRendered ->
                                val cpuHdr = cpuRendered.hdrPlane()
                                val autoHdr = autoRendered.hdrPlane()
                                assertEquals(cpuHdr.size, autoHdr.size)
                                for (i in cpuHdr.indices) {
                                    val tol = 5e-5f * maxOf(1.0f, abs(cpuHdr[i]))
                                    assertTrue("HDR mismatch at $i: cpu=${cpuHdr[i]} auto=${autoHdr[i]}", abs(cpuHdr[i] - autoHdr[i]) <= tol)
                                }
                                val pairRef = NativeHDRBridge.retain(autoRendered)
                                val hwBuf = pairRef.withHandle { handle ->
                                    NativeHDRBridge.displayPairHardwareBuffer(
                                        handle,
                                        4.0f,
                                        autoRendered.contentHeadroom,
                                        0,
                                        null,
                                    )
                                }
                                if (hwBuf != null) {
                                    try {
                                        assertEquals(HardwareBuffer.RGBA_FP16, hwBuf.format)
                                        assertEquals(autoRendered.width, hwBuf.width)
                                        assertEquals(autoRendered.height, hwBuf.height)
                                        val directWrapped = Bitmap.wrapHardwareBuffer(
                                            hwBuf,
                                            ColorSpace.get(ColorSpace.Named.LINEAR_EXTENDED_SRGB),
                                        )
                                        assertNotNull(directWrapped)
                                        assertEquals(Bitmap.Config.HARDWARE, directWrapped!!.config)
                                        assertEquals(autoRendered.width, directWrapped.width)
                                        assertEquals(autoRendered.height, directWrapped.height)
                                        directWrapped.recycle()
                                    } finally {
                                        hwBuf.close()
                                    }
                                }
                                val stats = HDRStatistics.analyze(autoRendered)
                                val frame = HDRPreviewFrame(
                                    width = autoRendered.width,
                                    height = autoRendered.height,
                                    hdr = null,
                                    sdr = null,
                                    contentHeadroom = autoRendered.contentHeadroom,
                                    sourceHeadroom = autoRendered.sourceHeadroom,
                                    statistics = stats,
                                    nativePair = pairRef,
                                )
                                val hwBitmap = HDRBitmapAdapter.bitmap(frame, HDRDisplayParameters(4.0f), preferHardwareBuffer = true)
                                assertNotNull(hwBitmap)
                                assertEquals(autoRendered.width, hwBitmap!!.width)
                                assertEquals(autoRendered.height, hwBitmap.height)
                                if (hwBuf != null) {
                                    assertEquals(Bitmap.Config.HARDWARE, hwBitmap.config)
                                }
                                hwBitmap.recycle()

                                val swBitmap = HDRBitmapAdapter.bitmap(frame, HDRDisplayParameters(4.0f), preferHardwareBuffer = false)
                                assertNotNull(swBitmap)
                                assertEquals(Bitmap.Config.RGBA_F16, swBitmap!!.config)
                                swBitmap.recycle()
                            }
                        }
                    }
                }
            }
        } finally { root.deleteRecursively() }
    }
}
