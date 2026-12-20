package com.rawlab.android.camera

import java.io.File
import java.nio.file.Files
import java.util.UUID
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class CameraOriginalsRetentionTest {
    private val now = 1_763_000_000_000L
    private val day = 24L * 60 * 60 * 1_000

    private fun job(dir: File, ageMillis: Long, status: String = "COMPLETE", committed: Boolean? = true,
                    listingOwner: String? = null, sessionOwner: String? = null,
                    checkpoints: Set<String> = emptySet(), camera: String = "c",
                    hardware: Pair<String, String>? = null, legacyBoundary: Boolean = false): File {
        val json = JSONObject().put("version", 2).put("camera", camera).put("time", now - ageMillis)
            .put("status", status).put("items", JSONArray()).put("directory", "Download").put("grouping", "DAY")
        if (committed != null) json.put("committed", committed)
        if (listingOwner != null) json.put("listingOwner", listingOwner)
        if (hardware != null) json.put("hardwareIdentity", JSONObject().put("model", hardware.first).put("serial", hardware.second))
        if (sessionOwner != null || checkpoints.isNotEmpty() || legacyBoundary) {
            val plan = JSONObject()
            if (sessionOwner != null) plan.put("sessionOwner", sessionOwner)
            if (legacyBoundary) plan.put("boundary", JSONObject().put("captureMillis", now - ageMillis))
            if (checkpoints.isNotEmpty()) {
                val anchors = JSONObject()
                for (kind in checkpoints) anchors.put(kind, JSONObject().put("date", now - ageMillis))
                plan.put("checkpoints", anchors)
            }
            json.put("incremental", plan)
        }
        return File(dir, "${UUID.randomUUID()}.json").apply { writeText(json.toString()) }
    }

    private fun runDirWith(batchIDs: List<String>): File {
        val runs = Files.createTempDirectory("rawlab-originals-runs").toFile()
        if (batchIDs.isNotEmpty()) {
            val batches = JSONArray()
            for (id in batchIDs) batches.put(JSONObject().put("id", id).put("photos", JSONArray()))
            File(runs, "${UUID.randomUUID()}.json").writeText(JSONObject()
                .put("version", 1).put("time", now - day).put("status", "ENDED").put("batches", batches).toString())
        }
        return runs
    }

    @Test fun inspectCountsJournalFilesByPatternWithoutParsing() {
        val dir = Files.createTempDirectory("rawlab-originals-inspect").toFile()
        try {
            val first = job(dir, day); val second = job(dir, 2 * day)
            File(dir, "notes.json").writeText("[]")
            File(dir, "sub").mkdirs()
            val summary = CameraOriginalsRetention.inspect(dir)
            assertEquals(2, summary.fileCount)
            assertEquals(first.length() + second.length(), summary.totalBytes)
            job(dir, 3 * day)
            assertEquals(3, CameraOriginalsRetention.inspect(dir).fileCount)
        } finally { dir.deleteRecursively() }
    }

    @Test fun pruneRemovesExportedJobsButKeepsAnchorsAndUnexportedJobs() {
        val dir = Files.createTempDirectory("rawlab-originals-prune").toFile()
        val runs = runDirWith(emptyList())
        try {
            val exportedOld = job(dir, 10 * day)
            val paused = job(dir, 5 * day, status = "ACTIVE")
            val notCommitted = job(dir, 4 * day, committed = false)
            val newest = job(dir, day)
            val freed = exportedOld.length()
            val pruned = CameraOriginalsRetention.pruneExported(dir, runs)
            assertEquals(1, pruned.fileCount)
            assertEquals(freed, pruned.totalBytes)
            assertFalse(exportedOld.exists())
            assertTrue(paused.exists() && notCommitted.exists() && newest.exists())
            assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun perConnectionListingOwnersDoNotIdleSpinThePrune() {
        val dir = Files.createTempDirectory("rawlab-originals-owners").toFile()
        val runs = runDirWith(emptyList())
        try {
            val old1 = job(dir, 30 * day, listingOwner = UUID.randomUUID().toString())
            val old2 = job(dir, 20 * day, listingOwner = UUID.randomUUID().toString())
            val newest = job(dir, day, listingOwner = UUID.randomUUID().toString())
            val pruned = CameraOriginalsRetention.pruneExported(dir, runs)
            assertEquals(2, pruned.fileCount)
            assertFalse(old1.exists()); assertFalse(old2.exists())
            assertTrue(newest.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun manualJobDoesNotStealProtectionFromTheCheckpointAnchor() {
        val dir = Files.createTempDirectory("rawlab-originals-steal").toFile()
        val runs = runDirWith(emptyList())
        try {
            val owner = UUID.randomUUID().toString()
            val anchor = job(dir, 10 * day, listingOwner = owner, sessionOwner = owner, checkpoints = setOf("RAW"))
            val manual = job(dir, 2 * day, listingOwner = owner)
            val newest = job(dir, day)
            val pruned = CameraOriginalsRetention.pruneExported(dir, runs)
            assertEquals(1, pruned.fileCount)
            assertFalse(manual.exists())
            assertTrue(anchor.exists() && newest.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun checkpointAnchorsAreKeptPerFormatUntilCoveredByANewerJob() {
        val dir = Files.createTempDirectory("rawlab-originals-formats").toFile()
        val runs = runDirWith(emptyList())
        try {
            val raw = job(dir, 30 * day, sessionOwner = UUID.randomUUID().toString(), checkpoints = setOf("RAW"))
            val jpeg = job(dir, 20 * day, sessionOwner = UUID.randomUUID().toString(), checkpoints = setOf("JPEG"))
            val newest = job(dir, day)
            assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            val cover = job(dir, 2 * day, sessionOwner = UUID.randomUUID().toString(), checkpoints = setOf("RAW"))
            val pruned = CameraOriginalsRetention.pruneExported(dir, runs)
            assertEquals(1, pruned.fileCount)
            assertFalse(raw.exists())
            assertTrue(jpeg.exists() && cover.exists() && newest.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun checkpointsAreBucketedPerCameraNotGlobally() {
        val dir = Files.createTempDirectory("rawlab-originals-buckets").toFile()
        val runs = runDirWith(emptyList())
        try {
            val bodyA = job(dir, 30 * day, camera = "camA", checkpoints = setOf("RAW"))
            val bodyB = job(dir, 2 * day, camera = "camB", checkpoints = setOf("RAW"))
            val newest = job(dir, day)
            assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertTrue(bodyA.exists() && bodyB.exists() && newest.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun hardwareIdentityBucketsByBodyAndStillUnlocksCoveredHistory() {
        val dir = Files.createTempDirectory("rawlab-originals-hw").toFile()
        val runs = runDirWith(emptyList())
        try {
            val bodyA = Pair("A7C2", "S001")
            val oldA = job(dir, 40 * day, camera = "connA1", hardware = bodyA, checkpoints = setOf("RAW"))
            val coverA = job(dir, 10 * day, camera = "connA2", hardware = bodyA, checkpoints = setOf("RAW"))
            val bodyB = job(dir, 30 * day, camera = "connB1", hardware = Pair("A7C2", "S002"), checkpoints = setOf("RAW"))
            val newest = job(dir, day)
            val pruned = CameraOriginalsRetention.pruneExported(dir, runs)
            assertEquals(1, pruned.fileCount)
            assertFalse(oldA.exists())
            assertTrue(coverA.exists() && bodyB.exists() && newest.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun unmigratedLegacyBoundaryRecordIsAnchored() {
        val dir = Files.createTempDirectory("rawlab-originals-legacy").toFile()
        val runs = runDirWith(emptyList())
        try {
            val legacy = job(dir, 40 * day, legacyBoundary = true)
            val jpegLater = job(dir, 10 * day, checkpoints = setOf("JPEG"))
            val newest = job(dir, day)
            assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertTrue(legacy.exists() && jpegLater.exists() && newest.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun newerUnmigratedBoundaryDoesNotShadowOlderRawCheckpoint() {
        val dir = Files.createTempDirectory("rawlab-originals-shadow").toFile()
        val runs = runDirWith(emptyList())
        try {
            val rawOlder = job(dir, 40 * day, checkpoints = setOf("RAW"))
            val legacyNewer = job(dir, 10 * day, legacyBoundary = true)
            val newest = job(dir, day)
            assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertTrue(rawOlder.exists() && legacyNewer.exists() && newest.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun runDirectoryThatIsAFileFailsClosed() {
        val dir = Files.createTempDirectory("rawlab-originals-runsfile").toFile()
        val runs = File(dir.parentFile, "${dir.name}-runs").apply { writeText("not a directory") }
        try {
            val exportedOld = job(dir, 30 * day)
            job(dir, day)
            assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertEquals(0, CameraOriginalsRetention.pendingExported(dir, runs).fileCount)
            assertTrue(exportedOld.exists())
        } finally { dir.deleteRecursively(); runs.delete() }
    }

    @Test fun malformedBatchesStructureFailsClosed() {
        val dir = Files.createTempDirectory("rawlab-originals-batches").toFile()
        try {
            val exportedOld = job(dir, 30 * day)
            job(dir, day)
            for (broken in listOf("""{"version":1,"batches":{"id":"x"}}""", """{"version":1,"batches":[{"status":"ok"}]}""")) {
                val runs = Files.createTempDirectory("rawlab-originals-batches-runs").toFile()
                try {
                    File(runs, "${UUID.randomUUID()}.json").writeText(broken)
                    assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
                    assertTrue(exportedOld.exists())
                } finally { runs.deleteRecursively() }
            }
        } finally { dir.deleteRecursively() }
    }

    @Test fun tetherBatchReferencesProtectJobRecordsUntilTheRunFileGoes() {
        val dir = Files.createTempDirectory("rawlab-originals-tether").toFile()
        val exportedOld = java.util.UUID.randomUUID()
        File(dir, "$exportedOld.json").writeText(JSONObject().put("version", 2).put("camera", "c")
            .put("time", now - 40 * day).put("status", "COMPLETE").put("committed", true)
            .put("items", JSONArray()).toString())
        val runs = runDirWith(listOf(exportedOld.toString()))
        try {
            job(dir, day)
            assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertTrue(File(dir, "$exportedOld.json").exists())
            runs.listFiles()!!.first().delete()
            assertEquals(1, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertFalse(File(dir, "$exportedOld.json").exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun unparseableRunFileMakesThePruneConservativelySkip() {
        val dir = Files.createTempDirectory("rawlab-originals-brokenrun").toFile()
        val runs = Files.createTempDirectory("rawlab-originals-brokenrun-runs").toFile()
        try {
            job(dir, 30 * day)
            job(dir, day)
            File(runs, "${UUID.randomUUID()}.json").writeText("{ half written")
            assertEquals(0, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertEquals(0, CameraOriginalsRetention.pendingExported(dir, runs).fileCount)
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun legacyRecordsWithoutCommittedFieldCountAsExported() {
        val dir = Files.createTempDirectory("rawlab-originals-legacy").toFile()
        val runs = runDirWith(emptyList())
        try {
            val legacy = job(dir, 30 * day, committed = null)
            job(dir, day)
            assertEquals(1, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertFalse(legacy.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun pendingExportedCountsTheDeletableSetWithoutDeleting() {
        val dir = Files.createTempDirectory("rawlab-originals-pending").toFile()
        val runs = runDirWith(emptyList())
        try {
            val exportedOld = job(dir, 10 * day)
            job(dir, day)
            val pending = CameraOriginalsRetention.pendingExported(dir, runs)
            assertEquals(1, pending.fileCount)
            assertEquals(exportedOld.length(), pending.totalBytes)
            assertTrue(exportedOld.exists())
            assertEquals(1, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertFalse(exportedOld.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }

    @Test fun unreadableRecordsAreNeitherCountedForPruningNorDeleted() {
        val dir = Files.createTempDirectory("rawlab-originals-broken").toFile()
        val runs = runDirWith(emptyList())
        try {
            val corrupt = File(dir, "${UUID.randomUUID()}.json").apply { writeText("{ half written") }
            val exportedOld = job(dir, 30 * day)
            job(dir, day)
            assertEquals(1, CameraOriginalsRetention.pruneExported(dir, runs).fileCount)
            assertTrue(corrupt.exists())
            assertFalse(exportedOld.exists())
        } finally { dir.deleteRecursively(); runs.deleteRecursively() }
    }
}
