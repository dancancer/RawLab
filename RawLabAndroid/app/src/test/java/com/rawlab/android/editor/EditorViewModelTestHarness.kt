package com.rawlab.android.editor

import android.app.Application
import android.content.Context
import android.content.SharedPreferences
import android.content.pm.ApplicationInfo
import android.graphics.Bitmap
import android.net.TestUri
import android.net.Uri
import com.rawlab.android.R
import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.analytics.UsageAnalytics
import com.rawlab.android.analytics.UsageConsentStore
import com.rawlab.android.analytics.UsageInstallId
import com.rawlab.android.analytics.UnavailableUsageTransport
import com.rawlab.android.editor.canvas.DetailTileKey
import com.rawlab.android.editor.canvas.DetailTileSpec
import com.rawlab.android.editor.canvas.NormalizedRect
import com.rawlab.android.editor.canvas.ViewportTilePlanner
import com.rawlab.android.editor.inspection.FocusPointInfo
import com.rawlab.android.editor.inspection.FocusPointNative
import com.rawlab.android.editor.inspection.FocusPointProjection
import com.rawlab.android.editor.render.ExportDestinationCleanup
import com.rawlab.android.editor.render.LookResult
import com.rawlab.android.editor.render.LookWork
import com.rawlab.android.editor.render.MaskOverlayRenderKey
import com.rawlab.android.editor.render.PreviewDetailOverlay
import com.rawlab.android.editor.render.PreviewPair
import com.rawlab.android.editor.render.RenderCancellation
import com.rawlab.android.editor.render.Work
import com.rawlab.android.editor.render.WorkResult
import com.rawlab.android.editor.render.runLookWork
import com.rawlab.android.editor.storage.EditorEditStore
import com.rawlab.android.engine.LookFormat
import com.rawlab.android.engine.LookValidation
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.engine.SubjectMaskEngine
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.looks.DcpCompiler
import com.rawlab.android.looks.DcpImportChoices
import com.rawlab.android.looks.LookValidator
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.photo.PhotoStorage
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.HDRCameraProfile
import com.rawlab.android.settings.HDRLookSettings
import com.rawlab.android.settings.PhotoIdentity
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.cancel
import org.junit.Assert.assertTrue
import java.io.File
import java.nio.file.Files
import java.util.concurrent.Callable
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong

internal class InMemorySharedPreferences : SharedPreferences {
    private val data = ConcurrentHashMap<String, Any?>()
    val commitCalls = AtomicInteger()
    val applyCalls = AtomicInteger()

    @Synchronized
    override fun getAll(): MutableMap<String, *> = HashMap(data)

    override fun getString(key: String?, defValue: String?): String? =
        (data[key] as? String) ?: defValue

    @Suppress("UNCHECKED_CAST")
    override fun getStringSet(key: String?, defValues: MutableSet<String>?): MutableSet<String>? =
        (data[key] as? Set<String>)?.toMutableSet() ?: defValues

    override fun getInt(key: String?, defValue: Int): Int = (data[key] as? Int) ?: defValue
    override fun getLong(key: String?, defValue: Long): Long = (data[key] as? Long) ?: defValue
    override fun getFloat(key: String?, defValue: Float): Float = (data[key] as? Float) ?: defValue
    override fun getBoolean(key: String?, defValue: Boolean): Boolean = (data[key] as? Boolean) ?: defValue
    override fun contains(key: String?): Boolean = key != null && data.containsKey(key)

    override fun edit(): SharedPreferences.Editor = object : SharedPreferences.Editor {
        private val pending = LinkedHashMap<String, Any?>()
        private var clearAll = false

        override fun putString(key: String?, value: String?): SharedPreferences.Editor = apply {
            if (key != null) pending[key] = value
        }

        override fun putStringSet(key: String?, values: MutableSet<String>?): SharedPreferences.Editor = apply {
            if (key != null) pending[key] = values?.toSet()
        }

        override fun putInt(key: String?, value: Int): SharedPreferences.Editor = apply {
            if (key != null) pending[key] = value
        }

        override fun putLong(key: String?, value: Long): SharedPreferences.Editor = apply {
            if (key != null) pending[key] = value
        }

        override fun putFloat(key: String?, value: Float): SharedPreferences.Editor = apply {
            if (key != null) pending[key] = value
        }

        override fun putBoolean(key: String?, value: Boolean): SharedPreferences.Editor = apply {
            if (key != null) pending[key] = value
        }

        override fun remove(key: String?): SharedPreferences.Editor = apply {
            if (key != null) pending[key] = REMOVED
        }

        override fun clear(): SharedPreferences.Editor = apply { clearAll = true }

        private fun flush() {
            synchronized(this@InMemorySharedPreferences) {
                if (clearAll) data.clear()
                for ((k, v) in pending) {
                    if (v === REMOVED || v == null) data.remove(k) else data[k] = v
                }
            }
        }

        override fun commit(): Boolean {
            commitCalls.incrementAndGet()
            flush()
            return true
        }

        override fun apply() {
            applyCalls.incrementAndGet()
            flush()
        }
    }

