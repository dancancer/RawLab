package com.rawlab.android.editor

import com.rawlab.android.editor.render.ExportDestinationCleanup
import com.rawlab.android.editor.render.PreviewDetailOverlay
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.render.Work
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.ExportSize
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.R
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LookChoice
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.isolatingMaskLayer
import com.rawlab.android.looks.ManagedLook
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.looks.DcpImportChoices
import com.rawlab.android.looks.LUTCompatibility
import android.net.Uri
import com.rawlab.android.settings.AdjustmentOperationExpiredException
import kotlinx.coroutines.CancellationException

sealed interface PendingXmpLook {
    val sourceName: String
    val sourceHash: String

    data class EnhancedProfile(
        override val sourceName: String,
        val conversion: com.rawlab.android.looks.XmpEnhancedProfileConversion,
    ) : PendingXmpLook {
        override val sourceHash: String
            get() = conversion.report.sourceSHA256?.takeIf { it.isNotEmpty() } ?: sourceName
    }

    data class ParametricRouting(
        override val sourceName: String,
        val inspection: com.rawlab.android.looks.XmpInspectionResult,
    ) : PendingXmpLook {
        override val sourceHash: String
            get() = "parametric:$sourceName"
    }
}

sealed interface PendingLookImport {
    val uri: Uri
    val name: String
}

data class PendingLookCompatibility(
    override val uri: Uri,
    override val name: String,
    val draft: LUTCompatibility,
    val xmp: PendingXmpLook? = null,
) : PendingLookImport

data class PendingDcpImport(
    override val uri: Uri,
    override val name: String,
    val needsCurve: Boolean,
    val needsBlackChoice: Boolean,
    val choices: DcpImportChoices?
) : PendingLookImport

enum class Operation { NONE, IMPORT, IMPORT_LOOK, PREPARE_EXPORT, PICK_EXPORT, EXPORT }
enum class SingleExportStep { NONE, PREPARING, OPTIONS, PICKING_DESTINATION, WRITING }
enum class EditSaveState { NONE, RESTORED, SAVED, FAILED }

internal class PendingPhotoImport {
    private var identity: PhotoIdentity? = null

    fun begin(identity: PhotoIdentity) { this.identity = identity }
    fun clear() { identity = null }
    fun complete(identity: PhotoIdentity): Boolean {
        if (this.identity != identity) return false
        this.identity = null
        return true
    }
}


