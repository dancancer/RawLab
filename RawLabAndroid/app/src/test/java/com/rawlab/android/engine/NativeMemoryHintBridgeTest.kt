package com.rawlab.android.engine

import android.content.ComponentCallbacks2
import android.content.ContextWrapper
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class NativeMemoryHintBridgeTest {
    private data class RecordedHint(
        val availMemBytes: Long,
        val thresholdBytes: Long,
        val totalMemBytes: Long,
        val lowMemory: Boolean,
        val trimLevel: Int,
    )

    private class FakeNativeOps : MemoryHintNativeOps {
        val hints = mutableListOf<RecordedHint>()
        val trimOnlyLevels = mutableListOf<Int>()
        var clearCalls = 0

        override fun setMemoryHint(
            availMemBytes: Long,
            thresholdBytes: Long,
            totalMemBytes: Long,
            lowMemory: Boolean,
            trimLevel: Int,
        ) {
            hints += RecordedHint(availMemBytes, thresholdBytes, totalMemBytes, lowMemory, trimLevel)
        }

        override fun setTrimLevel(trimLevel: Int) {
            trimOnlyLevels += trimLevel
        }

        override fun clearMemoryHint() {
            clearCalls++
        }
    }

    private lateinit var fakeNative: FakeNativeOps
    private var fakeClockMs = 1_000L
    private var fakeSnapshot: AndroidMemorySnapshot? = AndroidMemorySnapshot(
        availMemBytes = 3_000_000_000L,
        thresholdBytes = 256_000_000L,
        totalMemBytes = 8_000_000_000L,
        lowMemory = false,
    )

    @Before
    fun setUp() {
        MemoryHintBridge.resetForTests()
        fakeNative = FakeNativeOps()
        fakeClockMs = 1_000L
        MemoryHintBridge.nativeOps = fakeNative
        MemoryHintBridge.clockMs = { fakeClockMs }
        MemoryHintBridge.snapshotProvider = { fakeSnapshot }
    }

    @After
    fun tearDown() {
        MemoryHintBridge.resetForTests()
    }

    @Test
    fun refreshBeforeWorkForwardsRawValuesAndRespectsThrottleAndForce() {
        MemoryHintBridge.initialize(ContextWrapper(null))

        MemoryHintBridge.refreshBeforeWork(force = false)
        assertEquals(1, fakeNative.hints.size)
        assertEquals(
            RecordedHint(3_000_000_000L, 256_000_000L, 8_000_000_000L, false, 0),
            fakeNative.hints.last(),
        )

        // Within 250ms throttle window: non-forced refresh is skipped, forced refresh (export/decode) runs immediately.
        fakeClockMs += 100L
        fakeSnapshot = AndroidMemorySnapshot(1_500_000_000L, 256_000_000L, 8_000_000_000L, false)
        MemoryHintBridge.refreshBeforeWork(force = false)
        assertEquals(1, fakeNative.hints.size)

        MemoryHintBridge.refreshBeforeWork(force = true)
        assertEquals(2, fakeNative.hints.size)
        assertEquals(1_500_000_000L, fakeNative.hints.last().availMemBytes)

        // Past throttle window: non-forced refresh updates again.
        fakeClockMs += MemoryHintBridge.REFRESH_MIN_INTERVAL_MS
        fakeSnapshot = AndroidMemorySnapshot(2_200_000_000L, 256_000_000L, 8_000_000_000L, false)
        MemoryHintBridge.refreshBeforeWork(force = false)
        assertEquals(3, fakeNative.hints.size)
        assertEquals(2_200_000_000L, fakeNative.hints.last().availMemBytes)
    }

    @Test
    fun onTrimMemoryHoldsPressureAcrossImmediateRefreshAndClearsAfterRecoveryWindow() {
        MemoryHintBridge.initialize(ContextWrapper(null))

        fakeSnapshot = AndroidMemorySnapshot(600_000_000L, 256_000_000L, 8_000_000_000L, false)
        MemoryHintBridge.onTrimMemory(ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL)
        assertEquals(1, fakeNative.hints.size)
        assertEquals(ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL, fakeNative.hints.last().trimLevel)
        assertFalse(fakeNative.hints.last().lowMemory)

        // Immediate worker refresh inside hold window preserves trim level instead of wiping it out.
        fakeClockMs += 500L
        MemoryHintBridge.refreshBeforeWork(force = true)
        assertEquals(2, fakeNative.hints.size)
        assertEquals(ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL, fakeNative.hints.last().trimLevel)

        // After recovery hold window expires, refresh clears trimLevel back to 0.
        fakeClockMs += MemoryHintBridge.TRIM_HOLD_WINDOW_MS
        fakeSnapshot = AndroidMemorySnapshot(3_500_000_000L, 256_000_000L, 8_000_000_000L, false)
        MemoryHintBridge.refreshBeforeWork(force = false)
        assertEquals(3, fakeNative.hints.size)
        assertEquals(0, fakeNative.hints.last().trimLevel)
        assertEquals(3_500_000_000L, fakeNative.hints.last().availMemBytes)
    }

    @Test
    fun onTrimMemoryWithoutContextFallsBackToTrimLevelOnly() {
        MemoryHintBridge.onTrimMemory(ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW)
        assertTrue(fakeNative.hints.isEmpty())
        assertEquals(listOf(ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW), fakeNative.trimOnlyLevels)
    }

    @Test
    fun onLowMemoryForcesLowMemoryFlagTrueEvenWhenSnapshotUnavailable() {
        MemoryHintBridge.onLowMemory()
        assertEquals(1, fakeNative.hints.size)
        assertTrue(fakeNative.hints.last().lowMemory)
        assertEquals(ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL, fakeNative.hints.last().trimLevel)
    }

    @Test
    fun refreshBeforeWorkDoesNotClobberConcurrentOnLowMemoryOrOnTrimMemory() {
        MemoryHintBridge.initialize(ContextWrapper(null))

        // 1) onLowMemory fires while refreshBeforeWork is blocked inside snapshotProvider IPC.
        var injectedLowMemory = false
        MemoryHintBridge.snapshotProvider = {
            if (!injectedLowMemory) {
                injectedLowMemory = true
                // Simulate concurrent urgent low-memory callback arriving mid-IPC.
                MemoryHintBridge.snapshotProvider = { null }
                MemoryHintBridge.onLowMemory()
                AndroidMemorySnapshot(3_000_000_000L, 256_000_000L, 8_000_000_000L, false)
            } else {
                null
            }
        }
        MemoryHintBridge.refreshBeforeWork(force = true)
        assertEquals(1, fakeNative.hints.size)
        assertTrue("stale worker snapshot must not clobber concurrent onLowMemory", fakeNative.hints.last().lowMemory)
        assertEquals(ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL, fakeNative.hints.last().trimLevel)

        // 2) onTrimMemory fires while a subsequent refreshBeforeWork is mid-IPC.
        MemoryHintBridge.resetForTests()
        fakeNative = FakeNativeOps()
        MemoryHintBridge.nativeOps = fakeNative
        MemoryHintBridge.clockMs = { fakeClockMs }
        MemoryHintBridge.initialize(ContextWrapper(null))
        var injectedTrim = false
        MemoryHintBridge.snapshotProvider = {
            if (!injectedTrim) {
                injectedTrim = true
                MemoryHintBridge.snapshotProvider = {
                    AndroidMemorySnapshot(400_000_000L, 256_000_000L, 8_000_000_000L, false)
                }
                MemoryHintBridge.onTrimMemory(ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL)
                AndroidMemorySnapshot(3_500_000_000L, 256_000_000L, 8_000_000_000L, false)
            } else {
                AndroidMemorySnapshot(400_000_000L, 256_000_000L, 8_000_000_000L, false)
            }
        }
        MemoryHintBridge.refreshBeforeWork(force = true)
        assertEquals(1, fakeNative.hints.size)
        assertEquals(400_000_000L, fakeNative.hints.last().availMemBytes)
        assertEquals(ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL, fakeNative.hints.last().trimLevel)
    }
}
