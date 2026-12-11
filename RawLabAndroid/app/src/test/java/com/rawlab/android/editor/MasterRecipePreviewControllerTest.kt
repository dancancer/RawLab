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
import com.rawlab.android.photo.HDRSourceInfo
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HslSettings
import com.rawlab.android.settings.HslTargetAvailability
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.HslTargetSample
import com.rawlab.android.settings.PhotoIdentity
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.cancel
import org.json.JSONArray
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger

class MasterRecipePreviewControllerTest {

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

    @Test
    fun rendersAllFourteenRecipesOffMainThreadProgressivelyAndOnlyWhenPickerVisible() {
        val catalog = loadCatalog()
        assertEquals(14, catalog.size)

        val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "recipe-test-main") }
        val workerExecutor = Executors.newSingleThreadExecutor { Thread(it, "recipe-test-worker") }
        val scope = CoroutineScope(SupervisorJob() + mainExecutor.asCoroutineDispatcher())
        val renderedThreads = CopyOnWriteArrayList<String>()
        val renderedIds = CopyOnWriteArrayList<String>()
        val renderedEdges = CopyOnWriteArrayList<Int>()
        val observedProgressSizes = CopyOnWriteArrayList<Int>()
        val tempFile = File.createTempFile("recipe-preview-", ".arw")
        try {
            val photo = ImportedPhoto(
                uri = android.net.TestUri.of("/${tempFile.absolutePath.trimStart('/')}", scheme = "file", authority = ""),
                name = tempFile.name,
                file = tempFile,
                identity = PhotoIdentity("file://${tempFile.absolutePath}"),
                inputKind = PhotoInputKind.RAW,
            )
            lateinit var controller: MasterRecipePreviewController
            controller = MasterRecipePreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { catalog },
                renderRecipe = { _, settings, _, edge, shouldContinue ->
                    assertTrue(shouldContinue())
                    renderedThreads += Thread.currentThread().name
                    renderedIds += requireNotNull(settings.recipeID)
                    renderedEdges += edge
                    observedProgressSizes += controller.previews.value.size
                    TestBitmaps.stub()
                },
            )

            // Picker closed -> zero renders even with SDR photo loaded.
            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO, canRender = true)
            Thread.sleep(50)
            assertTrue(renderedIds.isEmpty())
            assertTrue(controller.previews.value.isEmpty())

            // Open picker -> renders all 14 recipes sequentially on worker thread at edge=192.
            controller.setPickerVisible(true)
            awaitCondition { controller.previews.value.size == 14 }

            assertEquals(catalog.map { it.id }, renderedIds.toList())
            assertTrue(renderedEdges.all { it == MasterRecipePreviewPlanner.THUMBNAIL_LONG_EDGE })
            assertTrue(
                "All recipe thumbnails must render off the main thread: $renderedThreads",
                renderedThreads.all { it.startsWith("recipe-test-worker") && !it.startsWith("recipe-test-main") },
            )
            // Progressive publishing: each subsequent recipe sees the prior recipes already published.
            assertEquals((0 until 14).toList(), observedProgressSizes.toList())

            // Clicking recipes or adjusting tone/HSL/strength does NOT invalidate or re-render.
            val beforeCount = renderedIds.size
            controller.updateContext(
                photo,
                EditSettings(exposure = 0.7f, shadows = 0.2f).applyRecipe(catalog[3]).copy(strength = 1.4f),
                NativeProcessor.AUTO,
                canRender = true,
            )
            controller.updateContext(
                photo,
                EditSettings(hsl = HslSettings().withValue(1, 0, 25f)).applyRecipe(catalog[9]),
                NativeProcessor.AUTO,
                canRender = true,
            )
            Thread.sleep(60)
            assertEquals(beforeCount, renderedIds.size)
            assertEquals(14, controller.previews.value.size)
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
        val tempFile = File.createTempFile("recipe-debounce-", ".arw")
        try {
            val photo = ImportedPhoto(
                uri = android.net.TestUri.of("/${tempFile.absolutePath.trimStart('/')}", scheme = "file", authority = ""),
                name = tempFile.name,
                file = tempFile,
                identity = PhotoIdentity("file://${tempFile.absolutePath}"),
                inputKind = PhotoInputKind.RAW,
            )
            val controller = MasterRecipePreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 120L,
                recipesProvider = { catalog },
                renderRecipe = { _, settings, _, _, _ ->
                    renderedTemps += settings.temperature
                    TestBitmaps.stub()
                },
            )
            controller.setPickerVisible(true)
            controller.updateContext(photo, EditSettings(customWb = true, temperature = 4000f), NativeProcessor.AUTO)
            Thread.sleep(25)
            controller.updateContext(photo, EditSettings(customWb = true, temperature = 5000f), NativeProcessor.AUTO)
            Thread.sleep(25)
            controller.updateContext(photo, EditSettings(customWb = true, temperature = 6000f), NativeProcessor.AUTO)

            awaitCondition { controller.previews.value.size == 3 }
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
        val tempFile = File.createTempFile("recipe-stale-", ".arw")
        try {
            val photo = ImportedPhoto(
                uri = android.net.TestUri.of("/${tempFile.absolutePath.trimStart('/')}", scheme = "file", authority = ""),
                name = tempFile.name,
                file = tempFile,
                identity = PhotoIdentity("file://${tempFile.absolutePath}"),
                inputKind = PhotoInputKind.RAW,
            )
            val controller = MasterRecipePreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { catalog },
                renderRecipe = { _, _, _, _, shouldContinue ->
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
            controller.setPickerVisible(true)
            assertTrue(enteredFirst.await(5, TimeUnit.SECONDS))

            // Photo switch bumps generation and clears immediately while recipe #1 is mid-render.
            controller.onPhotoSwitch()
            assertTrue(controller.previews.value.isEmpty())

            // Allow blocked recipe #1 to finish returning its stale Bitmap.
            releaseFirst.countDown()
            Thread.sleep(100)

            assertEquals("shouldContinue must report false after photo switch", 0, shouldContinueObservedAfterSwitch.get())
            assertTrue("Stale bitmap must never be published after photo switch", controller.previews.value.isEmpty())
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
        val tempFile = File.createTempFile("recipe-close-", ".arw")
        try {
            val photo = ImportedPhoto(
                uri = android.net.TestUri.of("/${tempFile.absolutePath.trimStart('/')}", scheme = "file", authority = ""),
                name = tempFile.name,
                file = tempFile,
                identity = PhotoIdentity("file://${tempFile.absolutePath}"),
                inputKind = PhotoInputKind.RAW,
            )
            val controller = MasterRecipePreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { catalog },
                renderRecipe = { _, settings, _, _, _ ->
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
            controller.setPickerVisible(true)
            assertTrue(enteredSecond.await(5, TimeUnit.SECONDS))
            awaitCondition { controller.previews.value.size == 1 }

            // Close picker mid-loop -> cancels in-flight work; recipe #2's late result must NOT publish.
            controller.setPickerVisible(false)
            releaseSecond.countDown()
            Thread.sleep(80)
            assertEquals(setOf(catalog[0].id), controller.previews.value.keys)

            // Re-open picker on the same baseline -> resumes recipes #2..#4 without re-rendering #1.
            controller.setPickerVisible(true)
            awaitCondition { controller.previews.value.size == 4 }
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
        val tempFile = File.createTempFile("recipe-fallback-", ".arw")
        try {
            val photo = ImportedPhoto(
                uri = android.net.TestUri.of("/${tempFile.absolutePath.trimStart('/')}", scheme = "file", authority = ""),
                name = tempFile.name,
                file = tempFile,
                identity = PhotoIdentity("file://${tempFile.absolutePath}"),
                inputKind = PhotoInputKind.RAW,
            )
            val failingId = catalog[1].id
            val controller = MasterRecipePreviewController(
                scope = scope,
                workerDispatcher = workerExecutor.asCoroutineDispatcher(),
                debounceMs = 0L,
                recipesProvider = { catalog },
                renderRecipe = { _, settings, _, _, _ ->
                    if (settings.recipeID == failingId) throw IllegalStateException("Simulated LUT failure")
                    TestBitmaps.stub()
                },
            )
            controller.updateContext(photo, EditSettings(), NativeProcessor.AUTO)
            controller.setPickerVisible(true)

            awaitCondition { controller.previews.value.size == 3 }
            assertFalse(controller.previews.value.containsKey(failingId))
            assertTrue(controller.previews.value.containsKey(catalog[0].id))
            assertTrue(controller.previews.value.containsKey(catalog[2].id))
            assertTrue(controller.previews.value.containsKey(catalog[3].id))
        } finally {
            scope.cancel()
            mainExecutor.shutdownNow()
            workerExecutor.shutdownNow()
            tempFile.delete()
        }
    }

    @Test
    fun editorRendererReusesSingleNativeSessionForRecipeThumbnailsAndRespectsClose() {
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
            // First: main canvas preview initializes the single RenderEngine session.
            renderer.perform(
                Work.Preview(photo, EditSettings(), interactive = false, gpuMode = NativeProcessor.AUTO, includeNeutral = false),
                RenderCancellation(),
            )
            assertEquals(1, engineCreations.get())

            // Second: recipe thumbnail reuses the exact same RenderEngine (zero second RAW session).
            // Use neutral film (recipeID = null) so storage.lookPath doesn't require Android AssetManager in JVM test.
            val thumb = renderer.renderRecipeThumbnail(photo, EditSettings(film = "neutral"), NativeProcessor.AUTO)
            assertNotNull(thumb)
            assertEquals(1, engineCreations.get())
            assertEquals(Triple(192, true, false), previewCalls.last())

            // Third: shouldContinue = false aborts before invoking native preview.
            val countBeforeCancel = previewCalls.size
            assertNull(
                renderer.renderRecipeThumbnail(
                    photo,
                    EditSettings(film = "neutral"),
                    NativeProcessor.AUTO,
                    shouldContinue = { false },
                ),
            )
            assertEquals(countBeforeCancel, previewCalls.size)

            // Fourth: close prevents subsequent thumbnail renders cleanly.
            renderer.close()
            assertNull(renderer.renderRecipeThumbnail(photo, EditSettings(film = "neutral"), NativeProcessor.AUTO))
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
                recipeThumbnailHandler = { photo, settings, _, edge, _ ->
                    assertEquals(MasterRecipePreviewPlanner.THUMBNAIL_LONG_EDGE, edge)
                    assertFalse(Thread.currentThread().name.startsWith("test-vm-main"))
                    renderCalls += photo.name to requireNotNull(settings.recipeID)
                    TestBitmaps.stub()
                }
            }
            val model = harness.createViewModel(
                renderGateway = gateway,
                masterRecipesLoader = { catalog },
                masterRecipePreviewDebounceMs = 0L,
            )
            try {
                // 1) Import photo A and open Master Recipe picker -> renders all 14 thumbnails.
                harness.onMain { model.importPhoto(uriA) }
                harness.awaitState(model) { it.photo?.uri == uriA && it.canExport }
                assertTrue(model.masterRecipePreviews.value.isEmpty())

                harness.onMain { model.setMasterRecipePickerVisible(true) }
                awaitCondition { model.masterRecipePreviews.value.size == 14 }
                assertEquals(14, renderCalls.size)

                // 2) Switching recipes & editing tone keeps cache warm (zero extra thumbnail renders).
                harness.onMain {
                    model.edit(model.state.value.edits.applyRecipe(catalog.first()))
                }
                harness.awaitState(model) { it.edits.recipeID == catalog.first().id && it.canExport }
                Thread.sleep(40)
                assertEquals(14, renderCalls.size)
                assertEquals(14, model.masterRecipePreviews.value.size)

                // 3) Memory pressure (onTrimMemory) IMMEDIATELY clears cache back to emptyMap (Direction 1 fallback).
                @Suppress("DEPRECATION")
                harness.onMain { harness.app.dispatchTrimMemory(ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW) }
                assertTrue(
                    "onTrimMemory must immediately evict recipe previews",
                    model.masterRecipePreviews.value.isEmpty(),
                )

                // Re-opening picker re-populates thumbnails cleanly.
                harness.onMain {
                    model.setMasterRecipePickerVisible(false)
                    model.setMasterRecipePickerVisible(true)
                }
                awaitCondition { model.masterRecipePreviews.value.size == 14 }

                // 4) Entering HDR editing mode IMMEDIATELY clears cache and stays empty in HDR mode.
                harness.onMain { model.setHDRMode(true) }
                assertTrue(
                    "Entering HDR editing mode must immediately clear recipe previews",
                    model.masterRecipePreviews.value.isEmpty(),
                )
                harness.awaitState(model) { it.edits.isHDREditing && it.canExport }
                Thread.sleep(40)
                assertTrue(model.masterRecipePreviews.value.isEmpty())

                // Exit HDR back to SDR -> picker still visible so SDR previews regenerate.
                harness.onMain { model.setHDRMode(false) }
                harness.awaitState(model) { !it.edits.isHDREditing && it.canExport }
                awaitCondition { model.masterRecipePreviews.value.size == 14 }

                // 5) Photo switch (A -> B) IMMEDIATELY clears cache BEFORE photo B finishes decoding!
                harness.onMain { model.importPhoto(uriB) }
                assertTrue(importBEntered.await(5, TimeUnit.SECONDS))
                assertTrue(
                    "Photo switch must immediately evict photo A's recipe previews",
                    model.masterRecipePreviews.value.isEmpty(),
                )

                // Release photo B import -> fresh thumbnails render for photo B.
                importBRelease.countDown()
                harness.awaitState(model) { it.photo?.uri == uriB && it.canExport }
                awaitCondition {
                    model.masterRecipePreviews.value.size == 14 &&
                        renderCalls.count { (name, _) -> name == fileB.name } == 14
                }

                // 6) Geometry baseline edit invalidates and refreshes thumbnails cleanly.
                val beforeCropCount = renderCalls.size
                harness.onMain {
                    model.edit(
                        model.state.value.edits.copy(
                            geometry = GeometrySettings(cropX = 0.1f, cropY = 0.1f, cropWidth = 0.8f, cropHeight = 0.8f),
                        ),
                    )
                }
                harness.awaitState(model) { !it.edits.geometry.isIdentity && it.canExport }
                awaitCondition { renderCalls.size == beforeCropCount + 14 && model.masterRecipePreviews.value.size == 14 }

                // 7) onLowMemory also immediately clears cache.
                harness.onMain { harness.app.dispatchLowMemory() }
                assertTrue(model.masterRecipePreviews.value.isEmpty())

                // Re-populate and verify onCleared() clears cache immediately.
                harness.onMain {
                    model.setMasterRecipePickerVisible(false)
                    model.setMasterRecipePickerVisible(true)
                }
                awaitCondition { model.masterRecipePreviews.value.size == 14 }
                harness.onMain { model.clearForTest() }
                assertTrue(model.masterRecipePreviews.value.isEmpty())
            } finally {
                importBRelease.countDown()
                harness.onMain { model.clearForTest() }
            }
        }
    }

    @Test
    fun canRenderMasterRecipePreviewsYieldsDuringMainCanvasRenderInteractionAndNonRecipeDrafts() {
        EditorViewModelTestHarness().use { harness ->
            val model = harness.createViewModel()
            try {
                val baseEdits = EditSettings()
                val idle = EditorState(operation = Operation.NONE, rendering = false, previewResizePending = false, committingAdjustments = false, draft = null)
                assertTrue("Idle state must allow recipe thumbnails", model.canRenderMasterRecipePreviews(idle))

                val recipeDraftIdle = idle.copy(
                    draft = AdjustmentDraft(group = AdjustmentGroup.RECIPE, original = baseEdits, value = baseEdits, interacting = false),
                )
                assertTrue("Idle RECIPE tool draft must allow recipe thumbnails", model.canRenderMasterRecipePreviews(recipeDraftIdle))

                assertFalse("Main-canvas rendering must yield recipe thumbnails", model.canRenderMasterRecipePreviews(recipeDraftIdle.copy(rendering = true)))
                assertFalse("Preview resize pending must yield recipe thumbnails", model.canRenderMasterRecipePreviews(recipeDraftIdle.copy(previewResizePending = true)))
                assertFalse("Committing adjustments must yield recipe thumbnails", model.canRenderMasterRecipePreviews(recipeDraftIdle.copy(committingAdjustments = true)))
                assertFalse("Non-NONE operation must yield recipe thumbnails", model.canRenderMasterRecipePreviews(recipeDraftIdle.copy(operation = Operation.EXPORT)))
                assertFalse(
                    "Interactive slider drag in RECIPE draft must yield recipe thumbnails",
                    model.canRenderMasterRecipePreviews(
                        idle.copy(draft = AdjustmentDraft(group = AdjustmentGroup.RECIPE, original = baseEdits, value = baseEdits, interacting = true)),
                    ),
                )
                assertFalse(
                    "Other tool drafts (e.g. GEOMETRY) must yield recipe thumbnails",
                    model.canRenderMasterRecipePreviews(
                        idle.copy(draft = AdjustmentDraft(group = AdjustmentGroup.GEOMETRY, original = baseEdits, value = baseEdits, interacting = false)),
                    ),
                )
            } finally {
                harness.onMain { model.clearForTest() }
            }
        }
    }
}