    override fun registerOnSharedPreferenceChangeListener(listener: SharedPreferences.OnSharedPreferenceChangeListener?) = Unit
    override fun unregisterOnSharedPreferenceChangeListener(listener: SharedPreferences.OnSharedPreferenceChangeListener?) = Unit

    private companion object {
        val REMOVED = Any()
    }
}

internal class TestEditorApplication(private val root: File) : Application() {
    val filesDirectory = File(root, "files").apply { mkdirs() }
    val cacheDirectory = File(root, "cache").apply { mkdirs() }
    val sharedPrefsMap = ConcurrentHashMap<String, InMemorySharedPreferences>()
    val getSharedPreferencesCalls = CopyOnWriteArrayList<String>()
    val getSharedPreferencesThreadCalls = CopyOnWriteArrayList<Pair<String, String>>()
    val componentCallbacks = CopyOnWriteArrayList<android.content.ComponentCallbacks>()

    override fun getFilesDir(): File = filesDirectory
    override fun getCacheDir(): File = cacheDirectory
    override fun getApplicationContext(): Context = this
    override fun getApplicationInfo(): ApplicationInfo = ApplicationInfo().apply { flags = 0 }
    override fun registerComponentCallbacks(callback: android.content.ComponentCallbacks?) {
        if (callback != null) componentCallbacks += callback
    }
    override fun unregisterComponentCallbacks(callback: android.content.ComponentCallbacks?) {
        if (callback != null) componentCallbacks.remove(callback)
    }
    fun dispatchTrimMemory(level: Int) {
        componentCallbacks.filterIsInstance<android.content.ComponentCallbacks2>().forEach { it.onTrimMemory(level) }
    }
    @Suppress("DEPRECATION")
    fun dispatchLowMemory() {
        componentCallbacks.forEach { it.onLowMemory() }
    }
    override fun getSharedPreferences(name: String, mode: Int): SharedPreferences {
        getSharedPreferencesCalls += name
        getSharedPreferencesThreadCalls += name to Thread.currentThread().name
        return sharedPrefsMap.getOrPut(name) { InMemorySharedPreferences() }
    }
}

internal object TestBitmaps {
    private val unsafePair: Pair<Any, java.lang.reflect.Method> by lazy {
        val unsafeClass = Class.forName("sun.misc.Unsafe")
        val field = unsafeClass.getDeclaredField("theUnsafe").apply { isAccessible = true }
        val instance = field.get(null)!!
        val allocate = unsafeClass.getMethod("allocateInstance", Class::class.java)
        instance to allocate
    }

    fun stub(): Bitmap = unsafePair.second.invoke(unsafePair.first, Bitmap::class.java) as Bitmap

    fun pair(
        width: Int = 800,
        height: Int = 600,
        temperature: Float = 5500f,
        tint: Float = 2f,
        renderedGeometry: GeometrySettings = GeometrySettings(),
    ): PreviewPair = PreviewPair(
        neutral = stub(),
        result = stub(),
        temperature = temperature,
        tint = tint,
        comparisonWidth = width.toFloat(),
        comparisonHeight = height.toFloat(),
        originalAspect = width.toFloat() / height,
        renderedGeometry = renderedGeometry,
        nativeWidth = width,
        nativeHeight = height,
    )
}

internal class FakeRenderGateway(
    private val handler: (Work, RenderCancellation) -> WorkResult,
) : EditorRenderGateway {
    var lookThumbnailHandler: (
        photo: ImportedPhoto,
        settings: EditSettings,
        gpuMode: Int,
        edge: Int,
        shouldContinue: () -> Boolean,
    ) -> Bitmap? = { _, _, _, _, _ -> null }
    val performed = CopyOnWriteArrayList<Work>()
    val releaseDecodedRasterCalls = AtomicInteger()
    val closeCalls = AtomicInteger()

    override fun perform(work: Work, cancellation: RenderCancellation): WorkResult {
        performed += work
        return handler(work, cancellation)
    }

    override fun renderLookThumbnail(
        photo: ImportedPhoto,
        settings: EditSettings,
        gpuMode: Int,
        edge: Int,
        shouldContinue: () -> Boolean,
    ): Bitmap? = lookThumbnailHandler(photo, settings, gpuMode, edge, shouldContinue)

    override fun releaseDecodedRaster() {
        releaseDecodedRasterCalls.incrementAndGet()
    }

    override fun close() {
        closeCalls.incrementAndGet()
    }
}

