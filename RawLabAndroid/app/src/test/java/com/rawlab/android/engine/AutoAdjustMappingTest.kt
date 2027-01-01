package com.rawlab.android.engine

import android.net.TestUri
import com.rawlab.android.R
import com.rawlab.android.editor.AsShotWhiteBalance
import com.rawlab.android.editor.EditorState
import com.rawlab.android.editor.EditorStrings
import com.rawlab.android.editor.Operation
import com.rawlab.android.editor.TestBitmaps
import com.rawlab.android.editor.ui.AutoAdjustButtonPresentation
import com.rawlab.android.editor.ui.resolveAutoAdjustButtonPresentation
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
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.io.IOException

class AutoAdjustMappingTest {
    private val strings = EditorStrings(
        text = { id ->
            when (id) {
                R.string.auto_adjust_unsupported_hdr -> "HDR 模式暂不支持自动调整。"
                R.string.auto_adjust_unsupported_processing_version -> "自动调整仅支持处理版本 v3 及以上。"
                R.string.auto_adjust_unsupported_legacy_x3f -> "伪红外模式暂不支持自动调整。"
                R.string.auto_adjust_nearly_black_or_unsupported -> "画面几乎全黑或暂不支持自动调整。"
                R.string.memory_error -> "可用内存不足"
                R.string.force_gpu_unsupported -> "不支持强制 GPU"
                else -> "str:$id"
            }
        },
        format = { id, args ->
            if (id == R.string.auto_adjust_failed) "无法自动调整：${args.firstOrNull()?.toString().orEmpty()}"
            else "fmt:$id:${args.joinToString(",")}"
        },
    )

    @Test
    fun nativePayloadDecodesAllElevenFieldsAndFourWhiteBalanceModes() {
        val raw = floatArrayOf(0.625f, 5750.0f, 11.5f, 5200.0f, -3.5f, 0.125f, -0.375f, 0.25f, -0.125f, 0.0625f, 0.1875f)
        val temp = AutoAdjustEstimate.fromNative(raw, AutoAdjustEstimate.WB_TEMPERATURE)
        assertEquals(0.625, temp.exposure, 1e-6)
        assertEquals(AutoAdjustWhiteBalance.Temperature(5750.0, 11.5), temp.whiteBalance)
        assertEquals(0.125, temp.contrast, 1e-6)
        assertEquals(-0.375, temp.highlights, 1e-6)
        assertEquals(0.25, temp.shadows, 1e-6)
        assertEquals(-0.125, temp.blackPoint, 1e-6)
        assertEquals(0.0625, temp.whitePoint, 1e-6)
        assertEquals(0.1875, temp.vibrance, 1e-6)

        val asShot = AutoAdjustEstimate.fromNative(raw, AutoAdjustEstimate.WB_AS_SHOT)
        assertEquals(AutoAdjustWhiteBalance.AsShot(5200.0, -3.5), asShot.whiteBalance)

        val relative = AutoAdjustEstimate.fromNative(raw, AutoAdjustEstimate.WB_RELATIVE)
        assertEquals(AutoAdjustWhiteBalance.Relative(5750.0, 11.5), relative.whiteBalance)

        val unavailable = AutoAdjustEstimate.fromNative(raw, AutoAdjustEstimate.WB_UNAVAILABLE)
        assertEquals(AutoAdjustWhiteBalance.Unavailable, unavailable.whiteBalance)

        assertThrows(IllegalArgumentException::class.java) {
            AutoAdjustEstimate.fromNative(FloatArray(10), AutoAdjustEstimate.WB_UNAVAILABLE)
        }
        assertThrows(IllegalArgumentException::class.java) {
            val nan = raw.copyOf().also { it[0] = Float.NaN }
            AutoAdjustEstimate.fromNative(nan, AutoAdjustEstimate.WB_UNAVAILABLE)
        }
    }

