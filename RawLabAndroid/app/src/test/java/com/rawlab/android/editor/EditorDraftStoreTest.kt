package com.rawlab.android.editor

import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoIdentity
import org.junit.Assert.*
import org.junit.Test
import java.nio.file.Files

class EditorDraftStoreTest {
    @Test fun restoresOnlyMatchingSourceAndCommittedSettings() {
        val directory = Files.createTempDirectory("tool-draft").toFile()
        try {
            val identity = PhotoIdentity("content://photos/1")
            val base = EditSettings(exposure = .5f)
            val draft = AdjustmentDraft.begin(AdjustmentGroup.EXPOSURE, base).update(base.copy(exposure = 1.5f))
            EditorDraftStore(directory).save(identity, "bytes-1", draft)
            val reopened = EditorDraftStore(directory)
            assertEquals(draft, reopened.load(identity, "bytes-1", base))
            assertNull(reopened.load(PhotoIdentity("content://photos/2"), "bytes-1", base))
            assertNull(reopened.load(identity, "bytes-2", base))
            assertNull(reopened.load(identity, "bytes-1", base.copy(saturation = 1.3f)))
            reopened.clear(PhotoIdentity("content://photos/2"))
            assertNotNull(reopened.load(identity, "bytes-1", base))
            reopened.clear(identity)
            assertNull(reopened.load(identity, "bytes-1", base))
        } finally { directory.deleteRecursively() }
    }

    @Test fun replacementIsCompleteAndCorruptDataNeverBecomesACommittedEdit() {
        val directory = Files.createTempDirectory("tool-draft").toFile()
        try {
            val store = EditorDraftStore(directory)
            val identity = PhotoIdentity("content://photos/1")
            val base = EditSettings()
            val first = AdjustmentDraft.begin(AdjustmentGroup.SATURATION, base).update(base.copy(saturation = 1.2f))
            store.save(identity, "bytes", first)
            val next = first.update(base.copy(saturation = 1.8f))
            store.save(identity, "bytes", next)
            assertEquals(next, store.load(identity, "bytes", base))
            directory.resolve("active.properties").writeText("version=999\nidentity=content://photos/1")
            assertTrue(runCatching { store.load(identity, "bytes", base) }.isFailure)
            assertEquals(1f, base.saturation)
        } finally { directory.deleteRecursively() }
    }

