package com.rawlab.android.settings

import org.junit.Assert.*
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.util.Base64
import java.util.zip.DeflaterOutputStream

class LocalMaskLayerOperationsTest {
    private fun makeRaster(width: Int = 8, height: Int = 8, data: String = validRasterData()): RasterMask =
        RasterMask(width = width, height = height, data = data, source = "birefnet-lite-768/subject/1;lens=off")

    private fun validRasterData(size: Int = 64): String {
        val out = ByteArrayOutputStream()
        DeflaterOutputStream(out).use { it.write(ByteArray(size) { i -> if (i % 2 == 0) -1 else 0 }) }
        return Base64.getEncoder().encodeToString(out.toByteArray())
    }

    @Test fun duplicatedNamePreservesSuffixAndNeverSplitsUtf8OrEmoji() {
        assertEquals("主体 副本", duplicatedMaskLayerName("主体", "副本"))
        assertEquals("Subject copy", duplicatedMaskLayerName("Subject", "copy"))
        assertEquals("副本", duplicatedMaskLayerName("", "副本"))
        assertEquals("主体", duplicatedMaskLayerName("  \u0007主体\n ", ""))

        // 42 个中文字符（126 字节）+ " 副本"（7 字节）超 128 字节：应截断原名、完整保留 " 副本"，且不拆断汉字。
        val longChinese = "图".repeat(50)
        val zhResult = duplicatedMaskLayerName(longChinese, "副本")
        assertTrue(zhResult.endsWith(" 副本"))
        assertTrue(zhResult.toByteArray(Charsets.UTF_8).size <= LocalMaskConstants.MAX_NAME_BYTES)
        assertEquals("图".repeat(40) + " 副本", zhResult)

        // 4 字节表情符号与 ZWJ 家庭组合表情都不能被截断成半个代理项或残缺序列。
        val longEmoji = "😀".repeat(40)
        val emojiResult = duplicatedMaskLayerName(longEmoji, "副本")
        assertTrue(emojiResult.endsWith(" 副本"))
        assertTrue(emojiResult.toByteArray(Charsets.UTF_8).size <= LocalMaskConstants.MAX_NAME_BYTES)
        assertFalse(emojiResult.any { it.isHighSurrogate() || it.isLowSurrogate() } && emojiResult.codePoints().toArray().any { Character.isSurrogate(it.toChar()) })
        assertEquals("😀".repeat(30) + " 副本", emojiResult)

        val family = "👨‍👩‍👧‍👦"
        val familyName = duplicatedMaskLayerName(family.repeat(10), "copy")
        assertTrue(familyName.endsWith(" copy"))
        assertTrue(familyName.toByteArray(Charsets.UTF_8).size <= LocalMaskConstants.MAX_NAME_BYTES)
        val basePart = familyName.removeSuffix(" copy")
        assertTrue("ZWJ emoji must remain intact: $basePart", basePart.isNotEmpty() && basePart.replace(family, "").isEmpty())
    }

    @Test fun duplicateCopiesAllPropertiesAndAssignsFreshIds() {
        val adj = LocalMaskAdjustments(exposureEv = 1.25f, contrast = 0.3f, saturation = -0.2f)
        val comp1 = LocalMaskComponent(id = "c1", kind = MaskComponentKind.LINEAR_GRADIENT)
        val comp2 = LocalMaskComponent(id = "c2", kind = MaskComponentKind.RADIAL_GRADIENT, op = MaskBoolOp.SUBTRACT)
        val layer1 = LocalMaskLayer(id = "l1", name = "主体", enabled = false, inverted = true, amount = 65f, components = listOf(comp1, comp2), adjustments = adj)
        val layer2 = LocalMaskLayer(id = "l2", name = "天空", components = listOf(LocalMaskComponent(id = "c3", kind = MaskComponentKind.LINEAR_GRADIENT)))
        val stack = LocalMaskStackSettings(listOf(layer1, layer2))

        var seq = 0
        val outcome = stack.duplicatingLayer(
            id = "l1",
            invert = false,
            copySuffix = "副本",
            fallbackName = { "蒙版 ${it + 1}" },
            makeLayerId = { "new-layer-${++seq}" },
            makeComponentId = { "new-comp-${++seq}" },
        ) as LocalMaskDuplicateOutcome.Success

        assertEquals(1, outcome.result.index)
        assertEquals(3, outcome.result.stack.layers.size)
        assertEquals(listOf("l1", outcome.result.layer.id, "l2"), outcome.result.stack.layers.map { it.id })

        val copy = outcome.result.layer
        assertNotEquals("l1", copy.id)
        assertEquals("主体 副本", copy.name)
        assertEquals(false, copy.enabled)
        assertEquals(true, copy.inverted)
        assertEquals(65f, copy.amount, 0f)
        assertEquals(adj, copy.adjustments)
        assertEquals(2, copy.components.size)
        assertTrue(copy.components.map { it.id }.intersect(setOf("c1", "c2")).isEmpty())
        assertEquals(2, copy.components.map { it.id }.toSet().size)
    }