data class EditorState(
    val photo: ImportedPhoto? = null,
    val edits: EditSettings = EditSettings(),
    val looks: List<LookChoice> = LookChoice.builtIns,
    val unreadableLooks: List<com.rawlab.android.looks.UnreadableLook> = emptyList(),
    val recentLookIds: List<String> = emptyList(),
    val preview: PreviewPair? = null,
    val detail: PreviewDetailOverlay? = null,
    val detailTiles: List<PreviewDetailOverlay> = emptyList(),
    val operation: Operation = Operation.NONE,
    val exportStep: SingleExportStep = when (operation) {
        Operation.PREPARE_EXPORT -> SingleExportStep.PREPARING
        Operation.PICK_EXPORT -> SingleExportStep.OPTIONS
        Operation.EXPORT -> SingleExportStep.WRITING
        else -> SingleExportStep.NONE
    },
    val rendering: Boolean = false,
    val autoAdjusting: Boolean = false,
    val previewResizePending: Boolean = false,
    val exact: Boolean = false,
    val lookDegraded: Boolean = false,
    val error: String? = null,
    /** 上一次打开新照片没有成功；与 [error] 分开，原来那张照片仍能正常编辑。 */
    val openFailure: String? = null,
    val retryLegacyX3f: Boolean = false,
    val recoverUnusableRecord: Boolean = false,
    val saveState: EditSaveState = EditSaveState.NONE,
    val saveError: String? = null,
    val message: String? = null,
    val lookImportReport: String? = null,
    val importingHDRCameraProfile: Boolean = false,
    val importingHDRLook: Boolean = false,
    val hdrCameraDraft: HDRCameraPanelDraft? = null,
    val pendingLookImports: List<PendingLookImport> = emptyList(),
    val lookImportPreparing: Boolean = false,
    val gpuEnabled: Boolean = true,
    val draft: AdjustmentDraft? = null,
    val adjustmentRevision: Long = 0,
    val committingAdjustments: Boolean = false,
    val processingMigration: com.rawlab.android.settings.ProcessingMigrationReceipt? = null,
    val matchingProcessing: Boolean = false,
    val exportProgress: Float? = null,
    val dngEmbeddedProfiles: List<com.rawlab.android.engine.DngEmbeddedProfileEntry> = emptyList(),
    val importedInputProfiles: List<com.rawlab.android.engine.StoredCameraInputProfileRecord> = emptyList(),
    val inputProfileMissing: Boolean = false,
    val inputProfileError: String? = null,
    val importingInputProfile: Boolean = false,
    val defaultCaptureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(),
    val baselineCaptureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(),
    /** 临时「只看这一层」的图层编号；仅作用于画布预览，不进编辑、撤销或草稿。 */
    val isolatedMaskLayerId: String? = null,
) {
    val hdrCameraDraftSettings get() = edits.hdr?.cameraSettings?.let { baseline ->
        photo?.let { hdrCameraDraft?.valueFor(it.identity, baseline) } ?: baseline
    }
    val hasBlockingError: Boolean get() = error != null && !lookDegraded
    /** 画面真的没画出来。[error] 也装着导出、外观库等失败，那时画面没有问题；还在显影时也不算。 */
    val previewOutdated: Boolean get() = photo != null && hasBlockingError && !exact && !rendering
    val canBeginDraft: Boolean get() = photo != null && preview != null && exact && !rendering && !autoAdjusting && !previewResizePending &&
        operation == Operation.NONE && !committingAdjustments && draft == null && saveState != EditSaveState.FAILED
    val autoAdjustDisabledReason: com.rawlab.android.engine.AutoAdjustDisabledReason?
        get() = com.rawlab.android.engine.autoAdjustDisabledReason(photo, edits)
    val canAutoAdjust: Boolean get() = canBeginDraft && autoAdjustDisabledReason == null
    val canExport: Boolean get() = canBeginDraft && !lookDegraded
    val controlsEnabled get() = photo != null && operation == Operation.NONE && !committingAdjustments
    val exportOptionsVisible: Boolean get() = operation == Operation.PICK_EXPORT && exportStep == SingleExportStep.OPTIONS
    val visibleEdits get() = draft?.project(edits) ?: edits
    /** 当前生效的「只看这一层」编号：仅在非 HDR 的局部蒙版工具内且该图层仍存在时有效。 */
    val activeIsolatedMaskLayerId: String?
        get() {
            val id = isolatedMaskLayerId ?: return null
            val activeDraft = draft ?: return null
            if (activeDraft.group != AdjustmentGroup.LOCAL_MASKS || visibleEdits.isHDREditing) return null
            return id.takeIf { activeDraft.value.localMasks.layers.any { layer -> layer.id == id } }
        }
    /** 专供画布预览与 100% 清晰小块的参数入口；导出、保存、快照、外观小图与复制粘贴仍读 [edits]/[visibleEdits]。 */
    val canvasPreviewEdits: EditSettings
        get() = activeIsolatedMaskLayerId?.let { visibleEdits.isolatingMaskLayer(it) } ?: visibleEdits
    val draftReady get() = draft != null && controlsEnabled && exact && !rendering && !previewResizePending && !hasBlockingError
    val canApplyDraft get() = draftReady && draft?.changed == true
}

internal data class EditorMutation(val state: EditorState, val preview: EditSettings?, val blockedRecipeSelection: Boolean = false)

internal object EditorStateReducer {
    fun renderFinished(current: EditorState): EditorState = current.copy(
        operation = if (current.operation == Operation.IMPORT_LOOK) Operation.IMPORT_LOOK else Operation.NONE,
        exportStep = SingleExportStep.NONE,
        exportProgress = null,
        rendering = false,
        autoAdjusting = false,
    )

