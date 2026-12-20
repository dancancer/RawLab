package com.rawlab.android.photo

import java.io.File
import org.json.JSONObject

internal object RetentionPolicy {
    const val BATCH_ARTIFACT_MAX_AGE_MILLIS = 30L * 24 * 60 * 60 * 1000

    const val BATCH_ARTIFACT_MAX_COUNT = 100

    const val TETHER_RECORD_MAX_AGE_MILLIS = 90L * 24 * 60 * 60 * 1000

    private val UUID_HEX = "[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}"
    private val SNAPSHOT_PATTERN = Regex("^$UUID_HEX\\.properties$")
    private val RUN_PATTERN = Regex("^$UUID_HEX\\.json$")
    private const val RUN_MAX_BYTES = 8L * 1024 * 1024
    private const val DAY_MILLIS = 24L * 60 * 60 * 1000

    fun reclaimBatchArtifacts(journalRoot: File, nowMillis: Long = System.currentTimeMillis(),
        maxAgeMillis: Long = BATCH_ARTIFACT_MAX_AGE_MILLIS, maxCount: Int = BATCH_ARTIFACT_MAX_COUNT): List<String> =
        synchronized(com.rawlab.android.batch.journal.BatchJournal.rootLock) {
        val ordered = journalRoot.listFiles()?.filter { it.isFile && SNAPSHOT_PATTERN.matches(it.name) }
            .orEmpty().sortedWith(compareByDescending<File> { it.lastModified() }.thenByDescending { it.name })
        val reclaimed = mutableListOf<String>()
        ordered.forEachIndexed { index, snapshot ->
            if (nowMillis - snapshot.lastModified() <= maxAgeMillis && index < maxCount) return@forEachIndexed
            val id = snapshot.nameWithoutExtension
            snapshot.delete()
            File(journalRoot, "$id.rows").delete()
            File(journalRoot, id).deleteRecursively()
            reclaimed += id
        }
        return reclaimed
    }

    @Synchronized
    fun reclaimTetherRecords(runsDirectory: File, nowMillis: Long = System.currentTimeMillis(),
        maxAgeMillis: Long = TETHER_RECORD_MAX_AGE_MILLIS): Int {
        var reclaimed = 0
        for (file in runsDirectory.listFiles().orEmpty()) {
            if (!file.isFile || !RUN_PATTERN.matches(file.name)) continue
            if (nowMillis - file.lastModified() <= maxAgeMillis) continue
            if (file.length() > RUN_MAX_BYTES) continue
            val created: Long
            val active: Boolean
            try {
                val json = JSONObject(file.readText())
                created = json.optLong("time", -1L).takeIf { it > 0 } ?: file.lastModified()
                active = json.optString("status") == "ACTIVE"
            } catch (_: Exception) {
                continue
            }
            if (!active && nowMillis - created > maxAgeMillis && file.delete()) reclaimed += 1
        }
        return reclaimed
    }

    internal fun days(days: Long): Long = days * DAY_MILLIS
}
