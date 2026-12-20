package com.rawlab.android.i18n

import androidx.test.platform.app.InstrumentationRegistry
import org.junit.Assert.assertEquals
import org.junit.Test
import com.rawlab.android.R

class AppStringsTest {
    @Test fun lookupFollowsSelectedLanguageWithoutAnyActivity() {
        val context = InstrumentationRegistry.getInstrumentation().targetContext
        val previous = AppStrings.preference(context)
        try {
            AppStrings.setPreference(context, "de")
            assertEquals("Farbton", AppStrings.text(R.string.hsl_hue))
            assertEquals("Korrigiert: Farbton", AppStrings.format(R.string.lens_corrected, "Farbton"))
        } finally {
            AppStrings.setPreference(context, previous)
        }
    }
}
