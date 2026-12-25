package com.rawlab.android.raster

import android.content.ContentValues
import android.graphics.Color
import android.graphics.ImageDecoder
import android.os.Debug
import android.provider.MediaStore
import androidx.exifinterface.media.ExifInterface
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.engine.DisplayLensMetadata
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.photo.PhotoInfoReader
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import java.io.File
import java.io.IOException
import java.nio.ByteBuffer
import java.util.UUID
import kotlin.math.abs
import org.junit.Assert.*
import org.junit.Assume.assumeTrue
import org.junit.Test

/** 图卡由 lutools/tests/fixtures/heif/generate-chart.py 生成：存储为 128x96，容器要求逆时针转 90 度。 */
class HeifInstrumentedTest {
    @Test fun systemKeepsDecodingTheHeifItCanRead() = withDirectory { root ->
        val input = asset(root, READABLE)
        val system = ImageDecoder.decodeBitmap(ImageDecoder.createSource(input)) { decoder, _, _ ->
            decoder.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
        }
        try {
            RasterImageDecoder.decode(input).use { decoded ->
                assertEquals(1, decoded.pixelFormat)
                assertTrue("same pixels as the system decoder", system.sameAs(decoded.bitmap))
            }
            NativeHeif.decode(input).use { core ->
                assertEquals(system.width to system.height, core.width to core.height)
                for (y in 0 until system.height step 5) for (x in 0 until system.width step 5) {
                    val expected = system.getPixel(x, y)
                    if (nearPatchEdge(x, y)) continue
                    assertNear("core and system at $x,$y", rgb(expected), rgb(core.bitmap.getPixel(x, y)), 3)
                }
            }
        } finally { system.recycle() }
    }

    @Test fun coreDecodesTheHeifThatTheSystemCannotRead() = withDirectory { root ->
        val input = asset(root, CAMERA)
        RasterImageDecoder.validateMetadata(input)
        RasterImageDecoder.decode(input).use { decoded ->
            assertEquals("10-bit samples stay deep", 2, decoded.pixelFormat)
            assertChart(decoded)
        }
        NativeProcessor(NativeProcessor.CPU).use { processor ->
            val bitmap = processor.preview(input, null, EditSettings(), 1600, false, PhotoInputKind.RASTER).bitmap()
            try {
                assertEquals(96 to 128, bitmap.width to bitmap.height)
                assertChart { x, y -> rgb(bitmap.getPixel(x, y)) }
            } finally { bitmap.recycle() }
        }
    }

    // 同样的像素换一个品牌，系统就在另一处失败：heix 在读文件头时，heic 的 4:2:2 到取像素时。
    @Test fun coreTakesOverWhereverTheSystemFails() = withDirectory { root ->
        for (input in listOf(rebranded(root, CAMERA, "heic"), rebranded(root, READABLE, "heix"))) {
            RasterImageDecoder.validateMetadata(input)
            RasterImageDecoder.decode(input).use { assertChart(it) }
            NativeProcessor(NativeProcessor.CPU).use { processor ->
                val bitmap = processor.preview(input, null, EditSettings(), 1600, false, PhotoInputKind.RASTER).bitmap()
                try { assertChart { x, y -> rgb(bitmap.getPixel(x, y)) } } finally { bitmap.recycle() }
            }
        }
    }

    @Test fun unreadableHeifStillFails() = withDirectory { root ->
        val bytes = asset(root, CAMERA).readBytes()
        val truncated = File(root, "truncated.heic").apply { writeBytes(bytes.copyOf(bytes.size / 2)) }
        assertThrows(IOException::class.java) { RasterImageDecoder.decode(truncated) }
        val scrambled = File(root, "scrambled.heic").apply {
            val start = bytes.indexOf("mdat".toByteArray()) + 4
            writeBytes(bytes.copyOf().also { for (index in start until it.size) it[index] = (index * 37).toByte() })
        }
        assertThrows(IOException::class.java) { RasterImageDecoder.decode(scrambled) }
        assertThrows(IOException::class.java) { RasterImageDecoder.decode(asset(root, "chart-pq.heic")) }
        assertThrows(IOException::class.java) { RasterImageDecoder.decode(rebranded(root, "chart-pq.heic", "heic")) }
    }

