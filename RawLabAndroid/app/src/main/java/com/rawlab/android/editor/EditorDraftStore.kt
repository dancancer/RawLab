package com.rawlab.android.editor

import com.rawlab.android.io.replaceFileAtomically
import com.rawlab.android.geometry.GeometryRatio
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoIdentity
import com.rawlab.android.settings.StructuredSettingsCodec
import com.rawlab.android.settings.mapRasterData
import java.io.File
import java.io.FileOutputStream
import java.util.Properties

internal class EditorDraftStore(private val directory: File) {
    private val file get() = File(directory, "active.properties")

    fun save(identity: PhotoIdentity, fingerprint: String, draft: AdjustmentDraft) {
        require(fingerprint.isNotEmpty())
        // 每个撤销步骤都带整份设置；栅格数据按内容只存一份，否则几十步就会超过 read() 的 4 MiB 上限。
        val rasterKeys = LinkedHashMap<String, String>()
        fun encode(value: EditSettings) = StructuredSettingsCodec.encode(
            value.mapRasterData { data -> rasterKeys.getOrPut(data) { rasterKeys.size.toString().padStart(4, '0') } },
            "photo_edit",
        )
        val values = Properties().apply {
            setProperty("version", "1"); setProperty("identity", identity.value); setProperty("fingerprint", fingerprint)
            setProperty("group", draft.group.name)
            setProperty("original", encode(draft.original)); setProperty("value", encode(draft.value))
            setProperty("ratio", draft.geometryRatio.name); setProperty("portrait", draft.geometryPortrait.toString())
            setProperty("originalAspect", draft.geometryOriginalAspect.toString())
            setProperty("canvasAspect", draft.geometryCanvasAspect.toString())
            draft.geometryLockedRatio?.let { setProperty("lockedRatio", it.toString()) }
            setProperty("grid", draft.geometryGrid.toString()); setProperty("pair", draft.includesPair.toString())
            setProperty("interacting", draft.interacting.toString())
            draft.activeMaskLayerId?.let { setProperty("maskLayerId", it) }
            draft.activeMaskComponentId?.let { setProperty("maskComponentId", it) }
            setProperty("maskToolMode", draft.maskToolMode)
            setProperty("maskOverlayVisible", draft.maskOverlayVisible.toString())
            setProperty("brushRadius", draft.brushRadius.toString())
            setProperty("brushFeather", draft.brushFeather.toString())
            setProperty("brushFlow", draft.brushFlow.toString())
            setProperty("brushDensity", draft.brushDensity.toString())
            setProperty("brushAutoMask", draft.brushAutoMask.toString())
            setProperty("brushErase", draft.brushErase.toString())
            draft.activeSpotHealId?.let { setProperty("spotHealId", it) }
            setProperty("spotHealMode", draft.spotHealMode)
            setProperty("spotHealShape", draft.spotHealShape)
            setProperty("spotHealSourceMode", draft.spotHealSourceMode)
            setProperty("spotHealRadius", draft.spotHealRadius.toString())
            setProperty("spotHealFeather", draft.spotHealFeather.toString())
            setProperty("spotHealOpacity", draft.spotHealOpacity.toString())
            listOf("undo" to draft.undoSteps, "redo" to draft.redoSteps).forEach { (prefix, steps) ->
                setProperty("$prefix.count", steps.size.toString())
                steps.forEachIndexed { index, step ->
                    val key = "$prefix.$index"
                    setProperty("$key.value", encode(step.value)); setProperty("$key.ratio", step.ratio.name)
                    setProperty("$key.portrait", step.portrait.toString()); setProperty("$key.grid", step.grid.toString())
                    setProperty("$key.pair", step.includesPair.toString())
                    step.lockedRatio?.let { setProperty("$key.lockedRatio", it.toString()) }
                    step.activeMaskLayerId?.let { setProperty("$key.maskLayerId", it) }
                    step.activeMaskComponentId?.let { setProperty("$key.maskComponentId", it) }
                    setProperty("$key.maskToolMode", step.maskToolMode)
                    step.activeSpotHealId?.let { setProperty("$key.spotHealId", it) }
                }
            }
            rasterKeys.forEach { (data, key) -> setProperty("raster.$key", data) }
        }
        check(directory.isDirectory || directory.mkdirs())
        val pending = File(directory, "active.pending")
        try {
            FileOutputStream(pending).use { output -> values.store(output, null); output.fd.sync() }
            replaceFileAtomically(pending, file)
        } finally { pending.delete() }
    }

