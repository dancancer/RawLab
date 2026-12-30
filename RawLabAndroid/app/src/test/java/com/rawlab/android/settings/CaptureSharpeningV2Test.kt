package com.rawlab.android.settings

import com.rawlab.android.adjustments.AdjustmentFailure
import com.rawlab.android.adjustments.AdjustmentField
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.adjustments.AdjustmentScope
import com.rawlab.android.adjustments.AdjustmentSource
import com.rawlab.android.adjustments.AdjustmentSummary
import com.rawlab.android.adjustments.AdjustmentTransfer
import com.rawlab.android.adjustments.AdjustmentTransferContext
import com.rawlab.android.adjustments.AdjustmentTransferException
import com.rawlab.android.adjustments.AdjustmentValue
import com.rawlab.android.adjustments.transferItemCount
import com.rawlab.android.editor.AdjustmentGroup
import com.rawlab.android.editor.EditorAdjustmentGroup
import com.rawlab.android.editor.EditorAdjustmentRules
import com.rawlab.android.editor.EditorResetContext
import com.rawlab.android.editor.EditorResetResult
import com.rawlab.android.editor.EditorResetScope
import com.rawlab.android.editor.InMemorySharedPreferences
import com.rawlab.android.editor.canTransferCaptureSharpening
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

        val baseSdr = validateWithPaths(EditSettings(exposureMode = 1).toCanonicalRecipeJson(outputFormat = ExportFormat.JPEG))
        assertTrue(baseSdr.getInt("schema_version") <= 18)
        assertFalse(baseSdr.has("raw_detail"))
        assertFalse(baseSdr.getJSONObject("edits").has("capture_sharpening"))

        val simpleOffSdr = validateWithPaths(EditSettings(exposureMode = 1, rawDetail = false).toCanonicalRecipeJson(outputFormat = ExportFormat.JPEG))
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
        val v27Sdr = validateWithPaths(EditSettings(exposureMode = 1).withCaptureSharpening(autoCs).toCanonicalRecipeJson(outputFormat = ExportFormat.JPEG))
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
        assertEquals(EditSettings().asNewRaw().denoise, afterDetailGroup.denoise)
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

    @Test
    fun transferOptInNeverLeaksIntoUncheckedScopesAndMatchesModifiedContract() {
        val autoDefault = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.AUTO)
        val customCs = CaptureSharpeningSettings(
            enabled = true,
            radiusMode = CaptureSharpeningRadiusMode.MANUAL,
            radius = 1.24f,
            thresholdMode = CaptureSharpeningThresholdMode.MANUAL,
            threshold = 30f,
            iterations = 5,
            antiRinging = false,
            cornerBoost = 0.15f,
        )
        val rawCtx = AdjustmentTransferContext(
            "photo-1",
            isRaw = true,
            cameraTemperature = 5200f,
            cameraTint = 2f,
            defaultCaptureSharpening = autoDefault,
        )
        val edited = EditSettings(exposure = 0.5f).withCaptureSharpening(customCs)

        assertNull(AdjustmentTransfer.capture(AdjustmentScope.All, edited, rawCtx).captureSharpening)
        assertNull(AdjustmentTransfer.capture(AdjustmentScope.Modified, edited, rawCtx).captureSharpening)
        assertNull(AdjustmentTransfer.capture(AdjustmentScope.Full(modifiedOnly = false, includeCaptureSharpening = false), edited, rawCtx).captureSharpening)
        assertNull(AdjustmentTransfer.capture(AdjustmentScope.Full(modifiedOnly = true, includeCaptureSharpening = false), edited, rawCtx).captureSharpening)
        assertNull(AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.EXPOSURE), includeCaptureSharpening = false), edited, rawCtx).captureSharpening)

        // Explicit opt-in with Full(All) captures even when equal to defaultCaptureSharpening.
        val atDefault = EditSettings(exposure = 0.5f).withCaptureSharpening(autoDefault)
        val fullAllOptIn = AdjustmentTransfer.capture(
            AdjustmentScope.Full(modifiedOnly = false, includeCaptureSharpening = true),
            atDefault,
            rawCtx,
        )
        assertEquals(autoDefault, fullAllOptIn.captureSharpening)

        // Explicit opt-in with Full(Modified) omits CS when equal to defaultCaptureSharpening, captures when modified.
        val modAtDefault = AdjustmentTransfer.capture(
            AdjustmentScope.Full(modifiedOnly = true, includeCaptureSharpening = true),
            atDefault,
            rawCtx,
        )
        assertNull(modAtDefault.captureSharpening)
        val modOnlyAtDefaultErr = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.capture(
                AdjustmentScope.Full(modifiedOnly = true, includeCaptureSharpening = true),
                EditSettings().asNewRaw().withCaptureSharpening(autoDefault),
                rawCtx,
            )
        }
        assertEquals(AdjustmentFailure.EMPTY_SCOPE, modOnlyAtDefaultErr.reason)

        val modEditedCsOnly = AdjustmentTransfer.capture(
            AdjustmentScope.Full(modifiedOnly = true, includeCaptureSharpening = true),
            EditSettings().asNewRaw().withCaptureSharpening(customCs),
            rawCtx,
        )
        assertEquals(customCs, modEditedCsOnly.captureSharpening)
        assertTrue(modEditedCsOnly.values.isEmpty())

        // Ineligible non-Bayer / ProRAW / raster / v3 sources never capture CS.
        for (ineligible in listOf(
            rawCtx.copy(supportsCaptureSharpening = false),
            rawCtx.copy(sourceIsProRAW = true, supportsCaptureSharpening = false),
            rawCtx.copy(isRaw = false, cameraTemperature = null, cameraTint = null, supportsCaptureSharpening = false),
        )) {
            val err = assertThrows(AdjustmentTransferException::class.java) {
                AdjustmentTransfer.capture(AdjustmentScope.Custom(emptySet(), includeCaptureSharpening = true), edited, ineligible)
            }
            assertEquals(AdjustmentFailure.EMPTY_SCOPE, err.reason)
        }
        val v3Err = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.capture(
                AdjustmentScope.Custom(emptySet(), includeCaptureSharpening = true),
                EditSettings(processing = ProcessingIdentity.V3),
                rawCtx,
            )
        }
        assertEquals(AdjustmentFailure.EMPTY_SCOPE, v3Err.reason)

        // HDR sources never leak CS into All/Modified and reject includeCaptureSharpening=true as INCOMPATIBLE.
        val hdrCtx = rawCtx.copy(sourceSupportsCameraHDR = true)
        val hdrCsOnly = EditSettings().withCaptureSharpening(customCs).withHDRMode(true, false, cameraRaw = true)
        assertEquals(
            AdjustmentFailure.EMPTY_SCOPE,
            assertThrows(AdjustmentTransferException::class.java) {
                AdjustmentTransfer.capture(AdjustmentScope.Modified, hdrCsOnly, hdrCtx)
            }.reason,
        )
        val hdrEdited = hdrCsOnly.copy(exposure = 0.5f).synchronizeHDR()
        assertNull(AdjustmentTransfer.capture(AdjustmentScope.All, hdrEdited, hdrCtx).captureSharpening)
        assertNull(AdjustmentTransfer.capture(AdjustmentScope.Modified, hdrEdited, hdrCtx).captureSharpening)
        val hdrOptInErr = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentTransfer.capture(
                AdjustmentScope.Full(modifiedOnly = false, includeCaptureSharpening = true),
                hdrEdited,
                hdrCtx,
            )
        }
        assertEquals(AdjustmentFailure.INCOMPATIBLE, hdrOptInErr.reason)
        assertEquals("capture_sharpening", hdrOptInErr.field)
    }

    @Test
    fun transferUiGateAndPayloadValidationEnforceCaptureSharpeningEligibility() {
        assertTrue(canTransferCaptureSharpening(isHDREditing = false, isRaw = true, isX3f = false, supportsRawDetail = true, processingVersion = 4))
        assertFalse(canTransferCaptureSharpening(isHDREditing = true, isRaw = true, isX3f = false, supportsRawDetail = true, processingVersion = 4))
        assertFalse(canTransferCaptureSharpening(isHDREditing = false, isRaw = false, isX3f = false, supportsRawDetail = true, processingVersion = 4))
        assertFalse(canTransferCaptureSharpening(isHDREditing = false, isRaw = true, isX3f = true, supportsRawDetail = true, processingVersion = 4))
        assertFalse(canTransferCaptureSharpening(isHDREditing = false, isRaw = true, isX3f = false, supportsRawDetail = false, processingVersion = 4))
        assertFalse(canTransferCaptureSharpening(isHDREditing = false, isRaw = true, isX3f = false, supportsRawDetail = true, processingVersion = 3))
        assertFalse(canTransferCaptureSharpening(isHDREditing = false, isRaw = true, isX3f = false, supportsRawDetail = true, processingVersion = 4, isProRAW = true))

        val validCs = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.1f)
        val validPayload = AdjustmentPayload(
            source = AdjustmentSource("raw-v4", isRaw = true, processingVersion = 4),
            values = mapOf(AdjustmentField.EXPOSURE to AdjustmentValue.Number(0.25)),
            captureSharpening = validCs,
        )
        assertEquals(validCs, AdjustmentPayload.decode(validPayload.encode()).captureSharpening)

        // Reject HDR source with captureSharpening.
        val hdrErr = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentPayload(
                source = AdjustmentSource("hdr", isRaw = false, processingVersion = 4, hdrProcessingVersion = 9),
                values = mapOf(AdjustmentField.EXPOSURE to AdjustmentValue.Number(0.25)),
                captureSharpening = validCs,
            )
        }
        assertEquals(AdjustmentFailure.INVALID_PAYLOAD, hdrErr.reason)
        assertEquals("capture_sharpening", hdrErr.field)

        // Reject non-RAW SDR source with captureSharpening.
        val rasterErr = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentPayload(
                source = AdjustmentSource("jpg", isRaw = false, processingVersion = 4),
                values = mapOf(AdjustmentField.EXPOSURE to AdjustmentValue.Number(0.25)),
                captureSharpening = validCs,
            )
        }
        assertEquals(AdjustmentFailure.INVALID_PAYLOAD, rasterErr.reason)

        // Reject v3 RAW source with captureSharpening (both direct and via decode).
        val v3Err = assertThrows(AdjustmentTransferException::class.java) {
            AdjustmentPayload(
                source = AdjustmentSource("raw-v3", isRaw = true, processingVersion = 3),
                values = mapOf(AdjustmentField.EXPOSURE to AdjustmentValue.Number(0.25)),
                captureSharpening = validCs,
            )
        }
        assertEquals(AdjustmentFailure.INVALID_PAYLOAD, v3Err.reason)
        val v3Json = validPayload.encode().replace("\"processing_version\":4", "\"processing_version\":3")
        assertEquals(
            AdjustmentFailure.INVALID_PAYLOAD,
            assertThrows(AdjustmentTransferException::class.java) { AdjustmentPayload.decode(v3Json) }.reason,
        )
        val rasterJson = validPayload.encode().replace("\"is_raw\":true", "\"is_raw\":false")
        assertEquals(
            AdjustmentFailure.INVALID_PAYLOAD,
            assertThrows(AdjustmentTransferException::class.java) { AdjustmentPayload.decode(rasterJson) }.reason,
        )
    }

    @Test
    fun hdrResetExcludesProRawAndX3fFromCaptureSharpeningReset() {
        val customCs = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.MANUAL, radius = 1.22f, iterations = 6)
        val autoDefault = CaptureSharpeningSettings(radiusMode = CaptureSharpeningRadiusMode.AUTO)
        val defaultEdits = EditSettings().withCaptureSharpening(autoDefault)

        // Ordinary Bayer camera RAW HDR resets CS.
        val bayerHdr = EditSettings(exposure = 0.7f).withCaptureSharpening(customCs).withHDRMode(true, false, cameraRaw = true)
        val bayerCtx = EditorResetContext(PhotoInputKind.RAW, defaultEdits, isX3f = false, isProRAW = false, isCameraRawHDR = true)
        assertTrue(EditorAdjustmentRules.isModified(EditorResetScope.Tool(37), bayerHdr, bayerCtx))
        val bayerToolReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(37), bayerHdr, bayerCtx) as EditorResetResult.Ready).candidate
        assertEquals(autoDefault, bayerToolReset.captureSharpening)
        val bayerAllReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.All, bayerHdr, bayerCtx) as EditorResetResult.Ready).candidate
        assertEquals(autoDefault, bayerAllReset.captureSharpening)

        // ProRAW HDR excludes CS from reset (both via explicit isProRAW=true AND via proRAWDecodeVersion alone).
        val proRawHdr = EditSettings(exposure = 0.7f).withCaptureSharpening(customCs).withHDRMode(true, false, cameraRaw = true, proRAW = true)
        for (ctx in listOf(
            EditorResetContext(PhotoInputKind.RAW, defaultEdits, isProRAW = true),
            EditorResetContext(PhotoInputKind.RAW, defaultEdits),
        )) {
            assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.Tool(37), proRawHdr, ctx))
            assertTrue(EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(37), proRawHdr, ctx) is EditorResetResult.NoChange)
            val detailEdited = proRawHdr.withEditingSharpening(0.4f)
            val detailReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.Group(EditorAdjustmentGroup.DETAIL), detailEdited, ctx) as EditorResetResult.Ready).candidate
            assertEquals(customCs, detailReset.captureSharpening)
            assertEquals(0f, detailReset.editingSharpening, 1e-6f)
            val allReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.All, detailEdited, ctx) as EditorResetResult.Ready).candidate
            assertEquals(customCs, allReset.captureSharpening)
            assertEquals(0f, allReset.exposure, 1e-6f)
        }

        // X3F HDR excludes CS from reset.
        val x3fHdrCsOnly = EditSettings().withCaptureSharpening(customCs).withHDRMode(true, false, cameraRaw = true)
        val x3fCtx = EditorResetContext(PhotoInputKind.RAW, defaultEdits, isX3f = true)
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.Tool(37), x3fHdrCsOnly, x3fCtx))
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.All, x3fHdrCsOnly, x3fCtx))
        assertTrue(EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(37), x3fHdrCsOnly, x3fCtx) is EditorResetResult.NoChange)
        val x3fHdr = x3fHdrCsOnly.copy(exposure = 0.7f).synchronizeHDR()
        val x3fDetailReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.Group(EditorAdjustmentGroup.DETAIL), x3fHdr.withEditingSharpening(0.3f), x3fCtx) as EditorResetResult.Ready).candidate
        assertEquals(customCs, x3fDetailReset.captureSharpening)
        val x3fAllReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.All, x3fHdr, x3fCtx) as EditorResetResult.Ready).candidate
        assertEquals(customCs, x3fAllReset.captureSharpening)
        assertEquals(0f, x3fAllReset.exposure, 1e-6f)
    }

    @Test
    fun newRawDefaultColorNoiseBaselineResetTransferAndLegacyRoundtrip() {
        val legacyOff = DenoiseSettings(enabled = false, luma = 0f, chroma = 46f, coarse = 50f)
        val expectedV5Raw = DenoiseSettings(enabled = true, luma = 0f, chroma = 10f, coarse = 0f)
        assertEquals(legacyOff, DenoiseSettings())
        assertEquals(expectedV5Raw, DenoiseSettings.newRawDefault(waveletAvailable = true))
        assertEquals(legacyOff, DenoiseSettings.newRawDefault(waveletAvailable = false))

        // Version 1..4 NEVER get default wavelet denoise.
        for (v in listOf(1, 2, 3, 4)) {
            assertEquals(legacyOff, DenoiseSettings.baseline(v, PhotoInputKind.RAW, isX3f = false, isHDREditing = false, waveletAvailable = true))
        }
        val v5RawDefaults = sourceDefaultSettings(false, inputKind = PhotoInputKind.RAW, isX3f = false, waveletAvailable = true)
        assertEquals(5, v5RawDefaults.processing.version)
        assertEquals(expectedV5Raw, v5RawDefaults.denoise)
        val v4RawDefaults = v5RawDefaults.copy(processing = ProcessingIdentity(version = 4), denoise = legacyOff)

        // Version 5 ordinary SDR RAW gets (true, 0, 10, 0); JPG/TIFF/X3F/HDR/unavailable stay off.
        assertEquals(expectedV5Raw, DenoiseSettings.baseline(5, PhotoInputKind.RAW, isX3f = false, isHDREditing = false, waveletAvailable = true))
        assertEquals(legacyOff, DenoiseSettings.baseline(5, PhotoInputKind.RASTER, isX3f = false, isHDREditing = false, waveletAvailable = true))
        assertEquals(legacyOff, DenoiseSettings.baseline(5, PhotoInputKind.RAW, isX3f = true, isHDREditing = false, waveletAvailable = true))
        assertEquals(legacyOff, DenoiseSettings.baseline(5, PhotoInputKind.RAW, isX3f = false, isHDREditing = true, waveletAvailable = true))
        assertEquals(legacyOff, DenoiseSettings.baseline(5, PhotoInputKind.RAW, isX3f = false, isHDREditing = false, waveletAvailable = false))

        // Old v4 record decodes OFF and round-trips unchanged; untouched v4 RAW is not edited.
        val legacyEncoded = StructuredSettingsCodec.encode(v4RawDefaults.copy(exposure = 0.5f), "photo_edit")
        val legacyDecoded = StructuredSettingsCodec.decode(legacyEncoded, "photo_edit")
        assertEquals(legacyOff, legacyDecoded.denoise)
        assertEquals(legacyEncoded, StructuredSettingsCodec.encode(legacyDecoded, "photo_edit"))

        // Untouched v5 RAW is NOT modified (no edit badge, no record written on open).
        val rawCtx = EditorResetContext(PhotoInputKind.RAW, v4RawDefaults)
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.All, v5RawDefaults, rawCtx))
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.Group(EditorAdjustmentGroup.DETAIL), v5RawDefaults, rawCtx))
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.Tool(11), v5RawDefaults, rawCtx))
        assertFalse(com.rawlab.android.photo.EditedPhotoPreviewKey.isEdited(v5RawDefaults, PhotoInputKind.RAW, isX3f = false))
        assertTrue(EditorAdjustmentRules.prepareReset(EditorResetScope.All, v5RawDefaults, rawCtx) is EditorResetResult.NoChange)

        // Select "detail" preset then turn OFF -> exact struct default (false, 0, 46, 50) on v5:
        // must be marked edited (editor & library), persist all 4 fields, reopen OFF, survive exposure->0,
        // reset to (true, 0, 10, 0), and copy OFF in modified transfer.
        val v5DetailThenOff = v5RawDefaults.copy(denoise = v5RawDefaults.denoise.withPreset(DenoisePreset.DETAIL).copy(enabled = false))
        assertEquals(legacyOff, v5DetailThenOff.denoise)
        assertTrue(EditorAdjustmentRules.isModified(EditorResetScope.Tool(11), v5DetailThenOff, rawCtx))
        assertTrue(EditorAdjustmentRules.isModified(EditorResetScope.All, v5DetailThenOff, rawCtx))
        assertTrue(com.rawlab.android.photo.EditedPhotoPreviewKey.isEdited(v5DetailThenOff, PhotoInputKind.RAW, isX3f = false))

        // Drag exposure and back to 0: still marked edited (record kept).
        val afterExpZero = v5DetailThenOff.copy(exposure = 0.5f).copy(exposure = 0f)
        assertTrue(EditorAdjustmentRules.isModified(EditorResetScope.All, afterExpZero, rawCtx))
        assertTrue(com.rawlab.android.photo.EditedPhotoPreviewKey.isEdited(afterExpZero, PhotoInputKind.RAW, isX3f = false))

        // Canonical record JSON on v5 writes all 4 wavelet fields even when OFF; missing key still reads as OFF.
        val v5Canonical = CanonicalStateCodec.encodeRecordJson(v5DetailThenOff)
        val v5StateObj = org.json.JSONObject(v5Canonical).getJSONObject("state")
        val wavObj = v5StateObj.getJSONObject("settings").getJSONObject("waveletNoiseReduction")
        assertFalse(wavObj.getBoolean("enabled"))
        assertEquals(0.0, wavObj.getDouble("luma"), 1e-6)
        assertEquals(46.0, wavObj.getDouble("chroma"), 1e-6)
        assertEquals(50.0, wavObj.getDouble("coarse"), 1e-6)
        assertEquals(legacyOff, CanonicalStateCodec.decodeStateJson(v5StateObj).denoise)
        v5StateObj.getJSONObject("settings").remove("waveletNoiseReduction")
        assertEquals(legacyOff, CanonicalStateCodec.decodeStateJson(v5StateObj).denoise)

        // Reset (tool, detail group, all) on v5 restores (true, 0, 10, 0).
        val resetTool = (EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(11), v5DetailThenOff, rawCtx) as EditorResetResult.Ready).candidate
        assertEquals(expectedV5Raw, resetTool.denoise)
        val resetGroup = (EditorAdjustmentRules.prepareReset(EditorResetScope.Group(EditorAdjustmentGroup.DETAIL), v5DetailThenOff, rawCtx) as EditorResetResult.Ready).candidate
        assertEquals(expectedV5Raw, resetGroup.denoise)
        val resetAll = (EditorAdjustmentRules.prepareReset(EditorResetScope.All, v5DetailThenOff.copy(exposure = 0.4f), rawCtx) as EditorResetResult.Ready).candidate
        assertEquals(expectedV5Raw, resetAll.denoise)
        assertEquals(0f, resetAll.exposure, 1e-6f)
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.All, resetAll, rawCtx))

        // v4 -> v5 upgrade keeps existing OFF value; subsequent reset goes to v5 baseline; switching back to v4 uses legacyOff.
        val upgraded = v4RawDefaults.copy(processing = ProcessingIdentity(version = 5))
        assertEquals(legacyOff, upgraded.denoise)
        assertTrue(EditorAdjustmentRules.isModified(EditorResetScope.Tool(11), upgraded, rawCtx))
        val afterUpgradeReset = (EditorAdjustmentRules.prepareReset(EditorResetScope.Tool(11), upgraded, rawCtx) as EditorResetResult.Ready).candidate
        assertEquals(expectedV5Raw, afterUpgradeReset.denoise)
        val backToV4 = upgraded.copy(processing = ProcessingIdentity(version = 4))
        assertFalse(EditorAdjustmentRules.isModified(EditorResetScope.Tool(11), backToV4, rawCtx))

        // Transfer: modified capture from v5 exposure-only RAW omits baseline wavelet; modified capture from v5 OFF RAW includes OFF.
        val rawTransferCtx = AdjustmentTransferContext("raw-1", isRaw = true, cameraTemperature = 5200f, cameraTint = 2f)
        val expPayload = AdjustmentTransfer.capture(AdjustmentScope.Modified, v5RawDefaults.copy(exposure = 0.5f), rawTransferCtx)
        assertEquals(null, expPayload[AdjustmentField.WAVELET_DENOISE])
        val pastedExp = AdjustmentTransfer.prepare(expPayload, v5RawDefaults, rawTransferCtx)
        assertEquals(expectedV5Raw, pastedExp.denoise)
        assertEquals(0.5f, pastedExp.exposure, 1e-6f)

        val offPayload = AdjustmentTransfer.capture(AdjustmentScope.Modified, v5DetailThenOff, rawTransferCtx)
        assertTrue(offPayload[AdjustmentField.WAVELET_DENOISE] != null)
        val pastedOff = AdjustmentTransfer.prepare(offPayload, v5RawDefaults, rawTransferCtx)
        assertEquals(legacyOff, pastedOff.denoise)
    }

    @Test
    fun lightDenoiseDisplayPresetWireCustomAndSummary() {
        val spec = com.rawlab.android.adjustments.AdjustmentFieldSpec.SubFields.WaveletDenoise
        val light = DenoiseSettings().withDisplayPreset(DenoiseDisplayPreset.LIGHT)
        assertTrue(light.enabled)
        assertEquals(spec.newRawDefaultLuma.toFloat(), light.luma, 1e-6f)
        assertEquals(spec.newRawDefaultChroma.toFloat(), light.chroma, 1e-6f)
        assertEquals(spec.newRawDefaultCoarse.toFloat(), light.coarse, 1e-6f)
        assertEquals(DenoiseDisplayPreset.LIGHT, light.displayPreset)
        assertEquals(DenoisePreset.CUSTOM, light.preset)

        // Serialized record and transfer payload keep wire preset = "custom"; reopened still displays LIGHT.
        val lightSettings = EditSettings(denoise = light)
        val encoded = CanonicalStateCodec.encodeRecordJson(lightSettings)
        val stateObj = org.json.JSONObject(encoded).getJSONObject("state")
        val reopened = CanonicalStateCodec.decodeStateJson(stateObj)
        assertEquals(DenoisePreset.CUSTOM, reopened.denoise.preset)
        assertEquals(DenoiseDisplayPreset.LIGHT, reopened.denoise.displayPreset)

        val ctx = AdjustmentTransferContext("raw-light", isRaw = true, cameraTemperature = 5200f, cameraTint = 0f)
        val payload = AdjustmentTransfer.capture(AdjustmentScope.Custom(setOf(AdjustmentField.WAVELET_DENOISE)), lightSettings, ctx)
        assertEquals("custom", payload[AdjustmentField.WAVELET_DENOISE]?.objectValue?.get("preset")?.text)
        val pasted = AdjustmentTransfer.prepare(payload, EditSettings(), ctx)
        assertEquals(DenoiseDisplayPreset.LIGHT, pasted.denoise.displayPreset)

        val summary = AdjustmentSummary(payload, java.util.Locale.SIMPLIFIED_CHINESE) { it }
        val wavText = summary.valueText(AdjustmentField.WAVELET_DENOISE)
        assertTrue("Expected 轻微 in summary, got: $wavText", wavText.endsWith("轻微"))

        // Tweaking any slider turns displayPreset into CUSTOM; DETAIL and CLEAN remain unchanged.
        assertEquals(DenoiseDisplayPreset.CUSTOM, light.copy(luma = 1f).displayPreset)
        assertEquals(DenoiseDisplayPreset.CUSTOM, light.copy(chroma = 11f).displayPreset)
        assertEquals(DenoiseDisplayPreset.CUSTOM, light.copy(coarse = 1f).displayPreset)

        val detail = DenoiseSettings().withDisplayPreset(DenoiseDisplayPreset.DETAIL)
        assertEquals(DenoiseDisplayPreset.DETAIL, detail.displayPreset)
        assertEquals(DenoisePreset.DETAIL, detail.preset)
        val clean = DenoiseSettings().withDisplayPreset(DenoiseDisplayPreset.CLEAN)
        assertEquals(DenoiseDisplayPreset.CLEAN, clean.displayPreset)
        assertEquals(DenoisePreset.CLEAN, clean.preset)
    }
}
