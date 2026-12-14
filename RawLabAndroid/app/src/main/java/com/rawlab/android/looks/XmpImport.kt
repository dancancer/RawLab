package com.rawlab.android.looks

import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentField
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.XmpNativeException
import com.rawlab.android.i18n.AppStrings
import org.json.JSONArray
import org.json.JSONObject
import org.w3c.dom.Element
import org.w3c.dom.Node
import org.xml.sax.InputSource
import org.xml.sax.SAXException
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.RandomAccessFile
import javax.xml.XMLConstants
import javax.xml.parsers.DocumentBuilderFactory

enum class XmpImportKind(val wireValue: String) {
    UNKNOWN("unknown"),
    ENHANCED_PROFILE("enhanced_profile"),
    PARAMETRIC_PRESET("parametric_preset");

    companion object {
        fun fromWire(value: String?): XmpImportKind = when (value) {
            ENHANCED_PROFILE.wireValue -> ENHANCED_PROFILE
            PARAMETRIC_PRESET.wireValue -> PARAMETRIC_PRESET
            else -> UNKNOWN
        }
    }
}

data class XmpSkippedItem(
    val key: String,
    val reason: String,
    val detail: String,
) {
    val id: String get() = "$key::$reason"

    fun localizedReason(): String = when (reason) {
        "unsupported_adobe_camera_profile" -> xmpString(
            R.string.xmp_skipped_camera_profile,
            "Adobe Camera Profile relies on proprietary rendering and is not mapped by RawLab.",
        )
        "unsupported_local_or_ai_mask" -> xmpString(
            R.string.xmp_skipped_local_mask,
            "Local masks, AI selections, and spot healing are not mapped during XMP preset import.",
        )
        "unsupported_point_color_encoding" -> xmpString(
            R.string.xmp_skipped_point_color,
            "Adobe Point Color encoding is not compatible and was skipped.",
        )
        "unsupported_adaptive_or_proprietary" -> xmpString(
            R.string.xmp_skipped_adaptive_proprietary,
            "Adaptive or proprietary Adobe parameters cannot be mapped and were skipped.",
        )
        "unsupported_legacy_process_version" -> xmpString(
            R.string.xmp_skipped_legacy_pv,
            "Legacy Process Version (PV2003 / PV2010) parameters are not supported.",
        )
        "unsupported_geometry_or_denoise" -> xmpString(
            R.string.xmp_skipped_lens_or_denoise,
            "Lens profile and Adobe noise-reduction parameters are not mapped during XMP preset import.",
        )
        "non_transferable_geometry" -> xmpString(
            R.string.xmp_skipped_geometry_or_denoise,
            "Geometry settings such as crop and perspective are not transferred with XMP presets.",
        )
        "unsupported_named_white_balance" -> xmpString(
            R.string.xmp_skipped_named_wb,
            "Named white balance presets cannot be converted directly to Kelvin/Tint and were skipped.",
        )
        "incomplete_xmp_white_balance" -> xmpString(
            R.string.xmp_skipped_incomplete_wb,
            "Incomplete white balance metadata; custom Kelvin white balance could not be established.",
        )
        "unsupported_relative_wb" -> xmpString(
            R.string.xmp_skipped_relative_wb,
            "Relative white balance offsets are not mapped during XMP preset import.",
        )
        "unsupported_vignette_style" -> xmpString(
            R.string.xmp_skipped_vignette_style,
            "Only standard vignette style (Style 1) is supported; this style setting was skipped.",
        )
        "unsupported_value" -> xmpString(
            R.string.xmp_skipped_invalid_value,
            "Invalid or out-of-range value; skipped.",
        )
        "unsupported_xmp_tag" -> xmpString(
            R.string.xmp_skipped_tag,
            "This Adobe Camera Raw XMP tag is not mapped.",
        )
        else -> detail.ifEmpty { reason }
    }
}

data class XmpLookTableMetadata(
    val hueDivisions: Int,
    val satDivisions: Int,
    val valDivisions: Int,
    val encoding: String,
    val minAmount: Double,
    val maxAmount: Double,
)

data class XmpRgbTableMetadata(
    val dimensions: Int,
    val divisions: Int,
    val primaries: Int,
    val gamma: Int,
    val gamut: Int,
    val minAmount: Double,
    val maxAmount: Double,
)

