package com.rawlab.android.editor

import android.net.TestUri
import com.rawlab.android.R
import com.rawlab.android.editor.controls.EDITOR_SIDE_DOCK_WIDTH
import com.rawlab.android.editor.controls.EDITOR_BOTTOM_DOCK_VERTICAL_INSET
import com.rawlab.android.editor.controls.EDITOR_DOCK_ACTION_BAR_HEIGHT
import com.rawlab.android.editor.controls.TONE_CURVE_MIN_GRAPH_SIDE
import com.rawlab.android.editor.controls.TONE_CURVE_TOOL_ID
import com.rawlab.android.editor.controls.editorAdaptiveGridHeight
import com.rawlab.android.editor.controls.editorAdaptiveHomeDockHeight
import com.rawlab.android.editor.controls.editorDockLayout
import com.rawlab.android.editor.controls.editorGridColumns
import com.rawlab.android.editor.controls.editorGridHeight
import com.rawlab.android.editor.controls.editorHomeDockHeight
import com.rawlab.android.editor.controls.editorLocalMaskCurveGraphSide
import com.rawlab.android.editor.controls.editorResolvedDockLayout
import com.rawlab.android.editor.controls.editorToneCurvePortraitMetrics
import com.rawlab.android.editor.controls.editorUsesSideDock
import com.rawlab.android.editor.controls.toneCurveHeaderButtonWidth
import com.rawlab.android.editor.controls.toneCurveHeaderRows
import com.rawlab.android.editor.panels.hasNonDefaultGrainFineAdjustments
import com.rawlab.android.editor.ui.editorPhotoInfoModeLabelRes
import com.rawlab.android.editor.ui.editorToolIcons
import com.rawlab.android.editor.ui.editorToolTitles
import com.rawlab.android.editor.ui.groupTitle
import com.rawlab.android.editor.ui.mobileEditorGroups
import com.rawlab.android.editor.ui.mobileEditorTools
import com.rawlab.android.editor.ui.resolveEditorLoadingPresentation
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.GrainToneCurve
import com.rawlab.android.settings.PhotoEffectsSettings
import com.rawlab.android.ui.AppIcons
import org.junit.Assert.*
import org.junit.Test
import java.io.File

class EditorLayoutPolicyTest {
    @Test fun sideDockRequiresWideLandscapeAndNonAccessibilityFontScale() {
        assertFalse(editorUsesSideDock(320f, 720f, 1f))
        assertFalse(editorUsesSideDock(360f, 720f, 1f))
        assertFalse(editorUsesSideDock(412f, 892f, 1f))
        assertFalse(editorUsesSideDock(800f, 1280f, 1f))
        assertFalse(editorUsesSideDock(560f, 360f, 1f))
        assertTrue(editorUsesSideDock(960f, 360f, 1f))
        assertTrue(editorUsesSideDock(960f, 600f, 1f))
        assertFalse(editorUsesSideDock(960f, 600f, 1.3f))
        assertFalse(editorUsesSideDock(960f, 600f, 1.5f))
        assertEquals(336f, EDITOR_SIDE_DOCK_WIDTH, 0f)
    }

    @Test fun bottomDockReservesAtLeastMinimumCanvasHeightAndEnablesCompactNavWhenTight() {
        val portrait = editorDockLayout(availableHeight = 715f, fontScale = 1f, sideDock = false, expanded = true)
        assertEquals(332f, portrait.height, 0f)
        assertFalse(portrait.compactNavigation)

        val shortLandscape = editorDockLayout(availableHeight = 355f, fontScale = 1f, sideDock = false, expanded = true)
        assertEquals(259f, shortLandscape.height, 0f)
        assertTrue(355f - shortLandscape.height >= 96f)
        assertTrue(shortLandscape.compactNavigation)

        val collapsed = editorDockLayout(availableHeight = 715f, fontScale = 1.5f, sideDock = false, expanded = false)
        assertEquals(72f, collapsed.height, 0f)

        val side = editorDockLayout(availableHeight = 596f, fontScale = 1f, sideDock = true, expanded = true)
        assertEquals(596f, side.height, 0f)
        assertFalse(side.compactNavigation)
    }

