package com.rawlab.android.editor.render

import android.net.TestUri
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentStatus
import com.rawlab.android.editor.EditSaveState
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.EditorViewModelTestHarness
import com.rawlab.android.editor.Operation
import com.rawlab.android.editor.TestBitmaps
import com.rawlab.android.engine.AutoAdjustDisabledReason
import com.rawlab.android.engine.AutoAdjustEstimate
import com.rawlab.android.engine.AutoAdjustWhiteBalance
import com.rawlab.android.engine.NativeProcessingException
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.DenoiseSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRMode
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.LinearGradientMask
import com.rawlab.android.settings.LocalMaskComponent
import com.rawlab.android.settings.LocalMaskLayer
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.MaskComponentKind
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.ToneCurveMode
import com.rawlab.android.settings.ToneCurvePoint
import com.rawlab.android.settings.ToneCurveSettings
import com.rawlab.android.settings.X3fMode
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import java.io.File
import java.io.IOException
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

class EditorAutoAdjustTest {
    private lateinit var harness: EditorViewModelTestHarness

    @Before
    fun setUp() {
        harness = EditorViewModelTestHarness()
    }

    @After
    fun tearDown() {
        harness.close()
    }

    private fun bayerEstimate() = AutoAdjustEstimate(
        exposure = 0.65,
        whiteBalance = AutoAdjustWhiteBalance.Temperature(5750.0, 10.0),
        contrast = 0.12,
        highlights = -0.35,
        shadows = 0.24,
        blackPoint = -0.08,
        whitePoint = 0.10,
        vibrance = 0.18,
    )

    private fun rasterEstimate() = AutoAdjustEstimate(
        exposure = 0.85,
        whiteBalance = AutoAdjustWhiteBalance.Relative(7100.0, 16.0),
        contrast = 0.08,
        highlights = -0.20,
        shadows = 0.18,
        blackPoint = -0.05,
        whitePoint = 0.06,
        vibrance = 0.14,
    )

    @Test
    fun singleUndoRestoresOriginalPressingTwiceIsIdempotentAndNonBasicControlsStayIntact() {
        val (_, rawUri) = harness.createTempPhoto("scene.dng")
        val calls = AtomicInteger()
        val estimate = bayerEstimate()
        val model = harness.createViewModel(
            renderHandler = { work, _ ->
                if (work is Work.AutoAdjust) {
                    calls.incrementAndGet()
                    WorkResult.AutoAdjust(work, estimate)
                } else {
                    harness.defaultRender(work)
                }
            },
        )
        harness.onMain { model.importPhoto(rawUri) }
        harness.awaitState(model) { it.canAutoAdjust }

        // 先写入配方/外观、曲线、蒙版、裁切、降噪、锐化、饱和度，以及会被覆盖的 8 个基础滑杆。
        val customBefore = model.state.value.edits.copy(
            film = "velvia",
            strength = 0.65f,
            exposure = -1.25f,
            contrast = 1.35f,
            highlights = -0.40f,
            shadows = -0.20f,
            blackPoint = 25f,
            whitePoint = -20f,
            vibrance = -30f,
            customWb = true,
            temperature = 4100f,
            tint = -40f,
            saturation = 1.25f,
            toneCurve = 0.30f,
            curve = ToneCurveSettings(
                mode = ToneCurveMode.CUSTOM,
                points = listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(0.5, 0.62), ToneCurvePoint(1.0, 1.0)),
            ),
            denoise = DenoiseSettings(enabled = true, luma = 18f, chroma = 42f, coarse = 55f),
            geometry = GeometrySettings(cropWidth = 0.85f, straightenDegrees = -1.5f),
            localMasks = LocalMaskStackSettings(
                layers = listOf(
                    LocalMaskLayer(
                        id = "l2",
                        name = "Keep",
                        components = listOf(LocalMaskComponent(id = "g2", kind = MaskComponentKind.LINEAR_GRADIENT, linear = LinearGradientMask())),
                    ),
                ),
            ),
        ).applySharpenV2Edit(amount = 0.5f, radius = 1.3f, detail = 35f, masking = 20f, luminanceV2 = true)

