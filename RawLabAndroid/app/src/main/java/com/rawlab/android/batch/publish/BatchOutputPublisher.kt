package com.rawlab.android.batch.publish

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import com.rawlab.android.R
import com.rawlab.android.batch.BatchJob
import com.rawlab.android.batch.BatchTarget
import com.rawlab.android.batch.asBatchOutputFailure
import com.rawlab.android.engine.HDRProcessingException
import com.rawlab.android.engine.NativeHDRImage
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.engine.NativeHDRBridge
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.photo.BatchGlobalFailure
import com.rawlab.android.photo.BatchPublicationUncertain
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.requireHDRDecodeVersion
import com.rawlab.android.photo.HDRSourceInfo
import java.io.Closeable
import java.io.File
import java.io.IOException

// ============================================================================
//  批量输出：Stage 1 解码准备、Stage 2 显影渲染、Stage 3 并发发布与唯一命名锁
// ============================================================================

internal class BatchOutputPublisher(
    private val context: Context,
    private val storage: PhotoStorage,
    private val processor: NativeProcessor,
    private val job: BatchJob,
    private val destination: Uri?,
    private val gpuMode: Int,
    private val cancellationGeneration: Long = -1L,
    private val decodeProcessorFactory: (() -> NativeProcessor)? = null,
) : Closeable {
    private val resolver = context.contentResolver
    private val decodeLock = Any()
    @Volatile private var decodeProcessor: NativeProcessor? = null
    @Volatile private var decodeCancelGen: Long = -1L
    @Volatile private var closed = false

    internal data class PreparedRender(
        val hdrInfo: HDRSourceInfo?,
        val hdrSource: NativeHDRImage? = null,
    ) : Closeable {
        override fun close() {
            hdrSource?.close()
        }
    }

    private fun obtainDecodeProcessor(): Pair<NativeProcessor, Long> = synchronized(decodeLock) {
        check(!closed) { "BatchOutputPublisher is closed" }
        val existing = decodeProcessor
        if (existing != null) return existing to decodeCancelGen
        val created = decodeProcessorFactory?.invoke()
            ?: NativeProcessor(NativeProcessor.CPU, storage.lensDatabase(), storage.cameraInputProfileDirectory)
        created.setGpuMode(NativeProcessor.CPU)
        val gen = created.cancellationGeneration()
        decodeProcessor = created
        decodeCancelGen = gen
        created to gen
    }

    fun cancelDecode() {
        synchronized(decodeLock) {
            decodeProcessor?.cancelPreview()
        }
    }

    override fun close() {
        val toClose = synchronized(decodeLock) {
            closed = true
            decodeProcessor.also { decodeProcessor = null }
        }
        toClose?.close()
    }

    fun prepare(target: BatchTarget, settings: EditSettings): PreparedRender {
        var decodedHdr: NativeHDRImage? = null
        try {
            val format = job.formatFor(target)
            val hdrInfo = NativeHDRBridge.probeSource(
                target.sourceFile,
                target.inputKind == com.rawlab.android.format.PhotoInputKind.RAW,
                settings.processing.version,
            )
            if (settings.isHDREditing) {
                require(format != ExportFormat.TIFF) { "16-bit TIFF export is not supported in HDR mode" }
                requireNotNull(hdrInfo) { "HDR editing requires an HDR source" }
                val edge = job.longEdgeFor(target) ?: 0
                if (edge !in 0..65535) throw IOException("Invalid output size")
                if (gpuMode == NativeProcessor.FORCE) throw HDRProcessingException(2, 13, 6)
                settings.requireHDRDecodeVersion(hdrInfo.isProRAW)
                if (!(hdrInfo.isProRAW && format in setOf(
                        com.rawlab.android.format.ExportFormat.HDR_JPEG,
                        com.rawlab.android.format.ExportFormat.JPEG,
                    ))
                ) {
                    decodedHdr = if (hdrInfo.isCameraRaw) {
                        val (decProc, decGen) = obtainDecodeProcessor()
                        val rawDetail = if (!hdrInfo.isProRAW && hdrInfo.cameraProcessingVersion == 4) settings.rawDetail else true
                        decProc.decodeHDRCamera(
                            target.sourceFile, hdrInfo, 0, decGen,
                            requireNotNull(settings.hdr).cameraSettings, storage.hdrCameraProfileDirectory,
                            rawDetail = rawDetail,
                        )
                    } else {
                        try {
                            NativeHDRBridge.decode(target.sourceFile, hdrInfo, 0, 0L, -1L)
                        } catch (error: Throwable) {
                            val isOom = error is OutOfMemoryError ||
                                (error is HDRProcessingException && (error.status == 4 || error.reason == 10))
                            if (format != com.rawlab.android.format.ExportFormat.HDR_JPEG || !isOom) throw error
                            null
                        }
                    }
                }
            }
            return PreparedRender(hdrInfo, decodedHdr)
        } catch (error: Throwable) {
            decodedHdr?.close()
            throw asBatchOutputFailure(error)
        }
    }

    fun disposePrepared(preparedObj: Any?) {
        (preparedObj as? PreparedRender)?.close()
    }

    fun render(target: BatchTarget, settings: EditSettings): File =
        renderPrepared(target, settings, null)

    fun renderPrepared(target: BatchTarget, settings: EditSettings, preparedObj: Any?): File {
        val format = job.formatFor(target)
        val outputSharpening = job.outputSharpeningFor(target)
        val temporary = File.createTempFile("render-", format.suffix, context.filesDir)
            .also(com.rawlab.android.photo.WorkingCopyCleanup::protect)
        val ownPrepared = preparedObj == null
        val prepared = (preparedObj as? PreparedRender) ?: try {
            prepare(target, settings)
        } catch (error: Throwable) {
            temporary.delete()
            throw error
        }
        try {
            val hdrInfo = prepared.hdrInfo
            if (settings.isHDREditing) {
                require(format != ExportFormat.TIFF) { "16-bit TIFF export is not supported in HDR mode" }
                requireNotNull(hdrInfo) { "HDR editing requires an HDR source" }
                val edge = job.longEdgeFor(target) ?: 0
                if (edge !in 0..65535) throw IOException("Invalid output size")
                if (gpuMode == NativeProcessor.FORCE) throw HDRProcessingException(2, 13, 6)
                settings.requireHDRDecodeVersion(hdrInfo.isProRAW)
                val generation = cancellationGeneration
                processor.setGpuMode(NativeProcessor.CPU)
                processor.releaseRasterCache()
                com.rawlab.android.engine.HDRSourceCache.clear()
                if (hdrInfo.isProRAW && format in setOf(com.rawlab.android.format.ExportFormat.HDR_JPEG, com.rawlab.android.format.ExportFormat.JPEG)) {
                    processor.exportProRAW(target.sourceFile, hdrInfo, settings, temporary,
                        format == com.rawlab.android.format.ExportFormat.HDR_JPEG, edge, generation, storage.hdrLookDirectory,
                        outputSharpening = outputSharpening,
                        jpegQuality = job.jpegQualityFor(target),
                        includeLocation = job.includeLocationFor(target),
                        includeSerialNumbers = job.includeSerialNumbersFor(target))
                    return temporary
                }
                val rawDetail = if (hdrInfo.isCameraRaw && !hdrInfo.isProRAW && hdrInfo.cameraProcessingVersion == 4) settings.rawDetail else true
                val canStreamRaster = format == com.rawlab.android.format.ExportFormat.HDR_JPEG && !hdrInfo.isCameraRaw && !hdrInfo.isProRAW
                try {
                    val source = prepared.hdrSource ?: if (hdrInfo.isCameraRaw) processor.decodeHDRCamera(target.sourceFile, hdrInfo, 0, generation,
                        requireNotNull(settings.hdr).cameraSettings, storage.hdrCameraProfileDirectory, rawDetail = rawDetail)
                        else NativeHDRBridge.decode(target.sourceFile, hdrInfo, 0, processor.sessionHandle(), generation)
                    val rendered = try {
                        processor.setGpuMode(NativeProcessor.CPU)
                        processor.renderHDR(source, requireNotNull(settings.hdr).copy(geometry = settings.geometry), edge, generation,
                            storage.hdrLookDirectory, outputSharpening = outputSharpening)
                    } finally {
                        if (prepared.hdrSource == null) source.close()
                    }
                    try {
                        val metadata = target.sourceFile.takeUnless { hdrInfo.isCameraRaw && !hdrInfo.isProRAW }
                        val includeLocation = job.includeLocationFor(target)
                        val includeSerialNumbers = job.includeSerialNumbersFor(target)
                        val jpegQuality = job.jpegQualityFor(target)
                        if (format == com.rawlab.android.format.ExportFormat.HDR_JPEG)
                            NativeHDRBridge.exportJpeg(rendered, metadata, temporary,
                                session = processor.sessionHandle(), cancellationGeneration = generation,
                                includeLocation = includeLocation, includeSerialNumbers = includeSerialNumbers,
                                jpegQuality = jpegQuality)
                        else NativeHDRBridge.exportSdr(rendered, metadata, temporary, format.nativeValue,
                            session = processor.sessionHandle(), cancellationGeneration = generation,
                            includeLocation = includeLocation, includeSerialNumbers = includeSerialNumbers,
                            jpegQuality = jpegQuality)
                    } finally { rendered.close() }
                } catch (error: Throwable) {
                    val isOom = error is OutOfMemoryError ||
                        (error is HDRProcessingException && (error.status == 4 || error.reason == 10))
                    if (!canStreamRaster || !isOom) throw error
                    prepared.close()
                    com.rawlab.android.engine.HDRSourceCache.clear()
                    processor.exportRasterStream(target.sourceFile, hdrInfo, settings, temporary,
                        true, edge, generation, storage.hdrLookDirectory,
                        outputSharpening = outputSharpening,
                        jpegQuality = job.jpegQualityFor(target),
                        includeLocation = job.includeLocationFor(target),
                        includeSerialNumbers = job.includeSerialNumbersFor(target))
                }
                return temporary
            }
            val tiffCompression = job.tiffCompressionFor(target)
            val exportColorSpace = if (format.supportsExportColorSpace) {
                job.exportColorSpaceFor(target)
            } else {
                ExportColorSpace.SRGB
            }
            val backend = processor.export(target.sourceFile, job.lookFor(target), settings,
                temporary, format, job.longEdgeFor(target), target.inputKind, cancellationGeneration,
                outputSharpening, tiffCompression, exportColorSpace,
                job.jpegQualityFor(target),
                job.includeLocationFor(target), job.includeSerialNumbersFor(target))
            android.util.Log.i("RawLabBatch", "job=${job.id} exportBackend=$backend")
            return temporary
        } catch (error: Throwable) {
            temporary.delete()
            throw asBatchOutputFailure(error)
        } finally {
            if (ownPrepared) prepared.close()
        }
    }


    fun publish(rendered: File, outputName: String, checkpoint: (String) -> Unit) {
        try {
            if (destination == null) {
                if (android.os.Build.VERSION.SDK_INT < 29) throw BatchGlobalFailure(AppStrings.text(R.string.message_saving_to_the_photo_gallery_requires_android))
                storage.saveAlbum(rendered, job.outputFormat, outputName) { checkpoint(it.toString()) }
            } else {
                saveDocumentChild(destination, rendered, outputName) { checkpoint(it.toString()) }
            }
        } catch (error: BatchPublicationUncertain) {
            throw error
        } catch (error: Exception) {
            throw BatchGlobalFailure(AppStrings.format(R.string.message_output_storage_failed, error.message.orEmpty()), error)
        }
    }

    private fun saveDocumentChild(tree: Uri, file: File, name: String, onCreated: (Uri) -> Unit): Uri {
        val child = reserveUniqueChildDocument(
            readExistingNames = {
                val children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))
                val names = mutableSetOf<String>()
                resolver.query(children, arrayOf(DocumentsContract.Document.COLUMN_DISPLAY_NAME), null, null, null)?.use { cursor ->
                    while (cursor.moveToNext()) names += cursor.getString(0).lowercase()
                } ?: throw IOException(AppStrings.text(R.string.message_unable_to_read_output_directory))
                names
            },
            createDocument = { candidate ->
                val parent = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))
                DocumentsContract.createDocument(resolver, parent, job.outputFormat.mimeType, candidate)
                    ?: throw IOException("Cannot create output document")
            },
            requestedName = name,
        )
        try {
            onCreated(child)
            val output = resolver.openOutputStream(child, "wt") ?: throw IOException("Cannot open output document")
            output.use { outputStream -> file.inputStream().use { it.copyTo(outputStream) } }
            return child
        } catch (error: Exception) {
            if (!runCatching { DocumentsContract.deleteDocument(resolver, child) }.getOrDefault(false)) throw BatchPublicationUncertain(AppStrings.text(R.string.message_writing_was_incomplete_and_cleanup_failed_check), error)
            throw BatchGlobalFailure(AppStrings.format(R.string.message_unable_to_write_to_output_directory, error.message.toString()), error)
        }
    }

    companion object {
        private val destinationNameLock = Any()

        internal fun <R> reserveUniqueChildDocument(
            readExistingNames: () -> Set<String>,
            createDocument: (String) -> R,
            requestedName: String,
        ): R = synchronized(destinationNameLock) {
            val names = readExistingNames()
            var candidate = requestedName
            var suffix = 2
            while (candidate.lowercase() in names) {
                candidate = "${requestedName.substringBeforeLast('.')}-${suffix++}.${requestedName.substringAfterLast('.')}"
            }
            createDocument(candidate)
        }
    }
}
