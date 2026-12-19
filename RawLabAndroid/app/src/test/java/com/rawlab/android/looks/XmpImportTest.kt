package com.rawlab.android.looks

import com.rawlab.android.adjustments.AdjustmentField
import com.rawlab.android.engine.LUTColorContractException
import com.rawlab.android.engine.LookFormat
import com.rawlab.android.engine.LookValidation
import com.rawlab.android.presets.AdjustmentPresetStore
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import java.util.zip.Deflater
import kotlin.math.roundToInt

class XmpImportTest {
    @get:Rule
    val temp = TemporaryFolder()

    @Test
    fun inspectParametricXmpMapsInvertedHighlightsRawWbAndSkippedTags() {
        val xmp = wrapXmp(
            """
            crs:Version="16.2"
            crs:ProcessVersion="15.4"
            crs:Name="Portra Warm"
            crs:Exposure2012="+0.75"
            crs:Contrast2012="25"
            crs:Highlights2012="-80"
            crs:Shadows2012="40"
            crs:WhiteBalance="Custom"
            crs:Temperature="5800"
            crs:Tint="-12"
            crs:CameraProfile="Adobe Color"
            crs:UnknownFutureTag="42"
            """.trimIndent(),
        )

        val result = XmpImport.inspectBytes(xmp.toByteArray(Charsets.UTF_8), "Portra.xmp")
        assertEquals(XmpImportKind.PARAMETRIC_PRESET, result.report.kind)
        assertEquals("Portra Warm", result.displayName)
        assertFalse(result.report.sidecarWritten)

        val payload = requireNotNull(result.report.presetPayload)
        assertTrue(payload.source.isRaw)
        assertEquals(0.75, payload[AdjustmentField.EXPOSURE]!!.number!!, 1e-6)
        assertEquals(1.25, payload[AdjustmentField.CONTRAST]!!.number!!, 1e-6)
        // Adobe Highlights -80 (recover) -> RawLab protocol +0.8 (inverted sign).
        assertEquals(0.8, payload[AdjustmentField.HIGHLIGHTS]!!.number!!, 1e-6)
        assertEquals(0.4, payload[AdjustmentField.SHADOWS]!!.number!!, 1e-6)
        assertEquals("temperature", payload[AdjustmentField.WHITE_BALANCE_MODE]?.text)
        assertEquals(5800.0, payload[AdjustmentField.TEMPERATURE]!!.number!!, 1e-6)
        assertEquals(-12.0, payload[AdjustmentField.TINT]!!.number!!, 1e-6)

        assertTrue(result.report.hasRawOnlyWhiteBalance)
        assertTrue(result.report.warningItems.any { it.code == "raw_only_white_balance" })
        assertEquals(
            listOf(XmpWarningItem("raw_only_white_balance").localizedMessage()),
            result.report.localizedWarnings,
        )
        assertTrue(result.report.skippedItems.any { it.key == "crs:CameraProfile" && it.reason == "unsupported_adobe_camera_profile" })
        assertTrue(result.report.skippedItems.any { it.key == "crs:UnknownFutureTag" && it.reason == "unsupported_xmp_tag" })
        assertTrue(result.report.skippedItems.all { it.localizedReason().isNotBlank() })

        // Positive Adobe Highlights +60 -> RawLab protocol -0.6.
        val positiveHighlights = wrapXmp(
            """
            crs:ProcessVersion="15.4"
            crs:Highlights2012="+60"
            """.trimIndent(),
        )
        val posResult = XmpImport.inspectBytes(positiveHighlights.toByteArray(Charsets.UTF_8), "Positive.xmp")
        assertEquals(-0.6, posResult.report.presetPayload!![AdjustmentField.HIGHLIGHTS]!!.number!!, 1e-6)
        assertFalse(posResult.report.presetPayload!!.source.isRaw)
    }

