package com.rawlab.android.engine

import org.junit.Assert.*
import org.junit.Test
import kotlin.math.abs

class RgbHistogramTest {
    private fun counts() = IntArray(768).apply {
        this[0] = 2; this[64] = 1; this[255] = 3
        this[256] = 3; this[256 + 128] = 1; this[256 + 255] = 2
        this[512] = 4; this[512 + 192] = 1; this[512 + 255] = 1
    }

    private fun canonicalBins(): LongArray {
        val bins = LongArray(768)
        for (i in 0..255) {
            bins[i] = (maxOf(0, 900 - 12 * abs(i - 70)) + if (i % 3 == 0) 60 else 0).toLong()
            bins[256 + i] = (maxOf(0, 800 - 9 * abs(i - 110)) + if (i % 4 == 1) 45 else 0).toLong()
            bins[512 + i] = (maxOf(0, 700 - 7 * abs(i - 160)) + if (i % 5 == 2) 80 else 0).toLong()
        }
        bins[0] = 40000L; bins[256] = 25000L; bins[512] = 12000L
        bins[1] = 300L
        bins[512 + 254] = 2500L
        bins[255] = 5000L; bins[256 + 255] = 9000L; bins[512 + 255] = 20000L
        return bins
    }

    @Test fun copiesChannelMajorCountsAndSharesOnePeak() {
        val input = counts()
        val histogram = requireNotNull(RgbHistogram.fromNative(3, 2, input))
        assertEquals(3, histogram.width)
        assertEquals(2, histogram.height)
        assertEquals(4L, histogram.peak)
        for (channel in 0..2) {
            assertEquals(6L, (0..255).sumOf { histogram.count(channel, it) })
            for (bin in 0..255) assertEquals(input[channel * 256 + bin].toLong(), histogram.count(channel, bin))
        }
        input.fill(0)
        assertEquals(3L, histogram.count(0, 255))
    }

    @Test fun canonicalCurvesMatchUnifiedRuleAndCrossings() {
        val bins = canonicalBins()
        assertEquals(117588L, (0..255).sumOf { bins[it] })
        assertEquals(107992L, (0..255).sumOf { bins[256 + it] })
        assertEquals(108433L, (0..255).sumOf { bins[512 + it] })

        val curves = RgbHistogram.computeCurves(bins)
        assertFalse(curves.isEmpty)
        assertEquals(909.333333, curves.peak, 1e-5)

        val expected = listOf(
            Triple(0, Triple(1.000000, 1.000000, 1.000000), "bin 0"),
            Triple(1, Triple(0.317223, 0.047583, 0.000000), "bin 1"),
            Triple(2, Triple(0.108561, 0.000000, 0.056395), "bin 2"),
            Triple(3, Triple(0.124069, 0.005287, 0.028198), "bin 3"),
            Triple(40, Triple(0.592150, 0.190334, 0.009399), "bin 40"),
            Triple(70, Triple(0.961538, 0.475835, 0.083418), "bin 70"),
            Triple(90, Triple(0.719039, 0.666169, 0.231455), "bin 90"),
            Triple(110, Triple(0.465261, 0.848043, 0.379493), "bin 110"),
            Triple(128, Triple(0.236860, 0.685202, 0.522126), "bin 128"),
            Triple(160, Triple(0.021148, 0.380668, 0.743007), "bin 160"),
            Triple(200, Triple(0.021148, 0.011514, 0.453512), "bin 200"),
            Triple(252, Triple(0.021148, 0.015861, 0.088235), "bin 252"),
            Triple(253, Triple(0.014099, 0.031722, 0.073901), "bin 253"),
            Triple(254, Triple(0.000000, 0.000000, 1.000000), "bin 254"),
            Triple(255, Triple(1.000000, 1.000000, 1.000000), "bin 255"),
        )
        for ((bin, rgb, label) in expected) {
            assertEquals("$label R", rgb.first, curves.red[bin], 1e-5)
            assertEquals("$label G", rgb.second, curves.green[bin], 1e-5)
            assertEquals("$label B", rgb.third, curves.blue[bin], 1e-5)
        }

        // 红绿在第 92、93 级之间交叉：位置 92.307692，高度 0.689757。
        val rgPts = curves.pairMinPoints(curves.red, curves.green)
        val crossing = rgPts.firstOrNull { it.x * 255f > 92.01f && it.x * 255f < 92.99f }
        assertNotNull("expected R/G crossing point between bins 92 and 93", crossing)
        assertEquals(92.307692, crossing!!.x * 255.0, 1e-4)
        assertEquals(0.689757, crossing.height.toDouble(), 1e-4)

        // 三通道下包络包含所有节点且高度不大于单通道最小值。
        val rgbPts = curves.tripleMinPoints()
        assertTrue(rgbPts.size >= 256)
        assertEquals(0f, rgbPts.first().x, 1e-6f)
        assertEquals(1f, rgbPts.last().x, 1e-6f)

        // 性能记录：1000 次曲线+交点计算平均耗时。
        val t0 = System.nanoTime()
        repeat(1000) {
            val c = RgbHistogram.computeCurves(bins)
            c.pairMinPoints(c.red, c.green)
            c.pairMinPoints(c.red, c.blue)
            c.pairMinPoints(c.green, c.blue)
            c.tripleMinPoints()
        }
        val avgMs = (System.nanoTime() - t0) / 1e6 / 1000.0
        println("[android-histogram-bench] curves+crossings avg=%.4f ms/frame over 1000 iters".format(avgMs))
        assertTrue("curves+crossings too slow: $avgMs ms", avgMs < 5.0)
    }