data class XmpImportReport(
    val schema: String = "rawlab.xmp_import.v1",
    val kind: XmpImportKind,
    val kindCode: Int = 0,
    val profileName: String? = null,
    val group: String? = null,
    val uuid: String? = null,
    val copyright: String? = null,
    val presetType: String? = null,
    val processVersion: String? = null,
    val supportsAmount: Boolean = false,
    val supportsMonochrome: Boolean = false,
    val defaultAmount: Double = 1.0,
    val hasLookTable: Boolean = false,
    val hasRgbTable: Boolean = false,
    val lookTable: XmpLookTableMetadata? = null,
    val rgbTable: XmpRgbTableMetadata? = null,
    val cubeContractState: Int? = null,
    val sourceBytes: Long? = null,
    val sourceSHA256: String? = null,
    val presetPayload: AdjustmentPayload? = null,
    val mappedFields: List<String> = emptyList(),
    val skippedItems: List<XmpSkippedItem> = emptyList(),
    val warnings: List<String> = emptyList(),
    val sidecarWritten: Boolean = false,
) {
    val mappedTransferFields: List<AdjustmentField>
        get() {
            val mappedSet = mappedFields.toHashSet()
            return AdjustmentField.entries.filter { it.id in mappedSet }
        }

    val hasRawOnlyWhiteBalance: Boolean
        get() = presetPayload?.source?.isRaw == true &&
            presetPayload[AdjustmentField.WHITE_BALANCE_MODE]?.text == "temperature"

    val localizedWarnings: List<String>
        get() = warnings.map(::localizeWarning)

    fun resolvedDisplayName(dcTitle: String? = null, sourceName: String? = null): String {
        profileName?.trim()?.takeIf { it.isNotEmpty() }?.let { return it }
        dcTitle?.trim()?.takeIf { it.isNotEmpty() }?.let { return it }
        if (!sourceName.isNullOrBlank()) {
            val fileName = sourceName.substringAfterLast('/').substringAfterLast('\\')
            val dotIndex = fileName.lastIndexOf('.')
            val stem = (if (dotIndex > 0) fileName.substring(0, dotIndex) else fileName).trim()
            if (stem.isNotEmpty()) return stem
        }
        return xmpString(R.string.xmp_untitled, "Untitled XMP")
    }

    companion object {
        private const val DC_NAMESPACE = "http://purl.org/dc/elements/1.1/"
        private const val RDF_NAMESPACE = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"

        fun localizeWarning(warning: String): String = when (warning) {
            "RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target" -> xmpString(
                R.string.xmp_warning_raw_only_wb,
                "Contains RAW-only white balance (Temperature/Tint), which cannot be applied to raster photos such as JPEG, PNG, or TIFF.",
            )
            "ToneCurvePV2012 adjusted (approximate: >33-point decimation or monotone overshoot clamping)" -> xmpString(
                R.string.xmp_warning_tone_curve_approx,
                "Tone curve was approximately adjusted (resampled to 33 points or clamped for monotonicity).",
            )
            "Enhanced Profile companion crs:Parameters adjustments are not baked into the standalone .cube LUT" -> xmpString(
                R.string.xmp_warning_companion_parameters,
                "Companion slider parameters (crs:Parameters) inside the Enhanced Profile are not baked into the standalone LUT.",
            )
            else -> warning
        }

        fun decode(jsonText: String): XmpImportReport {
            val root = JSONObject(jsonText)
            val lookTableObj = root.optJSONObject("look_table")
            val rgbTableObj = root.optJSONObject("rgb_table")
            val presetPayloadObj = root.optJSONObject("preset_payload")
            val presetPayload = presetPayloadObj?.let { AdjustmentPayload.decode(it.toString()) }

            val mappedFields = root.optJSONArray("mapped_fields").toStringList()
            val skippedArr = root.optJSONArray("skipped_items")
            val skippedItems = buildList {
                if (skippedArr != null) {
                    for (i in 0 until skippedArr.length()) {
                        val item = skippedArr.optJSONObject(i) ?: continue
                        add(
                            XmpSkippedItem(
                                key = item.optString("key", ""),
                                reason = item.optString("reason", ""),
                                detail = item.optString("detail", ""),
                            ),
                        )
                    }
                }
            }
            val warnings = root.optJSONArray("warnings").toStringList()

            return XmpImportReport(
                schema = root.optString("schema", "rawlab.xmp_import.v1"),
                kind = XmpImportKind.fromWire(root.optNullableString("kind")),
                kindCode = root.optInt("kind_code", 0),
                profileName = root.optNullableString("profile_name"),
                group = root.optNullableString("group"),
                uuid = root.optNullableString("uuid"),
                copyright = root.optNullableString("copyright"),
                presetType = root.optNullableString("preset_type"),
                processVersion = root.optNullableString("process_version"),
                supportsAmount = root.optBoolean("supports_amount", false),
                supportsMonochrome = root.optBoolean("supports_monochrome", false),
                defaultAmount = root.optDouble("default_amount", 1.0).takeIf { it.isFinite() } ?: 1.0,
                hasLookTable = root.optBoolean("has_look_table", false),
                hasRgbTable = root.optBoolean("has_rgb_table", false),
                lookTable = lookTableObj?.let {
                    XmpLookTableMetadata(
                        hueDivisions = it.optInt("hue_divisions", 0),
                        satDivisions = it.optInt("sat_divisions", 0),
                        valDivisions = it.optInt("val_divisions", 0),
                        encoding = it.optString("encoding", "linear"),
                        minAmount = it.optDouble("min_amount", 0.0),
                        maxAmount = it.optDouble("max_amount", 1.0),
                    )
                },
                rgbTable = rgbTableObj?.let {
                    XmpRgbTableMetadata(
                        dimensions = it.optInt("dimensions", 0),
                        divisions = it.optInt("divisions", 0),
                        primaries = it.optInt("primaries", 0),
                        gamma = it.optInt("gamma", 0),
                        gamut = it.optInt("gamut", 0),
                        minAmount = it.optDouble("min_amount", 0.0),
                        maxAmount = it.optDouble("max_amount", 1.0),
                    )
                },
                cubeContractState = if (root.isNull("cube_contract_state")) null else root.optInt("cube_contract_state"),
                sourceBytes = if (root.isNull("source_bytes")) null else root.optLong("source_bytes"),
                sourceSHA256 = root.optNullableString("source_sha256"),
                presetPayload = presetPayload,
                mappedFields = mappedFields,
                skippedItems = skippedItems,
                warnings = warnings,
                sidecarWritten = root.optBoolean("sidecar_written", false),
            )
        }

        /**
         * 仅在原生 XMP 解析已通过安全与结构校验后调用，用于提取 `dc:title` 作为名称回退。
         * 禁用外部实体与 DTD 声明，防止 XXE。
         */
        fun extractDcTitle(xmlBytes: ByteArray): String? {
            if (xmlBytes.isEmpty() || xmlBytes.size > XmpImport.MAX_XMP_BYTES) return null
            val rawAscii = xmlBytes.toString(Charsets.UTF_8)
            if (rawAscii.contains("<!DOCTYPE", ignoreCase = true) ||
                rawAscii.contains("<!ENTITY", ignoreCase = true)
            ) {
                return null
            }
            return runCatching {
                val factory = DocumentBuilderFactory.newInstance().apply {
                    isNamespaceAware = true
                    isExpandEntityReferences = false
                    isXIncludeAware = false
                    setFeatureSafe(XMLConstants.FEATURE_SECURE_PROCESSING, true)
                    setFeatureSafe("http://apache.org/xml/features/disallow-doctype-decl", true)
                    setFeatureSafe("http://xml.org/sax/features/external-general-entities", false)
                    setFeatureSafe("http://xml.org/sax/features/external-parameter-entities", false)
                    setFeatureSafe("http://apache.org/xml/features/nonvalidating/load-external-dtd", false)
                }
                val builder = factory.newDocumentBuilder().apply {
                    setEntityResolver { _, _ -> throw SAXException("External entities disabled") }
                    setErrorHandler(null)
                }
                val doc = builder.parse(InputSource(ByteArrayInputStream(xmlBytes)))
                findDcTitle(doc.documentElement)
            }.getOrNull()
        }

        private fun DocumentBuilderFactory.setFeatureSafe(name: String, value: Boolean) {
            runCatching { setFeature(name, value) }
        }

        private fun findDcTitle(root: Element?): String? {
            if (root == null) return null
            val stack = ArrayDeque<Element>()
            stack.add(root)
            while (stack.isNotEmpty()) {
                val el = stack.removeFirst()
                val local = el.localName ?: el.tagName.substringAfter(':')
                val isDcTitle = local == "title" &&
                    (el.namespaceURI == DC_NAMESPACE || el.tagName.startsWith("dc:"))
                if (isDcTitle) {
                    val candidates = mutableListOf<Pair<String?, String>>()
                    val directText = StringBuilder()
                    val queue = ArrayDeque<Node>()
                    var child = el.firstChild
                    while (child != null) {
                        queue.add(child)
                        child = child.nextSibling
                    }
                    while (queue.isNotEmpty()) {
                        val node = queue.removeFirst()
                        when (node.nodeType) {
                            Node.ELEMENT_NODE -> {
                                val childEl = node as Element
                                val childLocal = childEl.localName ?: childEl.tagName.substringAfter(':')
                                val isLi = childLocal == "li" &&
                                    (childEl.namespaceURI == RDF_NAMESPACE ||
                                        childEl.tagName == "li" ||
                                        childEl.tagName.startsWith("rdf:"))
                                if (isLi) {
                                    val lang = childEl.getAttributeNS("http://www.w3.org/XML/1998/namespace", "lang")
                                        .ifEmpty { childEl.getAttribute("xml:lang") }
                                        .ifEmpty { childEl.getAttribute("lang") }
                                        .takeIf { it.isNotEmpty() }
                                    val text = childEl.textContent?.trim().orEmpty()
                                    if (text.isNotEmpty()) candidates += lang to text
                                } else {
                                    var nested = childEl.firstChild
                                    while (nested != null) {
                                        queue.add(nested)
                                        nested = nested.nextSibling
                                    }
                                }
                            }
                            Node.TEXT_NODE, Node.CDATA_SECTION_NODE -> {
                                directText.append(node.nodeValue.orEmpty())
                            }
                        }
                    }
                    candidates.firstOrNull { it.first.equals("x-default", ignoreCase = true) }?.let { return it.second }
                    candidates.firstOrNull()?.let { return it.second }
                    val direct = directText.toString().trim()
                    if (direct.isNotEmpty()) return direct
                }
                var c = el.firstChild
                while (c != null) {
                    if (c is Element) stack.add(c)
                    c = c.nextSibling
                }
            }
            return null
        }
    }
}

