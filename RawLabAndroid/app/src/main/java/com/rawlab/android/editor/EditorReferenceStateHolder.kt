package com.rawlab.android.editor

import android.graphics.Bitmap
import android.net.Uri
import com.rawlab.android.R
import com.rawlab.android.editor.storage.EditorEditStore
import com.rawlab.android.engine.NativeHDRBridge
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.RgbHistogram
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.photo.AlbumPhoto
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditSnapshot
import com.rawlab.android.settings.HDRCameraDevelopmentSettings
import com.rawlab.android.settings.PhotoIdentity
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.Job
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.util.concurrent.CopyOnWriteArraySet

sealed interface ReferenceSource {
    val displayName: String

    data class AlbumPhotoRef(
        val uri: Uri,
        override val displayName: String,
        val identity: PhotoIdentity = PhotoIdentity(uri.toString()),
    ) : ReferenceSource

    data class ExternalImageRef(
        val uri: Uri,
        override val displayName: String,
    ) : ReferenceSource

    data class SavedSnapshotRef(
        val snapshot: EditSnapshot,
    ) : ReferenceSource {
        override val displayName: String get() = snapshot.name
    }
}

data class ReferenceFrame(
    val source: ReferenceSource,
    val bitmap: Bitmap,
    val histogram: RgbHistogram? = null,
    val isHdrRendition: Boolean = false,
    val hdrPeakLuminance: Float = 1f,
    val sourceWidth: Int = bitmap.width,
    val sourceHeight: Int = bitmap.height,
    val renderedGeometry: GeometrySettings = GeometrySettings(),
)

data class ReferenceViewState(
    val source: ReferenceSource? = null,
    val frame: ReferenceFrame? = null,
    val loading: Boolean = false,
    val errorMessage: String? = null,
) {
    val isActive: Boolean get() = source != null
    val isSnapshotReference: Boolean get() = source is ReferenceSource.SavedSnapshotRef
}

internal data class ReferenceRenderOutput(
    val bitmap: Bitmap,
    val histogram: RgbHistogram? = null,
    val isHdrRendition: Boolean = false,
    val hdrPeakLuminance: Float = 1f,
    val sourceWidth: Int = bitmap.width,
    val sourceHeight: Int = bitmap.height,
    val renderedGeometry: GeometrySettings = GeometrySettings(),
)

/**
 * Isolated read-only reference image renderer.
 * Never writes `edit_records`, never runs `repairLegacyNormalX3f`, and never runs processing migration.
 */
internal interface EditorReferenceRenderGateway {
    fun renderAlbumPhoto(
        uri: Uri,
        identity: PhotoIdentity,
        gpuMode: Int,
        edge: Int,
        editStore: EditorEditStore,
    ): ReferenceRenderOutput

    fun renderExternalImage(
        uri: Uri,
        gpuMode: Int,
        edge: Int,
    ): ReferenceRenderOutput

    fun renderSnapshot(
        photo: ImportedPhoto,
        snapshot: EditSnapshot,
        gpuMode: Int,
        edge: Int,
    ): ReferenceRenderOutput

    fun releaseCaches() = Unit
    fun close() = Unit
}

