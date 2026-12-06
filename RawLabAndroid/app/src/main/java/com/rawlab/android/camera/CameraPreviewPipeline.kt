package com.rawlab.android.camera

import com.rawlab.android.io.replaceFileAtomically
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import java.io.File
import java.nio.charset.StandardCharsets
import java.security.MessageDigest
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
    private val lock = Any()

    fun get(key: String): ByteArray? = synchronized(lock) {
        val file = entryFile(key)
        if (!file.isFile) return null
        val bytes = runCatching { file.readBytes() }.getOrNull()?.takeIf { it.isNotEmpty() } ?: return null
        // 更新 mtime 用于 LRU 淘汰；失败不影响命中返回。
        runCatching { file.setLastModified(System.currentTimeMillis()) }
        bytes
    }

    fun put(key: String, bytes: ByteArray) {
        if (bytes.isEmpty() || bytes.size > maxEntryBytes || maxBytes <= 0L) return
        synchronized(lock) {
            if (!directory.exists() && !directory.mkdirs()) return
            val target = entryFile(key)
            val tmp = File(directory, "${target.name}.tmp")
            try {
                tmp.writeBytes(bytes)
                replaceFileAtomically(tmp, target)
            } catch (_: Throwable) {
                tmp.delete()
                return
            }
            evictLocked()
        }
    }

    fun clear() = synchronized(lock) {
        directory.listFiles().orEmpty().forEach { it.delete() }
    }

    private fun evictLocked() {
        val files = directory.listFiles().orEmpty().filter { it.isFile && it.name.endsWith(ENTRY_SUFFIX) }
        var total = files.sumOf { it.length() }
        if (total <= maxBytes) return
        val ordered = files.sortedWith(compareBy<File> { it.lastModified() }.thenBy { it.name })
        for (file in ordered) {
            if (total <= maxBytes) break
            val size = file.length()
            if (file.delete()) {
                total -= size
            }
        }
    }

    private fun entryFile(key: String): File = File(directory, hashKey(key) + ENTRY_SUFFIX)

    companion object {
        const val DEFAULT_MAX_BYTES = 48L * 1024 * 1024
        const val MAX_ENTRY_BYTES = 2 * 1024 * 1024
        private const val ENTRY_SUFFIX = ".jpg"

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
            for (entry in cancelledEntries) {
                if (entries[entry.key] === entry) entries.remove(entry.key)
            }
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
                synchronized(lock) {
                    if (entries[next.key] === next) entries.remove(next.key)
                    draining = false
                }
                next.deferred.cancel(cancelled)
                throw cancelled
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
