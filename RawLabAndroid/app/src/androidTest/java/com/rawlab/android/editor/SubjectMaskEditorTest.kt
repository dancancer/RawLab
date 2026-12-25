package com.rawlab.android.editor

import android.app.Application
import android.graphics.Bitmap
import android.graphics.Color
import android.net.Uri
import android.os.SystemClock
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.semantics.SemanticsActions
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsSelected
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onAllNodesWithTag
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performSemanticsAction
import androidx.compose.ui.test.performTextReplacement
import androidx.compose.ui.test.performTouchInput
import androidx.lifecycle.ViewModelProvider
import androidx.lifecycle.viewmodel.initializer
import androidx.lifecycle.viewmodel.viewModelFactory
import androidx.test.platform.app.InstrumentationRegistry
import androidx.test.runner.lifecycle.ActivityLifecycleCallback
import androidx.test.runner.lifecycle.ActivityLifecycleMonitorRegistry
import androidx.test.runner.lifecycle.Stage
import com.rawlab.android.MainActivity
import com.rawlab.android.R
import com.rawlab.android.engine.AiModelStore
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectMaskCalls
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.engine.SubjectMaskNative
import com.rawlab.android.engine.SubjectMaskNativeResult
import com.rawlab.android.i18n.AppStrings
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
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

/** 真实的编辑页，只把识别本身换掉：结果在用户做到一半时回来，不能动到他正在做的事。 */
class SubjectMaskEditorTest {
    private val detections = AtomicInteger()
    private val answers = LinkedBlockingQueue<SubjectMaskNativeResult>()
    private val calls = object : SubjectMaskCalls {
        override fun available() = true
        override fun detect(
            bitmap: Bitmap, width: Int, height: Int, level: Int, box: FloatArray?, modelDirectories: Array<String?>, cancelled: ByteBuffer,
        ): SubjectMaskNativeResult {
            detections.incrementAndGet()
            while (cancelled.get(0) == 0.toByte()) answers.poll(20, TimeUnit.MILLISECONDS)?.let { return it }
            return outcome(7)
        }
    }

    /** 界面创建之前先放好视图模型，[MainActivity] 会直接用它。 */
    private val fakeEngine = object : ExternalResource() {
        private val callback = ActivityLifecycleCallback { activity, stage ->
            if (activity is MainActivity && stage == Stage.PRE_ON_CREATE) ViewModelProvider(activity, viewModelFactory {
                initializer { EditorViewModel(activity.application, dependencies(activity.application)) }
            })[EditorViewModel::class.java]
        }
        override fun before() = ActivityLifecycleMonitorRegistry.getInstance().addLifecycleCallback(callback)
        override fun after() = ActivityLifecycleMonitorRegistry.getInstance().removeLifecycleCallback(callback)
    }

    private fun dependencies(app: Application) = EditorDependencies.production(app).run {
        EditorDependencies(
            storage = storage, editStore = editStore, draftStore = draftStore, presetStoreFactory = presetStoreFactory,
            renderGateway = renderGateway, renderer = renderer, previewCache = previewCache, exportCleanup = exportCleanup,
            mainDelivery = mainDelivery, lookPreferencesFactory = lookPreferencesFactory,
            systemPhotoPreferencesFactory = systemPhotoPreferencesFactory, usageFactory = usageFactory, masterRecipesLoader = masterRecipesLoader,
            subjectEngineFactory = {
                val catalog = app.assets.open("ai-models.json").bufferedReader().use { it.readText() }
                SubjectMaskEngine(calls, SubjectLevel.entries.map {
                    val key = SubjectMaskNative.nativeCatalogKey(it.ordinal)
                    AiModelStore(File(app.cacheDir, "subject-test/$key"), catalog, key)
                })
            },
            subjectPictureRenderer = { _, _ -> Bitmap.createBitmap(8, 8, Bitmap.Config.ARGB_8888) },
        )
    }

