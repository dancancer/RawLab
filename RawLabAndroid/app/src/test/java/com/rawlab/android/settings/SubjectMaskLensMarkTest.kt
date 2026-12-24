package com.rawlab.android.settings

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test

class SubjectMaskLensMarkTest {
    private val raster = RasterMask(1, 1, "eA==", source = "birefnet-lite-768/subject/1")

    private fun mark(lens: LensSettings, x3fMode: X3fMode = X3fMode.LEGACY, isX3f: Boolean = false) =
        SubjectMaskLensMark(EditSettings(lens = lens, x3fMode = x3fMode), isX3f)

    private fun stack(vararg rasters: RasterMask) = LocalMaskStackSettings(rasters.mapIndexed { index, raster ->
        LocalMaskLayer(id = "$index", components = listOf(LocalMaskComponent(id = "c$index", kind = MaskComponentKind.RASTER, raster = raster)))
    })

    /** 期望值与 SubjectMaskTests.swift 相同：两端算出来不一样，换设备打开就会误报。 */
    @Test fun marksAreTheSameAsOnTheIPhone() {
        fun source(lens: LensSettings, x3fMode: X3fMode = X3fMode.LEGACY, isX3f: Boolean = false) =
            mark(lens, x3fMode, isX3f).addTo(raster).source!!.removePrefix(raster.source!!)
        val on = LensSettings(distortion = true)
        assertEquals(";lens=off", source(LensSettings()))
        assertEquals(";lens=ed07aff9", source(on))
        assertEquals(";lens=120443e4", source(on.copy(autoCrop = false)))
        assertEquals(";lens=ba5724f5", source(on.copy(manual = true, profileId = "profile-1", focalLength = 35f, cropFactor = 1.5f)))
        // printf 'true\n\n24.7\n1.53' | shasum -a 256
        assertEquals(";lens=c397eb3f", source(on.copy(focalLength = 24.7f, cropFactor = 1.53f)))
        assertEquals("the profile picked earlier does nothing in automatic mode", source(on), source(on.copy(profileId = "profile-1")))
        assertEquals("a normal X3F cannot be corrected", ";lens=off", source(on, X3fMode.NORMAL, isX3f = true))
        assertEquals(source(on), source(on, X3fMode.LEGACY, isX3f = true))
        assertEquals("the mode means nothing for other photos", source(on), source(on, X3fMode.NORMAL))
    }

    @Test fun onlyLensChangesThatMoveThePictureMakeAMaskQuestionable() {
        val made = LensSettings(distortion = true)
        val masks = stack(mark(made).addTo(raster))
        assertFalse(mark(made).isMisaligned(masks))
        assertFalse(mark(made.copy(tca = true, vignetting = true, defringePurpleAmount = 5f)).isMisaligned(masks))
        assertTrue(mark(LensSettings()).isMisaligned(masks))
        assertTrue(mark(made.copy(autoCrop = false)).isMisaligned(masks))
        assertTrue(mark(made, X3fMode.NORMAL, isX3f = true).isMisaligned(masks))

        val both = stack(mark(made).addTo(raster), mark(LensSettings()).addTo(raster))
        assertFalse("one mask made with the current lens settings is enough", mark(LensSettings()).isMisaligned(both))
        assertFalse(mark(LensSettings()).isMisaligned(LocalMaskStackSettings()))
        for (source in listOf(null, "tool", "tool;lens=wide", "tool;lens=ED07AFF9", "tool;lens=ed07aff91", "tool;lens=ed07aff9;v2"))
            assertFalse("$source is not a record", mark(LensSettings()).isMisaligned(stack(raster.copy(source = source))))
    }

    @Test fun anOverlongSourceKeepsTheMask() {
        val long = raster.copy(source = "x".repeat(RasterMask.MAX_SOURCE_BYTES))
        assertSame(long, mark(LensSettings()).addTo(long))
    }
}