internal class FakePreviewCacheSink : EditorPreviewCacheSink {
    val busyEvents = CopyOnWriteArrayList<Boolean>()
    val accepted = CopyOnWriteArrayList<Pair<PhotoIdentity, EditSettings>>()
    val closeCalls = AtomicInteger()

    override fun setForegroundBusy(owner: String, busy: Boolean) {
        busyEvents += busy
    }

    override suspend fun accept(photo: ImportedPhoto, edits: EditSettings, image: Bitmap) {
        accepted += photo.identity to edits
    }

    override fun close() {
        closeCalls.incrementAndGet()
    }
}

internal class EditorViewModelTestHarness : AutoCloseable {
    val root: File = Files.createTempDirectory("rawlab-vm-jvm").toFile()
    val app = TestEditorApplication(root)
    val mainExecutor = Executors.newSingleThreadExecutor { Thread(it, "test-vm-main") }
    private val mainThreadRef = AtomicInteger(0)
    @Volatile private var mainThread: Thread? = null
    val mainDispatcher: CoroutineDispatcher = mainExecutor.asCoroutineDispatcher()
    val ioExecutor = Executors.newSingleThreadExecutor { Thread(it, "test-vm-io") }
    val ioDispatcher: CoroutineDispatcher = ioExecutor.asCoroutineDispatcher()
    val scope = CoroutineScope(SupervisorJob() + mainDispatcher)
    val previewCache = FakePreviewCacheSink()
    val uptime = AtomicLong(10_000L)
    val deletedIncompleteExports = CopyOnWriteArrayList<Pair<Uri, Uri?>>()
    val usageConsent = object : UsageConsentStore {
        private var enabled = false
        override fun load(): Boolean = enabled
        override fun save(enabled: Boolean) { this.enabled = enabled }
    }
    val usageInstallId = object : UsageInstallId {
        override fun obtain(): String = "00000000-0000-4000-8000-000000000001"
        override fun delete() = Unit
    }

