package com.rawlab.android.editor.render

import android.os.Build
import com.rawlab.android.engine.HDRDisplayParameters
import com.rawlab.android.engine.HDRPreviewMode
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class HDRHardwareBufferAdapterTest {
    @Test
    fun shouldAttemptHardwareBuffer_requiresApi29PreferenceAndNativePair() {
        assertFalse(shouldAttemptHardwareBuffer(Build.VERSION_CODES.P, true, true))
        assertFalse(shouldAttemptHardwareBuffer(Build.VERSION_CODES.Q, false, true))
        assertFalse(shouldAttemptHardwareBuffer(Build.VERSION_CODES.Q, true, false))
        assertTrue(shouldAttemptHardwareBuffer(Build.VERSION_CODES.Q, true, true))
        assertTrue(shouldAttemptHardwareBuffer(35, true, true))
    }

    @Test
    fun displayFlags_mapsSdrAndFalseColorModes() {
        assertEquals(0, displayFlags(HDRDisplayParameters(4.0f, HDRPreviewMode.AUTOMATIC, false)))
        assertEquals(SONY2FUJI_HDR_DISPLAY_SDR, displayFlags(HDRDisplayParameters(4.0f, HDRPreviewMode.SDR, false)))
        assertEquals(SONY2FUJI_HDR_DISPLAY_FALSE_COLOR, displayFlags(HDRDisplayParameters(4.0f, HDRPreviewMode.AUTOMATIC, true)))
        assertEquals(
            SONY2FUJI_HDR_DISPLAY_SDR or SONY2FUJI_HDR_DISPLAY_FALSE_COLOR,
            displayFlags(HDRDisplayParameters(4.0f, HDRPreviewMode.SDR, true)),
        )
    }

    @Test
    fun canRetainBitmap_handlesAspectChanges() {
        assertTrue(canRetainBitmap(100, 50, 200, 100))
        assertFalse(canRetainBitmap(100, 50, 100, 100))
        assertFalse(canRetainBitmap(0, 50, 100, 50))
    }
}
