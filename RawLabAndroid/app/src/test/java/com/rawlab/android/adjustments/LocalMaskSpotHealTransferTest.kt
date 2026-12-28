package com.rawlab.android.adjustments

import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test
import java.nio.file.Files

class LocalMaskSpotHealTransferTest {
    private val rawCtx = AdjustmentTransferContext("source", isRaw = true)
    private val rasterCtx = AdjustmentTransferContext("target.jpg", isRaw = false)

    private val sampleMasks = LocalMaskStackSettings(
        listOf(
            LocalMaskLayer(
                id = "l1",
                name = "Vignette Boost",
                components = listOf(
                    LocalMaskComponent(
                        id = "c1",
                        kind = MaskComponentKind.LINEAR_GRADIENT,
                        linear = LinearGradientMask(MaskPoint(0.2f, 0.2f), MaskPoint(0.8f, 0.8f), 50f),
                    ),
                ),
                adjustments = LocalMaskAdjustments(exposureEv = 0.75f, texture = 0.25f),
            ),
        ),
    )

    private val sampleHeal = SpotHealSettings(
        listOf(
            SpotHealItem(
                id = "s1",
                mode = SpotHealMode.HEAL,
                shape = SpotHealShape.CIRCLE,
                sourceMode = SpotHealSourceMode.AUTO,
                target = MaskPoint(0.4f, 0.4f),
            ),
        ),
    )