    val testLookValidator = LookValidator { file ->
        val text = file.readText()
        if ("LUT_3D_SIZE" in text) LookValidation(LookFormat.CUBE, 0)
        else throw IllegalArgumentException("Invalid look: ${file.name}")
    }
    val testDcpCompiler = DcpCompiler { _, _, _, _ -> throw UnsupportedOperationException("No DCP in JVM test") }
    val tilePlanner: ViewportTilePlanner = object : ViewportTilePlanner {
        override fun pyramidLevel(zoomScale: Float, baseScale: Float): Int? {
            if (!zoomScale.isFinite() || !baseScale.isFinite() || zoomScale <= 0f ||
                minOf(1f, zoomScale) <= baseScale * 1.05f
            ) return null
            val threshold = baseScale * 1.05f
            val skipLevel1Threshold = baseScale * 1.35f
            return when {
                zoomScale >= 0.65f -> 0
                zoomScale >= 0.325f && 0.5f > skipLevel1Threshold -> 1
                0.25f > threshold -> 2
                0.5f > skipLevel1Threshold -> 1
                else -> 0
            }
        }

        override fun pyramidTiles(
            visibleRect: NormalizedRect,
            fullNativeWidth: Int,
            fullNativeHeight: Int,
            zoomScale: Float,
            baseScale: Float,
            tileSize: Int,
            overscanRing: Int,
        ): List<DetailTileSpec> {
            val level = pyramidLevel(zoomScale, baseScale) ?: return emptyList()
            if (tileSize <= 0 || fullNativeWidth <= 0 || fullNativeHeight <= 0 ||
                visibleRect.width <= 0f || visibleRect.height <= 0f
            ) return emptyList()
            val levelScale = 1f / (1 shl level)
            val nativeSpan = tileSize shl level
            val vx0 = kotlin.math.floor(visibleRect.x0 * fullNativeWidth).toInt().coerceIn(0, fullNativeWidth - 1)
            val vy0 = kotlin.math.floor(visibleRect.y0 * fullNativeHeight).toInt().coerceIn(0, fullNativeHeight - 1)
            val vx1 = kotlin.math.ceil(visibleRect.x1 * fullNativeWidth).toInt().coerceIn(vx0 + 1, fullNativeWidth)
            val vy1 = kotlin.math.ceil(visibleRect.y1 * fullNativeHeight).toInt().coerceIn(vy0 + 1, fullNativeHeight)
            val maxCol = (fullNativeWidth - 1) / nativeSpan
            val maxRow = (fullNativeHeight - 1) / nativeSpan
            val colMin = maxOf(0, vx0 / nativeSpan)
            val colMax = minOf(maxCol, maxOf(0, (vx1 - 1) / nativeSpan))
            val rowMin = maxOf(0, vy0 / nativeSpan)
            val rowMax = minOf(maxRow, maxOf(0, (vy1 - 1) / nativeSpan))
            val cx = (visibleRect.x0 + visibleRect.x1) * 0.5f
            val cy = (visibleRect.y0 + visibleRect.y1) * 0.5f
            fun makeSpec(col: Int, row: Int): DetailTileSpec? {
                val px0 = col * nativeSpan
                val px1 = minOf(fullNativeWidth, px0 + nativeSpan)
                val py0 = row * nativeSpan
                val py1 = minOf(fullNativeHeight, py0 + nativeSpan)
                if (px1 <= px0 || py1 <= py0) return null
                val rect = NormalizedRect(
                    px0.toFloat() / fullNativeWidth,
                    py0.toFloat() / fullNativeHeight,
                    px1.toFloat() / fullNativeWidth,
                    py1.toFloat() / fullNativeHeight,
                )
                val edge = minOf(tileSize, maxOf(1, kotlin.math.round(maxOf(px1 - px0, py1 - py0) * levelScale).toInt()))
                return DetailTileSpec(DetailTileKey(level, col, row), rect, edge)
            }
            val visibleSpecs = ArrayList<DetailTileSpec>()
            for (r in rowMin..rowMax) for (c in colMin..colMax) makeSpec(c, r)?.let { visibleSpecs += it }
            visibleSpecs.sortBy { s ->
                val dx = (s.rect.x0 + s.rect.x1) * 0.5f - cx
                val dy = (s.rect.y0 + s.rect.y1) * 0.5f - cy
                dx * dx + dy * dy
            }
            if (overscanRing <= 0) return visibleSpecs
            val seen = visibleSpecs.mapTo(HashSet()) { it.key }
            val oColMin = maxOf(0, colMin - overscanRing)
            val oColMax = minOf(maxCol, colMax + overscanRing)
            val oRowMin = maxOf(0, rowMin - overscanRing)
            val oRowMax = minOf(maxRow, rowMax + overscanRing)
            val overscanSpecs = ArrayList<DetailTileSpec>()
            for (r in oRowMin..oRowMax) for (c in oColMin..oColMax) {
                if (DetailTileKey(level, c, r) !in seen) makeSpec(c, r)?.let { overscanSpecs += it }
            }
            overscanSpecs.sortBy { s ->
                val dx = (s.rect.x0 + s.rect.x1) * 0.5f - cx
                val dy = (s.rect.y0 + s.rect.y1) * 0.5f - cy
                dx * dx + dy * dy
            }
            return visibleSpecs + overscanSpecs
        }

        override fun pyramidLevel0Grid(fullNativeWidth: Int, fullNativeHeight: Int, tileSize: Int): List<DetailTileSpec> =
            pyramidTiles(NormalizedRect(0f, 0f, 1f, 1f), fullNativeWidth, fullNativeHeight, 1f, 0.1f, tileSize, 0)

        override fun detailOverlayCovers(
            normalizedRect: NormalizedRect,
            pixelWidth: Int,
            pixelHeight: Int,
            fullNativeWidth: Int,
            fullNativeHeight: Int,
            visibleRect: NormalizedRect,
            requiredZoomScale: Float,
            maxOutputLongEdge: Int,
        ): Boolean {
            val tol = 0.0005f
            if (normalizedRect.x0 > visibleRect.x0 + tol || normalizedRect.y0 > visibleRect.y0 + tol ||
                normalizedRect.x1 < visibleRect.x1 - tol || normalizedRect.y1 < visibleRect.y1 - tol ||
                normalizedRect.width <= 0f || pixelWidth <= 0 || pixelHeight <= 0 ||
                fullNativeWidth <= 0 || fullNativeHeight <= 0
            ) return false
            val nativeW = normalizedRect.width * fullNativeWidth.toFloat()
            val nativeH = normalizedRect.height * fullNativeHeight.toFloat()
            val density = pixelWidth.toFloat() / nativeW
            val maxAch = if (maxOutputLongEdge > 0) minOf(1f, maxOutputLongEdge.toFloat() / maxOf(1f, maxOf(nativeW, nativeH))) else 1f
            return density >= minOf(1f, requiredZoomScale, maxAch) * 0.9f
        }
    }

    init {
        mainExecutor.submit { mainThread = Thread.currentThread() }.get(5, TimeUnit.SECONDS)
    }

    fun createStorage(): PhotoStorage = PhotoStorage(
        context = app,
        looksDirectory = File(app.filesDirectory, "looks"),
        lookValidator = testLookValidator,
        dcpCompiler = testDcpCompiler,
        bundledFilms = emptyList(),
    )