    @Test fun duplicateAndInvertFlipsInvertedClearsAdjustmentsAndUsesFallbackName() {
        val adj = LocalMaskAdjustments(exposureEv = 2.0f, highlights = -0.4f)
        val unnamed = LocalMaskLayer(
            id = "l1",
            name = "",
            enabled = true,
            inverted = false,
            amount = 42f,
            components = listOf(LocalMaskComponent(id = "c1", kind = MaskComponentKind.RASTER, raster = makeRaster())),
            adjustments = adj,
        )
        val stack = LocalMaskStackSettings(listOf(unnamed))

        val first = (stack.duplicatingLayer(
            id = "l1",
            invert = true,
            copySuffix = "副本",
            fallbackName = { "蒙版 ${it + 1}" },
        ) as LocalMaskDuplicateOutcome.Success).result

        assertEquals("蒙版 1 副本", first.layer.name)
        assertTrue(first.layer.inverted)
        assertEquals(100f, first.layer.amount, 0f)
        assertTrue(first.layer.adjustments.isDefault)
        assertTrue(first.layer.enabled)
        assertEquals(unnamed.components.single().raster, first.layer.components.single().raster)

        // 再次复制并反转：true -> false。
        val second = (first.stack.duplicatingLayer(
            id = first.layer.id,
            invert = true,
            copySuffix = "副本",
        ) as LocalMaskDuplicateOutcome.Success).result
        assertFalse(second.layer.inverted)
        assertEquals(2, second.index)
    }

    @Test fun duplicateEnforcesLayerLimitRasterBudgetAndBrushPointBudget() {
        // 1) 16 层上限
        val sixteen = LocalMaskStackSettings((1..LocalMaskConstants.MAX_LAYERS).map { i ->
            LocalMaskLayer(id = "l$i", name = "L$i", components = listOf(LocalMaskComponent(id = "c$i", kind = MaskComponentKind.LINEAR_GRADIENT)))
        })
        assertEquals(
            LocalMaskDuplicateOutcome.Failure(LocalMaskDuplicateFailure.LAYER_LIMIT_REACHED),
            sixteen.duplicatingLayer("l1", invert = false, copySuffix = "副本"),
        )
        assertEquals(
            LocalMaskDuplicateOutcome.Failure(LocalMaskDuplicateFailure.LAYER_NOT_FOUND),
            sixteen.duplicatingLayer("missing", invert = false, copySuffix = "副本"),
        )

        // 2) 图像蒙版像素总量上限：两张 2048x2048 = 8,388,608 已满，再复制一张必须失败。
        val bigRaster = makeRaster(width = 2048, height = 2048)
        val fullPixels = LocalMaskStackSettings(listOf(
            LocalMaskLayer(id = "r1", components = listOf(LocalMaskComponent(id = "rc1", kind = MaskComponentKind.RASTER, raster = bigRaster))),
            LocalMaskLayer(id = "r2", components = listOf(LocalMaskComponent(id = "rc2", kind = MaskComponentKind.RASTER, raster = bigRaster))),
        ))
        assertEquals(
            LocalMaskDuplicateOutcome.Failure(LocalMaskDuplicateFailure.STACK_BUDGET_EXCEEDED),
            fullPixels.duplicatingLayer("r1", invert = false, copySuffix = "副本"),
        )

        // 3) 图像蒙版数据字符总量上限：3 张 220,000 字符 = 660,000 > 655,360。
        val heavyData = "A".repeat(220_000)
        val heavyRaster = makeRaster(width = 64, height = 64, data = heavyData)
        val fullChars = LocalMaskStackSettings(listOf(
            LocalMaskLayer(id = "d1", components = listOf(LocalMaskComponent(id = "dc1", kind = MaskComponentKind.RASTER, raster = heavyRaster))),
            LocalMaskLayer(id = "d2", components = listOf(LocalMaskComponent(id = "dc2", kind = MaskComponentKind.RASTER, raster = heavyRaster))),
        ))
        assertEquals(
            LocalMaskDuplicateOutcome.Failure(LocalMaskDuplicateFailure.STACK_BUDGET_EXCEEDED),
            fullChars.duplicatingLayer("d1", invert = true, copySuffix = "副本"),
        )

        // 4) 画笔总点数上限：33 笔 × 512 点 = 16,896 点；复制一份会变成 33,792 > 32,768，必须失败。
        val stroke = BrushStroke(points = List(LocalMaskConstants.MAX_BRUSH_POINTS_PER_STROKE) { i ->
            MaskPoint(0.1f + (i % 10) * 0.01f, 0.5f)
        })
        val brushLayer = LocalMaskLayer(
            id = "b1",
            components = listOf(LocalMaskComponent(id = "bc1", kind = MaskComponentKind.BRUSH, brush = BrushMask(List(33) { stroke }))),
        )
        val fullBrush = LocalMaskStackSettings(listOf(brushLayer))
        assertEquals(
            LocalMaskDuplicateOutcome.Failure(LocalMaskDuplicateFailure.STACK_BUDGET_EXCEEDED),
            fullBrush.duplicatingLayer("b1", invert = false, copySuffix = "副本"),
        )
    }