        harness.onMain { model.edit(customBefore) }
        harness.awaitState(model) { it.canAutoAdjust && it.saveState == EditSaveState.SAVED }
        val txBefore = model.adjustmentTransactions.size

        // 第一次自动调整：只写 8 个基础滑杆，记录 1 步撤销。
        harness.onMain { model.autoAdjust() }
        harness.awaitState(model) { !it.autoAdjusting && it.canAutoAdjust && it.saveState == EditSaveState.SAVED }
        val afterFirst = model.state.value.edits
        assertEquals(0.65f, afterFirst.exposure, 1e-6f)
        assertEquals(1.12f, afterFirst.contrast, 1e-6f)
        assertEquals(0.35f, afterFirst.highlights, 1e-6f)
        assertEquals(0.24f, afterFirst.shadows, 1e-6f)
        assertEquals(-8f, afterFirst.blackPoint, 1e-6f)
        assertEquals(10f, afterFirst.whitePoint, 1e-6f)
        assertEquals(18f, afterFirst.vibrance, 1e-6f)
        assertTrue(afterFirst.customWb)
        assertEquals(5750f, afterFirst.temperature, 1e-6f)
        assertEquals(10f, afterFirst.tint, 1e-6f)

        // 其余项目保持不动。
        assertEquals(customBefore.film, afterFirst.film)
        assertEquals(customBefore.strength, afterFirst.strength, 1e-6f)
        assertEquals(customBefore.saturation, afterFirst.saturation, 1e-6f)
        assertEquals(customBefore.toneCurve, afterFirst.toneCurve, 1e-6f)
        assertEquals(customBefore.curve, afterFirst.curve)
        assertEquals(customBefore.denoise, afterFirst.denoise)
        assertEquals(customBefore.sharpening, afterFirst.sharpening, 1e-6f)
        assertEquals(customBefore.sharpenV2, afterFirst.sharpenV2)
        assertEquals(customBefore.geometry, afterFirst.geometry)
        assertEquals(customBefore.localMasks, afterFirst.localMasks)
        assertEquals(txBefore + 1, model.adjustmentTransactions.size)

        // 连按第二次：结果相同，不多产生撤销步骤。
        harness.onMain { model.autoAdjust() }
        harness.awaitState(model) { !it.autoAdjusting && it.canAutoAdjust }
        assertEquals(2, calls.get())
        assertEquals(afterFirst, model.state.value.edits)
        assertEquals(txBefore + 1, model.adjustmentTransactions.size)

        // 一步撤销回到按之前的状态，重做回到自动调整结果。
        val undoDone = CountDownLatch(1)
        harness.onMain {
            model.undoAdjustment { outcomes ->
                assertEquals(AdjustmentStatus.APPLIED, outcomes.single().status)
                undoDone.countDown()
            }
        }
        assertTrue(undoDone.await(5, TimeUnit.SECONDS))
        harness.awaitState(model) { it.canAutoAdjust }
        assertEquals(customBefore, model.state.value.edits)