    fun createDependencies(
        storage: PhotoStorage = createStorage(),
        editStoreFactory: (File) -> EditStore = { EditStore(it) },
        renderHandler: (Work, RenderCancellation) -> WorkResult = { work, _ -> defaultRender(work) },
        renderGateway: EditorRenderGateway = FakeRenderGateway(renderHandler),
        lookWorkRunner: (LookWork) -> LookResult = { runLookWork(storage, it) },
        masterRecipesLoader: () -> List<MasterRecipe> = { emptyList() },
        hdrLookImporter: (Uri) -> HDRLookSettings = { throw UnsupportedOperationException() },
        hdrSilverInstaller: () -> HDRLookSettings = { throw UnsupportedOperationException() },
        hdrSilverMasterLoader: () -> AdjustmentPayload = { throw UnsupportedOperationException() },
        hdrCameraProfileImporter: (Uri) -> HDRCameraProfile = { throw UnsupportedOperationException() },
        previewResizeDelayMs: Long = 50L,
        detailDebounceDelayMs: Long = 50L,
        detailOverscanRing: Int = 0,
        saveNoticeFadeDelayMs: Long = 5_000L,
        sourceValidator: (ImportedPhoto) -> () -> Unit = { photo -> { check(photo.file.isFile) } },
        retainSystemPhoto: ((Uri) -> Uri)? = { it },
        ioDispatcherOverride: CoroutineDispatcher = ioDispatcher,
        lookPreviewDispatcher: CoroutineDispatcher = ioDispatcher,
        lookPreviewDebounceMs: Long = 0L,
        lookPreviewMaxCachedEntries: Int = LookPreviewPlanner.DEFAULT_MAX_CACHED_ENTRIES,
        lookPreviewNeighborPadding: Int = LookPreviewPlanner.DEFAULT_FILM_NEIGHBOR_PADDING,
        referenceRenderGateway: EditorReferenceRenderGateway = DefaultReferenceRenderGateway(storage),
        referenceDispatcher: CoroutineDispatcher? = ioDispatcher,
        albumPhotosLoader: () -> List<com.rawlab.android.photo.AlbumPhoto> = { emptyList() },
        displayNameResolver: (Uri) -> String? = { uri -> uri.lastPathSegment?.substringAfterLast('/') },
        focusPointInspector: (File) -> FocusPointInfo = { FocusPointInfo() },
        focusPointProjector: (Long, File?, FocusPointInfo, GeometrySettings) -> FocusPointProjection? = { _, _, info, _ ->
            if (!info.available) FocusPointProjection(visible = false)
            else FocusPointProjection(
                visible = true,
                hasBox = info.hasBox,
                normX = info.normX,
                normY = info.normY,
                normWidth = info.normWidth,
                normHeight = info.normHeight,
                outputWidth = info.orientedSourceWidth,
                outputHeight = info.orientedSourceHeight,
            )
        },
        editorScope: CoroutineScope = scope,
        subjectEngineFactory: () -> SubjectMaskEngine = { error("This test has no subject engine") },
        objectEngineFactory: (SubjectMaskEngine?, () -> com.rawlab.android.engine.SubjectLevel) -> com.rawlab.android.engine.ObjectMaskEngine = { _, _ ->
            error("This test has no object engine")
        },
        objectSettleDelayMs: Long = 80L,
        subjectPictureRenderer: suspend (ImportedPhoto, EditSettings) -> Bitmap = { _, _ -> TestBitmaps.stub() },
        maskOverlayRenderer: ((EditSettings, MaskOverlayRenderKey) -> Bitmap?)? = null,
        networkMetered: () -> Boolean = { false },
    ): EditorDependencies {
        val editStore = EditorEditStore(File(app.filesDirectory, "edits"), editStoreFactory)
        val draftStore = EditorDraftStore(File(app.filesDirectory, "editor-draft"))
        val usageLazy = lazy { UsageAnalytics(usageConsent, usageInstallId, UnavailableUsageTransport) }
        return EditorDependencies(
            storage = storage,
            editStore = editStore,
            draftStore = draftStore,
            presetStoreFactory = { com.rawlab.android.presets.AdjustmentPresetStore(File(app.filesDirectory, "presets")) },
            renderGateway = renderGateway,
            renderer = null,
            previewCache = previewCache,
            exportCleanup = ExportDestinationCleanup(scope) { destination, original ->
                deletedIncompleteExports += destination to original
            },
            strings = EditorStrings(
                text = { id ->
                    when (id) {
                        R.string.export_done -> "Export complete"
                        R.string.message_cancelled -> "Cancelled"
                        R.string.look_unavailable -> "Look unavailable"
                        R.string.look_degraded_neutral_preview -> "Look unavailable; previewing remaining adjustments with Neutral look (export locked)."
                        R.string.switch_to_neutral_look -> "Switch to Neutral Look"
                        R.string.editor_group_local -> "Local"
                        R.string.fine_adjustments -> "Fine Adjustments"
                        R.string.status_on -> "On"
                        R.string.halation_amount -> "Halation"
                        R.string.bloom_amount -> "Bloom"
                        R.string.hsl_target -> "Target Adjustment"
                        R.string.app_settings -> "Settings"
                        R.string.open_settings_ellipsis -> "Settings…"
                        R.string.open_settings_button -> "Open Settings…"
                        R.string.settings_tab_general -> "General"
                        R.string.settings_tab_performance -> "Performance & AI"
                        R.string.settings_tab_storage -> "Storage & Cache"
                        R.string.settings_tab_privacy -> "Privacy & Diagnostics"
                        R.string.settings_tab_privacy_updates -> "Privacy & Updates"
                        R.string.settings_tab_assistant -> "Smart Assistant"
                        R.string.settings_edited_thumbnail_cache -> "Edited Thumbnail Cache"
                        R.string.settings_local_imported_copies -> "Local Imported Copies Cache"
                        R.string.settings_camera_transfer_cache -> "Camera Transfer Cache"
                        R.string.settings_clear_cache -> "Clear Cache"
                        R.string.settings_cache_cleared -> "Cache cleared."
                        R.string.settings_cache_reassurance -> "Clearing cache does not delete original photos, edits, presets, or imported looks."
                        else -> "str:$id"
                    }
                },
                format = { id, args -> "fmt:$id:${args.joinToString(",")}" },
            ),
            scope = editorScope,
            ioDispatcher = ioDispatcherOverride,
            mainDelivery = { action -> mainExecutor.execute(action) },
            uptimeMillis = { uptime.get() },
            lookPreferencesFactory = { app.getSharedPreferences("look-browser", Context.MODE_PRIVATE) },
            systemPhotoPreferencesFactory = { app.getSharedPreferences("system-photo-requests", Context.MODE_PRIVATE) },
            usageFactory = { usageLazy.value },
            recordUsage = { usageLazy.value.record(it) },
            batchProcessorFactory = { mode, db -> NativeProcessor(mode, db) },
            migrationProcessorFactory = { mode, db -> NativeProcessor(mode, db) },
            masterRecipesLoader = masterRecipesLoader,
            lookWorkRunner = lookWorkRunner,
            hdrLookImporter = hdrLookImporter,
            hdrSilverInstaller = hdrSilverInstaller,
            hdrSilverMasterLoader = hdrSilverMasterLoader,
            hdrCameraProfileImporter = hdrCameraProfileImporter,
            uncroppedGeometrySize = { pair, _ -> pair.nativeWidth to pair.nativeHeight },
            previewResizedDelayMs = previewResizeDelayMs,
            detailDebounceDelayMs = detailDebounceDelayMs,
            detailOverscanRing = detailOverscanRing,
            saveNoticeFadeDelayMs = saveNoticeFadeDelayMs,
            sourceValidator = sourceValidator,
            parseSystemPhotoUri = { raw ->
                val parsed = java.net.URI(raw)
                TestUri.of(parsed.path ?: raw, scheme = parsed.scheme ?: "file", authority = parsed.authority ?: "")
            },
            retainSystemPhoto = retainSystemPhoto,
            curveSampler = { settings, channel ->
                val shape = settings.shape(channel)
                if (shape.points.size >= 2) shape.points
                else listOf(
                    com.rawlab.android.settings.ToneCurvePoint(0.0, 0.0),
                    com.rawlab.android.settings.ToneCurvePoint(1.0, 1.0),
                )
            },
            curvePointSampler = { settings, channel, x ->
                com.rawlab.android.settings.ToneCurveInputSession.fallbackEvaluateY(
                    settings.replacing(com.rawlab.android.settings.ToneCurveChannel.RGB, settings.shape(channel)),
                    x,
                )
            },
            viewportTilePlanner = tilePlanner,
            lookPreviewDispatcher = lookPreviewDispatcher,
            lookPreviewDebounceMs = lookPreviewDebounceMs,
            lookPreviewMaxCachedEntries = lookPreviewMaxCachedEntries,
            lookPreviewNeighborPadding = lookPreviewNeighborPadding,
            referenceRenderGateway = referenceRenderGateway,
            referenceDispatcher = referenceDispatcher,
            albumPhotosLoader = albumPhotosLoader,
            displayNameResolver = displayNameResolver,
            focusPointInspector = focusPointInspector,
            focusPointProjector = focusPointProjector,
            subjectEngineFactory = subjectEngineFactory,
            objectEngineFactory = objectEngineFactory,
            objectSettleDelayMs = objectSettleDelayMs,
            subjectPictureRenderer = subjectPictureRenderer,
            maskOverlayRenderer = maskOverlayRenderer,
            networkMetered = networkMetered,
        )
    }

