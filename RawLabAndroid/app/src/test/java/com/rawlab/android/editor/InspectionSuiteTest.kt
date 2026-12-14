package com.rawlab.android.editor

import android.content.ComponentCallbacks2
import com.rawlab.android.R
import com.rawlab.android.editor.inspection.FocusModeKind
import com.rawlab.android.editor.inspection.FocusPointInfo
import com.rawlab.android.editor.inspection.FocusPointNative
import com.rawlab.android.editor.inspection.FocusPointProjection
import com.rawlab.android.editor.inspection.FocusPointSource
import com.rawlab.android.editor.inspection.FocusPointStatus
import com.rawlab.android.editor.inspection.InspectionAnchor
import com.rawlab.android.editor.inspection.InspectionColorSample
import com.rawlab.android.editor.inspection.InspectionOverlayMode
import com.rawlab.android.editor.inspection.InspectionSessionState
import com.rawlab.android.engine.toCanonicalRecipeJson
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.settings.EditSettings
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

class InspectionSuiteTest {
    @Test
    fun colorSampleFormattingMatchesContract() {
        val sample = InspectionColorSample(
            r = 255,
            g = 128,
            b = 0,
            hueDeg = 30.1,
            saturationPct = 100.0,
            brightnessPct = 100.0,
            luminance = 0.568,
        )
        assertEquals("255 128 0", sample.rgbText)
        assertEquals("30° 100% 100%", sample.hsbText)
    }

    @Test
    fun anchorsMax4AndOverlaysAndZeroRecipePollution() {
        var session = InspectionSessionState()
        for (i in 1..4) {
            session = session.pinAnchor(0.1f * i, 0.5f)
        }
        assertEquals(InspectionAnchor.MAX_COUNT, session.anchors.size)
        assertFalse(session.canPinMore)
        val capped = session.pinAnchor(0.9f, 0.9f)
        assertEquals(4, capped.anchors.size)

        session = session.selectOverlay(InspectionOverlayMode.WARM_COOL_BW)
        session = session.toggleNeutralGray50()
        assertEquals(InspectionOverlayMode.NEUTRAL_GRAY_50, session.overlay)
        session = session.toggleNeutralGray50()
        assertEquals(InspectionOverlayMode.WARM_COOL_BW, session.overlay)

        // Zero EditSettings / CanonicalEditRecipe pollution
        val edits = EditSettings(
            exposure = 0.4f,
            contrast = 1.25f,
            geometry = GeometrySettings(0.1f, 0.1f, 0.8f, 0.8f, quarterTurns = 1)
        )
        val baseRecipe = edits.toCanonicalRecipeJson(isRaster = false)
        for (mode in InspectionOverlayMode.entries) {
            session = session.selectOverlay(mode)
            assertEquals(baseRecipe, edits.toCanonicalRecipeJson(isRaster = false))
        }

        session = session.resetForNewSource()
        assertTrue(session.anchors.isEmpty())
        assertEquals(InspectionOverlayMode.NONE, session.overlay)
    }

    @Test
    fun sessionStateSaveRestorePreservesAnchorsOverlayAndSelectionAcrossRotation() {
        var session = InspectionSessionState(monitorEnabled = true, liveOutputX = 0.25f, liveOutputY = 0.75f)
        session = session.pinAnchor(0.12f, 0.34f)
        session = session.pinAnchor(0.56f, 0.78f)
        session = session.selectOverlay(InspectionOverlayMode.SKIN_HUE_AMPLIFICATION)
        session = session.toggleNeutralGray50()

        val saved = session.saveToList()
        val restored = InspectionSessionState.restoreFromList(saved)

        assertEquals(session, restored)
        assertTrue(restored.monitorEnabled)
        assertEquals(0.25f, restored.liveOutputX ?: -1f, 1e-6f)
        assertEquals(0.75f, restored.liveOutputY ?: -1f, 1e-6f)
        assertEquals(2, restored.anchors.size)
        assertEquals(2L, restored.selectedAnchorId)
        assertEquals(InspectionOverlayMode.NEUTRAL_GRAY_50, restored.overlay)
        assertEquals(InspectionOverlayMode.SKIN_HUE_AMPLIFICATION, restored.lastNonGrayOverlay)
        assertEquals(3L, restored.nextAnchorId)
    }

