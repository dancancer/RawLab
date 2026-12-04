package com.rawlab.android.presets

import com.rawlab.android.adjustments.AdjustmentPayload
import com.rawlab.android.io.replaceFileAtomically
import com.rawlab.android.settings.StoreNative
import com.rawlab.android.settings.StoreNativeException
import com.rawlab.android.settings.StoreNativeLayout
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.text.Normalizer
import java.util.UUID
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

enum class PresetFailure { EMPTY_NAME, DUPLICATE_NAME, CHANGED, CORRUPT_LIBRARY, UNSUPPORTED_VERSION, IDENTITY_COLLISION }

class AdjustmentPresetException(val reason: PresetFailure, val existing: AdjustmentPreset? = null) : IOException(reason.name)

data class UnreadablePreset(val id: String?, val name: String?, val raw: String)

data class AdjustmentPreset(
    val id: String,
    val name: String,
    val createdAt: Long,
    val updatedAt: Long,
    val payload: AdjustmentPayload,
) {
    fun validate() {
        requirePreset(canonicalID(id) && name == normalizedName(name) && name.isNotEmpty() &&
            createdAt >= 0 && updatedAt >= createdAt && payload.source.identifier == "preset:$id")
        payload.validate()
    }

    companion object {
        private fun isPresetWhitespace(ch: Char): Boolean {
            val c = ch.code
            return c in 0x0009..0x000D || c == 0x0020 || c == 0x0085 || c == 0x00A0 ||
                c == 0x1680 || c in 0x2000..0x200B || c == 0x2028 || c == 0x2029 ||
                c == 0x202F || c == 0x205F || c == 0x3000
        }

        fun normalizedName(name: String): String = Normalizer.normalize(
            name.trim(::isPresetWhitespace),
            Normalizer.Form.NFC,
        )
    }
}