    @Test
    fun rejectsXxeDoctypeEntityAndOversizedInputs() {
        val xxe = """
            <?xml version="1.0" encoding="UTF-8"?>
            <!DOCTYPE foo [
              <!ENTITY xxe SYSTEM "file:///etc/passwd">
            ]>
            <x:xmpmeta xmlns:x="adobe:ns:meta/">
             <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
              <rdf:Description rdf:about="" xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/" crs:Exposure2012="0.5"/>
             </rdf:RDF>
            </x:xmpmeta>
        """.trimIndent()

        val err = assertThrows(XmpImportException::class.java) {
            XmpImport.inspectBytes(xxe.toByteArray(Charsets.UTF_8), "evil.xmp")
        }
        assertTrue(err.error is XmpImportError.SecurityLimit)
        assertEquals("xml_doctype_rejected", (err.error as XmpImportError.SecurityLimit).code)

        val emptyErr = assertThrows(XmpImportException::class.java) {
            XmpImport.inspectBytes(ByteArray(0), "empty.xmp")
        }
        assertTrue(emptyErr.error is XmpImportError.InvalidXml)

        val oversized = ByteArray(XmpImport.MAX_XMP_BYTES + 1) { ' '.code.toByte() }
        val sizeErr = assertThrows(XmpImportException::class.java) {
            XmpImport.readBoundedBytes(ByteArrayInputStream(oversized))
        }
        assertTrue(sizeErr.error is XmpImportError.SecurityLimit)
        assertEquals("xmp_too_large", (sizeErr.error as XmpImportError.SecurityLimit).code)
    }

    @Test
    fun extractsDcTitleFallbackWhenCrsNameMissing() {
        val xmp = """
            <x:xmpmeta xmlns:x="adobe:ns:meta/">
             <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
              <rdf:Description rdf:about=""
               xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
               xmlns:dc="http://purl.org/dc/elements/1.1/"
               crs:ProcessVersion="15.4"
               crs:Exposure2012="0.25">
               <dc:title>
                <rdf:Alt>
                 <rdf:li xml:lang="fr">Titre Français</rdf:li>
                 <rdf:li xml:lang="x-default">Fallback Title</rdf:li>
                </rdf:Alt>
               </dc:title>
              </rdf:Description>
             </rdf:RDF>
            </x:xmpmeta>
        """.trimIndent()

        val result = XmpImport.inspectBytes(xmp.toByteArray(Charsets.UTF_8), "stem-ignored.xmp")
        assertEquals("Fallback Title", result.report.dcTitle)
        assertEquals("Fallback Title", result.dcTitle)
        assertEquals("Fallback Title", result.displayName)
        assertEquals("Fallback Title", result.report.resolvedDisplayName(sourceName = "stem-ignored.xmp"))
    }

    @Test
    fun warningLocalizationUsesStructuredCodesAndFallsBackGracefully() {
        val cases = listOf(
            "raw_only_white_balance" to
                "Contains RAW-only white balance (Temperature/Tint), which cannot be applied to raster photos such as JPEG, PNG, or TIFF.",
            "tone_curve_adjusted_approximate" to
                "Tone curve was approximately adjusted (resampled to 33 points or clamped for monotonicity).",
            "enhanced_profile_companion_parameters" to
                "Companion slider parameters (crs:Parameters) inside the Enhanced Profile are not baked into the standalone LUT.",
        )
        for ((code, expected) in cases) {
            assertEquals(expected, XmpWarningItem(code, "ignored English detail").localizedMessage())
        }
        assertEquals("Fallback detail", XmpWarningItem("future_warning", "Fallback detail").localizedMessage())
        assertEquals("future_warning", XmpWarningItem("future_warning", "").localizedMessage())

        val decoded = XmpImportReport.decode(
            """
            {
              "schema": "rawlab.xmp_import.v1",
              "kind": "parametric_preset",
              "kind_code": 2,
              "dc_title": "Decoded DC Title",
              "warnings": ["raw english fallback"],
              "warning_items": [
                {"code": "tone_curve_adjusted_approximate", "detail": "ignored"},
                {"code": "future_warning", "detail": "Future fallback"}
              ]
            }
            """.trimIndent(),
        )
        assertEquals("Decoded DC Title", decoded.dcTitle)
        assertEquals("Decoded DC Title", decoded.resolvedDisplayName(sourceName = "Stem.xmp"))
        assertEquals(
            listOf(
                "Tone curve was approximately adjusted (resampled to 33 points or clamped for monotonicity).",
                "Future fallback",
            ),
            decoded.localizedWarnings,
        )

        val legacy = XmpImportReport.decode(
            """
            {
              "schema": "rawlab.xmp_import.v1",
              "kind": "parametric_preset",
              "kind_code": 2,
              "warnings": ["RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target"]
            }
            """.trimIndent(),
        )
        assertNull(legacy.dcTitle)
        assertTrue(legacy.warningItems.isEmpty())
        assertEquals(
            listOf("RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target"),
            legacy.localizedWarnings,
        )
    }

