package com.rawlab.android.batch.journal

import com.rawlab.android.io.replaceFileAtomically
import android.util.Log
import com.rawlab.android.batch.BatchJob
import com.rawlab.android.batch.BatchRowStatus
import com.rawlab.android.engine.DomainNative
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.Closeable
import java.io.DataInputStream
import java.io.DataOutputStream
import java.io.EOFException
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.OutputStream
import java.io.RandomAccessFile
import java.io.UTFDataFormatException
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.Properties
import java.util.TimeZone
import java.util.UUID

class BatchJournal internal constructor(
    private val directory: File,
    private val openLogOutputStream: (File, Boolean) -> OutputStream = { file, append -> FileOutputStream(file, append) },
    private val syncOutputStream: (OutputStream) -> Unit = { stream -> (stream as? FileOutputStream)?.fd?.sync() },
) : Closeable {
    constructor(directory: File) : this(
        directory,
        { file, append -> FileOutputStream(file, append) },
        { stream -> (stream as? FileOutputStream)?.fd?.sync() },
    )

    internal companion object {
        private const val LOG_MAGIC = 0x52424a33
        const val LOG_TAG = "RawLabBatch"
        val rootLock = Any()
    }
    private val generations = mutableMapOf<String, String>()
    private val logStreams = mutableMapOf<String, OutputStream>()

    @Volatile
    var lastQuarantinedPaths: List<String> = emptyList()
        private set

    init { if (!directory.exists() && !directory.mkdirs()) throw IOException("Cannot create batch journal") }

    private fun journalFile(id: String) = File(directory, "$id.properties")
    private fun logFile(id: String) = File(directory, "$id.rows")

    fun contains(id: String): Boolean = synchronized(rootLock) { journalFile(id).isFile }

    private fun isUnsupportedFuture(snapshotBytes: ByteArray): Boolean {
        val rawStr = snapshotBytes.toString(Charsets.ISO_8859_1)
        if (rawStr.trimStart().startsWith("{")) {
            return DomainNative.nativeBatchJournalIsFutureBytes(snapshotBytes, JournalCodec.VERSION)
        }
        val normalizedBytes = try {
            val props = Properties().also { it.load(snapshotBytes.inputStream()) }
            buildString {
                for (key in props.stringPropertyNames()) {
                    append(key).append('=').append(props.getProperty(key)).append('\n')
                }
            }.toByteArray(Charsets.UTF_8)
        } catch (_: Exception) {
            snapshotBytes
        }
        return DomainNative.nativeBatchJournalIsFutureBytes(normalizedBytes, JournalCodec.VERSION)
    }

    fun save(job: BatchJob) = synchronized(rootLock) {
        if (contains(job.id)) {
            try {
                load(job.id)
            } catch (error: Exception) {
                if (error !is CorruptBatchJournalEntry) throw error
                quarantine(job.id, error)
            }
        }
        closeLogStream(job.id)
        generations.remove(job.id)
        val generation = UUID.randomUUID().toString()
        replace(journalFile(job.id)) { JournalCodec.snapshot(job, generation).store(it, null) }
        replace(logFile(job.id)) { stream ->
            DataOutputStream(stream).apply { writeInt(LOG_MAGIC); writeUTF(generation); flush() }
        }
        generations[job.id] = generation
    }

    fun recordRow(job: BatchJob, index: Int, sync: Boolean = true) = synchronized(rootLock) {
        val row = job.rows[index]
        val generation = generations[job.id]
        val existingStream = logStreams[job.id]
        if (generation == null || !contains(job.id) || (existingStream == null && logGeneration(logFile(job.id)) != generation)) {
            save(job)
            return
        }
        val frame = ByteArrayOutputStream().use { bytes ->
            val payload = ByteArrayOutputStream().use { payloadBytes ->
                JournalCodec.rowState(row).apply {
                    setProperty("row.index", index.toString())
                    setProperty("row.id", row.id)
                }.store(payloadBytes, null)
                payloadBytes.toByteArray()
            }
            DataOutputStream(bytes).apply {
                writeInt(payload.size)
                write(payload)
                writeInt(DomainNative.nativeBatchJournalCrc32(payload).toInt())
            }
            bytes.toByteArray()
        }
        try {
            val stream = existingStream ?: openLogOutputStream(logFile(job.id), true).also {
                logStreams[job.id] = it
            }
            stream.write(frame)
            stream.flush()
            if (sync) syncOutputStream(stream)
        } catch (error: IOException) {
            closeLogStream(job.id)
            generations.remove(job.id)
            throw error
        }
    }

    fun load(id: String): BatchJob? = synchronized(rootLock) {
        val snapshotFile = journalFile(id)
        if (!snapshotFile.isFile) return@synchronized null
        val snapshotBytes = snapshotFile.readBytes()
        val log = logFile(id)
        val logBytes = if (log.isFile) log.readBytes() else null
        try {
            val properties = Properties().also { it.load(snapshotBytes.inputStream()) }
            val snapshot = JournalCodec.readSnapshot(id, properties)
            val replayed = replay(snapshot, properties.getProperty("journal.generation"), logBytes)
            replayed.withRows(replayed.rows.map { row ->
                row.copy(status = when (row.status) {
                    BatchRowStatus.PROCESSING -> BatchRowStatus.PENDING
                    BatchRowStatus.PUBLISHING -> BatchRowStatus.NEEDS_CONFIRMATION
                    else -> row.status
                })
            })
        } catch (error: Exception) {
            if (isUnsupportedFuture(snapshotBytes)) throw error
            throw CorruptBatchJournalEntry(id, error)
        }
    }

    private fun replay(job: BatchJob, generation: String?, logBytes: ByteArray?): BatchJob {
        if (generation == null || logBytes == null || logHeader(logBytes) != generation) return job
        val rows = job.rows.toMutableList()
        val log = LogReader(logBytes)
        log.readInt()
        log.readString()
        while (log.remaining >= 4) {
            val size = log.readInt()
            if (size <= 0 || size > log.remaining - 4) break
            val payload = log.readBytes(size)
            if (log.readInt() != DomainNative.nativeBatchJournalCrc32(payload).toInt()) break
            try {
                val properties = Properties().also { it.load(payload.inputStream()) }
                val index = properties.getProperty("row.index")?.toIntOrNull() ?: break
                if (index !in rows.indices || properties.getProperty("row.id") != rows[index].id) break
                rows[index] = JournalCodec.readRow(properties, rows[index])
            } catch (_: IllegalArgumentException) { break }
        }
        return job.withRows(rows)
    }

    private fun logHeader(bytes: ByteArray): String? = try {
        val log = LogReader(bytes)
        if (log.readInt() != LOG_MAGIC) null else log.readString()
    } catch (_: EOFException) {
        null
    }

    private fun logGeneration(file: File): String? {
        if (!file.isFile) return null
        return try {
            RandomAccessFile(file, "r").use { if (it.readInt() == LOG_MAGIC) it.readUTF() else null }
        } catch (_: EOFException) { null }
        catch (_: UTFDataFormatException) { null }
    }

    private class LogReader(bytes: ByteArray) {
        private val stream = DataInputStream(ByteArrayInputStream(bytes))
        var remaining = bytes.size
            private set
        fun readInt(): Int { val value = stream.readInt(); remaining -= 4; return value }
        fun readString(): String {
            val length = stream.readUnsignedShort()
            val raw = ByteArray(length).also(stream::readFully)
            remaining -= 2 + length
            return String(raw, Charsets.UTF_8)
        }
        fun readBytes(count: Int): ByteArray {
            val value = ByteArray(count).also(stream::readFully)
            remaining -= count
            return value
        }
    }

    private fun replace(file: File, write: (FileOutputStream) -> Unit) {
        val temporary = File(directory, "${file.name}.${System.nanoTime()}.tmp")
        try {
            FileOutputStream(temporary).use { write(it); it.fd.sync() }
            replaceFileAtomically(temporary, file)
        } finally { temporary.delete() }
    }

    private fun timestamp(): String = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).apply {
        timeZone = TimeZone.getTimeZone("UTC")
    }.format(Date())

    @Synchronized
    fun quarantine(id: String, error: Exception? = null): List<String> {
        closeLogStream(id)
        generations.remove(id)
        val ts = timestamp()
        val moved = mutableListOf<String>()
        fun uniqueTarget(name: String): File {
            var target = File(directory, "$name.corrupt-$ts")
            var suffix = 1
            while (target.exists()) {
                target = File(directory, "$name.corrupt-$ts-$suffix")
                suffix++
            }
            return target
        }
        fun isolateFile(file: File) {
            if (!file.isFile) return
            val target = uniqueTarget(file.name)
            if (!file.renameTo(target)) throw IOException("Cannot isolate batch journal entry ${file.name}")
            moved += target.name
        }
        isolateFile(journalFile(id))
        isolateFile(logFile(id))
        val jobDir = File(directory, id)
        if (jobDir.isDirectory) {
            val targetDir = uniqueTarget(id)
            if (!jobDir.renameTo(targetDir)) throw IOException("Cannot isolate batch job directory $id")
            moved += targetDir.name
        }
        lastQuarantinedPaths = moved
        if (moved.isNotEmpty()) {
            Log.w(LOG_TAG, "Quarantined batch journal $id -> " + moved.joinToString(", ") +
                (error?.let { " (cause: ${it.message ?: it.javaClass.simpleName})" } ?: ""))
        }
        return moved
    }

    fun pending(): List<String> = synchronized(rootLock) {
        directory.listFiles().orEmpty()
            .filter { it.extension == "properties" }
            .mapNotNull { file ->
                val id = file.nameWithoutExtension
                try {
                    load(id)?.let { job ->
                        if (job.rows.isNotEmpty() && job.rows.all { it.status == BatchRowStatus.SUCCESS }) {
                            discard(job.id)
                            null
                        } else job.takeIf { it.rows.isNotEmpty() }?.id
                    }
                } catch (error: Exception) {
                    if (error !is CorruptBatchJournalEntry) throw error
                    quarantine(id, error)
                    null
                }
            }
    }

    fun discard(id: String) = synchronized(rootLock) {
        closeLogStream(id)
        generations.remove(id)
        journalFile(id).delete()
        logFile(id).delete()
        File(directory, id).deleteRecursively()
    }

    override fun close() = synchronized(rootLock) {
        val streams = logStreams.values.toList()
        logStreams.clear()
        streams.forEach { stream ->
            try { stream.close() } catch (_: IOException) {}
        }
    }

    private fun closeLogStream(id: String) {
        logStreams.remove(id)?.let { stream ->
            try { stream.close() } catch (_: IOException) {}
        }
    }
}

private class CorruptBatchJournalEntry(id: String, cause: Exception) :
    Exception("Corrupt batch journal $id (${cause.message ?: cause.javaClass.simpleName})", cause)
