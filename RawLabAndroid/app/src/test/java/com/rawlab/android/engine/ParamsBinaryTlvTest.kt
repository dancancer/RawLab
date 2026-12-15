package com.rawlab.android.engine

import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.CameraInputProfileSource
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.HDRColorSettings
import com.rawlab.android.settings.HDRSettings
import com.rawlab.android.settings.HDRToneSettings
import com.rawlab.android.settings.HslSettings
import com.rawlab.android.settings.PointColorSettings
import com.rawlab.android.settings.PointColorSwatch
import com.rawlab.android.settings.ProcessingIdentity
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

class ParamsBinaryTlvTest {
    private data class ParsedRecord(val tag: Int, val valueType: Int, val flags: Int, val payload: ByteArray)
    private data class ParsedFrame(val wireVersion: Int, val modeFlags: Int, val records: List<ParsedRecord>)

    private fun parseFrame(bytes: ByteArray): ParsedFrame {
        assertTrue(bytes.size >= 16)
        assertEquals('R'.code.toByte(), bytes[0])
        assertEquals('F'.code.toByte(), bytes[1])
        assertEquals('B'.code.toByte(), bytes[2])
        assertEquals('1'.code.toByte(), bytes[3])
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
        assertEquals(bytes.size, bb.position())
        return ParsedFrame(wireVersion, modeFlags, records)
    }

