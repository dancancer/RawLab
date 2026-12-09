package com.rawlab.android.engine

import com.rawlab.android.settings.*
import org.junit.Assert.*
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

class LocalMaskSpotHealTlvTest {
    private data class ParsedRecord(val tag: Int, val valueType: Int, val flags: Int, val payload: ByteArray)

    private fun parseRecords(bytes: ByteArray): List<ParsedRecord> {
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        bb.position(8)
        val count = bb.int
        bb.int // payloadBytes
        return List(count) {
            val tag = bb.short.toInt() and 0xFFFF
            val valueType = bb.get().toInt() and 0xFF
            val flags = bb.get().toInt() and 0xFF
            val len = bb.int
            val data = ByteArray(len)
            bb.get(data)
            ParsedRecord(tag, valueType, flags, data)
        }
    }

    @Test fun encodesLocalMasksAndSpotHealInFullSnapshotAndIncrementalDiffAndClearsOnReset() {
        val empty = ParamsCanonicalState.fromSdr(EditSettings(), isRaster = false)
        val emptyRecords = parseRecords(ParamsBinaryTlv.encodeFullSnapshot(empty))
        assertTrue(emptyRecords.none { it.tag == TlvTag.LOCAL_MASKS || it.tag == TlvTag.SPOT_HEAL })

        val maskedSettings = EditSettings(
            localMasks = LocalMaskStackSettings(
                listOf(
                    LocalMaskLayer(
                        id = "m1",
                        name = "Sky",
                        enabled = true,
                        inverted = true,
                        amount = 80f,
                        components = listOf(
                            LocalMaskComponent(
                                id = "c1",
                                kind = MaskComponentKind.RADIAL_GRADIENT,
                                op = MaskBoolOp.ADD,
                                radial = RadialGradientMask(MaskPoint(0.5f, 0.5f), 0.3f, 0.2f, 15f, 40f, 65f),
                            ),
                        ),
                        adjustments = LocalMaskAdjustments(exposureEv = -0.5f, hueShift = 12f),
                    ),
                ),
            ),
            spotHeal = SpotHealSettings(
                listOf(
                    SpotHealItem(
                        id = "s1",
                        mode = SpotHealMode.CLONE,
                        shape = SpotHealShape.CIRCLE,
                        sourceMode = SpotHealSourceMode.MANUAL,
                        target = MaskPoint(0.3f, 0.4f),
                        source = MaskPoint(0.5f, 0.4f),
                    ),
                ),
            ),
        )
        val withV22 = ParamsCanonicalState.fromSdr(maskedSettings, isRaster = false)
        val fullRecords = parseRecords(ParamsBinaryTlv.encodeFullSnapshot(withV22))
        val schema = fullRecords.first { it.tag == TlvTag.SCHEMA_VERSION }
        assertEquals(22, ByteBuffer.wrap(schema.payload).order(ByteOrder.LITTLE_ENDIAN).int)
        val maskRec = fullRecords.first { it.tag == TlvTag.LOCAL_MASKS }
        assertEquals(TlvValueType.BLOB.code, maskRec.valueType)
        assertEquals(0, maskRec.flags)
        val mbb = ByteBuffer.wrap(maskRec.payload).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(1, mbb.int) // blobVersion = 1
        assertEquals(1, mbb.int) // layerCount = 1

        val spotRec = fullRecords.first { it.tag == TlvTag.SPOT_HEAL }
        assertEquals(TlvValueType.BLOB.code, spotRec.valueType)
        val sbb = ByteBuffer.wrap(spotRec.payload).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(1, sbb.int) // blobVersion = 1
        assertEquals(1, sbb.int) // itemCount = 1

        // Incremental add from empty emits ONLY schema_version + local_masks + spot_heal
        val addPatch = requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(empty, withV22))
        val addTags = parseRecords(addPatch).map { it.tag }.toSet()
        assertEquals(setOf(TlvTag.SCHEMA_VERSION, TlvTag.LOCAL_MASKS, TlvTag.SPOT_HEAL), addTags)

        // Incremental reset back to empty emits IS_NULL records for local_masks and spot_heal
        val clearPatch = requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(withV22, empty))
        val clearRecords = parseRecords(clearPatch)
        val clearedMask = clearRecords.first { it.tag == TlvTag.LOCAL_MASKS }
        assertEquals(ParamsBinaryTlv.FLAG_IS_NULL, clearedMask.flags)
        assertEquals(0, clearedMask.payload.size)
        val clearedSpot = clearRecords.first { it.tag == TlvTag.SPOT_HEAL }
        assertEquals(ParamsBinaryTlv.FLAG_IS_NULL, clearedSpot.flags)
        assertEquals(0, clearedSpot.payload.size)
    }

    @Test fun rejectsLocalMasksAndSpotHealInHdrTlvFrame() {
        assertTrue(TlvTag.isSdrOnlyTag(TlvTag.LOCAL_MASKS))
        assertTrue(TlvTag.isSdrOnlyTag(TlvTag.SPOT_HEAL))
        assertFalse(TlvTag.isHdrOnlyTag(TlvTag.LOCAL_MASKS))
        assertFalse(TlvTag.isHdrOnlyTag(TlvTag.SPOT_HEAL))

        val fb = TlvFrameBuilder(TlvOp.FULL_SNAPSHOT, TlvMode.HDR)
        assertThrows(IllegalArgumentException::class.java) {
            fb.addBlob(TlvTag.LOCAL_MASKS, byteArrayOf(1, 0, 0, 0, 0, 0, 0, 0))
        }
        assertThrows(IllegalArgumentException::class.java) {
            fb.addBlob(TlvTag.SPOT_HEAL, byteArrayOf(1, 0, 0, 0, 0, 0, 0, 0))
        }
    }

    @Test fun encodesAutoSpotHealSourceAsCenterHalfHalfMatchingNative() {
        val autoSpot = EditSettings(
            spotHeal = SpotHealSettings(
                listOf(
                    SpotHealItem(
                        id = "auto1",
                        mode = SpotHealMode.HEAL,
                        shape = SpotHealShape.CIRCLE,
                        sourceMode = SpotHealSourceMode.AUTO,
                        enabled = true,
                        radius = 0.04f,
                        feather = 50f,
                        opacity = 100f,
                        target = MaskPoint(0.25f, 0.75f),
                        source = null,
                    ),
                ),
            ),
        )
        val recs = parseRecords(ParamsBinaryTlv.encodeFullSnapshot(ParamsCanonicalState.fromSdr(autoSpot, isRaster = false)))
        val spotBlob = recs.first { it.tag == TlvTag.SPOT_HEAL }.payload
        val bb = ByteBuffer.wrap(spotBlob).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(1, bb.int) // blob version
        assertEquals(1, bb.int) // item count
        val idLen = bb.int
        bb.position(bb.position() + idLen)
        bb.position(bb.position() + 4) // mode, shape, sourceMode, enabled
        assertEquals(0.04f, bb.float, 1e-6f) // radius
        assertEquals(50f, bb.float, 1e-6f) // feather
        assertEquals(100f, bb.float, 1e-6f) // opacity
        assertEquals(0.25f, bb.float, 1e-6f) // target.x
        assertEquals(0.75f, bb.float, 1e-6f) // target.y
        assertEquals(0.5f, bb.float, 1e-6f) // auto source.x == 0.5f
        assertEquals(0.5f, bb.float, 1e-6f) // auto source.y == 0.5f
        assertEquals(0, bb.int) // points count
    }
}