data class XmpInspectionResult(
    val report: XmpImportReport,
    val displayName: String,
    val dcTitle: String? = null,
)

data class XmpPresetImportDraft(
    val sourceName: String,
    val inspection: XmpInspectionResult,
)

data class XmpEnhancedProfileConversion(
    val cubeData: ByteArray,
    val report: XmpImportReport,
    val displayName: String,
    val dcTitle: String? = null,
) {
    override fun equals(other: Any?): Boolean {
        if (this === other) return true
        if (other !is XmpEnhancedProfileConversion) return false
        return cubeData.contentEquals(other.cubeData) &&
            report == other.report &&
            displayName == other.displayName &&
            dcTitle == other.dcTitle
    }

    override fun hashCode(): Int {
        var result = cubeData.contentHashCode()
        result = 31 * result + report.hashCode()
        result = 31 * result + displayName.hashCode()
        result = 31 * result + (dcTitle?.hashCode() ?: 0)
        return result
    }
}

sealed interface XmpImportError {
    data class SecurityLimit(val code: String, val message: String) : XmpImportError
    data class InvalidXml(val code: String, val message: String) : XmpImportError
    data class Unsupported(val code: String, val message: String) : XmpImportError
    data class IoError(val code: String, val message: String) : XmpImportError
    data class ProcessingError(val code: String, val message: String) : XmpImportError
    data object NothingMappable : XmpImportError
    data object NotEnhancedProfile : XmpImportError

