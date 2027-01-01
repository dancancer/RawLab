package com.rawlab.android.editor

import android.content.SharedPreferences
import com.rawlab.android.format.PhotoInputKind
import com.rawlab.android.geometry.GeometrySettings
import com.rawlab.android.looks.MasterRecipe
import com.rawlab.android.looks.applyRecipe
import com.rawlab.android.photo.ImportedPhoto
import com.rawlab.android.settings.CameraInputProfileSettings
import com.rawlab.android.settings.CaptureSharpeningSettings
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.LensSettings
import com.rawlab.android.settings.LocalMaskStackSettings
import com.rawlab.android.settings.ProcessingIdentity
import com.rawlab.android.settings.X3fMode
import com.rawlab.android.settings.canonicalZero
import com.rawlab.android.settings.canonicalZeros
import com.rawlab.android.settings.clearMasterRecipeOverlay
import com.rawlab.android.settings.independentForReset
import kotlin.math.abs

/** 实时小图本地开关偏好：存于既有 look-browser SharedPreferences，未保存或损坏一律默认开启。 */
internal object LookLivePreviewPreference {
    const val PREF_KEY = "live_previews"

    fun read(preferences: SharedPreferences): Boolean = runCatching {
        if (!preferences.contains(PREF_KEY)) true
        else preferences.getBoolean(PREF_KEY, true)
    }.getOrDefault(true)

    fun write(preferences: SharedPreferences, enabled: Boolean) {
        runCatching { preferences.edit().putBoolean(PREF_KEY, enabled).apply() }
    }
}

/** 实时小图所属的面板域：大师配方与胶片外观共用一套调度、取消与有界缓存。 */
internal enum class LookPreviewDomain {
    MASTER_RECIPE,
    FILM,
}

/** 唯一标识大师配方或胶片外观的一张小图。 */
internal data class LookPreviewItemId(
    val domain: LookPreviewDomain,
    val itemId: String,
)

internal data class MasterRecipePreviewKey(
    val sourceKey: String,
    val exposure: Float,
    val highlights: Float,
    val shadows: Float,
    val customWb: Boolean,
    val temperature: Float,
    val tint: Float,
    val exposureMode: Int,
    val processing: ProcessingIdentity,
    val rawDetail: Boolean = true,
    val inputProfile: CameraInputProfileSettings? = null,
    val x3fMode: X3fMode,
    val rawDenoise: Int,
    val geometry: GeometrySettings,
    val lens: LensSettings,
    val captureSharpening: CaptureSharpeningSettings = CaptureSharpeningSettings(enabled = rawDetail),
)

/**
 * 胶片外观实时小图的基线键：保留裁切、白平衡、曝光、曲线、色彩、局部蒙版、污点修复与外观强度等全部用户修改，
 * 唯独排除当前选中的胶片项本身，从而在切换胶片时直接命中缓存。
 */
internal data class FilmLookPreviewKey(
    val sourceKey: String,
    val inputKind: PhotoInputKind,
    val analogAvailable: Boolean,
    val normalizedSettings: EditSettings,
)

internal object LookPreviewPlanner {
    const val THUMBNAIL_LONG_EDGE = 192
    const val REFRESH_DEBOUNCE_MS = 200L
    const val EXPOSURE_MODE_SENSOR = 2
    const val NEUTRAL_FILM_ID = "neutral"

    /** 胶片横滑条在可视项左右各预算的邻近项数量。 */
    const val DEFAULT_FILM_NEIGHBOR_PADDING = 4

    /** 手机端大师配方与胶片共用的小图缓存上限默认值（192px ARGB_8888 峰值约 3.5–4.6 MB）。 */
    const val DEFAULT_MAX_CACHED_ENTRIES = 32
    private const val LOW_HEAP_MAX_CACHED_ENTRIES = 20
    private const val MEDIUM_HEAP_MAX_CACHED_ENTRIES = 24
    private const val LOW_HEAP_THRESHOLD_BYTES = 192L * 1024L * 1024L
    private const val MEDIUM_HEAP_THRESHOLD_BYTES = 384L * 1024L * 1024L

