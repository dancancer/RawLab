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
        bb.int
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
        assertEquals(1, mbb.int)
        assertEquals(1, mbb.int)

        val spotRec = fullRecords.first { it.tag == TlvTag.SPOT_HEAL }
        assertEquals(TlvValueType.BLOB.code, spotRec.valueType)
        val sbb = ByteBuffer.wrap(spotRec.payload).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(1, sbb.int)
        assertEquals(1, sbb.int)

        val addPatch = requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(empty, withV22))
        val addTags = parseRecords(addPatch).map { it.tag }.toSet()
        assertEquals(setOf(TlvTag.SCHEMA_VERSION, TlvTag.LOCAL_MASKS, TlvTag.SPOT_HEAL), addTags)

        val clearPatch = requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(withV22, empty))
        val clearRecords = parseRecords(clearPatch)
        val clearedMask = clearRecords.first { it.tag == TlvTag.LOCAL_MASKS }
        assertEquals(ParamsBinaryTlv.FLAG_IS_NULL, clearedMask.flags)
        assertEquals(0, clearedMask.payload.size)
        val clearedSpot = clearRecords.first { it.tag == TlvTag.SPOT_HEAL }
        assertEquals(ParamsBinaryTlv.FLAG_IS_NULL, clearedSpot.flags)
        assertEquals(0, clearedSpot.payload.size)
    }

    @Test fun rasterComponentMatchesTheHandWrittenContractBytesAndPromotesOnlyItsOwnFrameTo28() {
        fun hex(text: String) = text.filterNot { it.isWhitespace() }.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
        val raster = LocalMaskComponent(
            id = "c1",
            kind = MaskComponentKind.RASTER,
            op = MaskBoolOp.INTERSECT,
            enabled = true,
            inverted = true,
            opacity = 50f,
            raster = RasterMask(width = 1536, height = 1024, data = "AQ+/Zg==", source = "s/1", feather = 12.5f),
        )
        fun settings(component: LocalMaskComponent) = EditSettings(
            localMasks = LocalMaskStackSettings(listOf(LocalMaskLayer(id = "m", name = "S", components = listOf(component)))),
        )
        val expected = hex(
            """
            01000000  01000000
            01000000 6D  01000000 53  01  0000C842  01000000
            02000000 6331  06000000  02000000  03  00004842
            00060000  00040000  00004841  00000000 00000000 0000803F 0000803F
            03000000 732F31
            08000000 41512B2F5A673D3D
            """ + "00000000".repeat(15) + "00000000 00000000",
        )
        val state = ParamsCanonicalState.fromSdr(settings(raster), isRaster = false)
        val records = parseRecords(ParamsBinaryTlv.encodeFullSnapshot(state))
        assertArrayEquals(expected, records.single { it.tag == TlvTag.LOCAL_MASKS }.payload)
        assertArrayEquals(hex("1C000000"), records.single { it.tag == TlvTag.SCHEMA_VERSION }.payload)

        val part = settings(raster.copy(raster = raster.raster?.copy(rect = RasterMaskRect(0.25, 0.5, 0.75, 1.0))))
        val area = hex("0000803E 0000003F 0000403F 0000803F")
        assertArrayEquals(
            expected.copyOf().also { area.copyInto(it, 58) },
            ParamsBinaryTlv.encodeLocalMasksBlob(part.localMasks),
        )

        val anonymous = settings(raster.copy(raster = raster.raster?.copy(source = null)))
        val withoutSource = ParamsBinaryTlv.encodeLocalMasksBlob(anonymous.localMasks)
        assertEquals(expected.size - 3, withoutSource.size)

        val changed = settings(raster.copy(raster = raster.raster?.copy(data = "AQ+/Zw==")))
        val patch = requireNotNull(
            ParamsBinaryTlv.encodeIncrementalPatch(state, ParamsCanonicalState.fromSdr(changed, isRaster = false)),
        )
        assertEquals(listOf(TlvTag.LOCAL_MASKS), parseRecords(patch).map { it.tag })

        val brush = ParamsCanonicalState.fromSdr(
            settings(LocalMaskComponent(id = "c1", kind = MaskComponentKind.BRUSH)), isRaster = false,
        )
        assertArrayEquals(
            hex("16000000"),
            parseRecords(ParamsBinaryTlv.encodeFullSnapshot(brush)).single { it.tag == TlvTag.SCHEMA_VERSION }.payload,
        )
    }

    @Test fun largestAllowedRasterStackStillFitsOneFrame() {
        fun component(id: String, chars: Int) = LocalMaskComponent(
            id = id, kind = MaskComponentKind.RASTER, raster = RasterMask(1024, 1024, "A".repeat(chars)),
        )
        val brush = LocalMaskComponent(
            id = "b",
            kind = MaskComponentKind.BRUSH,
            brush = BrushMask(List(64) { BrushStroke(points = List(512) { MaskPoint(0.5f, 0.5f) }) }),
        )
        val layer = LocalMaskLayer(
            id = "m",
            components = listOf(component("r1", 262_144), component("r2", 262_144), component("r3", 131_072), brush),
        )
        val state = ParamsCanonicalState.fromSdr(EditSettings(localMasks = LocalMaskStackSettings(listOf(layer))), isRaster = false)
        assertTrue(ParamsBinaryTlv.encodeFullSnapshot(state).size in 900_000..ParamsBinaryTlv.MAX_FRAME_BYTES)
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
        assertEquals(1, bb.int)
        assertEquals(1, bb.int)
        val idLen = bb.int
        bb.position(bb.position() + idLen)
        bb.position(bb.position() + 4)
        assertEquals(0.04f, bb.float, 1e-6f)
        assertEquals(50f, bb.float, 1e-6f)
        assertEquals(100f, bb.float, 1e-6f)
        assertEquals(0.25f, bb.float, 1e-6f)
        assertEquals(0.75f, bb.float, 1e-6f)
        assertEquals(0.5f, bb.float, 1e-6f)
        assertEquals(0.5f, bb.float, 1e-6f)
        assertEquals(0, bb.int)
    }
}
