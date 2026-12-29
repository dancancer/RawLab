package com.rawlab.android.editor.render

import android.graphics.Bitmap
import android.net.Uri
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.launch
import com.rawlab.android.engine.LensInfo
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.format.ExportColorSpace
import com.rawlab.android.format.ExportFormat
import com.rawlab.android.format.OutputSharpening
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.format.TiffCompression
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.geometry.uncropped
import com.rawlab.android.engine.NativeHDRBridge
import com.rawlab.android.engine.NativeHDRPairRef
import com.rawlab.android.looks.ManagedLook
import com.rawlab.android.looks.LUTCompatibility
import com.rawlab.android.editor.PendingDcpImport
import com.rawlab.android.editor.PendingLookImport
import com.rawlab.android.editor.canvas.DetailTileKey
import com.rawlab.android.editor.canvas.NormalizedRect
import com.rawlab.android.editor.canvas.ViewportRoiRequest
import com.rawlab.android.looks.DcpImportChoices
import com.rawlab.android.looks.DcpCompilationException
import com.rawlab.android.looks.DcpFailureReason
import com.rawlab.android.looks.InvalidLookException
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.CaptureSharpeningReport
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.X3fMode
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.HslTargetRevision
import com.rawlab.android.settings.HslTargetSample
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoEditState
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.LookChoice

data class HDRPreviewFrame internal constructor(
    val width: Int,
    val height: Int,
    val hdr: FloatArray?,
    val sdr: FloatArray?,
    val contentHeadroom: Float,
    val sourceHeadroom: Float,
    val nativeWidth: Int = width,
    val nativeHeight: Int = height,
    val statistics: com.rawlab.android.engine.HDRStatistics,
    internal val nativePair: NativeHDRPairRef? = null,
) {
    constructor(
        width: Int,
        height: Int,
        hdr: FloatArray,
        sdr: FloatArray,
        contentHeadroom: Float,
        sourceHeadroom: Float,
        nativeWidth: Int = width,
        nativeHeight: Int = height,
        statistics: com.rawlab.android.engine.HDRStatistics =
            com.rawlab.android.engine.HDRStatistics.analyze(hdr, width, height, width * 3),
    ) : this(width, height, hdr, sdr, contentHeadroom, sourceHeadroom, nativeWidth, nativeHeight, statistics, null)
}
data class HDRPreview(val neutral: HDRPreviewFrame, val result: HDRPreviewFrame)

data class PreviewPair(val neutral: Bitmap, val result: Bitmap, val temperature: Float, val tint: Float,
    val lens: LensInfo? = null, val comparisonWidth: Float = neutral.width.toFloat(),
    val comparisonHeight: Float = neutral.height.toFloat(),
    val originalAspect: Float = neutral.width.toFloat() / neutral.height,
    val neutralHistogram: RgbHistogram? = null, val resultHistogram: RgbHistogram? = null,
    val hdr: HDRPreview? = null, val renderedGeometry: GeometrySettings = GeometrySettings(),
    val nativeWidth: Int = result.width, val nativeHeight: Int = result.height,
    val supportsRawDetail: Boolean = false,
    val captureSharpeningReport: CaptureSharpeningReport? = null)

internal fun PreviewPair.uncroppedGeometrySize(geometry: GeometrySettings): IntArray =
    NativeHDRBridge.geometrySize(nativeWidth, nativeHeight, geometry.uncropped())

internal data class ComparisonPreviewKey(val inputPath: String, val geometry: GeometrySettings,
    val lens: LensSettings,
    val processing: ProcessingIdentity = ProcessingIdentity.CURRENT,
    val sourceIdentity: PhotoIdentity = PhotoIdentity(inputPath), val inputKind: PhotoInputKind = PhotoInputKind.RAW,
    val x3fMode: X3fMode = X3fMode.NORMAL, val rawDetail: Boolean = true,
    val inputProfile: com.rawlab.android.settings.CameraInputProfileSettings? = null,
    val captureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(enabled = rawDetail),
    val exposureMode: Int = EditSettings().exposureMode,
    val denoise: com.rawlab.android.settings.DenoiseSettings = com.rawlab.android.settings.DenoiseSettings())

