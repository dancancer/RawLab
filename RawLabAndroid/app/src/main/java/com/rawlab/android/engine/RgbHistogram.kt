package com.rawlab.android.engine

class RgbHistogram private constructor(val width: Int, val height: Int, private val bins: LongArray) {
    val peak: Long = bins.max()

    fun count(channel: Int, bin: Int): Long = bins[channel * 256 + bin]

    // 归一化坐标点（x 与 height 均在 0..1 范围），供绘制折线与交点复用。
    data class CurvePoint(val x: Float, val height: Float)

    class SolidCurves(
        val peak: Double,
        val red: DoubleArray,
        val green: DoubleArray,
        val blue: DoubleArray,
    ) {
        val isEmpty: Boolean get() = peak <= 0.0

        fun channel(index: Int): DoubleArray = when (index) {
            0 -> red
            1 -> green
            else -> blue
        }

        // 计算两条折线的逐段下包络（含区间内直线交点），消除交叉处彩色碎片。
        fun pairMinPoints(a: DoubleArray, b: DoubleArray): List<CurvePoint> {
            if (isEmpty) return emptyList()
            val pts = ArrayList<CurvePoint>(272)
            pts.add(CurvePoint(0f, minOf(a[0], b[0]).toFloat()))
            for (i in 0 until 255) {
                val d0 = a[i] - b[i]
                val d1 = a[i + 1] - b[i + 1]
                if (d0 * d1 < 0.0) {
                    val t = d0 / (d0 - d1)
                    val y = a[i] + (a[i + 1] - a[i]) * t
                    pts.add(CurvePoint(((i + t) / 255.0).toFloat(), y.toFloat()))
                }
                pts.add(CurvePoint(((i + 1) / 255.0).toFloat(), minOf(a[i + 1], b[i + 1]).toFloat()))
            }
            return pts
        }

        // 计算三条折线的逐段下包络（按序纳入区间内最多 3 个两两交点）。
        fun tripleMinPoints(): List<CurvePoint> {
            if (isEmpty) return emptyList()
            val pts = ArrayList<CurvePoint>(288)
            pts.add(CurvePoint(0f, minOf(red[0], green[0], blue[0]).toFloat()))
            val ts = DoubleArray(3)
            for (i in 0 until 255) {
                var count = 0
                fun addCrossing(a: DoubleArray, b: DoubleArray) {
                    val d0 = a[i] - b[i]
                    val d1 = a[i + 1] - b[i + 1]
                    if (d0 * d1 < 0.0) ts[count++] = d0 / (d0 - d1)
                }
                addCrossing(red, green)
                addCrossing(red, blue)
                addCrossing(green, blue)
                if (count > 1) {
                    if (ts[0] > ts[1]) {
                        val tmp = ts[0]; ts[0] = ts[1]; ts[1] = tmp
                    }
                    if (count == 3) {
                        if (ts[1] > ts[2]) {
                            val tmp = ts[1]; ts[1] = ts[2]; ts[2] = tmp
                        }
                        if (ts[0] > ts[1]) {
                            val tmp = ts[0]; ts[0] = ts[1]; ts[1] = tmp
                        }
                    }
                }
                for (k in 0 until count) {
                    val t = ts[k]
                    val rv = red[i] + (red[i + 1] - red[i]) * t
                    val gv = green[i] + (green[i + 1] - green[i]) * t
                    val bv = blue[i] + (blue[i + 1] - blue[i]) * t
                    pts.add(CurvePoint(((i + t) / 255.0).toFloat(), minOf(rv, gv, bv).toFloat()))
                }
                pts.add(CurvePoint(((i + 1) / 255.0).toFloat(), minOf(red[i + 1], green[i + 1], blue[i + 1]).toFloat()))
            }
            return pts
        }
    }

    fun curves(): SolidCurves = computeCurves(bins)

    companion object {
        fun fromNative(width: Int, height: Int, counts: IntArray?): RgbHistogram? {
            if (width <= 0 || height <= 0 || counts?.size != 768) return null
            val pixels = width.toLong() * height
            if (pixels > 0xffffffffL) return null
            val bins = LongArray(768) { counts[it].toLong() and 0xffffffffL }
            if ((0..2).any { channel -> (0..255).sumOf { bins[channel * 256 + it] } != pixels }) return null
            return RgbHistogram(width, height, bins)
        }

        fun computeCurves(bins: LongArray): SolidCurves {
            require(bins.size == 768) { "Expected 768 bins, got ${bins.size}" }
            val raw = DoubleArray(768) { i -> bins[i].coerceAtLeast(0L).toDouble() }
            return computeCurves(raw)
        }

        // 将三通道 256 级计数整理为实心直方图曲线（0..1）：
        // 1. 非数字、负数、无穷大当作 0；
        // 2. 第 2..253 级单独做 [1,2,3,2,1]/9 平滑，越界以第 2/253 级补齐，第 0、1、254、255 级不动；
        // 3. 以平滑后三通道第 2..253 级的最大值定高度，全 0 时退回全部 256 级最大值，仍为 0 则不画；
        // 4. 高度 = 值 / (基准 * 1.04)，钳制在 0..1。
        fun computeCurves(rawBins: DoubleArray): SolidCurves {
            require(rawBins.size == 768) { "Expected 768 bins, got ${rawBins.size}" }
            val smoothed = Array(3) { DoubleArray(256) }
            var peakInterior = 0.0
            var peakAny = 0.0

            for (ch in 0..2) {
                val offset = ch * 256
                fun rawAt(idx: Int): Double {
                    val v = rawBins[offset + idx]
                    return if (v.isFinite() && v > 0.0) v else 0.0
                }
                smoothed[ch][0] = rawAt(0)
                smoothed[ch][1] = rawAt(1)
                smoothed[ch][254] = rawAt(254)
                smoothed[ch][255] = rawAt(255)
                for (bin in 2..253) {
                    fun clamped(idx: Int): Double = rawAt(idx.coerceIn(2, 253))
                    val v = (clamped(bin - 2) + 2.0 * clamped(bin - 1) + 3.0 * clamped(bin) +
                        2.0 * clamped(bin + 1) + clamped(bin + 2)) / 9.0
                    smoothed[ch][bin] = v
                    if (v > peakInterior) peakInterior = v
                }
                for (bin in 0..255) {
                    if (smoothed[ch][bin] > peakAny) peakAny = smoothed[ch][bin]
                }
            }

            val peak = if (peakInterior > 0.0) peakInterior else peakAny
            if (peak <= 0.0) {
                return SolidCurves(0.0, DoubleArray(256), DoubleArray(256), DoubleArray(256))
            }

            val invScale = 1.0 / (peak * 1.04)
            for (ch in 0..2) {
                for (bin in 0..255) {
                    smoothed[ch][bin] = (smoothed[ch][bin] * invScale).coerceIn(0.0, 1.0)
                }
            }
            return SolidCurves(peak, smoothed[0], smoothed[1], smoothed[2])
        }
    }
}