    @Test
    fun enhancedProfileConvertsToApproximateBaseCubeAndPersistsCompatibilityMode8() {
        val tableId = "0123456789ABCDEF0123456789ABCDEF"
        val z85Table = encodeCompressedBigTable(buildIdentityRgbTableBytes(divisions = 2))
        val xmp = """
            <x:xmpmeta xmlns:x="adobe:ns:meta/">
             <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
              <rdf:Description rdf:about=""
               xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
               crs:PresetType="Look"
               crs:Name="Film Chrome"
               crs:SupportsAmount="True"
               crs:Amount="1.0">
               <crs:Look>
                <rdf:Description
                 crs:Name="Film Chrome"
                 crs:RGBTable="$tableId"
                 crs:Table_$tableId="$z85Table"/>
               </crs:Look>
              </rdf:Description>
             </rdf:RDF>
            </x:xmpmeta>
        """.trimIndent()

        val sourceDir = temp.newFolder("xmp-source")
        val sourceFile = File(sourceDir, "film-chrome.xmp")
        sourceFile.writeText(xmp, Charsets.UTF_8)
        val initialSha = sha256Hex(sourceFile.readBytes())
        val initialMtime = sourceFile.lastModified()

        val inspection = XmpImport.inspectFile(sourceFile)
        assertEquals(XmpImportKind.ENHANCED_PROFILE, inspection.report.kind)
        assertTrue(inspection.report.hasRgbTable)
        assertEquals(8, inspection.report.cubeContractState)
        assertNull(inspection.report.presetPayload)

        val conversion = XmpImport.convertEnhancedProfileFile(sourceFile)
        assertEquals("Film Chrome", conversion.displayName)
        val cubeText = conversion.cubeData.toString(Charsets.UTF_8)
        assertTrue(cubeText.contains("LUT_3D_SIZE"))
        assertTrue(cubeText.contains("#RawLabCompatibility:"))
        assertTrue(cubeText.contains("\"base_rendering\":\"rawlab-neutral-v1\""))

        val libraryDir = temp.newFolder("looks-lib")
        val approximateValidator = LookValidator { file ->
            val content = file.readText(Charsets.UTF_8)
            assertTrue(content.contains("#RawLabCompatibility:"))
            LookValidation(LookFormat.CUBE, 0, 8)
        }
        val library = LookLibrary(libraryDir, approximateValidator)

        // Existing guard for raw .cube files carrying #RawLabCompatibility: remains enforced.
        assertThrows(LUTColorContractException::class.java) {
            library.importLook(conversion.cubeData.inputStream(), "unconfirmed.cube")
        }

        val imported = library.importEnhancedProfileXmp(sourceFile, conversion, confirmed = true)
        assertEquals("Film Chrome", imported.name)
        assertEquals(LookFormat.CUBE, imported.format)
        assertEquals(8, imported.compatibilityMode)
        assertTrue(imported.appearanceUnverified)

        val reloaded = LookLibrary(libraryDir, approximateValidator).list().single()
        assertEquals(imported.id, reloaded.id)
        assertEquals("Film Chrome", reloaded.name)
        assertEquals(8, reloaded.compatibilityMode)
        assertTrue(reloaded.appearanceUnverified)

        // EditorState & LookBrowser preserve compatibilityMode=8 and appearanceUnverified.
        val loadedEntries = LookLibraryEntries.load(LookLibrary(libraryDir, approximateValidator))
        val editorState = com.rawlab.android.editor.EditorStateReducer.looksLoaded(
            com.rawlab.android.editor.EditorState(),
            loadedEntries,
        )
        val choice = editorState.looks.single { it.id == imported.id }
        assertEquals(8, choice.compatibilityMode)
        assertTrue(choice.appearanceUnverified)
        val browsed = browseLooks(editorState.looks, emptyList(), LookBrowserCategory.CUSTOM, "", emptyList())
        assertEquals(listOf(imported.id), browsed.map { it.look.id })
        assertEquals(8, browsed.single().look.compatibilityMode)

        // Zero-sidecar invariant: source .xmp and its directory remain untouched.
        assertEquals(listOf("film-chrome.xmp"), sourceDir.listFiles()!!.map { it.name })
        assertEquals(initialSha, sha256Hex(sourceFile.readBytes()))
        assertEquals(initialMtime, sourceFile.lastModified())
    }

