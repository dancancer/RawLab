package com.rawlab.android.engine

import android.graphics.BitmapFactory
import android.os.Bundle
import android.os.SystemClock
import androidx.exifinterface.media.ExifInterface
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.ExportMetadata
import com.rawlab.android.settings.EditSettings
import org.junit.Assume.assumeTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.security.MessageDigest
import kotlin.math.abs

/**
 * 发布门禁：在实体 GPU 设备上用应用的 NativeProcessor 打开一个罕见格式或超大 RAW，
 * 渲染 1280 预览并原尺寸导出 JPEG。只由 scripts/release/raw_gate.py 逐个样片、逐个 GPU 模式单独启动，
 * 普通 connectedAndroidTest 没有样片参数时跳过。样片缺失、校验不符或任何一步失败都判失败。
 */
@RunWith(AndroidJUnit4::class)
class RawGateInstrumentedTest {
    @Test fun opensPreviewsAndExportsSampleOnDeviceGpu() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val args = InstrumentationRegistry.getArguments()
        assumeTrue("Run through scripts/release/raw_gate.py", args.containsKey("rawGateFile"))
        val id = args.getString("rawGateId").orEmpty()
        val modeName = args.getString("rawGateMode") ?: "auto"
        val mode = when (modeName) {
            "auto" -> NativeProcessor.AUTO
            "force" -> NativeProcessor.FORCE
            "cpu" -> NativeProcessor.CPU
            else -> error("rawGateMode must be auto, force or cpu")
        }
        val input = File(args.getString("rawGateDir") ?: error("rawGateDir missing"), args.getString("rawGateFile")!!)
        val line = StringBuilder("RAW_GATE id=$id mode=$modeName")
        fun report(result: String) = instrumentation.sendStatus(2, Bundle().apply {
            putString("stream", "$line peak_rss_mb=${peakRssMb()} result=$result\n")
        })
        val output = File(instrumentation.targetContext.cacheDir, "raw-gate/$id.jpg")
        try {
            check(input.isFile) { "sample missing: ${input.path}" }
            check(input.length() == args.getString("rawGateBytes")?.toLong()) { "size differs from manifest" }
            check(sha256(input) == args.getString("rawGateSha256")) { "SHA-256 differs from manifest" }
            // 相册缩略图走单独的 LibRaw 打开路径（jni_sdr.cpp），缺失时相册改用渲染预览，只记录不判失败。
            val thumbnail = NativeProcessor.extractEmbeddedThumbnail(input, 512)
            line.append(" thumbnail=").append(thumbnail?.let { "${it.width}x${it.height}" } ?: "none")
            thumbnail?.recycle()
            val settings = EditSettings()
            NativeProcessor(mode).use { processor ->
                var started = SystemClock.elapsedRealtime()
                val frame = processor.preview(input, null, settings, 1280, false)
                line.append(" preview=${frame.width}x${frame.height} preview_backend=${backendName(frame.backend)}")
                    .append(" preview_ms=${SystemClock.elapsedRealtime() - started}")
                check(maxOf(frame.width, frame.height) == 1280) { "preview long edge is not 1280" }
                check(range(frame.pixels, 4) >= 16) { "preview is flat" }
                frame.bitmap().recycle()
                output.parentFile!!.mkdirs()
                output.delete()
                started = SystemClock.elapsedRealtime()
                val backend = processor.export(input, null, settings, output, ExportFormat.JPEG, null)
                line.append(" export_backend=${backendName(backend)} export_ms=${SystemClock.elapsedRealtime() - started}")
                val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                BitmapFactory.decodeFile(output.path, bounds)
                val megapixels = bounds.outWidth.toDouble() * bounds.outHeight / 1e6
                val ratio = megapixels / args.getString("rawGateMegapixels")!!.toDouble()
                line.append(" export=${bounds.outWidth}x${bounds.outHeight} mp_ratio=${"%.2f".format(ratio)}")
                check(abs(bounds.outWidth.toDouble() / bounds.outHeight / (frame.width.toDouble() / frame.height) - 1) <= .01) {
                    "export aspect differs from preview"
                }
                // 低于登记像素 80% 视为没有原尺寸导出（例如误走半尺寸解码）。
                check(ratio >= .8) { "export is not full size" }
                val sampled = BitmapFactory.decodeFile(output.path, BitmapFactory.Options().apply { inSampleSize = 8 })
                    ?: error("export JPEG does not decode")
                val pixels = IntArray(sampled.width * sampled.height).also {
                    sampled.getPixels(it, 0, sampled.width, 0, 0, sampled.width, sampled.height)
                }
                sampled.recycle()
                check(pixels.maxOf { (it shr 8) and 0xff } - pixels.minOf { (it shr 8) and 0xff } >= 16) { "export is flat" }
                val exportedExif = ExifInterface(output)
                val captureTagValues = ExportMetadata.tagsForExport(includeLocation = false, includeSerialNumbers = false)
                    .mapNotNull { tag -> exportedExif.getAttribute(tag)?.let { tag to it } }
                line.append(" capture_tags=${captureTagValues.size}")
                if (args.getString("rawGateDumpExif") == "true") {
                    val dump = buildString {
                        for ((tag, value) in captureTagValues) {
                            append("RAW_GATE_EXIF id=$id mode=$modeName $tag=$value\n")
                        }
                    }
                    instrumentation.sendStatus(2, Bundle().apply { putString("stream", dump) })
                }
            }
            report("PASS")
        } catch (error: Throwable) {
            line.append(" reason=\"${error.javaClass.simpleName}: ${error.message?.replace('"', '\'')}\"")
            report("FAIL")
            throw error
        } finally {
            output.delete()
        }
    }

    private fun backendName(backend: Int) = when (backend) { 0 -> "cpu"; 2 -> "gles"; else -> "backend$backend" }

    private fun range(rgba: ByteArray, channels: Int): Int {
        var lo = 255; var hi = 0
        val step = maxOf(1, rgba.size / channels / 65536) * channels
        for (i in rgba.indices step step) for (c in 0 until 3) {
            val value = rgba[i + c].toInt() and 0xff
            lo = minOf(lo, value); hi = maxOf(hi, value)
        }
        return hi - lo
    }

    private fun sha256(file: File): String = MessageDigest.getInstance("SHA-256").run {
        file.inputStream().use { stream ->
            val buffer = ByteArray(1 shl 20)
            while (true) { val read = stream.read(buffer); if (read < 0) break; update(buffer, 0, read) }
        }
        digest().joinToString("") { "%02x".format(it) }
    }

    // VmHWM 是进程 RSS 峰值，大样片的内存压力以此为准。
    private fun peakRssMb(): Long = File("/proc/self/status").readLines()
        .firstOrNull { it.startsWith("VmHWM:") }?.substringAfter(':')?.trim()?.substringBefore(' ')?.toLongOrNull()
        ?.div(1024) ?: -1
}
