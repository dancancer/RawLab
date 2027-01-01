package com.rawlab.android.ui

import android.graphics.Bitmap
import android.graphics.Color
import androidx.activity.ComponentActivity
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsEnabled
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.longClick
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithTag
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.performTouchInput
import androidx.compose.ui.unit.Density
import androidx.compose.ui.unit.dp
import com.rawlab.android.RawLabTheme
import com.rawlab.android.editor.AdjustmentDraft
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.SubjectMaskUiState
import com.rawlab.android.editor.controls.LocalMasksControls
import com.rawlab.android.editor.controls.MaskLayerActions
import com.rawlab.android.editor.controls.SubjectMaskActions
import com.rawlab.android.editor.objectmask.ObjectSelectActions
import com.rawlab.android.editor.objectmask.ObjectSelectUiState
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.settings.*
import com.rawlab.android.testing.ForegroundTestRule
import com.rawlab.android.testing.LanguageTestRule
import com.rawlab.android.testing.setChineseContent
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.RuleChain
import java.io.ByteArrayOutputStream
import java.io.File
import java.util.zip.DeflaterOutputStream

/** 蒙版三项功能的界面、德文最窄特大字号、无障碍菜单/提示条，以及原生渲染像素与导出逐字节一致性验证。 */
class MaskLayerActionsUiTest {
    private val compose = createAndroidComposeRule<ComponentActivity>()
    @get:Rule val rule = RuleChain.outerRule(LanguageTestRule("de")).around(ForegroundTestRule()).around(compose)

    private fun sampleRaster(): RasterMask {
        val bytes = ByteArray(64) { idx -> if (idx % 8 in 2..5 && idx / 8 in 2..5) -1 else 0 }
        val out = ByteArrayOutputStream()
        DeflaterOutputStream(out).use { it.write(bytes) }
        val b64 = android.util.Base64.encodeToString(out.toByteArray(), android.util.Base64.NO_WRAP)
        return RasterMask(8, 8, b64, "test/subject/1;lens=off")
    }

    private fun assertPixelsEqual(label: String, a: Bitmap, b: Bitmap) {
        assertEquals("$label width", a.width, b.width)
        assertEquals("$label height", a.height, b.height)
        val pa = IntArray(a.width * a.height)
        val pb = IntArray(b.width * b.height)
        a.getPixels(pa, 0, a.width, 0, 0, a.width, a.height)
        b.getPixels(pb, 0, b.width, 0, 0, b.width, b.height)
        assertArrayEquals(label, pa, pb)
    }

    private fun pixelDiffCount(a: Bitmap, b: Bitmap): Int {
        val pa = IntArray(a.width * a.height)
        val pb = IntArray(b.width * b.height)
        a.getPixels(pa, 0, a.width, 0, 0, a.width, a.height)
        b.getPixels(pb, 0, b.width, 0, 0, b.width, b.height)
        return pa.indices.count { pa[it] != pb[it] }
    }