class AdjustmentPresetStore(
    val directory: File,
    private val clock: () -> Long = System::currentTimeMillis,
    private val makeID: () -> String = { UUID.randomUUID().toString() },
    @Suppress("unused") private val replaceFile: (File, File) -> Unit = ::replaceFileAtomically,
) {
    private data class Registry(
        val presets: List<AdjustmentPreset> = emptyList(),
        val retiredIDs: List<String> = emptyList(),
        val unreadable: List<UnreadablePreset> = emptyList(),
    )

    private val processLock = locks.getOrPut(directory.canonicalPath) { ReentrantLock() }

    fun list(): List<AdjustmentPreset> = read().presets
    fun listUnreadable(): List<UnreadablePreset> = read().unreadable

    fun create(name: String, payload: AdjustmentPayload): AdjustmentPreset {
        val normalized = validatedName(name)
        payload.validate()
        return withWriteLock {
            val current = readLocked(createIfMissing = true)
            requireAvailableName(normalized, current)
            val id = (0 until 8).asSequence().map { makeID() }.firstOrNull { candidate ->
                canonicalID(candidate) && candidate !in current.retiredIDs &&
                    current.presets.none { it.id == candidate } && current.unreadable.none { it.id == candidate }
            } ?: throw AdjustmentPresetException(PresetFailure.IDENTITY_COLLISION)
            val now = clock().coerceAtLeast(0)
            val created = AdjustmentPreset(id, normalized, now, now, independentPayload(payload, id))
            val req = JSONObject()
                .put("id", created.id)
                .put("name", created.name)
                .put("created_at", created.createdAt)
                .put("updated_at", created.updatedAt)
                .put("payload", JSONObject(created.payload.encode()))
            withNativePresetsStore(resolveDataDir()) { handle ->
                StoreNative.nativePresetsUpsert(handle, req.toString())
            }
            created
        }
    }

    fun overwrite(expected: AdjustmentPreset, payload: AdjustmentPayload): AdjustmentPreset =
        update(expected, expected.name, payload)

    fun rename(expected: AdjustmentPreset, name: String): AdjustmentPreset =
        update(expected, validatedName(name), expected.payload)

    fun delete(expected: AdjustmentPreset) = withWriteLock {
        val current = readLocked(createIfMissing = false)
        matchingIndex(expected, current)
        val retire = current.unreadable.none { it.id == expected.id }
        withNativePresetsStore(resolveDataDir()) { handle ->
            val deleted = StoreNative.nativePresetsDelete(handle, expected.id, retire)
            if (!deleted) throw AdjustmentPresetException(PresetFailure.CHANGED)
        }
    }

    fun delete(expected: UnreadablePreset) = withWriteLock {
        val current = readLocked(createIfMissing = false)
        val index = current.unreadable.indexOfFirst { it.id == expected.id && it.raw == expected.raw }
        if (index < 0) throw AdjustmentPresetException(PresetFailure.CHANGED)
        val removed = current.unreadable[index]
        val remaining = current.unreadable.filterIndexed { position, _ -> position != index }
        val stillUsed = current.presets.any { it.id == removed.id } || remaining.any { it.id == removed.id }
        val retire = removed.id != null && canonicalID(removed.id) && !stillUsed && removed.id !in current.retiredIDs
        val targetId = removed.id
        if (targetId != null) {
            withNativePresetsStore(resolveDataDir()) { handle ->
                val deleted = StoreNative.nativePresetsDelete(handle, targetId, retire)
                if (!deleted) throw AdjustmentPresetException(PresetFailure.CHANGED)
            }
        }
    }

    private fun update(expected: AdjustmentPreset, name: String, payload: AdjustmentPayload): AdjustmentPreset {
        val frozen = independentPayload(payload, expected.id)
        return withWriteLock {
            val current = readLocked(createIfMissing = false)
            matchingIndex(expected, current)
            requireAvailableName(name, current, expected.id)
            if (name == expected.name && frozen == expected.payload) return@withWriteLock expected
            requirePreset(expected.updatedAt < Long.MAX_VALUE)
            val nextUpdated = maxOf(clock(), expected.updatedAt + 1)
            val updated = expected.copy(name = name, payload = frozen, updatedAt = nextUpdated)
            val req = JSONObject()
                .put("id", updated.id)
                .put("name", updated.name)
                .put("created_at", updated.createdAt)
                .put("updated_at", updated.updatedAt)
                .put("payload", JSONObject(updated.payload.encode()))
            withNativePresetsStore(resolveDataDir()) { handle ->
                StoreNative.nativePresetsDelete(handle, expected.id, retireId = false)
                StoreNative.nativePresetsUpsert(handle, req.toString())
            }
            updated
        }
    }

    private fun independentPayload(payload: AdjustmentPayload, id: String): AdjustmentPayload {
        payload.validate()
        return AdjustmentPayload(payload.source.copy(identifier = "preset:$id"), payload.values)
    }

    private fun matchingIndex(expected: AdjustmentPreset, registry: Registry): Int {
        val index = registry.presets.indexOfFirst { it.id == expected.id }
        if (index < 0 || registry.presets[index] != expected) throw AdjustmentPresetException(PresetFailure.CHANGED)
        return index
    }

    private fun validatedName(name: String): String = AdjustmentPreset.normalizedName(name).also {
        if (it.isEmpty()) throw AdjustmentPresetException(PresetFailure.EMPTY_NAME)
    }

    private fun requireAvailableName(name: String, registry: Registry, excluding: String? = null) {
        registry.presets.firstOrNull { it.id != excluding && it.name == name }?.let {
            throw AdjustmentPresetException(PresetFailure.DUPLICATE_NAME, it)
        }
        if (registry.unreadable.any { it.name == name }) throw AdjustmentPresetException(PresetFailure.DUPLICATE_NAME)
    }

    private fun resolveDataDir(): File =
        StoreNativeLayout.resolveDataDir(
            directory = directory,
            canonicalSubdir = "Presets",
            legacySubdir = "presets",
            legacyFileName = "presets.json",
            dbFileName = "presets.db",
        )

    private fun dataDirWithoutStaging(): File = when (directory.name) {
        "Presets", "presets" -> directory.parentFile ?: directory
        else -> directory
    }

    private fun hasBackedStorage(): Boolean {
        if (directory.exists() && !directory.isDirectory) return true
        val dataDir = dataDirWithoutStaging()
        return File(dataDir, "Presets/presets.db").exists() ||
            File(dataDir, "Presets/presets.json").exists() ||
            File(directory, "presets.json").exists() ||
            File(dataDir, "presets/presets.json").exists()
    }

    private fun read(): Registry = processLock.withLock { readLocked(createIfMissing = false) }

    private fun readLocked(createIfMissing: Boolean): Registry {
        if (directory.exists() && !directory.isDirectory) {
            throw AdjustmentPresetException(PresetFailure.CORRUPT_LIBRARY)
        }
        if (!createIfMissing && !hasBackedStorage()) {
            return Registry()
        }
        val listedJson = withNativePresetsStore(resolveDataDir()) { handle ->
            StoreNative.nativePresetsList(handle)
        }
        return parseListedRegistry(listedJson)
    }

    private fun parseListedRegistry(listedJson: String): Registry {
        val root = JSONObject(listedJson)
        val presetsArr = root.optJSONArray("presets")
        val unusableArr = root.optJSONArray("unusable_raw")
        val retiredArr = root.optJSONArray("retired_ids")

        val presets = mutableListOf<AdjustmentPreset>()
        if (presetsArr != null) {
            for (i in 0 until presetsArr.length()) {
                val obj = presetsArr.getJSONObject(i)
                val id = obj.getString("id")
                val name = obj.getString("name")
                val createdAt = obj.getLong("created_at")
                val updatedAt = obj.getLong("updated_at")
                val payload = AdjustmentPayload.decode(obj.getJSONObject("payload").toString())
                val entry = AdjustmentPreset(id, name, createdAt, updatedAt, payload)
                entry.validate()
                presets += entry
            }
        }

        val unreadable = mutableListOf<UnreadablePreset>()
        if (unusableArr != null) {
            for (i in 0 until unusableArr.length()) {
                val raw = unusableArr.getString(i)
                val parsed = runCatching { JSONObject(raw) }.getOrNull()
                val rawId = parsed?.opt("id")?.let { it as? String }?.takeIf { it.isNotEmpty() }
                val rawName = parsed?.opt("name")?.let { it as? String }?.takeIf { it.isNotEmpty() }?.let {
                    runCatching { AdjustmentPreset.normalizedName(it) }.getOrNull()
                }
                unreadable += UnreadablePreset(rawId, rawName, raw)
            }
        }

        val retiredIDs = mutableListOf<String>()
        if (retiredArr != null) {
            for (i in 0 until retiredArr.length()) {
                retiredIDs += retiredArr.getString(i)
            }
        }
        return Registry(presets, retiredIDs, unreadable)
    }

    private fun <T> withNativePresetsStore(dataDir: File, block: (Long) -> T): T {
        try {
            return StoreNativeLayout.withStore(dataDir, runMigration = true, onMigrated = null, block = block)
        } catch (err: StoreNativeException) {
            val msg = err.message.orEmpty()
            when {
                msg.contains("Unsupported", ignoreCase = true) ||
                    msg.contains("registry_version", ignoreCase = true) ->
                    throw AdjustmentPresetException(PresetFailure.UNSUPPORTED_VERSION)
                msg.contains("already exists", ignoreCase = true) ||
                    msg.contains("conflicts with an unreadable", ignoreCase = true) ->
                    throw AdjustmentPresetException(PresetFailure.DUPLICATE_NAME)
                msg.contains("retired or already in use", ignoreCase = true) ->
                    throw AdjustmentPresetException(PresetFailure.IDENTITY_COLLISION)
                else ->
                    throw AdjustmentPresetException(PresetFailure.CORRUPT_LIBRARY)
            }
        }
    }

    private fun <T> withWriteLock(action: () -> T): T = processLock.withLock {
        if (directory.exists() && !directory.isDirectory) throw AdjustmentPresetException(PresetFailure.CORRUPT_LIBRARY)
        if (!directory.exists() && !directory.mkdirs() && !directory.isDirectory) {
            throw IOException("Cannot create preset directory: ${directory.absolutePath}")
        }
        action()
    }

    companion object {
        private val locks = ConcurrentHashMap<String, ReentrantLock>()
    }
}

private fun canonicalID(id: String): Boolean = runCatching { UUID.fromString(id).toString() == id }.getOrDefault(false)
private fun requirePreset(value: Boolean) {
    if (!value) throw IllegalArgumentException("Invalid adjustment preset")
}
