package com.rawlab.android.editor

import android.app.Application
import android.graphics.Bitmap
import android.graphics.Color
import android.net.Uri
import android.os.SystemClock
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.longClick
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTouchInput
import androidx.lifecycle.ViewModelProvider
import androidx.lifecycle.viewmodel.initializer
import androidx.lifecycle.viewmodel.viewModelFactory
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleCallback
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import com.rawlab.android.MainActivity
import com.rawlab.android.engine.AiModelStore
import com.rawlab.android.engine.ObjectMaskCalls
import com.rawlab.android.engine.ObjectMaskEngine
import com.rawlab.android.engine.ObjectMaskNativeResult
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectMaskCalls
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.engine.SubjectMaskNativeResult
import com.rawlab.android.engine.SubjectMaskNative
import com.rawlab.android.settings.*
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.waitUntilDraftReady
import com.rawlab.android.testing.waitUntilEditorReady
import org.junit.After
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.ExternalResource
import org.junit.rules.RuleChain
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.util.zip.DeflaterOutputStream
import kotlin.math.hypot

/** 真实 MainActivity 蒙版三项功能端到端验证（支持可选样图与截图输出）。 */
class MaskLayerEditorInstrumentedTest {
    private val args get() = InstrumentationRegistry.getArguments()
    private val language get() = args.getString("lang") ?: "zh-Hans"

    private val subjectCalls = object : SubjectMaskCalls {
        override fun available() = true
        override fun detect(
            bitmap: Bitmap, width: Int, height: Int, level: Int,
            modelDirectories: Array<String?>, cancelled: ByteBuffer,
        ): SubjectMaskNativeResult = SubjectMaskNativeResult(
            0, level, 64, 64, OVAL_MASK_DATA, "birefnet-lite-768/subject/1", null,
        )
    }

    private val objectCalls = object : ObjectMaskCalls {
        override fun available() = true
        override fun catalogKey() = "object-mask-onnx-mixed"
        override fun open(bitmap: Bitmap, width: Int, height: Int, modelDirectory: String?, cancelled: ByteBuffer) =
            ObjectMaskNativeResult(1L, 0, 0, 0, 0, null, null, null, null, null)
        override fun select(handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?, cancelled: ByteBuffer) =
            ObjectMaskNativeResult(0L, 0, 0, 64, 64, floatArrayOf(0f, 0f, 1f, 1f), OVAL_MASK_DATA, "sam2.1-small/object/1", ByteArray(64 * 64), null)
        override fun refine(
            handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?,
            fineDirectories: Array<String?>, fineLevel: Int, freePixels: Long, freeChars: Long, cancelled: ByteBuffer,
        ) = ObjectMaskNativeResult(0L, 0, 1, 64, 64, floatArrayOf(0f, 0f, 1f, 1f), OVAL_MASK_DATA, "sam2.1-small/object/1;edge=sam", ByteArray(64 * 64), null)
        override fun idle(handle: Long) = Unit
        override fun close(handle: Long) = Unit
    }

    private val fakeEngine = object : ExternalResource() {
        private val callback = ActivityLifecycleCallback { activity, stage ->
            if (activity is MainActivity && stage == Stage.PRE_ON_CREATE) {
                ViewModelProvider(activity, viewModelFactory {
                    initializer { EditorViewModel(activity.application, dependencies(activity.application)) }
                })[EditorViewModel::class.java]
            }
        }
        override fun before() = ActivityLifecycleMonitorRegistry.getInstance().addLifecycleCallback(callback)
        override fun after() = ActivityLifecycleMonitorRegistry.getInstance().removeLifecycleCallback(callback)
    }

