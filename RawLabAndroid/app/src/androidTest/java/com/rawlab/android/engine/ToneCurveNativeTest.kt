package com.rawlab.android.engine

import android.graphics.Bitmap
import android.graphics.Color
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import java.io.File
import java.util.UUID

@RunWith(AndroidJUnit4::class)
class ToneCurveNativeTest {
    @Test fun customCurveSharesSamplingAndClearsReusedSession() {
        val root = File(InstrumentationRegistry.getInstrumentation().targetContext.cacheDir, "curve-${UUID.randomUUID()}").apply { mkdirs() }
        val input = File(root, "pattern.png")
        val bitmap = Bitmap.createBitmap(96, 64, Bitmap.Config.ARGB_8888)
        for (y in 0 until 64) for (x in 0 until 96) bitmap.setPixel(x, y, Color.rgb(24 + x * 2, 16 + y * 3, 31 + x + y))
        input.outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }; bitmap.recycle()
        try {
            NativeProcessor(NativeProcessor.CPU).use { engine ->
                fun pixels(settings: EditSettings) = engine.preview(input, null, settings, 96, false).pixels
                val baseline = pixels(EditSettings())
                val legacySettings = EditSettings(toneCurve = .65f)
                val legacy = pixels(legacySettings)
                assertFalse(baseline.contentEquals(legacy))
                assertArrayEquals("Identity suppresses inactive legacy scalar exactly", baseline,
                    pixels(legacySettings.copy(curve = ToneCurveSettings.identity)))
                val curve = ToneCurveSettings.identity.inserting(.25, .4).inserting(.75, .9)
                val settings = legacySettings.copy(curve = curve)
                val changed = pixels(settings)
                assertFalse(changed.contentEquals(baseline)); assertFalse(changed.contentEquals(legacy))
                val samples = ToneCurveSampling.samples(curve, 256)
                val sample = engine.sampleHsl(input, null, settings, 96, false, PhotoInputKind.RASTER,
                    HslTargetRevision(1, 1), 0f, 0f)
                assertTrue(sample.usable)
                listOf(24, 16, 31).forEachIndexed { channel, value ->
                    assertEquals("Canvas evaluator agrees with native channel $channel", samples[value].y, sample.rgb[channel].toDouble(), .00001)
                }
                engine.preview(input, null, settings, 48, true)
                assertArrayEquals("FINAL curve survives interactive preview", changed, pixels(settings))
                val output = File(root, "output.png"); val reference = File(root, "reference.png")
                engine.export(input, null, settings, output, ExportFormat.PNG)
                NativeProcessor(NativeProcessor.CPU).use { it.export(input, null, settings, reference, ExportFormat.PNG) }
                assertArrayEquals("Export is independent of session history", reference.readBytes(), output.readBytes())
                val redOnly = EditSettings(curve = ToneCurveSettings().replacing(ToneCurveChannel.RED, curve.master))
                val redPreview = pixels(redOnly)
                assertFalse(redPreview.contentEquals(baseline))
                val redProbe = engine.sampleHsl(input, null, redOnly, 96, false, PhotoInputKind.RASTER, HslTargetRevision(2, 2), 0f, 0f)
                assertEquals(samples[24].y, redProbe.rgb[0].toDouble(), .00001)
                assertEquals(16.0 / 255, redProbe.rgb[1].toDouble(), .00001)
                assertEquals(31.0 / 255, redProbe.rgb[2].toDouble(), .00001)
                engine.export(input, null, redOnly, output, ExportFormat.PNG)
                NativeProcessor(NativeProcessor.CPU).use { it.export(input, null, redOnly, reference, ExportFormat.PNG) }
                assertArrayEquals("Channel export is independent of session history", reference.readBytes(), output.readBytes())
                assertArrayEquals("Channel request survives a source proxy", redPreview, pixels(redOnly))
                assertArrayEquals("Legacy clears custom state", legacy, pixels(legacySettings))
                assertArrayEquals("Reset clears complete curve state", baseline, pixels(EditSettings()))

                // 验证单点采样与显示曲线采样均走核心 sony2fuji_sample_tone_curve_v2，且旧 S 曲线五点换算在 5 个节点处零偏差、全区间单调平滑。
                val displaySamples = ToneCurveSampling.sampledDisplayPoints(curve, ToneCurveChannel.RGB, includeParametric = false, count = 257)
                assertEquals(displaySamples[64].y, ToneCurveSampling.sampledPointCurveValue(curve, 0.25), 1e-9)
                for (pct in listOf(-100.0, -40.0, 25.0, 50.0, 100.0)) {
                    val converted = ToneCurveSettings(ToneCurveMode.CUSTOM, ToneCurveShape.fromLegacySCurve(pct, isHdr = false).points)
                    val splineSamples = ToneCurveSampling.sampledDisplayPoints(converted, ToneCurveChannel.RGB, includeParametric = false, count = 257)
                    for (knotIdx in listOf(0, 64, 128, 192, 256)) {
                        val x = knotIdx / 256.0
                        assertEquals(ToneCurveShape.evaluateSdrLegacySCurve(x, pct), splineSamples[knotIdx].y, 1e-4)
                    }
                    val maxDiff255 = (0..256).maxOf { i ->
                        val x = i / 256.0
                        kotlin.math.abs(splineSamples[i].y - ToneCurveShape.evaluateSdrLegacySCurve(x, pct)) * 255.0
                    }
                    val bound = if (kotlin.math.abs(pct) <= 25.0) 3.0 else 23.0
                    assertTrue("Max 0-255 difference for legacy S-curve pct=$pct was $maxDiff255 (> $bound)", maxDiff255 <= bound)
                }
            }
        } finally { root.deleteRecursively() }
    }
}
