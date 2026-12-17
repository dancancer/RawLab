package com.rawlab.android.batch.journal

import com.rawlab.android.batch.BatchJob
import com.rawlab.android.batch.BatchRow
import com.rawlab.android.batch.BatchRowStatus
import com.rawlab.android.batch.BatchSourceSnapshot
import com.rawlab.android.batch.BatchTarget
import com.rawlab.android.batch.BatchSettingsMode
import com.rawlab.android.batch.BatchFrozenSettings
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.ExportJpegQuality
import com.rawlab.android.format.ExportSize
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.SettingsCodec
import java.io.File
import java.io.IOException
import java.util.Properties

// ============================================================================
//  批量日志编码：快照、行状态与旧格式兼容
// ============================================================================

internal object JournalCodec {
    const val VERSION = 4

    fun snapshot(job: BatchJob, generation: String) = Properties().apply {
        job.validateWithNative()
        setProperty("journal.version", VERSION.toString())
        setProperty("settings_mode", job.settingsMode.persisted)
        setProperty("journal.generation", generation)
        setProperty("source.identity", job.source.identity.value)
        setProperty("source.path", job.source.sourceFile.path)
        setProperty("source.name", job.source.displayName)
        setProperty("source.look", job.source.lookFile?.path.orEmpty())
        setProperty("source.kind", job.source.inputKind.name)
        setProperty("source.settings", SettingsCodec.encode(job.source.settings))
        setProperty("global.error", job.globalError.orEmpty())
        setProperty("output.format", job.outputFormat.name.lowercase())
        setProperty("output.png", (job.outputFormat == ExportFormat.PNG).toString())
        setProperty("output.longEdge", job.outputLongEdge?.toString().orEmpty())
        setProperty("output.sharpening", job.effectiveOutputSharpening.wireValue)
        if (job.outputFormat == ExportFormat.TIFF || job.effectiveTiffCompression != TiffCompression.DEFLATE) {
            setProperty("output.tiffCompression", job.effectiveTiffCompression.wireValue)
        }
        if (job.effectiveExportColorSpace != ExportColorSpace.SRGB) {
            setProperty("output.colorSpace", job.effectiveExportColorSpace.wireValue)
        }
        if (job.outputFormat.supportsJpegQuality || job.effectiveJpegQuality != ExportJpegQuality.DEFAULT) {
            setProperty("output.jpegQuality", job.effectiveJpegQuality.toString())
        }
        if (job.effectiveIncludeLocation) {
            setProperty("output.includeLocation", "true")
        }
        if (job.effectiveIncludeSerialNumbers) {
            setProperty("output.includeSerialNumbers", "true")
        }
        setProperty("output.destination", job.destination.orEmpty())
        setProperty("row.count", job.rows.size.toString())
        job.rows.forEachIndexed { index, row ->
            val prefix = "row.$index."
            setProperty(prefix + "id", row.id)
            setProperty(prefix + "path", row.target.sourceFile.path)
            setProperty(prefix + "name", row.target.displayName)
            setProperty(prefix + "uri", row.target.sourceUri.orEmpty())
            setProperty(prefix + "kind", row.target.inputKind.name)
            setProperty(prefix + "hdrSource", row.target.sourceIsHDR.toString())
            row.target.frozen?.let { frozen ->
                setProperty(prefix + "frozen.version", frozen.version.toString())
                setProperty(prefix + "frozen.settingsVersion", frozen.settingsVersion.toString())
                setProperty(prefix + "frozen.ordinal", frozen.ordinal.toString())
                setProperty(prefix + "frozen.settings", SettingsCodec.encode(frozen.settings))
                setProperty(prefix + "frozen.inputSHA256", frozen.inputSHA256)
                setProperty(prefix + "frozen.look", frozen.lookFile?.path.orEmpty())
                setProperty(prefix + "frozen.lookSHA256", frozen.lookSHA256.orEmpty())
                setProperty(prefix + "frozen.format", frozen.outputFormat.name.lowercase())
                setProperty(prefix + "frozen.longEdge", frozen.longEdge?.toString().orEmpty())
                setProperty(prefix + "frozen.outputSharpening", frozen.effectiveOutputSharpening.wireValue)
                if (frozen.outputFormat == ExportFormat.TIFF || frozen.effectiveTiffCompression != TiffCompression.DEFLATE) {
                    setProperty(prefix + "frozen.tiffCompression", frozen.effectiveTiffCompression.wireValue)
                }
                if (frozen.effectiveExportColorSpace != ExportColorSpace.SRGB) {
                    setProperty(prefix + "frozen.colorSpace", frozen.effectiveExportColorSpace.wireValue)
                }
                if (frozen.outputFormat.supportsJpegQuality || frozen.effectiveJpegQuality != ExportJpegQuality.DEFAULT) {
                    setProperty(prefix + "frozen.jpegQuality", frozen.effectiveJpegQuality.toString())
                }
                if (frozen.effectiveIncludeLocation) {
                    setProperty(prefix + "frozen.includeLocation", "true")
                }
                if (frozen.effectiveIncludeSerialNumbers) {
                    setProperty(prefix + "frozen.includeSerialNumbers", "true")
                }
            }
            putAll(rowState(row, prefix))
        }
    }

    fun rowState(row: BatchRow, prefix: String = "") = Properties().apply {
        setProperty(prefix + "status", row.status.name)
        setProperty(prefix + "error", row.error.orEmpty())
        setProperty(prefix + "output", row.outputName)
        setProperty(prefix + "output.uri", row.outputUri.orEmpty())
        setProperty(prefix + "output.ready", row.outputReady.toString())
    }