internal class DefaultReferenceRenderGateway(
    private val storage: PhotoStorage,
    private val processorFactory: (Int, File?) -> NativeProcessor = { mode, db ->
        NativeProcessor(mode, db, storage.cameraInputProfileDirectory)
    },
) : EditorReferenceRenderGateway {
    private val lock = Any()
    private var processor: NativeProcessor? = null
    private var closed = false

    private fun engine(gpuMode: Int): NativeProcessor {
        check(!closed) { "Reference renderer is closed" }
        val existing = processor
        if (existing != null) {
            existing.setGpuMode(gpuMode)
            return existing
        }
        return processorFactory(gpuMode, storage.lensDatabase()).also { processor = it }
    }

    override fun renderAlbumPhoto(
        uri: Uri,
        identity: PhotoIdentity,
        gpuMode: Int,
        edge: Int,
        editStore: EditorEditStore,
    ): ReferenceRenderOutput {
        val imported = storage.import(uri)
        try {
            // Read-only lookup ONLY — never persist, repair X3F, or record processing migration.
            val saved = runCatching { if (editStore.available) editStore.load(identity) else null }.getOrNull()
            val settings = saved ?: imported.defaultEditSettings()
            return renderImported(imported, settings, gpuMode, edge)
        } finally {
            imported.file.delete()
        }
    }

    override fun renderExternalImage(
        uri: Uri,
        gpuMode: Int,
        edge: Int,
    ): ReferenceRenderOutput {
        val imported = storage.import(uri)
        try {
            val settings = imported.defaultEditSettings()
            return renderImported(imported, settings, gpuMode, edge)
        } finally {
            imported.file.delete()
        }
    }

    override fun renderSnapshot(
        photo: ImportedPhoto,
        snapshot: EditSnapshot,
        gpuMode: Int,
        edge: Int,
    ): ReferenceRenderOutput {
        val settings = snapshot.decodeSettings(tolerateTier1Unknowns = true)
        return renderImported(photo, settings, gpuMode, edge)
    }

    private fun renderImported(
        photo: ImportedPhoto,
        settings: EditSettings,
        gpuMode: Int,
        edge: Int,
    ): ReferenceRenderOutput = synchronized(lock) {
        val native = engine(gpuMode)
        val info = photo.hdrSource
        if (settings.isHDREditing && info != null) {
            val hdr = requireNotNull(settings.hdr)
            val safeEdge = edge.coerceIn(1, 1600)
            native.setGpuMode(NativeProcessor.CPU)
            val development = hdr.cameraSettings
            val source = if (info.isCameraRaw) {
                val rawDetail = if (!info.isProRAW && info.cameraProcessingVersion == 4) settings.rawDetail else true
                val cameraArg = if (info.isProRAW) HDRCameraDevelopmentSettings() else development
                native.decodeHDRCamera(
                    photo.file,
                    info,
                    1600,
                    -1L,
                    cameraArg,
                    storage.hdrCameraProfileDirectory,
                    null,
                    rawDetail,
                )
            } else {
                NativeHDRBridge.decode(photo.file, info, 1600)
            }
            return@synchronized source.use { decoded ->
                native.renderHDR(
                    decoded,
                    hdr,
                    safeEdge,
                    -1L,
                    storage.hdrLookDirectory,
                    null,
                ).use { rendered ->
                    ReferenceRenderOutput(
                        bitmap = rendered.sdrBitmap(),
                        histogram = null,
                        isHdrRendition = true,
                        hdrPeakLuminance = rendered.contentHeadroom.coerceAtLeast(1f),
                        sourceWidth = rendered.outputNativeWidth,
                        sourceHeight = rendered.outputNativeHeight,
                        renderedGeometry = hdr.geometry,
                    )
                }
            }
        }
        val renderEdits = if (settings.isHDREditing) settings.copy(hdr = null, sdrSnapshot = null) else settings
        val lut = runCatching { storage.lookPath(renderEdits) }.getOrNull()
        val effective = if (lut == null && renderEdits.requiresLutFile) {
            renderEdits.copy(film = "neutral", recipeID = null)
        } else {
            renderEdits
        }
        val frame = native.preview(
            input = photo.file,
            lut = lut,
            settings = effective,
            edge = edge.coerceIn(256, 1600),
            interactive = false,
            inputKind = photo.inputKind,
            cancellationGeneration = -1L,
            preferHardwareBuffer = false,
        )
        ReferenceRenderOutput(
            bitmap = frame.bitmap(),
            histogram = frame.histogram,
            isHdrRendition = false,
            sourceWidth = frame.geometryWidth,
            sourceHeight = frame.geometryHeight,
            renderedGeometry = effective.geometry,
        )
    }

    override fun releaseCaches() = synchronized(lock) {
        processor?.clearHDRSessionCache()
        processor?.releaseRasterCache()
        processor?.close()
        processor = null
    }

    override fun close() = synchronized(lock) {
        closed = true
        releaseCaches()
    }
}

/**
 * Process-wide registry so [RawLabApplication.onTrimMemory] immediately releases reference view bitmaps,
 * histograms, and native caches across active ViewModels.
 */
internal object ReferenceCacheRegistry {
    private val listeners = CopyOnWriteArraySet<() -> Unit>()

    fun register(onTrim: () -> Unit): () -> Unit {
        listeners.add(onTrim)
        return { listeners.remove(onTrim) }
    }

    fun trimMemory() {
        for (listener in listeners) {
            runCatching { listener() }
        }
    }
}