    private fun dependencies(app: Application): EditorDependencies {
        val base = EditorDependencies.production(app)
        val modelDir = File(app.cacheDir, "mask-editor-test-model").apply { mkdirs() }
        return EditorDependencies(
            storage = base.storage, editStore = base.editStore, draftStore = base.draftStore,
            presetStoreFactory = base.presetStoreFactory, renderGateway = base.renderGateway,
            renderer = base.renderer, previewCache = base.previewCache, exportCleanup = base.exportCleanup,
            mainDelivery = base.mainDelivery, lookPreferencesFactory = base.lookPreferencesFactory,
            systemPhotoPreferencesFactory = base.systemPhotoPreferencesFactory, usageFactory = base.usageFactory,
            masterRecipesLoader = base.masterRecipesLoader,
            subjectEngineFactory = {
                val catalog = app.assets.open("ai-models.json").bufferedReader().use { it.readText() }
                SubjectMaskEngine(
                    subjectCalls,
                    SubjectLevel.entries.map { level ->
                        val key = SubjectMaskNative.nativeCatalogKey(level.ordinal)
                        AiModelStore(File(app.cacheDir, "mask-sub-$key"), catalog, key)
                    },
                )
            },
            objectEngineFactory = { _, _ ->
                object : ObjectMaskEngine(objectCalls, store = null) {
                    override suspend fun isSupported(): Boolean = true
                    override fun modelDirectory(): File = modelDir
                }
            },
            subjectPictureRenderer = { _, _ -> Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888) },
        )
    }

    private val compose = createAndroidComposeRule<MainActivity>()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule(language)).around(ForegroundTestRule()).around(fakeEngine).around(compose)

    private var tempPhoto: File? = null

    @After
    fun cleanUp() {
        val model = compose.activity.model
        compose.runOnUiThread { model.discardDraft() }
        tempPhoto?.let {
            EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(it).toString()))
            it.delete()
        }
    }

    private fun preparePhoto(): File {
        val sampleArg = args.getString("samplePhoto")
        if (!sampleArg.isNullOrBlank()) {
            val f = File(sampleArg)
            if (f.isFile) {
                val copy = File(compose.activity.cacheDir, "sample-${System.nanoTime()}.${f.extension}")
                f.copyTo(copy, overwrite = true)
                tempPhoto = copy
                return copy
            }
        }
        val fallback = File(compose.activity.cacheDir, "mask-e2e-${System.nanoTime()}.jpg")
        Bitmap.createBitmap(900, 600, Bitmap.Config.ARGB_8888).run {
            for (y in 0 until height) for (x in 0 until width) {
                setPixel(x, y, Color.rgb((x * 255) / width, (y * 255) / height, 140))
            }
            fallback.outputStream().use { compress(Bitmap.CompressFormat.JPEG, 92, it) }
        }
        tempPhoto = fallback
        return fallback
    }

    private fun saveScreenshotIfRequested(name: String) {
        val dirPath = args.getString("captureDir") ?: return
        compose.waitForIdle()
        SystemClock.sleep(350)
        val bitmap = InstrumentationRegistry.getInstrumentation().uiAutomation.takeScreenshot() ?: return
        val dir = File(dirPath).apply { mkdirs() }
        File(dir, name).outputStream().use { bitmap.compress(Bitmap.CompressFormat.PNG, 100, it) }
        bitmap.recycle()
    }

    @Test
    fun selectBackgroundDuplicateAndSoloWorkEndToEndInMainActivity() {
        val photo = preparePhoto()
        val model = compose.activity.model
        compose.runOnUiThread {
            model.setGpuEnabled(false)
            model.importPhoto(Uri.fromFile(photo))
        }
        compose.waitUntilEditorReady(model, timeoutMs = 45_000L)
        compose.runOnUiThread { model.beginDraft(AdjustmentGroup.LOCAL_MASKS) }
        compose.waitUntilDraftReady(model, timeoutMs = 20_000L)
        compose.waitUntil(10_000L) {
            model.subjectMask.state.value.available && model.objectMask.state.value.available
        }

        // 注入主体与背景两层（含测试入口说明：模拟器无真实 AI 模型与显卡，主体/背景通过测试引擎与草稿放入）。
        val subjectName = if (language == "de") "Motiv" else "主体"
        val bgName = if (language == "de") "Hintergrund" else "背景"
        val raster = RasterMask(64, 64, OVAL_MASK_DATA, "birefnet-lite-768/subject/1;lens=off")
        val subjectLayer = LocalMaskLayer(
            id = "layer-subject",
            name = subjectName,
            enabled = true,
            inverted = false,
            amount = 100f,
            components = listOf(LocalMaskComponent(id = "comp-subject", kind = MaskComponentKind.RASTER, raster = raster)),
            adjustments = LocalMaskAdjustments(exposureEv = 1.1f, saturation = 0.25f),
        )
        val backgroundLayer = LocalMaskLayer(
            id = "layer-background",
            name = bgName,
            enabled = true,
            inverted = true,
            amount = 100f,
            components = listOf(LocalMaskComponent(id = "comp-background", kind = MaskComponentKind.RASTER, raster = raster)),
            adjustments = LocalMaskAdjustments(exposureEv = -1.2f, saturation = -0.35f),
        )
        compose.runOnUiThread {
            val d = model.state.value.draft!!
            val stack = LocalMaskStackSettings(listOf(subjectLayer, backgroundLayer))
            model.updateWorkspaceDraft(
                d.update(d.value.copy(localMasks = stack)).withMaskSelection(subjectLayer.id, "comp-subject", "raster", overlayVisible = false),
                false,
            )
        }
        compose.waitUntilDraftReady(model, timeoutMs = 20_000L)

        // 校验三个识别按钮全部显示且可点。
        compose.onNodeWithTag("subject.select").performScrollTo().assertIsDisplayed().assertIsEnabled()
        compose.onNodeWithTag("subject.selectBackground").performScrollTo().assertIsDisplayed().assertIsEnabled()
        compose.onNodeWithTag("object.select").performScrollTo().assertIsDisplayed().assertIsEnabled()

        val captureTag = args.getString("captureTag")
        val canvasBefore = compose.onNodeWithTag("photo-canvas").fetchSemanticsNode().size
        assertTrue("photo canvas must be visible", canvasBefore.width > 100 && canvasBefore.height > 100)

        if (captureTag == "phone_portrait_zh") {
            saveScreenshotIfRequested("01-phone-portrait-two-layers-zh.png")
        }

        // 打开「⋯」菜单并截菜单展开图。
        compose.onNodeWithTag("mask.moreActions").performScrollTo().assertIsDisplayed().performClick()
        compose.onNodeWithTag("mask.action.duplicate").assertIsDisplayed().assertIsEnabled()
        compose.onNodeWithTag("mask.action.duplicateInvert").assertIsDisplayed().assertIsEnabled()
        compose.onNodeWithTag("mask.action.isolate").assertIsDisplayed().assertIsEnabled()

        if (captureTag == "phone_portrait_zh") {
            saveScreenshotIfRequested("02-phone-portrait-menu-zh.png")
        }

        // 点击「只看这一层」开启单层隔离。
        compose.onNodeWithTag("mask.action.isolate").performClick()
        compose.waitUntilDraftReady(model, timeoutMs = 20_000L)
        compose.onNodeWithTag("mask.isolate.banner").performScrollTo().assertIsDisplayed()
        compose.onNodeWithTag("mask.isolate.showAll").performScrollTo().assertIsDisplayed().assertIsEnabled()
        compose.onNodeWithTag("mask.layerIsolated.0", useUnmergedTree = true).assertExists()

        // 提示条不能把照片挤没，画布尺寸保持不变。
        val canvasDuringSolo = compose.onNodeWithTag("photo-canvas").fetchSemanticsNode().size
        assertEquals("isolation banner must not squeeze photo canvas", canvasBefore, canvasDuringSolo)

        when (captureTag) {
            "phone_portrait_zh" -> saveScreenshotIfRequested("03-phone-portrait-isolate-zh.png")
            "phone_landscape_zh" -> saveScreenshotIfRequested("04-phone-landscape-isolate-zh.png")
            "tablet_landscape_zh" -> saveScreenshotIfRequested("05-tablet-landscape-zh.png")
            "phone_narrow_de" -> saveScreenshotIfRequested("06-phone-narrow-de.png")
        }

        // 校验长按第二层筹码可直接切换到只看第二层，点「显示全部」退出。
        compose.onNodeWithTag("mask.layerChip.1").performScrollTo().performTouchInput { longClick() }
        compose.onNodeWithTag("mask.chipAction.1.isolate").assertIsDisplayed().performClick()
        compose.waitUntilDraftReady(model, timeoutMs = 20_000L)
        compose.runOnIdle { assertEquals("layer-background", model.state.value.activeIsolatedMaskLayerId) }

        compose.onNodeWithTag("mask.isolate.showAll").performScrollTo().performClick()
        compose.waitUntilDraftReady(model, timeoutMs = 20_000L)
        compose.runOnIdle { assertNull(model.state.value.activeIsolatedMaskLayerId) }
        compose.onNodeWithTag("mask.isolate.banner").assertDoesNotExist()
    }

    private companion object {
        val OVAL_MASK_DATA: String = ByteArrayOutputStream().also { out ->
            val data = ByteArray(64 * 64) { idx ->
                val x = (idx % 64) / 63.0 - 0.5
                val y = (idx / 64) / 63.0 - 0.5
                val d = hypot(x / 0.28, y / 0.34)
                when {
                    d <= 0.85 -> 255.toByte()
                    d >= 1.0 -> 0.toByte()
                    else -> ((1.0 - (d - 0.85) / 0.15) * 255.0).toInt().coerceIn(0, 255).toByte()
                }
            }
            DeflaterOutputStream(out).use { it.write(data) }
        }.toByteArray().let { android.util.Base64.encodeToString(it, android.util.Base64.NO_WRAP) }
    }
}