    @Test fun gridColumnsAndHomeHeightsAdaptForAccessibilityFontScale() {
        assertEquals(4, editorGridColumns(1f))
        assertEquals(4, editorGridColumns(1.3f))
        assertEquals(3, editorGridColumns(1.35f))
        assertEquals(116f, editorGridHeight(1f), 0f)
        assertEquals(148f, editorGridHeight(1.35f), 0f)
        assertEquals(164f, editorHomeDockHeight(1f), 0f)
        assertEquals(196f, editorHomeDockHeight(1.35f), 0f)
    }

    @Test fun adaptiveHomeGridAndDockHeightsShrinkForOneRowGroupsAndExpandToThreeRowsForColor() {
        listOf(2, 3, 4).forEach { count ->
            assertEquals(60f, editorAdaptiveGridHeight(count, 1f), 0f)
            assertEquals(108f, editorAdaptiveHomeDockHeight(count, 1f), 0f)
        }
        listOf(5, 7, 8).forEach { count ->
            assertEquals(116f, editorAdaptiveGridHeight(count, 1f), 0f)
            assertEquals(164f, editorAdaptiveHomeDockHeight(count, 1f), 0f)
        }
        listOf(9, 12).forEach { count ->
            assertEquals(172f, editorAdaptiveGridHeight(count, 1f), 0f)
            assertEquals(220f, editorAdaptiveHomeDockHeight(count, 1f), 0f)
            assertEquals(172f, editorAdaptiveGridHeight(count, 1.3f), 0f)
            assertEquals(220f, editorAdaptiveHomeDockHeight(count, 1.3f), 0f)
        }
        assertEquals(76f, editorAdaptiveGridHeight(3, 1.35f), 0f)
        assertEquals(124f, editorAdaptiveHomeDockHeight(3, 1.35f), 0f)
        assertEquals(148f, editorAdaptiveGridHeight(9, 1.35f), 0f)
        assertEquals(196f, editorAdaptiveHomeDockHeight(9, 1.35f), 0f)

        assertEquals(220f, editorAdaptiveHomeDockHeight(9, 1f, availableHeight = 715f), 0f)
        val cappedLandscape = editorAdaptiveHomeDockHeight(9, 1f, availableHeight = 300f)
        assertTrue(cappedLandscape < 220f)
        assertTrue(300f - cappedLandscape >= 120f)
    }

    @Test fun colorToolsHaveNineDistinctIconsAndPhotoInfoMenuReflectsMode() {
        val colorTools = mobileEditorTools(EditorAdjustmentGroup.COLOR)
        assertEquals(9, colorTools.size)
        assertEquals(32, colorTools.last())
        assertEquals(AppIcons.Outlined.Colorize, editorToolIcons[29])
        assertNotEquals(AppIcons.Outlined.AutoFixHigh, editorToolIcons[29])
        assertEquals(AppIcons.Outlined.FilterBAndW, editorToolIcons[31])
        assertNotEquals(AppIcons.Outlined.Compare, editorToolIcons[31])
        assertEquals(9, colorTools.map { editorToolIcons[it].name }.toSet().size)

        assertEquals(R.string.output_sharpening_off, editorPhotoInfoModeLabelRes(0))
        assertEquals(R.string.info_file, editorPhotoInfoModeLabelRes(1))
        assertEquals(R.string.info_capture, editorPhotoInfoModeLabelRes(2))
    }