internal data class MaskOverlayRenderKey(
    val sourceRevision: Long,
    val inputPath: String,
    val inputKind: PhotoInputKind,
    val edge: Int,
    val layerId: String?,
    val layerIndex: Int,
    val activeLayerShape: com.rawlab.android.settings.LocalMaskLayer?,
    val geometry: GeometrySettings,
    val lens: LensSettings,
    val processing: ProcessingIdentity,
    val captureSharpening: CaptureSharpeningSettings,
    val x3fMode: X3fMode,
    val inputProfile: com.rawlab.android.settings.CameraInputProfileSettings?,
    val customWb: Boolean,
    val temperature: Float,
    val tint: Float,
    val exposure: Float,
    val exposureMode: Int,
    /** 拖动中画的小图。 */
    val interactive: Boolean,
) {
    companion object {
        fun from(
            sourceRevision: Long,
            inputPath: String,
            inputKind: PhotoInputKind,
            edits: EditSettings,
            edge: Int,
            layerId: String?,
            layerIndex: Int,
            interactive: Boolean = false,
        ): MaskOverlayRenderKey {
            val active = edits.localMasks.layers.getOrNull(layerIndex)
                ?.copy(adjustments = com.rawlab.android.settings.LocalMaskAdjustments())
            return MaskOverlayRenderKey(
                sourceRevision = sourceRevision,
                inputPath = inputPath,
                inputKind = inputKind,
                edge = edge,
                layerId = layerId,
                layerIndex = layerIndex,
                activeLayerShape = active,
                geometry = edits.geometry,
                lens = edits.lens,
                processing = edits.processing,
                captureSharpening = edits.effectiveCaptureSharpening.canonicalZeros(),
                x3fMode = edits.x3fMode,
                inputProfile = edits.inputProfile,
                customWb = edits.customWb,
                temperature = edits.temperature,
                tint = edits.tint,
                exposure = edits.exposure,
                exposureMode = edits.exposureMode,
                interactive = interactive,
            )
        }
    }
}

internal data class NeutralSourceKey(val sourceIdentity: PhotoIdentity, val inputPath: String,
    val inputKind: PhotoInputKind, val processing: ProcessingIdentity, val x3fMode: X3fMode = X3fMode.NORMAL,
    val rawDetail: Boolean = true,
    val inputProfile: com.rawlab.android.settings.CameraInputProfileSettings? = null,
    val captureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(enabled = rawDetail),
    val exposureMode: Int = EditSettings().exposureMode,
    val denoise: com.rawlab.android.settings.DenoiseSettings = com.rawlab.android.settings.DenoiseSettings())

internal fun comparisonDimensions(width: Int, height: Int): Pair<Float, Float> {
    require(width > 0 && height > 0)
    val scale = minOf(1f, 1600f / maxOf(width, height))
    return width * scale to height * scale
}

data class PreviewDetailOverlay(
    val neutral: Bitmap?,
    val result: Bitmap?,
    val hdrNeutral: HDRPreviewFrame?,
    val hdrResult: HDRPreviewFrame?,
    val normalizedRect: NormalizedRect,
    val pixelWidth: Int,
    val pixelHeight: Int,
    val fullNativeWidth: Int,
    val fullNativeHeight: Int,
    val sourceRevision: Long,
    val editRevision: Long,
    val tileKey: DetailTileKey? = null,
)