    @Test
    fun parametricPresetSavesToSqliteWithoutWritingSidecars() {
        val sourceDir = temp.newFolder("preset-source")
        val sourceFile = File(sourceDir, "warm-portra.xmp")
        sourceFile.writeText(
            wrapXmp(
                """
                crs:ProcessVersion="15.4"
                crs:Name="Warm Portra"
                crs:Highlights2012="-50"
                crs:Clarity2012="15"
                """.trimIndent(),
            ),
            Charsets.UTF_8,
        )
        val initialSha = sha256Hex(sourceFile.readBytes())

        val inspection = XmpImport.inspectFile(sourceFile)
        val payload = requireNotNull(inspection.report.presetPayload)
        val presetDir = temp.newFolder("presets")
        val store = AdjustmentPresetStore(presetDir)
        val created = store.create(inspection.displayName, payload)

        assertEquals("Warm Portra", created.name)
        val reloaded = AdjustmentPresetStore(presetDir).list().single()
        assertEquals(0.5, reloaded.payload[AdjustmentField.HIGHLIGHTS]!!.number!!, 1e-6)
        assertEquals(15.0, reloaded.payload[AdjustmentField.CLARITY]!!.number!!, 1e-6)

        // Zero-sidecar invariant.
        assertEquals(listOf("warm-portra.xmp"), sourceDir.listFiles()!!.map { it.name })
        assertEquals(initialSha, sha256Hex(sourceFile.readBytes()))
    }

    @Test
    fun emptyOrCameraProfileOnlyXmpCannotConvertToEnhancedProfileOrPreset() {
        val noOp = wrapXmp("""crs:CameraProfile="Adobe Standard"""")
        val inspection = XmpImport.inspectBytes(noOp.toByteArray(Charsets.UTF_8), "noop.xmp")
        assertEquals(XmpImportKind.PARAMETRIC_PRESET, inspection.report.kind)
        assertNull(inspection.report.presetPayload)

        val err = assertThrows(XmpImportException::class.java) {
            XmpImport.convertEnhancedProfileBytes(noOp.toByteArray(Charsets.UTF_8), "noop.xmp")
        }
        assertEquals(XmpImportError.NotEnhancedProfile, err.error)
    }

    private fun wrapXmp(attrsAndChildren: String): String =
        """
        <x:xmpmeta xmlns:x="adobe:ns:meta/">
         <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
          <rdf:Description rdf:about="" xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
           $attrsAndChildren>
          </rdf:Description>
         </rdf:RDF>
        </x:xmpmeta>
        """.trimIndent()

    private fun buildIdentityRgbTableBytes(divisions: Int): ByteArray {
        val buf = ByteBuffer.allocate(4096).order(ByteOrder.LITTLE_ENDIAN)
        buf.putInt(1) // btt_RGBTable
        buf.putInt(1) // version 1
        buf.putInt(3) // 3D
        buf.putInt(divisions)
        val count = divisions * divisions * divisions
        for (i in 0 until count) {
            buf.putShort(0)
            buf.putShort(0)
            buf.putShort(0)
        }
        buf.putInt(0) // primaries_sRGB
        buf.putInt(1) // gamma_sRGB
        buf.putInt(0) // gamut
        buf.putDouble(0.0)
        buf.putDouble(2.0)
        buf.putInt(0)
        return buf.array().copyOf(buf.position())
    }

    private fun encodeCompressedBigTable(raw: ByteArray): String {
        val deflater = Deflater(Deflater.BEST_SPEED)
        deflater.setInput(raw)
        deflater.finish()
        val out = ByteArrayOutputStream()
        val header = ByteBuffer.allocate(4).order(ByteOrder.LITTLE_ENDIAN).putInt(raw.size).array()
        out.write(header)
        val tmp = ByteArray(1024)
        while (!deflater.finished()) {
            val n = deflater.deflate(tmp)
            if (n > 0) out.write(tmp, 0, n)
        }
        deflater.end()
        return encodeAdobeZ85(out.toByteArray())
    }

    private fun encodeAdobeZ85(bytes: ByteArray): String {
        val alphabet = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-:+=^!/*?`'|()[]{}@%$#"
        val sb = StringBuilder()
        var i = 0
        while (i + 4 <= bytes.size) {
            var v = (bytes[i].toLong() and 0xFF) or
                ((bytes[i + 1].toLong() and 0xFF) shl 8) or
                ((bytes[i + 2].toLong() and 0xFF) shl 16) or
                ((bytes[i + 3].toLong() and 0xFF) shl 24)
            repeat(5) {
                sb.append(alphabet[(v % 85L).toInt()])
                v /= 85L
            }
            i += 4
        }
        val rem = bytes.size - i
        if (rem > 0) {
            var v = 0L
            for (k in 0 until rem) {
                v = v or ((bytes[i + k].toLong() and 0xFF) shl (k * 8))
            }
            repeat(rem + 1) {
                sb.append(alphabet[(v % 85L).toInt()])
                v /= 85L
            }
        }
        return sb.toString()
    }

    private fun sha256Hex(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
}
