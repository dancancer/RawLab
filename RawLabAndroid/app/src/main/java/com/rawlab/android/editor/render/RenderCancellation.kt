package com.rawlab.android.editor.render

import java.util.concurrent.CancellationException

internal class RenderCancellation {
    @Volatile var isCancelled = false
        private set
    private var listener: (() -> Unit)? = null

    @Synchronized fun cancel() {
        if (isCancelled) return
        isCancelled = true
        listener?.invoke()
    }

    @Synchronized fun onCancel(action: (() -> Unit)?) {
        listener = action
        if (isCancelled) action?.invoke()
    }

    fun check() { if (isCancelled) throw CancellationException("Render superseded") }
}
