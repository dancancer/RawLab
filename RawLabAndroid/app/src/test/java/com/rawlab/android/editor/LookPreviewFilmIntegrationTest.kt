package com.rawlab.android.editor

import android.net.TestUri
import androidx.compose.ui.unit.dp
import com.rawlab.android.editor.canvas.NormalizedRect
import com.rawlab.android.editor.canvas.ViewportRoiRequest
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.editor.ui.LookPreviewCardSpec
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LocalMaskAdjustments
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskComponentKind
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

class LookPreviewFilmIntegrationTest {

    private fun awaitCondition(timeoutMs: Long = 5_000L, predicate: () -> Boolean) {
        val deadline = System.currentTimeMillis() + timeoutMs
        while (System.currentTimeMillis() < deadline) {
            if (predicate()) return
            Thread.sleep(10)
        }
        assertTrue("Timed out waiting for condition", predicate())
    }

    @Test
    fun filmPreviewsYieldDuringExportAndResumeUnfinishedItemsAfterExportCompletes() {
        EditorViewModelTestHarness().use { harness ->
            val (_, uri) = harness.createTempPhoto("export-resume.raw")
            val destFile = File(harness.root, "out.jpg")
            val destUri = TestUri.of("/${destFile.absolutePath.trimStart('/')}", scheme = "file", authority = "")
            val exportEntered = CountDownLatch(1)
            val exportRelease = CountDownLatch(1)
            val secondFilmEntered = CountDownLatch(1)
            val secondFilmRelease = CountDownLatch(1)
            val filmRenderCount = AtomicInteger(0)
            val renderedDuringExport = CopyOnWriteArrayList<String>()
            val exportingNow = AtomicBoolean(false)

            val gateway = FakeRenderGateway { work, _ ->
                if (work is Work.Export) {
                    exportingNow.set(true)
                    exportEntered.countDown()
                    check(exportRelease.await(5, TimeUnit.SECONDS))
                    exportingNow.set(false)
                    WorkResult.Export
                } else {
                    harness.defaultRender(work)
                }
            }.apply {
                lookThumbnailHandler = { _, settings, _, _, shouldContinue ->
                    if (exportingNow.get()) renderedDuringExport += settings.film
                    val idx = filmRenderCount.incrementAndGet()
                    if (idx == 2) {
                        secondFilmEntered.countDown()
                        check(secondFilmRelease.await(5, TimeUnit.SECONDS))
                    }
                    if (!shouldContinue()) null else TestBitmaps.stub()
                }
            }

            val model = harness.createViewModel(renderGateway = gateway, lookPreviewDebounceMs = 0L)
            try {
                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) { it.photo?.uri == uri && it.canExport }

                val films = listOf("neutral", "provia", "velvia", "astia")
                harness.onMain {
                    model.setFilmWindow(films, films.toSet())
                    model.setFilmPickerVisible(true)
                }
                assertTrue(secondFilmEntered.await(5, TimeUnit.SECONDS))
                awaitCondition { model.filmPreviews.value.size == 1 }

                // 导出开始：小图必须让路，不抢占导出
                val beginReady = CountDownLatch(1)
                harness.onMain {
                    model.beginExport { accepted ->
                        assertTrue(accepted)
                        beginReady.countDown()
                    }
                }
                assertTrue(beginReady.await(5, TimeUnit.SECONDS))
                secondFilmRelease.countDown()
                harness.onMain { model.export(destUri, ExportFormat.JPEG) }
                assertTrue(exportEntered.await(5, TimeUnit.SECONDS))
                Thread.sleep(60)
                assertTrue("No new film thumbnail may render while exporting", renderedDuringExport.isEmpty())
                assertTrue("Remaining films must pause during export", model.filmPreviews.value.size < 4)

                // 导出结束：没算完的胶片小图自动续算完成
                exportRelease.countDown()
                harness.awaitState(model) { it.operation == Operation.NONE && it.canExport }
                awaitCondition { model.filmPreviews.value.size == 4 }
                assertEquals(films.toSet(), model.filmPreviews.value.keys)
            } finally {
                secondFilmRelease.countDown()
                exportRelease.countDown()
                harness.onMain { model.clearForTest() }
            }
        }
    }

    @Test
    fun filmPreviewsYieldDuringZoomDetailLoadAndResumeWhenDetailFinishes() {
        EditorViewModelTestHarness().use { harness ->
            val (_, uri) = harness.createTempPhoto("zoom-yield.raw")
            val detailEntered = CountDownLatch(1)
            val detailRelease = CountDownLatch(1)
            val renderedFilms = CopyOnWriteArrayList<String>()
            val gateway = FakeRenderGateway { work, _ ->
                if (work is Work.DetailPreview) {
                    detailEntered.countDown()
                    check(detailRelease.await(5, TimeUnit.SECONDS))
                }
                harness.defaultRender(work)
            }.apply {
                lookThumbnailHandler = { _, settings, _, _, _ ->
                    renderedFilms += settings.film
                    TestBitmaps.stub()
                }
            }
            val model = harness.createViewModel(
                renderGateway = gateway,
                detailDebounceDelayMs = 0L,
                lookPreviewDebounceMs = 0L,
            )
            try {
                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) { it.photo?.uri == uri && it.canExport }

                // 放大进入细节瓦片渲染
                harness.onMain {
                    model.updateDetailRequest(
                        ViewportRoiRequest(
                            visibleRect = NormalizedRect(0.25f, 0.25f, 0.75f, 0.75f),
                            overscanRect = NormalizedRect(0.25f, 0.25f, 0.75f, 0.75f),
                            zoomScale = 1.0f,
                            baseScale = 0.25f,
                            maxOutputLongEdge = 512,
                        ),
                    )
                }
                assertTrue(detailEntered.await(5, TimeUnit.SECONDS))
                assertFalse("Detail loading must suppress look previews", harness.onMain { model.canRenderLookPreviews(model.state.value) })

                val films = listOf("neutral", "provia", "velvia")
                harness.onMain {
                    model.setFilmWindow(films, films.toSet())
                    model.setFilmPickerVisible(true)
                }
                Thread.sleep(80)
                assertTrue("Film thumbnails must not start while zoomed detail tiles are loading", renderedFilms.isEmpty())

                // 放开细节瓦片：加载完成后胶片小图自动恢复并完成
                detailRelease.countDown()
                awaitCondition { model.filmPreviews.value.size == 3 }
                assertEquals(films.toSet(), model.filmPreviews.value.keys)
            } finally {
                detailRelease.countDown()
                harness.onMain { model.clearForTest() }
            }
        }
    }

    @Test
    fun filmPreviewsEvictImmediatelyOnLookRenameAndDeleteAndCarryStrengthAndMasks() {
        EditorViewModelTestHarness().use { harness ->
            val (_, uri) = harness.createTempPhoto("custom-look.raw")
            val cubeFile = harness.syntheticCube("user-film.cube")
            val cubeUri = TestUri.of("/${cubeFile.absolutePath.trimStart('/')}", scheme = "file", authority = "")
            val capturedSettings = CopyOnWriteArrayList<EditSettings>()
            val gateway = FakeRenderGateway { work, _ -> harness.defaultRender(work) }.apply {
                lookThumbnailHandler = { _, settings, _, _, _ ->
                    capturedSettings += settings
                    TestBitmaps.stub()
                }
            }
            val model = harness.createViewModel(renderGateway = gateway, lookPreviewDebounceMs = 0L)
            try {
                harness.onMain { model.importPhoto(uri) }
                harness.awaitState(model) { it.photo?.uri == uri && it.canExport }

                // 导入自定义胶片外观
                harness.onMain { model.importLook(cubeUri) }
                harness.awaitState(model) { it.looks.any { look -> look.managed } && it.operation == Operation.NONE && it.canExport }
                val customLook = model.state.value.looks.first { it.managed }

                // 应用非 100% 强度与局部蒙版，校验小图设置与点选后一致
                val mask = LocalMaskLayer(
                    id = "sky",
                    name = "Sky",
                    components = listOf(LocalMaskComponent(id = "g1", kind = MaskComponentKind.LINEAR_GRADIENT)),
                    adjustments = LocalMaskAdjustments(exposureEv = -0.5f),
                )
                harness.onMain {
                    model.edit(
                        model.state.value.edits.copy(
                            strength = 0.6f,
                            localMasks = LocalMaskStackSettings(listOf(mask)),
                        ),
                    )
                }
                harness.awaitState(model) { it.edits.strength == 0.6f && it.edits.localMasks.layers.size == 1 && it.canExport }

                val films = listOf("neutral", "provia", customLook.id)
                harness.onMain {
                    model.setFilmWindow(films, films.toSet())
                    model.setFilmPickerVisible(true)
                }
                awaitCondition { model.filmPreviews.value.size == 3 }
                val customRender = capturedSettings.last { it.film == customLook.id }
                assertEquals(0.6f, customRender.strength, 0f)
                assertEquals(listOf(mask), customRender.localMasks.layers)

                // 重命名自定义外观：立即清掉旧缓存，随后以最新状态重算
                val oldBitmap = requireNotNull(model.filmPreviews.value[customLook.id])
                harness.onMain { model.renameLook(customLook.id, "Renamed Film") }
                harness.awaitState(model) { it.looks.any { l -> l.id == customLook.id && l.name == "Renamed Film" } && it.operation == Operation.NONE }
                awaitCondition {
                    val current = model.filmPreviews.value[customLook.id]
                    current != null && current !== oldBitmap
                }

                // 删除自定义外观：立即清掉且不再重算
                val countBeforeDelete = capturedSettings.count { it.film == customLook.id }
                harness.onMain { model.deleteLook(customLook.id) }
                harness.awaitState(model) { it.looks.none { l -> l.id == customLook.id } && it.operation == Operation.NONE }
                assertFalse("Deleted look preview must be evicted immediately", model.filmPreviews.value.containsKey(customLook.id))
                Thread.sleep(60)
                assertEquals(countBeforeDelete, capturedSettings.count { it.film == customLook.id })
                assertFalse(model.filmPreviews.value.containsKey(customLook.id))
            } finally {
                harness.onMain { model.clearForTest() }
            }
        }
    }

    @Test
    fun cardSpecDefinesSingleSourceFourByThreeDimensionsWithStableFallbackFit() {
        assertEquals(112.dp, LookPreviewCardSpec.MASTER_RECIPE_CARD_WIDTH)
        assertEquals(96.dp, LookPreviewCardSpec.FILM_CARD_WIDTH)
        assertEquals(132.dp, LookPreviewCardSpec.BUNDLED_FILM_CARD_WIDTH)
        assertEquals(96.dp, LookPreviewCardSpec.filmCardWidth(isBundledAdditional = false))
        assertEquals(132.dp, LookPreviewCardSpec.filmCardWidth(isBundledAdditional = true))
        assertEquals(4f / 3f, LookPreviewCardSpec.PREVIEW_ASPECT_RATIO, 0.0001f)

        val recipeHeight = LookPreviewCardSpec.previewHeightForWidth(LookPreviewCardSpec.MASTER_RECIPE_CARD_WIDTH)
        val filmHeight = LookPreviewCardSpec.previewHeightForWidth(LookPreviewCardSpec.FILM_CARD_WIDTH)
        val bundledHeight = LookPreviewCardSpec.previewHeightForWidth(LookPreviewCardSpec.BUNDLED_FILM_CARD_WIDTH)
        assertEquals(84.dp.value, recipeHeight.value, 0.01f)
        assertEquals(72.dp.value, filmHeight.value, 0.01f)
        assertEquals(99.dp.value, bundledHeight.value, 0.01f)

        // 占位图与图标均小于等于 4:3 框高，居中放在同一个框内保证出图前后零跳动
        assertTrue(LookPreviewCardSpec.FALLBACK_RECIPE_ARTWORK_SIZE <= recipeHeight)
        assertTrue(LookPreviewCardSpec.FALLBACK_FILM_ARTWORK_SIZE <= filmHeight)
        assertTrue(LookPreviewCardSpec.FALLBACK_ICON_SIZE <= filmHeight)
    }
}
