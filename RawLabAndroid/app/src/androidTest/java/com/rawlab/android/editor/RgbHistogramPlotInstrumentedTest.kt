package com.rawlab.android.editor

import android.graphics.Bitmap
import android.graphics.Color as AndroidColor
import android.util.Log
import androidx.activity.ComponentActivity
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.mutableStateOf
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.asAndroidBitmap
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.test.captureToImage
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.dp
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.canvas.RgbHistogramOverlay
import com.rawlab.android.editor.canvas.RgbHistogramPlot
import com.rawlab.android.engine.RgbHistogram
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import java.io.File
import kotlin.math.abs
import kotlin.math.roundToInt

class RgbHistogramPlotInstrumentedTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    // 基于统一规则三通道公式，仅把总像素差额补在第 0 级（不影响第 2..253 级平滑与定高），满足 fromNative 校验。
    private fun canonicalRenderHistogram(): RgbHistogram {
        val counts = IntArray(768)
        for (i in 0..255) {
            counts[i] = maxOf(0, 900 - 12 * abs(i - 70)) + if (i % 3 == 0) 60 else 0
            counts[256 + i] = maxOf(0, 800 - 9 * abs(i - 110)) + if (i % 4 == 1) 45 else 0
            counts[512 + i] = maxOf(0, 700 - 7 * abs(i - 160)) + if (i % 5 == 2) 80 else 0
        }
        counts[0] = 40000; counts[256] = 25000; counts[512] = 12000
        counts[1] = 300; counts[512 + 254] = 2500
        counts[255] = 5000; counts[256 + 255] = 9000; counts[512 + 255] = 20000
        val target = 120000
        for (ch in 0..2) {
            val sum = (0..255).sumOf { counts[ch * 256 + it] }
            counts[ch * 256] += target - sum
        }
        return requireNotNull(RgbHistogram.fromNative(400, 300, counts))
    }

    private fun expectedOverBlack(r: Int, g: Int, b: Int): Triple<Int, Int, Int> =
        Triple((r * 0.94).roundToInt(), (g * 0.94).roundToInt(), (b * 0.94).roundToInt())

    private fun assertPixelNear(bitmap: Bitmap, x: Int, y: Int, expected: Triple<Int, Int, Int>, label: String, tol: Int = 5) {
        val px = bitmap.getPixel(x, y)
        val r = AndroidColor.red(px)
        val g = AndroidColor.green(px)
        val b = AndroidColor.blue(px)
        assertTrue(
            "$label at ($x,$y): got ($r,$g,$b), expected $expected (tol=$tol)",
            abs(r - expected.first) <= tol && abs(g - expected.second) <= tol && abs(b - expected.third) <= tol
        )
    }

    @Test
    fun solidHistogramRendersExpectedColorsAndCursor() {
        val histogram = canonicalRenderHistogram()
        val cursorState = mutableStateOf<Float?>(null)
        compose.setContent {
            CompositionLocalProvider(LocalDensity provides Density(2f, 1f)) {
                Box(Modifier.size(310.dp, 68.dp)) {
                    RgbHistogramPlot(
                        histogram = histogram,
                        modifier = Modifier.size(310.dp, 68.dp),
                        luminanceCursor = cursorState.value,
                    )
                }
            }
        }
        compose.waitForIdle()
        val bmp = compose.onNodeWithTag("rgb-histogram-plot").captureToImage().asAndroidBitmap()
        assertEquals(620, bmp.width)
        assertEquals(136, bmp.height)

        // 单色（红、绿、蓝）、两色（红+绿、绿+蓝）、三色（灰）、空白黑底。
        val x70 = (70.0 / 255.0 * 620.0).roundToInt()
        assertPixelNear(bmp, x70, 30, expectedOverBlack(204, 78, 70), "single red")
        assertPixelNear(bmp, x70, 100, expectedOverBlack(206, 182, 84), "red+green")
        assertPixelNear(bmp, x70, 130, expectedOverBlack(158, 158, 162), "all three")

        val x110 = (110.0 / 255.0 * 620.0).roundToInt()
        assertPixelNear(bmp, x110, 40, expectedOverBlack(84, 166, 92), "single green")

        val x160 = (160.0 / 255.0 * 620.0).roundToInt()
        assertPixelNear(bmp, x160, 60, expectedOverBlack(70, 122, 204), "single blue")
        assertPixelNear(bmp, x160, 105, expectedOverBlack(84, 174, 186), "green+blue")

        val x220 = (220.0 / 255.0 * 620.0).roundToInt()
        assertPixelNear(bmp, x220, 15, Triple(0, 0, 0), "empty black", tol = 2)

        // 亮度指示线盖在直方图上方，白色线条不透明。
        cursorState.value = 0.5f
        compose.waitForIdle()
        val withCursor = compose.onNodeWithTag("rgb-histogram-plot").captureToImage().asAndroidBitmap()
        val midPx = withCursor.getPixel(310, 68)
        assertTrue(
            "expected bright white luminance cursor at x=310, got (${AndroidColor.red(midPx)},${AndroidColor.green(midPx)},${AndroidColor.blue(midPx)})",
            AndroidColor.red(midPx) > 220 && AndroidColor.green(midPx) > 220 && AndroidColor.blue(midPx) > 220
        )
    }

    @Test
    fun dumpBinsAndPopupIfRequested() {
        val args = InstrumentationRegistry.getArguments()
        val binsPath = args.getString("rawlab_bins_json") ?: return
        val outDirPath = args.getString("rawlab_dump_dir") ?: return
        val binsFile = File(binsPath)
        assertTrue("Missing bins.json at $binsPath", binsFile.exists())
        val outDir = File(outDirPath).apply { mkdirs() }
        val root = JSONObject(binsFile.readText())

        val currentHistogram = mutableStateOf(canonicalRenderHistogram())
        val showPopup = mutableStateOf(false)
        compose.setContent {
            RawLabTheme {
                if (showPopup.value) {
                    RgbHistogramOverlay(
                        histogram = currentHistogram.value,
                        before = false,
                        visible = true,
                        showToggle = false,
                        expandedOverride = true,
                        luminanceCursor = 0.55f,
                    )
                } else {
                    CompositionLocalProvider(LocalDensity provides Density(2f, 1f)) {
                        Box(Modifier.size(310.dp, 68.dp)) {
                            RgbHistogramPlot(
                                histogram = currentHistogram.value,
                                modifier = Modifier.size(310.dp, 68.dp),
                            )
                        }
                    }
                }
            }
        }
        compose.waitForIdle()

        var lakeHist: RgbHistogram? = null
        val keys = root.keys().asSequence().toList().sorted()
        for (name in keys) {
            val chArr = root.getJSONArray(name)
            val counts = IntArray(768)
            var total = 0L
            for (c in 0..2) {
                val arr = chArr.getJSONArray(c)
                for (b in 0..255) {
                    val v = arr.getInt(b)
                    counts[c * 256 + b] = v
                    if (c == 0) total += v.toLong()
                }
            }
            val hist = requireNotNull(RgbHistogram.fromNative(total.toInt(), 1, counts))
            if (name == "Lake_Reflections.ARW") lakeHist = hist
            currentHistogram.value = hist
            compose.waitForIdle()
            val bmp = compose.onNodeWithTag("rgb-histogram-plot").captureToImage().asAndroidBitmap()
            File(outDir, "$name.png").outputStream().use { bmp.compress(Bitmap.CompressFormat.PNG, 100, it) }
        }

        // 计时：测量真实 RgbHistogramPlot 重绘 20 次的平均耗时（含 Compose 渲染管线）。
        val benchHist = lakeHist ?: currentHistogram.value
        val startNs = System.nanoTime()
        repeat(20) { iter ->
            currentHistogram.value = benchHist
            compose.waitForIdle()
            if (iter == 0) {
                compose.onNodeWithTag("rgb-histogram-plot").captureToImage()
            }
        }
        val avgMs = (System.nanoTime() - startNs) / 1e6 / 20.0
        Log.i("RawLabHistBench", String.format("android plot idle avg=%.3f ms over 20 iters", avgMs))
        File(outDir, "bench.txt").writeText(String.format("plot_idle_avg_ms=%.3f\n", avgMs))

        // 同步截一张直方图弹出面板实景图。
        if (lakeHist != null && args.getString("rawlab_dump_popup") == "1") {
            currentHistogram.value = lakeHist
            showPopup.value = true
            compose.waitForIdle()
            val popupBmp = compose.onNodeWithTag("rgb-histogram-popup").captureToImage().asAndroidBitmap()
            File(outDir, "android-popup.png").outputStream().use { popupBmp.compress(Bitmap.CompressFormat.PNG, 100, it) }
        }
    }
}