    fun localizedMessage(): String = when (this) {
        is SecurityLimit -> when (code) {
            "xml_doctype_rejected", "xmp_forbidden_dtd" -> xmpString(
                R.string.xmp_error_forbidden_dtd,
                "The XMP file contains an unsupported DTD or entity declaration and was rejected for security.",
            )
            "xmp_too_large" -> xmpString(
                R.string.xmp_error_too_large,
                "The XMP file exceeds the 16 MiB size limit.",
            )
            "xml_depth_exceeded", "xml_node_limit_exceeded", "xml_attribute_limit_exceeded",
            "xmp_depth_limit", "xmp_node_limit", "xmp_attribute_limit" -> xmpString(
                R.string.xmp_error_structure_limit,
                "The XMP file exceeds nesting depth or node count limits.",
            )
            else -> message.ifEmpty {
                xmpString(R.string.xmp_error_security_limit, "The XMP file exceeds security limits.")
            }
        }
        is InvalidXml -> if (message.isEmpty()) {
            xmpString(R.string.xmp_error_invalid_xml, "The XMP file is invalid or damaged.")
        } else {
            xmpFormat(R.string.xmp_error_invalid_xml_detail, "Invalid XMP file: %1\$s", message)
        }
        is Unsupported -> if (code == "not_enhanced_profile") {
            xmpString(
                R.string.xmp_error_not_enhanced_profile,
                "This XMP file does not contain an embedded LUT table (RGBTable / LookTable).",
            )
        } else {
            message.ifEmpty {
                xmpString(R.string.xmp_error_unsupported, "Importing this XMP file is not supported.")
            }
        }
        is IoError -> message.ifEmpty {
            xmpString(R.string.xmp_error_io, "Unable to read the XMP file.")
        }
        is ProcessingError -> message.ifEmpty {
            xmpString(R.string.xmp_error_processing, "An error occurred while converting the XMP file.")
        }
        NothingMappable -> xmpString(
            R.string.xmp_error_nothing_mappable,
            "This XMP file contains no mappable adjustment parameters.",
        )
        NotEnhancedProfile -> xmpString(
            R.string.xmp_error_not_enhanced_profile,
            "This XMP file does not contain an embedded LUT table (RGBTable / LookTable).",
        )
    }
}

