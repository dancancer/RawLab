package com.rawlab.android.camera

import java.io.FileOutputStream
import java.io.IOException
import java.io.OutputStream

internal class CameraTetherQueue(private val store: CameraImportStore, private val journal: CameraTetherJournal) {
    fun receive(initial: CameraTetherRun, observed: List<CameraPhoto>, permit: CameraTransferPermit,
        download: (CameraPhoto, FileOutputStream) -> String,
        onRun: (CameraTetherRun) -> Unit = {}, onJob: (CameraImportJob) -> Unit = {},
        mode: CameraTetherObservationMode = CameraTetherObservationMode.Full): CameraTetherRun {
        permit.check()
        var run = journal.reserve(initial, observed, mode).first
        onRun(run)
        var count = 0
        var bytes = 0L
        var batchIndex = run.rebasedBatches
        while (true) {
            while (batchIndex < run.batches.size) {
                permit.check()
                val batch = run.batches[batchIndex++]
                val job = store.create(run.cameraId, batch.photos, run.destination, batch.id)
                onJob(receiveCameraJob(store, job, permit, { photo, output ->
                    if (count >= MAX_PENDING || bytes + photo.size > MAX_PENDING_BYTES) throw CameraTetherBacklogException()
                    count++; bytes += photo.size
                    download(photo, output)
                }, onJob, continueOnPhotoError = false))
            }
            val (updated, batch) = journal.reserve(run, observed, mode)
            run = updated
            if (batch == null) return run
            onRun(run)
        }
    }

    fun resume(initial: CameraTetherRun, observed: List<CameraPhoto>, hardwareIdentity: CameraHardwareIdentity?,
        jobs: List<CameraImportJob>, permit: CameraTransferPermit, download: (CameraPhoto, OutputStream) -> String,
        onJob: (CameraImportJob) -> Unit): CameraTetherRun {
        permit.check()
        if (hardwareIdentity == null || hardwareIdentity != initial.hardwareIdentity) throw CameraTetherSourceException()
        val registered = initial.recoveryJobs(jobs) ?: throw CameraTetherSourceException()
        val rebased = journal.rebase(initial, observed)
        val planned = registered.map { job ->
            val matches = resumeLocatorMap(job, observed, sessionOwner = null)
            if (job.items.any { it.photo.key !in matches }) throw CameraTetherSourceException()
            job to matches
        }
        for ((job, matches) in planned) for (item in job.items) {
            if (item.saved == null) continue
            permit.check()
            if (download(matches.getValue(item.photo.key), discardBytes) != item.digest)
                throw CameraTetherSourceException()
        }
        for ((job, matches) in planned) {
            if (job.status == CameraJobStatus.COMPLETE) continue
            val verified = try {
                receiveCameraJob(store, job, permit, { original, output ->
                    download(matches.getValue(original.key), output)
                }, onJob, continueOnPhotoError = false)
            } catch (_: CameraImportSourceChanged) { throw CameraTetherSourceException() }
            if (verified.status != CameraJobStatus.COMPLETE) throw CameraTetherSourceException()
        }
        permit.check()
        journal.save(rebased)
        return rebased
    }

    companion object {
        const val MAX_PENDING = 64
        const val MAX_PENDING_BYTES = 2L * 1024 * 1024 * 1024
        private val discardBytes = object : OutputStream() {
            override fun write(value: Int) = Unit
            override fun write(bytes: ByteArray, offset: Int, length: Int) = Unit
        }
    }
}

internal fun CameraTetherRun.recoveryJobs(jobs: List<CameraImportJob>): List<CameraImportJob>? {
    if (status == CameraTetherStatus.ENDED || hardwareIdentity == null) return null
    if (batches.isEmpty()) return emptyList()
    val byId = jobs.associateBy { it.id }
    val registered = batches.map { batch ->
        val job = byId[batch.id] ?: return null
        if (job.cameraId != cameraId || job.destination != destination || job.items.size != batch.photos.size ||
            batch.photos.zip(job.items).any { (photo, item) ->
                !photo.matchesSnapshot(item.photo) || item.digest == null &&
                    (item.saved != null || photo.storageToken == null || photo.captureDateMillis == null)
            })
            return null
        job
    }
    if (registered.sumOf { it.items.size } > CameraTetherQueue.MAX_PENDING ||
        registered.sumOf { it.totalBytes } > CameraTetherQueue.MAX_PENDING_BYTES) return null
    return registered
}

internal class CameraTetherBacklogException : IOException("Camera transfer backlog exceeds budget")
internal class CameraTetherSourceException : IOException("Camera originals no longer match the session")