    fun defaultRender(work: Work, editStoreDir: File = File(app.filesDirectory, "edits")): WorkResult = when (work) {
        is Work.Import -> {
            val file = work.retained?.file ?: File(work.uri.path ?: error("missing path"))
            val photo = work.retained ?: ImportedPhoto(
                work.uri,
                file.name,
                file,
                PhotoIdentity(work.uri.toString()),
                PhotoInputKind.RAW,
                validateOriginal = { check(file.isFile) },
            )
            val record = runCatching { EditStore(editStoreDir).readState(photo.identity, isX3f = false) }.getOrNull()
            val edits = record?.settings ?: EditSettings()
            WorkResult.Preview(
                Work.Preview(
                    photo, edits, false, work.gpuMode,
                    importing = true, restored = record?.settings != null, importedRecord = record,
                    persistOnImport = work.x3fModeOverride != null, ownsImportedInput = false,
                ),
                TestBitmaps.pair(1600, 1200),
            )
        }
        is Work.Preview -> WorkResult.Preview(work, TestBitmaps.pair(work.edge, (work.edge * 3) / 4))
        is Work.DetailPreview -> {
            val fullW = 6000
            val fullH = 4000
            val roiNativeW = (work.roi.overscanRect.width * fullW).coerceAtLeast(1f)
            val roiNativeH = (work.roi.overscanRect.height * fullH).coerceAtLeast(1f)
            val density = minOf(work.roi.zoomScale, 1f)
            val capScale = work.roi.maxOutputLongEdge.toFloat() / maxOf(roiNativeW, roiNativeH)
            val scale = minOf(density, capScale)
            val pw = maxOf(1, (roiNativeW * scale).toInt())
            val ph = maxOf(1, (roiNativeH * scale).toInt())
            WorkResult.DetailPreview(
                work,
                PreviewDetailOverlay(
                    neutral = if (work.includeNeutral) TestBitmaps.stub() else null,
                    result = TestBitmaps.stub(),
                    hdrNeutral = null,
                    hdrResult = null,
                    normalizedRect = work.roi.overscanRect,
                    pixelWidth = pw,
                    pixelHeight = ph,
                    fullNativeWidth = fullW,
                    fullNativeHeight = fullH,
                    sourceRevision = work.sourceRevision,
                    editRevision = work.editRevision,
                    tileKey = work.tileKey,
                ),
            )
        }
        is Work.HslProbe -> WorkResult.HslProbe(work, com.rawlab.android.settings.HslTargetSample.unavailable(work.revision, com.rawlab.android.settings.HslTargetAvailability.FAILED))
        is Work.WbProbe -> WorkResult.WbProbe(work, com.rawlab.android.engine.NativeProcessor.WbProbeSample(com.rawlab.android.engine.NativeProcessor.WbProbeAvailability.UNAVAILABLE, 6500f, 0f, 0, 0))
        is Work.CameraHDRPreflight -> WorkResult.CameraHDRPreflight(work)
        is Work.Export -> WorkResult.Export
        is Work.AutoAdjust -> WorkResult.AutoAdjust(
            work,
            com.rawlab.android.engine.AutoAdjustEstimate(
                exposure = 0.5,
                whiteBalance = com.rawlab.android.engine.AutoAdjustWhiteBalance.Unavailable,
                contrast = 0.08,
                highlights = -0.2,
                shadows = 0.15,
                blackPoint = -0.05,
                whitePoint = 0.06,
                vibrance = 0.12,
            ),
        )
    }