    @Test fun edgeCasesAllBlackEdgePaddingAllZeroAndNonFinite() {
        // 全黑照片：三个通道仅第 0 级 = 1000 -> 第 0 级 0.961538，其余 0。
        val black = LongArray(768).apply {
            this[0] = 1000L; this[256] = 1000L; this[512] = 1000L
        }
        val blackCurves = RgbHistogram.computeCurves(black)
        assertEquals(1000.0, blackCurves.peak, 1e-5)
        for (c in 0..2) {
            assertEquals(0.961538, blackCurves.channel(c)[0], 1e-5)
            for (b in 1..255) assertEquals(0.0, blackCurves.channel(c)[b], 0.0)
        }

        // 边上补齐：仅红[2]=90、红[253]=90 -> 峰值 60。
        val edge = LongArray(768).apply { this[2] = 90L; this[253] = 90L }
        val edgeCurves = RgbHistogram.computeCurves(edge)
        assertEquals(60.0, edgeCurves.peak, 1e-5)
        assertEquals(0.961538, edgeCurves.red[2], 1e-5)
        assertEquals(0.480769, edgeCurves.red[3], 1e-5)
        assertEquals(0.160256, edgeCurves.red[4], 1e-5)
        assertEquals(0.0, edgeCurves.red[5], 1e-5)
        assertEquals(0.0, edgeCurves.red[250], 1e-5)
        assertEquals(0.160256, edgeCurves.red[251], 1e-5)
        assertEquals(0.480769, edgeCurves.red[252], 1e-5)
        assertEquals(0.961538, edgeCurves.red[253], 1e-5)

        // 全是 0：不画。
        val zeroCurves = RgbHistogram.computeCurves(LongArray(768))
        assertTrue(zeroCurves.isEmpty)
        assertTrue(zeroCurves.pairMinPoints(zeroCurves.red, zeroCurves.green).isEmpty())
        assertTrue(zeroCurves.tripleMinPoints().isEmpty())

        // 非数字、负数、无穷大按 0 处理。
        val bad = DoubleArray(768)
        bad[10] = Double.NaN
        bad[20] = -500.0
        bad[30] = Double.POSITIVE_INFINITY
        bad[40] = Double.NEGATIVE_INFINITY
        bad[100] = 90.0
        val cleanCurves = RgbHistogram.computeCurves(bad)
        assertFalse(cleanCurves.isEmpty)
        assertEquals(0.0, cleanCurves.red[10], 0.0)
        assertEquals(0.0, cleanCurves.red[20], 0.0)
        assertEquals(0.0, cleanCurves.red[30], 0.0)
        assertEquals(0.0, cleanCurves.red[40], 0.0)
        assertTrue(cleanCurves.red[100] > 0.9)
    }

    @Test fun preservesUnsignedCountsAcrossJniBoundary() {
        val input = IntArray(768).apply { for (channel in 0..2) this[channel * 256] = -1 }
        val histogram = requireNotNull(RgbHistogram.fromNative(65535, 65537, input))
        assertEquals(0xffffffffL, histogram.peak)
        for (channel in 0..2) assertEquals(0xffffffffL, histogram.count(channel, 0))
    }

    @Test fun missingMalformedOrDifferentFrameStatisticsStayUnavailable() {
        assertNull(RgbHistogram.fromNative(3, 2, null))
        assertNull(RgbHistogram.fromNative(3, 2, counts().copyOf(767)))
        assertNull(RgbHistogram.fromNative(3, 3, counts()))
        assertNull(RgbHistogram.fromNative(0, 2, counts()))
        assertNull(RgbHistogram.fromNative(-1, 2, counts()))
        assertNull(RgbHistogram.fromNative(Int.MAX_VALUE, Int.MAX_VALUE, counts()))
        assertNull(RgbHistogram.fromNative(3, 2, counts().apply { this[512] = 5 }))
    }
}
