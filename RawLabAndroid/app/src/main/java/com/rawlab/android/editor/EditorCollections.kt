package com.rawlab.android.editor

import com.rawlab.android.engine.requireAsset

import android.net.Uri
import com.rawlab.android.batch.*
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.ExportJpegQuality
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.photo.SystemPhotoStorageFull
import com.rawlab.android.photo.WorkingCopyStorageFull
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.HDRModeError
import com.rawlab.android.settings.PhotoEditState
import com.rawlab.android.settings.requireHDRDecodeVersion
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import java.io.File

internal class EditorCollections(private val storage: PhotoStorage, parentScope: CoroutineScope,
    private val journalRoot: File, readRecord: (PhotoIdentity, Boolean) -> PhotoEditState,
    editGeneration: (PhotoIdentity) -> Long,
    private val captureActiveValidation: () -> (String) -> Unit,
    private val awaitPendingEdits: suspend () -> Unit = {},
    private val canRelease: (ImportedPhoto) -> Boolean,
) {
    private val scope = CoroutineScope(parentScope.coroutineContext + SupervisorJob(parentScope.coroutineContext[Job]))
    private val mutable = MutableStateFlow(BatchSelectionState())
    val state = mutable.asStateFlow()
    private val imported = java.util.concurrent.ConcurrentHashMap<String, ImportedPhoto>()
    private val deferredRelease = java.util.concurrent.ConcurrentHashMap<String, ImportedPhoto>()
    private data class SourceValidation(val stamp: () -> Unit, val content: () -> Unit)
    private val validators = java.util.concurrent.ConcurrentHashMap<String, SourceValidation>()
    private val exporter = BatchSelectionExport(journalRoot, readRecord, storage::lookPath, ::validate, { target, settings ->
        val info = imported[target.id]?.hdrSource ?: throw HDRModeError.UnsupportedSource
        settings.requireHDRDecodeVersion(info.isProRAW)
        val hdr = requireNotNull(settings.hdr)
        require(hdr.cameraSettings.isDefault || info.isCameraRaw && !info.isProRAW)
        hdr.cameraSettings.cameraProfile?.requireAsset(storage.hdrCameraProfileDirectory)
        val look = hdr.lookSettings
        if (!look.assetIsAvailable(storage.hdrLookDirectory))
            throw com.rawlab.android.adjustments.AdjustmentTransferException(
                com.rawlab.android.adjustments.AdjustmentFailure.MISSING_LOOK, look.name ?: "HDR LUT")
    }, editGeneration, validateInputProfile = { profile ->
        try {
            com.rawlab.android.engine.CameraInputProfileStore.verifiedFile(profile, storage.cameraInputProfileDirectory)
        } catch (e: com.rawlab.android.engine.CameraInputProfileStoreError) {
            throw IllegalStateException(e.localizedMessage(storage.appContext), e)
        }
    })

    fun close(onReleased: () -> Unit) {
        val job = scope.coroutineContext[Job]!!
        job.invokeOnCompletion { onReleased() }; job.cancel()
    }
    fun photo(id: String) = imported[id]
    fun owns(file: File) = imported.values.any { it.file == file } || deferredRelease.containsKey(file.absolutePath)
    fun ownedFiles(): Set<File> = (imported.values.map { it.file } + deferredRelease.values.map { it.file }).toSet()
    fun releaseDeferred() {
        deferredRelease.entries.removeAll { (_, photo) ->
            if (imported.values.any { it.file == photo.file }) true
            else if (canRelease(photo)) { photo.file.delete(); true } else false
        }
    }
    fun select(id: String, selected: Boolean) { if (!mutable.value.busy) mutable.update { it.select(id, selected) } }
    fun selectAll(selected: Boolean) { if (!mutable.value.busy) mutable.update {
        it.copy(selected = if (selected) it.photos.mapTo(mutableSetOf()) { row -> row.id } else emptySet())
    } }
    fun remove(id: String) {
        if (mutable.value.busy) return
        imported.remove(id)?.let {
            if (canRelease(it)) it.file.delete() else deferredRelease[it.file.absolutePath] = it
        }
        validators.remove(id)
        mutable.update { it.remove(id) }
    }
    fun opened(id: String) { mutable.update { if (it.photos.any { photo -> photo.id == id }) it.beginEditing(id) else it.returnToCollection() } }
    fun returnToCollection() { mutable.update { it.returnToCollection() } }
    fun synchronized(id: java.util.UUID, changed: Boolean) { mutable.update { it.recordSynchronization(id, changed) } }
    fun failure(message: String?) { mutable.update { it.copy(error = message) } }
    fun validate(target: BatchTarget) = validate(target, content = true)
    fun validateForCommit(target: BatchTarget) = validate(target, content = false)
    private fun validate(target: BatchTarget, content: Boolean) {
        val retained = imported[target.id] ?: error("Photo source is unavailable")
        check(retained.file == target.sourceFile) { "Photo source changed" }
        val validation = validators.getValue(target.id)
        if (content) validation.content() else validation.stamp()
    }
    fun add(uris: List<Uri>, current: ImportedPhoto? = null) {
        if (mutable.value.busy) return
        mutable.update { it.copy(busy = true, error = null) }
        scope.launch {
            val additions = mutableListOf<BatchTarget>()
            val failures = mutableMapOf<String, String>()
            var globalError: String? = null
            withContext(Dispatchers.IO) { synchronized(storage) {
                val distinctUris = uris.distinct()
                val pendingImportUris = distinctUris.filter { uri ->
                    val id = uri.toString()
                    imported[id] == null && current?.takeIf { it.identity.value == id } == null
                }
                try {
                    storage.preflightImportSpace(pendingImportUris)
                } catch (_: WorkingCopyStorageFull) {
                    globalError = com.rawlab.android.i18n.AppStrings.text(com.rawlab.android.R.string.system_open_storage_full)
                    return@synchronized
                } catch (_: SystemPhotoStorageFull) {
                    globalError = com.rawlab.android.i18n.AppStrings.text(com.rawlab.android.R.string.system_open_storage_full)
                    return@synchronized
                }
                for (uri in distinctUris) {
                    try {
                        val id = uri.toString()
                        val photo = imported[id] ?: current?.takeIf { it.identity.value == id } ?: storage.import(uri)
                        val validate = validators[id] ?: run {
                            val stamp = EditorAdjustmentHistory.sourceValidation(photo)
                            val hash = BatchFrozenSettings.checksum(photo.file)
                            val checkSource: () -> Unit = { stamp(); check(BatchFrozenSettings.checksum(photo.file) == hash) { "Photo source changed" } }
                            SourceValidation(stamp, checkSource)
                        }
                        validate.content()
                        imported[id] = photo; validators[id] = validate
                        additions += BatchTarget(photo.identity, photo.file, photo.name, photo.uri.toString(), photo.inputKind,
                            sourceIsHDR = photo.isHDRSource)
                    } catch (error: Exception) {
                        val id = uri.toString()
                        failures[id] = error.message ?: error.javaClass.simpleName
                        // 保留失败 URI 的位置，恢复授权后可明确重试；该占位路径从不作为已验证输入。
                        val missing = File(journalRoot, "unavailable/${java.util.UUID.nameUUIDFromBytes(id.toByteArray())}")
                        additions += BatchTarget(PhotoIdentity(id), imported[id]?.file ?: missing,
                            imported[id]?.name ?: uri.lastPathSegment.orEmpty(), id,
                            imported[id]?.inputKind ?: com.rawlab.android.format.PhotoInputKind.RAW)
                    }
                }
            } }
            mutable.update {
                if (globalError != null) it.copy(busy = false, error = globalError)
                else it.acceptImports(additions, failures).copy(busy = false)
            }
        }
    }
    fun refresh() {
        if (mutable.value.busy) return
        val photos = mutable.value.photos
        scope.launch {
            val failures = withContext(Dispatchers.IO) { photos.mapNotNull { target ->
                runCatching { validate(target) }.exceptionOrNull()?.let { target.id to (it.message ?: "Photo source unavailable") }
            }.toMap() }
            mutable.update { it.copy(failures = failures.filterKeys { id -> it.photos.any { photo -> photo.id == id } }) }
        }
    }
    fun prepare(skipping: Set<String>, format: ExportFormat, longEdge: Int?, destination: Uri?,
        completed: (CollectionExportReview?) -> Unit,
        outputSharpening: com.rawlab.android.format.OutputSharpening = com.rawlab.android.format.OutputSharpening.OFF,
        tiffCompression: TiffCompression = TiffCompression.DEFLATE,
        exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
        includeLocation: Boolean = false,
        includeSerialNumbers: Boolean = false,
        jpegQuality: Int = ExportJpegQuality.DEFAULT) {
        if (mutable.value.busy) { completed(null); return }
        val selection = mutable.value
        mutable.update { it.copy(busy = true, error = null) }
        scope.launch {
            val review = try {
                prepareCollectionReview(awaitPendingEdits, captureActiveValidation) { validateActive ->
                    withContext(Dispatchers.IO) { synchronized(storage) {
                        exporter.prepare(selection, skipping, format, longEdge, destination?.toString(),
                            outputSharpening, tiffCompression, exportColorSpace, jpegQuality,
                            includeLocation, includeSerialNumbers, validateActive)
                    } }
                }
            } catch (error: Exception) { failure(error.message); null }
            finally { mutable.update { it.copy(busy = false) } }
            completed(review)
        }
    }
    fun freeze(review: CollectionExportReview, isCurrent: () -> Boolean = { true }, completed: (BatchJob?) -> Unit) {
        if (mutable.value.busy) { completed(null); return }
        val selection = mutable.value
        val active = captureActiveValidation()
        val validateActive: (String) -> Unit = { id ->
            check(isCurrent()) { "Review the selected photos again" }
            active(id)
        }
        mutable.update { it.copy(busy = true, error = null) }
        scope.launch {
            val job = try {
                withContext(Dispatchers.IO) { synchronized(storage) { exporter.freeze(selection, review, validateActive) } }
            } catch (error: Exception) { failure(error.message); null }
            finally { mutable.update { it.copy(busy = false) } }
            completed(job)
        }
    }
}

