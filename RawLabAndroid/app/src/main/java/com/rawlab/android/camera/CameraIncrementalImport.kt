package com.rawlab.android.camera

import org.json.JSONArray
import org.json.JSONObject
import java.time.Instant
import java.time.ZoneId
import java.time.ZoneOffset
import java.time.format.DateTimeFormatter

internal enum class CameraImportFormat {
    RAW, JPEG, RAW_AND_JPEG;

    val kinds: List<CameraImportFormat>
        get() = if (this == RAW_AND_JPEG) listOf(RAW, JPEG) else listOf(this)

    fun includes(photo: CameraPhoto): Boolean = this == RAW_AND_JPEG || this == kindOf(photo)

    companion object {
        fun kindOf(photo: CameraPhoto): CameraImportFormat = if (photo.raw) RAW else JPEG
    }
}

internal data class CameraJPEGOptions(
    val adjust: Boolean = false,
    val longEdge: Int? = null,
    val quality: Int = 90,
) {
    val isValid: Boolean
        get() = quality in 1..100 && (longEdge == null || longEdge in 1..65_535)
}

internal data class CameraImportBoundary(
    val dateMillis: Long,
    val storage: Set<String>,
    val keys: Set<String>,
    val anchors: Set<String>,
    val owner: String,
) {
    companion object {
        fun latest(photos: List<CameraPhoto>, storage: Set<String>, owner: String): CameraImportBoundary? {
            val date = photos.mapNotNull { it.captureDateMillis }.maxOrNull() ?: return null
            val tail = photos.filter { it.captureDateMillis == date }
            return CameraImportBoundary(date, storage, tail.map { it.key }.toSet(), tail.map { it.anchorKey }.toSet(), owner)
        }
    }
}

internal data class CameraIncrementalPlan(
    val format: CameraImportFormat,
    val jpeg: CameraJPEGOptions = CameraJPEGOptions(),
    /** Older journals recorded one boundary for both formats. */
    val boundary: CameraImportBoundary? = null,
    val customCutoffMillis: Long? = null,
    val includeUndated: Boolean = false,
    val sessionOwner: String? = null,
    val checkpoints: Map<CameraImportFormat, CameraImportBoundary> = emptyMap(),
) {
    init { require(jpeg.isValid) { "Invalid incremental JPEG options" } }
}