    @Test fun heifAboveThePixelLimitIsRefusedBeforeDecoding() = withDirectory { root ->
        val size = ByteBuffer.allocate(8).putInt(128).putInt(96).array()
        val huge = ByteBuffer.allocate(8).putInt(20_000).putInt(10_000).array()
        val heixBytes = asset(root, CAMERA).readBytes().also { huge.copyInto(it, it.indexOf(size)) }
        val heixInput = File(root, "huge-heix.heic").apply { writeBytes(heixBytes) }
        val heixError = assertThrows(IOException::class.java) { RasterImageDecoder.decode(heixInput) }
        assertTrue(heixError.message, heixError.message.orEmpty().contains("pixel budget"))
        assertNull(RasterImageDecoder.orientedSize(heixInput))

        // 系统解码器能识别 heic 头并触发应用自身的像素上限拒绝，不能因此回退到核心。
        val heicBytes = asset(root, READABLE).readBytes().also { huge.copyInto(it, it.indexOf(size)) }
        val heicInput = File(root, "huge-heic.heic").apply { writeBytes(heicBytes) }
        val heicError = assertThrows(IOException::class.java) { RasterImageDecoder.decode(heicInput) }
        assertEquals("Image is too large", heicError.message)
        assertNull(RasterImageDecoder.orientedSize(heicInput))
    }

    @Test fun sizeAndCaptureDataComeFromTheContainer() = withDirectory { root ->
        for (input in charts(root)) {
            val name = input.name
            assertEquals(name, 96 to 128, NativeProcessor.probeNativeDimensions(input, PhotoInputKind.RASTER, EditSettings()))
            val lens = DisplayLensMetadata.read(input)
            assertEquals(name, "RawLab" to "Chart", lens.cameraMake to lens.cameraModel)
            assertEquals(name, 8, lens.sourceOrientation)
            val info = PhotoInfoReader.read(input)
            assertEquals(name, "2026:01:02 03:04:05", info.captureTime)
        }
    }

    @Test fun exportKeepsPixelsAndCaptureData() = withDirectory { root ->
        NativeProcessor(NativeProcessor.CPU).use { processor ->
            for (input in charts(root)) for (format in listOf(ExportFormat.JPEG, ExportFormat.TIFF)) {
                val output = File(root, "${input.name}.${format.extension}")
                processor.export(input, null, EditSettings(), output, format, inputKind = PhotoInputKind.RASTER)
                val exif = ExifInterface(output)
                assertEquals("$format", "RawLab" to "Chart",
                    exif.getAttribute(ExifInterface.TAG_MAKE) to exif.getAttribute(ExifInterface.TAG_MODEL))
                assertEquals("$format", 1, exif.getAttributeInt(ExifInterface.TAG_ORIENTATION, 1))
                RasterImageDecoder.decode(output).use { exported ->
                    assertEquals("$format", 96 to 128, exported.width to exported.height)
                    if (format == ExportFormat.JPEG) assertChart { x, y -> rgb(exported.bitmap.getPixel(x, y)) }
                }
            }
        }
    }