    @Test fun editorLoadingPresentationCoversInitialOpenSwitchLookMatchAndExport() {
        val preview = TestBitmaps.pair()
        val photo = ImportedPhoto(TestUri.value, "sample.arw", File("sample.arw"))

        val idle = resolveEditorLoadingPresentation(EditorState())
        assertFalse(idle.showsTopProgressLine)
        assertFalse(idle.showsEmptyCanvasLoading)
        assertNull(idle.immediateBannerRes)
        assertNull(idle.delayedBannerRes)

        val pickExportOnly = resolveEditorLoadingPresentation(EditorState(preview = preview, operation = Operation.PICK_EXPORT))
        assertFalse(pickExportOnly.showsTopProgressLine)
        assertFalse(pickExportOnly.showsEmptyCanvasLoading)
        assertNull(pickExportOnly.immediateBannerRes)
        assertNull(pickExportOnly.delayedBannerRes)

        val initialOpen = resolveEditorLoadingPresentation(EditorState(operation = Operation.IMPORT, rendering = true))
        assertTrue(initialOpen.showsTopProgressLine)
        assertTrue(initialOpen.showsEmptyCanvasLoading)
        assertNull(initialOpen.immediateBannerRes)
        assertNull(initialOpen.delayedBannerRes)

        val firstPhotoPrePreview = resolveEditorLoadingPresentation(EditorState(photo = photo, rendering = true))
        assertTrue(firstPhotoPrePreview.showsTopProgressLine)
        assertTrue(firstPhotoPrePreview.showsEmptyCanvasLoading)
        assertNull(firstPhotoPrePreview.immediateBannerRes)
        assertNull(firstPhotoPrePreview.delayedBannerRes)

        val secondOpen = resolveEditorLoadingPresentation(
            EditorState(photo = photo, preview = preview, operation = Operation.IMPORT, rendering = true),
        )
        assertTrue(secondOpen.showsTopProgressLine)
        assertFalse(secondOpen.showsEmptyCanvasLoading)
        assertEquals(R.string.importing, secondOpen.immediateBannerRes)
        assertNull(secondOpen.delayedBannerRes)

        val lookImport = resolveEditorLoadingPresentation(EditorState(preview = preview, operation = Operation.IMPORT_LOOK))
        assertTrue(lookImport.showsTopProgressLine)
        assertEquals(R.string.look_importing, lookImport.immediateBannerRes)
        assertNull(lookImport.delayedBannerRes)

        val hdrProfile = resolveEditorLoadingPresentation(EditorState(preview = preview, importingHDRCameraProfile = true))
        assertTrue(hdrProfile.showsTopProgressLine)
        assertEquals(R.string.look_importing, hdrProfile.immediateBannerRes)

        val lookPreparing = resolveEditorLoadingPresentation(EditorState(preview = preview, lookImportPreparing = true))
        assertTrue(lookPreparing.showsTopProgressLine)
        assertEquals(R.string.look_importing, lookPreparing.immediateBannerRes)

        val matching = resolveEditorLoadingPresentation(EditorState(preview = preview, matchingProcessing = true))
        assertTrue(matching.showsTopProgressLine)
        assertEquals(R.string.processing_migration_matching, matching.immediateBannerRes)
        assertNull(matching.delayedBannerRes)

        val prepareExport = resolveEditorLoadingPresentation(EditorState(preview = preview, operation = Operation.PREPARE_EXPORT))
        assertTrue(prepareExport.showsTopProgressLine)
        assertEquals(R.string.exporting, prepareExport.immediateBannerRes)

        val exporting = resolveEditorLoadingPresentation(
            EditorState(preview = preview, operation = Operation.EXPORT, rendering = true),
        )
        assertTrue(exporting.showsTopProgressLine)
        assertNull(exporting.immediateBannerRes)
        assertNull(exporting.delayedBannerRes)

        val slowRender = resolveEditorLoadingPresentation(EditorState(photo = photo, preview = preview, rendering = true))
        assertFalse("A photo that renders quickly shows no progress", slowRender.showsTopProgressLine)
        assertFalse(slowRender.showsEmptyCanvasLoading)
        assertNull(slowRender.immediateBannerRes)
        assertEquals(R.string.rendering, slowRender.delayedBannerRes)

        val scrubbingRender = resolveEditorLoadingPresentation(
            EditorState(photo = photo, preview = preview, rendering = true),
            isAdjustingSlider = true,
        )
        assertFalse(scrubbingRender.showsTopProgressLine)
        assertFalse(scrubbingRender.showsEmptyCanvasLoading)
        assertNull(scrubbingRender.immediateBannerRes)
        assertNull(scrubbingRender.delayedBannerRes)

        val painting = resolveEditorLoadingPresentation(EditorState(
            photo = photo, preview = preview, rendering = true,
            draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, EditSettings()).copy(interacting = true),
        ))
        assertFalse(painting.showsTopProgressLine)
        assertNull(painting.delayedBannerRes)

        val resizePending = resolveEditorLoadingPresentation(
            EditorState(photo = photo, preview = preview, previewResizePending = true),
        )
        assertFalse(resizePending.showsTopProgressLine)
        assertEquals(R.string.rendering, resizePending.delayedBannerRes)