    fun createViewModel(
        storage: PhotoStorage = createStorage(),
        editStoreFactory: (File) -> EditStore = { EditStore(it) },
        renderHandler: (Work, RenderCancellation) -> WorkResult = { work, _ -> defaultRender(work) },
        renderGateway: EditorRenderGateway = FakeRenderGateway(renderHandler),
        lookWorkRunner: (LookWork) -> LookResult = { runLookWork(storage, it) },
        masterRecipesLoader: () -> List<MasterRecipe> = { emptyList() },
        hdrLookImporter: (Uri) -> HDRLookSettings = { throw UnsupportedOperationException() },
        hdrCameraProfileImporter: (Uri) -> HDRCameraProfile = { throw UnsupportedOperationException() },
        previewResizeDelayMs: Long = 50L,
        detailDebounceDelayMs: Long = 50L,
        detailOverscanRing: Int = 0,
        sourceValidator: (ImportedPhoto) -> () -> Unit = { photo -> { check(photo.file.isFile) } },
        lookPreviewDispatcher: CoroutineDispatcher = ioDispatcher,
        lookPreviewDebounceMs: Long = 0L,
        lookPreviewMaxCachedEntries: Int = LookPreviewPlanner.DEFAULT_MAX_CACHED_ENTRIES,
        lookPreviewNeighborPadding: Int = LookPreviewPlanner.DEFAULT_FILM_NEIGHBOR_PADDING,
        referenceRenderGateway: EditorReferenceRenderGateway = DefaultReferenceRenderGateway(storage),
        referenceDispatcher: CoroutineDispatcher? = ioDispatcher,
        albumPhotosLoader: () -> List<com.rawlab.android.photo.AlbumPhoto> = { emptyList() },
        displayNameResolver: (Uri) -> String? = { uri -> uri.lastPathSegment?.substringAfterLast('/') },
        focusPointInspector: (File) -> FocusPointInfo = { FocusPointInfo() },
        focusPointProjector: (Long, File?, FocusPointInfo, GeometrySettings) -> FocusPointProjection? = { _, _, info, _ ->
            if (!info.available) FocusPointProjection(visible = false)
            else FocusPointProjection(
                visible = true,
                hasBox = info.hasBox,
                normX = info.normX,
                normY = info.normY,
                normWidth = info.normWidth,
                normHeight = info.normHeight,
                outputWidth = info.orientedSourceWidth,
                outputHeight = info.orientedSourceHeight,
            )
        },
    ): EditorViewModel = onMain {
        EditorViewModel(
            app,
            createDependencies(
                storage = storage,
                editStoreFactory = editStoreFactory,
                renderHandler = renderHandler,
                renderGateway = renderGateway,
                lookWorkRunner = lookWorkRunner,
                masterRecipesLoader = masterRecipesLoader,
                hdrLookImporter = hdrLookImporter,
                hdrCameraProfileImporter = hdrCameraProfileImporter,
                previewResizeDelayMs = previewResizeDelayMs,
                detailDebounceDelayMs = detailDebounceDelayMs,
                detailOverscanRing = detailOverscanRing,
                sourceValidator = sourceValidator,
                lookPreviewDispatcher = lookPreviewDispatcher,
                lookPreviewDebounceMs = lookPreviewDebounceMs,
                lookPreviewMaxCachedEntries = lookPreviewMaxCachedEntries,
                lookPreviewNeighborPadding = lookPreviewNeighborPadding,
                referenceRenderGateway = referenceRenderGateway,
                referenceDispatcher = referenceDispatcher,
                albumPhotosLoader = albumPhotosLoader,
                displayNameResolver = displayNameResolver,
                focusPointInspector = focusPointInspector,
                focusPointProjector = focusPointProjector,
            ),
        )
    }