    private val compose = createAndroidComposeRule<MainActivity>()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule()).around(ForegroundTestRule()).around(fakeEngine).around(compose)

    private lateinit var photo: File
    private lateinit var model: EditorViewModel
    private var savedLevel: SubjectLevel? = null
    private val draft get() = model.state.value.draft!!
    private val layers get() = draft.value.localMasks.layers
    private val subject get() = model.subjectMask.state.value
    private val canvas get() = compose.onNodeWithTag("photo-canvas")

    @Before fun openTheMaskTool() {
        photo = File(compose.activity.cacheDir, "subject-${System.nanoTime()}.jpg")
        Bitmap.createBitmap(900, 600, Bitmap.Config.ARGB_8888).run {
            eraseColor(Color.GRAY)
            photo.outputStream().use { compress(Bitmap.CompressFormat.JPEG, 90, it) }
        }
        model = compose.activity.model
        compose.runOnUiThread { model.setGpuEnabled(false); model.importPhoto(Uri.fromFile(photo)) }
        compose.waitUntilEditorReady(model)
        compose.runOnUiThread { model.beginDraft(AdjustmentGroup.LOCAL_MASKS) }
        compose.waitUntilDraftReady(model)
        compose.waitUntil(10_000) { subject.available }
        // 应用会记住上次选的档位。
        savedLevel = subject.level
        compose.runOnUiThread { model.subjectMask.setLevel(SubjectLevel.BALANCED) }
    }

    @After fun clean() {
        if (!::model.isInitialized) return
        compose.runOnUiThread { model.discardDraft(); savedLevel?.let(model.subjectMask::setLevel) }
        EditStore(File(compose.activity.filesDir, "edits")).reset(PhotoIdentity(Uri.fromFile(photo).toString()))
        photo.delete()
    }

    /** 用户自己的画笔图层。 */
    private fun addBrushLayer() {
        val brush = LocalMaskLayer(id = "mine", components = listOf(LocalMaskComponent(id = "brush", kind = MaskComponentKind.BRUSH)))
        compose.runOnUiThread {
            model.updateWorkspaceDraft(draft.update(draft.value.copy(localMasks = LocalMaskStackSettings(listOf(brush)))).withMaskSelection("mine", "brush"))
        }
        compose.waitForIdle()
    }

    private fun select() {
        val before = detections.get()
        compose.onNodeWithTag("subject.select").performScrollTo().performClick()
        compose.waitUntil(10_000) { detections.get() == before + 1 }
        compose.onNodeWithTag("subject.cancel").assertIsDisplayed()
    }

    /** 识别完了，再等一阵：该加的图层早就加上了。 */
    private fun finish() {
        answers.put(found())
        letPass()
    }

    private fun found() = SubjectMaskNativeResult(0, SubjectLevel.BALANCED.ordinal, 8, 8, square, "test/subject/1", null)

    /** 测试里只有等待空闲时界面才会往下走，一直睡着的话菜单不会打开。 */
    private fun letPass() = repeat(40) { compose.waitForIdle(); SystemClock.sleep(20) }
    private fun back() {
        compose.waitForIdle()
        InstrumentationRegistry.getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK)
    }
    private fun outcome(code: Int) = SubjectMaskNativeResult(code, 0, 0, 0, null, null, null)

    /** 结果还没有加进来，用户的图层也没有变。 */
    private fun assertWaiting(what: String, count: Int) = compose.runOnIdle {
        assertEquals("$what: the layer has to wait", count, layers.size)
        assertEquals(what, SubjectMaskPhase.Detecting, subject.phase)
    }

    private fun awaitLayers(what: String, count: Int) {
        compose.waitUntil("$what: the layer never arrived", 5_000) { layers.size == count }
        compose.runOnIdle { assertEquals(what, SubjectMaskPhase.Idle, subject.phase) }
    }

    @Test fun aStrokeInProgressIsKeptAndStaysWhereItWasStarted() {
        addBrushLayer()
        select()
        canvas.performTouchInput { down(center - Offset(200f, 0f)); moveTo(center) }
        finish()
        assertWaiting("painting", 1)
        canvas.performTouchInput { moveTo(center + Offset(200f, 0f)); up() }
        awaitLayers("painting", 2)
        compose.runOnIdle {
            assertEquals("the stroke is kept", 1, layers.first().components.single().brush.strokes.size)
            assertEquals("and so is the selection", "mine", draft.activeMaskLayerId)
        }
        compose.onNodeWithText("已新建蒙版「主体」。").performScrollTo().assertIsDisplayed()
        // 只是按着，还没有画：第二次识别的结果也要等。
        select()
        canvas.performTouchInput { down(center) }
        finish()
        assertWaiting("pressing", 2)
        canvas.performTouchInput { up() }
        awaitLayers("pressing", 3)
    }

    @Test fun aStrokeStartedBeforeTheScreenShowsTheNewLayerKeepsBoth() {
        addBrushLayer()
        select()
        // 图层已经写入，屏幕上还是写入之前的样子：平时只有一两帧，连续点画正好会碰上。
        compose.mainClock.autoAdvance = false
        answers.put(found())
        val deadline = SystemClock.uptimeMillis() + 5_000
        while (compose.runOnUiThread { layers.size } < 2 && SystemClock.uptimeMillis() < deadline) SystemClock.sleep(10)
        compose.onNodeWithTag("subject.cancel").assertExists("the screen must still show the moment before")
        canvas.performTouchInput { down(center) }
        canvas.performTouchInput { up() }
        compose.mainClock.autoAdvance = true
        fun assertLayersAndStrokes(what: String, count: Int, strokes: Int) = compose.runOnIdle {
            assertEquals(what, count to strokes, layers.size to layers.sumOf { layer -> layer.components.sumOf { it.brush.strokes.size } })
        }
        assertLayersAndStrokes("the new layer and the stroke are kept", 2, 1)
        compose.runOnUiThread { model.undoDraft() }
        assertLayersAndStrokes("undo takes back the stroke", 2, 0)
        compose.runOnUiThread { model.undoDraft() }
        assertLayersAndStrokes("and then the layer", 1, 0)
    }

    @Test fun aHandleAtTheScreenEdgeResizesTheBoxInsteadOfGoingBack() {
        compose.onNodeWithTag("subject.box").performScrollTo().performClick()
        val shown = canvas.fetchSemanticsNode()
        val photo = Size(shown.size.width.toFloat(), shown.size.height.toFloat()).let { minOf(it.width, it.height * 1.5f) }.let { Size(it, it / 1.5f) }
        fun at(x: Float, y: Float) = shown.positionOnScreen +
            Offset((shown.size.width - photo.width) / 2 + x * photo.width, (shown.size.height - photo.height) / 2 + y * photo.height)
        swipe(at(.003f, .25f), at(.5f, .8f))
        assertNotNull("a box can start at the edge, box mode ${subject.boxMode}", subject.box)
        assertEquals(0f, subject.box!!.x0, .01f)
        swipe(at(.003f, .8f), at(.25f, .8f))
        assertTrue("the user is still drawing the box", subject.boxMode)
        assertEquals("the corner followed the finger", .25f, subject.box!!.x0, .02f)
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
        letPass()
    }

    @Test fun aMenuThatIsOpenOrOpeningStillBelongsToTheUsersLayer() {
        addBrushLayer()
        select()
        val add = compose.onNodeWithTag("mask.addComponent").performScrollTo()
        add.performClick()
        finish()
        assertWaiting("menu", 1)
        compose.onNodeWithText("径向渐变").performClick()
        awaitLayers("menu", 2)
        compose.runOnIdle { assertEquals("the component went into the user's layer", listOf(2, 1), layers.map { it.components.size }) }

        // 手指按着按钮时结果到了；抬起之后菜单才打开。
        compose.onNodeWithTag("mask.layerChip.0").performScrollTo().performClick()
        select()
        add.performScrollTo().performTouchInput { down(center) }
        finish()
        assertWaiting("pressing the menu button", 2)
        add.performTouchInput { up() }
        letPass()
        assertWaiting("the menu that just opened", 2)
        compose.onNodeWithText("亮度范围").performClick()
        awaitLayers("menu again", 3)
        compose.runOnIdle { assertEquals(listOf(3, 1, 1), layers.map { it.components.size }) }
    }

    @Test fun aNumberBeingTypedGoesToTheUsersLayer() {
        addBrushLayer()
        select()
        compose.onNodeWithTag("adjustment-value-${R.string.amount_short}").performScrollTo().performClick()
        val input = compose.onNodeWithTag("adjustment-input").assertIsDisplayed()
        finish()
        assertWaiting("number field", 1)
        input.performTextReplacement("40")
        compose.onNodeWithTag("adjustment-input-apply").performClick()
        awaitLayers("number field", 2)
        compose.runOnIdle { assertEquals(listOf(40f, 100f), layers.map { it.amount }) }
    }

    @Test fun nothingIsAddedBehindTheLeaveQuestion() {
        addBrushLayer()
        select()
        // 识别时返回键先停下识别，所以从预设菜单那边离开。
        compose.runOnUiThread { model.receiveSystemPhotos(listOf(Uri.fromFile(photo)), "leave-${System.nanoTime()}") }
        val question = AppStrings.text(R.string.adjustment_leave)
        compose.waitUntil(10_000) { compose.onAllNodesWithTag("subject.cancel").fetchSemanticsNodes().isNotEmpty() && isShown(question) }
        finish()
        assertWaiting("leave question", 1)
        compose.onNodeWithText(AppStrings.text(R.string.adjustment_continue)).performClick()
        awaitLayers("leave question", 2)
    }

    private fun isShown(text: String) = runCatching { compose.onNodeWithText(text).assertIsDisplayed() }.isSuccess

    @Test fun rotatingWithAFingerDownDoesNotLoseTheResult() {
        addBrushLayer()
        select()
        canvas.performTouchInput { down(center) }
        finish()
        assertWaiting("pressing", 1)
        compose.activityRule.scenario.recreate()
        awaitLayers("after the rotation", 2)
        assertSame("the same selection went on", model, compose.activity.model)
        compose.onNodeWithTag("subject.select").performScrollTo().assertIsEnabled()
    }

    @Test fun messagesNeverResizeThePhotoAndBackStopsOneThingAtATime() {
        fun size() = canvas.fetchSemanticsNode().size
        val before = size()
        select()
        assertEquals("selecting", before, size())
        answers.put(outcome(1))
        compose.waitUntil(5_000) { subject.notice != null }
        compose.onNodeWithTag("subject.notice").assertIsDisplayed()
        assertEquals("a message", before, size())
        select()
        answers.put(outcome(3))
        compose.waitUntil(5_000) { subject.phase is SubjectMaskPhase.NeedsModel }
        compose.onNodeWithTag("subject.download").performScrollTo().assertIsEnabled()
        assertEquals("a question", before, size())
        compose.onNodeWithTag("subject.dismiss").performScrollTo().performClick()

        compose.onNodeWithTag("subject.box").performScrollTo().performClick().assertIsSelected()
        assertEquals("a hint", before, size())
        canvas.performTouchInput { down(center - Offset(150f, 150f)); moveTo(center); moveTo(center + Offset(150f, 150f)); up() }
        compose.onNodeWithTag("subject.boxOutline").assertExists()
        val box = subject.box!!
        assertEquals("the box has its middle where the photo has", .5f, (box.x0 + box.x1) / 2, .02f)
        select()
        back()
        compose.waitUntil(5_000) { subject.phase == SubjectMaskPhase.Idle }
        compose.runOnIdle { assertEquals("only the selection stops", true to box, subject.boxMode to subject.box) }
        back()
        compose.waitUntil(5_000) { !subject.boxMode }
        assertNotNull("the tool is still open", model.state.value.draft)
        back()
        compose.waitUntil(5_000) { model.state.value.draft == null }
    }

    private companion object {
        /** 8x8 的蒙版，左半边选中。 */
        val square: String = java.io.ByteArrayOutputStream().also { out ->
            java.util.zip.DeflaterOutputStream(out).use { it.write(ByteArray(64) { index -> if (index % 8 < 4) -1 else 0 }) }
        }.toByteArray().let { android.util.Base64.encodeToString(it, android.util.Base64.NO_WRAP) }
    }
}