internal sealed interface Work {
    data class Import(val uri: Uri, val gpuMode: Int, val retained: ImportedPhoto? = null,
        val x3fModeOverride: X3fMode? = null, val ownsRetained: Boolean = false) : Work
    data class Preview(val photo: ImportedPhoto, val edits: EditSettings, val interactive: Boolean,
        val gpuMode: Int, val importing: Boolean = false, val restored: Boolean = false,
        val edge: Int = 1600, val draft: Boolean = false, val importedRecord: PhotoEditState? = null,
        val persistOnImport: Boolean = false, val ownsImportedInput: Boolean = false,
        val includeNeutral: Boolean = true, val preferHardwareBuffer: Boolean = true,
        val refineOnAccept: Boolean = false,
        val defaultCaptureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(),
        val baselineCaptureSharpening: CaptureSharpeningSettings = defaultCaptureSharpening,
        val defaultWaveletDenoise: com.rawlab.android.settings.DenoiseSettings = com.rawlab.android.settings.DenoiseSettings()) : Work
    data class DetailPreview(val photo: ImportedPhoto, val edits: EditSettings, val roi: ViewportRoiRequest,
        val gpuMode: Int, val sourceRevision: Long, val editRevision: Long,
        val baseResultHeadroom: Float = 0f, val baseNeutralHeadroom: Float = 0f,
        val includeNeutral: Boolean = true, val tileKey: DetailTileKey? = null,
        val baselineCaptureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(),
        val baselineWaveletDenoise: com.rawlab.android.settings.DenoiseSettings = com.rawlab.android.settings.DenoiseSettings()) : Work
    data class HslProbe(val preview: Preview, val before: EditSettings, val revision: HslTargetRevision,
        val token: Long, val axis: Int, val x: Float, val y: Float) : Work
    data class WbProbe(val preview: Preview, val before: EditSettings, val revision: HslTargetRevision,
        val token: Long, val x: Float, val y: Float, val displayEdge: Int = 0) : Work
    data class CameraHDRPreflight(val photo: ImportedPhoto, val before: EditSettings, val edits: EditSettings,
        val gpuMode: Int, val sourceRevision: Long, val edge: Int = 1600) : Work
    data class Export(val photo: ImportedPhoto, val edits: EditSettings, val destination: Uri?, val format: ExportFormat,
        val longEdge: Int?, val gpuMode: Int, val outputSharpening: OutputSharpening = OutputSharpening.OFF,
        val tiffCompression: TiffCompression = TiffCompression.DEFLATE,
        val exportColorSpace: ExportColorSpace = ExportColorSpace.SRGB,
        val jpegQuality: Int = com.rawlab.android.format.ExportJpegQuality.DEFAULT,
        val includeLocation: Boolean = false,
        val includeSerialNumbers: Boolean = false) : Work
    data class AutoExposure(val photo: ImportedPhoto, val edits: EditSettings, val gpuMode: Int,
        val sourceRevision: Long = 0, val draftRevision: Long = 0, val activationRevision: Long = 0) : Work
}
internal sealed interface WorkResult {
    data class X3fImportFailure(val retry: Work.Import, val error: Throwable) : WorkResult
    data class UnusableEditImportFailure(val retry: Work.Import, val identity: PhotoIdentity, val error: Throwable) : WorkResult
    data class Preview(
        val request: Work.Preview,
        val pair: PreviewPair,
        val lookDegraded: Boolean = false,
        val inputProfileDegraded: Boolean = false,
    ) : WorkResult
    data class DetailPreview(val request: Work.DetailPreview, val overlay: PreviewDetailOverlay?) : WorkResult
    data class MissingLook(val photo: ImportedPhoto, val edits: EditSettings, val importedRecord: PhotoEditState?,
        val persistOnImport: Boolean = false, val ownsImportedInput: Boolean = false, val pair: PreviewPair? = null) : WorkResult
    data class HslProbe(val request: Work.HslProbe, val sample: HslTargetSample) : WorkResult
    data class WbProbe(val request: Work.WbProbe, val sample: com.rawlab.android.engine.NativeProcessor.WbProbeSample) : WorkResult
    data class CameraHDRPreflight(val request: Work.CameraHDRPreflight) : WorkResult
    data object Export : WorkResult
    data class AutoExposure(val request: Work.AutoExposure, val exposure: Float) : WorkResult
}

internal fun resolveOpenBaselineCaptureSharpening(
    photo: ImportedPhoto,
    savedSettings: EditSettings?,
    defaultCaptureSharpening: CaptureSharpeningSettings,
): CaptureSharpeningSettings {
    if (photo.inputKind != PhotoInputKind.RAW || photo.isX3f || photo.hdrSource?.isProRAW == true) {
        return CaptureSharpeningSettings()
    }
    if (savedSettings != null) {
        if (!savedSettings.processing.supportsRawFrontEndV4) {
            return CaptureSharpeningSettings()
        }
        val savedCs = savedSettings.effectiveCaptureSharpening
        if (savedCs.isLegacyV4Default() || savedCs.isLegacyV4SimpleOff()) {
            return CaptureSharpeningSettings()
        }
    }
    return defaultCaptureSharpening.canonicalZeros()
}

internal fun Work.canFinishPreviewBefore(next: Work): Boolean =
    this is Work.Preview && next is Work.Preview && interactive && next.interactive &&
        !importing && !next.importing && photo == next.photo && draft == next.draft && gpuMode == next.gpuMode

internal fun interface ExportDestinationDeleter {
    fun deleteIncomplete(destination: Uri, original: Uri?)
}

internal class ExportDestinationCleanup(
    private val scope: CoroutineScope = APPLICATION_SCOPE,
    private val deleter: ExportDestinationDeleter,
) {
    fun scheduleDelete(destination: Uri?, original: Uri?) {
        if (destination == null || destination == original) return
        scope.launch {
            deleter.deleteIncomplete(destination, original)
        }
    }

    companion object {
        private val APPLICATION_SCOPE = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    }
}

internal fun Work.discardOwnedInput() {
    if (this is Work.Import && ownsRetained) retained?.file?.delete()
}

