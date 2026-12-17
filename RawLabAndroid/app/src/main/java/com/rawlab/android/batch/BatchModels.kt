package com.rawlab.android.batch

import java.io.File
import java.util.UUID
import java.security.MessageDigest
import com.rawlab.android.R
import com.rawlab.android.engine.DomainNative
import com.rawlab.android.engine.DomainNativeException
import com.rawlab.android.engine.NativeProcessingException
import org.json.JSONArray
import org.json.JSONObject
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.ExportJpegQuality
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.photo.BatchGlobalFailure
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.PhotoEditState
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.X3fMode

// ============================================================================
//  批量导出的数据模型：源快照、目标、行状态与任务
// ============================================================================

/** 输出端 I/O 失败升级为整批失败；describe 把底层原因变成界面文案（JVM 测试可换成不依赖资源的写法） */
internal fun asBatchOutputFailure(
    error: Throwable,
    describe: (String) -> String = { AppStrings.format(R.string.message_output_storage_failed, it) },
): Throwable =
    if (error is NativeProcessingException && error.status == NativeProcessingException.OUTPUT_IO_ERROR)
        BatchGlobalFailure(describe(error.message.orEmpty()), error)
    else error

enum class BatchRowStatus { PENDING, PROCESSING, PUBLISHING, NEEDS_CONFIRMATION, SUCCESS, FAILED, CANCELLED }

enum class BatchSettingsMode(val persisted: String) {
    UNIFORM_FROZEN("uniform_frozen"), PER_TARGET_FROZEN("per_target_frozen");

    companion object {
        fun decode(value: String?): BatchSettingsMode = if (value == null) UNIFORM_FROZEN else
            entries.firstOrNull { it.persisted == value } ?: throw IllegalArgumentException("Unsupported batch settings mode")
    }
}

data class BatchFrozenSettings(
    val version: Int = 1,
    val settingsVersion: Int = 1,
    val ordinal: Int,
    val settings: EditSettings,
    val inputSHA256: String,
    val lookFile: File? = null,
    val lookSHA256: String? = null,
    val outputFormat: ExportFormat,
    val longEdge: Int? = null,
    val outputSharpening: OutputSharpening = OutputSharpening.OFF,
    val tiffCompression: TiffCompression = TiffCompression.DEFLATE,
    val exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
    val jpegQuality: Int = ExportJpegQuality.DEFAULT,
    val includeLocation: Boolean = false,
    val includeSerialNumbers: Boolean = false,
) {
    val effectiveOutputSharpening: OutputSharpening
        get() = if (outputFormat == ExportFormat.DNG) OutputSharpening.OFF else outputSharpening
    val effectiveTiffCompression: TiffCompression
        get() = if (outputFormat == ExportFormat.TIFF) tiffCompression else TiffCompression.DEFLATE
    val effectiveExportColorSpace: ExportColorSpace
        get() = if (outputFormat.supportsExportColorSpace) exportColorSpace else ExportColorSpace.SRGB
    val effectiveJpegQuality: Int
        get() = if (outputFormat.supportsJpegQuality) ExportJpegQuality.clamped(jpegQuality) else ExportJpegQuality.DEFAULT
    val effectiveIncludeLocation: Boolean
        get() = outputFormat != ExportFormat.DNG && includeLocation
    val effectiveIncludeSerialNumbers: Boolean
        get() = outputFormat != ExportFormat.DNG && includeSerialNumbers
    fun validate() {
        require(version == 1 && settingsVersion == 1 && ordinal >= 0 &&
            com.rawlab.android.format.ExportSize.isValid(longEdge)) { "Unsupported frozen batch item" }
        require(jpegQuality in ExportJpegQuality.RANGE) { "Unsupported frozen JPEG quality" }
        require(inputSHA256.matches(Regex("[0-9a-f]{64}"))) { "Missing frozen input checksum" }
        require((lookFile == null && lookSHA256 == null) ||
            (lookFile != null && lookSHA256?.matches(Regex("[0-9a-f]{64}")) == true)) { "Missing frozen look checksum" }
    }

    fun verifyFiles(input: File) {
        check(checksum(input) == inputSHA256) { "Frozen input changed" }
        if (lookFile != null) check(checksum(lookFile) == lookSHA256) { "Frozen look changed" }
    }

    companion object {
        fun checksum(file: File): String {
            val digest = MessageDigest.getInstance("SHA-256")
            file.inputStream().use { input ->
                val buffer = ByteArray(1024 * 1024)
                while (true) { val count = input.read(buffer); if (count < 0) break; digest.update(buffer, 0, count) }
            }
            return digest.digest().joinToString("") { "%02x".format(it) }
        }
    }
}

