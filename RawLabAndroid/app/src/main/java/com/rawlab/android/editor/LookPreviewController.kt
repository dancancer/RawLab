package com.rawlab.android.editor

import android.content.SharedPreferences
import android.graphics.Bitmap
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.selectable
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LookChoice
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.util.concurrent.atomic.AtomicLong

/**
 * 大师配方与胶片外观共用的单槽串行小图控制器：
 * 同一时间在两个列表中最多只渲染一张 192px 小图，共享有界 LRU 缓存、取消代号与让路门控。
 */
internal class LookPreviewController(
    private val scope: CoroutineScope,
    private val workerDispatcher: CoroutineDispatcher = Dispatchers.Default,
    private val debounceMs: Long = LookPreviewPlanner.REFRESH_DEBOUNCE_MS,
    maxCachedEntries: Int = LookPreviewPlanner.defaultMaxCachedEntries(),
    private val filmNeighborPadding: Int = LookPreviewPlanner.DEFAULT_FILM_NEIGHBOR_PADDING,
    private val preferencesProvider: (() -> SharedPreferences)? = null,
    private val recipesProvider: () -> List<MasterRecipe>,
    private val renderThumbnail: (
        photo: ImportedPhoto,
        settings: EditSettings,
        gpuMode: Int,
        edge: Int,
        shouldContinue: () -> Boolean,
    ) -> Bitmap?,
) {
    private val lock = Any()
    private val jobEpoch = AtomicLong(0L)
    private val cache = LookPreviewCache<Bitmap>(maxCachedEntries)

    private val _livePreviewsEnabled = MutableStateFlow(true)
    val livePreviewsEnabled: StateFlow<Boolean> = _livePreviewsEnabled.asStateFlow()

    private val _masterRecipePreviews = MutableStateFlow<Map<String, Bitmap>>(emptyMap())
    val masterRecipePreviews: StateFlow<Map<String, Bitmap>> = _masterRecipePreviews.asStateFlow()

    private val _filmPreviews = MutableStateFlow<Map<String, Bitmap>>(emptyMap())
    val filmPreviews: StateFlow<Map<String, Bitmap>> = _filmPreviews.asStateFlow()

    private var preferenceLoaded: Boolean = preferencesProvider == null
    private var userOverrodePreference: Boolean = false
    private var masterRecipePickerVisible: Boolean = false
    private var visibleMasterRecipeIds: Set<String> = emptySet()
    private var filmPickerVisible: Boolean = false
    private var orderedFilmIds: List<String> = emptyList()
    private var visibleFilmIds: Set<String> = emptySet()

    private var editorActive: Boolean = true
    private var lastPhoto: ImportedPhoto? = null
    private var lastEdits: EditSettings = EditSettings()
    private var lastGpuMode: Int = NativeProcessor.AUTO
    private var lastCanRender: Boolean = false
    private var lastAsShotTemperature: Float? = null
    private var lastAsShotTint: Float? = null
    private var lastAnalogAvailable: Boolean = true
    private var lastLooksById: Map<String, LookChoice> = emptyMap()

    private var renderJob: Job? = null
    private var inFlightItem: LookPreviewItemId? = null
    @Volatile private var cachedRecipes: List<MasterRecipe>? = null

    init {
        if (preferencesProvider != null) {
            scope.launch(workerDispatcher) { ensurePreferenceLoaded() }
        }
    }

    fun setLivePreviewsEnabled(enabled: Boolean) {
        val jobToStart = synchronized(lock) {
            userOverrodePreference = true
            preferenceLoaded = true
            val changed = _livePreviewsEnabled.value != enabled
            _livePreviewsEnabled.value = enabled
            if (!enabled) {
                clearCacheLocked()
                null
            } else if (changed) {
                syncKeysFromLastContextLocked()
                scheduleIfNeededLocked(immediate = true)
            } else {
                null
            }
        }
        preferencesProvider?.let { provider ->
            runCatching { LookLivePreviewPreference.write(provider(), enabled) }
        }
        jobToStart?.start()
    }

    fun setMasterRecipePickerVisible(visible: Boolean) {
        val jobToStart = synchronized(lock) {
            if (masterRecipePickerVisible == visible) return@synchronized null
            masterRecipePickerVisible = visible
            if (!visible) {
                visibleMasterRecipeIds = emptySet()
                cache.cancelInFlight(LookPreviewDomain.MASTER_RECIPE)
                if (inFlightItem?.domain == LookPreviewDomain.MASTER_RECIPE) {
                    cancelInFlightLocked()
                    scheduleIfNeededLocked(immediate = true)
                } else {
                    if (!anyPickerVisibleLocked()) cancelInFlightLocked()
                    null
                }
            } else {
                scheduleIfNeededLocked(immediate = true)
            }
        }
        jobToStart?.start()
    }

    fun setVisibleMasterRecipeIds(visibleIds: Set<String>) {
        val jobToStart = synchronized(lock) {
            if (visibleMasterRecipeIds == visibleIds) return@synchronized null
            visibleMasterRecipeIds = visibleIds
            if (visibleIds.isNotEmpty()) {
                cache.touchVisible(visibleIds.mapTo(HashSet(visibleIds.size)) {
                    LookPreviewItemId(LookPreviewDomain.MASTER_RECIPE, it)
                })
            }
            if (isMasterRecipeActiveLocked()) scheduleIfNeededLocked(immediate = true) else null
        }
        jobToStart?.start()
    }

    fun setFilmPickerVisible(visible: Boolean) {
        val jobToStart = synchronized(lock) {
            if (filmPickerVisible == visible) return@synchronized null
            filmPickerVisible = visible
            if (!visible) {
                visibleFilmIds = emptySet()
                cache.cancelInFlight(LookPreviewDomain.FILM)
                if (inFlightItem?.domain == LookPreviewDomain.FILM) {
                    cancelInFlightLocked()
                    scheduleIfNeededLocked(immediate = true)
                } else {
                    if (!anyPickerVisibleLocked()) cancelInFlightLocked()
                    null
                }
            } else {
                scheduleIfNeededLocked(immediate = true)
            }
        }
        jobToStart?.start()
    }

    fun setFilmWindow(orderedIds: List<String>, visibleIds: Set<String>) {
        val jobToStart = synchronized(lock) {
            if (orderedFilmIds == orderedIds && visibleFilmIds == visibleIds) return@synchronized null
            orderedFilmIds = orderedIds
            visibleFilmIds = visibleIds
            if (visibleIds.isNotEmpty()) {
                cache.touchVisible(visibleIds.mapTo(HashSet(visibleIds.size)) {
                    LookPreviewItemId(LookPreviewDomain.FILM, it)
                })
            }
            if (!isFilmActiveLocked()) return@synchronized null
            val currentInFlight = inFlightItem
            if (currentInFlight != null && currentInFlight.domain == LookPreviewDomain.FILM) {
                val (vis, nearby) = LookPreviewPlanner.prioritizedFilmWindow(
                    orderedIds,
                    visibleIds,
                    filmNeighborPadding,
                )
                if (currentInFlight.itemId !in vis && currentInFlight.itemId !in nearby) {
                    cancelInFlightLocked()
                }
            }
            scheduleIfNeededLocked(immediate = true)
        }
        jobToStart?.start()
    }

    fun setEditorActive(active: Boolean) {
        val jobToStart = synchronized(lock) {
            if (editorActive == active) return@synchronized null
            editorActive = active
            if (!active) {
                cancelInFlightLocked()
                null
            } else {
                scheduleIfNeededLocked(immediate = true)
            }
        }
        jobToStart?.start()
    }

    fun updateContext(
        photo: ImportedPhoto?,
        edits: EditSettings,
        gpuMode: Int,
        canRender: Boolean = true,
        looks: List<LookChoice>? = null,
        asShotTemperature: Float? = null,
        asShotTint: Float? = null,
        analogAvailable: Boolean = true,
    ) {
        val jobToStart = synchronized(lock) {
            val prevCanRender = lastCanRender
            val prevGpuMode = lastGpuMode
            lastPhoto = photo
            lastEdits = edits
            lastGpuMode = gpuMode
            lastCanRender = canRender
            lastAsShotTemperature = asShotTemperature
            lastAsShotTint = asShotTint
            lastAnalogAvailable = analogAvailable

            val lookChangedIds = if (looks != null) updateLooksLocked(looks) else emptySet()
            if (!_livePreviewsEnabled.value) {
                return@synchronized null
            }
            val (masterChanged, filmChanged) = syncKeysFromLastContextLocked()
            if (cache.masterRecipeKey == null && cache.filmKey == null) {
                clearCacheLocked()
                return@synchronized null
            }
            val gpuChanged = prevGpuMode != gpuMode
            if (masterChanged || filmChanged || lookChangedIds.isNotEmpty()) {
                syncPublishedLocked()
            }
            if (!canRender) {
                cancelInFlightLocked()
                return@synchronized null
            }
            val needsRestart = masterChanged || filmChanged || gpuChanged ||
                (inFlightItem?.domain == LookPreviewDomain.FILM && inFlightItem?.itemId in lookChangedIds)
            if (needsRestart) {
                cancelInFlightLocked()
                // 仅在参数/基线变动时防抖；单纯删改外观立即续算
                val immediate = !masterChanged && !filmChanged && !gpuChanged
                scheduleIfNeededLocked(immediate = immediate)
            } else {
                // 例如导出结束、放大瓦片加载完成、松开滑杆后恢复渲染：立刻续算剩余未完成项
                val resumedFromBusy = !prevCanRender
                scheduleIfNeededLocked(immediate = resumedFromBusy)
            }
        }
        jobToStart?.start()
    }

    /** 外观被删除或改名时立即清掉受影响的小图缓存；若面板开着则自动补算。 */
    fun invalidateFilmIds(ids: Set<String>) {
        if (ids.isEmpty()) return
        val jobToStart = synchronized(lock) {
            val changed = cache.invalidateFilmItems(ids)
            if (changed) syncPublishedLocked()
            if (inFlightItem?.domain == LookPreviewDomain.FILM && inFlightItem?.itemId in ids) {
                cancelInFlightLocked()
            }
            if (isFilmActiveLocked() && editorActive && lastCanRender) {
                scheduleIfNeededLocked(immediate = true)
            } else {
                null
            }
        }
        jobToStart?.start()
    }

    /** 主画面、放大瓦片或导出刚提交时同步中断在途小图，避免与主渲染争抢引擎。 */
    fun cancelInFlight() {
        synchronized(lock) {
            cancelInFlightLocked()
        }
    }

    fun onPhotoSwitch() {
        synchronized(lock) {
            lastPhoto = null
            lastCanRender = false
            clearCacheLocked()
        }
    }

    fun clear() {
        synchronized(lock) {
            clearCacheLocked()
        }
    }

    private fun updateLooksLocked(looks: List<LookChoice>): Set<String> {
        val nextMap = LinkedHashMap<String, LookChoice>(looks.size)
        for (choice in looks) nextMap[choice.id] = choice
        val invalidated = HashSet<String>()
        for ((id, old) in lastLooksById) {
            val next = nextMap[id]
            if (next == null ||
                !next.available ||
                next.name != old.name ||
                next.compatibilityMode != old.compatibilityMode ||
                next.appearanceUnverified != old.appearanceUnverified
            ) {
                invalidated += id
            }
        }
        lastLooksById = nextMap
        if (invalidated.isNotEmpty()) {
            cache.invalidateFilmItems(invalidated)
        }
        return invalidated
    }

    private fun isFilmEligibleLocked(filmId: String): Boolean {
        if (filmId == LookPreviewPlanner.NEUTRAL_FILM_ID) return true
        val looks = lastLooksById
        if (looks.isEmpty()) return true
        return looks[filmId]?.available == true
    }

    private fun isMasterRecipeActiveLocked(): Boolean = _livePreviewsEnabled.value && masterRecipePickerVisible
    private fun isFilmActiveLocked(): Boolean = _livePreviewsEnabled.value && filmPickerVisible
    private fun anyPickerVisibleLocked(): Boolean = isMasterRecipeActiveLocked() || isFilmActiveLocked()

    private fun syncKeysFromLastContextLocked(): Pair<Boolean, Boolean> {
        val photo = lastPhoto
        val sourceKey = LookPreviewPlanner.sourceKeyFor(photo)
        val nextMasterKey = photo?.let {
            LookPreviewPlanner.makeMasterRecipeKey(sourceKey, lastEdits, it.inputKind)
        }
        val nextFilmKey = photo?.let {
            LookPreviewPlanner.makeFilmKey(
                sourceKey = sourceKey,
                settings = lastEdits,
                inputKind = it.inputKind,
                asShotTemperature = lastAsShotTemperature,
                asShotTint = lastAsShotTint,
                analogAvailable = lastAnalogAvailable,
            )
        }
        return cache.syncMasterRecipeKey(nextMasterKey) to cache.syncFilmKey(nextFilmKey)
    }

    private suspend fun ensurePreferenceLoaded() {
        val provider = preferencesProvider ?: return
        if (synchronized(lock) { preferenceLoaded }) return
        val stored = withContext(workerDispatcher) {
            runCatching { LookLivePreviewPreference.read(provider()) }.getOrDefault(true)
        }
        synchronized(lock) {
            preferenceLoaded = true
            if (!userOverrodePreference && _livePreviewsEnabled.value != stored) {
                _livePreviewsEnabled.value = stored
                if (!stored) clearCacheLocked()
            }
        }
    }

    private fun protectedVisibleLocked(): Set<LookPreviewItemId> {
        val out = HashSet<LookPreviewItemId>()
        if (isMasterRecipeActiveLocked()) {
            for (id in visibleMasterRecipeIds) out += LookPreviewItemId(LookPreviewDomain.MASTER_RECIPE, id)
        }
        if (isFilmActiveLocked()) {
            for (id in visibleFilmIds) out += LookPreviewItemId(LookPreviewDomain.FILM, id)
        }
        return out
    }

    private fun clearCacheLocked() {
        jobEpoch.incrementAndGet()
        renderJob?.cancel()
        renderJob = null
        inFlightItem = null
        cache.clear()
        syncPublishedLocked()
    }

    private fun cancelInFlightLocked() {
        if (renderJob != null || inFlightItem != null) {
            jobEpoch.incrementAndGet()
            renderJob?.cancel()
            renderJob = null
            inFlightItem = null
        }
    }

    private fun syncPublishedLocked() {
        val nextMaster = cache.masterRecipeImages()
        if (!mapsReferenceEqual(_masterRecipePreviews.value, nextMaster)) {
            _masterRecipePreviews.value = nextMaster
        }
        val nextFilm = cache.filmImages()
        if (!mapsReferenceEqual(_filmPreviews.value, nextFilm)) {
            _filmPreviews.value = nextFilm
        }
    }

    private fun mapsReferenceEqual(a: Map<String, Bitmap>, b: Map<String, Bitmap>): Boolean {
        if (a.size != b.size) return false
        for ((k, v) in a) {
            if (b[k] !== v) return false
        }
        return true
    }

    private suspend fun loadRecipesIfNeeded(): List<MasterRecipe> {
        cachedRecipes?.let { return it }
        val loaded = withContext(workerDispatcher) {
            runCatching { recipesProvider().selectable() }.getOrDefault(emptyList())
        }
        if (loaded.isNotEmpty()) {
            synchronized(lock) {
                if (cachedRecipes == null) cachedRecipes = loaded
            }
        }
        return loaded
    }

    private fun hasPotentialWorkLocked(): Boolean {
        if (!editorActive || !lastCanRender || lastPhoto == null) return false
        if (!anyPickerVisibleLocked()) return false
        if (isMasterRecipeActiveLocked() && cache.masterRecipeKey != null && cachedRecipes == null) return true
        return cache.nextPendingItem(
            masterPanelVisible = isMasterRecipeActiveLocked(),
            masterRecipes = cachedRecipes.orEmpty(),
            visibleMasterRecipeIds = visibleMasterRecipeIds,
            filmPanelVisible = isFilmActiveLocked(),
            orderedFilmIds = orderedFilmIds,
            visibleFilmIds = visibleFilmIds,
            filmNeighborPadding = filmNeighborPadding,
            isFilmEligible = ::isFilmEligibleLocked,
        ) != null
    }

    private fun scheduleIfNeededLocked(immediate: Boolean = false): Job? {
        if (!hasPotentialWorkLocked()) return null
        if (renderJob?.isActive == true) return null
        val expectedEpoch = jobEpoch.incrementAndGet()
        val delayMs = if (immediate) 0L else debounceMs
        val job = scope.launch(start = CoroutineStart.LAZY) {
            runRenderLoop(expectedEpoch, delayMs)
        }
        renderJob = job
        return job
    }

    private data class RenderTask(
        val item: LookPreviewItemId,
        val photo: ImportedPhoto,
        val previewEdits: EditSettings,
        val gpuMode: Int,
        val generation: Long,
        val masterKey: MasterRecipePreviewKey?,
        val filmKey: FilmLookPreviewKey?,
    )

    private fun isJobValidLocked(expectedEpoch: Long): Boolean =
        jobEpoch.get() == expectedEpoch && editorActive && lastCanRender && anyPickerVisibleLocked()

    private fun isTaskStillValidLocked(expectedEpoch: Long, task: RenderTask): Boolean {
        if (!isJobValidLocked(expectedEpoch)) return false
        return when (task.item.domain) {
            LookPreviewDomain.MASTER_RECIPE ->
                isMasterRecipeActiveLocked() &&
                    cache.masterRecipeGeneration == task.generation &&
                    cache.masterRecipeKey == task.masterKey
            LookPreviewDomain.FILM ->
                isFilmActiveLocked() &&
                    cache.filmGeneration == task.generation &&
                    cache.filmKey == task.filmKey &&
                    isFilmEligibleLocked(task.item.itemId)
        }
    }

    private fun pickNextTaskLocked(expectedEpoch: Long): RenderTask? {
        if (!isJobValidLocked(expectedEpoch)) return null
        val photo = lastPhoto ?: return null
        val next = cache.nextPendingItem(
            masterPanelVisible = isMasterRecipeActiveLocked(),
            masterRecipes = cachedRecipes.orEmpty(),
            visibleMasterRecipeIds = visibleMasterRecipeIds,
            filmPanelVisible = isFilmActiveLocked(),
            orderedFilmIds = orderedFilmIds,
            visibleFilmIds = visibleFilmIds,
            filmNeighborPadding = filmNeighborPadding,
            isFilmEligible = ::isFilmEligibleLocked,
        ) ?: return null
        return when (next.domain) {
            LookPreviewDomain.MASTER_RECIPE -> {
                val key = cache.masterRecipeKey ?: return null
                val recipe = cachedRecipes.orEmpty().firstOrNull { it.id == next.itemId } ?: return null
                val previewEdits = LookPreviewPlanner.masterRecipePreviewSettings(lastEdits, recipe, photo.inputKind)
                inFlightItem = next
                RenderTask(next, photo, previewEdits, lastGpuMode, cache.masterRecipeGeneration, key, null)
            }
            LookPreviewDomain.FILM -> {
                val key = cache.filmKey ?: return null
                val previewEdits = LookPreviewPlanner.filmPreviewSettings(key, next.itemId)
                inFlightItem = next
                RenderTask(next, photo, previewEdits, lastGpuMode, cache.filmGeneration, null, key)
            }
        }
    }

    private suspend fun runRenderLoop(expectedEpoch: Long, delayMs: Long) {
        var attemptedRecipesLoad = false
        try {
            ensurePreferenceLoaded()
            ensureActive()
            if (synchronized(lock) { !isJobValidLocked(expectedEpoch) }) return
            if (delayMs > 0L) delay(delayMs)
            while (true) {
                ensureActive()
                val needRecipes = synchronized(lock) {
                    !attemptedRecipesLoad &&
                        isJobValidLocked(expectedEpoch) &&
                        isMasterRecipeActiveLocked() &&
                        cache.masterRecipeKey != null &&
                        cachedRecipes == null
                }
                if (needRecipes) {
                    attemptedRecipesLoad = true
                    loadRecipesIfNeeded()
                    ensureActive()
                }
                val task = synchronized(lock) { pickNextTaskLocked(expectedEpoch) } ?: break
                var wasCancelled = false
                val bitmap = withContext(workerDispatcher) {
                    ensureActive()
                    if (synchronized(lock) { !isTaskStillValidLocked(expectedEpoch, task) }) {
                        wasCancelled = true
                        return@withContext null
                    }
                    try {
                        renderThumbnail(
                            task.photo,
                            task.previewEdits,
                            task.gpuMode,
                            LookPreviewPlanner.THUMBNAIL_LONG_EDGE,
                        ) {
                            coroutineContext.isActive &&
                                synchronized(lock) { isTaskStillValidLocked(expectedEpoch, task) }
                        }
                    } catch (cancelled: CancellationException) {
                        wasCancelled = true
                        throw cancelled
                    } catch (_: Throwable) {
                        null
                    }
                }
                ensureActive()
                var shouldStop = false
                synchronized(lock) {
                    if (inFlightItem == task.item && jobEpoch.get() == expectedEpoch) {
                        inFlightItem = null
                    }
                    if (!isTaskStillValidLocked(expectedEpoch, task)) {
                        // 被取消或已过期：不算失败，保留旧图待下次重算
                        if (jobEpoch.get() != expectedEpoch) shouldStop = true
                    } else if (bitmap != null) {
                        val accepted = when (task.item.domain) {
                            LookPreviewDomain.MASTER_RECIPE -> cache.acceptMasterRecipe(
                                image = bitmap,
                                recipeId = task.item.itemId,
                                generation = task.generation,
                                key = requireNotNull(task.masterKey),
                                protectedVisible = protectedVisibleLocked(),
                            )
                            LookPreviewDomain.FILM -> cache.acceptFilm(
                                image = bitmap,
                                filmId = task.item.itemId,
                                generation = task.generation,
                                key = requireNotNull(task.filmKey),
                                protectedVisible = protectedVisibleLocked(),
                            )
                        }
                        if (accepted) syncPublishedLocked()
                    } else if (!wasCancelled) {
                        val removedStale = when (task.item.domain) {
                            LookPreviewDomain.MASTER_RECIPE -> cache.markMasterRecipeFailed(
                                recipeId = task.item.itemId,
                                generation = task.generation,
                                key = requireNotNull(task.masterKey),
                            )
                            LookPreviewDomain.FILM -> cache.markFilmFailed(
                                filmId = task.item.itemId,
                                generation = task.generation,
                                key = requireNotNull(task.filmKey),
                            )
                        }
                        if (removedStale) syncPublishedLocked()
                    }
                }
                if (shouldStop) break
            }
        } finally {
            synchronized(lock) {
                if (jobEpoch.get() == expectedEpoch) {
                    inFlightItem = null
                    renderJob = null
                }
            }
        }
    }
}
