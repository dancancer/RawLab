package com.rawlab.android.raster

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.EditSettings
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith

@RunWith(AndroidJUnit4::class)
class MpfThumbnailInstrumentedTest {
    @Test fun motionPhotoTailsAfterRegisteredThumbnailsKeepThePrimaryPixels() {
        val root = testRoot(InstrumentationRegistry.getInstrumentation().targetContext, "mpf-tail")
        try {
            val primary = jpeg(48, 32, 0xff336699.toInt())
            val registered = withThumbnail(primary, jpeg(12, 8, 0xffcc3300.toInt()))
            val source = File(root, "primary.jpg").apply { writeBytes(primary) }
            NativeProcessor(NativeProcessor.CPU).use { processor ->
                val expected = processor.preview(source, null, EditSettings(), 1600, false, PhotoInputKind.RASTER)
                for ((index, tail) in listOf(byteArrayOf(0, 0, 0, 24) + "ftypmp42".toByteArray(), "SEFT".toByteArray()).withIndex()) {
                    val input = File(root, "tail-$index.jpg").apply { writeBytes(registered + tail) }
                    val frame = processor.preview(input, null, EditSettings(), 1600, false, PhotoInputKind.RASTER)
                    assertArrayEquals(expected.pixels, frame.pixels)
                }
                val extra = File(root, "extra.jpg").apply { writeBytes(registered + jpeg(4, 3, 0xff000000.toInt())) }
                val extraFrame = processor.preview(extra, null, EditSettings(), 1600, false, PhotoInputKind.RASTER)
                assertArrayEquals(expected.pixels, extraFrame.pixels)
            }
        } finally { root.deleteRecursively() }
    }

