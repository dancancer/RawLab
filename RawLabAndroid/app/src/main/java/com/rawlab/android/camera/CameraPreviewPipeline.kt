package com.rawlab.android.camera

import com.rawlab.android.io.replaceFileAtomically
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.io.File
import java.nio.charset.StandardCharsets
import java.security.MessageDigest
import java.util.HashMap
import java.util.LinkedHashMap

internal class CameraPreviewDiskCache(
    private val directory: File,
    private val maxBytes: Long = DEFAULT_MAX_BYTES,
    private val maxEntryBytes: Int = MAX_ENTRY_BYTES,
) {
    private data class DiskEntry(val size: Long, var mtime: Long)

    private val lock = Any()
    private var initialized = false
    private val index = HashMap<String, DiskEntry>()
    private var totalBytes = 0L

    fun get(key: String): ByteArray? = synchronized(lock) {
        ensureInitializedLocked()
        val file = entryFile(key)
        if (!file.isFile) {
            index.remove(file.name)?.let { totalBytes = (totalBytes - it.size).coerceAtLeast(0L) }
            return null
        }
        val bytes = runCatching { file.readBytes() }.getOrNull()?.takeIf { it.isNotEmpty() } ?: return null
        val now = System.currentTimeMillis()
        runCatching { file.setLastModified(now) }
        val existing = index[file.name]
        if (existing != null) {
            existing.mtime = now
        } else {
            val size = bytes.size.toLong()
            index[file.name] = DiskEntry(size, now)
            totalBytes += size
        }
        bytes
    }

    fun put(key: String, bytes: ByteArray) {
        if (bytes.isEmpty() || bytes.size > maxEntryBytes || maxBytes <= 0L) return
        synchronized(lock) {
            ensureInitializedLocked()
            if (!directory.exists() && !directory.mkdirs()) return
            val target = entryFile(key)
            val tmp = File(directory, "${target.name}$TMP_SUFFIX")
            try {
                tmp.writeBytes(bytes)
                replaceFileAtomically(tmp, target)
            } catch (_: Throwable) {
                tmp.delete()
                return
            }
            val now = target.lastModified().takeIf { it > 0L } ?: System.currentTimeMillis()
            val newSize = bytes.size.toLong()
            val previous = index.put(target.name, DiskEntry(newSize, now))
            totalBytes = (totalBytes - (previous?.size ?: 0L) + newSize).coerceAtLeast(0L)
            if (totalBytes > maxBytes) {
                evictLocked()
            }
        }
    }

    fun clear() = synchronized(lock) {
        directory.listFiles().orEmpty().forEach { it.delete() }
        index.clear()
        totalBytes = 0L
        initialized = true
    }

    private fun ensureInitializedLocked() {
        if (initialized) return
        initialized = true
        index.clear()
        totalBytes = 0L
        val files = directory.listFiles() ?: return
        for (file in files) {
            if (!file.isFile) continue
            val name = file.name
            if (name.endsWith(TMP_SUFFIX)) {
                file.delete()
                continue
            }
            if (!name.endsWith(ENTRY_SUFFIX)) continue
            val size = file.length()
            index[name] = DiskEntry(size, file.lastModified())
            totalBytes += size
        }
        if (totalBytes > maxBytes) {
            evictLocked()
        }
    }

    private fun evictLocked() {
        val ordered = index.entries.sortedWith(compareBy<Map.Entry<String, DiskEntry>> { it.value.mtime }.thenBy { it.key })
        for (entry in ordered) {
            if (totalBytes <= maxBytes) break
            val file = File(directory, entry.key)
            if (file.delete() || !file.exists()) {
                totalBytes = (totalBytes - entry.value.size).coerceAtLeast(0L)
                index.remove(entry.key)
            }
        }
    }

    private fun entryFile(key: String): File = File(directory, hashKey(key) + ENTRY_SUFFIX)

    companion object {
        const val DEFAULT_MAX_BYTES = 48L * 1024 * 1024
        const val MAX_ENTRY_BYTES = 2 * 1024 * 1024
        private const val ENTRY_SUFFIX = ".jpg"
        private const val TMP_SUFFIX = ".tmp"

        internal fun hashKey(key: String): String {
            val digest = MessageDigest.getInstance("SHA-256").digest(key.toByteArray(StandardCharsets.UTF_8))
            val out = StringBuilder(digest.size * 2)
            for (b in digest) {
                out.append(HEX[(b.toInt() ushr 4) and 0x0F])
                out.append(HEX[b.toInt() and 0x0F])
            }
            return out.toString()
        }

        private const val HEX = "0123456789abcdef"
    }
}