internal class CameraIncrementalScan(
    listing: List<CameraPhoto>,
    checkpoints: Map<CameraImportFormat, CameraImportBoundary>,
    cutoff: Long,
    customCutoff: Long?,
    format: CameraImportFormat,
    includeUndated: Boolean,
    savedKeys: Set<String> = emptySet(),
    sessionOwner: String,
) {
    val assets: List<CameraPhoto>
    val undatedCount: Int
    val startMillis: Long
    val needsCutoffConfirmation: Boolean
    val nextCheckpoints: Map<CameraImportFormat, CameraImportBoundary>

    init {
        require(listing.size <= MAXIMUM_ASSETS) { "Photo list exceeds limit" }
        val storageTokens = linkedMapOf<String, Long>()
        fun storageId(token: String?): Long {
            val key = token ?: "unknown"
            return storageTokens.getOrPut(key) { storageTokens.size.toLong() + 1L }
        }
        fun formatUtcCompact(ms: Long): String = Instant.ofEpochMilli(ms)
            .atZone(ZoneOffset.UTC)
            .format(UTC_COMPACT_FMT)

        val storage = listing.map { it.storageToken ?: "unknown" }.toSet()
        storage.forEach { storageId(it) }
        checkpoints.values.forEach { b -> b.storage.forEach { storageId(it) } }

        val dated = listing.mapNotNull { photo -> photo.captureDateMillis?.let { photo to it } }
        val allWholeSeconds = dated.all { (_, ms) -> ms % 1000L == 0L }

        val cppToAndroidKey = hashMapOf<String, String>()
        val androidToCppKey = hashMapOf<String, String>()
        val anchorToPhoto = hashMapOf<String, CameraPhoto>()
        val keyToPhoto = hashMapOf<String, CameraPhoto>()

        val assetsArr = JSONArray()
        listing.forEachIndexed { idx, photo ->
            val sid = if (allWholeSeconds) storageId(photo.storageToken) else 0L
            val fmt = if (allWholeSeconds) { if (photo.raw) 0xB100 else 0x3801 } else 0
            val createdStr = photo.captureDateMillis?.let { ms ->
                if (allWholeSeconds) formatUtcCompact(ms) else ms.toString()
            } ?: ""
            val contentId = idx + 1
            val fileId = 1
            val slot = 1
            val cppKey = "$slot:$sid:$contentId:$fileId:${photo.name}:${photo.size}"
            cppToAndroidKey[cppKey] = photo.key
            androidToCppKey[photo.key] = cppKey
            keyToPhoto[photo.key] = photo
            anchorToPhoto[photo.anchorKey] = photo

            val snapObj = JSONObject()
                .put("content", contentId)
                .put("file", fileId)
                .put("storage", sid)
                .put("format", fmt)
                .put("name", photo.name)
                .put("size", photo.size)
                .put("created", createdStr)
                .put("modified", "")
                .put("slot", slot)
                .put("kind", if (photo.raw) "RAW" else "JPEG")
            assetsArr.put(JSONObject().put("owner", sessionOwner).put("snapshot", snapObj))
        }

        val cppAnchorToAndroid = hashMapOf<String, String>()
        listing.forEachIndexed { idx, photo ->
            val sid = if (allWholeSeconds) storageId(photo.storageToken) else 0L
            val fmt = if (allWholeSeconds) { if (photo.raw) 0xB100 else 0x3801 } else 0
            val createdStr = photo.captureDateMillis?.let { ms ->
                if (allWholeSeconds) formatUtcCompact(ms) else ms.toString()
            } ?: ""
            val cppAnchor = "$sid:$fmt:${photo.name}:${photo.size}:$createdStr:"
            cppAnchorToAndroid[cppAnchor] = photo.anchorKey
        }

        val boundariesObj = JSONObject()
        for ((kind, b) in checkpoints) {
            val bKeys = JSONArray()
            b.keys.forEach { k -> bKeys.put(androidToCppKey[k] ?: k) }
            val bAnchors = JSONArray()
            b.anchors.forEach { a ->
                val matchingPhoto = anchorToPhoto[a]
                if (matchingPhoto != null) {
                    val sid = if (allWholeSeconds) storageId(matchingPhoto.storageToken) else 0L
                    val fmt = if (allWholeSeconds) { if (matchingPhoto.raw) 0xB100 else 0x3801 } else 0
                    val createdStr = matchingPhoto.captureDateMillis?.let { ms ->
                        if (allWholeSeconds) formatUtcCompact(ms) else ms.toString()
                    } ?: ""
                    bAnchors.put("$sid:$fmt:${matchingPhoto.name}:${matchingPhoto.size}:$createdStr:")
                } else {
                    bAnchors.put(a)
                }
            }
            val bStorage = JSONArray()
            if (allWholeSeconds) {
                b.storage.forEach { s -> bStorage.put(storageId(s)) }
            } else if (b.storage == storage && b.owner == sessionOwner) {
                bStorage.put(0L)
            } else {
                b.storage.forEach { s -> bStorage.put(storageId(s)) }
            }
            boundariesObj.put(
                kind.name,
                JSONObject()
                    .put("date_ms", b.dateMillis)
                    .put("storage", bStorage)
                    .put("keys", bKeys)
                    .put("anchors", bAnchors)
                    .put("owner", b.owner),
            )
        }

        val savedArr = JSONArray().apply { savedKeys.forEach { put(androidToCppKey[it] ?: it) } }
        val kindsArr = JSONArray().apply { format.kinds.forEach { put(it.name) } }
        val reqObj = JSONObject()
            .put("assets", assetsArr)
            .put("boundaries", boundariesObj)
            .put("cutoff_ms", cutoff)
            .put("allowed_kinds", kindsArr)
            .put("include_undated", includeUndated)
            .put("saved_keys", savedArr)
            .put("skipped_keys", JSONArray())
        if (customCutoff != null) reqObj.put("custom_cutoff_ms", customCutoff)

        val resObj = JSONObject(SonySessionNative.nativeImportScanJson(reqObj.toString()))
        startMillis = resObj.optLong("start_ms", cutoff)
        undatedCount = resObj.optInt("undated_count", 0)
        needsCutoffConfirmation = resObj.optBoolean("needs_cutoff_confirmation", false)

        val scannedAssets = resObj.optJSONArray("assets") ?: JSONArray()
        val selected = ArrayList<CameraPhoto>(scannedAssets.length())
        for (i in 0 until scannedAssets.length()) {
            val s = scannedAssets.getJSONObject(i).getJSONObject("snapshot")
            val cppKey = "${s.optInt("slot", 1)}:${s.getLong("storage")}:${s.getLong("content")}:${s.getLong("file")}:${s.getString("name")}:${s.getLong("size")}"
            val androidKey = cppToAndroidKey[cppKey] ?: continue
            keyToPhoto[androidKey]?.let { selected.add(it) }
        }
        val (datedSelected, undatedSelected) = selected.partition { it.captureDateMillis != null }
        assets = datedSelected.sortedWith(compareBy<CameraPhoto> { it.captureDateMillis!! }.thenBy { it.key }) + undatedSelected

        val nextObj = resObj.optJSONObject("next_boundaries")
        nextCheckpoints = buildMap {
            if (nextObj != null) {
                for (kindKey in nextObj.keys()) {
                    val kind = runCatching { CameraImportFormat.valueOf(kindKey) }.getOrNull() ?: continue
                    val bObj = nextObj.getJSONObject(kindKey)
                    val dateMs = bObj.getLong("date_ms")
                    val keysSet = buildSet {
                        val arr = bObj.optJSONArray("keys") ?: JSONArray()
                        for (j in 0 until arr.length()) {
                            val ck = arr.getString(j)
                            add(cppToAndroidKey[ck] ?: ck)
                        }
                    }
                    val anchorsSet = buildSet {
                        val arr = bObj.optJSONArray("anchors") ?: JSONArray()
                        for (j in 0 until arr.length()) {
                            val ca = arr.getString(j)
                            add(cppAnchorToAndroid[ca] ?: ca)
                        }
                    }
                    put(kind, CameraImportBoundary(dateMs, storage, keysSet, anchorsSet, bObj.optString("owner", sessionOwner)))
                }
            }
        }
    }

    companion object {
        const val MAXIMUM_ASSETS = 10_000
        private val UTC_COMPACT_FMT: DateTimeFormatter = DateTimeFormatter.ofPattern("yyyyMMdd'T'HHmmss")

        fun defaultCutoffMillis(
            nowMillis: Long = System.currentTimeMillis(),
            zone: ZoneId = ZoneId.systemDefault(),
            wallClockZone: ZoneId = zone,
        ): Long = Instant.ofEpochMilli(nowMillis).atZone(zone).toLocalDate()
            .atStartOfDay(wallClockZone).toInstant().toEpochMilli()

        fun day(epochMillis: Long): String = Instant.ofEpochMilli(epochMillis)
            .atZone(ZoneId.of("UTC")).toLocalDate().toString()
    }
}