internal class EditorReferenceStateHolder(
    private val session: EditorDocumentSession,
) {
    private val mutable get() = session.mutable
    private val editStore get() = session.editStore
    private val scope get() = session.scope
    private val deps get() = session.dependencies
    private val strings get() = session.strings

    @OptIn(ExperimentalCoroutinesApi::class)
    private val referenceDispatcher: CoroutineDispatcher =
        deps.referenceDispatcher ?: Dispatchers.IO.limitedParallelism(1)

    private val _state = MutableStateFlow(ReferenceViewState())
    val state: StateFlow<ReferenceViewState> = _state.asStateFlow()

    private val _albumCandidates = MutableStateFlow<List<AlbumPhoto>>(emptyList())
    val albumCandidates: StateFlow<List<AlbumPhoto>> = _albumCandidates.asStateFlow()

    private var loadEpoch = 0L
    private var loadJob: Job? = null
    private val unregisterTrim = ReferenceCacheRegistry.register { releaseMemoryCaches() }

    fun loadAlbumCandidates() {
        val currentIdentity = mutable.value.photo?.identity?.value
        scope.launch {
            val loaded = runCatching {
                withContext(deps.ioDispatcher) {
                    deps.albumPhotosLoader().filter { it.uri.toString() != currentIdentity }
                }
            }.getOrDefault(emptyList())
            if (!session.disposed) {
                _albumCandidates.value = loaded
            }
        }
    }

    fun selectAlbumPhoto(albumPhoto: AlbumPhoto) {
        loadReference(
            ReferenceSource.AlbumPhotoRef(
                uri = albumPhoto.uri,
                displayName = albumPhoto.name,
                identity = PhotoIdentity(albumPhoto.uri.toString()),
            ),
        )
    }

    fun selectExternalUri(uri: Uri) {
        val name = runCatching { deps.displayNameResolver(uri) }.getOrNull()
            ?.takeIf { it.isNotBlank() }
            ?: uri.lastPathSegment?.substringAfterLast('/')
            ?: "External"
        loadReference(ReferenceSource.ExternalImageRef(uri = uri, displayName = name))
    }

    fun selectSavedSnapshot(snapshot: EditSnapshot) {
        loadReference(ReferenceSource.SavedSnapshotRef(snapshot))
    }

    private fun loadReference(source: ReferenceSource) {
        val current = mutable.value
        val activePhoto = current.photo ?: return
        val expectedSourceRev = session.sourceRevision
        val epoch = ++loadEpoch
        loadJob?.cancel()
        _state.value = ReferenceViewState(
            source = source,
            frame = null,
            loading = true,
            errorMessage = null,
        )
        val edge = session.actions.requestedPreviewLongEdge().coerceIn(512, 1600)
        val gpuMode = session.gpuMode()
        loadJob = scope.launch {
            val outcome = runCatching {
                withContext(referenceDispatcher) {
                    when (source) {
                        is ReferenceSource.AlbumPhotoRef -> deps.referenceRenderGateway.renderAlbumPhoto(
                            uri = source.uri,
                            identity = source.identity,
                            gpuMode = gpuMode,
                            edge = edge,
                            editStore = editStore,
                        )
                        is ReferenceSource.ExternalImageRef -> deps.referenceRenderGateway.renderExternalImage(
                            uri = source.uri,
                            gpuMode = gpuMode,
                            edge = edge,
                        )
                        is ReferenceSource.SavedSnapshotRef -> deps.referenceRenderGateway.renderSnapshot(
                            photo = activePhoto,
                            snapshot = source.snapshot,
                            gpuMode = gpuMode,
                            edge = edge,
                        )
                    }
                }
            }
            if (session.disposed || session.sourceRevision != expectedSourceRev || loadEpoch != epoch) {
                return@launch
            }
            outcome.fold(
                onSuccess = { rendered ->
                    _state.value = ReferenceViewState(
                        source = source,
                        frame = ReferenceFrame(
                            source = source,
                            bitmap = rendered.bitmap,
                            histogram = rendered.histogram,
                            isHdrRendition = rendered.isHdrRendition,
                            hdrPeakLuminance = rendered.hdrPeakLuminance,
                            sourceWidth = rendered.sourceWidth,
                            sourceHeight = rendered.sourceHeight,
                            renderedGeometry = rendered.renderedGeometry,
                        ),
                        loading = false,
                        errorMessage = null,
                    )
                },
                onFailure = { error ->
                    if (error is CancellationException) throw error
                    deps.referenceRenderGateway.releaseCaches()
                    _state.value = ReferenceViewState(
                        source = source,
                        frame = null,
                        loading = false,
                        errorMessage = strings.text(R.string.reference_load_failed),
                    )
                },
            )
        }
    }

    fun onSnapshotDeleted(snapshotId: String) {
        val src = _state.value.source as? ReferenceSource.SavedSnapshotRef ?: return
        if (src.snapshot.snapshotId == snapshotId) {
            clearReferenceView()
        }
    }

    /**
     * Immediately drops reference source, decoded bitmap, histogram, and native caches.
     * Invoked on close, user exit, photo switch, import failure, SDR/HDR toggle, and [close].
     */
    fun clearReferenceView() {
        loadEpoch += 1L
        loadJob?.cancel()
        loadJob = null
        _state.value = ReferenceViewState()
        deps.referenceRenderGateway.releaseCaches()
    }

    /**
     * Releases decoded reference bitmap, histogram, and native caches on memory trim
     * without leaving stale pixel allocations retained.
     */
    fun releaseMemoryCaches() {
        loadEpoch += 1L
        loadJob?.cancel()
        loadJob = null
        if (_state.value.frame != null || _state.value.loading) {
            _state.value = _state.value.copy(frame = null, loading = false)
        }
        deps.referenceRenderGateway.releaseCaches()
    }

    fun close() {
        unregisterTrim()
        clearReferenceView()
        deps.referenceRenderGateway.close()
    }
}
