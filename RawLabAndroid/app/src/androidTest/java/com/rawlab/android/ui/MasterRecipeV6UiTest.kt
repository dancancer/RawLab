package com.rawlab.android.ui

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Shader
import android.net.Uri
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithText
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollToNode
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.MainActivity
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.openWorkbenchTool
import com.rawlab.android.testing.waitUntilEditorReady
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain
import java.io.File
import java.util.UUID

class MasterRecipeV6UiTest {
    private val compose = createAndroidComposeRule<MainActivity>()
    @get:Rule
    val rule = RuleChain.outerRule(LanguageTestRule("zh-Hans")).around(ForegroundTestRule()).around(compose)

    private fun syntheticLandscapeFixture(name: String): File =
        File(compose.activity.cacheDir, "$name-${UUID.randomUUID()}.png").also { file ->
            val w = 960
            val h = 720
            val bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
            val canvas = Canvas(bitmap)
            val sky = Paint().apply {
                shader = LinearGradient(
                    0f, 0f, 0f, h * 0.6f,
                    intArrayOf(0xFF28588A.toInt(), 0xFF7FB3D5.toInt(), 0xFFF2D5A8.toInt()),
                    floatArrayOf(0f, 0.65f, 1f),
                    Shader.TileMode.CLAMP,
                )
            }
            canvas.drawRect(0f, 0f, w.toFloat(), h * 0.6f, sky)
            val ground = Paint().apply {
                shader = LinearGradient(
                    0f, h * 0.6f, 0f, h.toFloat(),
                    intArrayOf(0xFF4B6B46.toInt(), 0xFF263B25.toInt()),
                    null,
                    Shader.TileMode.CLAMP,
                )
            }
            canvas.drawRect(0f, h * 0.6f, w.toFloat(), h.toFloat(), ground)
            val sun = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFFFE6B0.toInt() }
            canvas.drawCircle(w * 0.72f, h * 0.28f, 76f, sun)
            val ridge = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF3A4E5C.toInt() }
            canvas.drawCircle(w * 0.25f, h * 0.64f, 220f, ridge)
            canvas.drawCircle(w * 0.62f, h * 0.66f, 190f, ridge)
            file.outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
            bitmap.recycle()
        }

    private fun saveScreenshot(fileName: String) {
        compose.waitForIdle()
        val shot = InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot() ?: return
        val dir = File(compose.activity.getExternalFilesDir(null) ?: compose.activity.filesDir, "recipes-v6-screenshots")
        dir.mkdirs()
        File(dir, fileName).outputStream().use { shot.compress(Bitmap.CompressFormat.PNG, 100, it) }
        shot.recycle()
    }

    @Test
    fun masterRecipeV6BasePreservationApplyFromOriginalAndRetiredFilter() {
        val source = syntheticLandscapeFixture("recipes-v6-ui")
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)

            // 1. No recipe selected: "从原片套用" is displayed and disabled; CineStill 800T not shown
            compose.openWorkbenchTool(15)
            compose.onNodeWithTag("master-recipe-apply-from-original").assertIsDisplayed().assertIsNotEnabled()
            assertTrue(compose.onAllNodesWithText("CineStill 800T").fetchSemanticsNodes().isEmpty())
            saveScreenshot("01-no-recipe.png")

            // Leave tool, set non-zero base exposure + highlights + shadows + relative WB, reopen tool 15
            compose.onNodeWithTag("draft.cancel").performClick()
            compose.waitUntilEditorReady(model)
            compose.runOnUiThread {
                model.edit(
                    model.state.value.edits.copy(
                        exposure = 0.6f,
                        highlights = 0.2f,
                        shadows = 0.15f,
                        temperature = 5800f,
                        tint = -6f,
                    ),
                )
            }
            compose.waitUntilEditorReady(model)

            // 2. Select v6 recipe "滨田英明": base values stay intact and "从原片套用" becomes enabled
            compose.openWorkbenchTool(15)
            compose.onNodeWithTag("master-recipe-choices").performScrollToNode(hasText("滨田英明"))
            compose.onNodeWithText("滨田英明").performClick()
            compose.waitUntil(30_000) {
                val cur = model.state.value
                !cur.rendering && cur.visibleEdits.recipeID == "hamada_daylight_v2"
            }
            val withRecipe = model.state.value.visibleEdits
            assertEquals("hamada_daylight_v2", withRecipe.recipeID)
            assertEquals(6, withRecipe.masterRecipeSettingsVersion)
            assertNotNull(withRecipe.activeRecipeOverlay)
            assertEquals(0.6f, withRecipe.exposure, 0.001f)
            assertEquals(0.2f, withRecipe.highlights, 0.001f)
            assertEquals(0.15f, withRecipe.shadows, 0.001f)
            assertEquals(5800f, withRecipe.temperature, 0.1f)
            assertEquals(-6f, withRecipe.tint, 0.01f)
            compose.onNodeWithTag("master-recipe-apply-from-original").assertIsDisplayed().assertIsEnabled()
            saveScreenshot("02-recipe-with-base.png")

            // 3. Tap "从原片套用": 5 base values reset to original, recipe stays active, button disables
            compose.onNodeWithTag("master-recipe-apply-from-original").performClick()
            compose.waitUntil(30_000) {
                val cur = model.state.value
                !cur.rendering && cur.visibleEdits.exposure == 0f
            }
            val afterOriginal = model.state.value.visibleEdits
            assertEquals("hamada_daylight_v2", afterOriginal.recipeID)
            assertEquals(0f, afterOriginal.exposure, 0.001f)
            assertEquals(0f, afterOriginal.highlights, 0.001f)
            assertEquals(0f, afterOriginal.shadows, 0.001f)
            assertEquals(6500f, afterOriginal.temperature, 0.1f)
            assertEquals(0f, afterOriginal.tint, 0.01f)
            compose.onNodeWithTag("master-recipe-apply-from-original").assertIsDisplayed().assertIsNotEnabled()
            saveScreenshot("03-after-apply-from-original.png")

            // One-step undo restores base values + recipe
            compose.runOnUiThread { model.undoDraft() }
            compose.waitUntil(30_000) {
                val cur = model.state.value
                !cur.rendering && kotlin.math.abs(cur.visibleEdits.exposure - 0.6f) < 0.001f
            }
            assertEquals("hamada_daylight_v2", model.state.value.visibleEdits.recipeID)
            assertEquals(0.6f, model.state.value.visibleEdits.exposure, 0.001f)

            // Retired CineStill 800T legacy record: no selected item in picker and "从原片套用" disabled
            compose.onNodeWithTag("draft.cancel").performClick()
            compose.waitUntilEditorReady(model)
            compose.runOnUiThread {
                model.edit(
                    EditSettings(
                        recipeID = "cinestill_800t",
                        masterRecipeSettingsVersion = 5,
                        exposure = 0.2f,
                    ),
                )
            }
            compose.waitUntilEditorReady(model)
            compose.openWorkbenchTool(15)
            compose.onNodeWithTag("master-recipe-apply-from-original").assertIsDisplayed().assertIsNotEnabled()
            assertNull(model.state.value.visibleEdits.activeRecipeOverlay)
            assertFalse(compose.onAllNodesWithText("CineStill 800T").fetchSemanticsNodes().isNotEmpty())
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }
}