    @Test
    fun incrementalPatchEmitsOnlyChangedSliderTagOrNullWhenIdentical() {
        val base = ParamsCanonicalState.fromSdr(EditSettings(), isRaster = false)
        assertNull(ParamsBinaryTlv.encodeIncrementalPatch(base, base))

        val moved = ParamsCanonicalState.fromSdr(EditSettings(exposure = 1.25f), isRaster = false)
        val patch = requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(base, moved))
        val parsed = parseFrame(patch)
        assertEquals(1, parsed.wireVersion)
        assertEquals(TlvOp.INCREMENTAL_PATCH.code, parsed.modeFlags)
        assertEquals(1, parsed.records.size)
        assertEquals(TlvTag.EXPOSURE_EV, parsed.records[0].tag)
        assertEquals(TlvValueType.F32.code, parsed.records[0].valueType)
        val ev = ByteBuffer.wrap(parsed.records[0].payload).order(ByteOrder.LITTLE_ENDIAN).float
        assertEquals(1.25f, ev, 1e-6f)
    }

    @Test
    fun pointColorEncodesVarianceBeforeRangeIn48ByteSwatch() {
        val swatch = PointColorSwatch(
            srcHue = 210f,
            srcSaturation = 0.6f,
            srcLuminance = 0.4f,
            hueShift = 15f,
            saturationShift = -10f,
            luminanceShift = 5f,
            range = 77f,
            hueRange = 33f,
            satRange = 44f,
            lumRange = 55f,
            variance = 19f,
            enabled = true,
        )
        val s0 = ParamsCanonicalState.fromSdr(EditSettings(), isRaster = false)
        val s1 = ParamsCanonicalState.fromSdr(
            EditSettings(pointColor = PointColorSettings(listOf(swatch))),
            isRaster = false,
        )
        val patch = requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(s0, s1))
        val rec = parseFrame(patch).records.first { it.tag == TlvTag.POINT_COLOR }
        val bb = ByteBuffer.wrap(rec.payload).order(ByteOrder.LITTLE_ENDIAN)
        assertEquals(1, bb.int)
        assertEquals(52, rec.payload.size)
        // offset 4 + 24 = variance (19f), offset 4 + 28 = range (77f)
        assertEquals(19f, bb.getFloat(4 + 24), 1e-6f)
        assertEquals(77f, bb.getFloat(4 + 28), 1e-6f)
        assertEquals(1.toByte(), rec.payload[4 + 44])
    }

    @Test
    fun hslSparseUsesIndividualTagsAndBulkUsesHslAllWithoutMixing() {
        val base = ParamsCanonicalState.fromSdr(EditSettings(), isRaster = false)
        val sparse = ParamsCanonicalState.fromSdr(
            EditSettings(hsl = HslSettings().withValue(0, 2, 18f)),
            isRaster = false,
        )
        val sparseRecs = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(base, sparse))).records
        assertEquals(listOf(TlvTag.HSL_HUE_RED + 2), sparseRecs.map { it.tag })

        val manyValues = List(24) { idx -> if (idx < 10) (idx + 1).toFloat() else 0f }
        val bulk = ParamsCanonicalState.fromSdr(EditSettings(hsl = HslSettings(manyValues)), isRaster = false)
        val bulkRecs = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(base, bulk))).records
        assertEquals(listOf(TlvTag.HSL_ALL), bulkRecs.map { it.tag })
        assertEquals(96, bulkRecs[0].payload.size)

        val fb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, TlvMode.SDR)
        fb.addF32(TlvTag.HSL_HUE_RED, 5f)
        assertThrows(IllegalArgumentException::class.java) {
            fb.addBlob(TlvTag.HSL_ALL, ByteArray(96))
        }
    }

    @Test
    fun enforcesStrictSdrHdrTagIsolationAndHdrCamDevPresentRules() {
        val sdrFb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, TlvMode.SDR)
        assertThrows(IllegalArgumentException::class.java) {
            sdrFb.addF32(TlvTag.HDR_PEAK_LIMIT_EV, 1.5f)
        }

        val hdrFb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, TlvMode.HDR)
        assertThrows(IllegalArgumentException::class.java) {
            hdrFb.addF32(TlvTag.CAL_SHADOW_TINT, 10f)
        }

        val camDevFb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, TlvMode.HDR)
        camDevFb.addBool(TlvTag.HDR_CAMDEV_PRESENT, false)
        assertThrows(IllegalArgumentException::class.java) {
            camDevFb.addU32(TlvTag.HDR_CAMDEV_FBDD_LEVEL, 1L)
        }

        val withCam = ParamsCanonicalState.fromHdr(
            HDRSettings(cameraDevelopment = HDRCameraDevelopmentSettings(fbddLevel = 2)),
            isCameraRaw = true,
            camera = HDRCameraDevelopmentSettings(fbddLevel = 2),
        )
        val withoutCam = ParamsCanonicalState.fromHdr(HDRSettings(), isCameraRaw = true, camera = null)
        val dropPatch = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(withCam, withoutCam)))
        assertTrue(dropPatch.records.any { it.tag == TlvTag.HDR_CAMDEV_PRESENT && it.payload[0] == 0.toByte() })
        assertFalse(dropPatch.records.any { it.tag in 0x0801..0x080E })
    }

    @Test
    fun shadowStateRollsBackCleanlyOnNativeFailureAndCommitsOnSuccess() {
        val shadow = ParamsSessionShadow()
        val s0 = ParamsCanonicalState.fromSdr(EditSettings(), isRaster = false)
        val s1 = ParamsCanonicalState.fromSdr(EditSettings(exposure = 0.5f), isRaster = false)
        val s2 = ParamsCanonicalState.fromSdr(EditSettings(exposure = 1.0f), isRaster = false)

        var jsonCalls = 0
        var binaryCalls = 0
        shadow.apply(s0, interactive = false, applyJson = { jsonCalls += 1 }, applyBinary = { binaryCalls += 1 })
        assertEquals(1, jsonCalls)
        assertEquals(0, binaryCalls)
        assertSame(s0, shadow.snapshot())

        // Simulated native failure must preserve s0 in shadow.
        assertThrows(IllegalStateException::class.java) {
            shadow.apply(s1, interactive = true, applyJson = { jsonCalls += 1 }, applyBinary = {
                binaryCalls += 1
                error("native apply rejected")
            })
        }
        assertSame(s0, shadow.snapshot())
        assertEquals(1, binaryCalls)

        // Next interactive patch still diffs cleanly from s0 -> s2!
        var observedPatch: ByteArray? = null
        shadow.apply(s2, interactive = true, applyJson = { jsonCalls += 1 }, applyBinary = {
            binaryCalls += 1
            observedPatch = it
        })
        assertSame(s2, shadow.snapshot())
        assertNotNull(observedPatch)
        val recs = parseFrame(observedPatch!!).records
        assertEquals(listOf(TlvTag.EXPOSURE_EV), recs.map { it.tag })
        assertEquals(1.0f, ByteBuffer.wrap(recs[0].payload).order(ByteOrder.LITTLE_ENDIAN).float, 1e-6f)
    }

    @Test
    fun fullSnapshotRoundTripContainsExpectedHdrAndSdrRecords() {
        val sdrFull = ParamsBinaryTlv.encodeFullSnapshot(
            ParamsCanonicalState.fromSdr(
                EditSettings(exposure = 0.75f, blackPoint = -12f, hsl = HslSettings().withValue(1, 3, 25f)),
                isRaster = false,
            ),
        )
        val parsedSdr = parseFrame(sdrFull)
        assertEquals(1, parsedSdr.wireVersion)
        assertEquals(TlvOp.FULL_SNAPSHOT.code, parsedSdr.modeFlags)
        assertTrue(parsedSdr.records.any { it.tag == TlvTag.HSL_ALL && it.payload.size == 96 })
        assertFalse(parsedSdr.records.any { it.tag in TlvTag.HSL_HUE_RED..0x0327 })
        assertFalse(parsedSdr.records.any { it.tag >= 0x0700 })

        val hdrBase = HDRSettings(tone = HDRToneSettings(), color = HDRColorSettings())
        val hdrNext = hdrBase.copy(
            exposure = 1.1f,
            color = HDRColorSettings(vibrance = 20f, hsl = HslSettings().withValue(2, 5, -15f)),
        )
        val hdrPatch = requireNotNull(
            ParamsBinaryTlv.encodeIncrementalPatch(
                ParamsCanonicalState.fromHdr(hdrBase),
                ParamsCanonicalState.fromHdr(hdrNext),
            ),
        )
        val parsedHdrPatch = parseFrame(hdrPatch)
        assertEquals(TlvOp.INCREMENTAL_PATCH.code or ParamsBinaryTlv.MODE_KIND_HDR, parsedHdrPatch.modeFlags)
        assertTrue(parsedHdrPatch.records.any { it.tag == TlvTag.EXPOSURE_EV })
        assertTrue(parsedHdrPatch.records.any { it.tag == TlvTag.COLOR_VIBRANCE })
        assertTrue(parsedHdrPatch.records.any { it.tag == TlvTag.HSL_LUM_RED + 5 })

        val parsedHdrFull = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(ParamsCanonicalState.fromHdr(hdrNext)))
        assertEquals(ParamsBinaryTlv.MODE_KIND_HDR, parsedHdrFull.modeFlags)
        assertTrue(parsedHdrFull.records.any { it.tag == TlvTag.HDR_CAMDEV_PRESENT })
    }

    @Test
    fun v4RawDetailEncodesTlv0x000BAndCanonicalJsonCorrectly() {
        fun u32Of(rec: ParsedRecord): Long =
            ByteBuffer.wrap(rec.payload).order(ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFF_FFFFL

        val v4On = EditSettings(processing = ProcessingIdentity.V4, rawDetail = true)
        val v4Off = EditSettings(processing = ProcessingIdentity.V4, rawDetail = false)
        val v3On = EditSettings(processing = ProcessingIdentity.V3, rawDetail = true)

        val stateV4On = ParamsCanonicalState.fromSdr(v4On, isRaster = false)
        val stateV4Off = ParamsCanonicalState.fromSdr(v4Off, isRaster = false)
        val stateV3On = ParamsCanonicalState.fromSdr(v3On, isRaster = false)
        val stateRasterOff = ParamsCanonicalState.fromSdr(v4Off, isRaster = true)

        // Full snapshot: v4+off emits SCHEMA_VERSION=23 and RAW_DETAIL=0; v4+on and v3+on omit RAW_DETAIL.
        val fullV4Off = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(stateV4Off)).records
        assertEquals(23L, u32Of(fullV4Off.first { it.tag == TlvTag.SCHEMA_VERSION }))
        assertEquals(4L, u32Of(fullV4Off.first { it.tag == TlvTag.PROCESSING_VERSION }))
        assertEquals(0L, u32Of(fullV4Off.first { it.tag == TlvTag.RAW_DETAIL }))

        val fullV4On = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(stateV4On)).records
        assertFalse(fullV4On.any { it.tag == TlvTag.RAW_DETAIL })
        assertEquals(4L, u32Of(fullV4On.first { it.tag == TlvTag.PROCESSING_VERSION }))
        assertTrue(u32Of(fullV4On.first { it.tag == TlvTag.SCHEMA_VERSION }) < 23L)

        val fullV3On = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(stateV3On)).records
        assertFalse(fullV3On.any { it.tag == TlvTag.RAW_DETAIL })
        assertEquals(3L, u32Of(fullV3On.first { it.tag == TlvTag.PROCESSING_VERSION }))

        // Raster ignores rawDetail.
        val fullRasterOff = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(stateRasterOff)).records
        assertFalse(fullRasterOff.any { it.tag == TlvTag.RAW_DETAIL })

        // Incremental patches: v4+on -> v4+off emits RAW_DETAIL=0; v4+off -> v4+on emits RAW_DETAIL=1; v4+off -> v3 emits PROCESSING_VERSION=3 + RAW_DETAIL=1.
        val patchOnToOff = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(stateV4On, stateV4Off))).records
        assertEquals(0L, u32Of(patchOnToOff.first { it.tag == TlvTag.RAW_DETAIL }))

        val patchOffToOn = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(stateV4Off, stateV4On))).records
        assertEquals(1L, u32Of(patchOffToOn.first { it.tag == TlvTag.RAW_DETAIL }))

        val patchOffToV3 = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(stateV4Off, stateV3On))).records
        assertEquals(3L, u32Of(patchOffToV3.first { it.tag == TlvTag.PROCESSING_VERSION }))
        assertEquals(1L, u32Of(patchOffToV3.first { it.tag == TlvTag.RAW_DETAIL }))

        // HDR rejects SDR-only RAW_DETAIL tag and preserves camera processing version 1..4 (clamping >4 to 4).
        val hdrFb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, TlvMode.HDR)
        assertThrows(IllegalArgumentException::class.java) {
            hdrFb.addU32(TlvTag.RAW_DETAIL, 0L)
        }
        val hdrState = ParamsCanonicalState.fromHdr(
            HDRSettings(),
            isCameraRaw = true,
            camera = HDRCameraDevelopmentSettings(),
            cameraProcessingVersion = 4,
        )
        val hdrFull = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(hdrState)).records
        assertEquals(4L, u32Of(hdrFull.first { it.tag == TlvTag.HDR_CAMDEV_PROCESSING_VERSION }))
        assertEquals(
            4,
            JSONObject(HDRCameraDevelopmentSettings().toCameraDevelopmentJson(4))
                .getJSONObject("camera_development")
                .getInt("processing_version"),
        )
        assertEquals(
            4,
            JSONObject(HDRCameraDevelopmentSettings().toCameraDevelopmentJson(5))
                .getJSONObject("camera_development")
                .getInt("processing_version"),
        )

        // Canonical SDR JSON emits root-level raw_detail="off" and schema_version=23 only for v4+off RAW.
        fun validateWithPaths(recipe: JSONObject) {
            val copy = JSONObject(recipe.toString())
            copy.getJSONObject("input").put("path", "test.dng")
            copy.put("output", JSONObject().put("path", "out.jpg").put("format", "jpeg"))
            CanonicalEditRecipe.validateRecipeJson(copy.toString())
        }
        val recipeOff = JSONObject(v4Off.toCanonicalRecipeJson(isRaster = false))
        validateWithPaths(recipeOff)
        assertEquals(23, recipeOff.getInt("schema_version"))
        assertEquals("off", recipeOff.getString("raw_detail"))
        assertFalse(recipeOff.getJSONObject("processing").has("raw_detail"))
        assertEquals(4, recipeOff.getJSONObject("processing").getInt("version"))

        val sessionOff = JSONObject(v4Off.toSdrSessionStateJson(isRaster = false, lutPath = null))
        assertEquals(23, sessionOff.getInt("schema_version"))
        assertEquals("off", sessionOff.getString("raw_detail"))
        assertFalse(sessionOff.getJSONObject("processing").has("raw_detail"))

        val recipeOn = JSONObject(v4On.toCanonicalRecipeJson(isRaster = false))
        validateWithPaths(recipeOn)
        assertFalse(recipeOn.has("raw_detail"))
        assertTrue(recipeOn.getInt("schema_version") < 23)

        val recipeRasterOff = JSONObject(v4Off.toCanonicalRecipeJson(isRaster = true))
        validateWithPaths(recipeRasterOff)
        assertFalse(recipeRasterOff.has("raw_detail"))

        assertEquals(4, JSONObject(CanonicalEditRecipe.processingSessionStateJson(4)).getJSONObject("processing").getInt("version"))
        assertEquals(4, JSONObject(CanonicalEditRecipe.compatibilityPreviewStateJson(4, "standard", null, 1.0)).getJSONObject("processing").getInt("version"))
    }

    @Test
    fun hdrCamDevRawDetailEncodesTlv0x080FSparseFullAndAtomicPatches() {
        fun u32Of(rec: ParsedRecord): Long =
            ByteBuffer.wrap(rec.payload).order(ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFF_FFFFL

        val cam = HDRCameraDevelopmentSettings()
        val hdr = HDRSettings()
        val sV4On = ParamsCanonicalState.fromHdr(hdr, isCameraRaw = true, camera = cam, cameraProcessingVersion = 4, cameraRawDetail = true)
        val sV4Off = ParamsCanonicalState.fromHdr(hdr, isCameraRaw = true, camera = cam, cameraProcessingVersion = 4, cameraRawDetail = false)
        val sV3 = ParamsCanonicalState.fromHdr(hdr, isCameraRaw = true, camera = cam, cameraProcessingVersion = 3, cameraRawDetail = false)

        // Full snapshot: sparse default omits 0x080F on v4+on and v3; emits 0x080F=0 on v4+off.
        val fullV4On = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(sV4On)).records
        assertEquals(4L, u32Of(fullV4On.first { it.tag == TlvTag.HDR_CAMDEV_PROCESSING_VERSION }))
        assertFalse(fullV4On.any { it.tag == TlvTag.HDR_CAMDEV_RAW_DETAIL })

        val fullV4Off = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(sV4Off)).records
        assertEquals(4L, u32Of(fullV4Off.first { it.tag == TlvTag.HDR_CAMDEV_PROCESSING_VERSION }))
        assertEquals(0L, u32Of(fullV4Off.first { it.tag == TlvTag.HDR_CAMDEV_RAW_DETAIL }))

        val fullV3 = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(sV3)).records
        assertEquals(3L, u32Of(fullV3.first { it.tag == TlvTag.HDR_CAMDEV_PROCESSING_VERSION }))
        assertFalse(fullV3.any { it.tag == TlvTag.HDR_CAMDEV_RAW_DETAIL })

        // Incremental patches: v4+on -> v4+off (0), v4+off -> v4+on (1), v4+off -> v3 (atomic 0x080E=3 + 0x080F=1).
        val patchOnToOff = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(sV4On, sV4Off))).records
        assertEquals(listOf(TlvTag.HDR_CAMDEV_RAW_DETAIL), patchOnToOff.map { it.tag })
        assertEquals(0L, u32Of(patchOnToOff[0]))

        val patchOffToOn = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(sV4Off, sV4On))).records
        assertEquals(listOf(TlvTag.HDR_CAMDEV_RAW_DETAIL), patchOffToOn.map { it.tag })
        assertEquals(1L, u32Of(patchOffToOn[0]))

        val patchOffToV3 = parseFrame(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(sV4Off, sV3))).records
        assertEquals(3L, u32Of(patchOffToV3.first { it.tag == TlvTag.HDR_CAMDEV_PROCESSING_VERSION }))
        assertEquals(1L, u32Of(patchOffToV3.first { it.tag == TlvTag.HDR_CAMDEV_RAW_DETAIL }))

        // FrameBuilder rejects 0x080F in SDR frames and after HDR_CAMDEV_PRESENT=false.
        val sdrFb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, TlvMode.SDR)
        assertThrows(IllegalArgumentException::class.java) {
            sdrFb.addU32(TlvTag.HDR_CAMDEV_RAW_DETAIL, 0L)
        }
        val hdrFb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, TlvMode.HDR)
        hdrFb.addBool(TlvTag.HDR_CAMDEV_PRESENT, false)
        assertThrows(IllegalArgumentException::class.java) {
            hdrFb.addU32(TlvTag.HDR_CAMDEV_RAW_DETAIL, 0L)
        }
    }

    @Test
    fun tiffAndWideGamutTagsEncodeSchema24AndEnforceSdrOnlyIsolation() {
        fun u32Of(rec: ParsedRecord): Long =
            ByteBuffer.wrap(rec.payload).order(ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFF_FFFFL

        assertEquals(0x000C, TlvTag.TIFF_COMPRESSION)
        assertEquals(0x000D, TlvTag.EXPORT_COLOR_SPACE)
        assertEquals(5, ExportFormat.TIFF.nativeValue)

        val defaultState = ParamsCanonicalState.fromSdr(EditSettings(), isRaster = false)
        val defaultMap = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(defaultState)).records.associateBy { it.tag }
        assertEquals(17L, u32Of(defaultMap.getValue(TlvTag.SCHEMA_VERSION)))
        assertFalse(defaultMap.containsKey(TlvTag.TIFF_COMPRESSION))
        assertFalse(defaultMap.containsKey(TlvTag.EXPORT_COLOR_SPACE))

        val tiffState = ParamsCanonicalState.fromSdr(
            EditSettings(),
            isRaster = false,
            outputFormat = ExportFormat.TIFF,
            tiffCompression = TiffCompression.LZW,
            exportColorSpace = ExportColorSpace.DISPLAY_P3,
        )
        val tiffMap = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(tiffState)).records.associateBy { it.tag }
        assertEquals(24L, u32Of(tiffMap.getValue(TlvTag.SCHEMA_VERSION)))
        assertEquals(5L, u32Of(tiffMap.getValue(TlvTag.OUTPUT_FORMAT)))
        assertEquals(1L, u32Of(tiffMap.getValue(TlvTag.TIFF_COMPRESSION)))
        assertEquals(1L, u32Of(tiffMap.getValue(TlvTag.EXPORT_COLOR_SPACE)))

        val patchBackToDefault = ParamsBinaryTlv.encodeIncrementalPatch(tiffState, defaultState)
        assertNotNull(patchBackToDefault)
        val patchMap = parseFrame(patchBackToDefault!!).records.associateBy { it.tag }
        assertEquals(0L, u32Of(patchMap.getValue(TlvTag.OUTPUT_FORMAT)))
        assertEquals(0L, u32Of(patchMap.getValue(TlvTag.TIFF_COMPRESSION)))
        assertEquals(0L, u32Of(patchMap.getValue(TlvTag.EXPORT_COLOR_SPACE)))

        val hdrFb = TlvFrameBuilder(TlvOp.INCREMENTAL_PATCH, TlvMode.HDR)
        assertThrows(IllegalArgumentException::class.java) {
            hdrFb.addU32(TlvTag.TIFF_COMPRESSION, 1L)
        }
        assertThrows(IllegalArgumentException::class.java) {
            hdrFb.addU32(TlvTag.EXPORT_COLOR_SPACE, 1L)
        }

        // Verify schema 25 (WP4 input_profile) coexists with TIFF (0x000C) and wide-gamut (0x000D) tags.
        val v25TiffState = ParamsCanonicalState.fromSdr(
            EditSettings(
                processing = ProcessingIdentity.V4,
                inputProfile = CameraInputProfileSettings(
                    source = CameraInputProfileSource.DNG_EMBEDDED,
                    dngProfileIndex = 0,
                ),
            ),
            isRaster = false,
            outputFormat = ExportFormat.TIFF,
            tiffCompression = TiffCompression.LZW,
            exportColorSpace = ExportColorSpace.PROPHOTO_RGB,
        )
        val v25Map = parseFrame(ParamsBinaryTlv.encodeFullSnapshot(v25TiffState)).records.associateBy { it.tag }
        assertEquals(25L, u32Of(v25Map.getValue(TlvTag.SCHEMA_VERSION)))
        assertEquals(2L, u32Of(v25Map.getValue(TlvTag.INPUT_PROFILE_SOURCE)))
        assertEquals(5L, u32Of(v25Map.getValue(TlvTag.OUTPUT_FORMAT)))
        assertEquals(1L, u32Of(v25Map.getValue(TlvTag.TIFF_COMPRESSION)))
        assertEquals(3L, u32Of(v25Map.getValue(TlvTag.EXPORT_COLOR_SPACE)))
    }
}