/** A remapped locator is only a download candidate. The store checks its bytes before publishing. */
internal fun resumeLocatorMap(job: CameraImportJob, current: List<CameraPhoto>, sessionOwner: String?): Map<String, CameraPhoto> {
    val sameSession = sessionOwner != null && job.originalListingOwner == sessionOwner
    if (!sameSession && current.all { it.storageToken != null && it.captureDateMillis != null && it.resumeIdentity == null } &&
        job.items.all { it.digest != null && it.photo.storageToken != null && it.photo.captureDateMillis != null && it.photo.resumeIdentity == null }
    ) {
        // When all items have structured storage + capture date without legacy opaque handle tokens,
        // bind directly through SonySessionNative.nativeImportBindListingJson.
        val tokenIds = linkedMapOf<String, Long>()
        fun tok(t: String?): Long = tokenIds.getOrPut(t ?: "unknown") { tokenIds.size.toLong() + 1L }
        val currentMap = hashMapOf<String, CameraPhoto>()
        val assetsArr = JSONArray()
        current.forEachIndexed { idx, p ->
            val sid = tok(p.storageToken)
            val cKey = "1:$sid:${idx + 1}:1:${p.name}:${p.size}"
            currentMap[cKey] = p
            assetsArr.put(
                JSONObject().put("owner", sessionOwner.orEmpty()).put(
                    "snapshot",
                    JSONObject()
                        .put("content", idx + 1)
                        .put("file", 1)
                        .put("storage", sid)
                        .put("format", 0x3801)
                        .put("name", p.name)
                        .put("size", p.size)
                        .put("created", Instant.ofEpochMilli(p.captureDateMillis!!).atZone(ZoneOffset.UTC).format(DateTimeFormatter.ofPattern("yyyyMMdd'T'HHmmss")))
                        .put("modified", "")
                        .put("slot", 1)
                        .put("kind", if (p.raw) "RAW" else "JPEG"),
                ),
            )
        }
        val itemsArr = JSONArray()
        job.items.forEachIndexed { idx, item ->
            val p = item.photo
            val sid = tok(p.storageToken)
            val snap = JSONObject()
                .put("content", idx + 100001)
                .put("file", 1)
                .put("storage", sid)
                .put("format", 0x3801)
                .put("name", p.name)
                .put("size", p.size)
                .put("created", Instant.ofEpochMilli(p.captureDateMillis!!).atZone(ZoneOffset.UTC).format(DateTimeFormatter.ofPattern("yyyyMMdd'T'HHmmss")))
                .put("modified", "")
                .put("slot", 1)
                .put("kind", if (p.raw) "RAW" else "JPEG")
            val entry = JSONObject().put("item_id", p.key).put("asset", snap)
            item.digest?.let { entry.put("source_digest", it) }
            itemsArr.put(entry)
        }
        val req = JSONObject()
            .put("original_listing_owner", job.originalListingOwner.orEmpty())
            .put("items", itemsArr)
            .put("assets", assetsArr)
        val bound = JSONObject(SonySessionNative.nativeImportBindListingJson(req.toString()))
        return buildMap {
            for (k in bound.keys()) {
                val s = bound.getJSONObject(k).getJSONObject("snapshot")
                val cKey = "${s.optInt("slot", 1)}:${s.getLong("storage")}:${s.getLong("content")}:${s.getLong("file")}:${s.getString("name")}:${s.getLong("size")}"
                currentMap[cKey]?.let { put(k, it) }
            }
        }
    }
    val identity: (CameraPhoto) -> String = if (sameSession) CameraPhoto::key else CameraPhoto::resumeMetadataKey
    val stored = job.items.groupBy { identity(it.photo) }
    val listed = current.groupBy(identity)
    return buildMap {
        for ((key, items) in stored) {
            val photo = listed[key]?.singleOrNull() ?: continue
            val item = items.singleOrNull() ?: continue
            if (sameSession) {
                if (!item.photo.matchesSnapshot(photo)) continue
            } else {
                if (!item.photo.matchesResumeMetadata(photo)) continue
                // 尚无摘要的队尾只用完整的稳定元数据定位；旧日志缺字段时仍需来源凭据。
                if (item.digest == null && (item.photo.storageToken == null || item.photo.captureDateMillis == null)) continue
            }
            put(item.photo.key, photo)
        }
    }
}

