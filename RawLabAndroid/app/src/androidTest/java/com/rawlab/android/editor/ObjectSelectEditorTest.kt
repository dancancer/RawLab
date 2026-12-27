package com.rawlab.android.editor

import android.app.Application
import android.content.pm.ActivityInfo
import android.graphics.Bitmap
import android.graphics.Color
import android.net.Uri
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.junit4.createAndroidComposeRule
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
import com.rawlab.android.editor.objectmask.ObjectSelectState
import com.rawlab.android.engine.AiModelStore
import com.rawlab.android.engine.ObjectMaskCalls
import com.rawlab.android.engine.ObjectMaskEngine
import com.rawlab.android.engine.ObjectMaskNativeResult
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectMaskCalls
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.engine.SubjectMaskNativeResult
import com.rawlab.android.settings.*
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.waitUntilDraftReady
import com.rawlab.android.testing.waitUntilEditorReady
import org.junit.After
import org.junit.Assert.*
import org.junit.Before
import org.junit.Rule
import org.junit.Test
import org.junit.rules.ExternalResource
import org.junit.rules.RuleChain
import java.io.File
import java.nio.ByteBuffer

/** 真实 MainActivity 端到端测试：返回键（先取消拖动再关闭工具）、旋转保留步骤、隐藏草稿底栏与一步写入撤销。 */
class ObjectSelectEditorTest {
    private val calls = object : ObjectMaskCalls {
        override fun available() = true
        override fun catalogKey() = "object-mask-onnx-mixed"
        override fun open(bitmap: Bitmap, width: Int, height: Int, modelDirectory: String?, cancelled: ByteBuffer) =
            ObjectMaskNativeResult(1L, 0, 0, 0, 0, null, null, null, null, null)
        override fun select(handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?, cancelled: ByteBuffer) =
            ObjectMaskNativeResult(0L, 0, 0, 8, 8, floatArrayOf(0f, 0f, 1f, 1f), SQUARE_DATA, "sam2.1-small/object/1", ByteArray(64) { 255.toByte() }, null)
        override fun refine(
            handle: Long, box: FloatArray?, pointCoords: FloatArray?, pointAdds: IntArray?,
            fineDirectories: Array<String?>, fineLevel: Int, freePixels: Long, freeChars: Long, cancelled: ByteBuffer,
        ) = ObjectMaskNativeResult(0L, 0, 1, 8, 8, floatArrayOf(0f, 0f, 1f, 1f), SQUARE_DATA, "sam2.1-small/object/1;edge=sam", ByteArray(64) { 255.toByte() }, null)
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
        val modelDir = File(app.cacheDir, "object-editor-test-model").apply { mkdirs() }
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
                    object : SubjectMaskCalls {
                        override fun available() = true
                        override fun detect(b: Bitmap, w: Int, h: Int, l: Int, d: Array<String?>, c: ByteBuffer) =
                            SubjectMaskNativeResult(1, l, 0, 0, null, null, null)
                    },
                    SubjectLevel.entries.map { AiModelStore(File(app.cacheDir, "obj-sub-$it"), catalog, "android-birefnet-512") },
                )
            },
            objectEngineFactory = { _, _ ->
                object : ObjectMaskEngine(calls, store = null) {
                    override suspend fun isSupported(): Boolean = true
                    override fun modelDirectory(): File = modelDir
                }
            },
            objectSettleDelayMs = 50L,
            subjectPictureRenderer = { _, _ -> Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888) },
        )
    }

    private val compose = createAndroidComposeRule<MainActivity>()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule()).around(ForegroundTestRule()).around(fakeEngine).around(compose)

    private lateinit var photo: File
    private lateinit var model: EditorViewModel

    @Before
    fun setUp() {
        photo = File(compose.activity.cacheDir, "object-ui-${System.nanoTime()}.jpg")
        Bitmap.createBitmap(900, 600, Bitmap.Config.ARGB_8888).run {
            eraseColor(Color.GRAY)
            photo.outputStream().use { compress(Bitmap.CompressFormat.JPEG, 90, it) }
        }
        model = compose.activity.model
        compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(photo)) }
        compose.waitUntilEditorReady(model)
        compose.runOnUiThread { model.beginDraft(AdjustmentGroup.LOCAL_MASKS) }
        compose.waitUntilDraftReady(model)
        compose.waitUntil(10_000) { model.objectMask.state.value.available }
    }

    @After
    fun tearDown() {
        if (!::model.isInitialized) return
        compose.runOnUiThread {
            compose.activity.requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED
            model.objectMask.leave()
            model.discardDraft()
        }
        EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(photo).toString()))
        photo.delete()
    }

    private fun back() {
        compose.waitForIdle()
        InstrumentationRegistry.getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK)
    }

    @Test
    fun backKeyCancelsActiveDragFirstThenClosesToolAndHidesDraftBar() {
        compose.onNodeWithTag("object.select").performScrollTo().performClick()
        compose.waitUntil(5_000) { model.objectMask.state.value.hint == ObjectSelectState.Hint.Draw }
        compose.onNodeWithTag("object.controls").assertIsDisplayed()
        // 底部 X / ✓ 栏必须隐藏，避免误点 ✓ 丢掉选区。
        compose.onNodeWithTag("draft.apply").assertDoesNotExist()
        compose.onNodeWithTag("draft.cancel").assertDoesNotExist()

        // 拖动中途按返回键：只取消拖动，松手不提交框，工具保持打开。
        compose.onNodeWithTag("photo-canvas").performTouchInput {
            down(center - Offset(80f, 80f))
            moveTo(center + Offset(80f, 80f))
        }
        compose.waitUntil(3_000) { model.objectMask.state.value.drag != null }
        compose.runOnUiThread { compose.activity.onBackPressedDispatcher.onBackPressed() }
        compose.waitUntil(3_000) { model.objectMask.state.value.drag == null }
        compose.onNodeWithTag("photo-canvas").performTouchInput { up() }
        compose.waitForIdle()
        assertNull("cancelled drag must not commit a box on finger up", model.objectMask.state.value.prompt.box)
        assertTrue("tool stays open after cancelling drag with back key", model.objectMask.state.value.isOpen)

        // 再按一次返回键关闭选择物体工具，回到常规蒙版面板。
        back()
        compose.waitUntil(3_000) { !model.objectMask.state.value.isOpen }
        compose.onNodeWithTag("draft.apply").assertIsDisplayed()
    }

    @Test
    fun rotationKeepsStepsAndDoneWritesOneObjectLayer() {
        compose.onNodeWithTag("object.select").performScrollTo().performClick()
        compose.waitUntil(5_000) { model.objectMask.state.value.hint == ObjectSelectState.Hint.Draw }
        compose.onNodeWithTag("photo-canvas").performTouchInput {
            down(center - Offset(100f, 80f))
            moveTo(center + Offset(100f, 80f))
            up()
        }
        compose.waitUntil(5_000) { model.objectMask.state.value.prompt.box != null }
        val boxBeforeRotation = model.objectMask.state.value.prompt.box

        // 模拟配置重建（旋转屏幕）：ViewModel 与步骤完好保留。
        compose.activityRule.scenario.recreate()
        compose.waitForIdle()
        compose.waitUntil(5_000) { compose.activity.model.objectMask.state.value.isOpen }
        assertEquals("box kept across rotation", boxBeforeRotation, compose.activity.model.objectMask.state.value.prompt.box)

        compose.onNodeWithTag("object.done").performClick()
        compose.waitUntil(5_000) { !compose.activity.model.objectMask.state.value.isOpen }
        val layers = compose.activity.model.state.value.draft!!.value.localMasks.layers
        assertEquals(1, layers.size)
        assertEquals("物体", layers.single().name)
    }

    /** 手掌、三指截屏等会让系统收回触摸，这不是用户点的一下或画的一个框。 */
    @Test
    fun touchCancelledBySystemIsNeitherPointNorBox() {
        compose.onNodeWithTag("object.select").performScrollTo().performClick()
        compose.waitUntil(5_000) { model.objectMask.state.value.hint == ObjectSelectState.Hint.Draw }
        val canvas = compose.onNodeWithTag("photo-canvas")
        canvas.performTouchInput { down(center); advanceEventTime(80); cancel() }
        compose.waitForIdle()
        assertTrue("no point: ${model.objectMask.state.value.prompt}", model.objectMask.state.value.prompt.isEmpty)
        canvas.performTouchInput { down(center - Offset(100f, 80f)); moveTo(center); moveTo(center + Offset(100f, 80f)); cancel() }
        compose.waitForIdle()
        assertTrue("no box: ${model.objectMask.state.value.prompt}", model.objectMask.state.value.prompt.isEmpty)
        assertNull(model.objectMask.state.value.drag)
        canvas.performTouchInput { down(center); up() }
        compose.waitForIdle()
        assertEquals("a real tap still counts", 1, model.objectMask.state.value.prompt.points.size)
    }

    @Test
    fun aBoxCanStartAtTheScreenEdgeInsteadOfGoingBack() {
        compose.onNodeWithTag("object.select").performScrollTo().performClick()
        compose.waitUntil(5_000) { model.objectMask.state.value.hint == ObjectSelectState.Hint.Draw }
        val shown = compose.onNodeWithTag("photo-canvas").fetchSemanticsNode()
        val photo = Size(shown.size.width.toFloat(), shown.size.height.toFloat()).let { minOf(it.width, it.height * 1.5f) }.let { Size(it, it / 1.5f) }
        fun at(x: Float, y: Float) = shown.positionOnScreen +
            Offset((shown.size.width - photo.width) / 2 + x * photo.width, (shown.size.height - photo.height) / 2 + y * photo.height)
        swipe(at(.003f, .25f), at(.5f, .8f))
        compose.waitForIdle()
        assertTrue("the tool is still open", model.objectMask.state.value.isOpen)
        assertEquals(0.0, model.objectMask.state.value.prompt.box!!.x0, .01)
    }

    /** 从系统那一层送进来的触摸，和真的手指一样先经过返回手势；[performTouchInput] 不会。 */
    private fun swipe(from: Offset, to: Offset) {
        compose.waitForIdle()
        SystemClock.sleep(500)  // 等系统知道哪些地方不要当成返回手势
        val automation = InstrumentationRegistry.getInstrumentation().uiAutomation
        val start = SystemClock.uptimeMillis()
        fun send(action: Int, point: Offset) = MotionEvent.obtain(start, SystemClock.uptimeMillis(), action, point.x, point.y, 0).run {
            source = InputDevice.SOURCE_TOUCHSCREEN
            automation.injectInputEvent(this, true)
            recycle()
        }
        send(MotionEvent.ACTION_DOWN, from)
        for (step in 1..20) { SystemClock.sleep(16); send(MotionEvent.ACTION_MOVE, from + (to - from) * (step / 20f)) }
        send(MotionEvent.ACTION_UP, to)
    }

    companion object {
        /** 8x8 的蒙版，左半边选中。 */
        private val SQUARE_DATA: String = java.io.ByteArrayOutputStream().also { out ->
            java.util.zip.DeflaterOutputStream(out).use { it.write(ByteArray(64) { index -> if (index % 8 < 4) -1 else 0 }) }
        }.toByteArray().let { android.util.Base64.encodeToString(it, android.util.Base64.NO_WRAP) }
    }
}