data class CollectionSynchronization(val sourceIdentity: String, val sourceName: String,
    val payload: com.rawlab.android.adjustments.AdjustmentPayload, val targets: List<Uri>)

data class CollectionExportFlow(val preparing: Boolean = false, val freezing: Boolean = false,
    val review: CollectionExportReview? = null)

// 纯模型保留可测试的错误信息；界面统一转换为应用当前语言。
internal fun collectionMessage(message: String): String {
    val resource = when (message) {
        "Invalid output size" -> com.rawlab.android.R.string.output_size_error
        "16-bit TIFF export is not supported in HDR mode" -> com.rawlab.android.R.string.hdr_tiff_unsupported
        "Photo look is unavailable" -> com.rawlab.android.R.string.collection_look_unavailable
        "Photo look changed" -> com.rawlab.android.R.string.collection_look_changed
        "Review the selected photos again" -> com.rawlab.android.R.string.collection_selection_changed
        "Photo source changed", "The original photo changed. Select it again." -> com.rawlab.android.R.string.collection_source_changed
        "Photo source unavailable", "Photo source is unavailable", "Photo left the collection" -> com.rawlab.android.R.string.collection_source_unavailable
        "Cannot create batch inputs" -> com.rawlab.android.R.string.collection_storage_error
        "Apply, discard or skip this photo's draft" -> com.rawlab.android.R.string.collection_draft_error
        "Choose a source photo first" -> com.rawlab.android.R.string.collection_choose_source
        "No targets remain after excluding the source photo" -> com.rawlab.android.R.string.collection_no_sync_targets
        "Close the current export task first" -> com.rawlab.android.R.string.collection_existing_job
        "Photo adjustments changed after they were read", "This adjustment operation is no longer current." ->
            com.rawlab.android.R.string.transfer_conflict_message
        "Undo or redo the photo's edits in history order." -> com.rawlab.android.R.string.transfer_history_order_message
        else -> return com.rawlab.android.i18n.AppStrings.text(com.rawlab.android.R.string.process_error) + "\n" + message
    }
    return com.rawlab.android.i18n.AppStrings.text(resource)
}