    fun readRow(properties: Properties, row: BatchRow, prefix: String = "") = row.copy(
        status = properties.getProperty(prefix + "status")?.let(BatchRowStatus::valueOf) ?: row.status,
        error = properties.getProperty(prefix + "error").orEmpty().ifBlank { null },
        outputName = properties.getProperty(prefix + "output", row.outputName),
        outputUri = properties.getProperty(prefix + "output.uri").orEmpty().ifBlank { null },
        outputReady = properties.getProperty(prefix + "output.ready", "false").toBoolean())

    fun readSnapshot(id: String, properties: Properties): BatchJob {
        val version = properties.getProperty("journal.version", "1").toIntOrNull()
        if (version == null || version !in 1..VERSION) throw IOException("Unsupported batch journal version: $version")
        val mode = BatchSettingsMode.decode(properties.getProperty("settings_mode"))
        if (mode == BatchSettingsMode.PER_TARGET_FROZEN && version < 4) throw IOException("Missing per-target journal version")
        val source = BatchSourceSnapshot(PhotoIdentity(properties.getProperty("source.identity")),
            File(properties.getProperty("source.path")), SettingsCodec.decode(properties.getProperty("source.settings")),
            properties.getProperty("source.name"), properties.getProperty("source.look").orEmpty().takeIf { it.isNotEmpty() }?.let(::File),
            properties.getProperty("source.kind").toInputKind())
        val count = properties.getProperty("row.count", "0").toInt()
        val targets = (0 until count).map { index ->
            val prefix = "row.$index."
            if (mode == BatchSettingsMode.UNIFORM_FROZEN && properties.stringPropertyNames().any { it.startsWith(prefix + "frozen.") })
                throw IOException("Frozen items require per-target mode")
            BatchTarget(PhotoIdentity(properties.getProperty(prefix + "id")), File(properties.getProperty(prefix + "path")),
                properties.getProperty(prefix + "name"), properties.getProperty(prefix + "uri").ifBlank { null },
                properties.getProperty(prefix + "kind").toInputKind(),
                if (mode == BatchSettingsMode.PER_TARGET_FROZEN) readFrozen(properties, prefix + "frozen.") else null,
                properties.getProperty(prefix + "hdrSource", "false").toBooleanStrict())
        }
        val format = if (version >= 2) ExportFormat.fromPersisted(properties.getProperty("output.format"))
            else if (properties.getProperty("output.png", "false").toBoolean()) ExportFormat.PNG else ExportFormat.JPEG
        val base = BatchJob(source, targets, id = id, outputFormat = format,
            outputLongEdge = properties.getProperty("output.longEdge").orEmpty().toIntOrNull()?.takeIf { ExportSize.isValid(it) },
            destination = properties.getProperty("output.destination").orEmpty().ifBlank { null }, settingsMode = mode,
            outputSharpening = OutputSharpening.fromWireValue(properties.getProperty("output.sharpening")),
            tiffCompression = TiffCompression.fromWireValue(properties.getProperty("output.tiffCompression")),
            exportColorSpace = ExportColorSpace.fromWireValue(properties.getProperty("output.colorSpace")),
            jpegQuality = decodeJpegQuality(properties.getProperty("output.jpegQuality"), "output.jpegQuality"),
            includeLocation = properties.getProperty("output.includeLocation", "false").toBoolean(),
            includeSerialNumbers = properties.getProperty("output.includeSerialNumbers", "false").toBoolean())
        if (mode == BatchSettingsMode.PER_TARGET_FROZEN && base.rows.size != count) throw IOException("Duplicate frozen target")
        return base.withRows(base.rows.mapIndexed { index, row -> readRow(properties, row, "row.$index.") },
            properties.getProperty("global.error").orEmpty().ifBlank { null }).also { it.validate() }
    }

    private fun readFrozen(properties: Properties, prefix: String): BatchFrozenSettings {
        fun field(name: String): String = properties.getProperty(prefix + name) ?: throw IOException("Missing frozen $name")
        return BatchFrozenSettings(version = field("version").toInt(), settingsVersion = field("settingsVersion").toInt(),
            ordinal = field("ordinal").toInt(), settings = SettingsCodec.decode(field("settings")),
            inputSHA256 = field("inputSHA256"), lookFile = field("look").ifBlank { null }?.let(::File),
            lookSHA256 = field("lookSHA256").ifBlank { null }, outputFormat = ExportFormat.fromPersisted(field("format")),
            longEdge = field("longEdge").takeIf { it.isNotEmpty() }?.toInt(),
            outputSharpening = OutputSharpening.fromWireValue(properties.getProperty(prefix + "outputSharpening")),
            tiffCompression = TiffCompression.fromWireValue(properties.getProperty(prefix + "tiffCompression")),
            exportColorSpace = ExportColorSpace.fromWireValue(properties.getProperty(prefix + "colorSpace")),
            jpegQuality = decodeJpegQuality(properties.getProperty(prefix + "jpegQuality"), prefix + "jpegQuality"),
            includeLocation = properties.getProperty(prefix + "includeLocation", "false").toBoolean(),
            includeSerialNumbers = properties.getProperty(prefix + "includeSerialNumbers", "false").toBoolean()).also { it.validate() }
    }

    private fun decodeJpegQuality(raw: String?, fieldName: String): Int {
        if (raw.isNullOrBlank()) return ExportJpegQuality.DEFAULT
        val parsed = raw.toIntOrNull() ?: throw IOException("Invalid $fieldName: $raw")
        if (parsed !in ExportJpegQuality.RANGE) throw IOException("Invalid $fieldName: $raw")
        return parsed
    }

    private fun String?.toInputKind(): PhotoInputKind = runCatching {
        PhotoInputKind.valueOf(this.orEmpty())
    }.getOrDefault(PhotoInputKind.RAW)
}