        val scrubbingResizePending = resolveEditorLoadingPresentation(
            EditorState(photo = photo, preview = preview, previewResizePending = true),
            isAdjustingSlider = true,
        )
        assertFalse(scrubbingResizePending.showsTopProgressLine)
        assertNull(scrubbingResizePending.delayedBannerRes)
    }

    @Test fun waveBLocalGroupAndPromotedOpticsKeepEffectsAtTwoRowsAndLocalAtOneRow() {
        assertEquals(
            listOf(
                EditorAdjustmentGroup.LOOKS,
                EditorAdjustmentGroup.LIGHT,
                EditorAdjustmentGroup.COLOR,
                EditorAdjustmentGroup.DETAIL,
                EditorAdjustmentGroup.GEOMETRY,
                EditorAdjustmentGroup.EFFECTS,
                EditorAdjustmentGroup.LOCAL,
            ),
            mobileEditorGroups(false),
        )
        assertEquals(
            mobileEditorGroups(false) + EditorAdjustmentGroup.HDR_RENDITION,
            mobileEditorGroups(true),
        )
        assertEquals(R.string.editor_group_local, groupTitle(EditorAdjustmentGroup.LOCAL))

        val effectsTools = mobileEditorTools(EditorAdjustmentGroup.EFFECTS)
        assertEquals(listOf(22, 23, 28, 12, 13, 35, 36), effectsTools)
        assertEquals(116f, editorAdaptiveGridHeight(effectsTools.size, 1f), 0f)
        assertEquals(164f, editorAdaptiveHomeDockHeight(effectsTools.size, 1f), 0f)
        assertEquals(R.string.halation_amount, editorToolTitles[35])
        assertEquals(R.string.bloom_amount, editorToolTitles[36])
        assertEquals(AppIcons.Outlined.Halation, editorToolIcons[35])
        assertEquals(AppIcons.Outlined.Bloom, editorToolIcons[36])
        assertNotEquals(editorToolIcons[35].name, editorToolIcons[36].name)

        val localTools = mobileEditorTools(EditorAdjustmentGroup.LOCAL)
        assertEquals(listOf(33, 34), localTools)
        assertEquals(60f, editorAdaptiveGridHeight(localTools.size, 1f), 0f)
        assertEquals(108f, editorAdaptiveHomeDockHeight(localTools.size, 1f), 0f)

        assertFalse(hasNonDefaultGrainFineAdjustments(PhotoEffectsSettings(), isHDREditing = false))
        assertFalse(hasNonDefaultGrainFineAdjustments(PhotoEffectsSettings(grainAmount = 40f), isHDREditing = false))
        assertTrue(hasNonDefaultGrainFineAdjustments(PhotoEffectsSettings(grainSize = 18f), isHDREditing = false))
        assertTrue(hasNonDefaultGrainFineAdjustments(PhotoEffectsSettings(grainRoughness = 65f), isHDREditing = false))
        assertTrue(hasNonDefaultGrainFineAdjustments(PhotoEffectsSettings(grainToneCurve = GrainToneCurve.NEGATIVE_ASYMMETRIC), isHDREditing = false))
        assertFalse(hasNonDefaultGrainFineAdjustments(PhotoEffectsSettings(grainToneCurve = GrainToneCurve.NEGATIVE_ASYMMETRIC), isHDREditing = true))
    }

    @Test fun toneCurvePortraitDockExpandsGraphKeepsFortyPercentPhotoAndLeavesOtherToolsUnchanged() {
        val screens = listOf(410f to 854f, 360f to 640f, 320f to 448f)
        val fontScales = listOf(1.0f, 1.3f, 2.0f)

        for ((width, height) in screens) {
            for (scale in fontScales) {
                val regular = editorDockLayout(
                    availableHeight = (height - EDITOR_BOTTOM_DOCK_VERTICAL_INSET).coerceAtLeast(0f),
                    fontScale = scale,
                    sideDock = false,
                    expanded = true,
                ).height
                // 251 旧版高度上限：min(regular, max(220, (height + 48) * 0.60 - 53))
                val old251Height = minOf(regular, ((height + 48f) * 0.60f - 53f).coerceAtLeast(220f))

                val resolved = editorResolvedDockLayout(
                    editorWidth = width,
                    editorHeight = height,
                    fontScale = scale,
                    sideDock = false,
                    expanded = true,
                    toolOpen = true,
                    quickPresetsVisible = false,
                    tool = TONE_CURVE_TOOL_ID,
                )
                val metrics = editorToneCurvePortraitMetrics(width, height, scale)
                assertEquals(metrics.dockHeight, resolved.height, 0f)
                assertEquals("320dp and wider must stay single-row header", 1, metrics.headerRows)
                assertTrue(
                    "Photo area must stay >= 40% of editorHeight on ${width}x${height} @ ${scale}x (was ${metrics.photoHeight})",
                    metrics.photoHeight + 0.001f >= height * 0.40f,
                )
                assertTrue(
                    "New curve dock (${metrics.dockHeight}) must never be shorter than 251 height ($old251Height) on ${width}x${height} @ ${scale}x",
                    metrics.dockHeight >= old251Height,
                )
                assertTrue(metrics.graphSide >= TONE_CURVE_MIN_GRAPH_SIDE)
                val viewport = metrics.dockHeight - EDITOR_DOCK_ACTION_BAR_HEIGHT
                assertTrue(
                    "Entire square curve graph (${metrics.graphSide}) + header (${metrics.headerHeight}) must fit without scrolling in viewport ($viewport)",
                    metrics.headerHeight + metrics.verticalSpacing + metrics.graphSide <= viewport + 0.001f,
                )

                // 其他工具、快速预设、未打开工具、收起状态、侧栏模式高度必须保持原值不变
                for (otherTool in listOf(0, 2, 14, 33)) {
                    val other = editorResolvedDockLayout(width, height, scale, sideDock = false, expanded = true, toolOpen = true, quickPresetsVisible = false, tool = otherTool)
                    assertEquals(regular, other.height, 0f)
                    if (scale == 1.0f) assertEquals(332f, other.height, 0f)
                }
                assertEquals(
                    regular,
                    editorResolvedDockLayout(width, height, scale, sideDock = false, expanded = true, toolOpen = true, quickPresetsVisible = true, tool = TONE_CURVE_TOOL_ID).height,
                    0f,
                )
                assertEquals(
                    48f * scale,
                    editorResolvedDockLayout(width, height, scale, sideDock = false, expanded = false, toolOpen = true, quickPresetsVisible = false, tool = TONE_CURVE_TOOL_ID).height,
                    0f,
                )
            }
        }

        // 410x854 @ 1.0x：图放大至 300 dp，且输入/输出行（48 dp）与下一行露出（12..16 dp）一并无需滚动可见
        val phone410 = editorToneCurvePortraitMetrics(410f, 854f, 1.0f)
        assertEquals(300f, phone410.graphSide, 0f)
        assertEquals(477f, phone410.dockHeight, 0f)
        val peek410 = (phone410.dockHeight - EDITOR_DOCK_ACTION_BAR_HEIGHT) - (phone410.headerHeight + 6f + phone410.graphSide + 6f + 48f + 6f)
        assertTrue("Expected 12..16 dp peek of next row, got $peek410", peek410 in 12f..16f)

        // 360x640 @ 1.0x：图放大至 274 dp（超过 iPhone SE 的 267 pt），高于旧版 224 dp
        val phone360 = editorToneCurvePortraitMetrics(360f, 640f, 1.0f)
        assertEquals(274f, phone360.graphSide, 0f)
        assertTrue(phone360.dockHeight > 332f)

        // 320dp 单行顶栏按钮宽度 >= 44 dp；< 308 dp 时才换两行并按两行顶栏扣减图高
        assertEquals(1, toneCurveHeaderRows(320f))
        assertTrue(toneCurveHeaderButtonWidth(320f) in 44f..48f)
        assertEquals(2, toneCurveHeaderRows(280f))
        val ultraNarrow = editorToneCurvePortraitMetrics(280f, 640f, 1.0f)
        assertEquals(96f, ultraNarrow.headerHeight, 0f)
        assertTrue(ultraNarrow.headerHeight + ultraNarrow.verticalSpacing + ultraNarrow.graphSide <= ultraNarrow.dockHeight - EDITOR_DOCK_ACTION_BAR_HEIGHT)

        // 局部蒙版底栏保持 332 dp，410x930（编辑区 854）与 320x780（编辑区 702）手机上蒙版曲线整图在可见区（283 dp）内完整放下
        for ((w, h) in listOf(410f to 854f, 320f to 702f)) {
            val maskGraph = editorLocalMaskCurveGraphSide(availableWidth = w - 16f, editorHeight = h, fontScale = 1.0f, sideDock = false)
            assertTrue(maskGraph >= TONE_CURVE_MIN_GRAPH_SIDE)
            assertTrue("Local mask curve graph ($maskGraph) must fit unclipped inside 283dp mask viewport", maskGraph <= 332f - EDITOR_DOCK_ACTION_BAR_HEIGHT)
        }
    }
}
