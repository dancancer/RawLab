package com.rawlab.android.editor

import android.net.TestUri
import com.rawlab.android.R
import com.rawlab.android.editor.controls.EDITOR_SIDE_DOCK_WIDTH
import com.rawlab.android.editor.controls.editorAdaptiveGridHeight
import com.rawlab.android.editor.controls.editorAdaptiveHomeDockHeight
import com.rawlab.android.editor.controls.editorDockLayout
import com.rawlab.android.editor.controls.editorGridColumns
import com.rawlab.android.editor.controls.editorGridHeight
import com.rawlab.android.editor.controls.editorHomeDockHeight
import com.rawlab.android.editor.controls.editorUsesSideDock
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
}