data class BatchSourceSnapshot(
    val identity: PhotoIdentity,
    val sourceFile: File,
    val settings: EditSettings,
    val displayName: String = sourceFile.name,
    val lookFile: File? = null,
    val inputKind: PhotoInputKind = PhotoInputKind.RAW,
) {
    /** Resolve camera-only state for a target without mutating the frozen source edit. */
    fun settingsFor(targetKind: PhotoInputKind): EditSettings {
        if (inputKind == PhotoInputKind.RAW && targetKind == PhotoInputKind.RASTER)
            return settings.copy(lens = settings.lens.defringeOnly(), inputProfile = null)
        if (inputKind != PhotoInputKind.RASTER || targetKind != PhotoInputKind.RAW) return settings
        return settings.copy(
            exposureMode = EditSettings().exposureMode,
            customWb = false,
            temperature = 6500f,
            tint = if (settings.recipeID == null) 0f else settings.tint,
            lens = settings.lens.defringeOnly(),
        )
    }

    fun settingsFor(
        target: BatchTarget,
        resolveX3fMode: (BatchTarget) -> X3fMode = BatchJob.x3fModeResolver(),
    ): EditSettings {
        val resolved = settingsFor(target.inputKind)
        return if (target.isX3f) resolved.selectX3fMode(resolveX3fMode(target)).copy(inputProfile = null) else resolved
    }
}

data class BatchTarget(
    val identity: PhotoIdentity,
    val sourceFile: File,
    val displayName: String,
    val sourceUri: String? = null,
    val inputKind: PhotoInputKind = PhotoInputKind.RAW,
    val frozen: BatchFrozenSettings? = null,
    val sourceIsHDR: Boolean = false,
) {
    val id: String get() = identity.value
    val isX3f: Boolean get() = inputKind == PhotoInputKind.RAW &&
        (displayName.substringAfterLast('.', "").equals("x3f", ignoreCase = true) ||
            sourceFile.extension.equals("x3f", ignoreCase = true))
}

data class BatchRow(
    val target: BatchTarget,
    val status: BatchRowStatus = BatchRowStatus.PENDING,
    val error: String? = null,
    val outputName: String = "",
    val outputUri: String? = null,
    val outputReady: Boolean = false,
) {
    val id: String get() = target.identity.value
}

