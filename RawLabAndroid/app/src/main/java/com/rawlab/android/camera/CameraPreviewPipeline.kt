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

/**
 * 相机缩略图有界磁盘缓存：按逻辑键（相机 ID + 槽位 + content + 创建时间）持久化相机返回的原始预览 JPEG 字节。
 * 不跨任务或跨相册改写原件，仅避免翻页、重进或重连后重复走 Wi-Fi 拉取同一张缩略图。
 */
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
        // 更新 mtime 用于 LRU 淘汰；失败不影响命中返回。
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

/**
 * 相机缩略图/预览调度器：
 * 1. 大图预览（highPriority）优先于网格缩略图；
 * 2. 同优先级采用 LIFO（最近请求＝当前屏可见图优先），避免快速滑动时被离屏旧图堵死；
 * 3. 相同逻辑键（如 RAW+JPEG 共享同一 content）合并为单次相机 RPC；
 * 4. 所有等待者均取消时，在真正占用相机会话前立即剪枝移除；
 * 5. 只串行化网络字节拉取，返回后立即释放通道供下一张拉取，由调用方在锁外并行解码。
 */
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
                        // 重新顶到栈顶，保持最近可见优先。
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
            // 连同正在执行中的旧条目一起从合并表摘除（pump 完成后按引用身份清理），
            // 避免重连/重载时新请求合并到已失效代次的在途任务而永久落入 Unavailable。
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
                // scope 仍存活时仅当前 loader 被取消：解除当前条目并继续排空队列中的其它项。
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