    @Test
    fun dismissOverlayRestoresPreviousNonGrayOverlayBeforeClearing() {
        var session = InspectionSessionState()
            .selectOverlay(InspectionOverlayMode.WARM_COOL_BW)
            .toggleNeutralGray50()
        assertEquals(InspectionOverlayMode.NEUTRAL_GRAY_50, session.overlay)

        session = session.dismissOverlay()
        assertEquals(InspectionOverlayMode.WARM_COOL_BW, session.overlay)

        session = session.dismissOverlay()
        assertEquals(InspectionOverlayMode.NONE, session.overlay)
        assertEquals(InspectionOverlayMode.NONE, session.lastNonGrayOverlay)
    }

    @Test
    fun focusPointStatusResourcesAndArrayParsingAndSessionSaveRestore() {
        assertNull(FocusPointStatus.AVAILABLE.unavailableReasonRes)
        assertEquals(R.string.focus_point_unavailable_manual_focus, FocusPointStatus.MANUAL_FOCUS.unavailableReasonRes)
        assertEquals(R.string.focus_point_unavailable_no_metadata, FocusPointStatus.NO_AF_METADATA.unavailableReasonRes)
        assertEquals(R.string.focus_point_unavailable_unsupported_format, FocusPointStatus.UNSUPPORTED_FORMAT.unavailableReasonRes)
        assertEquals(R.string.focus_point_outside_crop, FocusPointStatus.OUTSIDE_CROP.unavailableReasonRes)
        assertEquals(R.string.focus_point_not_raw, FocusPointStatus.NOT_RAW.unavailableReasonRes)
        assertEquals(R.string.focus_point_unavailable, FocusPointStatus.UNAVAILABLE.unavailableReasonRes)

        val info = FocusPointNative.parseInfoArray(
            doubleArrayOf(
                1.0,
                FocusPointStatus.AVAILABLE.nativeValue.toDouble(),
                FocusPointSource.CANON_AF_INFO.nativeValue.toDouble(),
                FocusModeKind.AUTO.nativeValue.toDouble(),
                8192.0,
                5464.0,
                0.55,
                0.41,
                0.04,
                0.06,
                1.0,
                6.0,
                5.0,
            ),
        )
        assertTrue(info.available)
        assertEquals(FocusPointStatus.AVAILABLE, info.status)
        assertEquals(FocusPointSource.CANON_AF_INFO, info.source)
        assertEquals(FocusModeKind.AUTO, info.focusMode)
        assertEquals(8192, info.orientedSourceWidth)
        assertEquals(5464, info.orientedSourceHeight)
        assertEquals(0.55, info.normX, 1e-9)
        assertEquals(0.41, info.normY, 1e-9)
        assertTrue(info.hasBox)
        assertEquals(6, info.exifOrientation)
        assertEquals(5, info.rawFlip)

        val proj = FocusPointNative.parseProjectionArray(
            doubleArrayOf(1.0, 1.0, 0.35, 0.65, 0.08, 0.12, 4000.0, 3000.0),
        )
        assertNotNull(proj)
        assertTrue(proj!!.visible)
        assertTrue(proj.hasBox)
        assertEquals(0.35, proj.normX, 1e-9)
        assertEquals(0.65, proj.normY, 1e-9)
        assertEquals(4000, proj.outputWidth)
        assertEquals(3000, proj.outputHeight)

        // FocusPointOverlayEnabled persists across rotation save/restore and clears on resetForNewSource()
        var session = InspectionSessionState(focusPointOverlayEnabled = true).pinAnchor(0.3f, 0.4f)
        val restored = InspectionSessionState.restoreFromList(session.saveToList())
        assertTrue(restored.focusPointOverlayEnabled)
        assertEquals(1, restored.anchors.size)

        val reset = restored.resetForNewSource()
        assertFalse(reset.focusPointOverlayEnabled)
        assertTrue(reset.anchors.isEmpty())
    }

