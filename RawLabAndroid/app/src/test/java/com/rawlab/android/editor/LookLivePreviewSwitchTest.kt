package com.rawlab.android.editor

import android.net.TestUri
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.selectable
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoIdentity
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.cancel
import org.json.JSONArray
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

class LookLivePreviewSwitchTest {

    private fun loadCatalog(): List<MasterRecipe> {
        val rows = JSONArray(File("../../Shared/master-recipes.json").readText())
        return (0 until rows.length()).map { MasterRecipe.decode(rows.getJSONObject(it)) }
    }

    private fun awaitCondition(timeoutMs: Long = 5_000L, predicate: () -> Boolean) {
        val deadline = System.currentTimeMillis() + timeoutMs
        while (System.currentTimeMillis() < deadline) {
            if (predicate()) return
            Thread.sleep(10)
        }
        assertTrue("Timed out waiting for condition", predicate())
    }

    private fun tempPhoto(prefix: String): Pair<File, ImportedPhoto> {
        val file = File.createTempFile(prefix, ".arw")
        val photo = ImportedPhoto(
            uri = TestUri.of("/${file.absolutePath.trimStart('/')}", scheme = "file", authority = ""),
            name = file.name,
            file = file,
            identity = PhotoIdentity("file://${file.absolutePath}"),
            inputKind = PhotoInputKind.RAW,
        )
        return file to photo
    }

