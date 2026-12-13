package com.rawlab.android.ui

import android.net.Uri
import android.os.Build
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.test.platform.app.InstrumentationRegistry
import com.rawlab.android.MainActivity
import com.rawlab.android.R
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.X3fMode
import com.rawlab.android.testing.*
import org.junit.Assert.*
import org.junit.Assume.assumeTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain
import java.io.File
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

class HdrAndX3fUiSmokeTest {
    private val compose = createAndroidComposeRule<MainActivity>()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("zh-Hans")).around(ForegroundTestRule()).around(compose)

    @Test fun hdrSilverLookAndRenditionResetSmoke() {
        assumeTrue(Build.VERSION.SDK_INT >= 29)
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        assumeTrue(instrumentation.context.assets.list("")!!.contains("hdr-sample.jpg"))
        val source = File(compose.activity.cacheDir, "hdr-smoke-${UUID.randomUUID()}.jpg")
        instrumentation.context.assets.open("hdr-sample.jpg").use { input -> source.outputStream().use(input::copyTo) }
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)

            compose.openWorkbenchTool(0)
            compose.onNodeWithTag("hdr-look-silver").performScrollTo().performClick()
            compose.waitUntil(30_000) { model.state.value.visibleEdits.hdr?.lookSettings?.name == "HDR Silver" }
            compose.applyWorkbenchDraft(model)

            compose.openWorkbenchTool(25)
            compose.setNumericAdjustmentValue(R.string.hdr_sdr_exposure, "1.2")
            compose.applyWorkbenchDraft(model)
            assertEquals(1.2f, model.state.value.edits.hdr?.renditionSettings?.sdrExposureEV ?: 0f, 0.01f)

            compose.openWorkbenchMenuItem("processing-settings")
            compose.onNodeWithTag("hdr-rendition").performScrollTo().performClick()
            compose.onNodeWithTag("hdr-rendition-reset").performScrollTo().assertIsEnabled().performClick()
            compose.waitUntil(30_000) { model.state.value.edits.hdr?.renditionSettings?.isDefault == true }
            compose.onNodeWithText(compose.activity.getString(R.string.confirm)).performClick()
            compose.waitUntilEditorReady(model)
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    @Test fun x3fModeSwitchSmoke() {
        val source = File(compose.activity.cacheDir, "x3f-smoke-${UUID.randomUUID()}.X3F")
        InstrumentationRegistry.getInstrumentation().context.assets.open("sample.X3F").use { input ->
            source.outputStream().use { input.copyTo(it) }
        }
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)
            assertEquals(X3fMode.NORMAL, model.state.value.edits.x3fMode)

            compose.openWorkbenchMenuItem("processing-settings")
            compose.onNodeWithTag("x3f.mode.legacy").performScrollTo().performClick()
            compose.onNodeWithText(compose.activity.getString(R.string.confirm)).performClick()
            compose.waitUntilEditorReady(model)
            assertEquals(X3fMode.LEGACY, model.state.value.edits.x3fMode)
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    @Test fun processingVersionV4AndRawDetailSmoke() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val assets = instrumentation.context.assets.list("")!!.toSet()
        val assetName = if ("sample.RAW" in assets) "sample.RAW" else "bayer-demosaic.dng"
        val source = File(compose.activity.cacheDir, "v4-smoke-${UUID.randomUUID()}.DNG")
        instrumentation.context.assets.open(assetName).use { input ->
            source.outputStream().use { input.copyTo(it) }
        }
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)
            assertEquals(ProcessingIdentity.V4, model.state.value.edits.processing)
            assertTrue(model.state.value.edits.rawDetail)

            compose.openWorkbenchMenuItem("processing-settings")
            compose.onNodeWithTag("processing.version.4").performScrollTo().assertIsSelected()
            compose.onNodeWithTag("processing.rawDetail").performScrollTo().assertIsOn()
            compose.onNodeWithTag("processing.rawDetail.caption").performScrollTo().assertIsDisplayed()

            compose.onNodeWithTag("processing.rawDetail").performScrollTo().performClick()
            compose.waitUntil(30_000) { !model.state.value.edits.rawDetail && !model.state.value.rendering }
            compose.onNodeWithTag("processing.rawDetail").assertIsOff()

            compose.onNodeWithTag("processing.version.3").performScrollTo().performClick()
            compose.waitUntil(30_000) {
                model.state.value.edits.processing == ProcessingIdentity.V3 &&
                    model.state.value.edits.rawDetail &&
                    !model.state.value.rendering
            }
            compose.onNodeWithTag("processing.rawDetail").assertDoesNotExist()

            compose.onNodeWithText(compose.activity.getString(R.string.confirm)).performClick()
            compose.waitUntilEditorReady(model)
            assertEquals(ProcessingIdentity.V3, model.state.value.edits.processing)

            val undoDone = CountDownLatch(1)
            compose.runOnUiThread { model.undoAdjustment { undoDone.countDown() } }
            assertTrue(undoDone.await(15, TimeUnit.SECONDS))
            compose.waitUntilEditorReady(model)
            assertEquals(ProcessingIdentity.V4, model.state.value.edits.processing)
            assertFalse(model.state.value.edits.rawDetail)

            // Switch back to v3, persist, and re-import same file URI to verify v3 stays v3.
            compose.openWorkbenchMenuItem("processing-settings")
            compose.onNodeWithTag("processing.version.3").performScrollTo().performClick()
            compose.onNodeWithText(compose.activity.getString(R.string.confirm)).performClick()
            compose.waitUntilEditorReady(model)
            assertEquals(ProcessingIdentity.V3, model.state.value.edits.processing)

            compose.runOnUiThread { model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)
            assertEquals(ProcessingIdentity.V3, model.state.value.edits.processing)
            assertTrue(model.state.value.edits.rawDetail)
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }

    @Test fun cameraRawHdrProcessingVersionV4AndRawDetailSmoke() {
        val instrumentation = InstrumentationRegistry.getInstrumentation()
        val screenshotDir = InstrumentationRegistry.getArguments().getString("hdrV4ScreenshotDir")
        fun captureIfRequested(name: String) {
            if (screenshotDir.isNullOrBlank()) return
            compose.waitForIdle()
            val dir = if (screenshotDir.startsWith("/")) File(screenshotDir)
            else File(compose.activity.externalCacheDir ?: compose.activity.cacheDir, screenshotDir)
            dir.mkdirs()
            val bitmap = instrumentation.uiAutomation.takeScreenshot() ?: return
            File(dir, name).outputStream().use { out ->
                bitmap.compress(android.graphics.Bitmap.CompressFormat.PNG, 100, out)
            }
            bitmap.recycle()
        }

        val assets = instrumentation.context.assets.list("")!!.toSet()
        val assetName = if ("sample.RAW" in assets) "sample.RAW" else "bayer-demosaic.dng"
        val source = File(compose.activity.cacheDir, "hdr-v4-smoke-${UUID.randomUUID()}.DNG")
        instrumentation.context.assets.open(assetName).use { input ->
            source.outputStream().use { input.copyTo(it) }
        }
        val model = compose.activity.model
        try {
            compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(source)) }
            compose.waitUntilEditorReady(model)

            compose.openWorkbenchMenuItem("processing-settings")
            compose.onNodeWithTag("hdr-editing").performScrollTo().performClick()
            compose.waitUntil(30_000) { model.state.value.edits.isHDREditing && !model.state.value.rendering }

            // 1. Camera RAW HDR default v4 + RAW detail ON
            assertEquals(ProcessingIdentity.V4, model.state.value.edits.processing)
            assertTrue(model.state.value.edits.rawDetail)
            compose.onNodeWithTag("processing.version.4").performScrollTo().assertIsSelected()
            compose.onNodeWithTag("processing.rawDetail").performScrollTo().assertIsOn()
            compose.onNodeWithTag("processing.rawDetail.caption").performScrollTo().assertIsDisplayed()
            captureIfRequested("1-cam-hdr-v4-on.png")

            // 2. Toggle RAW detail OFF in Camera RAW HDR v4
            compose.onNodeWithTag("processing.rawDetail").performScrollTo().performClick()
            compose.waitUntil(30_000) { !model.state.value.edits.rawDetail && !model.state.value.rendering }
            compose.onNodeWithTag("processing.rawDetail").assertIsOff()
            captureIfRequested("2-cam-hdr-v4-off.png")

            // 3. Switch to v3 in Camera RAW HDR -> hides RAW detail and resets rawDetail=true
            compose.onNodeWithTag("processing.version.3").performScrollTo().performClick()
            compose.waitUntil(30_000) {
                model.state.value.edits.processing == ProcessingIdentity.V3 &&
                    model.state.value.edits.rawDetail &&
                    !model.state.value.rendering
            }
            compose.onNodeWithTag("processing.rawDetail").assertDoesNotExist()
            captureIfRequested("3-cam-hdr-v3.png")

            // 4. Undo restores v4 + rawDetail=false while staying in HDR mode
            compose.onNodeWithText(compose.activity.getString(R.string.confirm)).performClick()
            compose.waitUntilEditorReady(model)
            val undoDone = CountDownLatch(1)
            compose.runOnUiThread { model.undoAdjustment { undoDone.countDown() } }
            assertTrue(undoDone.await(15, TimeUnit.SECONDS))
            compose.waitUntilEditorReady(model)
            assertTrue(model.state.value.edits.isHDREditing)
            assertEquals(ProcessingIdentity.V4, model.state.value.edits.processing)
            assertFalse(model.state.value.edits.rawDetail)

            // 5. Gain-map raster HDR keeps processing version picker and RAW detail hidden
            if ("apple-legacy-macos26.jpg" in assets) {
                val gainMap = File(compose.activity.cacheDir, "hdr-gainmap-${UUID.randomUUID()}.jpg")
                try {
                    instrumentation.context.assets.open("apple-legacy-macos26.jpg").use { input ->
                        gainMap.outputStream().use { input.copyTo(it) }
                    }
                    compose.runOnUiThread { model.importPhoto(Uri.fromFile(gainMap)) }
                    compose.waitUntilEditorReady(model)
                    compose.openWorkbenchMenuItem("processing-settings")
                    if (!model.state.value.edits.isHDREditing) {
                        compose.onNodeWithTag("hdr-editing").performScrollTo().performClick()
                        compose.waitUntil(30_000) { model.state.value.edits.isHDREditing && !model.state.value.rendering }
                    }
                    compose.onNodeWithTag("processing.version.4").assertDoesNotExist()
                    compose.onNodeWithTag("processing.rawDetail").assertDoesNotExist()
                    captureIfRequested("4-non-cam-hdr-hidden.png")
                } finally {
                    EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(gainMap).toString()))
                    gainMap.delete()
                }
            }
        } finally {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(source).toString()))
            source.delete()
        }
    }
}
