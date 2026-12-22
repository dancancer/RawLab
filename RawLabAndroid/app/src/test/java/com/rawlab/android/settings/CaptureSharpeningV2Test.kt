package com.rawlab.android.settings

import com.rawlab.android.adjustments.AdjustmentField
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentScope
import com.rawlab.android.adjustments.AdjustmentSummary
import com.rawlab.android.adjustments.AdjustmentTransfer
import com.rawlab.android.adjustments.AdjustmentTransferContext
import com.rawlab.android.adjustments.transferItemCount
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorAdjustmentGroup
import com.rawlab.android.editor.EditorAdjustmentRules
import com.rawlab.android.editor.EditorResetContext
import com.rawlab.android.editor.EditorResetResult
import com.rawlab.android.editor.EditorResetScope
import com.rawlab.android.editor.InMemorySharedPreferences
import com.rawlab.android.editor.project
import com.rawlab.android.engine.CanonicalEditRecipe
import com.rawlab.android.engine.CaptureSharpeningTlv
import com.rawlab.android.engine.ParamsBinaryTlv
import com.rawlab.android.engine.ParamsCanonicalState
import com.rawlab.android.engine.TlvOp
import com.rawlab.android.engine.TlvTag
import com.rawlab.android.engine.toCanonicalRecipeJson
import com.rawlab.android.engine.toHdrSessionStateJson
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.PhotoInputKind
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files

class CaptureSharpeningV2Test {
    private data class ParsedRecord(val tag: Int, val valueType: Int, val payload: ByteArray)
    private data class ParsedFrame(val modeFlags: Int, val records: List<ParsedRecord>)

    private fun parseTlv(bytes: ByteArray): ParsedFrame {
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        bb.position(6)
        val modeFlags = bb.short.toInt() and 0xFFFF
        val count = bb.int
        bb.int // payload length
        val records = ArrayList<ParsedRecord>(count)
        repeat(count) {
            val tag = bb.short.toInt() and 0xFFFF
            val valueType = bb.get().toInt() and 0xFF
            bb.get() // flags
            val len = bb.int
            val data = ByteArray(len)
            bb.get(data)
            records.add(ParsedRecord(tag, valueType, data))
        }
        return ParsedFrame(modeFlags, records)
    }