    @Test fun narrowGermanLargeFontMenusTalkBackAndSixteenLayerCapWork() {
        val subjectLayer = LocalMaskLayer(
            id = "sub",
            name = "Motiv",
            components = listOf(LocalMaskComponent(id = "c1", kind = MaskComponentKind.RASTER, raster = sampleRaster())),
            adjustments = LocalMaskAdjustments(exposureEv = 1.0f),
        )
        val bgLayer = LocalMaskLayer(
            id = "bg",
            name = "Hintergrund",
            inverted = true,
            components = listOf(LocalMaskComponent(id = "c2", kind = MaskComponentKind.RASTER, raster = sampleRaster())),
            adjustments = LocalMaskAdjustments(exposureEv = -1.0f),
        )
        var draft by mutableStateOf(
            AdjustmentDraft.begin(
                AdjustmentGroup.LOCAL_MASKS,
                EditSettings(localMasks = LocalMaskStackSettings(listOf(subjectLayer, bgLayer))),
            ),
        )
        var isolatedId by mutableStateOf<String?>(null)
        val calls = mutableListOf<String>()

        compose.setChineseContent {
            val density = LocalDensity.current
            CompositionLocalProvider(LocalDensity provides Density(density.density, fontScale = 2f)) {
                RawLabTheme {
                    Box(Modifier.size(320.dp, 640.dp).verticalScroll(rememberScrollState())) {
                        LocalMasksControls(
                            draft = draft,
                            enabled = true,
                            colorEyedropperEnabled = false,
                            onToggleColorEyedropper = {},
                            subjectMask = SubjectMaskActions(
                                state = SubjectMaskUiState(available = true),
                                select = { calls += "selectSubject" },
                                objectSelect = ObjectSelectActions(ObjectSelectUiState(available = true)),
                                selectBackground = { calls += "selectBackground" },
                                layerActions = MaskLayerActions(
                                    isolatedLayerId = isolatedId,
                                    duplicate = { id, inv -> calls += "dup:$id:$inv" },
                                    toggleIsolate = { id -> isolatedId = if (isolatedId == id) null else id; calls += "iso:$id" },
                                    clearIsolate = { isolatedId = null; calls += "clearIso" },
                                ),
                            ),
                        ) { next, _ -> draft = next }
                    }
                }
            }
        }

        // 三个识别按钮与精细程度选择在 320dp 德文 2x 字号下全部可见且可点。
        for (tag in listOf("subject.select", "subject.selectBackground", "object.select", "subject.level")) {
            compose.onNodeWithTag(tag).performScrollTo().assertIsDisplayed().assertIsEnabled()
        }
        compose.onNodeWithTag("subject.selectBackground").performScrollTo().performClick()

        // “⋯” 菜单带有 TalkBack 名称“Weitere Ebenenaktionen”，展开含 3 项操作。
        compose.onNodeWithContentDescription("Weitere Ebenenaktionen").performScrollTo().assertIsDisplayed().performClick()
        compose.onNodeWithTag("mask.action.duplicate").assertIsDisplayed().assertIsEnabled()
        compose.onNodeWithTag("mask.action.duplicateInvert").assertIsDisplayed().assertIsEnabled()
        compose.onNodeWithTag("mask.action.isolate").assertIsDisplayed().assertIsEnabled().performClick()

        // 只看一层提示条与“显示全部”按钮可见，可点击退出。
        compose.onNodeWithTag("mask.isolate.banner").performScrollTo().assertIsDisplayed()
        compose.onNodeWithText("Nur „Motiv“ wird angezeigt").assertIsDisplayed()
        compose.onNodeWithTag("mask.isolate.showAll").performScrollTo().assertIsDisplayed().performClick()
        compose.onNodeWithTag("mask.isolate.banner").assertDoesNotExist()

        // 长按第二层筹码弹出同一个菜单并直接切换只看第二层。
        compose.onNodeWithTag("mask.layerChip.1").performScrollTo().performTouchInput { longClick() }
        compose.onNodeWithTag("mask.chipAction.1.isolate").assertIsDisplayed().performClick()
        compose.onNodeWithText("Nur „Hintergrund“ wird angezeigt").performScrollTo().assertIsDisplayed()

        // 满 16 层时复制两项变灰，只看这一层仍可用。
        val sixteen = LocalMaskStackSettings((1..LocalMaskConstants.MAX_LAYERS).map { i ->
            LocalMaskLayer(id = "l$i", name = "L$i", components = listOf(LocalMaskComponent(id = "c$i", kind = MaskComponentKind.LINEAR_GRADIENT)))
        })
        compose.runOnIdle {
            draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings(localMasks = sixteen))
        }
        compose.onNodeWithTag("mask.moreActions").performScrollTo().performClick()
        compose.onNodeWithTag("mask.action.duplicate").assertIsNotEnabled()
        compose.onNodeWithTag("mask.action.duplicateInvert").assertIsNotEnabled()
        compose.onNodeWithTag("mask.action.isolate").assertIsEnabled()
        assertTrue(calls.contains("selectBackground"))
        assertTrue(calls.contains("clearIso"))
    }

    @Test fun nativeRenderingVerifiesDuplicateInvertPixelIdentitySoloAndByteIdenticalExport() {
        val dir = compose.activity.cacheDir
        val photoFile = File(dir, "mask-layers-proof-${System.nanoTime()}.png")
        val exportNormal = File(dir, "mask-layers-export-normal-${System.nanoTime()}.jpg")
        val exportWhileSolo = File(dir, "mask-layers-export-solo-${System.nanoTime()}.jpg")
        Bitmap.createBitmap(160, 120, Bitmap.Config.ARGB_8888).run {
            for (y in 0 until height) for (x in 0 until width) {
                setPixel(x, y, Color.rgb(60 + x, 80 + y, 120))
            }
            photoFile.outputStream().use { compress(Bitmap.CompressFormat.PNG, 100, it) }
        }
        try {
            val raster = sampleRaster()
            val layer1 = LocalMaskLayer(
                id = "sub",
                name = "主体",
                enabled = true,
                inverted = false,
                amount = 100f,
                components = listOf(LocalMaskComponent(id = "c1", kind = MaskComponentKind.RASTER, raster = raster)),
                adjustments = LocalMaskAdjustments(exposureEv = 1.5f),
            )
            val layer2 = LocalMaskLayer(
                id = "bg",
                name = "背景",
                enabled = false,
                inverted = true,
                amount = 100f,
                components = listOf(LocalMaskComponent(id = "c2", kind = MaskComponentKind.RASTER, raster = raster)),
                adjustments = LocalMaskAdjustments(exposureEv = -1.5f),
            )
            val baseEdits = EditSettings(localMasks = LocalMaskStackSettings(listOf(layer1)))
            val dupInvert = (baseEdits.localMasks.duplicatingLayer("sub", invert = true, copySuffix = "副本") as LocalMaskDuplicateOutcome.Success).result
            val dupInvertEdits = baseEdits.copy(localMasks = dupInvert.stack)

            NativeProcessor(NativeProcessor.CPU, null, null).use { native ->
                fun render(edits: EditSettings): Bitmap = native.preview(
                    input = photoFile,
                    lut = null,
                    settings = edits,
                    edge = 160,
                    interactive = false,
                    inputKind = PhotoInputKind.RASTER,
                    cancellationGeneration = native.cancellationGeneration(),
                    reusableBitmap = null,
                    preferHardwareBuffer = false,
                ).bitmap()

                // 1) 复制并反转后画面逐像素不变。
                assertPixelsEqual("duplicate and invert keeps pixels identical", render(baseEdits), render(dupInvertEdits))

                // 2) 只看一层（停用层 bg）画布等于“只有启用 bg 的编辑”，改其滑块画面必然变化，退出后恢复原画面。
                val twoLayerEdits = EditSettings(localMasks = LocalMaskStackSettings(listOf(layer1, layer2)))
                val isolatedBg = twoLayerEdits.isolatingMaskLayer("bg")
                val onlyEnabledBg = EditSettings(localMasks = LocalMaskStackSettings(listOf(layer2.copy(enabled = true))))
                val renderedIsolated = render(isolatedBg)
                assertPixelsEqual("solo equals single-enabled-layer render", render(onlyEnabledBg), renderedIsolated)
                assertTrue("solo differs from full stack", pixelDiffCount(render(twoLayerEdits), renderedIsolated) > 100)

                val editedDisabledBg = twoLayerEdits.copy(
                    localMasks = LocalMaskStackSettings(listOf(layer1, layer2.copy(adjustments = LocalMaskAdjustments(exposureEv = -3.0f)))),
                ).isolatingMaskLayer("bg")
                assertTrue("slider change on disabled isolated layer changes pixels", pixelDiffCount(renderedIsolated, render(editedDisabledBg)) > 100)

                // 3) 反转图层的洋红蒙版叠加正常渲染且羽化会改变叠加像素。
                val bgEdits = EditSettings(localMasks = LocalMaskStackSettings(listOf(layer2.copy(enabled = true))))
                val overlaySharp = native.renderMaskOverlay(
                    photoFile, null, bgEdits, 160, false, PhotoInputKind.RASTER, 0, "bg",
                    0.55f, 1.0f, 0.15f, 0.75f, true, null, native.cancellationGeneration(),
                )
                assertNotNull("inverted background layer renders magenta overlay", overlaySharp)
                val bgFeathered = EditSettings(
                    localMasks = LocalMaskStackSettings(listOf(
                        layer2.copy(enabled = true, components = listOf(LocalMaskComponent(id = "c2", kind = MaskComponentKind.RASTER, raster = raster.copy(feather = 80f)))),
                    )),
                )
                val overlayFeathered = native.renderMaskOverlay(
                    photoFile, null, bgFeathered, 160, false, PhotoInputKind.RASTER, 0, "bg",
                    0.55f, 1.0f, 0.15f, 0.75f, true, null, native.cancellationGeneration(),
                )
                assertNotNull(overlayFeathered)
                assertTrue("feathering inverted background mask changes overlay", pixelDiffCount(overlaySharp!!, overlayFeathered!!) > 20)

                // 4) 同一张照片导出两次（一次状态处于只看一层，一次没有）：导出读 edits，结果逐字节相同。
                val stateNormal = com.rawlab.android.editor.EditorState(edits = twoLayerEdits, isolatedMaskLayerId = null)
                val stateSolo = com.rawlab.android.editor.EditorState(
                    edits = twoLayerEdits,
                    draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, twoLayerEdits),
                    isolatedMaskLayerId = "bg",
                )
                assertEquals("bg", stateSolo.activeIsolatedMaskLayerId)
                assertNotEquals(stateNormal.canvasPreviewEdits, stateSolo.canvasPreviewEdits)
                assertEquals(stateNormal.edits, stateSolo.edits)

                native.export(
                    input = photoFile,
                    lut = null,
                    settings = stateNormal.edits,
                    output = exportNormal,
                    format = ExportFormat.JPEG,
                    longEdge = 160,
                    inputKind = PhotoInputKind.RASTER,
                    cancellationGeneration = -1L,
                    outputSharpening = OutputSharpening.OFF,
                    tiffCompression = TiffCompression.DEFLATE,
                    exportColorSpace = ExportColorSpace.SRGB,
                    jpegQuality = 90,
                    includeLocation = false,
                    includeSerialNumbers = false,
                )
                native.export(
                    input = photoFile,
                    lut = null,
                    settings = stateSolo.edits,
                    output = exportWhileSolo,
                    format = ExportFormat.JPEG,
                    longEdge = 160,
                    inputKind = PhotoInputKind.RASTER,
                    cancellationGeneration = -1L,
                    outputSharpening = OutputSharpening.OFF,
                    tiffCompression = TiffCompression.DEFLATE,
                    exportColorSpace = ExportColorSpace.SRGB,
                    jpegQuality = 90,
                    includeLocation = false,
                    includeSerialNumbers = false,
                )
                assertArrayEquals("export while solo must be byte-identical to normal export", exportNormal.readBytes(), exportWhileSolo.readBytes())
            }
        } finally {
            photoFile.delete()
            exportNormal.delete()
            exportWhileSolo.delete()
        }
    }
}