    fun load(identity: PhotoIdentity, fingerprint: String, committed: EditSettings): AdjustmentDraft? {
        val values = read() ?: return null
        require(values.getProperty("version") == "1")
        if (values.getProperty("identity") != identity.value || values.getProperty("fingerprint") != fingerprint) return null
        fun required(key: String) = requireNotNull(values.getProperty(key))
        fun flag(key: String) = required(key).toBooleanStrict()
        fun aspect(key: String) = required(key).toFloat().also { require(it.isFinite() && it > 0) }
        fun lock(key: String) = values.getProperty(key)?.toFloat()?.also { require(it.isFinite() && it > 0) }
        fun decode(value: String) = StructuredSettingsCodec.decode(value, "photo_edit")
            .mapRasterData { key -> required("raster.$key") }
        val original = decode(required("original"))
        if (original != committed) return null
        fun history(prefix: String): List<AdjustmentDraftStep> {
            val count = required("$prefix.count").toInt().also { require(it in 0..100) }
            return List(count) { index ->
                val key = "$prefix.$index"
                AdjustmentDraftStep(
                    value = decode(required("$key.value")),
                    ratio = GeometryRatio.valueOf(required("$key.ratio")),
                    portrait = flag("$key.portrait"),
                    lockedRatio = lock("$key.lockedRatio"),
                    grid = flag("$key.grid"),
                    includesPair = flag("$key.pair"),
                    activeMaskLayerId = values.getProperty("$key.maskLayerId"),
                    activeMaskComponentId = values.getProperty("$key.maskComponentId"),
                    maskToolMode = values.getProperty("$key.maskToolMode") ?: "linear_gradient",
                    activeSpotHealId = values.getProperty("$key.spotHealId"),
                )
            }
        }
        return AdjustmentDraft(
            group = AdjustmentGroup.valueOf(required("group")),
            original = original,
            value = decode(required("value")),
            geometryRatio = GeometryRatio.valueOf(required("ratio")),
            geometryPortrait = flag("portrait"),
            geometryOriginalAspect = aspect("originalAspect"),
            geometryCanvasAspect = aspect("canvasAspect"),
            geometryLockedRatio = lock("lockedRatio"),
            geometryGrid = flag("grid"),
            includesPair = flag("pair"),
            undoSteps = history("undo"),
            redoSteps = history("redo"),
            interacting = flag("interacting"),
            activeMaskLayerId = values.getProperty("maskLayerId"),
            activeMaskComponentId = values.getProperty("maskComponentId"),
            maskToolMode = values.getProperty("maskToolMode") ?: "linear_gradient",
            maskOverlayVisible = values.getProperty("maskOverlayVisible")?.toBooleanStrictOrNull() ?: true,
            brushRadius = values.getProperty("brushRadius")?.toFloatOrNull()?.coerceIn(0.0005f, 0.5f) ?: 0.05f,
            brushFeather = values.getProperty("brushFeather")?.toFloatOrNull()?.coerceIn(0f, 100f) ?: 50f,
            brushFlow = values.getProperty("brushFlow")?.toFloatOrNull()?.coerceIn(0f, 100f) ?: 100f,
            brushDensity = values.getProperty("brushDensity")?.toFloatOrNull()?.coerceIn(0f, 100f) ?: 100f,
            brushAutoMask = values.getProperty("brushAutoMask")?.toBooleanStrictOrNull() ?: false,
            brushErase = values.getProperty("brushErase")?.toBooleanStrictOrNull() ?: false,
            activeSpotHealId = values.getProperty("spotHealId"),
            spotHealMode = values.getProperty("spotHealMode") ?: "heal",
            spotHealShape = values.getProperty("spotHealShape") ?: "circle",
            spotHealSourceMode = values.getProperty("spotHealSourceMode") ?: "auto",
            spotHealRadius = values.getProperty("spotHealRadius")?.toFloatOrNull()?.coerceIn(0.0005f, 0.25f) ?: 0.03f,
            spotHealFeather = values.getProperty("spotHealFeather")?.toFloatOrNull()?.coerceIn(0f, 100f) ?: 50f,
            spotHealOpacity = values.getProperty("spotHealOpacity")?.toFloatOrNull()?.coerceIn(0f, 100f) ?: 100f,
        )
    }

    fun clear(identity: PhotoIdentity) {
        if (read()?.getProperty("identity") == identity.value && file.exists()) check(file.delete())
    }

    private fun read(): Properties? {
        if (!file.exists()) return null
        require(file.length() <= 4 * 1024 * 1024)
        return Properties().apply { file.inputStream().use(::load) }
    }
}
