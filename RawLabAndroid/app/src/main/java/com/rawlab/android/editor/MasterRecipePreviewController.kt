package com.rawlab.android.editor

import android.graphics.Bitmap
import com.rawlab.android.engine.NativeProcessor
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.EditSettings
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
 * Coordinates debounced background rendering and lifecycle eviction of 192px live
 * Master Recipe thumbnails while reusing the editor's single native RAW session.
 */
internal class MasterRecipePreviewController(
    private val scope: CoroutineScope,
    private val workerDispatcher: CoroutineDispatcher = Dispatchers.Default,
    private val debounceMs: Long = MasterRecipePreviewPlanner.REFRESH_DEBOUNCE_MS,
    private val recipesProvider: () -> List<MasterRecipe>,
    private val renderRecipe: (
        photo: ImportedPhoto,
        settings: EditSettings,
        gpuMode: Int,
        edge: Int,
        shouldContinue: () -> Boolean,
    ) -> Bitmap?,
) {
    private val lock = Any()
    private val generation = AtomicLong(0L)
    private val _previews = MutableStateFlow<Map<String, Bitmap>>(emptyMap())
    val previews: StateFlow<Map<String, Bitmap>> = _previews.asStateFlow()

    private var pickerVisible: Boolean = false
    private var editorActive: Boolean = true
    private var lastPhoto: ImportedPhoto? = null
    private var lastEdits: EditSettings = EditSettings()
    private var lastGpuMode: Int = NativeProcessor.AUTO
    private var lastCanRender: Boolean = false

    private var cachedKey: MasterRecipePreviewKey? = null
    private var completedKey: MasterRecipePreviewKey? = null
    private var inFlightKey: MasterRecipePreviewKey? = null
    private var renderJob: Job? = null
    @Volatile private var cachedRecipes: List<MasterRecipe>? = null

    fun setPickerVisible(visible: Boolean) {
        val jobToStart = synchronized(lock) {
            if (pickerVisible == visible) return@synchronized null
            pickerVisible = visible
            if (!visible) {
                cancelInFlightLocked()
                null
            } else {
                scheduleIfNeededLocked(immediate = true)
            }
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
    ) {
        val jobToStart = synchronized(lock) {
            lastPhoto = photo
            lastEdits = edits
            lastGpuMode = gpuMode
            lastCanRender = canRender
            val nextKey = photo?.let {
                MasterRecipePreviewPlanner.makeKey(
                    MasterRecipePreviewPlanner.sourceKeyFor(it),
                    edits,
                    it.inputKind,
                )
            }
            if (nextKey == null) {
                clearCacheLocked()
                return@synchronized null
            }
            if (cachedKey != null && cachedKey != nextKey) {
                clearCacheLocked()
            }
            if (!canRender) {
                cancelInFlightLocked()
                return@synchronized null
            }
            scheduleIfNeededLocked()
        }
        jobToStart?.start()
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

    private fun clearCacheLocked() {
        generation.incrementAndGet()
        renderJob?.cancel()
        renderJob = null
        cachedKey = null
        completedKey = null
        inFlightKey = null
        if (_previews.value.isNotEmpty()) {
            _previews.value = emptyMap()
        }
    }

    private fun cancelInFlightLocked() {
        if (renderJob != null || inFlightKey != null) {
            generation.incrementAndGet()
            renderJob?.cancel()
            renderJob = null
            inFlightKey = null
        }
    }

    private fun isCurrentGeneration(expectedGeneration: Long, key: MasterRecipePreviewKey): Boolean =
        synchronized(lock) {
            generation.get() == expectedGeneration &&
                pickerVisible &&
                editorActive &&
                lastCanRender &&
                cachedKey == key
        }

    private suspend fun loadRecipes(): List<MasterRecipe> {
        cachedRecipes?.let { return it }
        val loaded = withContext(workerDispatcher) {
            runCatching { recipesProvider() }.getOrDefault(emptyList())
        }
        if (loaded.isNotEmpty()) {
            synchronized(lock) {
                if (cachedRecipes == null) cachedRecipes = loaded
            }
        }
        return loaded
    }

    private fun scheduleIfNeededLocked(immediate: Boolean = false): Job? {
        if (!pickerVisible || !editorActive || !lastCanRender) return null
        val photo = lastPhoto ?: return null
        val edits = lastEdits
        val gpuMode = lastGpuMode
        val key = MasterRecipePreviewPlanner.makeKey(
            MasterRecipePreviewPlanner.sourceKeyFor(photo),
            edits,
            photo.inputKind,
        ) ?: return null
        if (completedKey == key) return null
        if (inFlightKey == key && renderJob?.isActive == true) return null
        if (cachedKey != null && cachedKey != key) {
            _previews.value = emptyMap()
        }
        cachedKey = key
        completedKey = null
        inFlightKey = key
        renderJob?.cancel()
        val expectedGeneration = generation.incrementAndGet()
        val delayMs = if (immediate) 0L else debounceMs
        val job = scope.launch(start = CoroutineStart.LAZY) {
            try {
                if (delayMs > 0L) delay(delayMs)
                ensureActive()
                if (!isCurrentGeneration(expectedGeneration, key)) return@launch
                val recipes = loadRecipes()
                ensureActive()
                if (!isCurrentGeneration(expectedGeneration, key)) return@launch
                for (recipe in recipes) {
                    ensureActive()
                    if (!isCurrentGeneration(expectedGeneration, key)) return@launch
                    val alreadyCached = synchronized(lock) {
                        cachedKey == key && _previews.value.containsKey(recipe.id)
                    }
                    if (alreadyCached) continue
                    val previewEdits = MasterRecipePreviewPlanner.previewSettings(edits, recipe)
                    val bitmap = withContext(workerDispatcher) {
                        ensureActive()
                        if (generation.get() != expectedGeneration) return@withContext null
                        try {
                            renderRecipe(
                                photo,
                                previewEdits,
                                gpuMode,
                                MasterRecipePreviewPlanner.THUMBNAIL_LONG_EDGE,
                            ) {
                                coroutineContext.isActive && generation.get() == expectedGeneration
                            }
                        } catch (cancelled: CancellationException) {
                            throw cancelled
                        } catch (_: Throwable) {
                            null
                        }
                    }
                    ensureActive()
                    synchronized(lock) {
                        if (generation.get() != expectedGeneration ||
                            !pickerVisible ||
                            !editorActive ||
                            !lastCanRender ||
                            cachedKey != key
                        ) {
                            return@launch
                        }
                        if (bitmap != null) {
                            val updated = LinkedHashMap<String, Bitmap>(_previews.value.size + 1)
                            updated.putAll(_previews.value)
                            updated[recipe.id] = bitmap
                            _previews.value = updated
                        }
                    }
                }
                synchronized(lock) {
                    if (generation.get() == expectedGeneration &&
                        pickerVisible &&
                        editorActive &&
                        lastCanRender &&
                        cachedKey == key
                    ) {
                        completedKey = key
                        inFlightKey = null
                    }
                }
            } finally {
                synchronized(lock) {
                    if (generation.get() == expectedGeneration && inFlightKey == key) {
                        inFlightKey = null
                    }
                }
            }
        }
        renderJob = job
        return job
    }
}