    /** 按应用可用堆内存上限（与现有画布/相机缩略图策略一致）决定小图缓存上限。 */
    fun defaultMaxCachedEntries(maxHeapBytes: Long = Runtime.getRuntime().maxMemory()): Int = when {
        maxHeapBytes <= LOW_HEAP_THRESHOLD_BYTES -> LOW_HEAP_MAX_CACHED_ENTRIES
        maxHeapBytes <= MEDIUM_HEAP_THRESHOLD_BYTES -> MEDIUM_HEAP_MAX_CACHED_ENTRIES
        else -> DEFAULT_MAX_CACHED_ENTRIES
    }

    fun sourceKeyFor(photo: ImportedPhoto?): String? =
        photo?.let { "${it.identity.value}:${it.file.absolutePath}" }

    /** 判断当前编辑状态是否允许后台渲染实时小图：主画面、拖滑杆、放大加载瓦片与导出永远优先。 */
    fun canRender(current: EditorState, detailBusy: Boolean = false): Boolean =
        !current.rendering &&
            !current.autoAdjusting &&
            !current.previewResizePending &&
            !detailBusy &&
            current.operation == Operation.NONE &&
            !current.committingAdjustments &&
            current.draft?.interacting != true &&
            (current.draft == null ||
                current.draft.group == AdjustmentGroup.RECIPE ||
                current.draft.group == AdjustmentGroup.LOOK)

    private data class BaseFive(
        val exposure: Float,
        val highlights: Float,
        val shadows: Float,
        val customWb: Boolean,
        val temperature: Float,
        val tint: Float,
    )

    private fun resolveBaseFive(settings: EditSettings, inputKind: PhotoInputKind): BaseFive {
        if (settings.isLegacyMasterRecipe) {
            val keepCustomTemp = inputKind == PhotoInputKind.RAW && settings.customWb
            return BaseFive(
                exposure = 0f,
                highlights = 0f,
                shadows = 0f,
                customWb = keepCustomTemp,
                temperature = if (keepCustomTemp) settings.temperature.canonicalZero() else 6500f,
                tint = 0f,
            )
        }
        return if (inputKind == PhotoInputKind.RAW) {
            BaseFive(
                exposure = settings.exposure.canonicalZero(),
                highlights = settings.highlights.canonicalZero(),
                shadows = settings.shadows.canonicalZero(),
                customWb = settings.customWb,
                temperature = if (settings.customWb) settings.temperature.canonicalZero() else 6500f,
                tint = if (settings.customWb) settings.tint.canonicalZero() else 0f,
            )
        } else {
            val keepRel = !settings.customWb
            BaseFive(
                exposure = settings.exposure.canonicalZero(),
                highlights = settings.highlights.canonicalZero(),
                shadows = settings.shadows.canonicalZero(),
                customWb = false,
                temperature = if (keepRel) settings.temperature.canonicalZero() else 6500f,
                tint = if (keepRel) settings.tint.canonicalZero() else 0f,
            )
        }
    }

    fun makeMasterRecipeKey(
        sourceKey: String?,
        settings: EditSettings,
        inputKind: PhotoInputKind,
    ): MasterRecipePreviewKey? {
        if (sourceKey.isNullOrBlank() || settings.isHDREditing) return null
        val base = resolveBaseFive(settings, inputKind)
        return if (inputKind == PhotoInputKind.RAW) {
            val activeCs = if (settings.processing.supportsRawFrontEndV4) {
                settings.effectiveCaptureSharpening.canonicalZeros()
            } else {
                CaptureSharpeningSettings()
            }
            MasterRecipePreviewKey(
                sourceKey = sourceKey,
                exposure = base.exposure,
                highlights = base.highlights,
                shadows = base.shadows,
                customWb = base.customWb,
                temperature = base.temperature,
                tint = base.tint,
                exposureMode = settings.exposureMode,
                processing = settings.processing,
                rawDetail = activeCs.enabled,
                inputProfile = if (settings.processing.supportsRawFrontEndV4) settings.inputProfile else null,
                x3fMode = settings.x3fMode,
                rawDenoise = 0,
                geometry = settings.geometry,
                lens = settings.lens,
                captureSharpening = activeCs,
            )
        } else {
            MasterRecipePreviewKey(
                sourceKey = sourceKey,
                exposure = base.exposure,
                highlights = base.highlights,
                shadows = base.shadows,
                customWb = false,
                temperature = base.temperature,
                tint = base.tint,
                exposureMode = EXPOSURE_MODE_SENSOR,
                processing = settings.processing,
                rawDetail = true,
                x3fMode = X3fMode.LEGACY,
                rawDenoise = 0,
                geometry = settings.geometry,
                lens = LensSettings(),
            )
        }
    }

