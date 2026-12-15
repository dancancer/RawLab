package com.rawlab.android.engine

import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.CameraInputProfileSource
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.X3fMode
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

class CameraInputProfileProtocolTest {
    private val validSha = "b".repeat(64)

    private data class ParsedRecord(val tag: Int, val valueType: Int, val flags: Int, val payload: ByteArray)
    private data class ParsedFrame(val wireVersion: Int, val modeFlags: Int, val records: List<ParsedRecord>)

    private fun parseFrame(bytes: ByteArray): ParsedFrame {
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        bb.position(4)
        val wireVersion = bb.short.toInt() and 0xFFFF
        val modeFlags = bb.short.toInt() and 0xFFFF
        val recordCount = bb.int
        val payloadBytes = bb.int
        assertEquals(bytes.size - 16, payloadBytes)
        val records = ArrayList<ParsedRecord>(recordCount)
        repeat(recordCount) {
            val tag = bb.short.toInt() and 0xFFFF
            val valueType = bb.get().toInt() and 0xFF
            val flags = bb.get().toInt() and 0xFF
            val len = bb.int
            val data = ByteArray(len)
            bb.get(data)
            records.add(ParsedRecord(tag, valueType, flags, data))
        }
        return ParsedFrame(wireVersion, modeFlags, records)
    }

    private fun u32(rec: ParsedRecord): Long =
        ByteBuffer.wrap(rec.payload).order(ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFFFFFFL

    private fun s32(rec: ParsedRecord): Int =
        ByteBuffer.wrap(rec.payload).order(ByteOrder.LITTLE_ENDIAN).int

    @Test
    fun canonicalEditRecipeUsesSchemaV25NormalizesX3fModeAndPreservesNonWp4() {
        val baseline = EditSettings(processing = ProcessingIdentity.V4, x3fMode = X3fMode.NORMAL)
        val baselineJson = JSONObject(baseline.toSdrSessionStateJson(isRaster = false))
        assertEquals(17, baselineJson.getInt("schema_version"))
        assertEquals("normal-v1", baselineJson.getString("x3f_mode"))
        assertFalse(baselineJson.getJSONObject("edits").has("input_profile"))

        val dcp = CameraInputProfileSettings(
            source = CameraInputProfileSource.DCP_FILE,
            sha256 = validSha,
            profileName = "My DCP",
            hueSatMap = true,
            lookTable = false,
            toneCurve = true,
        )
        val dcpSettings = baseline.copy(inputProfile = dcp)
        val dcpJsonStr = dcpSettings.toSdrSessionStateJson(
            isRaster = false,
            inputProfilePath = "/profiles/$validSha.dcp",
        )
        val dcpJson = JSONObject(dcpJsonStr)
        CanonicalEditRecipe.validateRecipeJson(
            JSONObject(dcpJsonStr)
                .put("input", JSONObject().put("path", "/tmp/test.dng"))
                .put("output", JSONObject().put("path", "/tmp/out.jpg").put("format", "jpeg"))
                .toString(),
        )
        assertEquals(25, dcpJson.getInt("schema_version"))
        assertEquals("legacy", dcpJson.getString("x3f_mode"))
        val ipObj = dcpJson.getJSONObject("edits").getJSONObject("input_profile")
        assertEquals("dcp_file", ipObj.getString("source"))
        assertEquals("/profiles/$validSha.dcp", ipObj.getString("path"))
        assertEquals(validSha, ipObj.getString("sha256"))
        assertTrue(ipObj.getBoolean("hue_sat_map"))
        assertFalse(ipObj.getBoolean("look_table"))
        assertTrue(ipObj.getBoolean("tone_curve"))

        val dng = CameraInputProfileSettings(
            source = CameraInputProfileSource.DNG_EMBEDDED,
            dngProfileIndex = 2,
            hueSatMap = false,
            lookTable = true,
            toneCurve = false,
        )
        val dngJsonStr = baseline.copy(inputProfile = dng).toSdrSessionStateJson(isRaster = false)
        CanonicalEditRecipe.validateRecipeJson(
            JSONObject(dngJsonStr)
                .put("input", JSONObject().put("path", "/tmp/test.dng"))
                .put("output", JSONObject().put("path", "/tmp/out.jpg").put("format", "jpeg"))
                .toString(),
        )
        val dngJson = JSONObject(dngJsonStr)
        assertEquals(25, dngJson.getInt("schema_version"))
        assertEquals("legacy", dngJson.getString("x3f_mode"))
        val dngIpObj = dngJson.getJSONObject("edits").getJSONObject("input_profile")
        assertEquals("dng_embedded", dngIpObj.getString("source"))
        assertEquals(2, dngIpObj.getInt("dng_profile_index"))
        assertFalse(dngIpObj.has("path"))
    }

    @Test
    fun paramsBinaryTlvFullSnapshotAndIncrementalTransitions() {
        val flagNull = 1
        val base = ParamsCanonicalState.fromSdr(
            EditSettings(processing = ProcessingIdentity.V4, x3fMode = X3fMode.NORMAL),
            isRaster = false,
        )
        val baseRecs = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(base)).records.associateBy { it.tag }
        assertEquals(17L, u32(baseRecs.getValue(TlvTag.SCHEMA_VERSION)))
        assertEquals(1L, u32(baseRecs.getValue(TlvTag.X3F_MODE)))

        val dcp = CameraInputProfileSettings(
            source = CameraInputProfileSource.DCP_FILE,
            sha256 = validSha,
            hueSatMap = true,
            lookTable = true,
            toneCurve = false,
        )
        val sDcp = ParamsCanonicalState.fromSdr(
            EditSettings(processing = ProcessingIdentity.V4, x3fMode = X3fMode.NORMAL, inputProfile = dcp),
            isRaster = false,
            inputProfilePath = "/profiles/$validSha.dcp",
        )

        // Full snapshot includes v25 + X3F_MODE=0 + input profile tags
        val fullRecs = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(sDcp)).records.associateBy { it.tag }
        assertEquals(25L, u32(fullRecs.getValue(TlvTag.SCHEMA_VERSION)))
        assertEquals(0L, u32(fullRecs.getValue(TlvTag.X3F_MODE)))
        assertEquals(1L, u32(fullRecs.getValue(TlvTag.INPUT_PROFILE_SOURCE)))
        assertEquals("/profiles/$validSha.dcp", String(fullRecs.getValue(TlvTag.INPUT_PROFILE_PATH).payload))
        assertEquals(validSha, String(fullRecs.getValue(TlvTag.INPUT_PROFILE_SHA256).payload))
        assertEquals(3L, u32(fullRecs.getValue(TlvTag.INPUT_PROFILE_FLAGS)))