    fun lateExportCompleted(current: EditorState, done: String): EditorState = current.copy(message = done)

    fun looksLoaded(current: EditorState, loaded: com.rawlab.android.looks.LookLibraryEntries): EditorState =
        looksLoaded(current, loaded.looks).copy(unreadableLooks = loaded.unreadable)

    fun looksLoaded(current: EditorState, loaded: List<LookChoice>): EditorState {
        val loadedIds = loaded.mapTo(mutableSetOf()) { it.id }
        val pending = current.looks.filter { it.managed && it.id !in loadedIds }
        return current.copy(looks = loaded + pending)
    }

    fun lookImported(current: EditorState, look: ManagedLook): EditorMutation {
        val selected = try { current.visibleEdits.selectFilm(look.id, current.preview?.tint,
            current.preview?.temperature, current.photo?.inputKind ?: PhotoInputKind.RAW) }
            catch (_: IllegalArgumentException) { null }
        val edits = selected ?: current.visibleEdits
        val draft = current.draft?.update(edits)
        val hasPhoto = current.photo != null
        val state = current.copy(
            looks = current.looks.filterNot { it.id == look.id } + LookChoice(look.id, look.name, managed = true, appearanceUnverified = look.appearanceUnverified, compatibilityMode = look.compatibilityMode),
            edits = if (draft == null) edits else current.edits,
            draft = draft,
            operation = Operation.NONE,
            exportStep = SingleExportStep.NONE,
            rendering = if (selected != null && hasPhoto) true else current.rendering,
            exact = if (selected != null && hasPhoto) false else current.exact,
            lookDegraded = if (selected == null) current.lookDegraded else false,
            error = if (selected == null) current.error else null,
        )
        return EditorMutation(state, selected?.takeIf { hasPhoto }, blockedRecipeSelection = selected == null)
    }

    fun lookRenamed(current: EditorState, look: ManagedLook): EditorMutation {
        val state = current.copy(
            looks = current.looks.map { if (it.id == look.id) LookChoice(look.id, look.name, managed = true, appearanceUnverified = look.appearanceUnverified, compatibilityMode = look.compatibilityMode) else it },
            operation = Operation.NONE,
            exportStep = SingleExportStep.NONE,
            error = if (current.lookDegraded) current.error else null,
        )
        return EditorMutation(state, null)
    }

    fun lookDeleted(current: EditorState, id: String): EditorMutation {
        val selected = current.edits.film == id
        val rerender = selected && current.photo != null
        val edits = if (selected) current.edits.copy(film = "neutral") else current.edits
        val state = current.copy(
            looks = current.looks.filterNot { it.id == id },
            edits = edits,
            operation = Operation.NONE,
            exportStep = SingleExportStep.NONE,
            rendering = if (rerender) true else current.rendering,
            exact = if (rerender) false else current.exact,
            lookDegraded = if (selected) false else current.lookDegraded,
            error = if (!selected && current.lookDegraded) current.error else null,
        )
        return EditorMutation(state, edits.takeIf { rerender })
    }

    fun hdrLookImportFinished(current: EditorState, outcome: Result<*>, cancelled: String, unavailable: String): EditorState {
        val ready = current.copy(
            importingHDRLook = false,
            operation = if (current.operation == Operation.IMPORT_LOOK) Operation.NONE else current.operation,
            exportStep = if (current.operation == Operation.IMPORT_LOOK) SingleExportStep.NONE else current.exportStep,
        )
        val failure = outcome.exceptionOrNull() ?: return ready
        return if (failure is AdjustmentOperationExpiredException || failure is CancellationException) ready.copy(message = cancelled)
        else ready.copy(error = unavailable)
    }
}