    @Test fun albumShowsAThumbnail() = withDirectory { root ->
        assumeTrue("scoped storage", android.os.Build.VERSION.SDK_INT >= 29)
        val resolver = context.contentResolver
        PhotoStorage(context).use { storage ->
            for (input in charts(root)) {
                val name = input.name
                val values = ContentValues().apply {
                    put(MediaStore.Images.Media.DISPLAY_NAME, "RawLab-test-${UUID.randomUUID()}.heic")
                    put(MediaStore.Images.Media.MIME_TYPE, "image/heic")
                }
                val uri = checkNotNull(resolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values))
                try {
                    resolver.openOutputStream(uri)!!.use { it.write(input.readBytes()) }
                    val thumbnail = storage.thumbnail(uri, 256)
                    assertNotNull(name, thumbnail)
                    assertTrue("$name is upright: ${thumbnail!!.width}x${thumbnail.height}", thumbnail.height > thumbnail.width)
                    if (name == CAMERA) {
                        val embedded = storage.thumbnail(uri, 48)!!
                        assertEquals(36 to 48, embedded.width to embedded.height)
                        // 自带缩略图的行序与主图相反，第一行显示的是图卡最后一行的颜色。
                        assertNear("the embedded thumbnail is used", PATCHES[2][0], rgb(embedded.getPixel(6, 41)), 6)
                        embedded.recycle()
                    }
                    thumbnail.recycle()
                } finally { resolver.delete(uri, null, null) }
            }
        }
    }

    @Test fun switchingPhotosGivesTheMemoryBack() = withDirectory { root ->
        val camera = asset(root, CAMERA)
        val readable = asset(root, READABLE)
        NativeProcessor(NativeProcessor.CPU).use { processor ->
            fun open(file: File) = processor.preview(file, null, EditSettings(), 256, false, PhotoInputKind.RASTER).bitmap().recycle()
            repeat(20) { open(camera); open(readable) }
            val before = Debug.getNativeHeapAllocatedSize()
            repeat(200) { open(camera); open(readable) }
            val growth = Debug.getNativeHeapAllocatedSize() - before
            // 一张图卡的 16 位像素约 98 KB，漏掉一份就会累计到近 20 MB。
            assertTrue("native heap grew by $growth bytes", growth < 5_000_000)
        }
    }

    private fun assertChart(decoded: DecodedRaster) {
        assertEquals(96 to 128, decoded.width to decoded.height)
        if (decoded.pixelFormat == 1) return assertChart { x, y -> rgb(decoded.bitmap.getPixel(x, y)) }
        val pixels = decoded.pixels as ByteBuffer
        assertChart { x, y ->
            IntArray(3) { channel -> ((pixels.getShort((y * decoded.width + x) * 8 + channel * 2).toInt() and 65535) + 128) / 257 }
        }
    }

    private fun assertChart(pixel: (Int, Int) -> IntArray) {
        for ((row, colors) in PATCHES.withIndex()) for ((column, expected) in colors.withIndex()) {
            // 存储坐标 (x, y) 转到显示坐标 (y, 127 - x)。
            val x = row * 32 + 16
            val y = 127 - (column * 32 + 16)
            assertNear("patch $row,$column", expected, pixel(x, y), 3)
        }
    }

    private fun nearPatchEdge(x: Int, y: Int) = x % 32 !in 4..27 || y % 32 !in 4..27

    private fun assertNear(message: String, expected: IntArray, actual: IntArray, tolerance: Int) {
        assertTrue("$message: ${expected.toList()} != ${actual.toList()}",
            expected.indices.all { abs(expected[it] - actual[it]) <= tolerance })
    }

    private fun rgb(color: Int) = intArrayOf(Color.red(color), Color.green(color), Color.blue(color))

    private fun ByteArray.indexOf(part: ByteArray): Int =
        (0..size - part.size).first { start -> part.indices.all { this[start + it] == part[it] } }

    private fun asset(root: File, name: String): File = File(root, name).apply {
        if (!exists()) InstrumentationRegistry.getInstrumentation().context.assets.open(name).use { input ->
            outputStream().use(input::copyTo)
        }
    }

    private fun charts(root: File) = listOf(asset(root, CAMERA), asset(root, READABLE),
        rebranded(root, CAMERA, "heic"), rebranded(root, READABLE, "heix"))

    private fun rebranded(root: File, name: String, brand: String): File = File(root, "$brand-$name").apply {
        writeBytes(asset(root, name).readBytes().also { brand.toByteArray().copyInto(it, 8) })
    }

    private fun withDirectory(block: (File) -> Unit) {
        val root = File(context.cacheDir, "heif-${UUID.randomUUID()}").apply { mkdirs() }
        try { block(root) } finally { root.deleteRecursively() }
    }

    private val context get() = InstrumentationRegistry.getInstrumentation().targetContext

    private companion object {
        const val CAMERA = "chart-422-10bit.heic"
        const val READABLE = "chart-420-8bit.heic"
        val PATCHES = listOf(
            listOf(intArrayOf(16, 16, 16), intArrayOf(90, 90, 90), intArrayOf(170, 170, 170), intArrayOf(245, 245, 245)),
            listOf(intArrayOf(200, 40, 40), intArrayOf(40, 160, 50), intArrayOf(40, 60, 200), intArrayOf(220, 190, 40)),
            listOf(intArrayOf(120, 60, 150), intArrayOf(30, 150, 160), intArrayOf(230, 150, 120), intArrayOf(60, 80, 60)),
        )
    }
}
