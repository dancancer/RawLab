package com.rawlab.android.engine

import kotlin.math.min
import kotlin.math.sqrt

internal object HDRPreviewBudget {
    private fun sampleAvailableHeapBytes(): Long {
        System.gc()
        val runtime = Runtime.getRuntime()
        return runtime.maxMemory() - runtime.totalMemory() + runtime.freeMemory()
    }

    fun edge(width: Int, height: Int, requested: Int, heapBytes: Long = Runtime.getRuntime().maxMemory(),
        availableHeapBytes: Long = sampleAvailableHeapBytes()): Int {
        require(width > 0 && height > 0 && requested > 0 && heapBytes > 0 && availableHeapBytes >= 0)
        val bytes = minOf(heapBytes / 4, availableHeapBytes / 2)
        val pixels=(bytes/80).coerceAtLeast(1)
        val scale=min(1.0,sqrt(pixels.toDouble()/(width.toDouble()*height)))
        return minOf(requested,1600,(maxOf(width,height)*scale).toInt().coerceAtLeast(1))
    }
}