    fun masterRecipePreviewSettings(
        base: EditSettings,
        recipe: MasterRecipe,
        inputKind: PhotoInputKind = PhotoInputKind.RAW,
    ): EditSettings {
        val b = resolveBaseFive(base, inputKind)
        val cleaned = EditSettings(
            exposure = b.exposure,
            highlights = b.highlights,
            shadows = b.shadows,
            customWb = b.customWb,
            temperature = b.temperature,
            tint = b.tint,
            exposureMode = if (inputKind == PhotoInputKind.RAW) base.exposureMode else EXPOSURE_MODE_SENSOR,
            lens = if (inputKind == PhotoInputKind.RAW) base.lens else LensSettings(),
            geometry = base.geometry,
            processing = base.processing,
            rawDetail = base.effectiveCaptureSharpening.enabled,
            inputProfile = if (inputKind == PhotoInputKind.RAW) base.inputProfile else null,
            x3fMode = if (inputKind == PhotoInputKind.RAW) base.x3fMode else X3fMode.LEGACY,
            captureSharpening = base.effectiveCaptureSharpening,
        )
        return cleaned.applyRecipe(recipe, isRaw = inputKind == PhotoInputKind.RAW)
    }

    /**
     * 按点选胶片后的真实渲染语义归一化基线参数：
     * 保留全部有效用户修改（含外观强度、局部蒙版、污点修复、裁切、白平衡、HDR 转 SDR 的当前参数等），
     * 仅剥离当前外观选择、大师配方叠加、HDR 壳字段与不生效的停用蒙版层。
     */
    fun filmPreviewBaseline(
        base: EditSettings,
        inputKind: PhotoInputKind = PhotoInputKind.RAW,
        asShotTemperature: Float? = null,
        asShotTint: Float? = null,
        analogAvailable: Boolean = true,
    ): EditSettings {
        val withoutRecipe = when {
            base.recipeID == null -> base.copy(film = NEUTRAL_FILM_ID)
            base.hasActiveRecipeOverlay -> base.clearMasterRecipeOverlay(NEUTRAL_FILM_ID).copy(strength = base.strength)
            else -> base.independentForReset(inputKind, asShotTemperature, asShotTint)
                ?.copy(film = NEUTRAL_FILM_ID, strength = base.strength)
                ?: base.copy(
                    film = NEUTRAL_FILM_ID,
                    recipeID = null,
                    recipeOverlay = null,
                    masterRecipeSettingsVersion = 3,
                )
        }
        val activeMasks = LocalMaskStackSettings(
            withoutRecipe.localMasks.layers.filter { it.enabled && it.amount > 0f && !it.adjustments.isDefault },
        )
        val stripped = withoutRecipe.copy(
            hdr = null,
            sdrSnapshot = null,
            proRAWDecodeVersion = null,
            localMasks = activeMasks,
            opticalDiffusionJson = if (analogAvailable) withoutRecipe.opticalDiffusionJson else null,
            filmEmulsionJson = if (analogAvailable) withoutRecipe.filmEmulsionJson else null,
        )
        val effective = stripped.effectiveFor(inputKind)
        val normalized = if (inputKind == PhotoInputKind.RAW) {
            val activeCs = if (effective.processing.supportsRawFrontEndV4) {
                effective.effectiveCaptureSharpening.canonicalZeros()
            } else {
                CaptureSharpeningSettings()
            }
            effective.copy(
                temperature = if (effective.customWb) effective.temperature else 6500f,
                tint = if (effective.customWb) effective.tint else 0f,
                rawDetail = activeCs.enabled,
                captureSharpening = activeCs,
                inputProfile = if (effective.processing.supportsRawFrontEndV4) effective.inputProfile else null,
            )
        } else {
            effective.copy(
                rawDetail = true,
                captureSharpening = CaptureSharpeningSettings(),
                x3fMode = X3fMode.LEGACY,
            )
        }
        return normalized.canonicalZeros()
    }