internal fun Work.discardPendingWork(cleanup: ExportDestinationCleanup) {
    discardOwnedInput()
    if (this is Work.Export && destination != null) {
        cleanup.scheduleDelete(destination, photo.uri)
    }
}
internal fun WorkResult.discardOwnedInput() {
    when (this) {
        is WorkResult.X3fImportFailure -> retry.discardOwnedInput()
        is WorkResult.UnusableEditImportFailure -> retry.discardOwnedInput()
        is WorkResult.Preview -> if (request.importing && request.ownsImportedInput) request.photo.file.delete()
        is WorkResult.MissingLook -> if (ownsImportedInput) photo.file.delete()
        else -> Unit
    }
}
internal sealed interface LookWork {
    data object Load : LookWork
    data class Import(
        val uris: List<Uri>,
        val compatibility: LUTCompatibility? = null,
        val dcp: DcpImportChoices? = null
    ) : LookWork
    data class Rename(val id: String, val name: String) : LookWork
    data class Delete(val id: String) : LookWork
    data class DeleteUnreadable(val entry: com.rawlab.android.looks.UnreadableLook) : LookWork
}
internal data class LookImportFailure(val message: String, val invalid: Boolean,
    val dcpReason: DcpFailureReason? = null, val colorReason: Int? = null)

internal sealed interface LookResult {
    data class Loaded(val entries: com.rawlab.android.looks.LookLibraryEntries) : LookResult
    data class UnreadableDeleted(val entries: com.rawlab.android.looks.LookLibraryEntries) : LookResult
    data class Imported(val imported: List<ManagedLook>, val failures: List<LookImportFailure>, val looks: List<LookChoice>,
        val pending: List<PendingLookImport> = emptyList()) : LookResult
    data class Renamed(val look: ManagedLook, val looks: List<LookChoice>) : LookResult
    data class Deleted(val id: String, val looks: List<LookChoice>) : LookResult
    data class Failed(val error: Throwable, val reload: Boolean) : LookResult
}

internal fun runLookWork(storage: PhotoStorage, work: LookWork): LookResult = synchronized(storage) { try {
    when (work) {
        LookWork.Load -> LookResult.Loaded(storage.lookEntries())
        is LookWork.DeleteUnreadable -> LookResult.UnreadableDeleted(storage.deleteUnreadableLook(work.entry))
        is LookWork.Import -> {
            val imported = mutableListOf<ManagedLook>()
            val failures = mutableListOf<LookImportFailure>()
            val pending = mutableListOf<PendingLookImport>()
            for (uri in work.uris) {
                try { imported += storage.importLook(uri, work.compatibility, work.dcp) }
                catch (pendingXmp: com.rawlab.android.photo.PendingXmpLookException) {
                    val item = pendingXmp.pending
                    val draft = LUTCompatibility(
                        sourceHash = item.sourceHash,
                        inputSpace = "srgb",
                        inputReference = "display",
                        inputRange = "full",
                        outputSpace = "srgb",
                        outputReference = "display",
                        outputRange = "full",
                        interpolation = "tetrahedral",
                        base = "rawlab-neutral-v1",
                        fixedContract = true,
                        photoStyle = "",
                        extremeValues = false,
                        hasHints = false,
                    )
                    pending += com.rawlab.android.editor.PendingLookCompatibility(uri, item.sourceName, draft, xmp = item)
                }
                catch (error: Exception) {
                    val causes = generateSequence<Throwable>(error) { it.cause }.toList()
                    val colorReason = causes.filterIsInstance<com.rawlab.android.engine.LUTColorContractException>().firstOrNull()?.reason
                    if (work.compatibility == null && colorReason in listOf(0, 1)) {
                        val candidate = runCatching { storage.inspectLookCompatibility(uri) }.getOrNull()
                        if (candidate != null) { pending += candidate; continue }
                    }
                    val dcpReason = causes.filterIsInstance<DcpCompilationException>().firstOrNull()?.reason
                    val needsCurve = dcpReason == DcpFailureReason.MISSING_TONE_CURVE
                    val needsBlackChoice = dcpReason == DcpFailureReason.AUTOMATIC_BLACK
                    if ((needsCurve && work.dcp?.toneCurve == null) ||
                        (needsBlackChoice && work.dcp?.omitAutomaticBlack != true)) {
                        pending += PendingDcpImport(
                            uri, storage.lookSourceName(uri),
                            needsCurve || work.dcp?.toneCurve != null, needsBlackChoice, work.dcp
                        )
                        continue
                    }
                    failures += LookImportFailure(
                        error.message?.takeIf(String::isNotBlank) ?: error.javaClass.simpleName,
                        causes.any { it is InvalidLookException }, dcpReason,
                        colorReason)
                }
            }
            LookResult.Imported(imported, failures, storage.looks(), pending)
        }
        is LookWork.Rename -> {
            val look = storage.renameLook(work.id, work.name)
            LookResult.Renamed(look, storage.looks())
        }
        is LookWork.Delete -> {
            storage.deleteLook(work.id)
            LookResult.Deleted(work.id, storage.looks())
        }
    }
} catch (error: Throwable) {
    LookResult.Failed(error, work != LookWork.Load)
} }