    fun <T> onMain(block: () -> T): T {
        if (Thread.currentThread() === mainThread) return block()
        return mainExecutor.submit(Callable(block)).get(10, TimeUnit.SECONDS)
    }

    fun drainMain() = onMain { }

    fun awaitState(model: EditorViewModel, timeoutMs: Long = 10_000L, predicate: (EditorState) -> Boolean) {
        val deadline = System.currentTimeMillis() + timeoutMs
        while (System.currentTimeMillis() < deadline) {
            if (onMain { predicate(model.state.value) }) return
            Thread.sleep(15)
        }
        val latest = onMain { model.state.value }
        assertTrue("Timed out waiting for EditorState; latest=$latest", predicate(latest))
    }

    fun createTempPhoto(name: String = "photo.raw"): Pair<File, Uri> {
        val file = File(root, name).apply { writeText("raw-content-$name") }
        return file to TestUri.of("/${file.absolutePath.trimStart('/')}", scheme = "file", authority = "")
    }

    fun syntheticCube(name: String = "look.cube"): File = File(root, name).apply {
        writeText(
            """
            #Gamma:F-Log2 to Synthetic Look
            #Gamut:F-Gamut to ITU-R BT.709
            LUT_3D_SIZE 2
            DOMAIN_MIN 0 0 0
            DOMAIN_MAX 1 1 1
            0 0 0
            1 0 0
            0 1 0
            1 1 0
            0 0 1
            1 0 1
            0 1 1
            1 1 1
            """.trimIndent() + "\n",
        )
    }

    override fun close() {
        scope.cancel()
        mainExecutor.shutdownNow()
        ioExecutor.shutdownNow()
        root.deleteRecursively()
    }
}
