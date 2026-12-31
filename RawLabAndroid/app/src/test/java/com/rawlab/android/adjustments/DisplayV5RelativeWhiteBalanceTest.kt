package com.rawlab.android.adjustments

import com.rawlab.android.editor.EditorAdjustmentRules
import com.rawlab.android.editor.EditorResetContext
import com.rawlab.android.editor.EditorResetScope
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.ProcessingIdentity
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.Locale
import kotlin.math.roundToInt

class DisplayV5RelativeWhiteBalanceTest {
    private fun loadFixture(): JSONObject {
        val candidates = listOf(
            File("../Shared/fixtures/display-v5-wb-scale-v1.json"),
            File("../../Shared/fixtures/display-v5-wb-scale-v1.json"),
            File("Shared/fixtures/display-v5-wb-scale-v1.json"),
        )
        val file = candidates.firstOrNull { it.isFile }
            ?: error("Could not locate Shared/fixtures/display-v5-wb-scale-v1.json from ${File(".").absolutePath}")
        return JSONObject(file.readText())
    }

    @Test
    fun sharedFixtureScaleAndConversionsMatch() {
        val doc = loadFixture()
        val scale = doc.getJSONObject("scale")
        assertEquals(scale.getDouble("zero_kelvin"), DisplayV5RelativeWhiteBalance.zeroKelvin, 0.0)
        assertEquals(scale.getDouble("mired_per_unit"), DisplayV5RelativeWhiteBalance.miredPerUnit, 0.0)
        assertEquals(scale.getDouble("min_slider"), DisplayV5RelativeWhiteBalance.sliderMin, 0.0)
        assertEquals(scale.getDouble("max_slider"), DisplayV5RelativeWhiteBalance.sliderMax, 0.0)

        val roundtrip = doc.getJSONArray("roundtrip_cases")
        for (i in 0 until roundtrip.length()) {
            val item = roundtrip.getJSONObject(i)
            val u = item.getInt("slider")
            val expK = item.getDouble("kelvin")
            val exact = item.getBoolean("exact")
            val k = DisplayV5RelativeWhiteBalance.kelvinFromSlider(u.toFloat())
            val uBack = DisplayV5RelativeWhiteBalance.sliderFromKelvin(k)
            if (exact) {
                assertEquals(expK.toFloat(), k, 0f)
                assertEquals(0f, uBack, 0f)
            } else {
                assertEquals(expK, k.toDouble(), 0.05)
                assertEquals(u, uBack.roundToInt())
            }
        }

        val outOfRange = doc.getJSONArray("out_of_range_cases")
        for (i in 0 until outOfRange.length()) {
            val item = outOfRange.getJSONObject(i)
            assertEquals(
                item.getDouble("expected_slider").toFloat(),
                DisplayV5RelativeWhiteBalance.sliderFromKelvin(item.getDouble("kelvin")),
                0f,
            )
        }
    }

    @Test
    fun all201IntegersRoundTripThroughFloat32AndZeroIsExact6500() {
        assertEquals(6500f, DisplayV5RelativeWhiteBalance.kelvinFromSlider(0f), 0f)
        assertEquals(0f, DisplayV5RelativeWhiteBalance.sliderFromKelvin(6500f), 0f)
        for (u in -100..100) {
            val k: Float = DisplayV5RelativeWhiteBalance.kelvinFromSlider(u.toFloat())
            val uBack: Float = DisplayV5RelativeWhiteBalance.sliderFromKelvin(k)
            assertEquals("float32 round-trip for u=$u (k=$k, uBack=$uBack)", u, uBack.roundToInt())
            val expected = when {
                u > 0 -> "+$u"
                u < 0 -> "$u"
                else -> "0"
            }
            assertEquals(expected, DisplayV5RelativeWhiteBalance.formattedSlider(uBack, Locale.ROOT))
        }
    }

