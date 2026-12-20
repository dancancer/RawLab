package com.rawlab.android.editor.render

internal class InteractivePreviewSize {
    private var previousInput: Long? = null

    fun edge(requested: Int, interactive: Boolean, now: Long): Int {
        if (!interactive) { previousInput = null; return requested }
        val rapid = previousInput?.let { now - it < 50 } == true
        previousInput = now
        return minOf(requested, if (rapid) 480 else 1000)
    }
}