    @Test fun cameraThumbnailDoesNotReplaceThePrimaryImageInPreviewOrExport() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val root = testRoot(context, "mpf-thumbnail")
        val source = File(root, "primary.jpg")
        val input = File(root, "camera.jpg")
        val output = File(root, "output.png")
        val primary = jpeg(48, 32, 0xff336699.toInt())
        source.writeBytes(primary)
        input.writeBytes(withThumbnail(primary, jpeg(12, 8, 0xffcc3300.toInt())))
        try {
            for (mode in listOf(NativeProcessor.CPU, NativeProcessor.AUTO)) {
                NativeProcessor(mode).use { processor ->
                    val reference = processor.preview(source, null, EditSettings(), 1600, false, PhotoInputKind.RASTER)
                    val frame = processor.preview(input, null, EditSettings(), 1600, false, PhotoInputKind.RASTER)
                    assertEquals(48, frame.width)
                    assertEquals(32, frame.height)
                    if (mode == NativeProcessor.CPU) {
                        assertEquals(0, frame.backend)
                    } else {
                        assertTrue("AUTO raster preview reports CPU or GLES backend", frame.backend in listOf(0, 2))
                    }
                    assertEquals("Source and MPF preview should select the same backend", reference.backend, frame.backend)
                    assertArrayEquals(reference.pixels, frame.pixels)
                    val exportBackend = processor.export(input, null, EditSettings(), output,
                        ExportFormat.PNG, null, PhotoInputKind.RASTER)
                    if (mode == NativeProcessor.CPU) {
                        assertEquals(0, exportBackend)
                    } else {
                        assertTrue("AUTO raster export reports CPU or GLES backend", exportBackend in listOf(0, 2))
                    }
                    val exported = checkNotNull(BitmapFactory.decodeFile(output.path))
                    try {
                        assertEquals(48, exported.width)
                        assertEquals(32, exported.height)
                        // Compare via NativeFrame.pixels (handles HARDWARE bitmaps without recycling backingBitmap).
                        assertFrameMatchesBitmap(reference, exported, if (reference.backend == 2 || exportBackend == 2) 1 else 0)
                    }
                    finally { exported.recycle() }
                }
            }
        } finally { root.deleteRecursively() }
    }

    @Test fun cameraMpfWithoutRepresentativeFlagPreservesPrimaryPixels() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val root = testRoot(context, "mpf-panasonic")
        try {
            val primary = jpeg(48, 32, 0xff336699.toInt())
            val cameraMpf = withThumbnail(primary, jpeg(12, 8, 0xffcc3300.toInt()))
            val index = ByteBuffer.wrap(cameraMpf).order(ByteOrder.LITTLE_ENDIAN)
            index.putInt(60, 0x80030000.toInt())
            val trailer = ByteArray(401) { 0x2a }
            byteArrayOf(0xdc.toByte(), 0xff.toByte(), 0, 0x36, 0x73).copyInto(trailer)
            val source = File(root, "camera.jpg").apply { writeBytes(cameraMpf + trailer) }
            RasterImageDecoder.decode(source).use { decoded ->
                assertEquals(48, decoded.width)
                assertEquals(32, decoded.height)
                assertPixelClose(0xff336699.toInt(), decoded.bitmap.getPixel(24, 16), 8,
                    "Raster import must decode the MPF primary image")
            }

            index.putInt(84, -1) // Thumbnail offset beyond the file.
            val malformed = File(root, "bad-index.jpg").apply { writeBytes(cameraMpf + trailer) }
            assertThrows(IOException::class.java) {
                RasterImageDecoder.decode(malformed).close()
            }
        } finally { root.deleteRecursively() }
    }

    @Test fun oemAndroidMpfWithAttributeIfdAndUndefinedAuxTypeDecodesPrimary() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val root = testRoot(context, "mpf-oem-android")
        try {
            val primary = jpeg(48, 32, 0xff336699.toInt())
            val oemMpf = withThumbnail(primary, jpeg(12, 8, 0xffcc3300.toInt()))
            val index = ByteBuffer.wrap(oemMpf).order(ByteOrder.LITTLE_ENDIAN)
            // Patch next-IFD pointer (MP Attribute IFD), clear primary parent/representative bits,
            // and mark auxiliary as OEM undefined type 0x000000 without child flag.
            index.putInt(56, 50)
            index.putInt(60, 0x00030000)
            index.putInt(76, 0x00000000)
            val source = File(root, "oem-watermark.jpg").apply { writeBytes(oemMpf) }
            RasterImageDecoder.decode(source).use { decoded ->
                assertEquals(48, decoded.width)
                assertEquals(32, decoded.height)
                assertPixelClose(0xff336699.toInt(), decoded.bitmap.getPixel(24, 16), 8,
                    "OEM Android MPF with attribute IFD and type-0 auxiliary must decode primary image")
            }
        } finally { root.deleteRecursively() }
    }

    @Test fun stalePrimarySizeAfterExifStripDecodesPrimary() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val root = testRoot(context, "mpf-stale-primary-size")
        try {
            val primary = jpeg(48, 32, 0xff336699.toInt())
            val cameraMpf = withThumbnail(primary, jpeg(12, 8, 0xffcc3300.toInt()))
            val bigExif = app1Segment("Exif\u0000\u0000" + "A".repeat(120))
            val smallExif = app1Segment("Exif\u0000\u0000" + "A".repeat(20))
            val withBigExif = cameraMpf.copyOfRange(0, 2) + bigExif + cameraMpf.copyOfRange(2, cameraMpf.size)
            val originalPrimarySize = ByteBuffer.wrap(withBigExif).order(ByteOrder.LITTLE_ENDIAN)
                .getInt(64 + bigExif.size) + bigExif.size
            ByteBuffer.wrap(withBigExif).order(ByteOrder.LITTLE_ENDIAN)
                .putInt(64 + bigExif.size, originalPrimarySize)
            // 模拟微信等 EXIF 脱敏工具裁剪 APP1 但未更新 APP2(MPF) 主图长度，导致声明终点覆盖附带图起点。
            val stripped = withBigExif.copyOfRange(0, 2) + smallExif +
                withBigExif.copyOfRange(2 + bigExif.size, withBigExif.size)
            val source = File(root, "exif-stripped-mpf.jpg").apply { writeBytes(stripped) }
            RasterImageDecoder.decode(source).use { decoded ->
                assertEquals(48, decoded.width)
                assertEquals(32, decoded.height)
                assertPixelClose(0xff336699.toInt(), decoded.bitmap.getPixel(24, 16), 8,
                    "MPF JPEG with stale primary size after APP1 stripping must decode primary image")
            }
        } finally { root.deleteRecursively() }
    }

    private fun app1Segment(payload: String): ByteArray {
        val body = payload.toByteArray(Charsets.ISO_8859_1)
        val len = body.size + 2
        return byteArrayOf(-1, 0xe1.toByte(), (len ushr 8).toByte(), len.toByte()) + body
    }

    private fun jpeg(width: Int, height: Int, color: Int): ByteArray {
        val bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        return try {
            bitmap.eraseColor(color)
            ByteArrayOutputStream().use { output ->
                check(bitmap.compress(Bitmap.CompressFormat.JPEG, 95, output))
                output.toByteArray()
            }
        } finally { bitmap.recycle() }
    }

    private fun withThumbnail(primary: ByteArray, thumbnail: ByteArray): ByteArray {
        val payload = ByteArray(86)
        "MPF\u0000II".toByteArray().copyInto(payload)
        val buffer = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN)
        buffer.putShort(6, 42); buffer.putInt(8, 8); buffer.putShort(12, 3)
        buffer.putShort(14, 0xb000.toShort()); buffer.putShort(16, 7); buffer.putInt(18, 4)
        "0100".toByteArray().copyInto(payload, 22)
        buffer.putShort(26, 0xb001.toShort()); buffer.putShort(28, 4); buffer.putInt(30, 1); buffer.putInt(34, 2)
        buffer.putShort(38, 0xb002.toShort()); buffer.putShort(40, 7); buffer.putInt(42, 32); buffer.putInt(46, 50)
        val primaryEnd = primary.size + payload.size + 4
        buffer.putInt(54, 0xa0030000.toInt()); buffer.putInt(58, primaryEnd); buffer.putShort(66, 2)
        buffer.putInt(70, 0x40010002); buffer.putInt(74, thumbnail.size); buffer.putInt(78, primaryEnd + 17 - 10)
        val segment = byteArrayOf(-1, -30, 0, 88) + payload
        return primary.copyOfRange(0, 2) + segment + primary.copyOfRange(2, primary.size) + ByteArray(17) + thumbnail
    }
}
