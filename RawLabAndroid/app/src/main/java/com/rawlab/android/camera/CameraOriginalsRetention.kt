package com.rawlab.android.camera

import java.io.File
import java.io.IOException
import org.json.JSONObject

data class CameraOriginalsSummary(val fileCount: Int, val totalBytes: Long)

internal object CameraOriginalsRetention {
    private const val UUID_HEX = "[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}"
    private val JOB_PATTERN = Regex("^$UUID_HEX\\.json$")
    private val RUN_PATTERN = Regex("^$UUID_HEX\\.json$")
    private const val RUN_MAX_BYTES = 8L * 1024 * 1024

    fun inspect(directory: File): CameraOriginalsSummary {
        val files = listing(directory).filter { it.isFile && JOB_PATTERN.matches(it.name) }
        return CameraOriginalsSummary(files.size, files.sumOf { it.length() })
    }

    fun pendingExported(directory: File, tetherRunsDirectory: File): CameraOriginalsSummary {
        val plan = plan(directory, tetherRunsDirectory)
        return CameraOriginalsSummary(plan.pruned.size, plan.pruned.sumOf { it.freedBytes })
    }

    fun pruneExported(directory: File, tetherRunsDirectory: File): CameraOriginalsSummary {
        val plan = plan(directory, tetherRunsDirectory)
        val freed = plan.pruned.filter { it.file.delete() }
        return CameraOriginalsSummary(freed.size, freed.sumOf { it.freedBytes })
    }

    private class Entry(val file: File, val json: JSONObject, val id: String, val time: Long, val freedBytes: Long)

    private class Plan(val pruned: List<Entry>)

    private fun plan(directory: File, tetherRunsDirectory: File): Plan {
        val entries = listing(directory).mapNotNull { file ->
            if (!file.isFile || !JOB_PATTERN.matches(file.name)) return@mapNotNull null
            val json = try { JSONObject(file.readText()) } catch (_: Exception) { return@mapNotNull null }
            Entry(file, json, file.nameWithoutExtension, json.optLong("time", file.lastModified()), file.length())
        }
        if (entries.isEmpty()) return Plan(emptyList())
        val batchIDs = tetherBatchIDs(tetherRunsDirectory) ?: return Plan(emptyList())
        val sorted = entries.sortedWith(compareByDescending<Entry> { it.time }.thenByDescending { it.id })
        val newestID = sorted.first().id
        val checkpointAnchors = mutableSetOf<String>()
        val seenKinds = HashMap<String, MutableSet<String>>()
        val seenBuckets = mutableSetOf<String>()
        for (entry in sorted) {
            if (!isExported(entry.json)) continue
            val incremental = entry.json.optJSONObject("incremental") ?: continue
            val checkpoints = incremental.optJSONObject("checkpoints")
            val kinds = mutableListOf<String>()
            if (checkpoints != null) {
                for (kind in checkpoints.keys()) kinds.add(kind)
            }
            val hasLegacyBoundary = kinds.isEmpty() && incremental.optJSONObject("boundary") != null
            val bucket = cameraBucket(entry.json)
            val seen = seenKinds.getOrPut(bucket) { mutableSetOf() }
            if (seenBuckets.add(bucket) || hasLegacyBoundary || kinds.any { it !in seen }) checkpointAnchors.add(entry.id)
            seen += kinds
        }
        val pruned = entries.filter { entry ->
            isExported(entry.json) && entry.id != newestID && entry.id !in batchIDs &&
                entry.id !in checkpointAnchors
        }
        return Plan(pruned)
    }

    private fun cameraBucket(json: JSONObject): String {
        val hardware = json.optJSONObject("hardwareIdentity")
        return if (hardware != null) "hw:" + hardware.optString("model") + "|" + hardware.optString("serial")
        else "cam:" + json.optString("camera")
    }

    private fun tetherBatchIDs(runsDirectory: File): Set<String>? {
        if (!runsDirectory.exists()) return emptySet()
        val runs = runsDirectory.listFiles()?.filter { it.isFile && RUN_PATTERN.matches(it.name) }
            ?: return null
        val ids = mutableSetOf<String>()
        for (run in runs) {
            if (run.length() > RUN_MAX_BYTES) return null
            val json = try { JSONObject(run.readText()) } catch (_: Exception) { return null }
            if (!json.has("batches")) continue
            val batches = json.optJSONArray("batches") ?: return null
            for (index in 0 until batches.length()) {
                val id = batches.optJSONObject(index)?.optString("id")?.takeIf { it.isNotEmpty() } ?: return null
                ids.add(id)
            }
        }
        return ids
    }

    private fun listing(directory: File): List<File> =
        directory.listFiles()?.toList() ?: throw IOException("Cannot read ${directory.name}")

    private fun isExported(json: JSONObject): Boolean {
        val complete = json.optString("status") == "COMPLETE"
        return complete && json.optBoolean("committed", true)
    }
}
