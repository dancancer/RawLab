package com.rawlab.android.editor

import android.content.ComponentCallbacks2
import com.rawlab.android.editor.render.EditorRenderer
import com.rawlab.android.editor.render.RenderCancellation
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.engine.NativeFrame
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.applyRecipe
import com.rawlab.android.looks.selectable
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HslSettings
import com.rawlab.android.settings.HslTargetAvailability
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.HslTargetSample
import com.rawlab.android.settings.LookChoice
import com.rawlab.android.settings.PhotoIdentity
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.cancel
import org.json.JSONArray
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNotSame
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

class LookPreviewControllerTest {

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
            uri = android.net.TestUri.of("/${file.absolutePath.trimStart('/')}", scheme = "file", authority = ""),
            name = file.name,
            file = file,
            identity = PhotoIdentity("file://${file.absolutePath}"),
            inputKind = PhotoInputKind.RAW,
        )
        return file to photo
    }

    @Test
    fun rendersAllThirteenSelectableRecipesOffMainThreadProgressivelyAndOnlyWhenPickerVisible() {
        val catalog = loadCatalog()
        val selectable = catalog.selectable()
        assertEquals(14, catalog.size)
        assertEquals(13, selectable.size)

        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "recipe-test-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "recipe-test-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val renderedThreads = CopyOnWriteArrayList<String>()
        val renderedIds = CopyOnWriteArrayList<String>()
        val renderedEdges = CopyOnWriteArrayList<Int>()
        val observedProgressSizes = CopyOnWriteArrayList<Int>()
        val (tempFile, photo) = tempPhoto("recipe-preview-")
        try {
            lateinit var controller: LookPreviewController
            controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { catalog },
                renderThumbnail = { _, settings, _, edge, shouldContinue ->
                    assertTrue(shouldContinue())
                    renderedThreads += Thread.currentThread().name
                    renderedIds += requireNotNull(settings.recipeID)
                    renderedEdges += edge
                    observedProgressSizes += controller.masterRecipePreviews.value.size
                    TestBitmaps.stub()
                },
            )

            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO, canRender = true)
            Thread.sleep(50)
            assertTrue(renderedIds.isEmpty())
            assertTrue(controller.masterRecipePreviews.value.isEmpty())

            controller.setMasterRecipePickerVisible(true)
            awaitCondition { controller.masterRecipePreviews.value.size == 13 }

            assertEquals(selectable.map { it.id }, renderedIds.toList())
            assertFalse(renderedIds.contains("cinestill_800t"))
            assertTrue(renderedEdges.all { it == LookPreviewPlanner.THUMBNAIL_LONG_EDGE })
            assertTrue(
                "All recipe thumbnails must render off the main thread: $renderedThreads",
                renderedThreads.all { it.startsWith("recipe-test-worker") && !it.startsWith("recipe-test-main") },
            )
            assertEquals((0 until 13).toList(), observedProgressSizes.toList())

            val beforeCount = renderedIds.size
            controller.updateContext(
                photo,
                EditSettings().applyRecipe(selectable[3]).copy(strength = 1.4f),
                NativeProcessor.AUTO,
                canRender = true,
            )
            controller.updateContext(
                photo,
                EditSettings(hsl = HslSettings().withValue(1, 0, 25f)).applyRecipe(selectable[9]),
                NativeProcessor.AUTO,
                canRender = true,
            )
            Thread.sleep(60)
            assertEquals(beforeCount, renderedIds.size)
            assertEquals(13, controller.masterRecipePreviews.value.size)

            val oldSnapshot = controller.masterRecipePreviews.value
            // 修改同一张照片的曝光：旧小图继续显示，新图逐张替换
            controller.updateContext(
                photo,
                EditSettings(exposure = 0.7f, shadows = 0.2f).applyRecipe(selectable[3]),
                NativeProcessor.AUTO,
                canRender = true,
            )
            assertEquals("Old recipe previews must stay visible during re-render", 13, controller.masterRecipePreviews.value.size)
            awaitCondition { renderedIds.size == beforeCount + 13 }
            assertEquals(13, controller.masterRecipePreviews.value.size)
            selectable.forEach { recipe ->
                assertNotSame(oldSnapshot[recipe.id], controller.masterRecipePreviews.value[recipe.id])
            }
        } finally {
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            tempFile.delete()
        }
    }

    @Test
    fun debouncesRapidBaselineKeyChanges() {
        val catalog = loadCatalog().take(3)
        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "debounce-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "debounce-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val renderedTemps = CopyOnWriteArrayList<Float>()
        val (tempFile, photo) = tempPhoto("recipe-debounce-")
        try {
            val controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 120L,
                recipesProvider = { catalog },
                renderThumbnail = { _, settings, _, _, _ ->
                    renderedTemps += settings.temperature
                    TestBitmaps.stub()
                },
            )
            controller.setMasterRecipePickerVisible(true)
            controller.updateContext(photo, EditSettings(customWb = true, temperature = 4000f), NativeProcessor.AUTO)
            Thread.sleep(25)
            controller.updateContext(photo, EditSettings(customWb = true, temperature = 5000f), NativeProcessor.AUTO)
            Thread.sleep(25)
            controller.updateContext(photo, EditSettings(customWb = true, temperature = 6000f), NativeProcessor.AUTO)

            awaitCondition { renderedTemps.size == 3 && controller.masterRecipePreviews.value.size == 3 }
            assertEquals(listOf(6000f, 6000f, 6000f), renderedTemps.toList())
        } finally {
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            tempFile.delete()
        }
    }

    @Test
    fun ignoresStaleResultsAfterPhotoSwitchAndToolClose() {
        val catalog = loadCatalog().take(4)
        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "stale-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "stale-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val enteredFirst = CountDownLatch(1)
        val releaseFirst = CountDownLatch(1)
        val shouldContinueObservedAfterSwitch = AtomicInteger(-1)
        val callCount = AtomicInteger(0)
        val (tempFile, photo) = tempPhoto("recipe-stale-")
        try {
            val controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { catalog },
                renderThumbnail = { _, _, _, _, shouldContinue ->
                    val index = callCount.incrementAndGet()
                    if (index == 1) {
                        enteredFirst.countDown()
                        check(releaseFirst.await(5, TimeUnit.SECONDS))
                        shouldContinueObservedAfterSwitch.set(if (shouldContinue()) 1 else 0)
                    }
                    TestBitmaps.stub()
                },
            )
            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO)
            controller.setMasterRecipePickerVisible(true)
            assertTrue(enteredFirst.await(5, TimeUnit.SECONDS))

            controller.onPhotoSwitch()
            assertTrue(controller.masterRecipePreviews.value.isEmpty())

            releaseFirst.countDown()
            Thread.sleep(100)

            assertEquals("shouldContinue must report false after photo switch", 0, shouldContinueObservedAfterSwitch.get())
            assertTrue("Stale bitmap must never be published after photo switch", controller.masterRecipePreviews.value.isEmpty())
            assertEquals("Subsequent recipes must not start after cancellation", 1, callCount.get())
        } finally {
            releaseFirst.countDown()
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            tempFile.delete()
        }
    }

    @Test
    fun closingPickerCancelsRemainingWorkAndReopeningResumesWithoutRerenderingCachedItems() {
        val catalog = loadCatalog().take(4)
        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "close-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "close-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val enteredSecond = CountDownLatch(1)
        val releaseSecond = CountDownLatch(1)
        val renderedIds = CopyOnWriteArrayList<String>()
        val (tempFile, photo) = tempPhoto("recipe-close-")
        try {
            val controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { catalog },
                renderThumbnail = { _, settings, _, _, _ ->
                    val id = requireNotNull(settings.recipeID)
                    renderedIds += id
                    if (id == catalog[1].id && renderedIds.count { it == id } == 1) {
                        enteredSecond.countDown()
                        check(releaseSecond.await(5, TimeUnit.SECONDS))
                    }
                    TestBitmaps.stub()
                },
            )
            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO)
            controller.setMasterRecipePickerVisible(true)
            assertTrue(enteredSecond.await(5, TimeUnit.SECONDS))
            awaitCondition { controller.masterRecipePreviews.value.size == 1 }

            controller.setMasterRecipePickerVisible(false)
            releaseSecond.countDown()
            Thread.sleep(80)
            assertEquals(setOf(catalog[0].id), controller.masterRecipePreviews.value.keys)

            controller.setMasterRecipePickerVisible(true)
            awaitCondition { controller.masterRecipePreviews.value.size == 4 }
            assertEquals(1, renderedIds.count { it == catalog[0].id })
        } finally {
            releaseSecond.countDown()
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            tempFile.delete()
        }
    }

    @Test
    fun individualRecipeFailureFallsBackCleanlyWhileOthersPublish() {
        val catalog = loadCatalog().take(4)
        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "fallback-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "fallback-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val (tempFile, photo) = tempPhoto("recipe-fallback-")
        try {
            val failingId = catalog[1].id
            val controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { catalog },
                renderThumbnail = { _, settings, _, _, _ ->
                    if (settings.recipeID == failingId) throw IllegalStateException("Simulated LUT failure")
                    TestBitmaps.stub()
                },
            )
            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO)
            controller.setMasterRecipePickerVisible(true)

            awaitCondition { controller.masterRecipePreviews.value.size == 3 }
            assertFalse(controller.masterRecipePreviews.value.containsKey(failingId))
            assertTrue(controller.masterRecipePreviews.value.containsKey(catalog[0].id))
            assertTrue(controller.masterRecipePreviews.value.containsKey(catalog[2].id))
            assertTrue(controller.masterRecipePreviews.value.containsKey(catalog[3].id))
        } finally {
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            tempFile.delete()
        }
    }

    @Test
    fun samePhotoEditKeepsOldFilmPreviewsUntilReplacedAndHandlesFailureVsCancellation() {
        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "film-stale-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "film-stale-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val (tempFile, photo) = tempPhoto("film-stale-")
        val ordered = listOf("neutral", "provia", "velvia")
        val enteredSecondPassProvia = CountDownLatch(1)
        val releaseSecondPassProvia = CountDownLatch(1)
        val failVelviaOnSecondPass = AtomicInteger(0)
        val secondPassEntered = AtomicInteger(0)
        try {
            val controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { emptyList() },
                renderThumbnail = { _, settings, _, _, _ ->
                    if (settings.exposure > 0.2f) {
                        if (settings.film == "provia" && secondPassEntered.incrementAndGet() == 1) {
                            enteredSecondPassProvia.countDown()
                            check(releaseSecondPassProvia.await(5, TimeUnit.SECONDS))
                        }
                        if (settings.film == "velvia" && failVelviaOnSecondPass.get() == 1) {
                            throw IllegalStateException("Simulated film render failure")
                        }
                    }
                    TestBitmaps.stub()
                },
            )
            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO, canRender = true)
            controller.setFilmWindow(ordered, ordered.toSet())
            controller.setFilmPickerVisible(true)
            awaitCondition { controller.filmPreviews.value.size == 3 }
            val initialBitmaps = controller.filmPreviews.value

            // 修改同一张照片的曝光：旧小图必须继续显示，先阻塞在 provia 上模拟中途取消
            failVelviaOnSecondPass.set(1)
            controller.updateContext(photo, EditSettings(exposure = 0.5f), NativeProcessor.AUTO, canRender = true)
            assertTrue(enteredSecondPassProvia.await(5, TimeUnit.SECONDS))
            // neutral 已替换成新图，provia/velvia 仍保留旧图
            assertNotSame(initialBitmaps["neutral"], controller.filmPreviews.value["neutral"])
            assertSame(initialBitmaps["provia"], controller.filmPreviews.value["provia"])
            assertSame(initialBitmaps["velvia"], controller.filmPreviews.value["velvia"])

            // 模拟主画面忙而取消正在渲染的 provia：被取消不算失败，旧图继续显示
            controller.updateContext(photo, EditSettings(exposure = 0.5f), NativeProcessor.AUTO, canRender = false)
            releaseSecondPassProvia.countDown()
            Thread.sleep(80)
            assertSame("Cancelled film must keep old preview instead of reverting to icon", initialBitmaps["provia"], controller.filmPreviews.value["provia"])

            // 恢复空闲：provia 重算后换新图；velvia 真正失败则退回图标（移出缓存）
            controller.updateContext(photo, EditSettings(exposure = 0.5f), NativeProcessor.AUTO, canRender = true)
            awaitCondition {
                controller.filmPreviews.value["provia"] !== initialBitmaps["provia"] &&
                    !controller.filmPreviews.value.containsKey("velvia")
            }
            assertEquals(setOf("neutral", "provia"), controller.filmPreviews.value.keys)
        } finally {
            releaseSecondPassProvia.countDown()
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            tempFile.delete()
        }
    }

    @Test
    fun filmWindowOnlyRendersVisibleAndNeighborsAndSharedQueueSerializesBothDomainsUnderCap() {
        val catalog = loadCatalog().selectable().take(4)
        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "shared-main") }
        val workerExecutor = Executors.newFixedThreadPool(4) { Thread(it, "shared-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val (tempFile, photo) = tempPhoto("shared-queue-")
        val orderedFilms = (0 until 16).map { if (it == 0) "neutral" else "film-$it" }
        val looks = orderedFilms.map { LookChoice(it, it, managed = it.startsWith("film-1")) }
        val renderedItems = CopyOnWriteArrayList<String>()
        val inFlight = AtomicInteger(0)
        val maxConcurrent = AtomicInteger(0)
        try {
            val controller = LookPreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                maxCachedEntries = 6,
                filmNeighborPadding = 2,
                recipesProvider = { catalog },
                renderThumbnail = { _, settings, _, _, _ ->
                    val current = inFlight.incrementAndGet()
                    maxConcurrent.accumulateAndGet(current, ::maxOf)
                    try {
                        Thread.sleep(10)
                        renderedItems += (settings.recipeID?.let { "recipe:$it" } ?: "film:${settings.film}")
                        TestBitmaps.stub()
                    } finally {
                        inFlight.decrementAndGet()
                    }
                },
            )
            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO, canRender = true, looks = looks)
            // 同时开启大师配方与胶片列表，验证同一时间合计最多只算一张，且只算胶片可视区及前后各 2 项
            controller.setFilmWindow(orderedFilms, setOf("neutral", "film-1"))
            controller.setFilmPickerVisible(true)
            controller.setMasterRecipePickerVisible(true)

            awaitCondition { renderedItems.size == 8 } // 4 个窗口胶片 (0..3) + 4 个配方
            assertEquals("Both lists combined must never render more than 1 thumbnail concurrently", 1, maxConcurrent.get())
            assertFalse("Off-window film must not be rendered", renderedItems.any { it == "film:film-10" || it == "film:film-15" })
            val totalCached = controller.filmPreviews.value.size + controller.masterRecipePreviews.value.size
            assertTrue("Combined cache across both domains must respect cap (<= 6), actual=$totalCached", totalCached <= 6)

            // 滑动胶片窗口到尾部：新可视项自动进入渲染
            controller.setFilmWindow(orderedFilms, setOf("film-14", "film-15"))
            awaitCondition {
                controller.filmPreviews.value.containsKey("film-14") &&
                    controller.filmPreviews.value.containsKey("film-15")
            }
            val totalAfterScroll = controller.filmPreviews.value.size + controller.masterRecipePreviews.value.size
            assertTrue("Cache must stay bounded after scrolling (<= 6), actual=$totalAfterScroll", totalAfterScroll <= 6)
        } finally {
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            tempFile.delete()
        }
    }

    @Test
    fun editorRendererReusesSingleNativeSessionForLookThumbnailsAndRespectsClose() {
        EditorViewModelTestHarness().use { harness ->
            val storage = harness.createStorage()
            val (file, uri) = harness.createTempPhoto("reuse-session.raw")
            val photo = ImportedPhoto(uri, file.name, file, PhotoIdentity(uri.toString()), PhotoInputKind.RAW)
            val engineCreations = AtomicInteger(0)
            val previewCalls = CopyOnWriteArrayList<Triple<Int, Boolean, Boolean>>()
            val fakeEngine = object : EditorRenderer.RenderEngine {
                override fun setGpuMode(mode: Int) = Unit
                override fun cancellationGeneration(): Long = 1L
                override fun cancelPreview() = Unit
                override fun releaseRasterCache() = Unit
                override fun preview(
                    input: File,
                    lut: File?,
                    settings: EditSettings,
                    edge: Int,
                    interactive: Boolean,
                    inputKind: PhotoInputKind,
                    cancellationGeneration: Long,
                ): NativeFrame = preview(input, lut, settings, edge, interactive, inputKind, cancellationGeneration, false)

                override fun preview(
                    input: File,
                    lut: File?,
                    settings: EditSettings,
                    edge: Int,
                    interactive: Boolean,
                    inputKind: PhotoInputKind,
                    cancellationGeneration: Long,
                    preferHardwareBuffer: Boolean,
                ): NativeFrame {
                    previewCalls += Triple(edge, interactive, preferHardwareBuffer)
                    return NativeFrame(edge, edge, TestBitmaps.stub(), 5500f, 0f, NativeProcessor.CPU)
                }

                override fun sampleHsl(
                    input: File,
                    lut: File?,
                    settings: EditSettings,
                    edge: Int,
                    interactive: Boolean,
                    inputKind: PhotoInputKind,
                    revision: HslTargetRevision,
                    x: Float,
                    y: Float,
                    cancellationGeneration: Long,
                ): HslTargetSample = HslTargetSample.unavailable(revision, HslTargetAvailability.FAILED)

                override fun export(
                    input: File,
                    lut: File?,
                    settings: EditSettings,
                    output: File,
                    format: ExportFormat,
                    longEdge: Int?,
                    inputKind: PhotoInputKind,
                    cancellationGeneration: Long,
                ): Int = NativeProcessor.CPU

                override fun autoExposure(input: File, settings: EditSettings, inputKind: PhotoInputKind): Float = 0f
                override fun decodeHDRCamera(
                    file: File,
                    info: HDRSourceInfo,
                    edge: Int,
                    cancellationGeneration: Long,
                    camera: HDRCameraDevelopmentSettings,
                    profileDirectory: File?,
                ): EditorRenderer.HdrImageHandle = error("unused")

                override fun renderHDR(
                    source: EditorRenderer.HdrImageHandle,
                    settings: HDRSettings,
                    edge: Int,
                    cancellationGeneration: Long,
                    lookDirectory: File?,
                ): EditorRenderer.HdrImageHandle = error("unused")

                override fun sampleHDRHsl(
                    source: EditorRenderer.HdrImageHandle,
                    settings: HDRSettings,
                    edge: Int,
                    revision: HslTargetRevision,
                    x: Float,
                    y: Float,
                    cancellationGeneration: Long,
                    lookDirectory: File?,
                ): HslTargetSample = error("unused")

                override fun estimateHDRExposure(
                    source: EditorRenderer.HdrImageHandle,
                    settings: HDRSettings,
                    cancellationGeneration: Long,
                ): Float = 0f

                override fun exportProRAW(
                    file: File,
                    info: HDRSourceInfo,
                    edits: EditSettings,
                    output: File,
                    keepHDR: Boolean,
                    edge: Int,
                    cancellationGeneration: Long,
                    lookDirectory: File?,
                ) = Unit

                override fun close() = Unit
            }

            val renderer = EditorRenderer(
                storage = storage,
                restore = { _, _ -> null },
                debuggable = false,
                engineFactory = {
                    engineCreations.incrementAndGet()
                    fakeEngine
                },
            )
            renderer.perform(
                Work.Preview(photo, EditSettings(), interactive = false, gpuMode = NativeProcessor.AUTO, includeNeutral = false),
                RenderCancellation(),
            )
            assertEquals(1, engineCreations.get())

            val thumb = renderer.renderLookThumbnail(photo, EditSettings(film = "neutral"), NativeProcessor.AUTO)
            assertNotNull(thumb)
            assertEquals(1, engineCreations.get())
            assertEquals(Triple(192, true, false), previewCalls.last())

            val countBeforeCancel = previewCalls.size
            assertNull(
                renderer.renderLookThumbnail(
                    photo,
                    EditSettings(film = "neutral"),
                    NativeProcessor.AUTO,
                    shouldContinue = { false },
                ),
            )
            assertEquals(countBeforeCancel, previewCalls.size)

            renderer.close()
            assertNull(renderer.renderLookThumbnail(photo, EditSettings(film = "neutral"), NativeProcessor.AUTO))
            assertEquals(countBeforeCancel, previewCalls.size)
        }
    }

    @Test
    fun viewModelImmediatelyClearsCacheOnPhotoSwitchHdrEntryMemoryPressureAndOnCleared() {
        val catalog = loadCatalog()
        EditorViewModelTestHarness().use { harness ->
            val (fileA, uriA) = harness.createTempPhoto("vm-a.raw")
            val (fileB, uriB) = harness.createTempPhoto("vm-b.raw")
            val importBEntered = CountDownLatch(1)
            val importBRelease = CountDownLatch(1)
            val renderCalls = CopyOnWriteArrayList<Pair<String, String>>()
            val hdrSourceA = HDRSourceInfo(
                width = 1600,
                height = 1200,
                orientation = 1,
                container = 1,
                protocol = 1,
                colorDescription = 1,
                contentHeadroom = 2.5f,
                headroomKind = 1,
                fingerprint = ByteArray(32) { 1 },
            )
            val editStoreDir = File(harness.app.filesDirectory, "edits")
            val gateway = FakeRenderGateway { work, _ ->
                when (work) {
                    is Work.Import -> {
                        if (work.uri == uriB) {
                            importBEntered.countDown()
                            check(importBRelease.await(5, TimeUnit.SECONDS))
                        }
                        val isA = work.uri == uriA
                        val file = if (isA) fileA else fileB
                        val photo = ImportedPhoto(
                            uri = work.uri,
                            name = file.name,
                            file = file,
                            identity = PhotoIdentity(work.uri.toString()),
                            inputKind = if (isA) PhotoInputKind.RASTER else PhotoInputKind.RAW,
                            validateOriginal = { check(file.isFile) },
                            hdrSource = if (isA) hdrSourceA else null,
                        )
                        val record = runCatching {
                            com.rawlab.android.settings.EditStore(editStoreDir).readState(photo.identity, isX3f = false)
                        }.getOrNull()
                        val edits = record?.settings ?: EditSettings()
                        WorkResult.Preview(
                            Work.Preview(
                                photo, edits, false, work.gpuMode,
                                importing = true, restored = record?.settings != null, importedRecord = record,
                            ),
                            TestBitmaps.pair(1600, 1200),
                        )
                    }
                    else -> harness.defaultRender(work)
                }
            }.apply {
                lookThumbnailHandler = { photo, settings, _, edge, _ ->
                    assertEquals(LookPreviewPlanner.THUMBNAIL_LONG_EDGE, edge)
                    assertFalse(Thread.currentThread().name.startsWith("test-vm-main"))
                    renderCalls += photo.name to (settings.recipeID ?: settings.film)
                    TestBitmaps.stub()
                }
            }
            val model = harness.createViewModel(
                renderGateway = gateway,
                masterRecipesLoader = { catalog },
                lookPreviewDebounceMs = 0L,
            )
            try {
                harness.onMain { model.importPhoto(uriA) }
                harness.awaitState(model) { it.photo?.uri == uriA && it.canExport }
                assertTrue(model.masterRecipePreviews.value.isEmpty())

                harness.onMain { model.setMasterRecipePickerVisible(true) }
                awaitCondition { model.masterRecipePreviews.value.size == 13 }
                assertEquals(13, renderCalls.size)

                harness.onMain {
                    model.edit(model.state.value.edits.applyRecipe(catalog.selectable().first()))
                }
                harness.awaitState(model) { it.edits.recipeID == catalog.selectable().first().id && it.canExport }
                Thread.sleep(40)
                assertEquals(13, renderCalls.size)
                assertEquals(13, model.masterRecipePreviews.value.size)

                @Suppress("DEPRECATION")
                harness.onMain { harness.app.dispatchTrimMemory(ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW) }
                assertTrue(
                    "onTrimMemory must immediately evict recipe previews",
                    model.masterRecipePreviews.value.isEmpty(),
                )

                harness.onMain {
                    model.setMasterRecipePickerVisible(false)
                    model.setMasterRecipePickerVisible(true)
                }
                awaitCondition { model.masterRecipePreviews.value.size == 13 }

                harness.onMain { model.setHDRMode(true) }
                assertTrue(
                    "Entering HDR editing mode must immediately clear recipe previews",
                    model.masterRecipePreviews.value.isEmpty(),
                )
                harness.awaitState(model) { it.edits.isHDREditing && it.canExport }
                Thread.sleep(40)
                assertTrue(model.masterRecipePreviews.value.isEmpty())

                harness.onMain { model.setHDRMode(false) }
                harness.awaitState(model) { !it.edits.isHDREditing && it.canExport }
                awaitCondition { model.masterRecipePreviews.value.size == 13 }

                harness.onMain { model.importPhoto(uriB) }
                assertTrue(importBEntered.await(5, TimeUnit.SECONDS))
                assertTrue(
                    "Photo switch must immediately evict photo A's recipe previews",
                    model.masterRecipePreviews.value.isEmpty(),
                )

                importBRelease.countDown()
                harness.awaitState(model) { it.photo?.uri == uriB && it.canExport }
                awaitCondition {
                    model.masterRecipePreviews.value.size == 13 &&
                        renderCalls.count { (name, _) -> name == fileB.name } == 13
                }

                val beforeCropCount = renderCalls.size
                harness.onMain {
                    model.edit(
                        model.state.value.edits.copy(
                            geometry = GeometrySettings(cropX = 0.1f, cropY = 0.1f, cropWidth = 0.8f, cropHeight = 0.8f),
                        ),
                    )
                }
                harness.awaitState(model) { !it.edits.geometry.isIdentity && it.canExport }
                awaitCondition { renderCalls.size == beforeCropCount + 13 && model.masterRecipePreviews.value.size == 13 }

                harness.onMain { harness.app.dispatchLowMemory() }
                assertTrue(model.masterRecipePreviews.value.isEmpty())

                harness.onMain {
                    model.setMasterRecipePickerVisible(false)
                    model.setMasterRecipePickerVisible(true)
                }
                awaitCondition { model.masterRecipePreviews.value.size == 13 }
                harness.onMain { model.clearForTest() }
                assertTrue(model.masterRecipePreviews.value.isEmpty())
            } finally {
                importBRelease.countDown()
                harness.onMain { model.clearForTest() }
            }
        }
    }

    @Test
    fun canRenderLookPreviewsYieldsDuringMainCanvasRenderInteractionZoomAndNonLookDrafts() {
        EditorViewModelTestHarness().use { harness ->
            val model = harness.createViewModel()
            try {
                val baseEdits = EditSettings()
                val idle = EditorState(operation = Operation.NONE, rendering = false, previewResizePending = false, committingAdjustments = false, draft = null)
                assertTrue("Idle state must allow look thumbnails", model.canRenderLookPreviews(idle))

                val recipeDraftIdle = idle.copy(
                    draft = AdjustmentDraft(group = AdjustmentGroup.RECIPE, original = baseEdits, value = baseEdits, interacting = false),
                )
                assertTrue("Idle RECIPE tool draft must allow look thumbnails", model.canRenderLookPreviews(recipeDraftIdle))

                val lookDraftIdle = idle.copy(
                    draft = AdjustmentDraft(group = AdjustmentGroup.LOOK, original = baseEdits, value = baseEdits, interacting = false),
                )
                assertTrue("Idle LOOK tool draft must allow look thumbnails", model.canRenderLookPreviews(lookDraftIdle))

                assertFalse("Main-canvas rendering must yield look thumbnails", model.canRenderLookPreviews(recipeDraftIdle.copy(rendering = true)))
                assertFalse("Preview resize pending must yield look thumbnails", model.canRenderLookPreviews(recipeDraftIdle.copy(previewResizePending = true)))
                assertFalse("Committing adjustments must yield look thumbnails", model.canRenderLookPreviews(recipeDraftIdle.copy(committingAdjustments = true)))
                assertFalse("Non-NONE operation must yield look thumbnails", model.canRenderLookPreviews(recipeDraftIdle.copy(operation = Operation.EXPORT)))
                assertFalse("Zoom detail loading must yield look thumbnails", LookPreviewPlanner.canRender(lookDraftIdle, detailBusy = true))
                assertFalse(
                    "Interactive slider drag in RECIPE draft must yield look thumbnails",
                    model.canRenderLookPreviews(
                        idle.copy(draft = AdjustmentDraft(group = AdjustmentGroup.RECIPE, original = baseEdits, value = baseEdits, interacting = true)),
                    ),
                )
                assertFalse(
                    "Interactive slider drag in LOOK draft must yield look thumbnails",
                    model.canRenderLookPreviews(
                        idle.copy(draft = AdjustmentDraft(group = AdjustmentGroup.LOOK, original = baseEdits, value = baseEdits, interacting = true)),
                    ),
                )
                assertFalse(
                    "Other tool drafts (e.g. GEOMETRY) must yield look thumbnails",
                    model.canRenderLookPreviews(
                        idle.copy(draft = AdjustmentDraft(group = AdjustmentGroup.GEOMETRY, original = baseEdits, value = baseEdits, interacting = false)),
                    ),
                )
            } finally {
                harness.onMain { model.clearForTest() }
            }
        }
    }
}