    @Test
    fun viewModelFocusPointInspectsOffUiThreadGuardsStaleTokenAndClearsOnSwitchTrimAndClear() {
        EditorViewModelTestHarness().use { harness ->
            val (photoA, uriA) = harness.createTempPhoto("a.raw")
            val (photoB, uriB) = harness.createTempPhoto("b.raw")
            val inspectStartedA = CountDownLatch(1)
            val releaseInspectA = CountDownLatch(1)
            val inspectThreads = AtomicReference<String>()
            val inspectCount = AtomicInteger(0)

            val model = harness.createViewModel(
                focusPointInspector = { file ->
                    inspectCount.incrementAndGet()
                    inspectThreads.set(Thread.currentThread().name)
                    if (file.name == photoA.name) {
                        inspectStartedA.countDown()
                        releaseInspectA.await(5, TimeUnit.SECONDS)
                        FocusPointInfo(
                            available = true,
                            status = FocusPointStatus.AVAILABLE,
                            source = FocusPointSource.SONY_FOCUS_LOCATION,
                            focusMode = FocusModeKind.AUTO,
                            orientedSourceWidth = 6000,
                            orientedSourceHeight = 4000,
                            normX = 0.25,
                            normY = 0.25,
                        )
                    } else {
                        FocusPointInfo(
                            available = false,
                            status = FocusPointStatus.MANUAL_FOCUS,
                            source = FocusPointSource.NONE,
                            focusMode = FocusModeKind.MANUAL,
                            orientedSourceWidth = 6000,
                            orientedSourceHeight = 4000,
                        )
                    }
                },
            )

            // 1. Open Photo A, enable focus point overlay, wait for inspect A to enter background thread
            val mainThreadName = harness.onMain { Thread.currentThread().name }
            harness.onMain { model.importPhoto(uriA) }
            harness.awaitState(model) { it.photo?.file?.name == photoA.name && it.preview != null }
            harness.onMain { model.setFocusPointOverlayEnabled(true) }
            assertTrue("Focus point inspect must start off UI thread", inspectStartedA.await(5, TimeUnit.SECONDS))
            assertTrue(
                "Inspect thread (${inspectThreads.get()}) must not be main test thread",
                inspectThreads.get() != mainThreadName,
            )

            // 2. Switch to Photo B BEFORE inspect A completes -> stale completion from A must be discarded
            harness.onMain { model.importPhoto(uriB) }
            harness.awaitState(model) { it.photo?.file?.name == photoB.name && it.preview != null }
            releaseInspectA.countDown()
            harness.drainMain()
            // Wait briefly for any stale task to settle; focus point stays disabled after photo switch
            Thread.sleep(60)
            harness.drainMain()
            assertNull("Stale A completion must not populate projection after switching to B", model.focusPointState.value.projection)
            assertNull(model.focusPointState.value.unavailableStatus)

            // 3. Enable focus point on Photo B -> honest MANUAL_FOCUS unavailable status
            harness.onMain { model.setFocusPointOverlayEnabled(true) }
            val deadline = System.currentTimeMillis() + 5000L
            while (System.currentTimeMillis() < deadline && model.focusPointState.value.unavailableStatus == null) {
                Thread.sleep(15)
            }
            assertEquals(FocusPointStatus.MANUAL_FOCUS, model.focusPointState.value.unavailableStatus)
            assertNull(model.focusPointState.value.projection)

            // 4. Trim memory clears cached focus point state; re-toggling re-inspects
            val countBeforeTrim = inspectCount.get()
            harness.onMain {
                model.clearTransientCaches()
            }
            assertNull(model.focusPointState.value.unavailableStatus)
            assertNull(model.focusPointState.value.projection)

            harness.onMain {
                model.setFocusPointOverlayEnabled(false)
                model.setFocusPointOverlayEnabled(true)
            }
            val deadline2 = System.currentTimeMillis() + 5000L
            while (System.currentTimeMillis() < deadline2 && model.focusPointState.value.unavailableStatus == null) {
                Thread.sleep(15)
            }
            assertTrue("Cache cleared on trim must trigger fresh inspection", inspectCount.get() > countBeforeTrim)

            // 5. onCleared() clears state
            harness.onMain {
                val m = EditorViewModel::class.java.getDeclaredMethod("onCleared")
                m.isAccessible = true
                m.invoke(model)
            }
            assertNull(model.focusPointState.value.unavailableStatus)
            assertNull(model.focusPointState.value.projection)
        }
    }
}