    private fun readU32(bytes: ByteArray): Long =
        ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).int.toLong() and 0xFFFFFFFFL

    private fun readF32(bytes: ByteArray): Float =
        ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN).float

    @Test
    fun settingsValidationClassificationAndEditSettingsSync() {
        val defaultCs = CaptureSharpeningSettings()
        assertTrue(defaultCs.isValid())
        assertTrue(defaultCs.isLegacyV4Default())
        assertFalse(defaultCs.isLegacyV4SimpleOff())
        assertFalse(defaultCs.requiresSchemaV27)

        val simpleOff = CaptureSharpeningSettings(enabled = false)
        assertTrue(simpleOff.isValid())
        assertFalse(simpleOff.isLegacyV4Default())
        assertTrue(simpleOff.isLegacyV4SimpleOff())
        assertFalse(simpleOff.requiresSchemaV27)

        val autoMode = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.AUTO)
        assertTrue(autoMode.isValid())
        assertFalse(autoMode.isLegacyV4Default())
        assertFalse(autoMode.isLegacyV4SimpleOff())
        assertTrue(autoMode.requiresSchemaV27)

        val custom = CaptureSharpeningSettings(
            enabled = true,
            radiusMode = CaptureSharpeningRadiusMode.MANUAL,
            radius = 1.12f,
            thresholdMode = CaptureSharpeningThresholdMode.MANUAL,
            threshold = 34f,
            iterations = 6,
            antiRinging = false,
            cornerBoost = 0.25f,
        )
        assertTrue(custom.isValid())
        assertTrue(custom.requiresSchemaV27)

        for (bad in listOf(
            defaultCs.copy(radius = 0.39f),
            defaultCs.copy(radius = 1.51f),
            defaultCs.copy(radius = Float.NaN),
            defaultCs.copy(threshold = -1f),
            defaultCs.copy(threshold = 101f),
            defaultCs.copy(iterations = 0),
            defaultCs.copy(iterations = 11),
            defaultCs.copy(cornerBoost = -0.01f),
            defaultCs.copy(cornerBoost = 0.51f),
        )) {
            assertFalse(bad.toString(), bad.isValid())
            assertTrue(bad.clamped().isValid())
        }

        val fromRawDetailFalse = EditSettings(rawDetail = false)
        assertFalse(fromRawDetailFalse.rawDetail)
        assertFalse(fromRawDetailFalse.captureSharpening.enabled)
        assertTrue(fromRawDetailFalse.captureSharpening.isLegacyV4SimpleOff())

        val withCustom = EditSettings().withCaptureSharpening(custom)
        assertTrue(withCustom.rawDetail)
        assertEquals(custom, withCustom.captureSharpening)

        val toggledOff = withCustom.withRawDetail(false)
        assertFalse(toggledOff.rawDetail)
        assertFalse(toggledOff.captureSharpening.enabled)
        assertEquals(1.12f, toggledOff.captureSharpening.radius, 1e-6f)

        val downgradedV3 = withCustom.selectProcessing(ProcessingIdentity.V3)
        assertEquals(ProcessingIdentity.V3, downgradedV3.processing)
        assertTrue(downgradedV3.rawDetail)
        assertTrue(downgradedV3.captureSharpening.isLegacyV4Default())
    }

    @Test
    fun captureSharpeningDefaultsRoundTripAndClamp() {
        val prefs = InMemorySharedPreferences()
        val initial = CaptureSharpeningDefaults.load(prefs)
        assertTrue(initial.enabled)
        assertEquals(CaptureSharpeningDefaultRadiusMode.AUTO, initial.radiusMode)
        assertEquals(0.80f, initial.radiusPx, 1e-6f)
        assertEquals(CaptureSharpeningRadiusMode.AUTO, initial.toInitialSettings().radiusMode)

        CaptureSharpeningDefaults.save(
            prefs,
            CaptureSharpeningDefaults(enabled = true, radiusMode = CaptureSharpeningDefaultRadiusMode.FIXED, radiusPx = 1.15f),
        )
        val loadedFixed = CaptureSharpeningDefaults.load(prefs)
        assertTrue(loadedFixed.enabled)
        assertEquals(CaptureSharpeningDefaultRadiusMode.FIXED, loadedFixed.radiusMode)
        assertEquals(1.15f, loadedFixed.radiusPx, 1e-6f)
        val initialFixed = loadedFixed.toInitialSettings()
        assertEquals(CaptureSharpeningRadiusMode.MANUAL, initialFixed.radiusMode)
        assertEquals(1.15f, initialFixed.radius, 1e-6f)

        prefs.edit()
            .putBoolean(CaptureSharpeningDefaults.KEY_ENABLED, false)
            .putString(CaptureSharpeningDefaults.KEY_RADIUS_MODE, "invalid-mode")
            .putFloat(CaptureSharpeningDefaults.KEY_RADIUS_PX, 9.5f)
            .apply()
        val clamped = CaptureSharpeningDefaults.load(prefs)
        assertFalse(clamped.enabled)
        assertEquals(CaptureSharpeningDefaultRadiusMode.AUTO, clamped.radiusMode)
        assertEquals(1.50f, clamped.radiusPx, 1e-6f)
    }

    @Test
    fun structuredCodecAndEditStorePreserveCompatibilityAndRejectConflicts() {
        val defaultEncoded = StructuredSettingsCodec.encode(EditSettings(), "photo_edit")
        val defaultJson = JSONObject(defaultEncoded.substringAfter(':')).getJSONObject("settings")
        assertFalse(defaultJson.has("rawDetail"))
        assertFalse(defaultJson.has("captureSharpening"))

        val simpleOffEncoded = StructuredSettingsCodec.encode(EditSettings(rawDetail = false), "photo_edit")
        val simpleOffJson = JSONObject(simpleOffEncoded.substringAfter(':')).getJSONObject("settings")
        assertTrue(simpleOffJson.has("rawDetail"))
        assertFalse(simpleOffJson.getBoolean("rawDetail"))
        assertFalse(simpleOffJson.has("captureSharpening"))
        assertEquals(EditSettings(rawDetail = false), StructuredSettingsCodec.decode(simpleOffEncoded, "photo_edit"))

        val customCs = CaptureSharpeningSettings(
            enabled = true,
            radiusMode = CaptureSharpeningRadiusMode.MANUAL,
            radius = 1.05f,
            thresholdMode = CaptureSharpeningThresholdMode.MANUAL,
            threshold = 28f,
            iterations = 5,
            antiRinging = false,
            cornerBoost = 0.18f,
        )
        val customSettings = EditSettings(exposure = 0.5f).withCaptureSharpening(customCs)
        val customEncoded = StructuredSettingsCodec.encode(customSettings, "photo_edit")
        val customPrefix = customEncoded.substringBefore(':') + ":"
        val customRoot = JSONObject(customEncoded.substringAfter(':'))
        val customJson = customRoot.getJSONObject("settings")
        assertFalse(customJson.has("rawDetail"))
        assertTrue(customJson.has("captureSharpening"))
        assertEquals(customSettings, StructuredSettingsCodec.decode(customEncoded, "photo_edit"))

        val conflictRoot = JSONObject(customRoot.toString())
        conflictRoot.getJSONObject("settings").put("rawDetail", false)
        assertThrows(IllegalArgumentException::class.java) {
            StructuredSettingsCodec.decode(customPrefix + conflictRoot.toString(), "photo_edit")
        }

        val badFieldRoot = JSONObject(customRoot.toString())
        badFieldRoot.getJSONObject("settings").put("captureSharpening", JSONObject().put("unknownField", true))
        assertThrows(IllegalArgumentException::class.java) {
            StructuredSettingsCodec.decode(customPrefix + badFieldRoot.toString(), "photo_edit")
        }

        val dir = Files.createTempDirectory("rawlab-cs-store").toFile()
        try {
            val id = PhotoIdentity("cs-photo-1")
            val store = EditStore(dir)
            store.save(id, customSettings)
            val reloaded = store.load(id)
            assertEquals(customSettings, reloaded)
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test
    fun canonicalEditRecipeUsesMinimalSchemaAndEmitsV27SdrAndHdrFields() {
        fun validateWithPaths(recipeJson: String): JSONObject {
            val root = JSONObject(recipeJson)
            val copy = JSONObject(recipeJson)
            copy.getJSONObject("input").put("path", "/tmp/sample.arw")
            copy.put("output", JSONObject().put("path", "/tmp/out.jpg").put("format", "jpeg"))
            CanonicalEditRecipe.validateRecipeJson(copy.toString())
            return root
        }

        val baseSdr = validateWithPaths(EditSettings().toCanonicalRecipeJson(outputFormat = ExportFormat.JPEG))
        assertTrue(baseSdr.getInt("schema_version") <= 18)
        assertFalse(baseSdr.has("raw_detail"))
        assertFalse(baseSdr.getJSONObject("edits").has("capture_sharpening"))

        val simpleOffSdr = validateWithPaths(EditSettings(rawDetail = false).toCanonicalRecipeJson(outputFormat = ExportFormat.JPEG))
        assertEquals(23, simpleOffSdr.getInt("schema_version"))
        assertEquals("off", simpleOffSdr.getString("raw_detail"))
        assertFalse(simpleOffSdr.getJSONObject("edits").has("capture_sharpening"))

        val autoCs = CaptureSharpeningSettings(
            enabled = true,
            radiusMode = CaptureSharpeningRadiusMode.AUTO,
            radius = 0.80f,
            thresholdMode = CaptureSharpeningThresholdMode.MANUAL,
            threshold = 42f,
            iterations = 4,
            antiRinging = false,
            cornerBoost = 0.20f,
        )
        val v27Sdr = validateWithPaths(EditSettings().withCaptureSharpening(autoCs).toCanonicalRecipeJson(outputFormat = ExportFormat.JPEG))
        assertEquals(27, v27Sdr.getInt("schema_version"))
        val csObj = v27Sdr.getJSONObject("edits").getJSONObject("capture_sharpening")
        assertTrue(csObj.getBoolean("enabled"))
        assertEquals("auto", csObj.getString("radius_mode"))
        assertEquals(0.80, csObj.getDouble("radius"), 1e-4)
        assertEquals("manual", csObj.getString("threshold_mode"))
        assertEquals(42.0, csObj.getDouble("threshold"), 1e-4)
        assertEquals(4, csObj.getInt("iterations"))
        assertFalse(csObj.getBoolean("anti_ringing"))
        assertEquals(0.20, csObj.getDouble("corner_boost"), 1e-4)
        assertFalse(v27Sdr.has("raw_detail"))

        val rasterSdr = validateWithPaths(
            EditSettings().withCaptureSharpening(autoCs).toCanonicalRecipeJson(
                isRaster = true,
                outputFormat = ExportFormat.JPEG,
            ),
        )
        assertFalse(rasterSdr.getJSONObject("edits").has("capture_sharpening"))

        val hdrSettings = EditSettings().withCaptureSharpening(autoCs).withHDRMode(true, false, cameraRaw = true).hdr!!
        val v27Hdr = JSONObject(
            hdrSettings.toHdrSessionStateJson(
                camera = hdrSettings.cameraSettings,
                cameraProcessingVersion = 4,
                cameraRawDetail = true,
                cameraCaptureSharpening = autoCs,
            ),
        )
        val hdrCs = v27Hdr.getJSONObject("camera_development").getJSONObject("capture_sharpening")
        assertEquals("auto", hdrCs.getString("radius_mode"))
        assertEquals(4, hdrCs.getInt("iterations"))
        assertFalse(v27Hdr.getJSONObject("camera_development").has("raw_detail"))
    }

    @Test
    fun paramsBinaryTlvEncodesSdrAndHdrTagsAndIncrementalPatches() {
        val autoCs = CaptureSharpeningSettings(
            enabled = true,
            radiusMode = CaptureSharpeningRadiusMode.AUTO,
            radius = 0.80f,
            thresholdMode = CaptureSharpeningThresholdMode.MANUAL,
            threshold = 65f,
            iterations = 5,
            antiRinging = false,
            cornerBoost = 0.30f,
        )
        val expectedFlags = CaptureSharpeningTlv.FLAG_PRESENT or
            CaptureSharpeningTlv.FLAG_ENABLED or
            CaptureSharpeningTlv.FLAG_RADIUS_AUTO or
            CaptureSharpeningTlv.FLAG_THRESHOLD_MANUAL
        assertEquals(expectedFlags, CaptureSharpeningTlv.encodeFlags(autoCs))

        val baseState = ParamsCanonicalState.fromSdr(EditSettings(), isRaster = false)
        val baseFull = parseTlv(ParamsBinaryTlv.encodeFullSnapshot(baseState))
        assertTrue(baseFull.records.none { it.tag in TlvTag.CAPTURE_SHARPENING_FLAGS..TlvTag.CAPTURE_SHARPENING_CORNER_BOOST })

        val autoState = ParamsCanonicalState.fromSdr(EditSettings().withCaptureSharpening(autoCs), isRaster = false)
        val autoFull = parseTlv(ParamsBinaryTlv.encodeFullSnapshot(autoState))
        val byTag = autoFull.records.associateBy { it.tag }
        assertEquals(expectedFlags, readU32(byTag.getValue(TlvTag.CAPTURE_SHARPENING_FLAGS).payload))
        assertEquals(0.80f, readF32(byTag.getValue(TlvTag.CAPTURE_SHARPENING_RADIUS).payload), 1e-6f)
        assertEquals(65f, readF32(byTag.getValue(TlvTag.CAPTURE_SHARPENING_THRESHOLD).payload), 1e-6f)
        assertEquals(5L, readU32(byTag.getValue(TlvTag.CAPTURE_SHARPENING_ITERATIONS).payload))
        assertEquals(0.30f, readF32(byTag.getValue(TlvTag.CAPTURE_SHARPENING_CORNER_BOOST).payload), 1e-6f)

        val tweakedState = ParamsCanonicalState.fromSdr(
            EditSettings().withCaptureSharpening(autoCs.copy(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.24f)),
            isRaster = false,
        )
        val patchBytes = requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(autoState, tweakedState))
        val patch = parseTlv(patchBytes)
        assertEquals(TlvOp.INCREMENTAL_PATCH.code, patch.modeFlags)
        assertEquals(
            setOf(TlvTag.CAPTURE_SHARPENING_FLAGS, TlvTag.CAPTURE_SHARPENING_RADIUS),
            patch.records.map { it.tag }.toSet(),
        )
        assertEquals(1.24f, readF32(patch.records.first { it.tag == TlvTag.CAPTURE_SHARPENING_RADIUS }.payload), 1e-6f)

        val cam = HDRCameraDevelopmentSettings()
        val hdrBase = ParamsCanonicalState.fromHdr(
            HDRSettings(cameraDevelopment = cam),
            isCameraRaw = true,
            camera = cam,
            cameraProcessingVersion = 4,
            cameraRawDetail = true,
            cameraCaptureSharpening = CaptureSharpeningSettings(),
        )
        val hdrAuto = ParamsCanonicalState.fromHdr(
            HDRSettings(cameraDevelopment = cam),
            isCameraRaw = true,
            camera = cam,
            cameraProcessingVersion = 4,
            cameraRawDetail = true,
            cameraCaptureSharpening = autoCs,
        )
        val hdrPatch = parseTlv(requireNotNull(ParamsBinaryTlv.encodeIncrementalPatch(hdrBase, hdrAuto)))
        val hdrTags = hdrPatch.records.map { it.tag }.toSet()
        assertTrue(TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_FLAGS in hdrTags)
        assertTrue(TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_THRESHOLD in hdrTags)
        assertTrue(TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_ITERATIONS in hdrTags)
        assertTrue(TlvTag.HDR_CAMDEV_CAPTURE_SHARPENING_CORNER_BOOST in hdrTags)
    }

    @Test
    fun editorRulesVisibilityProjectionAndResetSemantics() {
        val v4 = EditSettings(processing = ProcessingIdentity.V4)
        val v3 = EditSettings(processing = ProcessingIdentity.V3)
        assertTrue(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RAW, isX3f = false, v4, sourceSupportsRawDetail = true))
        assertTrue(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RAW, isX3f = false, v3, sourceSupportsRawDetail = true))
        assertFalse(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RAW, isX3f = false, v4, sourceSupportsRawDetail = false))
        assertFalse(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RASTER, isX3f = false, v4, sourceSupportsRawDetail = true))
        assertFalse(EditorAdjustmentRules.showsCaptureSharpeningCard(PhotoInputKind.RAW, isX3f = true, v4, sourceSupportsRawDetail = true))
        assertTrue(
            EditorAdjustmentRules.showsCaptureSharpeningCard(
                PhotoInputKind.RAW,
                isX3f = false,
                v4.withHDRMode(true, false, cameraRaw = true),
                sourceSupportsRawDetail = true,
                isCameraRawHDR = true,
            ),
        )
        assertFalse(
            EditorAdjustmentRules.showsCaptureSharpeningCard(
                PhotoInputKind.RAW,
                isX3f = false,
                v4.withHDRMode(true, true),
                sourceSupportsRawDetail = true,
                isCameraRawHDR = false,
            ),
        )

        assertEquals(AdjustmentGroup.CAPTURE_SHARPENING, AdjustmentGroup.forTool(37))
        val customCs = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.2f, iterations = 6)
        val base = EditSettings(exposure = 0.7f, sharpening = 0.4f)
        val draftValue = base.copy(exposure = -1.5f).withCaptureSharpening(customCs)
        val projected = AdjustmentGroup.CAPTURE_SHARPENING.project(draftValue, base, base)
        assertEquals(0.7f, projected.exposure, 1e-6f)
        assertEquals(customCs, projected.captureSharpening)

        val ctx = EditorResetContext(PhotoInputKind.RAW, EditSettings())
        val editedDetail = EditSettings(sharpening = 0.5f, denoise = DenoiseSettings(enabled = true, luma = 12f))
            .withCaptureSharpening(customCs)
        assertTrue(EditorAdjustmentRules.isModified(EditorResetScope.Tool(37), editedDetail, ctx))
        val afterToolReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(37), editedDetail, ctx) as EditorResetResult.Ready).candidate
        assertEquals(CaptureSharpeningSettings(), afterToolReset.captureSharpening)
        assertEquals(0.5f, afterToolReset.sharpening, 1e-6f)
        assertEquals(12f, afterToolReset.denoise.luma, 1e-6f)

        val afterDetailGroup = (EditorAdjustmentRules.prepareReset(EditorResetScope.Group(EditorAdjustmentGroup.DETAIL), editedDetail, ctx) as EditorResetResult.Ready).candidate
        assertEquals(CaptureSharpeningSettings(), afterDetailGroup.captureSharpening)
        assertEquals(0f, afterDetailGroup.sharpening, 1e-6f)
        assertEquals(DenoiseSettings(), afterDetailGroup.denoise)
    }

    @Test
    fun adjustmentTransferCapturesAppliesOnV4AndSafelySkipsV3AndRaster() {
        val rawCtx = AdjustmentTransferContext("photo-1", isRaw = true, cameraTemperature = 5200f, cameraTint = 2f)
        val rasterCtx = rawCtx.copy(identifier = "photo-raster", isRaw = false, cameraTemperature = null, cameraTint = null)
        val customCs = CaptureSharpeningSettings(
            enabled = true,
            radiusMode = CaptureSharpeningRadiusMode.MANUAL,
            radius = 1.18f,
            thresholdMode = CaptureSharpeningThresholdMode.MANUAL,
            threshold = 36f,
            iterations = 5,
            antiRinging = false,
            cornerBoost = 0.22f,
        )
        val source = EditSettings(exposure = 0.5f).withCaptureSharpening(customCs)

        val csOnly = AdjustmentTransfer.capture(
            AdjustmentScope.Custom(emptySet(), includeCaptureSharpening = true),
            source,
            rawCtx,
        )
        assertEquals(customCs, csOnly.captureSharpening)
        assertEquals(1, csOnly.transferItemCount(analogAvailable = true))
        val summary = AdjustmentSummary(csOnly)
        assertTrue(summary.hasCaptureSharpening)
        assertEquals(1, summary.count)

        val roundTripped = AdjustmentPayload.decode(csOnly.encode())
        assertEquals(customCs, roundTripped.captureSharpening)

        val appliedV4 = AdjustmentTransfer.prepare(roundTripped, EditSettings(processing = ProcessingIdentity.V4), rawCtx)
        assertEquals(customCs, appliedV4.captureSharpening)
        assertTrue(appliedV4.rawDetail)

        val appliedV3 = AdjustmentTransfer.prepare(roundTripped, EditSettings(processing = ProcessingIdentity.V3), rawCtx)
        assertEquals(ProcessingIdentity.V3, appliedV3.processing)
        assertTrue(appliedV3.captureSharpening.isLegacyV4Default())

        val appliedRaster = AdjustmentTransfer.prepare(roundTripped, EditSettings(processing = ProcessingIdentity.V4), rasterCtx)
        assertTrue(appliedRaster.captureSharpening.isLegacyV4Default())

        assertFalse(
            AdjustmentTransfer.sameAdjustments(
                EditSettings(processing = ProcessingIdentity.V4),
                EditSettings(processing = ProcessingIdentity.V4).withCaptureSharpening(customCs),
                isRaw = true,
            ),
        )
    }
}