    @Test
    fun applyingAutoAdjustMatchesMacSignRoundingAndLeavesNonBasicControlsUntouched() {
        val base = EditSettings(
            film = "classic-chrome",
            strength = 0.72f,
            customWb = true,
            temperature = 7200f,
            tint = -18f,
            saturation = 1.22f,
            toneCurve = 0.35f,
            curve = ToneCurveSettings(
                mode = ToneCurveMode.CUSTOM,
                points = listOf(ToneCurvePoint(0.0, 0.0), ToneCurvePoint(0.5, 0.62), ToneCurvePoint(1.0, 1.0)),
            ),
            denoise = DenoiseSettings(enabled = true, luma = 12f, chroma = 45f, coarse = 55f),
            geometry = GeometrySettings(cropWidth = 0.8f, straightenDegrees = 2.5f),
            localMasks = LocalMaskStackSettings(
                layers = listOf(
                    LocalMaskLayer(
                        id = "l1",
                        name = "M1",
                        components = listOf(LocalMaskComponent(id = "g1", kind = MaskComponentKind.LINEAR_GRADIENT, linear = LinearGradientMask())),
                    ),
                ),
            ),
        ).applySharpenV2Edit(amount = 0.6f, radius = 1.3f, detail = 35f, masking = 20f, luminanceV2 = true)

        val estimate = AutoAdjustEstimate(
            exposure = 0.755,
            whiteBalance = AutoAdjustWhiteBalance.Unavailable,
            contrast = 0.125,
            highlights = -0.355,
            shadows = 0.255,
            blackPoint = -0.105,
            whitePoint = 0.085,
            vibrance = 0.185,
        )
        val applied = applyingAutoAdjust(estimate, base, isRaw = true)

        // 8 个基础滑杆按 Mac 端远离零四舍五入、方向、单位和范围换算。
        assertEquals(0.76f, applied.exposure, 1e-6f)
        assertEquals(1.13f, applied.contrast, 1e-6f)
        assertEquals(0.36f, applied.highlights, 1e-6f) // 核心 -0.355（界面压暗）-> 模型取反存储 +0.36
        assertEquals(0.26f, applied.shadows, 1e-6f)
        assertEquals(-11f, applied.blackPoint, 1e-6f)
        assertEquals(9f, applied.whitePoint, 1e-6f)
        assertEquals(19f, applied.vibrance, 1e-6f)
        // WB_UNAVAILABLE 保持原有白平衡不动。
        assertTrue(applied.customWb)
        assertEquals(7200f, applied.temperature, 1e-6f)
        assertEquals(-18f, applied.tint, 1e-6f)

        // 其余项目保持完全不变。
        assertEquals(base.film, applied.film)
        assertEquals(base.strength, applied.strength, 1e-6f)
        assertEquals(base.recipeID, applied.recipeID)
        assertEquals(base.saturation, applied.saturation, 1e-6f)
        assertEquals(base.toneCurve, applied.toneCurve, 1e-6f)
        assertEquals(base.curve, applied.curve)
        assertEquals(base.denoise, applied.denoise)
        assertEquals(base.sharpening, applied.sharpening, 1e-6f)
        assertEquals(base.sharpenV2, applied.sharpenV2)
        assertEquals(base.geometry, applied.geometry)
        assertEquals(base.localMasks, applied.localMasks)
    }

