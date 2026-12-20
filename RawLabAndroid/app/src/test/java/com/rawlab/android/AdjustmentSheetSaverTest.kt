package com.rawlab.android

import androidx.compose.runtime.saveable.SaverScope
import com.rawlab.android.editor.ui.AdjustmentSheet
import com.rawlab.android.editor.ui.AdjustmentSheetSaver
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class AdjustmentSheetSaverTest {
    private val scope = SaverScope { true }

    private fun roundTrip(sheet: AdjustmentSheet?): AdjustmentSheet? =
        with(AdjustmentSheetSaver) { scope.save(sheet) }?.let(AdjustmentSheetSaver::restore)

    @Test fun copyAndHistorySheetsAreRestored() {
        assertEquals(AdjustmentSheet.COPY, roundTrip(AdjustmentSheet.COPY))
        assertEquals(AdjustmentSheet.HISTORY, roundTrip(AdjustmentSheet.HISTORY))
    }

    @Test fun pasteSheetIsNotSaved() {
        assertNull(with(AdjustmentSheetSaver) { scope.save(AdjustmentSheet.PASTE) })
        assertNull(roundTrip(null))
    }
}