    @Test fun defaultAllModifiedAndCustomScopesLeaveMasksAndHealUnchecked() {
        assertFalse(AdjustmentScope.All.includeMasks)
        assertFalse(AdjustmentScope.All.includeHeal)
        assertFalse(AdjustmentScope.Modified.includeMasks)
        assertFalse(AdjustmentScope.Modified.includeHeal)
        assertFalse(AdjustmentScope.Custom(setOf(AdjustmentField.EXPOSURE)).includeMasks)
        assertFalse(AdjustmentScope.Custom(setOf(AdjustmentField.EXPOSURE)).includeHeal)

        val settings = EditSettings(exposure = 1f, localMasks = sampleMasks, spotHeal = sampleHeal)
        val allPayload = AdjustmentTransfer.capture(AdjustmentScope.All, settings, rawCtx)
        assertNull(allPayload.localMasks)
        assertNull(allPayload.spotHeal)

        val modPayload = AdjustmentTransfer.capture(AdjustmentScope.Modified, settings, rawCtx)
        assertNull(modPayload.localMasks)
        assertNull(modPayload.spotHeal)

        val customPayload = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.EXPOSURE)), settings, rawCtx)
        assertNull(customPayload.localMasks)
        assertNull(customPayload.spotHeal)
    }

    @Test fun capturesSummarizesAndPreparesMasksAndHealAcrossSdrRawAndRasterWithUndoRedo() {
        val settings = EditSettings(localMasks = sampleMasks, spotHeal = sampleHeal)
        val masksOnlyPayload = AdjustmentTransfer.capture(
            AdjustmentScope.Custom(emptySet(), includeMasks = true, includeHeal = false),
            settings,
            rawCtx,
        )
        assertTrue(masksOnlyPayload.values.isEmpty())
        assertEquals(sampleMasks, masksOnlyPayload.localMasks)
        assertNull(masksOnlyPayload.spotHeal)

        val roundTripped = AdjustmentPayload.decode(masksOnlyPayload.encode())
        assertEquals(masksOnlyPayload, roundTripped)

        val summary = AdjustmentSummary(roundTripped)
        assertTrue(summary.hasLocalMasks)
        assertEquals(1, summary.localMaskLayerCount)
        assertFalse(summary.hasSpotHeal)
        assertEquals(1, summary.count)

        val targetBefore = EditSettings(exposure = -0.5f)
        val appliedRaster = AdjustmentTransfer.prepare(roundTripped, targetBefore, rasterCtx)
        assertEquals(-0.5f, appliedRaster.exposure)
        assertEquals(sampleMasks, appliedRaster.localMasks)
        assertEquals(SpotHealSettings(), appliedRaster.spotHeal)

        val dir = Files.createTempDirectory("v22-transfer-session").toFile()
        try {
            val store = EditStore(dir)
            val id = PhotoIdentity("content://photos/v22-transfer")
            store.save(id, targetBefore)
            val session = AdjustmentTransferSession(store)
            val target = AdjustmentTransferTarget(id, "target.jpg", EditSettings(), rasterCtx)
            val prepared = session.prepare(roundTripped, listOf(target))
            val outcomes = session.apply(prepared)
            assertEquals(AdjustmentStatus.APPLIED, outcomes.single().status)
            assertEquals(sampleMasks, store.readState(id, false).settings?.localMasks)

            val undone = session.undoPhoto(id)
            assertEquals(AdjustmentStatus.APPLIED, undone.single().status)
            assertTrue(store.readState(id, false).settings?.localMasks?.isDefault == true)

            val redone = session.redoPhoto(id)
            assertEquals(AdjustmentStatus.APPLIED, redone.single().status)
            assertEquals(sampleMasks, store.readState(id, false).settings?.localMasks)
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun rejectsMasksAndHealOnHdrTargetsWithIncompatible() {
        val settings = EditSettings(localMasks = sampleMasks, spotHeal = sampleHeal)
        val payload = AdjustmentTransfer.capture(
            AdjustmentScope.Full(modifiedOnly = true, includeMasks = true, includeHeal = true),
            settings,
            rawCtx,
        )
        val hdrTarget = EditSettings(hdr = HDRSettings(mode = HDRMode.HDR)).synchronizeHDR()
        val hdrErr = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.prepare(payload, hdrTarget, AdjustmentTransferContext("hdr.jpg", isRaw = false))
        }
        assertEquals(AdjustmentFailure.INCOMPATIBLE, hdrErr.reason)

        val hdrSourceErr = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.capture(
                AdjustmentScope.Full(modifiedOnly = false, includeMasks = true, includeHeal = false),
                hdrTarget,
                AdjustmentTransferContext("hdr.jpg", isRaw = false),
            )
        }
        assertEquals(AdjustmentFailure.INCOMPATIBLE, hdrSourceErr.reason)
    }

    @Test fun manualLensSentinelPreservesLocalMasksAndSpotHealDuringPrepare() {
        val settings = EditSettings(
            lens = LensSettings(distortion = false, tca = false, vignetting = false),
            localMasks = sampleMasks,
            spotHeal = sampleHeal,
        )
        val captured = AdjustmentTransfer.capture(
            AdjustmentScope.Full(modifiedOnly = false, includeMasks = true, includeHeal = true),
            settings,
            rawCtx,
        )
        val payloadWithSentinel = AdjustmentPayload(
            source = captured.source,
            values = captured.values.toMutableMap().apply {
                put(AdjustmentField.LENS_PROFILE, AdjustmentValue.Text("__rawlab_manual_selection_required__"))
                put(AdjustmentField.LENS_DISTORTION, AdjustmentValue.Boolean(false))
                put(AdjustmentField.LENS_TCA, AdjustmentValue.Boolean(false))
                put(AdjustmentField.LENS_VIGNETTING, AdjustmentValue.Boolean(false))
            },
            localMasks = captured.localMasks,
            spotHeal = captured.spotHeal,
        )
        val prepared = AdjustmentTransfer.prepare(payloadWithSentinel, EditSettings(), rawCtx)
        assertEquals(sampleMasks, prepared.localMasks)
        assertEquals(sampleHeal, prepared.spotHeal)
    }

    @Test fun transfersRasterMasksUnchanged() {
        val masks = LocalMaskStackSettings(
            listOf(
                LocalMaskLayer(
                    id = "l1",
                    name = "Subject",
                    components = listOf(
                        LocalMaskComponent(
                            id = "c1",
                            kind = MaskComponentKind.RASTER,
                            // zlib(b"\x00\x40\x80\xff\x10\x20")，3x2。
                            raster = RasterMask(3, 2, "eJxjcGj4L6AAAAaDAfA=", "apple-vision/subject/1"),
                        ),
                    ),
                    adjustments = LocalMaskAdjustments(exposureEv = 0.75f),
                ),
            ),
        )
        val payload = AdjustmentTransfer.capture(
            AdjustmentScope.Custom(emptySet(), includeMasks = true, includeHeal = false),
            EditSettings(localMasks = masks),
            rawCtx,
        )
        val reopened = AdjustmentPayload.decode(payload.encode())
        assertEquals(masks, reopened.localMasks)
        assertEquals(masks, AdjustmentTransfer.prepare(reopened, EditSettings(), rasterCtx).localMasks)
    }
}