    @Test
    fun whiteBalanceModesMatchCoreAndMacContractForRawAndRaster() {
        val rawBase = EditSettings(customWb = true, temperature = 3800f, tint = -30f)
        // RAW WB_AS_SHOT 优先使用相机原片拍摄时白平衡。
        val asShotApplied = applyingAutoAdjust(
            AutoAdjustEstimate(0.0, AutoAdjustWhiteBalance.AsShot(5300.4, 4.4), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
            rawBase,
            isRaw = true,
            asShotWhiteBalance = AsShotWhiteBalance(5210f, 3f),
        )
        assertFalse(asShotApplied.customWb)
        assertEquals(5210f, asShotApplied.temperature, 1e-6f)
        assertEquals(3f, asShotApplied.tint, 1e-6f)

        // RAW WB_AS_SHOT 无预览原片白平衡时回退到核心返回的拍摄时白平衡。
        val asShotFallback = applyingAutoAdjust(
            AutoAdjustEstimate(0.0, AutoAdjustWhiteBalance.AsShot(5300.6, -4.5), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0),
            rawBase,
            isRaw = true,
            asShotWhiteBalance = null,
        )
        assertFalse(asShotFallback.customWb)
        assertEquals(5301f, asShotFallback.temperature, 1e-6f)
        assertEquals(-5f, asShotFallback.tint, 1e-6f)

        // RAW WB_TEMPERATURE 切到自定义白平衡并写入色温与色调。
        val tempApplied = applyingAutoAdjust(
            AutoAdjustEstimate(0.45, AutoAdjustWhiteBalance.Temperature(5849.5, 11.5), 0.06, -0.22, 0.14, -0.04, 0.09, 0.16),
            EditSettings(),
            isRaw = true,
        )
        assertTrue(tempApplied.customWb)
        assertEquals(5850f, tempApplied.temperature, 1e-6f)
        assertEquals(12f, tempApplied.tint, 1e-6f)

        // 栅格 WB_RELATIVE：v5 钳制色调到 -100..100，v4 保留 -150..150。
        val extremeRelative = AutoAdjustEstimate(
            0.0, AutoAdjustWhiteBalance.Relative(7000.4, 135.4), 0.0, 0.0, 0.0, 0.0, 0.0, 0.0,
        )
        val v5Raster = applyingAutoAdjust(extremeRelative, EditSettings(processing = ProcessingIdentity.V5), isRaw = false)
        assertFalse(v5Raster.customWb)
        assertEquals(7000f, v5Raster.temperature, 1e-6f)
        assertEquals(100f, v5Raster.tint, 1e-6f)

        val v4Raster = applyingAutoAdjust(extremeRelative, EditSettings(processing = ProcessingIdentity.V4), isRaw = false)
        assertFalse(v4Raster.customWb)
        assertEquals(7000f, v4Raster.temperature, 1e-6f)
        assertEquals(135f, v4Raster.tint, 1e-6f)
    }

    @Test
    fun unsupportedReasonsAndButtonPresentationCoverAllGates() {
        val rawPhoto = ImportedPhoto(TestUri.of("/sample.dng"), "sample.dng", File("/tmp/sample.dng"), inputKind = PhotoInputKind.RAW)
        val x3fPhoto = ImportedPhoto(TestUri.of("/sample.x3f"), "sample.x3f", File("/tmp/sample.x3f"), inputKind = PhotoInputKind.RAW)
        val pair = TestBitmaps.pair(160, 120)

        assertNull(autoAdjustDisabledReason(rawPhoto, EditSettings(processing = ProcessingIdentity.V5)))
        assertNull(autoAdjustDisabledReason(rawPhoto, EditSettings(processing = ProcessingIdentity.V4)))
        assertNull(autoAdjustDisabledReason(rawPhoto, EditSettings(processing = ProcessingIdentity.V3)))
        assertEquals(
            AutoAdjustDisabledReason.PROCESSING_VERSION,
            autoAdjustDisabledReason(rawPhoto, EditSettings(processing = ProcessingIdentity.C5)),
        )
        assertEquals(
            AutoAdjustDisabledReason.PROCESSING_VERSION,
            autoAdjustDisabledReason(rawPhoto, EditSettings(processing = ProcessingIdentity.LEGACY)),
        )
        assertEquals(
            AutoAdjustDisabledReason.HDR,
            autoAdjustDisabledReason(rawPhoto, EditSettings(hdr = HDRSettings(mode = HDRMode.HDR))),
        )
        assertNull(autoAdjustDisabledReason(x3fPhoto, EditSettings(x3fMode = X3fMode.NORMAL)))
        assertEquals(
            AutoAdjustDisabledReason.LEGACY_X3F,
            autoAdjustDisabledReason(x3fPhoto, EditSettings(x3fMode = X3fMode.LEGACY)),
        )

        val ready = EditorState(photo = rawPhoto, preview = pair, exact = true)
        assertEquals(AutoAdjustButtonPresentation.Enabled, resolveAutoAdjustButtonPresentation(ready))
        assertEquals(AutoAdjustButtonPresentation.Running, resolveAutoAdjustButtonPresentation(ready.copy(autoAdjusting = true)))
        assertEquals(
            AutoAdjustButtonPresentation.Unsupported(AutoAdjustDisabledReason.HDR),
            resolveAutoAdjustButtonPresentation(ready.copy(edits = EditSettings(hdr = HDRSettings(mode = HDRMode.HDR)))),
        )
        assertEquals(
            AutoAdjustButtonPresentation.Disabled,
            resolveAutoAdjustButtonPresentation(ready.copy(operation = Operation.EXPORT)),
        )
    }

    @Test
    fun failureFormattingUsesSharedWordingAndCoreX3fDetail() {
        assertEquals(
            "画面几乎全黑或暂不支持自动调整。",
            formatAutoAdjustFailure(strings, NativeProcessingException(NativeProcessingException.UNSUPPORTED, "Unsupported")),
        )
        assertEquals(
            "无法自动调整：X3F matrix missing",
            formatAutoAdjustFailure(strings, IOException("X3F matrix missing")),
        )
        assertEquals(
            "HDR 模式暂不支持自动调整。",
            formatAutoAdjustFailure(strings, AutoAdjustUnsupportedException(AutoAdjustDisabledReason.HDR)),
        )
    }
}