internal val CameraPhoto.resumeMetadataKey: String get() = "$name:$size:$created"

internal fun CameraPhoto.matchesResumeMetadata(observed: CameraPhoto): Boolean =
    resumeMetadataKey == observed.resumeMetadataKey &&
        (storageToken == null || storageToken == observed.storageToken && captureTimestamp == observed.captureTimestamp) &&
        (legacyMetadataWithoutHandle == null || legacyMetadataWithoutHandle == observed.legacyMetadataWithoutHandle)

private val CameraPhoto.legacyMetadataWithoutHandle: String?
    get() {
        // Legacy resume identity is legacy:storage:handle:format:size:name:created:modified.
        val parts = resumeIdentity?.split(':', limit = 4) ?: return null
        return if (parts.size == 4 && parts[0] == "legacy") "${parts[1]}:${parts[3]}" else null
    }

/** The newest committed plan that advanced each format supplies its checkpoint. */
internal fun committedIncrementalCheckpoints(jobs: List<CameraImportJob>): Map<CameraImportFormat, CameraImportBoundary> = buildMap {
    jobs.filter { it.committed }.sortedByDescending { it.createdAt }.forEach { job ->
        job.incremental?.checkpoints?.forEach { (kind, checkpoint) -> putIfAbsent(kind, checkpoint) }
    }
}
