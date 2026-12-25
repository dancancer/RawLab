package com.rawlab.android.engine

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Gainmap
import android.graphics.Paint
import android.os.Build
import android.os.SystemClock
import android.util.Base64
import androidx.exifinterface.media.ExifInterface
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.RasterMask
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.zip.DeflaterOutputStream
import kotlin.system.measureTimeMillis

class SubjectMaskPictureInstrumentedTest {
    private val instrumentation = InstrumentationRegistry.getInstrumentation()
    private val root = File(instrumentation.targetContext.cacheDir, "subject-picture-${System.nanoTime()}").apply { mkdirs() }

    @After fun cleanUp() { root.deleteRecursively() }

    /** 把图上的红色标记当成识别结果，画回裁剪旋转过的照片：正好盖住标记，才说明蒙版对得上照片。 */
    @Test fun aMaskMadeFromThePictureFitsTheEditedPhoto() = runBlocking {
        val lenses = File(root, "lenses").apply { mkdirs() }
        File(lenses, "test.xml").writeText("""<lensdatabase version="1">
            <mount><name>RawLab Test</name></mount>
            <camera><maker>RawLab</maker><model>Test Camera</model><mount>RawLab Test</mount><cropfactor>1</cropfactor></camera>
            <lens><maker>RawLab</maker><model>Test 24mm f/2.8</model><mount>RawLab Test</mount><cropfactor>1</cropfactor>
            <calibration><distortion model="poly3" focal="24" k1="-0.12"/></calibration></lens>
            </lensdatabase>""")
        val edits = EditSettings(
            lens = LensSettings(distortion = true),
            geometry = GeometrySettings(cropX = 0.25f, cropY = 0.15f, cropWidth = 0.7f, cropHeight = 0.8f, quarterTurns = 1, straightenDegrees = 4f),
        )
        for (hdr in listOf(false, true).filter { !it || Build.VERSION.SDK_INT >= 34 }) {
            val photo = photo(hdr)
            assertEquals(hdr, NativeHDRBridge.probeSource(photo, raw = false) != null)
            val picture = renderSubjectPicture(photo, PhotoInputKind.RASTER, edits) { NativeProcessor(NativeProcessor.CPU, lenses) }
            assertEquals(SubjectMaskEngine.MAX_LONG_EDGE, maxOf(picture.width, picture.height))
            val mask = ByteArray(picture.width * picture.height)
            for ((index, pixel) in picture.pixels().withIndex()) if (isMarker(pixel)) mask[index] = -1
            val zlib = ByteArrayOutputStream().also { bytes -> DeflaterOutputStream(bytes).use { it.write(mask) } }.toByteArray()
            val raster = RasterMask(picture.width, picture.height, Base64.encodeToString(zlib, Base64.NO_WRAP))
            val masked = edits.copy(localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(
                components = listOf(LocalMaskComponent(id = "subject", kind = MaskComponentKind.RASTER, raster = raster)),
            ))))
            NativeProcessor(NativeProcessor.CPU, lenses).use { processor ->
                val shown = processor.preview(photo, null, edits, 1200, false, PhotoInputKind.RASTER).bitmap()
                // HDR 照片裁剪后比蒙版区域小，界面上也是把区域缩放到照片的位置。
                val area = requireNotNull(processor.renderMaskOverlay(photo, null, masked, 1200, inputKind = PhotoInputKind.RASTER))
                    .let { Bitmap.createScaledBitmap(it, shown.width, shown.height, true) }
                val marker = shown.pixels().map(::isMarker)
                val covered = area.pixels().map { Color.alpha(it) > 70 }
                val size = marker.count { it }
                val wrong = marker.indices.count { marker[it] != covered[it] }
                assertTrue("The marker is in the crop, $size", size > 5000)
                assertTrue("hdr=$hdr: $wrong wrong pixels for a marker of $size", wrong < size / 20)
            }
        }
    }

    @Test fun cancellingStopsTheRenderAndTheProcessorIsAlwaysClosed() = runBlocking {
        val photo = File(root, "photo.RAW")
        instrumentation.context.assets.open("sample.RAW").use { input -> photo.outputStream().use(input::copyTo) }
        val created = LinkedBlockingQueue<NativeProcessor>()
        suspend fun render(beforeStart: () -> Unit = {}) = renderSubjectPicture(photo, PhotoInputKind.RAW, EditSettings()) {
            NativeProcessor(NativeProcessor.CPU).also { created.put(it); beforeStart() }
        }
        val full = measureTimeMillis { render() }
        assertEquals("Closed before detection starts", 0L, created.take().sessionHandle())

        val held = CountDownLatch(1)
        val job = launch(Dispatchers.Default) { render { held.await() } }
        val processor = created.take()
        // 占住处理器，出图在取消之后才真正开始：没有停下的话要花完整的时间。
        synchronized(processor) {
            val generation = processor.cancellationGeneration()
            held.countDown()
            SystemClock.sleep(300)
            job.cancel()
            val deadline = SystemClock.uptimeMillis() + 5_000
            while (processor.cancellationGeneration() == generation && SystemClock.uptimeMillis() < deadline) SystemClock.sleep(5)
            assertTrue("Cancelling reaches the processor", processor.cancellationGeneration() != generation)
        }
        val stopping = measureTimeMillis { job.join() }
        assertTrue("Stopped in $stopping of $full ms", stopping < full / 2)
        assertEquals(0L, processor.sessionHandle())
    }

    private fun photo(hdr: Boolean): File {
        val bitmap = Bitmap.createBitmap(2400, 1600, Bitmap.Config.ARGB_8888).apply { eraseColor(Color.GRAY) }
        Canvas(bitmap).drawRect(1750f, 250f, 2050f, 500f, Paint().apply { color = Color.rgb(220, 30, 30) })
        if (hdr && Build.VERSION.SDK_INT >= 34) {
            val gain = Bitmap.createBitmap(600, 400, Bitmap.Config.ARGB_8888).apply { eraseColor(Color.BLACK) }
            bitmap.gainmap = Gainmap(gain).apply { setRatioMax(4f, 4f, 4f); setDisplayRatioForFullHdr(4f) }
        }
        val file = File(root, "photo-$hdr.jpg")
        file.outputStream().use { assertTrue(bitmap.compress(Bitmap.CompressFormat.JPEG, 95, it)) }
        ExifInterface(file).apply {
            setAttribute(ExifInterface.TAG_MAKE, "RawLab"); setAttribute(ExifInterface.TAG_MODEL, "Test Camera")
            setAttribute(ExifInterface.TAG_LENS_MODEL, "Test 24mm f/2.8")
            setAttribute(ExifInterface.TAG_FOCAL_LENGTH, "24/1"); setAttribute(ExifInterface.TAG_F_NUMBER, "28/10")
            saveAttributes()
        }
        return file
    }

    private fun Bitmap.pixels() = IntArray(width * height).also { getPixels(it, 0, width, 0, 0, width, height) }
    private fun isMarker(pixel: Int) = Color.red(pixel) > 150 && Color.green(pixel) < 80
}