        // 0 -> 1 (base -> DCP)
        val p0to1 = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(base, sDcp))).records.associateBy { it.tag }
        assertEquals(25L, u32(p0to1.getValue(TlvTag.SCHEMA_VERSION)))
        assertEquals(0L, u32(p0to1.getValue(TlvTag.X3F_MODE)))
        assertEquals(1L, u32(p0to1.getValue(TlvTag.INPUT_PROFILE_SOURCE)))
        assertEquals("/profiles/$validSha.dcp", String(p0to1.getValue(TlvTag.INPUT_PROFILE_PATH).payload))

        // Flag-only toggle emits only INPUT_PROFILE_FLAGS
        val sDcpCurve = ParamsCanonicalState.fromSdr(
            EditSettings(processing = ProcessingIdentity.V4, x3fMode = X3fMode.NORMAL, inputProfile = dcp.copy(toneCurve = true)),
            isRaster = false,
            inputProfilePath = "/profiles/$validSha.dcp",
        )
        val pFlag = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(sDcp, sDcpCurve))).records
        assertEquals(listOf(TlvTag.INPUT_PROFILE_FLAGS), pFlag.map { it.tag })
        assertEquals(7L, u32(pFlag[0]))

        // 1 -> 2 (DCP -> DNG embedded) clears PATH via nullUtf8 and sets DNG_INDEX
        val dng = CameraInputProfileSettings(
            source = CameraInputProfileSource.DNG_EMBEDDED,
            dngProfileIndex = 4,
            hueSatMap = true,
            lookTable = true,
            toneCurve = true,
        )
        val sDng = ParamsCanonicalState.fromSdr(
            EditSettings(processing = ProcessingIdentity.V4, x3fMode = X3fMode.NORMAL, inputProfile = dng),
            isRaster = false,
        )
        val p1to2 = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(sDcpCurve, sDng))).records.associateBy { it.tag }
        assertEquals(2L, u32(p1to2.getValue(TlvTag.INPUT_PROFILE_SOURCE)))
        assertEquals(4, s32(p1to2.getValue(TlvTag.INPUT_PROFILE_DNG_INDEX)))
        val clearedPath = p1to2.getValue(TlvTag.INPUT_PROFILE_PATH)
        assertEquals(flagNull, clearedPath.flags and flagNull)

        // 2 -> 1 (DNG embedded -> DCP) sets SOURCE=1, PATH, SHA256
        val p2to1 = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(sDng, sDcpCurve))).records.associateBy { it.tag }
        assertEquals(1L, u32(p2to1.getValue(TlvTag.INPUT_PROFILE_SOURCE)))
        assertEquals("/profiles/$validSha.dcp", String(p2to1.getValue(TlvTag.INPUT_PROFILE_PATH).payload))
        assertEquals(validSha, String(p2to1.getValue(TlvTag.INPUT_PROFILE_SHA256).payload))

        // !=0 -> 0 (DCP -> none) resets SOURCE=0 (Core clears the entire inputProfile struct on source=0), restores SCHEMA_VERSION=17 and X3F_MODE=1
        val p1to0 = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(sDcp, base))).records.associateBy { it.tag }
        assertEquals(17L, u32(p1to0.getValue(TlvTag.SCHEMA_VERSION)))
        assertEquals(1L, u32(p1to0.getValue(TlvTag.X3F_MODE)))
        assertEquals(0L, u32(p1to0.getValue(TlvTag.INPUT_PROFILE_SOURCE)))
        assertNull(p1to0[TlvTag.INPUT_PROFILE_PATH])

        // Identical state produces null patch
        assertNull(ParamsBinaryTlv.encodeIncrementalPatch(sDcp, sDcp))
    }
}
