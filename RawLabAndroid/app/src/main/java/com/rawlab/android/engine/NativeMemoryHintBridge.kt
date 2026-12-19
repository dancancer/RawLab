package com.rawlab.android.engine

import android.app.ActivityManager
import android.content.ComponentCallbacks2
import android.content.Context
import android.os.SystemClock

/**
 * 极薄的 Android 内存提示桥接（#933 G7）：
 * 仅把系统原始 ActivityManager.MemoryInfo 与 ComponentCallbacks2.onTrimMemory 数值传给原生 lutools，
 * 不在 Kotlin 侧重复任何预算比例、余量推导或准入公式（单源公式在 lutools/src/base/gpu_memory_budget.cpp）。
 */
internal data class AndroidMemorySnapshot(
    val availMemBytes: Long,
    val thresholdBytes: Long,
    val totalMemBytes: Long,
    val lowMemory: Boolean,
)

internal object NativeMemoryHintBridge {
    private val loaded: Boolean = try {
        System.loadLibrary("rawlab-jni")
        true
    } catch (_: UnsatisfiedLinkError) {
        false
    }

    fun isLibraryLoaded(): Boolean = loaded

    @JvmStatic
    external fun nativeSetMemoryHint(
        availMemBytes: Long,
        thresholdBytes: Long,
        totalMemBytes: Long,
        lowMemory: Boolean,
        trimLevel: Int,
    )

    @JvmStatic
    external fun nativeSetTrimLevel(trimLevel: Int)

    @JvmStatic
    external fun nativeClearMemoryHint()
}

internal interface MemoryHintNativeOps {
    fun setMemoryHint(
        availMemBytes: Long,
        thresholdBytes: Long,
        totalMemBytes: Long,
        lowMemory: Boolean,
        trimLevel: Int,
    )

    fun setTrimLevel(trimLevel: Int)
    fun clearMemoryHint()
}

private object DefaultMemoryHintNativeOps : MemoryHintNativeOps {
    override fun setMemoryHint(
        availMemBytes: Long,
        thresholdBytes: Long,
        totalMemBytes: Long,
        lowMemory: Boolean,
        trimLevel: Int,
    ) {
        if (!NativeMemoryHintBridge.isLibraryLoaded()) return
        try {
            NativeMemoryHintBridge.nativeSetMemoryHint(
                availMemBytes,
                thresholdBytes,
                totalMemBytes,
                lowMemory,
                trimLevel,
            )
        } catch (_: UnsatisfiedLinkError) {}
    }

    override fun setTrimLevel(trimLevel: Int) {
        if (!NativeMemoryHintBridge.isLibraryLoaded()) return
        try {
            NativeMemoryHintBridge.nativeSetTrimLevel(trimLevel)
        } catch (_: UnsatisfiedLinkError) {}
    }

    override fun clearMemoryHint() {
        if (!NativeMemoryHintBridge.isLibraryLoaded()) return
        try {
            NativeMemoryHintBridge.nativeClearMemoryHint()
        } catch (_: UnsatisfiedLinkError) {}
    }
}

internal object MemoryHintBridge {
    internal const val REFRESH_MIN_INTERVAL_MS = 250L
    internal const val TRIM_HOLD_WINDOW_MS = 5_000L

    private val lock = Any()

    @Volatile
    private var appContext: Context? = null

    @Volatile
    internal var nativeOps: MemoryHintNativeOps = DefaultMemoryHintNativeOps

    @Volatile
    internal var snapshotProvider: (Context) -> AndroidMemorySnapshot? = ::readActivityManagerSnapshot

    @Volatile
    internal var clockMs: () -> Long = {
        try {
            SystemClock.elapsedRealtime()
        } catch (_: Throwable) {
            System.nanoTime() / 1_000_000L
        }
    }

    private var lastRefreshMs: Long = Long.MIN_VALUE
    private var lastTrimLevel: Int = 0
    private var lastTrimMs: Long = Long.MIN_VALUE
    private var pressureEpoch: Long = 0L

    fun initialize(context: Context) {
        appContext = context.applicationContext ?: context
    }

