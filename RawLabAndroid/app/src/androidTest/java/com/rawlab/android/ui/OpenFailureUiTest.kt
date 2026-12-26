package com.rawlab.android.ui

import android.graphics.Bitmap
import android.net.Uri
import androidx.activity.ComponentActivity
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.ui.EditorScreen
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.testing.openWorkbenchTool
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import java.io.File

class OpenFailureUiTest {
    @get:Rule val compose = createAndroidComposeRule<ComponentActivity>()
    private val bitmap = Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888)
    private var state by mutableStateOf(EditorState(
        photo = ImportedPhoto(Uri.parse("content://rawlab.test/open-failure"), "shown.ARW", File("shown")),
        preview = PreviewPair(bitmap, bitmap, temperature = 6500f, tint = 0f),
        exact = false,
        error = "render failed",
    ))
    private var retries = 0
    private var closes = 0

    private fun show() = compose.setContent {
        RawLabTheme {
            EditorScreen(state = state, onAlbum = {}, onFile = {}, onEdit = { _, _ -> }, onRetry = { retries++ },
                onExport = {}, onMessageDismiss = {}, onLicenses = {}, onGpuChange = {}, onDismissOpenFailure = { closes++ })
        }
    }

    @Test fun toolCanBeLeftWhileThePhotoCannotBeDrawn() {
        show()
        compose.openWorkbenchTool(33)
        compose.onNodeWithTag("draft.apply").assertIsNotEnabled()
        compose.onNodeWithTag("draft.cancel").assertIsEnabled().performClick()
        compose.onNodeWithTag("editor-groups").assertIsDisplayed()
    }

    @Test fun noticeOfAFailedOpeningComesBeforeTheErrorOfTheShownPhoto() {
        state = state.copy(openFailure = "not opened", retryLegacyX3f = true)
        show()
        compose.onNodeWithText("not opened").assertIsDisplayed()
        compose.onNodeWithTag("x3f.retryLegacy").assertIsEnabled().performClick()
        compose.onNodeWithTag("open-failure.close").performClick()
        assertEquals(1 to 1, retries to closes)

        state = state.copy(openFailure = null, retryLegacyX3f = false)
        compose.onNodeWithText("render failed", substring = true).assertIsDisplayed()
        compose.onNodeWithTag("preview.retry").performClick()
        assertEquals(2 to 1, retries to closes)
    }

    @Test fun failureThatLeftThePictureIntactCanOnlyBeClosed() {
        state = state.copy(exact = true, error = "export failed")
        show()
        compose.onNodeWithText("export failed").assertIsDisplayed()
        compose.onNodeWithTag("preview.retry").assertDoesNotExist()
        compose.onNodeWithTag("error-notice.close").performClick()
        assertEquals(0 to 1, retries to closes)
    }
}
