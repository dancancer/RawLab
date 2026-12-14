package com.rawlab.android.editor

import android.graphics.Bitmap
import android.graphics.Color
import android.net.Uri
import androidx.activity.ComponentActivity
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.canvas.PhotoViewOptions
import com.rawlab.android.editor.inspection.InspectionSessionState
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.ui.EditorCanvas
import com.rawlab.android.editor.ui.EditorCanvasBottomStack
import com.rawlab.android.editor.ui.SnapshotSheet
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditSnapshot
import com.rawlab.android.settings.EditSnapshotRendition
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.QuarantinedSnapshot
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import java.io.File
import java.nio.file.Files

class SnapshotAndReferenceUiInstrumentedTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private fun solidBitmap(width: Int, height: Int, color: Int): Bitmap =
        Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888).apply {
            eraseColor(color)
        }

    private fun sampleHistogram(): RgbHistogram =
        RgbHistogram.fromNative(2, 2, IntArray(768).also { arr ->
            arr[60] = 4
            arr[256 + 128] = 4
            arr[512 + 220] = 4
        })!!

    @Test
    fun snapshotSheetRendersHealthyAndQuarantinedItemsAndInvokesCallbacks() {
        val snap = EditSnapshot(
            snapshotId = "11111111-1111-4111-8111-111111111111",
            photoKey = "content://rawlab.test/photo",
            rendition = EditSnapshotRendition.SDR,
            name = "Warm Sunset",
            schemaVersion = 23,
            payloadJson = """{"filmID":"velvia","masterRecipeID":null,"settings":{"settingsVersion":2}}""",
            createdAt = 1_700_000_000_000L,
            updatedAt = 1_700_000_000_000L,
        )
        val damaged = QuarantinedSnapshot(
            snapshotId = "22222222-2222-4222-8222-222222222222",
            photoKey = "content://rawlab.test/photo",
            rendition = EditSnapshotRendition.SDR,
            name = "Broken Row",
            reason = "corrupt_payload_json",
            rawUnusableBlob = "{bad",
        )
        var appliedName: String? = null
        var comparedId: String? = null
        var deletedId: String? = null

        compose.setContent {
            RawLabTheme {
                SnapshotSheet(
                    state = SnapshotLibraryUiState(
                        photoKey = snap.photoKey,
                        rendition = EditSnapshotRendition.SDR,
                        snapshots = listOf(snap),
                        quarantined = listOf(damaged),
                        activeSnapshotId = snap.snapshotId,
                        activeSnapshotName = snap.name,
                    ),
                    controlsEnabled = true,
                    onDismiss = {},
                    onCreateSnapshot = {},
                    onApplySnapshot = { appliedName = it.name },
                    onCompareSnapshotInReference = { comparedId = it.snapshotId },
                    onRenameSnapshot = { _, _ -> },
                    onDeleteSnapshot = { deletedId = it },
                )
            }
        }

        compose.onNodeWithTag("snapshot-sheet").assertIsDisplayed()
        compose.onNodeWithTag("snapshot-quarantined-banner").assertIsDisplayed()
        compose.onNodeWithText("Warm Sunset").assertIsDisplayed()
        compose.onNodeWithTag("snapshot-apply-${snap.snapshotId}").performClick()
        compose.runOnIdle { assertEquals("Warm Sunset", appliedName) }

        compose.onNodeWithTag("snapshot-quarantined-delete-${damaged.snapshotId}").performClick()
        compose.runOnIdle { assertEquals(damaged.snapshotId, deletedId) }

        compose.onNodeWithTag("snapshot-compare-${snap.snapshotId}").performClick()
        compose.runOnIdle { assertEquals(snap.snapshotId, comparedId) }
    }

    @Test
    fun referenceViewRendersSplitCanvasDualHistogramsAndCrossImageRgbHsbHud() {
        val activeBmp = solidBitmap(64, 64, Color.rgb(255, 128, 0))
        val refBmp = solidBitmap(64, 64, Color.rgb(0, 128, 255))
        val activeHist = sampleHistogram()
        val refHist = sampleHistogram()
        val pair = PreviewPair(
            neutral = activeBmp,
            result = activeBmp,
            temperature = 6500f,
            tint = 0f,
            neutralHistogram = activeHist,
            resultHistogram = activeHist,
            nativeWidth = 64,
            nativeHeight = 64,
        )
        val edits = EditSettings()
        val photo = ImportedPhoto(Uri.parse("content://rawlab.test/active"), "active.raw", File("active.raw"))
        val state = EditorState(photo = photo, edits = edits, preview = pair, exact = true)
        val refSource = ReferenceSource.ExternalImageRef(
            uri = Uri.parse("content://rawlab.test/ref"),
            displayName = "ref.jpg",
        )
        val refState = ReferenceViewState(
            source = refSource,
            frame = ReferenceFrame(
                source = refSource,
                bitmap = refBmp,
                histogram = refHist,
                sourceWidth = 64,
                sourceHeight = 64,
            ),
        )
        val inspection = InspectionSessionState(
            monitorEnabled = true,
            liveOutputX = 0.5f,
            liveOutputY = 0.5f,
        ).pinAnchor(0.5f, 0.5f)

        compose.setContent {
            RawLabTheme {
                EditorCanvas(
                    state = state,
                    compare = true,
                    photoCanvas = com.rawlab.android.editor.canvas.PhotoCanvasState(),
                    photoInfo = null,
                    infoMode = 0,
                    onInfoClick = {},
                    modifier = androidx.compose.ui.Modifier,
                    onAlbum = {},
                    onFile = {},
                    onLicenses = {},
                    onPreviewSizeChange = {},
                    onDraftEdit = { _, _ -> },
                    onSaveRetry = {},
                    view = PhotoViewOptions(),
                    workspaceControls = true,
                    histogramExpanded = true,
                    inspection = inspection,
                    referenceView = refState,
                )
                EditorCanvasBottomStack(
                    visible = true,
                    showInspection = true,
                    inspection = inspection,
                    pair = pair,
                    detailTiles = emptyList(),
                    detailOverlay = null,
                    holdingBefore = false,
                    onPinAnchor = {},
                    onSelectAnchor = {},
                    onRemoveAnchor = {},
                    onClearAnchors = {},
                    onSelectOverlay = {},
                    onToggleGray50 = {},
                    onCloseMonitor = {},
                    referenceView = refState,
                ) {}
            }
        }

        compose.onNodeWithTag("reference-preview-image").assertIsDisplayed()
        compose.onNodeWithTag("comparison-after").assertIsDisplayed()
        compose.onNodeWithTag("rgb-histogram-popup").assertIsDisplayed()
        compose.onNodeWithTag("rgb-histogram-reference-plot").assertIsDisplayed()
        compose.onNodeWithTag("inspection-live-reference").assertIsDisplayed()
        compose.onNodeWithTag("inspection-live-active").assertIsDisplayed()
        compose.onNodeWithTag("inspection-anchor-ref-1").assertIsDisplayed()
        compose.onNodeWithTag("inspection-anchor-active-1").assertIsDisplayed()
        compose.onNodeWithTag("inspection-reference-anchor-pin-1").assertIsDisplayed()
    }
}