data class BatchJob(
    val source: BatchSourceSnapshot,
    val targets: List<BatchTarget>,
    val id: String = UUID.randomUUID().toString(),
    val outputFormat: ExportFormat = ExportFormat.JPEG,
    val outputLongEdge: Int? = null,
    val destination: String? = null,
    val rows: List<BatchRow> = uniqueRows(targets, outputFormat),
    val globalError: String? = null,
    val settingsMode: BatchSettingsMode = BatchSettingsMode.UNIFORM_FROZEN,
    val outputSharpening: OutputSharpening = OutputSharpening.OFF,
    val tiffCompression: TiffCompression = TiffCompression.DEFLATE,
    val exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
    val jpegQuality: Int = ExportJpegQuality.DEFAULT,
    val includeLocation: Boolean = false,
    val includeSerialNumbers: Boolean = false,
) {
    val effectiveOutputSharpening: OutputSharpening
        get() = if (outputFormat == ExportFormat.DNG) OutputSharpening.OFF else outputSharpening
    val effectiveTiffCompression: TiffCompression
        get() = if (outputFormat == ExportFormat.TIFF) tiffCompression else TiffCompression.DEFLATE
    val effectiveExportColorSpace: ExportColorSpace
        get() = if (outputFormat.supportsExportColorSpace) exportColorSpace else ExportColorSpace.SRGB
    val effectiveJpegQuality: Int
        get() = if (outputFormat.supportsJpegQuality) ExportJpegQuality.clamped(jpegQuality) else ExportJpegQuality.DEFAULT
    val effectiveIncludeLocation: Boolean
        get() = outputFormat != ExportFormat.DNG && includeLocation
    val effectiveIncludeSerialNumbers: Boolean
        get() = outputFormat != ExportFormat.DNG && includeSerialNumbers

    fun validate() {
        require(jpegQuality in ExportJpegQuality.RANGE) { "Unsupported JPEG quality" }
        if (settingsMode == BatchSettingsMode.UNIFORM_FROZEN) {
            require(rows.all { it.target.frozen == null } && targets.all { it.frozen == null }) { "Frozen items require per-target mode" }
            return
        }
        require(rows.isNotEmpty() && rows.map { it.id }.toSet().size == rows.size) { "Invalid per-target batch" }
        rows.forEachIndexed { index, row ->
            val frozen = requireNotNull(row.target.frozen) { "Missing frozen batch item" }
            frozen.validate()
            require(frozen.ordinal == index && frozen.outputFormat == outputFormat &&
                frozen.longEdge == outputLongEdge && frozen.effectiveOutputSharpening == effectiveOutputSharpening &&
                frozen.effectiveTiffCompression == effectiveTiffCompression &&
                frozen.effectiveExportColorSpace == effectiveExportColorSpace &&
                frozen.effectiveJpegQuality == effectiveJpegQuality &&
                frozen.effectiveIncludeLocation == effectiveIncludeLocation &&
                frozen.effectiveIncludeSerialNumbers == effectiveIncludeSerialNumbers) {
                "Frozen batch order or output settings changed"
            }
        }
    }

    internal fun toNativeJson(generation: String = ""): String {
        val srcObj = JSONObject()
            .put("identity", source.identity.value)
            .put("path", source.sourceFile.path)
            .put("display_name", source.displayName)
            .put("kind", source.inputKind.name)
            .put("settings", JSONObject().put("ai_denoise_enabled", false))
        source.lookFile?.let { srcObj.put("look", it.path) }
        val rowsArr = JSONArray()
        for (row in rows) {
            val rObj = JSONObject()
                .put("id", row.id)
                .put("input_path", row.target.sourceFile.path)
                .put("display_name", row.target.displayName)
                .put("source_kind", row.target.inputKind.name)
                .put("status", when (row.status) {
                    BatchRowStatus.PENDING -> "pending"
                    BatchRowStatus.PROCESSING -> "processing"
                    BatchRowStatus.PUBLISHING -> "publishing"
                    BatchRowStatus.NEEDS_CONFIRMATION -> "needs_confirmation"
                    BatchRowStatus.SUCCESS -> "succeeded"
                    BatchRowStatus.FAILED -> "failed"
                    BatchRowStatus.CANCELLED -> "cancelled"
                })
                .put("output_name", row.outputName)
                .put("output_ready", row.outputReady)
                .put("awaiting_target_settings", false)
            row.error?.let { rObj.put("error", it) }
            row.outputUri?.let { rObj.put("output_uri", it) }
            row.target.frozen?.let { f ->
                val fObj = JSONObject()
                    .put("version", f.version)
                    .put("settings_version", f.settingsVersion)
                    .put("ordinal", f.ordinal)
                    .put("settings", JSONObject().put("ai_denoise_enabled", false))
                    .put("input_sha256", f.inputSHA256)
                    .put("output_format", when (f.outputFormat) {
                        ExportFormat.PNG -> "png"
                        ExportFormat.TIFF -> "tiff"
                        ExportFormat.DNG -> "rendered_dng"
                        ExportFormat.JPEG, ExportFormat.HDR_JPEG -> "jpeg"
                    })
                    .put("output_sharpening", f.effectiveOutputSharpening.wireValue)
                if (f.outputFormat == ExportFormat.TIFF || f.effectiveTiffCompression != TiffCompression.DEFLATE) {
                    fObj.put("tiff_compression", f.effectiveTiffCompression.wireValue)
                }
                if (f.effectiveExportColorSpace != ExportColorSpace.SRGB) {
                    fObj.put("color_space", f.effectiveExportColorSpace.wireValue)
                }
                if (f.outputFormat.supportsJpegQuality || f.effectiveJpegQuality != ExportJpegQuality.DEFAULT) {
                    fObj.put("jpeg_quality", f.effectiveJpegQuality)
                }
                if (f.effectiveIncludeLocation) {
                    fObj.put("include_location", true)
                }
                if (f.effectiveIncludeSerialNumbers) {
                    fObj.put("include_serial_numbers", true)
                }
                f.lookFile?.let { fObj.put("look", it.path) }
                f.lookSHA256?.let { fObj.put("look_sha256", it) }
                f.longEdge?.let { fObj.put("long_edge", it) }
                rObj.put("frozen", fObj)
            }
            rowsArr.put(rObj)
        }
        val root = JSONObject()
            .put("version", if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN) 4 else 1)
            .put("settings_mode", settingsMode.persisted)
            .put("id", id)
            .put("generation", generation)
            .put("source", srcObj)
            .put("output_format", when (outputFormat) {
                ExportFormat.PNG -> "png"
                ExportFormat.TIFF -> "tiff"
                ExportFormat.DNG -> "rendered_dng"
                ExportFormat.JPEG, ExportFormat.HDR_JPEG -> "jpeg"
            })
            .put("output_sharpening", effectiveOutputSharpening.wireValue)
            .put("ai_backend", 2)
            .put("rows", rowsArr)
        if (outputFormat == ExportFormat.TIFF || effectiveTiffCompression != TiffCompression.DEFLATE) {
            root.put("tiff_compression", effectiveTiffCompression.wireValue)
        }
        if (effectiveExportColorSpace != ExportColorSpace.SRGB) {
            root.put("color_space", effectiveExportColorSpace.wireValue)
        }
        if (outputFormat.supportsJpegQuality || effectiveJpegQuality != ExportJpegQuality.DEFAULT) {
            root.put("jpeg_quality", effectiveJpegQuality)
        }
        if (effectiveIncludeLocation) {
            root.put("include_location", true)
        }
        if (effectiveIncludeSerialNumbers) {
            root.put("include_serial_numbers", true)
        }
        outputLongEdge?.let { root.put("long_edge", it) }
        globalError?.let { root.put("global_error", it) }
        return root.toString()
    }

    internal fun validateWithNative() {
        validate()
        try {
            DomainNative.nativeBatchJournalValidateJobJson(toNativeJson())
        } catch (err: DomainNativeException) {
            throw IllegalArgumentException(err.message ?: "Invalid batch job", err)
        }
    }

    fun settingsFor(
        target: BatchTarget,
        resolveX3fMode: (BatchTarget) -> X3fMode = x3fModeResolver(),
    ): EditSettings = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).settings else source.settingsFor(target, resolveX3fMode)

    fun lookFor(target: BatchTarget): File? = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).lookFile else source.lookFile

    fun formatFor(target: BatchTarget): ExportFormat = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).outputFormat else outputFormat

    fun longEdgeFor(target: BatchTarget): Int? = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).longEdge else outputLongEdge

    fun outputSharpeningFor(target: BatchTarget): OutputSharpening = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).effectiveOutputSharpening else effectiveOutputSharpening

    fun tiffCompressionFor(target: BatchTarget): TiffCompression = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).effectiveTiffCompression else effectiveTiffCompression

    fun exportColorSpaceFor(target: BatchTarget): ExportColorSpace = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).effectiveExportColorSpace else effectiveExportColorSpace

    fun jpegQualityFor(target: BatchTarget): Int = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).effectiveJpegQuality else effectiveJpegQuality

    fun includeLocationFor(target: BatchTarget): Boolean = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).effectiveIncludeLocation else effectiveIncludeLocation

    fun includeSerialNumbersFor(target: BatchTarget): Boolean = if (settingsMode == BatchSettingsMode.PER_TARGET_FROZEN)
        requireNotNull(target.frozen).effectiveIncludeSerialNumbers else effectiveIncludeSerialNumbers

    companion object {
        fun x3fModeResolver(
            readRecord: ((PhotoIdentity, Boolean) -> PhotoEditState)? = null,
            x3fDefaultMode: (File) -> X3fMode = { NativeProcessor.x3fDefaultMode(it) },
        ): (BatchTarget) -> X3fMode = { target ->
            readRecord?.invoke(target.identity, target.isX3f)?.settings?.x3fMode ?: x3fDefaultMode(target.sourceFile)
        }
        private fun uniqueRows(targets: List<BatchTarget>, format: ExportFormat): List<BatchRow> {
            val used = mutableSetOf<String>()
            return targets.filter { used.add(it.identity.value) }.map { target ->
                BatchRow(target = target, outputName = uniqueName(target.displayName, format, used = mutableSetOf()))
            }.let { rows ->
                val names = mutableSetOf<String>()
                rows.map { row -> row.copy(outputName = uniqueName(row.outputName, format, names)) }
            }
        }

        private fun uniqueName(displayName: String, format: ExportFormat, used: MutableSet<String>): String {
            val base = displayName.substringAfterLast('/').substringBeforeLast('.', "RawLab").ifBlank { "RawLab" }
            var name = "$base${format.suffix}"
            var suffix = 2
            while (!used.add(name.lowercase())) name = "$base-$suffix${format.suffix}".also { suffix++ }
            return name
        }
    }

    fun withRows(updated: List<BatchRow>, globalError: String? = this.globalError) = copy(rows = updated, globalError = globalError)
}