    fun makeFilmKey(
        sourceKey: String?,
        settings: EditSettings,
        inputKind: PhotoInputKind,
        asShotTemperature: Float? = null,
        asShotTint: Float? = null,
        analogAvailable: Boolean = true,
    ): FilmLookPreviewKey? {
        if (sourceKey.isNullOrBlank() || settings.isHDREditing) return null
        return FilmLookPreviewKey(
            sourceKey = sourceKey,
            inputKind = inputKind,
            analogAvailable = analogAvailable,
            normalizedSettings = filmPreviewBaseline(
                base = settings,
                inputKind = inputKind,
                asShotTemperature = asShotTemperature,
                asShotTint = asShotTint,
                analogAvailable = analogAvailable,
            ),
        )
    }

    fun filmPreviewSettings(key: FilmLookPreviewKey, filmId: String): EditSettings =
        key.normalizedSettings.copy(film = filmId)

    fun filmPreviewSettings(
        base: EditSettings,
        filmId: String,
        inputKind: PhotoInputKind = PhotoInputKind.RAW,
        asShotTemperature: Float? = null,
        asShotTint: Float? = null,
        analogAvailable: Boolean = true,
    ): EditSettings = filmPreviewBaseline(
        base = base,
        inputKind = inputKind,
        asShotTemperature = asShotTemperature,
        asShotTint = asShotTint,
        analogAvailable = analogAvailable,
    ).copy(film = filmId)

    /** 仅规划当前看得见的胶片及其前后少量邻近项，可视窗口之外的不进入队列。 */
    fun prioritizedFilmWindow(
        ordered: List<String>,
        visible: Set<String>,
        neighborPadding: Int = DEFAULT_FILM_NEIGHBOR_PADDING,
    ): Pair<List<String>, List<String>> {
        if (ordered.isEmpty() || visible.isEmpty()) return emptyList<String>() to emptyList()
        val visibleIndices = ArrayList<Int>(visible.size)
        val visibleIds = ArrayList<String>(visible.size)
        val seen = HashSet<String>(visible.size * 2)
        for (index in ordered.indices) {
            val id = ordered[index]
            if (id in visible && seen.add(id)) {
                visibleIndices += index
                visibleIds += id
            }
        }
        if (visibleIndices.isEmpty()) return emptyList<String>() to emptyList()
        val pad = neighborPadding.coerceAtLeast(0)
        val lower = (visibleIndices.first() - pad).coerceAtLeast(0)
        val upper = (visibleIndices.last() + pad).coerceAtMost(ordered.lastIndex)
        data class Candidate(val distance: Int, val afterVisible: Boolean, val index: Int, val id: String)
        val candidates = ArrayList<Candidate>()
        for (index in lower..upper) {
            val id = ordered[index]
            if (!seen.add(id)) continue
            var minDistance = Int.MAX_VALUE
            var isAfterNearest = true
            for (vIdx in visibleIndices) {
                val dist = abs(index - vIdx)
                if (dist < minDistance) {
                    minDistance = dist
                    isAfterNearest = index > vIdx
                }
            }
            candidates += Candidate(minDistance, isAfterNearest, index, id)
        }
        // 离可视区越近越先算；同距离优先算后方即将滑入的项。
        candidates.sortWith(
            compareBy<Candidate> { it.distance }
                .thenBy { if (it.afterVisible) 0 else 1 }
                .thenBy { it.index },
        )
        return visibleIds to candidates.map { it.id }
    }