class XmpImportException(
    val error: XmpImportError,
    cause: Throwable? = null,
) : IOException(error.localizedMessage(), cause)

object XmpImport {
    const val MAX_XMP_BYTES = 16 * 1024 * 1024

    private const val STATUS_INVALID_ARGUMENT = 1
    private const val STATUS_UNSUPPORTED = 2
    private const val STATUS_IO_ERROR = 3
    private const val STATUS_PROCESSING_ERROR = 4

    fun readBoundedBytes(stream: InputStream): ByteArray {
        val out = ByteArrayOutputStream()
        val buffer = ByteArray(64 * 1024)
        var total = 0
        while (true) {
            val count = stream.read(buffer)
            if (count < 0) break
            total += count
            if (total > MAX_XMP_BYTES) {
                throw XmpImportException(
                    XmpImportError.SecurityLimit("xmp_too_large", "XMP input exceeds 16 MiB limit"),
                )
            }
            out.write(buffer, 0, count)
        }
        return out.toByteArray()
    }

    fun inspectFile(file: File): XmpInspectionResult {
        val reportJson = try {
            NativeProcessor.inspectXmpFile(file.path)
        } catch (err: XmpNativeException) {
            throw XmpImportException(mapNativeError(err), err)
        }
        val report = decodeReport(reportJson)
        val dcTitle = extractDcTitleIfNeeded(report, file)
        val displayName = report.resolvedDisplayName(dcTitle = dcTitle, sourceName = file.name)
        return XmpInspectionResult(report = report, displayName = displayName, dcTitle = dcTitle)
    }

    fun inspectBytes(xmlBytes: ByteArray, sourceName: String = ""): XmpInspectionResult {
        val reportJson = try {
            NativeProcessor.inspectXmpBytes(xmlBytes, sourceName)
        } catch (err: XmpNativeException) {
            throw XmpImportException(mapNativeError(err), err)
        }
        val report = decodeReport(reportJson)
        val dcTitle = extractDcTitleIfNeeded(report, xmlBytes)
        val displayName = report.resolvedDisplayName(dcTitle = dcTitle, sourceName = sourceName)
        return XmpInspectionResult(report = report, displayName = displayName, dcTitle = dcTitle)
    }

    fun convertEnhancedProfileFile(file: File): XmpEnhancedProfileConversion {
        val native = try {
            NativeProcessor.convertEnhancedProfileXmpFile(file.path)
        } catch (err: XmpNativeException) {
            throw XmpImportException(mapNativeError(err), err)
        }
        val report = decodeReport(native.reportJson)
        if (report.kind != XmpImportKind.ENHANCED_PROFILE || native.cubeBytes.isEmpty()) {
            throw XmpImportException(XmpImportError.NotEnhancedProfile)
        }
        val dcTitle = extractDcTitleIfNeeded(report, file)
        val displayName = report.resolvedDisplayName(dcTitle = dcTitle, sourceName = file.name)
        return XmpEnhancedProfileConversion(
            cubeData = native.cubeBytes,
            report = report,
            displayName = displayName,
            dcTitle = dcTitle,
        )
    }