    @Test fun isolatingLayerEnablesDisabledTargetPreservesGlobalsAndIgnoresHdrOrMissing() {
        val disabled = LocalMaskLayer(id = "l1", enabled = false, adjustments = LocalMaskAdjustments(exposureEv = 1.5f))
        val active = LocalMaskLayer(id = "l2", enabled = true, adjustments = LocalMaskAdjustments(exposureEv = -1.0f))
        val edits = EditSettings(
            exposure = 0.5f,
            contrast = 0.2f,
            localMasks = LocalMaskStackSettings(listOf(disabled, active)),
        )

        val isolated = edits.isolatingMaskLayer("l1")
        assertEquals(0.5f, isolated.exposure, 0f)
        assertEquals(0.2f, isolated.contrast, 0f)
        assertEquals(1, isolated.localMasks.layers.size)
        assertEquals("l1", isolated.localMasks.layers.single().id)
        assertTrue("Isolated disabled layer must render as enabled", isolated.localMasks.layers.single().enabled)
        assertEquals(1.5f, isolated.localMasks.layers.single().adjustments.exposureEv, 0f)

        // 原设置未改动。
        assertFalse(edits.localMasks.layers.first().enabled)
        assertEquals(2, edits.localMasks.layers.size)

        // 找不到图层或 HDR 模式下原样返回。
        assertSame(edits, edits.isolatingMaskLayer("missing"))
        assertNull(edits.localMasks.isolatingLayer("missing"))
        val hdrEdits = edits.copy(hdr = HDRSettings(mode = HDRMode.HDR))
        assertSame(hdrEdits, hdrEdits.isolatingMaskLayer("l1"))
    }

    @Test fun invertedRasterLayerSupportsBrushPaintAndErase() {
        val background = LocalMaskLayer(
            id = "bg",
            name = "背景",
            inverted = true,
            components = listOf(LocalMaskComponent(id = "r", kind = MaskComponentKind.RASTER, raster = makeRaster())),
        )
        val stack = LocalMaskStackSettings(listOf(background))
        val style = BrushStroke(points = listOf(MaskPoint(0.2f, 0.2f), MaskPoint(0.3f, 0.3f)))

        // 反转图层上涂抹扩大选区应加「减去」组件，擦除应加「添加」组件。
        val painted = ImageMaskBrush.begin(stack, "bg", erase = false)!!.paint(style.points, style)
        assertEquals(MaskBoolOp.SUBTRACT, painted.layers.single().components.last().op)

        val erased = ImageMaskBrush.begin(stack, "bg", erase = true)!!.paint(style.points, style)
        assertEquals(MaskBoolOp.ADD, erased.layers.single().components.last().op)
    }
}