    /** 大师配方按当前可见项优先排列；未报告可见项时按目录顺序渲染全部可选配方。 */
    fun prioritizedMasterRecipes(
        recipes: List<MasterRecipe>,
        visible: Set<String> = emptySet(),
    ): Pair<List<MasterRecipe>, List<MasterRecipe>> {
        if (visible.isEmpty()) return emptyList<MasterRecipe>() to recipes
        val vis = ArrayList<MasterRecipe>()
        val rem = ArrayList<MasterRecipe>()
        for (recipe in recipes) {
            if (recipe.id in visible) vis += recipe else rem += recipe
        }
        return vis to rem
    }
}

/**
 * 大师配方与胶片外观共用的有界 LRU 小图缓存。
 * 同一张照片改参数时旧图标记为待更新并继续显示，算好一张换一张；换照片、内存吃紧、删改外观时立即清掉。
 */
internal class LookPreviewCache<Image>(
    maxEntries: Int = LookPreviewPlanner.DEFAULT_MAX_CACHED_ENTRIES,
) {
    private data class Entry<Image>(
        var image: Image,
        var lastUsed: Long,
        var stale: Boolean = false,
    )

    val maxEntries: Int = maxEntries.coerceAtLeast(1)

    var masterRecipeKey: MasterRecipePreviewKey? = null
        private set
    var filmKey: FilmLookPreviewKey? = null
        private set
    var masterRecipeGeneration: Long = 0L
        private set
    var filmGeneration: Long = 0L
        private set

    private val entries = LinkedHashMap<LookPreviewItemId, Entry<Image>>()
    private val failedMasterRecipeIds = HashSet<String>()
    private val failedFilmIds = HashSet<String>()
    private var clock: Long = 0L

    val totalCount: Int get() = entries.size

    fun masterRecipeImages(): Map<String, Image> {
        val out = LinkedHashMap<String, Image>()
        for ((item, entry) in entries) {
            if (item.domain == LookPreviewDomain.MASTER_RECIPE) out[item.itemId] = entry.image
        }
        return out
    }

    fun filmImages(): Map<String, Image> {
        val out = LinkedHashMap<String, Image>()
        for ((item, entry) in entries) {
            if (item.domain == LookPreviewDomain.FILM) out[item.itemId] = entry.image
        }
        return out
    }

    fun image(item: LookPreviewItemId): Image? = entries[item]?.image

    fun hasFailed(item: LookPreviewItemId): Boolean = when (item.domain) {
        LookPreviewDomain.MASTER_RECIPE -> item.itemId in failedMasterRecipeIds
        LookPreviewDomain.FILM -> item.itemId in failedFilmIds
    }

    fun clear() {
        masterRecipeGeneration += 1L
        filmGeneration += 1L
        masterRecipeKey = null
        filmKey = null
        entries.clear()
        failedMasterRecipeIds.clear()
        failedFilmIds.clear()
    }

    fun clearDomain(domain: LookPreviewDomain) {
        when (domain) {
            LookPreviewDomain.MASTER_RECIPE -> {
                masterRecipeGeneration += 1L
                masterRecipeKey = null
                failedMasterRecipeIds.clear()
            }
            LookPreviewDomain.FILM -> {
                filmGeneration += 1L
                filmKey = null
                failedFilmIds.clear()
            }
        }
        entries.entries.removeAll { it.key.domain == domain }
    }

    fun cancelInFlight(domain: LookPreviewDomain? = null) {
        when (domain) {
            LookPreviewDomain.MASTER_RECIPE -> masterRecipeGeneration += 1L
            LookPreviewDomain.FILM -> filmGeneration += 1L
            null -> {
                masterRecipeGeneration += 1L
                filmGeneration += 1L
            }
        }
    }

    /** 同步大师配方基线键；同照片仅改参数时保留旧图并标为待更新，换照片或置空时立即清空。 */
    fun syncMasterRecipeKey(nextKey: MasterRecipePreviewKey?): Boolean {
        if (nextKey == null) {
            val hadState = masterRecipeKey != null || entries.keys.any { it.domain == LookPreviewDomain.MASTER_RECIPE }
            clearDomain(LookPreviewDomain.MASTER_RECIPE)
            return hadState
        }
        if (masterRecipeKey == nextKey) return false
        val sameSource = masterRecipeKey?.sourceKey == nextKey.sourceKey
        masterRecipeKey = nextKey
        masterRecipeGeneration += 1L
        failedMasterRecipeIds.clear()
        if (sameSource) {
            for ((key, entry) in entries) {
                if (key.domain == LookPreviewDomain.MASTER_RECIPE) entry.stale = true
            }
        } else {
            entries.entries.removeAll { it.key.domain == LookPreviewDomain.MASTER_RECIPE }
        }
        return true
    }

    /** 同步胶片基线键；同照片仅改参数时保留旧图并标为待更新，换照片或置空时立即清空。 */
    fun syncFilmKey(nextKey: FilmLookPreviewKey?): Boolean {
        if (nextKey == null) {
            val hadState = filmKey != null || entries.keys.any { it.domain == LookPreviewDomain.FILM }
            clearDomain(LookPreviewDomain.FILM)
            return hadState
        }
        if (filmKey == nextKey) return false
        val sameSource = filmKey?.sourceKey == nextKey.sourceKey
        filmKey = nextKey
        filmGeneration += 1L
        failedFilmIds.clear()
        if (sameSource) {
            for ((key, entry) in entries) {
                if (key.domain == LookPreviewDomain.FILM) entry.stale = true
            }
        } else {
            entries.entries.removeAll { it.key.domain == LookPreviewDomain.FILM }
        }
        return true
    }

    /** 外观被删除、改名或失效时，立即清除对应胶片小图。 */
    fun invalidateFilmItems(ids: Set<String>): Boolean {
        if (ids.isEmpty()) return false
        var changed = false
        for (id in ids) {
            if (entries.remove(LookPreviewItemId(LookPreviewDomain.FILM, id)) != null) changed = true
            if (failedFilmIds.remove(id)) changed = true
        }
        filmGeneration += 1L
        return changed
    }

    fun touchVisible(items: Set<LookPreviewItemId>) {
        for (item in items) {
            val entry = entries[item] ?: continue
            clock += 1L
            entry.lastUsed = clock
        }
    }

    fun acceptMasterRecipe(
        image: Image,
        recipeId: String,
        generation: Long,
        key: MasterRecipePreviewKey,
        protectedVisible: Set<LookPreviewItemId> = emptySet(),
    ): Boolean {
        if (masterRecipeGeneration != generation || masterRecipeKey != key) return false
        failedMasterRecipeIds.remove(recipeId)
        insert(image, LookPreviewItemId(LookPreviewDomain.MASTER_RECIPE, recipeId), protectedVisible)
        return true
    }

    fun acceptFilm(
        image: Image,
        filmId: String,
        generation: Long,
        key: FilmLookPreviewKey,
        protectedVisible: Set<LookPreviewItemId> = emptySet(),
    ): Boolean {
        if (filmGeneration != generation || filmKey != key) return false
        failedFilmIds.remove(filmId)
        insert(image, LookPreviewItemId(LookPreviewDomain.FILM, filmId), protectedVisible)
        return true
    }

    fun markMasterRecipeFailed(
        recipeId: String,
        generation: Long,
        key: MasterRecipePreviewKey,
    ): Boolean {
        if (masterRecipeGeneration != generation || masterRecipeKey != key) return false
        failedMasterRecipeIds.add(recipeId)
        return entries.remove(LookPreviewItemId(LookPreviewDomain.MASTER_RECIPE, recipeId)) != null
    }

    fun markFilmFailed(
        filmId: String,
        generation: Long,
        key: FilmLookPreviewKey,
    ): Boolean {
        if (filmGeneration != generation || filmKey != key) return false
        failedFilmIds.add(filmId)
        return entries.remove(LookPreviewItemId(LookPreviewDomain.FILM, filmId)) != null
    }

    /** 选出下一个最该渲染的小图：始终先算任一可见面板的当前可见项，再算邻近项与其余项。 */
    fun nextPendingItem(
        masterPanelVisible: Boolean,
        masterRecipes: List<MasterRecipe>,
        visibleMasterRecipeIds: Set<String> = emptySet(),
        filmPanelVisible: Boolean,
        orderedFilmIds: List<String> = emptyList(),
        visibleFilmIds: Set<String> = emptySet(),
        filmNeighborPadding: Int = LookPreviewPlanner.DEFAULT_FILM_NEIGHBOR_PADDING,
        isFilmEligible: (String) -> Boolean = { true },
    ): LookPreviewItemId? {
        val (visibleRecipes, remainingRecipes) = if (masterPanelVisible && masterRecipeKey != null) {
            LookPreviewPlanner.prioritizedMasterRecipes(masterRecipes, visibleMasterRecipeIds)
        } else {
            emptyList<MasterRecipe>() to emptyList()
        }
        val (visibleFilms, nearbyFilms) = if (filmPanelVisible && filmKey != null) {
            LookPreviewPlanner.prioritizedFilmWindow(orderedFilmIds, visibleFilmIds, filmNeighborPadding)
        } else {
            emptyList<String>() to emptyList()
        }

        for (id in visibleFilms) {
            if (!isFilmEligible(id)) continue
            val item = LookPreviewItemId(LookPreviewDomain.FILM, id)
            if (needsRender(item)) return item
        }
        for (recipe in visibleRecipes) {
            val item = LookPreviewItemId(LookPreviewDomain.MASTER_RECIPE, recipe.id)
            if (needsRender(item)) return item
        }
        for (id in nearbyFilms) {
            if (!isFilmEligible(id)) continue
            val item = LookPreviewItemId(LookPreviewDomain.FILM, id)
            if (needsRender(item)) return item
        }
        for (recipe in remainingRecipes) {
            val item = LookPreviewItemId(LookPreviewDomain.MASTER_RECIPE, recipe.id)
            if (needsRender(item)) return item
        }
        return null
    }

    fun pendingIds(
        domain: LookPreviewDomain,
        masterPanelVisible: Boolean,
        masterRecipes: List<MasterRecipe>,
        visibleMasterRecipeIds: Set<String> = emptySet(),
        filmPanelVisible: Boolean,
        orderedFilmIds: List<String> = emptyList(),
        visibleFilmIds: Set<String> = emptySet(),
        filmNeighborPadding: Int = LookPreviewPlanner.DEFAULT_FILM_NEIGHBOR_PADDING,
        isFilmEligible: (String) -> Boolean = { true },
    ): List<String> = when (domain) {
        LookPreviewDomain.MASTER_RECIPE -> {
            if (!masterPanelVisible || masterRecipeKey == null) emptyList()
            else {
                val (vis, rem) = LookPreviewPlanner.prioritizedMasterRecipes(masterRecipes, visibleMasterRecipeIds)
                (vis + rem).map { it.id }.filter {
                    needsRender(LookPreviewItemId(LookPreviewDomain.MASTER_RECIPE, it))
                }
            }
        }
        LookPreviewDomain.FILM -> {
            if (!filmPanelVisible || filmKey == null) emptyList()
            else {
                val (vis, nearby) = LookPreviewPlanner.prioritizedFilmWindow(
                    orderedFilmIds,
                    visibleFilmIds,
                    filmNeighborPadding,
                )
                (vis + nearby).filter {
                    isFilmEligible(it) && needsRender(LookPreviewItemId(LookPreviewDomain.FILM, it))
                }
            }
        }
    }

    private fun needsRender(item: LookPreviewItemId): Boolean {
        if (hasFailed(item)) return false
        val entry = entries[item] ?: return true
        return entry.stale
    }

    private fun insert(
        image: Image,
        item: LookPreviewItemId,
        protectedVisible: Set<LookPreviewItemId>,
    ) {
        clock += 1L
        entries[item] = Entry(image = image, lastUsed = clock, stale = false)
        while (entries.size > maxEntries) {
            val victim = entries.entries
                .filter { it.key != item && it.key !in protectedVisible }
                .minByOrNull { it.value.lastUsed }?.key
                ?: entries.entries
                    .filter { it.key != item }
                    .minByOrNull { it.value.lastUsed }?.key
                ?: break
            entries.remove(victim)
        }
    }
}