    fun convertEnhancedProfileBytes(xmlBytes: ByteArray, sourceName: String = ""): XmpEnhancedProfileConversion {
        val native = try {
            NativeProcessor.convertEnhancedProfileXmpBytes(xmlBytes, sourceName)
        } catch (err: XmpNativeException) {
            throw XmpImportException(mapNativeError(err), err)
        }
        val report = decodeReport(native.reportJson)
        if (report.kind != XmpImportKind.ENHANCED_PROFILE || native.cubeBytes.isEmpty()) {
            throw XmpImportException(XmpImportError.NotEnhancedProfile)
        }
        val dcTitle = extractDcTitleIfNeeded(report, xmlBytes)
        val displayName = report.resolvedDisplayName(dcTitle = dcTitle, sourceName = sourceName)
        return XmpEnhancedProfileConversion(
            cubeData = native.cubeBytes,
            report = report,
            displayName = displayName,
            dcTitle = dcTitle,
        )
    }

    private fun decodeReport(jsonText: String): XmpImportReport {
        if (jsonText.isEmpty()) {
            throw XmpImportException(XmpImportError.ProcessingError("empty_report", ""))
        }
        return try {
            XmpImportReport.decode(jsonText)
        } catch (err: Exception) {
            throw XmpImportException(
                XmpImportError.ProcessingError("invalid_report_json", err.message.orEmpty()),
                err,
            )
        }
    }

    private fun extractDcTitleIfNeeded(report: XmpImportReport, file: File): String? {
        if (!report.profileName.isNullOrBlank()) return null
        val bounded = runCatching {
            RandomAccessFile(file, "r").use { raf ->
                val len = raf.length()
                if (len <= 0L || len > MAX_XMP_BYTES.toLong()) return@use null
                ByteArray(len.toInt()).also { raf.readFully(it) }
            }
        }.getOrNull() ?: return null
        return XmpImportReport.extractDcTitle(bounded)
    }

    private fun extractDcTitleIfNeeded(report: XmpImportReport, xmlBytes: ByteArray): String? {
        if (!report.profileName.isNullOrBlank()) return null
        return XmpImportReport.extractDcTitle(xmlBytes)
    }

    private fun mapNativeError(err: XmpNativeException): XmpImportError {
        var code = ""
        var message = ""
        if (err.errorJson.isNotEmpty()) {
            runCatching {
                val obj = JSONObject(err.errorJson)
                code = obj.optString("code", "")
                message = obj.optString("message", "")
            }
        }
        if (message.isEmpty()) {
            message = err.message.orEmpty()
        }
        if (code in SECURITY_CODES) {
            return XmpImportError.SecurityLimit(code, message)
        }
        return when (err.status) {
            STATUS_IO_ERROR -> XmpImportError.IoError(code, message)
            STATUS_UNSUPPORTED -> if (code == "not_enhanced_profile") {
                XmpImportError.NotEnhancedProfile
            } else {
                XmpImportError.Unsupported(code, message)
            }
            STATUS_PROCESSING_ERROR -> XmpImportError.ProcessingError(code, message)
            STATUS_INVALID_ARGUMENT -> XmpImportError.InvalidXml(code, message)
            else -> XmpImportError.InvalidXml(code, message)
        }
    }

    private val SECURITY_CODES = setOf(
        "xml_doctype_rejected",
        "xmp_too_large",
        "xml_depth_exceeded",
        "xml_node_limit_exceeded",
        "xml_attribute_limit_exceeded",
        "xmp_forbidden_dtd",
        "xmp_depth_limit",
        "xmp_node_limit",
        "xmp_attribute_limit",
    )
}

private fun JSONObject.optNullableString(key: String): String? =
    if (isNull(key)) null else optString(key, "").takeIf { it.isNotEmpty() || has(key) && opt(key) is String }

private fun JSONArray?.toStringList(): List<String> = buildList {
    if (this@toStringList != null) {
        for (i in 0 until length()) {
            val s = optString(i, "")
            if (s.isNotEmpty() || opt(i) is String) add(s)
        }
    }
}

internal fun xmpString(resId: Int, fallback: String): String =
    if (AppStrings.isInitialized()) AppStrings.text(resId) else fallback

internal fun xmpFormat(resId: Int, fallbackFormat: String, vararg args: Any): String =
    if (AppStrings.isInitialized()) AppStrings.format(resId, *args)
    else String.format(java.util.Locale.ROOT, fallbackFormat, *args)
