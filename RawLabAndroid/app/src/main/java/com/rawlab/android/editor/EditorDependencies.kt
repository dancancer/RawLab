package com.rawlab.android.editor

import android.app.Application
import android.content.Context
import android.content.SharedPreferences
import android.content.pm.ApplicationInfo
import android.graphics.Bitmap
import android.net.ConnectivityManager
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.analytics.UsageAnalytics
import com.rawlab.android.analytics.UsageEvent
import com.rawlab.android.analytics.setup.UsageAnalyticsRegistry
import com.rawlab.android.editor.canvas.NativeViewportTilePlanner
import com.rawlab.android.editor.canvas.ViewportTilePlanner
import com.rawlab.android.editor.inspection.FocusPointInfo
import com.rawlab.android.editor.inspection.FocusPointNative
import com.rawlab.android.editor.inspection.FocusPointProjection
import com.rawlab.android.editor.render.EditorRenderer
import com.rawlab.android.editor.render.ExportDestinationCleanup
import com.rawlab.android.editor.render.LookResult
import com.rawlab.android.editor.render.LookWork
import com.rawlab.android.editor.render.MaskOverlayRenderKey
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.render.RenderCancellation
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.editor.render.runLookWork
import com.rawlab.android.editor.render.uncroppedGeometrySize
import com.rawlab.android.editor.storage.EditorEditStore
import com.rawlab.android.editor.objectmask.ObjectMaskRunner
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.ObjectMaskEngine
import com.rawlab.android.engine.SubjectLevel
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.engine.renderSubjectPicture
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.i18n.AppStrings
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.photo.EditedPhotoPreviews
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.HDRCameraProfile
import com.rawlab.android.settings.HDRLookSettings
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import java.io.File

internal class EditorStrings(
    val text: (Int) -> String = AppStrings::text,
    val format: (Int, Array<out Any>) -> String = { id, arguments -> AppStrings.format(id, *arguments) },
)

internal interface EditorRenderGateway {
    fun perform(work: Work, cancellation: RenderCancellation): WorkResult
    fun renderLookThumbnail(
        photo: ImportedPhoto,
        settings: EditSettings,
        gpuMode: Int,
        edge: Int = LookPreviewPlanner.THUMBNAIL_LONG_EDGE,
        shouldContinue: () -> Boolean = { true },
    ): Bitmap? = null
    fun setExportProgressListener(listener: ((Work.Export, Float) -> Unit)?) = Unit
    fun sessionHandle(): Long = 0L
    fun renderCaptureSharpeningMaskPreview(
        photo: ImportedPhoto,
        edits: EditSettings,
        maxOutputLongEdge: Int,
    ): Bitmap? = null
    fun releaseDecodedRaster()
    fun close()
}

internal class DefaultEditorRenderGateway(val renderer: EditorRenderer) : EditorRenderGateway {
    override fun perform(work: Work, cancellation: RenderCancellation): WorkResult = renderer.perform(work, cancellation)
    override fun renderLookThumbnail(
        photo: ImportedPhoto,
        settings: EditSettings,
        gpuMode: Int,
        edge: Int,
        shouldContinue: () -> Boolean,
    ): Bitmap? = renderer.renderLookThumbnail(photo, settings, gpuMode, edge, shouldContinue)
    override fun setExportProgressListener(listener: ((Work.Export, Float) -> Unit)?) {
        renderer.onExportProgress = listener ?: { _, _ -> }
    }
    override fun sessionHandle(): Long = renderer.sessionHandle()
    override fun renderCaptureSharpeningMaskPreview(
        photo: ImportedPhoto,
        edits: EditSettings,
        maxOutputLongEdge: Int,
    ): Bitmap? = renderer.renderCaptureSharpeningMaskPreview(photo, edits, maxOutputLongEdge)
    override fun releaseDecodedRaster() = renderer.releaseDecodedRaster()
    override fun close() = renderer.close()
}

