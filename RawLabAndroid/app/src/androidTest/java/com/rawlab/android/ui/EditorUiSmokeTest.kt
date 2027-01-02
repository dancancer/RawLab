package com.rawlab.android.ui

import android.content.pm.ActivityInfo
import android.content.res.Configuration
import android.graphics.Bitmap
import android.net.Uri
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.unit.dp
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.MainActivity
import com.rawlab.android.R
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditSaveState
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.ui.EditorScreen
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.testing.*
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain
import java.io.File
import java.util.UUID

class EditorUiSmokeTest {
    private val compose = createAndroidComposeRule<MainActivity>()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("zh-Hans")).around(ForegroundTestRule()).around(compose)

    private fun rasterFixture(name: String, width: Int = 96, height: Int = 64): File = File(compose.activity.cacheDir, "$name-${UUID.randomUUID()}.png").also { file ->
        Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888).let { bitmap ->
            bitmap.eraseColor(0xFF336699.toInt())
            file.outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
            bitmap.recycle()
        }
    }

    @Test fun emptyEditorAboutAndLicensesSmoke() {
        compose.onNodeWithContentDescription(compose.activity.getString(R.string.export)).assertIsNotEnabled()
        compose.openEditorMenu()
        compose.onNodeWithText(compose.activity.getString(R.string.licenses)).performScrollTo().performClick()
        compose.waitUntil(15_000) {
            compose.onAllNodes(hasText("GLib-COPYING", substring = true)).fetchSemanticsNodes().isNotEmpty()
        }
        compose.onNodeWithText(compose.activity.getString(R.string.confirm)).performClick()
        compose.openEditorMenu()
        compose.onNodeWithText(compose.activity.getString(R.string.about_rawlab)).performScrollTo().performClick()
        val version = compose.activity.packageManager.getPackageInfo(compose.activity.packageName, 0).versionName
        compose.onNodeWithText("版本 $version").assertIsDisplayed()
        compose.onNodeWithText(compose.activity.getString(R.string.confirm)).performClick()
    }

    @Test fun workbenchGroupsToolsDraftApplyCancelUndoRedoResetSmoke() {
        val source = rasterFixture("workbench")
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)

            compose.openWorkbenchTool(2)
            compose.setNumericAdjustmentValue(R.string.exposure, "0.45")
            compose.waitUntilDraftReady(model)
            assertEquals(0.45f, model.state.value.visibleEdits.exposure, 0.001f)
            assertEquals(0f, model.state.value.edits.exposure, 0.001f)

            compose.cancelWorkbenchDraft(model)
            assertEquals(0f, model.state.value.edits.exposure, 0.001f)

            compose.openWorkbenchTool(2)
            compose.setNumericAdjustmentValue(R.string.exposure, "0.60")
            compose.applyWorkbenchDraft(model)
            assertEquals(0.60f, model.state.value.edits.exposure, 0.001f)

            compose.onNodeWithTag("workspace-undo").assertIsEnabled().performClick()
            compose.waitUntilEditorReady(model)
            assertEquals(0f, model.state.value.edits.exposure, 0.001f)
            compose.onNodeWithTag("workspace-redo").assertIsEnabled().performClick()
            compose.waitUntilEditorReady(model)
            assertEquals(0.60f, model.state.value.edits.exposure, 0.001f)
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    @Test fun compactPortraitAndLandscapeOrientationWithFineModeSmoke() {
        val source = rasterFixture("rotation")
        val model = compose.activity.model
        val originalOrientation = compose.activity.requestedOrientation
        try {
            compose.runOnUiThread {
                compose.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
                model.setGpuEnabled(false)
                model.importPhoto(Uri.fromFile(source))
            }
            compose.waitUntilEditorReady(model)
            compose.openWorkbenchTool(2)
            compose.toggleWorkbenchFine()
            compose.assertWorkbenchFine(true)
            compose.toggleWorkbenchHistogram()
            compose.onNodeWithTag("rgb-histogram-popup").assertIsDisplayed()
            compose.onNodeWithTag("rgb-histogram-plot").assertIsDisplayed()

            compose.runOnUiThread { compose.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE }
            compose.waitUntil(20_000) { compose.activity.resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE }
            compose.assertWorkbenchFine(true)
            compose.onNodeWithTag("adjustment-dock").assertIsDisplayed()
            compose.onNodeWithTag("editor-canvas").assertIsDisplayed()
            compose.cancelWorkbenchDraft(model)
        } finally {
            compose.runOnUiThread { compose.activity.requestedOrientation = originalOrientation }
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    @Test fun advancedControlsToneCurveHslGradingDenoiseEffectsLensSmoke() {
        val assets = InstrumentationRegistry.getInstrumentation().context.assets.list("").orEmpty()
        val assetName = if ("sample.RAW" in assets) "sample.RAW" else "bayer-demosaic.dng"
        val ext = if (assetName.endsWith(".dng", ignoreCase = true)) ".dng" else ".RAW"
        val source = File(compose.activity.cacheDir, "controls-${UUID.randomUUID()}$ext")
        InstrumentationRegistry.getInstrumentation().context.assets.open(assetName).use { input ->
            source.outputStream().use { input.copyTo(it) }
        }
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)

            compose.openWorkbenchTool(6)
            compose.onNodeWithTag("curve-channel-red").performScrollTo().performClick()
            compose.onNodeWithTag("curve-canvas").performScrollTo().assertIsDisplayed()
            compose.onNodeWithTag("curve-x").performScrollTo().assertIsDisplayed()
            compose.onNodeWithTag("curve-mode-parametric").performScrollTo().performClick()
            compose.onNodeWithTag("curve-parametric-readout").performScrollTo().assertIsDisplayed()
            compose.cancelWorkbenchDraft(model)

            compose.openWorkbenchTool(14)
            compose.onNodeWithTag("adjustment-value-${R.string.hsl_hue}").performScrollTo().assertIsDisplayed()
            compose.cancelWorkbenchDraft(model)

            compose.openWorkbenchTool(21)
            compose.onNodeWithTag("grading-wheel").performScrollTo().assertIsDisplayed()
            compose.cancelWorkbenchDraft(model)

            compose.openWorkbenchTool(10)
            compose.onNodeWithTag("adjustment-value-${R.string.sharpening}").performScrollTo().assertIsDisplayed()
            compose.cancelWorkbenchDraft(model)

            compose.openWorkbenchTool(11)
            compose.onNodeWithTag("adjustment-value-${R.string.denoise_luma}").performScrollTo().assertIsDisplayed()
            compose.cancelWorkbenchDraft(model)

            compose.openWorkbenchTool(12)
            compose.onNodeWithTag("adjustment-value-${R.string.vignette_amount}").performScrollTo().assertIsDisplayed()
            compose.cancelWorkbenchDraft(model)

            compose.openWorkbenchTool(16)
            compose.onNodeWithTag("lens.profile").performScrollTo().assertIsDisplayed()
            compose.cancelWorkbenchDraft(model)
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    @Test fun canvasZoomComparisonWipeAndSaveRetrySmoke() {
        val source = rasterFixture("canvas-zoom")
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)

            val canvas = compose.onNodeWithTag("photo-canvas")
            canvas.performTouchInput { doubleClick(center) }
            canvas.assert(SemanticsMatcher.expectValue(SemanticsProperties.StateDescription, "100%"))
            canvas.performTouchInput { doubleClick(center) }

            compose.onNodeWithContentDescription(compose.activity.getString(R.string.editor_compare_enable)).performClick()
            compose.onNodeWithTag("comparison-before").assertIsDisplayed()
            compose.onNodeWithTag("comparison-mode").performClick()
            compose.onNodeWithText(compose.activity.getString(R.string.editor_compare_wipe)).performClick()
            compose.onNodeWithTag("comparison-wipe").assertIsDisplayed()

            compose.openWorkbenchTool(2)
            compose.toggleWorkbenchHistogram()
            fun screenBounds(tag: String) = compose.onNodeWithTag(tag).fetchSemanticsNode().let {
                androidx.compose.ui.geometry.Rect(it.positionOnScreen, androidx.compose.ui.geometry.Size(it.size.width.toFloat(), it.size.height.toFloat()))
            }
            assertFalse("histogram covers the comparison mode button",
                screenBounds("rgb-histogram-popup").overlaps(screenBounds("comparison-mode")))
            compose.toggleWorkbenchHistogram()
            compose.cancelWorkbenchDraft(model)

            val exportRobot = ExportRobot(compose)
            exportRobot.openExportSheet(compose.activity.getString(R.string.export))
            InstrumentationRegistry.getInstrumentation().sendKeyDownUpSync(android.view.KeyEvent.KEYCODE_BACK)
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    @Test fun comparisonLabelsStayClearOfCanvasControls() {
        val source = rasterFixture("comparison-labels", width = 64, height = 96)
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)
            fun bounds(node: SemanticsNodeInteraction) = node.fetchSemanticsNode().let {
                androidx.compose.ui.geometry.Rect(it.positionOnScreen, androidx.compose.ui.geometry.Size(it.size.width.toFloat(), it.size.height.toFloat()))
            }
            val compareToggle = compose.onNodeWithContentDescription(compose.activity.getString(R.string.editor_compare_enable))
            fun assertLabelsClear(mode: String) {
                val controls = mapOf("undo" to bounds(compose.onNodeWithTag("workspace-undo")), "redo" to bounds(compose.onNodeWithTag("workspace-redo")),
                    "compare toggle" to bounds(compareToggle),
                    "mode button" to bounds(compose.onNodeWithTag("comparison-mode")))
                for (label in listOf("comparison-label-before", "comparison-label-after")) {
                    val rect = bounds(compose.onNodeWithTag(label).assertIsDisplayed())
                    for ((name, control) in controls) assertFalse("$mode: $label is covered by $name", rect.overlaps(control))
                }
            }

            compareToggle.performClick()
            compose.onNodeWithTag("comparison-before").assertIsDisplayed()
            assertLabelsClear("side by side")

            compose.onNodeWithTag("comparison-mode").performClick()
            compose.onNodeWithText(compose.activity.getString(R.string.editor_compare_wipe)).performClick()
            compose.onNodeWithTag("comparison-wipe").assertIsDisplayed()
            assertLabelsClear("wipe")
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    @Test fun failedOpeningSaysWhichPhotoIsShownAndLeavesItEditable() {
        val source = rasterFixture("open-failure")
        val broken = File(compose.activity.cacheDir, "open-failure-${UUID.randomUUID()}.heif").apply {
            writeBytes(byteArrayOf(0, 0, 0, 24) + "ftypheic".toByteArray() + ByteArray(4) + "heicmif1".toByteArray() + ByteArray(64))
        }
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(broken)) }
            compose.waitUntil(30_000) { model.state.value.openFailure != null }
            val reason = AppStrings.text(R.string.message_unable_to_read_file)
            compose.onNodeWithText(reason).assertIsDisplayed()

            compose.runOnUiThread { model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)
            compose.runOnUiThread { model.importPhoto(Uri.fromFile(broken)) }
            compose.waitUntil(30_000) { model.state.value.openFailure != null }
            assertEquals(Uri.fromFile(source), model.state.value.photo?.uri)
            compose.onNodeWithText("新照片没有打开，现在显示的仍是 ${source.name}。\n$reason").assertIsDisplayed()

            compose.openWorkbenchTool(33)
            compose.waitUntilDraftReady(model)
            assertEquals(AdjustmentGroup.LOCAL_MASKS, model.state.value.draft?.group)
            compose.cancelWorkbenchDraft(model)
            compose.onNodeWithTag("open-failure.close").performClick()
            compose.onNodeWithTag("open-failure.close").assertDoesNotExist()
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete(); broken.delete()
        }
    }
}