        val redoDone = CountDownLatch(1)
        harness.onMain {
            model.redoAdjustment { outcomes ->
                assertEquals(AdjustmentStatus.APPLIED, outcomes.single().status)
                redoDone.countDown()
            }
        }
        assertTrue(redoDone.await(5, TimeUnit.SECONDS))
        harness.awaitState(model) { it.canAutoAdjust }
        assertEquals(afterFirst, model.state.value.edits)
    }

    @Test
    fun uncommittedInteractiveEditIsSavedAsSeparateStepBeforeAutoAdjust() {
        val (_, rawUri) = harness.createTempPhoto("unsaved.dng")
        val model = harness.createViewModel(
            renderHandler = { work, _ ->
                if (work is Work.AutoAdjust) WorkResult.AutoAdjust(work, bayerEstimate())
                else harness.defaultRender(work)
            },
        )
        harness.onMain { model.importPhoto(rawUri) }
        harness.awaitState(model) { it.canAutoAdjust }

        // 先做一次未落盘的交互修改（例如未提交的滑杆拖动），再触发自动调整。
        harness.onMain { model.edit(model.state.value.edits.copy(saturation = 1.3f), interactive = true) }
        harness.awaitState(model) { !it.rendering }
        // 交互结束但未显式保存，此时应先保存 saturation=1.3 为第 1 步，再应用自动调整为第 2 步。
        harness.onMain {
            model.session.mutable.value = model.session.mutable.value.copy(exact = true)
            model.autoAdjust()
        }
        harness.awaitState(model) { !it.autoAdjusting && it.canAutoAdjust && model.adjustmentTransactions.size == 2 }
        assertEquals(0.65f, model.state.value.edits.exposure, 1e-6f)
        assertEquals(1.3f, model.state.value.edits.saturation, 1e-6f)

        // 撤销 1 步回到自动调整之前（保留 saturation=1.3，exposure 回到 0）。
        val undo1 = CountDownLatch(1)
        harness.onMain { model.undoAdjustment { undo1.countDown() } }
        assertTrue(undo1.await(5, TimeUnit.SECONDS))
        harness.awaitState(model) { it.canAutoAdjust }
        assertEquals(0f, model.state.value.edits.exposure, 1e-6f)
        assertEquals(1.3f, model.state.value.edits.saturation, 1e-6f)
    }

    @Test
    fun inFlightAutoAdjustCancelsAndDiscardsOnPhotoSwitchSliderEditExportAndBackground() {
        val (_, photoAUri) = harness.createTempPhoto("photo-a.dng")
        val (_, photoBUri) = harness.createTempPhoto("photo-b.dng")
        val entered = AtomicReference(CountDownLatch(1))
        val release = AtomicReference(CountDownLatch(1))
        val sawCancel = AtomicBoolean(false)

        val model = harness.createViewModel(
            renderHandler = { work, cancellation ->
                if (work is Work.AutoAdjust) {
                    entered.get().countDown()
                    release.get().await(5, TimeUnit.SECONDS)
                    sawCancel.set(cancellation.isCancelled)
                    WorkResult.AutoAdjust(work, bayerEstimate())
                } else {
                    harness.defaultRender(work)
                }
            },
        )
        harness.onMain { model.importPhoto(photoAUri) }
        harness.awaitState(model) { it.canAutoAdjust }

        // 1. 算到一半换照片：触发原生取消并丢弃旧结果，不报错。
        harness.onMain {
            model.autoAdjust()
            assertTrue(model.state.value.autoAdjusting)
            assertFalse(model.state.value.canAutoAdjust)
            assertFalse(model.state.value.canExport)
        }
        assertTrue(entered.get().await(5, TimeUnit.SECONDS))
        harness.onMain { model.importPhoto(photoBUri) }
        release.get().countDown()
        harness.awaitState(model) { it.photo?.name == "photo-b.dng" && it.canAutoAdjust }
        assertTrue("switching photo must cancel in-flight autoAdjust", sawCancel.get())
        assertEquals(0f, model.state.value.edits.exposure, 1e-6f)
        assertNull(model.state.value.error)

        // 2. 算到一半用户改滑杆：触发取消并丢弃旧结果，保留用户的滑杆值。
        entered.set(CountDownLatch(1))
        release.set(CountDownLatch(1))
        sawCancel.set(false)
        harness.onMain { model.autoAdjust() }
        assertTrue(entered.get().await(5, TimeUnit.SECONDS))
        harness.onMain { model.edit(model.state.value.edits.copy(exposure = -0.75f)) }
        release.get().countDown()
        harness.awaitState(model) { it.canAutoAdjust && it.saveState == EditSaveState.SAVED }
        assertTrue("manual slider edit must cancel in-flight autoAdjust", sawCancel.get())
        assertEquals(-0.75f, model.state.value.edits.exposure, 1e-6f)
        assertNull(model.state.value.error)

        // 3. 算到一半切到后台：触发取消并丢弃结果，不写数值不报错。
        entered.set(CountDownLatch(1))
        release.set(CountDownLatch(1))
        sawCancel.set(false)
        harness.onMain { model.autoAdjust() }
        assertTrue(entered.get().await(5, TimeUnit.SECONDS))
        harness.onMain { model.onBackground() }
        release.get().countDown()
        harness.awaitState(model) { !it.autoAdjusting && !it.committingAdjustments }
        assertTrue("backgrounding must cancel in-flight autoAdjust", sawCancel.get())
        assertEquals(-0.75f, model.state.value.edits.exposure, 1e-6f)
        assertNull(model.state.value.error)

        // 4. 恢复前台后，若算到一半进入导出态，返回结果必须作废。
        harness.onMain { model.setEditorActive(true) }
        entered.set(CountDownLatch(1))
        release.set(CountDownLatch(1))
        harness.onMain { model.autoAdjust() }
        assertTrue(entered.get().await(5, TimeUnit.SECONDS))
        harness.onMain {
            model.session.mutable.value = model.session.mutable.value.copy(operation = Operation.EXPORT)
        }
        release.get().countDown()
        harness.awaitState(model) { !it.autoAdjusting }
        assertEquals(-0.75f, model.state.value.edits.exposure, 1e-6f)
        assertNull(model.state.value.error)
    }

    @Test
    fun unsupportedModesDisableAutoAdjustAndNormalX3fPreservesWhiteBalance() {
        val (_, x3fUri) = harness.createTempPhoto("sigma.x3f")
        // 预先落盘初始正常 X3F 记录，避免主机 JVM 测试里无原生 LibRaw 探测 X3F 默认模式。
        com.rawlab.android.settings.EditStore(File(harness.app.filesDirectory, "edits")).save(
            com.rawlab.android.settings.PhotoIdentity(x3fUri.toString()),
            EditSettings(x3fMode = X3fMode.NORMAL),
        )
        val calls = AtomicInteger()
        val model = harness.createViewModel(
            renderHandler = { work, _ ->
                if (work is Work.AutoAdjust) {
                    calls.incrementAndGet()
                    WorkResult.AutoAdjust(
                        work,
                        AutoAdjustEstimate(0.5, AutoAdjustWhiteBalance.Unavailable, 0.05, -0.1, 0.1, 0.0, 0.0, 0.1),
                    )
                } else {
                    harness.defaultRender(work)
                }
            },
        )
        harness.onMain { model.importPhoto(x3fUri) }
        harness.awaitState(model) { it.canAutoAdjust }

        // 正常 X3F 允许估算，白平衡为 UNAVAILABLE 时保留原值不动。
        harness.onMain { model.edit(model.state.value.edits.copy(customWb = true, temperature = 6100f, tint = -12f)) }
        harness.awaitState(model) { it.canAutoAdjust }
        harness.onMain { model.autoAdjust() }
        harness.awaitState(model) { !it.autoAdjusting && it.canAutoAdjust }
        assertEquals(1, calls.get())
        assertEquals(0.5f, model.state.value.edits.exposure, 1e-6f)
        assertTrue(model.state.value.edits.customWb)
        assertEquals(6100f, model.state.value.edits.temperature, 1e-6f)
        assertEquals(-12f, model.state.value.edits.tint, 1e-6f)

        // 旧版（伪红外）X3F：禁用且不可触发。
        harness.onMain { model.edit(model.state.value.edits.copy(x3fMode = X3fMode.LEGACY)) }
        harness.awaitState(model) { it.controlsEnabled && it.exact && !it.rendering }
        assertEquals(AutoAdjustDisabledReason.LEGACY_X3F, model.state.value.autoAdjustDisabledReason)
        assertFalse(model.state.value.canAutoAdjust)
        harness.onMain { model.autoAdjust() }
        assertEquals(1, calls.get())

        // 处理版本 v1 和 v2：禁用且不可触发。
        for (ver in listOf(ProcessingIdentity.LEGACY, ProcessingIdentity.C5)) {
            harness.onMain { model.edit(model.state.value.edits.copy(x3fMode = X3fMode.NORMAL, processing = ver)) }
            harness.awaitState(model) { it.controlsEnabled && it.exact && !it.rendering && it.edits.processing == ver }
            assertEquals(AutoAdjustDisabledReason.PROCESSING_VERSION, model.state.value.autoAdjustDisabledReason)
            assertFalse(model.state.value.canAutoAdjust)
            harness.onMain { model.autoAdjust() }
            assertEquals(1, calls.get())
        }

        // HDR 编辑模式：禁用且不可触发。
        harness.onMain { model.edit(model.state.value.edits.copy(processing = ProcessingIdentity.V5, hdr = HDRSettings(mode = HDRMode.HDR))) }
        harness.awaitState(model) { it.controlsEnabled && it.exact && !it.rendering && it.edits.isHDREditing }
        assertEquals(AutoAdjustDisabledReason.HDR, model.state.value.autoAdjustDisabledReason)
        assertFalse(model.state.value.canAutoAdjust)
        harness.onMain { model.autoAdjust() }
        assertEquals(1, calls.get())
    }

    @Test
    fun rasterAutoAdjustIgnoresPreviewLongEdgeAndUsesFullSizeReadPath() {
        val (_, jpegUri) = harness.createTempPhoto("textured.jpg")
        val seenEdges = CopyOnWriteArrayList<Int>()
        val estimate = rasterEstimate()
        val results = mutableListOf<EditSettings>()

        for (previewEdge in listOf(380, 720)) {
            val model = harness.createViewModel(
                renderHandler = { work, _ ->
                    when (work) {
                        is Work.Import -> {
                            val base = harness.defaultRender(work) as WorkResult.Preview
                            val photo = base.request.photo.copy(inputKind = PhotoInputKind.RASTER)
                            WorkResult.Preview(
                                base.request.copy(photo = photo, edge = previewEdge),
                                TestBitmaps.pair(previewEdge, (previewEdge * 3) / 4, temperature = Float.NaN, tint = Float.NaN),
                            )
                        }
                        is Work.Preview -> {
                            seenEdges += work.edge
                            WorkResult.Preview(
                                work,
                                TestBitmaps.pair(work.edge, (work.edge * 3) / 4, temperature = Float.NaN, tint = Float.NaN),
                            )
                        }
                        is Work.AutoAdjust -> {
                            assertEquals(PhotoInputKind.RASTER, work.photo.inputKind)
                            WorkResult.AutoAdjust(work, estimate)
                        }
                        else -> harness.defaultRender(work)
                    }
                },
            )
            harness.onMain {
                model.updatePreviewSize(previewEdge)
                model.importPhoto(jpegUri)
            }
            harness.awaitState(model) { it.canAutoAdjust }
            harness.onMain { model.autoAdjust() }
            harness.awaitState(model) { !it.autoAdjusting && it.canAutoAdjust }
            results += model.state.value.edits
        }

        assertEquals(2, results.size)
        assertEquals("raster autoAdjust must yield identical settings regardless of preview long edge", results[0], results[1])
        assertEquals(0.85f, results[0].exposure, 1e-6f)
        assertEquals(7100f, results[0].temperature, 1e-6f)
        assertEquals(16f, results[0].tint, 1e-6f)
    }

    @Test
    fun autoAdjustFailureSurfacesErrorAndPreservesExactPreview() {
        val (_, rawUri) = harness.createTempPhoto("black.dng")
        val failError = AtomicReference<Throwable>(NativeProcessingException(NativeProcessingException.UNSUPPORTED, "Unsupported"))
        val model = harness.createViewModel(
            renderHandler = { work, _ ->
                if (work is Work.AutoAdjust) throw failError.get()
                else harness.defaultRender(work)
            },
        )
        harness.onMain { model.importPhoto(rawUri) }
        harness.awaitState(model) { it.canAutoAdjust }

        harness.onMain { model.autoAdjust() }
        harness.awaitState(model) { !it.autoAdjusting && it.error != null }
        assertTrue(model.state.value.exact)
        assertFalse(model.state.value.previewOutdated)
        assertEquals("str:${R.string.auto_adjust_nearly_black_or_unsupported}", model.state.value.error)

        failError.set(IOException("X3F unsupported variant"))
        harness.onMain { model.autoAdjust() }
        harness.awaitState(model) { !it.autoAdjusting && it.error?.contains("X3F unsupported variant") == true }
        assertEquals("fmt:${R.string.auto_adjust_failed}:X3F unsupported variant", model.state.value.error)
    }
}
