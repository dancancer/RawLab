package com.rawlab.android.ui

import android.graphics.Bitmap
import android.net.Uri
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.hasTestTag
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.MainActivity
import com.rawlab.android.R
import com.rawlab.android.engine.AnalogBridge
import com.rawlab.android.engine.AnalogNegativeScanPreset
import com.rawlab.android.engine.FilmEmulsionSettings
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.openEditorMenu
import com.rawlab.android.testing.openWorkbenchTool
import com.rawlab.android.testing.waitUntilDraftReady
import com.rawlab.android.testing.waitUntilEditorReady
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain
import java.io.File
import java.util.UUID

class AnalogDarkroomUiInstrumentedTest {
    private val compose = createAndroidComposeRule<MainActivity>()

    @get:Rule
    val rule: RuleChain = RuleChain.outerRule(LanguageTestRule("en"))
        .around(ForegroundTestRule())
        .around(compose)

    private fun saveScreenshot(name: String) {
        compose.waitForIdle()
        val uiAutomation = InstrumentationRegistry.getInstrumentation().uiAutomation
        uiAutomation.waitForIdle(500, 5000)
        val dir = compose.activity.getExternalFilesDir("w23-shots") ?: compose.activity.filesDir
        dir.mkdirs()
        val out = File(dir, name)
        val bmp = uiAutomation.takeScreenshot()
        out.outputStream().use { bmp.compress(Bitmap.CompressFormat.PNG, 100, it) }
        bmp.recycle()
        val cmd = "cp ${out.absolutePath} /data/local/tmp/$name"
        android.os.ParcelFileDescriptor.AutoCloseInputStream(uiAutomation.executeShellCommand(cmd)).use { it.readBytes() }
    }

    private fun sceneFixture(): File = File(compose.activity.cacheDir, "w23-scene-${UUID.randomUUID()}.png").also { file ->
        val w = 480
        val h = 320
        val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        for (y in 0 until h) {
            for (x in 0 until w) {
                val r = if (y < 140) (60 + x * 140 / w) else if (x < 160) 190 else if (x < 320) 215 else 75
                val g = if (y < 140) (110 + y / 2) else if (x < 160) 85 else if (x < 320) 165 else 155
                val b = if (y < 140) 210 else if (x < 160) 70 else if (x < 320) 130 else 90
                bmp.setPixel(x, y, (0xFF shl 24) or (r shl 16) or (g shl 8) or b)
            }
        }
        file.outputStream().use { bmp.compress(Bitmap.CompressFormat.PNG, 100, it) }
        bmp.recycle()
    }

    @Test
    fun analogDarkroomNegativeScanAndNoticesSmoke() {
        assertTrue("Cold-start AnalogBridge must be available with A6 assets", AnalogBridge.isAvailable())
        val source = sceneFixture()
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)

            compose.openWorkbenchTool(0)
            compose.waitUntil(10_000) {
                compose.onAllNodes(hasTestTag("analog.darkroom.panel")).fetchSemanticsNodes().isNotEmpty()
            }
            compose.onNodeWithTag("analog.film.enabled").performScrollTo().performClick()
            compose.waitUntil(5_000) {
                compose.onAllNodes(hasTestTag("analog.film.stock")).fetchSemanticsNodes().isNotEmpty()
            }

            // Pick 800T Halation-Free from display_name dropdown
            compose.onNodeWithTag("analog.film.stock").performScrollTo().performClick()
            compose.onNodeWithText("800T Halation-Free").performScrollTo().performClick()
            assertEquals("CineStill 800T", model.state.value.visibleEdits.let {
                FilmEmulsionSettings.fromJson(it.filmEmulsionJson).stock
            })

            // Switch output_mode -> Negative Scan and select preset Cyan +0.50 (Auto WB On)
            compose.onNodeWithTag("analog.film.outputMode").performScrollTo().performClick()
            compose.onNodeWithText(compose.activity.getString(R.string.analog_output_mode_negative_scan)).performClick()
            compose.onNodeWithTag("analog.film.scanPreset").performScrollTo().performClick()
            compose.onNodeWithText(compose.activity.getString(AnalogNegativeScanPreset.CYAN_050_AUTO_WB_ON.titleRes)).performScrollTo().performClick()
            compose.onNodeWithTag("analog.film.scanPreset").performScrollTo().assertIsDisplayed()
            compose.waitUntilDraftReady(model)
            compose.waitForIdle()
            saveScreenshot("android-analog-presets.png")

            // Verify Custom fallback when exposure moves beyond 1e-4
            val currentFilm = FilmEmulsionSettings.fromJson(model.state.value.visibleEdits.filmEmulsionJson)
            val customScan = currentScanWithExposure(currentFilm, 0.35)
            assertEquals(AnalogNegativeScanPreset.CUSTOM_ID, AnalogNegativeScanPreset.selectionId(customScan.negativeScan))

            // Open Third-Party Notices dialog
            compose.onNodeWithTag("draft.cancel").performClick()
            compose.waitUntil(10_000) { model.state.value.draft == null }
            compose.openEditorMenu()
            compose.onNodeWithText(compose.activity.getString(R.string.licenses)).performScrollTo().performClick()
            compose.waitUntil(15_000) {
                compose.onAllNodes(hasText("rawtoaces-training-spectra", substring = true)).fetchSemanticsNodes().isNotEmpty() ||
                    compose.onAllNodes(hasText("GLib-COPYING", substring = true)).fetchSemanticsNodes().isNotEmpty()
            }
            compose.waitForIdle()
            saveScreenshot("android-notices.png")
            compose.onNodeWithText(compose.activity.getString(R.string.confirm)).performClick()
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    private fun currentScanWithExposure(film: FilmEmulsionSettings, exposure: Double): FilmEmulsionSettings =
        film.copy(negativeScan = film.negativeScan.copy(exposureEv = exposure))
}