internal interface EditorPreviewCacheSink {
    fun setForegroundBusy(owner: String, busy: Boolean)
    suspend fun accept(photo: ImportedPhoto, edits: EditSettings, image: Bitmap)
    fun close()
}

internal class DefaultEditorPreviewCacheSink(application: Application) : EditorPreviewCacheSink {
    private val previews by lazy { EditedPhotoPreviews(application) }

    override fun setForegroundBusy(owner: String, busy: Boolean) =
        EditedPhotoPreviews.setForegroundBusy(owner, busy)

    override suspend fun accept(photo: ImportedPhoto, edits: EditSettings, image: Bitmap) =
        previews.accept(photo, edits, image)

    override fun close() = previews.close()
}

internal class StorageReleaseManifest(
    participants: Set<String>,
    private val onReleaseAll: () -> Unit,
) {
    init {
        require(participants.isNotEmpty()) { "Storage release manifest must contain at least one participant" }
    }

    private val expected = participants.toSet()
    private val remaining = participants.toMutableSet()
    private var closed = false

    @Synchronized
    fun release(participant: String): Boolean {
        if (participant !in expected) return false
        remaining.remove(participant)
        if (remaining.isEmpty() && !closed) {
            closed = true
            onReleaseAll()
            return true
        }
        return false
    }

    fun releaserFor(participant: String): () -> Unit {
        require(participant in expected) { "Unknown storage release participant: $participant" }
        return { release(participant) }
    }

    @Synchronized
    fun pendingCount(): Int = remaining.size

    @Synchronized
    fun isReleased(): Boolean = closed
}