internal class CameraPreviewScheduler(
    private val scope: CoroutineScope,
    private val fetchDispatcher: CoroutineDispatcher = Dispatchers.IO,
) {
    private class Entry(
        val key: String,
        var highPriority: Boolean,
        val loader: suspend () -> ByteArray?,
    ) {
        val deferred = CompletableDeferred<ByteArray?>()
        var waiters: Int = 1
        var running: Boolean = false
    }

    private val lock = Any()
    private val entries = LinkedHashMap<String, Entry>()
    private val highStack = ArrayDeque<Entry>()
    private val normalStack = ArrayDeque<Entry>()
    private var draining = false

    suspend fun fetch(
        key: String,
        highPriority: Boolean,
        loader: suspend () -> ByteArray?,
    ): ByteArray? {
        val entry: Entry
        var startPump = false
        synchronized(lock) {
            val existing = entries[key]
            if (existing != null) {
                existing.waiters++
                if (!existing.running) {
                    if (highPriority && !existing.highPriority) {
                        normalStack.remove(existing)
                        existing.highPriority = true
                        highStack.addLast(existing)
                    } else if (existing.highPriority) {
                        highStack.remove(existing)
                        highStack.addLast(existing)
                    } else {
                        normalStack.remove(existing)
                        normalStack.addLast(existing)
                    }
                }
                entry = existing
            } else {
                entry = Entry(key, highPriority, loader)
                entries[key] = entry
                if (highPriority) highStack.addLast(entry) else normalStack.addLast(entry)
            }
            if (!draining) {
                draining = true
                startPump = true
            }
        }
        if (startPump) {
            scope.launch(fetchDispatcher) { pump() }
        }
        return try {
            entry.deferred.await()
        } catch (cancelled: CancellationException) {
            synchronized(lock) {
                entry.waiters--
                if (entry.waiters <= 0 && !entry.running) {
                    if (entry.highPriority) highStack.remove(entry) else normalStack.remove(entry)
                    if (entries[entry.key] === entry) entries.remove(entry.key)
                    entry.deferred.cancel(cancelled)
                }
            }
            throw cancelled
        }
    }

    fun cancelAll() {
        val cancelledEntries: List<Entry>
        synchronized(lock) {
            cancelledEntries = highStack.toList() + normalStack.toList()
            highStack.clear()
            normalStack.clear()
            entries.clear()
        }
        for (entry in cancelledEntries) {
            entry.deferred.complete(null)
        }
    }

    private suspend fun pump() {
        while (true) {
            val next = synchronized(lock) {
                val candidate = highStack.removeLastOrNull() ?: normalStack.removeLastOrNull()
                if (candidate == null) {
                    draining = false
                    null
                } else {
                    candidate.running = true
                    candidate
                }
            } ?: return
            val bytes = try {
                next.loader()
            } catch (cancelled: CancellationException) {
                if (!scope.isActive) {
                    val remaining: List<Entry>
                    synchronized(lock) {
                        if (entries[next.key] === next) entries.remove(next.key)
                        remaining = highStack.toList() + normalStack.toList()
                        highStack.clear()
                        normalStack.clear()
                        entries.clear()
                        draining = false
                    }
                    next.deferred.cancel(cancelled)
                    for (queued in remaining) queued.deferred.cancel(cancelled)
                    throw cancelled
                }
                synchronized(lock) {
                    if (entries[next.key] === next) entries.remove(next.key)
                }
                next.deferred.complete(null)
                continue
            } catch (_: Throwable) {
                null
            }
            synchronized(lock) {
                if (entries[next.key] === next) entries.remove(next.key)
            }
            next.deferred.complete(bytes)
        }
    }
}

internal fun previewMemoryBudgetBytes(
    maxHeapBytes: Long,
    divisor: Int,
    minBytes: Int,
    maxBytes: Int,
): Int {
    if (maxHeapBytes <= 0L || divisor <= 0) return minBytes
    val scaled = (maxHeapBytes / divisor).coerceIn(minBytes.toLong(), maxBytes.toLong())
    return scaled.toInt()
}