    @Test fun rasterMasksSurviveALongUndoHistoryWithinTheDraftSizeLimit() {
        val directory = Files.createTempDirectory("raster-draft").toFile()
        try {
            val store = EditorDraftStore(directory)
            val identity = PhotoIdentity("content://photos/raster")
            fun masks(vararg data: String) = com.rawlab.android.settings.LocalMaskStackSettings(
                listOf(
                    com.rawlab.android.settings.LocalMaskLayer(
                        id = "l1",
                        components = data.mapIndexed { index, value ->
                            com.rawlab.android.settings.LocalMaskComponent(
                                id = "c$index",
                                kind = com.rawlab.android.settings.MaskComponentKind.RASTER,
                                raster = com.rawlab.android.settings.RasterMask(
                                    64, 64, value, "apple-vision/subject/1", feather = 12.5f,
                                    rect = com.rawlab.android.settings.RasterMaskRect(0.1, 0.2, 0.7, 1.0),
                                ),
                            )
                        },
                    ),
                ),
            )
            val first = "A+/9".repeat(50_000)
            val second = "Bw==".padStart(200_000, 'C')
            val base = EditSettings(localMasks = masks(first, second))
            var draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, base)
            repeat(60) { step ->
                val layer = base.localMasks.layers.single().copy(amount = step.toFloat())
                draft = draft.update(base.copy(localMasks = com.rawlab.android.settings.LocalMaskStackSettings(listOf(layer))))
            }
            draft = draft.update(base.copy(localMasks = masks(second)))
            assertTrue(draft.undoSteps.size > 50)
            store.save(identity, "fp", draft)
            assertEquals(draft, store.load(identity, "fp", base))
        } finally { directory.deleteRecursively() }
    }

    @Test fun aLongPaintingKeepsTheNearestStepsInsteadOfLosingTheDraft() {
        val directory = Files.createTempDirectory("painting-draft").toFile()
        try {
            val store = EditorDraftStore(directory)
            val identity = PhotoIdentity("content://photos/painting")
            val base = painted(0)
            var draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, base)
            for (strokes in 1..60) draft = draft.update(painted(strokes))
            repeat(20) { draft = draft.undo() }
            store.save(identity, "fp", draft)
            val restored = requireNotNull(store.load(identity, "fp", base))
            val undo = restored.undoSteps.size
            val redo = restored.redoSteps.size
            assertEquals(draft.copy(undoSteps = draft.undoSteps.takeLast(undo), redoSteps = draft.redoSteps.takeLast(redo)), restored)
            assertTrue("$undo and $redo steps", undo in 1 until 40 && redo in 1 until 20 && undo - redo in 0..1)
            assertEquals(painted(39), restored.undo().value)
            assertEquals(painted(41), restored.redo().value)
            store.clear(identity)
            assertNull(store.load(identity, "fp", base))
        } finally { directory.deleteRecursively() }
    }

    @Test fun masksAtEveryLimitStillReadBack() {
        val directory = Files.createTempDirectory("full-draft").toFile()
        try {
            val store = EditorDraftStore(directory)
            val identity = PhotoIdentity("content://photos/full")
            // 保存过的蒙版和正在改的蒙版完全不同，两份都要存；笔画越短，每个点占的地方越大。
            for (points in listOf(512, 2)) {
                val strokes = 32_768 / points
                val base = painted(strokes, y = 0.1234567f, raster = 'A', points = points)
                val draft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, base)
                    .update(painted(strokes, y = 0.7654321f, raster = 'B', points = points))
                store.save(identity, "fp", draft)
                val restored = requireNotNull(store.load(identity, "fp", base))
                assertEquals(draft.value, restored.value)
            }
        } finally { directory.deleteRecursively() }
    }

    /** [strokes] 笔、每笔 [points] 个点；总点数上限是 32,768。[raster] 用来填满图像蒙版的数据上限。 */
    private fun painted(strokes: Int, y: Float = 0.3333333f, raster: Char? = null, points: Int = 512): EditSettings {
        val brushes = List(strokes) { stroke ->
            com.rawlab.android.settings.BrushStroke(
                points = List(points) { com.rawlab.android.settings.MaskPoint((stroke * points + it) / 32771f, y) },
            )
        }.chunked(128).mapIndexed { index, part ->
            com.rawlab.android.settings.LocalMaskComponent(
                id = "brush$index",
                kind = com.rawlab.android.settings.MaskComponentKind.BRUSH,
                brush = com.rawlab.android.settings.BrushMask(part),
            )
        }
        val images = if (raster == null) emptyList() else listOf(262_144, 262_144, 131_072).mapIndexed { index, size ->
            com.rawlab.android.settings.LocalMaskComponent(
                id = "image$index",
                kind = com.rawlab.android.settings.MaskComponentKind.RASTER,
                raster = com.rawlab.android.settings.RasterMask(1536, 1536, raster.toString().repeat(size - 4) + "AAA$index"),
            )
        }
        return EditSettings(localMasks = com.rawlab.android.settings.LocalMaskStackSettings(
            (images + brushes).chunked(16).mapIndexed { index, part ->
                com.rawlab.android.settings.LocalMaskLayer(id = "layer$index", components = part)
            },
        ))
    }

    @Test fun preservesLocalMasksAndSpotHealWorkspaceStateAcrossReload() {
        val directory = Files.createTempDirectory("v22-draft").toFile()
        try {
            val store = EditorDraftStore(directory)
            val identity = PhotoIdentity("content://photos/v22")
            val base = EditSettings(exposure = 0.25f)
            val layer = com.rawlab.android.settings.LocalMaskLayer(
                id = "layer-1",
                name = "Sky",
                components = listOf(
                    com.rawlab.android.settings.LocalMaskComponent(
                        id = "comp-1",
                        kind = com.rawlab.android.settings.MaskComponentKind.RADIAL_GRADIENT,
                    ),
                ),
                adjustments = com.rawlab.android.settings.LocalMaskAdjustments(exposureEv = -0.8f),
            )
            val maskDraft = AdjustmentDraft.begin(AdjustmentGroup.LOCAL_MASKS, base)
                .update(base.copy(localMasks = com.rawlab.android.settings.LocalMaskStackSettings(listOf(layer))))
                .withMaskSelection(
                    layerId = "layer-1",
                    componentId = "comp-1",
                    toolMode = "brush",
                    overlayVisible = false,
                )
                .withMaskBrushWorkspace(
                    radius = 0.12f,
                    feather = 72f,
                    flow = 65f,
                    density = 88f,
                    autoMask = true,
                    erase = true,
                )
            store.save(identity, "fp-1", maskDraft)
            val restoredMask = store.load(identity, "fp-1", base)
            assertEquals(maskDraft, restoredMask)
            assertEquals("layer-1", restoredMask?.activeMaskLayerId)
            assertEquals("comp-1", restoredMask?.activeMaskComponentId)
            assertEquals("brush", restoredMask?.maskToolMode)
            assertEquals(false, restoredMask?.maskOverlayVisible)
            assertEquals(0.12f, restoredMask?.brushRadius ?: -1f, 1e-6f)
            assertEquals(72f, restoredMask?.brushFeather ?: -1f, 1e-6f)
            assertEquals(65f, restoredMask?.brushFlow ?: -1f, 1e-6f)
            assertEquals(88f, restoredMask?.brushDensity ?: -1f, 1e-6f)
            assertEquals(true, restoredMask?.brushAutoMask)
            assertEquals(true, restoredMask?.brushErase)
            assertTrue(restoredMask?.value?.localMasks?.layers?.single()?.components?.single()?.brush?.strokes?.isEmpty() == true)

            val spot = com.rawlab.android.settings.SpotHealItem(
                id = "spot-1",
                mode = com.rawlab.android.settings.SpotHealMode.CLONE,
                shape = com.rawlab.android.settings.SpotHealShape.CIRCLE,
                sourceMode = com.rawlab.android.settings.SpotHealSourceMode.MANUAL,
                target = com.rawlab.android.settings.MaskPoint(0.4f, 0.5f),
                source = com.rawlab.android.settings.MaskPoint(0.6f, 0.5f),
            )
            val spotDraft = AdjustmentDraft.begin(AdjustmentGroup.SPOT_HEAL, base)
                .update(base.copy(spotHeal = com.rawlab.android.settings.SpotHealSettings(listOf(spot))))
                .withSpotHealWorkspace(
                    activeId = "spot-1",
                    mode = "clone",
                    shape = "stroke",
                    sourceMode = "manual",
                    radius = 0.08f,
                    feather = 35f,
                    opacity = 90f,
                )
            store.save(identity, "fp-1", spotDraft)
            val restoredSpot = store.load(identity, "fp-1", base)
            assertEquals(spotDraft, restoredSpot)
            assertEquals("spot-1", restoredSpot?.activeSpotHealId)
            assertEquals("clone", restoredSpot?.spotHealMode)
            assertEquals("stroke", restoredSpot?.spotHealShape)
            assertEquals("manual", restoredSpot?.spotHealSourceMode)
            assertEquals(0.08f, restoredSpot?.spotHealRadius)
        } finally { directory.deleteRecursively() }
    }
}