    fun refreshBeforeWork(force: Boolean = false) {
        val context = appContext ?: return
        val now = clockMs()
        val effectiveTrim: Int
        val observedEpoch: Long
        synchronized(lock) {
            if (!force && lastRefreshMs != Long.MIN_VALUE && (now - lastRefreshMs) in 0L until REFRESH_MIN_INTERVAL_MS) {
                return
            }
            if (lastTrimLevel > 0 && lastTrimMs != Long.MIN_VALUE && (now - lastTrimMs) >= TRIM_HOLD_WINDOW_MS) {
                lastTrimLevel = 0
                lastTrimMs = Long.MIN_VALUE
            }
            effectiveTrim = lastTrimLevel
            observedEpoch = pressureEpoch
            lastRefreshMs = now
        }
        val snapshot = runCatching { snapshotProvider(context) }.getOrNull() ?: return
        synchronized(lock) {
            // 若采样期间触发了新的 onTrimMemory/onLowMemory，丢弃旧快照避免覆盖紧急压力信号。
            if (pressureEpoch != observedEpoch) return
            nativeOps.setMemoryHint(
                availMemBytes = snapshot.availMemBytes,
                thresholdBytes = snapshot.thresholdBytes,
                totalMemBytes = snapshot.totalMemBytes,
                lowMemory = snapshot.lowMemory,
                trimLevel = effectiveTrim,
            )
        }
    }

    fun onTrimMemory(level: Int) {
        val sanitized = level.coerceAtLeast(0)
        val now = clockMs()
        val myEpoch: Long
        synchronized(lock) {
            pressureEpoch++
            myEpoch = pressureEpoch
            lastTrimLevel = sanitized
            lastTrimMs = now
            lastRefreshMs = now
        }
        val context = appContext
        val snapshot = if (context != null) runCatching { snapshotProvider(context) }.getOrNull() else null
        synchronized(lock) {
            if (pressureEpoch != myEpoch) return
            if (snapshot != null) {
                nativeOps.setMemoryHint(
                    availMemBytes = snapshot.availMemBytes,
                    thresholdBytes = snapshot.thresholdBytes,
                    totalMemBytes = snapshot.totalMemBytes,
                    lowMemory = snapshot.lowMemory,
                    trimLevel = sanitized,
                )
            } else {
                nativeOps.setTrimLevel(sanitized)
            }
        }
    }

    @Suppress("DEPRECATION")
    fun onLowMemory() {
        val now = clockMs()
        val myEpoch: Long
        synchronized(lock) {
            pressureEpoch++
            myEpoch = pressureEpoch
            lastTrimLevel = ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL
            lastTrimMs = now
            lastRefreshMs = now
        }
        val context = appContext
        val snapshot = if (context != null) runCatching { snapshotProvider(context) }.getOrNull() else null
        synchronized(lock) {
            if (pressureEpoch != myEpoch) return
            if (snapshot != null) {
                nativeOps.setMemoryHint(
                    availMemBytes = snapshot.availMemBytes,
                    thresholdBytes = snapshot.thresholdBytes,
                    totalMemBytes = snapshot.totalMemBytes,
                    lowMemory = true,
                    trimLevel = ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL,
                )
            } else {
                nativeOps.setMemoryHint(
                    availMemBytes = 0L,
                    thresholdBytes = 0L,
                    totalMemBytes = 0L,
                    lowMemory = true,
                    trimLevel = ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL,
                )
            }
        }
    }

    internal fun resetForTests() {
        synchronized(lock) {
            lastRefreshMs = Long.MIN_VALUE
            lastTrimLevel = 0
            lastTrimMs = Long.MIN_VALUE
            pressureEpoch = 0L
        }
        appContext = null
        nativeOps = DefaultMemoryHintNativeOps
        snapshotProvider = ::readActivityManagerSnapshot
        clockMs = {
            try {
                SystemClock.elapsedRealtime()
            } catch (_: Throwable) {
                System.nanoTime() / 1_000_000L
            }
        }
    }

    private fun readActivityManagerSnapshot(context: Context): AndroidMemorySnapshot? {
        val manager = context.getSystemService(ActivityManager::class.java) ?: return null
        val info = ActivityManager.MemoryInfo()
        manager.getMemoryInfo(info)
        return AndroidMemorySnapshot(
            availMemBytes = info.availMem,
            thresholdBytes = info.threshold,
            totalMemBytes = info.totalMem,
            lowMemory = info.lowMemory,
        )
    }
}