internal class EditorDependencies(
    val storage: PhotoStorage,
    val editStore: EditorEditStore,
    val draftStore: EditorDraftStore,
    val presetStoreFactory: () -> com.rawlab.android.presets.AdjustmentPresetStore,
    val renderGateway: EditorRenderGateway,
    val renderer: EditorRenderer? = null,
    val previewCache: EditorPreviewCacheSink,
    val exportCleanup: ExportDestinationCleanup,
    val strings: EditorStrings = EditorStrings(),
    val scope: CoroutineScope? = null,
    val ioDispatcher: CoroutineDispatcher = Dispatchers.IO,
    val mainDelivery: (() -> Unit) -> Unit,
    val uptimeMillis: () -> Long = SystemClock::uptimeMillis,
    val lookPreferencesFactory: () -> SharedPreferences,
    val systemPhotoPreferencesFactory: () -> SharedPreferences,
    val usageFactory: () -> UsageAnalytics,
    val recordUsage: (UsageEvent) -> Unit = { usageFactory().record(it) },
    val batchProcessorFactory: (Int, File?) -> NativeProcessor = { mode, database ->
        NativeProcessor(mode, database, storage.cameraInputProfileDirectory)
    },
    val migrationProcessorFactory: (Int, File?) -> NativeProcessor = batchProcessorFactory,
    val masterRecipesLoader: () -> List<MasterRecipe>,
    val lookWorkRunner: (LookWork) -> LookResult = { runLookWork(storage, it) },
    val hdrLookImporter: (Uri) -> HDRLookSettings = { storage.importHDRLook(it) },
    val hdrSilverInstaller: () -> HDRLookSettings = { storage.installHDRSilver() },
    val hdrSilverMasterLoader: () -> AdjustmentPayload = { storage.hdrSilverMaster() },
    val hdrCameraProfileImporter: (Uri) -> HDRCameraProfile = { storage.importHDRCameraProfile(it) },
    val adjustmentPreparationRunner: ((AdjustmentPreparationWork, () -> Boolean) -> AdjustmentPreparationResult)? = null,
    val uncroppedGeometrySize: (PreviewPair, GeometrySettings) -> Pair<Int, Int> = { pair, geometry ->
        pair.uncroppedGeometrySize(geometry).let { it[0] to it[1] }
    },
    val previewResizedDelayMs: Long = 200L,
    val detailDebounceDelayMs: Long = 0L,
    val detailOverscanRing: Int = 1,
    val saveNoticeFadeDelayMs: Long = 3000L,
    val sourceValidator: (com.rawlab.android.photo.ImportedPhoto) -> () -> Unit =
        EditorAdjustmentHistory.Companion::sourceValidation,
    val parseSystemPhotoUri: (String) -> Uri = Uri::parse,
    val retainSystemPhoto: ((Uri) -> Uri)? = null,
    val curveSampler: (com.rawlab.android.settings.ToneCurveSettings, com.rawlab.android.settings.ToneCurveChannel) -> List<com.rawlab.android.settings.ToneCurvePoint> = { settings, channel ->
        com.rawlab.android.engine.ToneCurveSampling.samples(settings, channel)
    },
    val curveParametricSampler: (com.rawlab.android.settings.ToneCurveSettings, Double) -> Double = { settings, x ->
        com.rawlab.android.engine.ToneCurveSampling.sampleParametricValue(settings, x)
    },
    val curvePointSampler: (com.rawlab.android.settings.ToneCurveSettings, com.rawlab.android.settings.ToneCurveChannel, Double) -> Double = { settings, channel, x ->
        com.rawlab.android.engine.ToneCurveSampling.sampledPointCurveValue(settings, x, channel)
    },
    val viewportTilePlanner: ViewportTilePlanner = NativeViewportTilePlanner,
    val lookPreviewDispatcher: CoroutineDispatcher = Dispatchers.Default,
    val lookPreviewDebounceMs: Long = LookPreviewPlanner.REFRESH_DEBOUNCE_MS,
    val lookPreviewMaxCachedEntries: Int = LookPreviewPlanner.defaultMaxCachedEntries(),
    val lookPreviewNeighborPadding: Int = LookPreviewPlanner.DEFAULT_FILM_NEIGHBOR_PADDING,
    val referenceRenderGateway: EditorReferenceRenderGateway = DefaultReferenceRenderGateway(storage, batchProcessorFactory),
    val referenceDispatcher: CoroutineDispatcher? = null,
    val albumPhotosLoader: () -> List<com.rawlab.android.photo.AlbumPhoto> = { storage.album() },
    val displayNameResolver: (Uri) -> String? = { uri -> uri.lastPathSegment?.substringAfterLast('/') },
    val focusPointInspector: (File) -> FocusPointInfo = FocusPointNative::inspect,
    val focusPointProjector: (Long, File?, FocusPointInfo, GeometrySettings) -> FocusPointProjection? = FocusPointNative::project,
    val cameraInputProfileGateway: com.rawlab.android.engine.CameraInputProfileNativeGateway =
        com.rawlab.android.engine.DefaultCameraInputProfileNativeGateway,
    /** 要读文件并加载本机库，不能在界面线程上调用。 */
    val subjectEngineFactory: () -> SubjectMaskEngine = { SubjectMaskEngine.create(storage.appContext) },
    val objectEngineFactory: (SubjectMaskEngine?, () -> SubjectLevel) -> ObjectMaskEngine = { subjectEngine, level ->
        ObjectMaskEngine.create(
            context = storage.appContext,
            fineDirectories = {
                Array(SubjectLevel.entries.size) { index ->
                    subjectEngine?.model(SubjectLevel.entries[index])?.installedDirectory()?.path
                }
            },
            fineLevel = level,
        )
    },
    val objectSettleDelayMs: Long = ObjectMaskRunner.DEFAULT_SETTLE_DELAY_MS,
    val subjectPictureRenderer: suspend (ImportedPhoto, EditSettings) -> Bitmap = { photo, edits ->
        renderSubjectPicture(photo.file, photo.inputKind, edits) {
            batchProcessorFactory(NativeProcessor.CPU, storage.lensDatabase())
        }
    },
    /** 测试里代替真正的绘制；为 null 时用本机处理器画。 */
    val maskOverlayRenderer: ((EditSettings, MaskOverlayRenderKey) -> Bitmap?)? = null,
    /** 没有网络时系统也回答“按流量计费”，那会让断网后的重接停下来。 */
    val networkMetered: () -> Boolean = {
        storage.appContext.getSystemService(ConnectivityManager::class.java)?.run { activeNetwork != null && isActiveNetworkMetered } == true
    },
) {
    companion object {
        fun production(
            application: Application,
            editStoreFactory: (File) -> EditStore = { EditStore(it) },
            batchProcessorFactory: ((Int, File?) -> NativeProcessor)? = null,
        ): EditorDependencies {
            val storage = PhotoStorage(application)
            val resolvedBatchProcessorFactory = batchProcessorFactory ?: { mode, database ->
                NativeProcessor(mode, database, storage.cameraInputProfileDirectory)
            }
            val editStore = EditorEditStore(File(application.filesDir, "edits"), editStoreFactory)
            val draftStore = EditorDraftStore(File(application.filesDir, "editor-draft"))
            val debuggable = (application.applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0
            val renderer = EditorRenderer(
                storage,
                { id, isX3f -> if (editStore.available) editStore.readState(id, isX3f) else null },
                debuggable,
                repairOnOpen = { id, isX3f -> if (editStore.available) editStore.repairLegacyNormalX3fOnOpen(id, isX3f) else null },
            )
            val mainHandler = Handler(Looper.getMainLooper())
            val usageLazy = lazy(LazyThreadSafetyMode.SYNCHRONIZED) { UsageAnalyticsRegistry.get(application) }
            return EditorDependencies(
                storage = storage,
                editStore = editStore,
                draftStore = draftStore,
                presetStoreFactory = { com.rawlab.android.presets.AdjustmentPresetStore(File(application.filesDir, "presets")) },
                renderGateway = DefaultEditorRenderGateway(renderer),
                renderer = renderer,
                previewCache = DefaultEditorPreviewCacheSink(application),
                exportCleanup = ExportDestinationCleanup { destination, original ->
                    storage.deleteIncompleteDocument(destination, original)
                },
                strings = EditorStrings(),
                scope = null,
                ioDispatcher = Dispatchers.IO,
                mainDelivery = { action -> mainHandler.post(action) },
                uptimeMillis = SystemClock::uptimeMillis,
                lookPreferencesFactory = { application.getSharedPreferences("look-browser", Context.MODE_PRIVATE) },
                systemPhotoPreferencesFactory = { application.getSharedPreferences("system-photo-requests", Context.MODE_PRIVATE) },
                usageFactory = { usageLazy.value },
                batchProcessorFactory = resolvedBatchProcessorFactory,
                migrationProcessorFactory = resolvedBatchProcessorFactory,
                masterRecipesLoader = { MasterRecipe.load(application) },
                lookWorkRunner = { runLookWork(storage, it) },
                hdrLookImporter = storage::importHDRLook,
                hdrSilverInstaller = storage::installHDRSilver,
                hdrSilverMasterLoader = storage::hdrSilverMaster,
                hdrCameraProfileImporter = storage::importHDRCameraProfile,
                referenceRenderGateway = DefaultReferenceRenderGateway(storage, resolvedBatchProcessorFactory),
                albumPhotosLoader = { storage.album() },
                displayNameResolver = { uri ->
                    runCatching {
                        application.contentResolver.query(
                            uri,
                            arrayOf(android.provider.OpenableColumns.DISPLAY_NAME),
                            null,
                            null,
                            null,
                        )?.use { cursor ->
                            if (cursor.moveToFirst()) cursor.getString(0) else null
                        }
                    }.getOrNull() ?: uri.lastPathSegment?.substringAfterLast('/')
                },
            )
        }
    }
}