internal fun EditorState.resetContext(): EditorResetContext = EditorResetContext(
    photo?.inputKind ?: com.rawlab.android.format.PhotoInputKind.RAW,
    EditSettings().withCaptureSharpening(defaultCaptureSharpening),
    preview?.takeIf { it.temperature.isFinite() && it.tint.isFinite() }
        ?.let { AsShotWhiteBalance(it.temperature, it.tint) },
    edits.recipeID?.let(::setOf) ?: emptySet(),
    com.rawlab.android.engine.AnalogBridge.isAvailable(),
    isX3f = photo?.isX3f == true,
    isProRAW = photo?.hdrSource?.isProRAW == true,
    isCameraRawHDR = photo?.let { it.isCameraRawHDR && it.hdrSource?.isProRAW != true } == true,
)

internal sealed interface ExportSubmission {
    data class Ready(val work: Work.Export, val state: EditorState) : ExportSubmission
    data class Rejected(
        val state: EditorState,
        val errorKey: Int? = null,
        val refreshPreviewSize: Boolean = false,
    ) : ExportSubmission
}

internal fun prepareExportSubmission(
    current: EditorState,
    destination: Uri?,
    format: ExportFormat,
    longEdge: Int?,
    gpuMode: Int,
    cleanup: ExportDestinationCleanup,
    disposed: Boolean = false,
    outputSharpening: OutputSharpening = OutputSharpening.OFF,
    tiffCompression: TiffCompression = TiffCompression.DEFLATE,
    exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
    jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT,
    includeLocation: Boolean = false,
    includeSerialNumbers: Boolean = false,
): ExportSubmission {
    val photo = current.photo
    if (disposed || current.operation != Operation.PICK_EXPORT || photo == null || current.lookDegraded) {
        cleanup.scheduleDelete(destination, photo?.uri)
        return ExportSubmission.Rejected(current)
    }
    if (current.edits.isHDREditing && format == ExportFormat.TIFF) {
        cleanup.scheduleDelete(destination, photo.uri)
        return ExportSubmission.Rejected(
            current.copy(operation = Operation.NONE, exportStep = SingleExportStep.NONE),
            errorKey = R.string.hdr_tiff_unsupported,
        )
    }
    if (destination == null && !format.allowsGallery) {
        return ExportSubmission.Rejected(
            current.copy(operation = Operation.NONE, exportStep = SingleExportStep.NONE),
            errorKey = R.string.dng_file_only,
        )
    }
    if (!ExportSize.isValid(longEdge)) {
        cleanup.scheduleDelete(destination, photo.uri)
        return ExportSubmission.Rejected(
            current.copy(operation = Operation.NONE, exportStep = SingleExportStep.NONE),
            errorKey = R.string.output_size_error,
            refreshPreviewSize = true,
        )
    }
    val effectiveSharpening = if (format == ExportFormat.DNG) OutputSharpening.OFF else outputSharpening
    val effectiveCompression = if (format == ExportFormat.TIFF) tiffCompression else TiffCompression.DEFLATE
    val effectiveColorSpace = if (!current.edits.isHDREditing && format.supportsExportColorSpace) {
        exportColorSpace
    } else {
        ExportColorSpace.SRGB
    }
    val effectiveJpegQuality = if (format.supportsJpegQuality) {
        com.rawlab.android.format.ExportJpegQuality.clamped(jpegQuality)
    } else {
        com.rawlab.android.format.ExportJpegQuality.DEFAULT
    }
    val effectiveIncludeLocation = format != ExportFormat.DNG && includeLocation
    val effectiveIncludeSerialNumbers = format != ExportFormat.DNG && includeSerialNumbers
    return ExportSubmission.Ready(
        Work.Export(photo, current.edits, destination, format, longEdge, gpuMode,
            effectiveSharpening, effectiveCompression, effectiveColorSpace, effectiveJpegQuality,
            effectiveIncludeLocation, effectiveIncludeSerialNumbers),
        current.copy(
            operation = Operation.EXPORT,
            exportStep = SingleExportStep.WRITING,
            exportProgress = if (photo.hdrSource != null && current.edits.isHDREditing) 0f else null,
        ),
    )
}