    @Test
    fun disablingSwitchClearsBothDomainsBlocksFutureRendersAndReenablingRendersVisibleWithoutScrolling() {
        val catalog = loadCatalog().selectable().take(3)
        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "switch-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "switch-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val (fileA, photoA) = tempPhoto("switch-a-")
        val (fileB, photoB) = tempPhoto("switch-b-")
        val prefs = InMemorySharedPreferences()
        val renderCount = AtomicInteger(0)
        val films = listOf("neutral", "provia", "velvia", "astia", "acros")
        try {
            val controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                preferencesProvider = { prefs },
                recipesProvider = { catalog },
                renderThumbnail = { _, _, _, _, _ ->
                    renderCount.incrementAndGet()
                    TestBitmaps.stub()
                },
            )
            assertTrue("Switch must default to enabled", controller.livePreviewsEnabled.value)

            controller.updateContext(photoA, EditSettings(), NativeProcessor.AUTO, canRender = true)
            controller.setFilmWindow(films, setOf("neutral", "provia"))
            controller.setFilmPickerVisible(true)
            controller.setMasterRecipePickerVisible(true)
            awaitCondition {
                controller.filmPreviews.value.size == films.size &&
                    controller.masterRecipePreviews.value.size == catalog.size
            }

            // 1. 关掉开关：两份列表的小图立即清空
            controller.setLivePreviewsEnabled(false)
            assertFalse(controller.livePreviewsEnabled.value)
            assertTrue(controller.filmPreviews.value.isEmpty())
            assertTrue(controller.masterRecipePreviews.value.isEmpty())

            val countWhenDisabled = renderCount.get()
            // 接着改参数、换照片、滚动窗口、切后台再切回、重开面板：计算次数必须保持 0
            controller.updateContext(photoA, EditSettings(exposure = 0.6f), NativeProcessor.AUTO, canRender = true)
            controller.onPhotoSwitch()
            controller.updateContext(photoB, EditSettings(exposure = -0.3f), NativeProcessor.AUTO, canRender = true)
            controller.setFilmWindow(films, setOf("astia", "acros"))
            controller.setEditorActive(false)
            controller.setEditorActive(true)
            controller.setFilmPickerVisible(false)
            controller.setFilmPickerVisible(true)
            controller.setMasterRecipePickerVisible(false)
            controller.setMasterRecipePickerVisible(true)
            Thread.sleep(100)
            assertEquals("No thumbnails may render while switch is off", countWhenDisabled, renderCount.get())
            assertTrue(controller.filmPreviews.value.isEmpty())
            assertTrue(controller.masterRecipePreviews.value.isEmpty())

            // 3. 重新打开：不滚动、不重开面板，当前看得见的卡片立刻出图
            controller.setLivePreviewsEnabled(true)
            assertTrue(controller.livePreviewsEnabled.value)
            awaitCondition {
                controller.filmPreviews.value.containsKey("astia") &&
                    controller.filmPreviews.value.containsKey("acros") &&
                    controller.masterRecipePreviews.value.size == catalog.size
            }
            assertTrue(renderCount.get() > countWhenDisabled)
        } finally {
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            fileA.delete()
            fileB.delete()
        }
    }

    @Test
    fun disablingSwitchMidRenderDiscardsInFlightBitmap() {
        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "inflight-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "inflight-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val (file, photo) = tempPhoto("switch-inflight-")
        val entered = CountDownLatch(1)
        val release = CountDownLatch(1)
        val renderCalls = AtomicInteger(0)
        try {
            val controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { emptyList() },
                renderThumbnail = { _, _, _, _, _ ->
                    if (renderCalls.incrementAndGet() == 1) {
                        entered.countDown()
                        check(release.await(5, TimeUnit.SECONDS))
                    }
                    TestBitmaps.stub()
                },
            )
            val films = listOf("neutral", "provia")
            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO, canRender = true)
            controller.setFilmWindow(films, films.toSet())
            controller.setFilmPickerVisible(true)
            assertTrue(entered.await(5, TimeUnit.SECONDS))

            // 2. 正在算第一张时关掉开关：算完的那一张绝不能再发布出来，后续项也不得启动
            controller.setLivePreviewsEnabled(false)
            release.countDown()
            Thread.sleep(100)

            assertTrue("In-flight bitmap must never appear after disabling switch", controller.filmPreviews.value.isEmpty())
            assertEquals("Subsequent items must not render after disabling switch", 1, renderCalls.get())
        } finally {
            release.countDown()
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            file.delete()
        }
    }

    @Test
    fun preferencePersistsAcrossInstancesAndDefaultsToEnabledWhenEmptyOrCorrupted() {
        // 空偏好、字符串损坏、整数损坏一律当作开启
        val emptyPrefs = InMemorySharedPreferences()
        assertTrue(LookLivePreviewPreference.read(emptyPrefs))

        val stringCorrupted = InMemorySharedPreferences().apply {
            edit().putString(LookLivePreviewPreference.PREF_KEY, "not-a-boolean").apply()
        }
        assertTrue(LookLivePreviewPreference.read(stringCorrupted))

        val intCorrupted = InMemorySharedPreferences().apply {
            edit().putInt(LookLivePreviewPreference.PREF_KEY, 42).apply()
        }
        assertTrue(LookLivePreviewPreference.read(intCorrupted))

        // 模拟真实 Android SharedPreferences 在类型不匹配时抛 ClassCastException
        val throwingPrefs = object : android.content.SharedPreferences by InMemorySharedPreferences() {
            override fun contains(key: String?): Boolean = key == LookLivePreviewPreference.PREF_KEY
            override fun getBoolean(key: String?, defValue: Boolean): Boolean {
                throw ClassCastException("Corrupted preference type")
            }
        }
        assertTrue(LookLivePreviewPreference.read(throwingPrefs))

        // 4. 记住状态：用同一份 SharedPreferences 重建 EditorViewModel，保持关闭且不算任何小图
        EditorViewModelTestHarness().use { harness ->
            val (_, uri) = harness.createTempPhoto("persist-switch.raw")
            val renderCalls = AtomicInteger(0)
            val gateway = FakeRenderGateway { work, _ -> harness.defaultRender(work) }.apply {
                lookThumbnailHandler = { _, _, _, _, _ ->
                    renderCalls.incrementAndGet()
                    TestBitmaps.stub()
                }
            }
            val firstModel = harness.createViewModel(renderGateway = gateway, lookPreviewDebounceMs = 0L)
            try {
                assertTrue(firstModel.livePreviewsEnabled.value)
                harness.onMain { firstModel.setLivePreviewsEnabled(false) }
                assertFalse(firstModel.livePreviewsEnabled.value)
                val prefs = harness.app.sharedPrefsMap["look-browser"]!!
                assertEquals(0, prefs.commitCalls.get())
                assertTrue(prefs.applyCalls.get() > 0)
            } finally {
                harness.onMain { firstModel.clearForTest() }
            }

            val secondModel = harness.createViewModel(renderGateway = gateway, lookPreviewDebounceMs = 0L)
            try {
                awaitCondition { !secondModel.livePreviewsEnabled.value }
                harness.onMain { secondModel.importPhoto(uri) }
                harness.awaitState(secondModel) { it.photo?.uri == uri && it.canExport }
                harness.onMain {
                    secondModel.setFilmWindow(listOf("neutral", "provia"), setOf("neutral", "provia"))
                    secondModel.setFilmPickerVisible(true)
                    secondModel.setMasterRecipePickerVisible(true)
                }
                Thread.sleep(100)
                assertFalse(secondModel.livePreviewsEnabled.value)
                assertEquals("Restored disabled state must not render any thumbnails", 0, renderCalls.get())
                assertTrue(secondModel.filmPreviews.value.isEmpty())
                assertTrue(secondModel.masterRecipePreviews.value.isEmpty())
            } finally {
                harness.onMain { secondModel.clearForTest() }
            }
        }
    }

    @Test
    fun togglingSwitchCreatesNoUndoOrModifiedStateAndWorksWithoutPhotoOrDuringExport() {
        EditorViewModelTestHarness().use { harness ->
            val (_, uri) = harness.createTempPhoto("switch-noop-edits.raw")
            val destFile = File(harness.root, "switch-export.jpg")
            val destUri = TestUri.of("/${destFile.absolutePath.trimStart('/')}", scheme = "file", authority = "")
            val exportEntered = CountDownLatch(1)
            val exportRelease = CountDownLatch(1)
            val gateway = FakeRenderGateway { work, _ ->
                if (work is Work.Export) {
                    exportEntered.countDown()
                    check(exportRelease.await(5, TimeUnit.SECONDS))
                    WorkResult.Export
                } else {
                    harness.defaultRender(work)
                }
            }.apply {
                lookThumbnailHandler = { _, _, _, _, _ -> TestBitmaps.stub() }
            }
            val model = harness.createViewModel(renderGateway = gateway, lookPreviewDebounceMs = 0L)
            try {
                // 没打开照片时也能切换开关
                assertTrue(model.state.value.photo == null)
                harness.onMain { model.setLivePreviewsEnabled(false) }
                assertFalse(model.livePreviewsEnabled.value)
                harness.onMain { model.setLivePreviewsEnabled(true) }
                assertTrue(model.livePreviewsEnabled.value)

                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) { it.photo?.uri == uri && it.canExport }
                val editsBefore = model.state.value.edits
                val saveStateBefore = model.state.value.saveState

                // 进入 LOOK 草稿后切换开关：不产生撤销步骤，不把草稿或照片标成已修改
                harness.onMain { model.beginDraft(AdjustmentGroup.LOOK) }
                harness.awaitState(model) { it.draft?.group == AdjustmentGroup.LOOK }
                harness.onMain { model.setLivePreviewsEnabled(false) }
                harness.onMain { model.setLivePreviewsEnabled(true) }
                assertFalse("Toggling switch must not mark draft changed", model.state.value.draft!!.changed)
                assertFalse("Toggling switch must not add draft undo", model.state.value.draft!!.canUndo)
                assertFalse("Toggling switch must not add adjustment undo", harness.onMain { model.canUndoAdjustment })
                assertTrue("Toggling switch must not record adjustment transaction", harness.onMain { model.adjustmentTransactions.isEmpty() })
                assertEquals(editsBefore, model.state.value.edits)
                assertEquals(saveStateBefore, model.state.value.saveState)
                harness.onMain { model.discardDraft() }
                harness.awaitState(model) { it.draft == null && it.canExport }

                // 正在导出时也能切换开关
                val beginReady = CountDownLatch(1)
                harness.onMain {
                    model.beginExport { accepted ->
                        assertTrue(accepted)
                        beginReady.countDown()
                    }
                }
                assertTrue(beginReady.await(5, TimeUnit.SECONDS))
                harness.onMain { model.export(destUri, ExportFormat.JPEG) }
                assertTrue(exportEntered.await(5, TimeUnit.SECONDS))
                assertEquals(Operation.EXPORT, model.state.value.operation)

                harness.onMain { model.setLivePreviewsEnabled(false) }
                assertFalse("Switch must toggle to off during export", model.livePreviewsEnabled.value)
                harness.onMain { model.setLivePreviewsEnabled(true) }
                assertTrue("Switch must toggle back on during export", model.livePreviewsEnabled.value)
            } finally {
                exportRelease.countDown()
                harness.onMain { model.clearForTest() }
            }
        }
    }
}