    @Test
    fun gatingPreservesRawV5RasterV4AndHdr() {
        assertTrue(DisplayV5RelativeWhiteBalance.usesRelativeSlider(isRaw = false, isHDREditing = false, processingVersion = 5))
        assertFalse(DisplayV5RelativeWhiteBalance.usesRelativeSlider(isRaw = false, isHDREditing = false, processingVersion = 4))
        assertFalse(DisplayV5RelativeWhiteBalance.usesRelativeSlider(isRaw = true, isHDREditing = false, processingVersion = 5))
        assertFalse(DisplayV5RelativeWhiteBalance.usesRelativeSlider(isRaw = false, isHDREditing = true, processingVersion = 5))
    }

    @Test
    fun outOfRangeValuesPreserveStorageAndResetClearsModified() {
        val old = EditSettings(processing = ProcessingIdentity.V5, customWb = false, temperature = 2000f, tint = 130f)
        assertEquals(-100f, DisplayV5RelativeWhiteBalance.sliderFromKelvin(old.temperature), 0f)
        assertEquals(100f, DisplayV5RelativeWhiteBalance.clampedTint(old.tint), 0f)
        assertEquals(2000f, old.temperature, 0f)
        assertEquals(130f, old.tint, 0f)

        val reset = old.copy(
            temperature = DisplayV5RelativeWhiteBalance.kelvinFromSlider(0f),
            tint = 0f,
            customWb = false,
        )
        assertEquals(6500f, reset.temperature, 0f)
        val ctx = EditorResetContext(input = PhotoInputKind.RASTER, defaults = EditSettings(processing = ProcessingIdentity.V5), asShot = null)
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.Tool(8), reset, ctx))
    }

    @Test
    fun transferSummaryFormatsV5RelativeRasterWithoutKelvin() {
        val k37 = DisplayV5RelativeWhiteBalance.kelvinFromSlider(37f).toDouble()
        val v5Raster = AdjustmentPayload(
            source = AdjustmentSource(identifier = "a.jpg", isRaw = false, processingVersion = 5),
            values = mapOf(
                AdjustmentField.WHITE_BALANCE_MODE to AdjustmentValue.Text("relative"),
                AdjustmentField.TEMPERATURE to AdjustmentValue.Number(k37),
                AdjustmentField.TINT to AdjustmentValue.Number(-25.0),
            ),
        )
        val sV5 = AdjustmentSummary(v5Raster, Locale.ROOT)
        assertEquals("+37", sV5.valueText(AdjustmentField.TEMPERATURE))
        assertEquals("-25", sV5.valueText(AdjustmentField.TINT))

        val v4Raster = AdjustmentPayload(
            source = AdjustmentSource(identifier = "b.jpg", isRaw = false, processingVersion = 4),
            values = mapOf(
                AdjustmentField.WHITE_BALANCE_MODE to AdjustmentValue.Text("relative"),
                AdjustmentField.TEMPERATURE to AdjustmentValue.Number(k37),
                AdjustmentField.TINT to AdjustmentValue.Number(-25.0),
            ),
        )
        val sV4 = AdjustmentSummary(v4Raster, Locale.ROOT)
        assertTrue(sV4.valueText(AdjustmentField.TEMPERATURE).endsWith(" K"))

        val v5Raw = AdjustmentPayload(
            source = AdjustmentSource(identifier = "c.arw", isRaw = true, processingVersion = 5),
            values = mapOf(
                AdjustmentField.WHITE_BALANCE_MODE to AdjustmentValue.Text("temperature"),
                AdjustmentField.TEMPERATURE to AdjustmentValue.Number(5200.0),
                AdjustmentField.TINT to AdjustmentValue.Number(0.0),
            ),
        )
        val sRaw = AdjustmentSummary(v5Raw, Locale.ROOT)
        assertEquals("5200 K", sRaw.valueText(AdjustmentField.TEMPERATURE))
    }
}
