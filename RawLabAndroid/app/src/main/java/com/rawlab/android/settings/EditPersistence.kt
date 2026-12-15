package com.rawlab.android.settings

import android.util.Log
import com.rawlab.android.io.replaceFileAtomically
import kotlinx.coroutines.channels.BufferOverflow
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.asSharedFlow
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/** Stable source identity. A picker URI is preferred; content:<digest> is used only when no URI exists. */
@JvmInline
value class PhotoIdentity(val value: String) {
    init { require(value.isNotBlank()) }
}

data class OpenX3fRepairResult(
    val state: PhotoEditState,
    val repaired: Boolean = false,
    val writeError: Throwable? = null,
)

/** 当前会话看到的照片调整；磁盘不再为调整记录生成 revision。 */
data class PhotoEditState(val identity: PhotoIdentity, val settings: EditSettings?) {
    fun sameAs(other: PhotoEditState?): Boolean = other != null && identity == other.identity && settings == other.settings
    fun copySettings(): PhotoEditState = copy(settings = settings?.copy())
    fun repairLegacyNormalX3f(isX3f: Boolean): PhotoEditState {
        val current = settings ?: return this
        val repaired = current.repairLegacyNormalX3f(isX3f)
        return if (repaired == current) this else copy(settings = repaired)
    }
}

class PhotoChangedException : IOException("The original photo changed. Select it again.")
class UnusableEditRecordException(message: String, cause: Throwable? = null) : IOException(message, cause)

sealed interface PhotoEditReadResult {
    data class Usable(val state: PhotoEditState) : PhotoEditReadResult
    data class Unusable(val identity: PhotoIdentity, val error: UnusableEditRecordException) : PhotoEditReadResult

    fun getOrThrow(): PhotoEditState = when (this) {
        is Usable -> state
        is Unusable -> throw error
    }
}

class AdjustmentOperationExpiredException : IllegalStateException("This adjustment operation is no longer current.")
class AdjustmentHistoryOrderException : IllegalStateException("Undo or redo the photo's edits in history order.")
class AdjustmentNotReadyException : IllegalStateException("The current adjustments are not committed")

data class EditStoreChange(val directory: String, val state: PhotoEditState)

class EditStore internal constructor(
    private val directory: File,
    private val replaceFile: (File, File) -> Unit,
    private val onQuarantine: (String, Throwable) -> Unit,
) {
    constructor(
        directory: File,
        replaceFile: (File, File) -> Unit = { from, to -> replaceFileAtomically(from, to) },
    ) : this(directory, replaceFile, defaultOnQuarantine)

    private class UnsupportedFutureStoreException(message: String) : IllegalArgumentException(message)

    @Volatile var lastQuarantinedPath: String? = null
        private set

    private val directoryPath = directory.canonicalPath
    private val processLock = locks.getOrPut(directoryPath) { ReentrantLock() }

    @Volatile private var lastReadableRecords: Map<PhotoIdentity, EditSettings> = emptyMap()
    @Volatile private var lastUnusableRecords: Map<PhotoIdentity, UnusableEditRecordException> = emptyMap()

    private data class Snapshot(
        val records: Map<PhotoIdentity, EditSettings>,
        val unusable: Map<PhotoIdentity, UnusableEditRecordException> = emptyMap(),
        val unknownSlices: Map<PhotoIdentity, JSONObject> = emptyMap(),
        val migrations: Map<PhotoIdentity, String> = emptyMap(),
    ) {
        fun record(identity: PhotoIdentity): PhotoEditState {
            unusable[identity]?.let { throw it }
            return PhotoEditState(identity, records[identity])
        }
    }

    private var cachedSnapshot: Snapshot? = null
    private var cachedNotifySeq: Long? = null

    internal var fileReadCount = 0
        private set

    init {
        if (hasBackedStorage()) {
            withStoreLock(createDirIfMissing = false) {
                read()
            }
        }
    }

    fun load(identity: PhotoIdentity): EditSettings? = try {
        readState(identity, isX3f = false).settings
    } catch (unusable: UnusableEditRecordException) {
        throw unusable
    } catch (_: Exception) {
        lastUnusableRecords[identity]?.let { throw it }
        lastReadableRecords[identity]
    }

    fun readState(identity: PhotoIdentity, isX3f: Boolean): PhotoEditState =
        withStoreLock(createDirIfMissing = false) { read().record(identity).repairLegacyNormalX3f(isX3f) }

    fun repairLegacyNormalX3fOnOpen(identity: PhotoIdentity, isX3f: Boolean): OpenX3fRepairResult {
        if (!isX3f) return OpenX3fRepairResult(readState(identity, isX3f = false))
        return withStoreLock(createDirIfMissing = false) {
            val current = read()
            val raw = current.record(identity)
            val repaired = raw.repairLegacyNormalX3f(isX3f = true)
            if (repaired.sameAs(raw)) {
                OpenX3fRepairResult(raw)
            } else {
                try {
                    OpenX3fRepairResult(commit(current, identity, repaired.settings), repaired = true)
                } catch (error: UnusableEditRecordException) {
                    throw error
                } catch (error: Exception) {
                    OpenX3fRepairResult(repaired, repaired = true, writeError = error)
                }
            }
        }
    }

    fun readStates(identities: Collection<PhotoIdentity>): Map<PhotoIdentity, PhotoEditReadResult> =
        withStoreLock(createDirIfMissing = false) {
            val snapshot = read()
            identities.associateWith { identity ->
                val unusable = snapshot.unusable[identity]
                if (unusable != null) PhotoEditReadResult.Unusable(identity, unusable)
                else PhotoEditReadResult.Usable(snapshot.record(identity))
            }
        }

    fun save(
        identity: PhotoIdentity,
        settings: EditSettings?,
        clearProcessingMigration: Boolean = false,
    ): PhotoEditState = withStoreLock(createDirIfMissing = true) {
        commit(read(), identity, settings, clearProcessingMigration)
    }

    fun reset(identity: PhotoIdentity): PhotoEditState = save(identity, null, clearProcessingMigration = true)

    fun resetToUnmodified(identity: PhotoIdentity): PhotoEditState = withStoreLock(createDirIfMissing = false) {
        val current = read()
        val hasMigration = identity in current.migrations
        if (identity !in current.records && identity !in current.unusable && !hasMigration) {
            return@withStoreLock PhotoEditState(identity, null)
        }
        val dataDir = resolveDataDir()
        val newSeq = runNativeStore(dataDir, runMigration = false) { handle ->
            StoreNative.nativeEditsDelete(
                handle,
                identity.value,
                writeTombstone = false,
                clearMigration = true,
            )
            StoreNative.nativeNotifySequence(handle, StoreNative.DOMAIN_EDITS)
        }
        val records = current.records.toMutableMap().apply { remove(identity) }
        val unusable = current.unusable.toMutableMap().apply { remove(identity) }
        val unknownSlices = current.unknownSlices.toMutableMap().apply { remove(identity) }
        val migrations = current.migrations.toMutableMap().apply { remove(identity) }
        val updated = Snapshot(records, unusable, unknownSlices, migrations)
        cachedSnapshot = updated
        cachedNotifySeq = newSeq
        lastReadableRecords = records.toMap()
        lastUnusableRecords = unusable.toMap()
        val state = updated.record(identity)
        changed.tryEmit(EditStoreChange(directoryPath, state))
        state
    }

    fun listSnapshots(
        identity: PhotoIdentity,
        rendition: EditSnapshotRendition? = null,
    ): EditSnapshotListResult = withStoreLock(createDirIfMissing = false) {
        if (!hasBackedStorage()) {
            return@withStoreLock EditSnapshotListResult(
                photoKey = identity.value,
                renditionFilter = rendition,
            )
        }
        val dataDir = resolveDataDir()
        runNativeSnapshotOp(dataDir, runMigration = true) { handle ->
            val rawJson = StoreNative.nativeEditsSnapshotsList(handle, identity.value, rendition?.wireValue)
            val seq = syncNotifySequenceLocked(handle)
            EditSnapshotListResult.fromJson(rawJson, notifySequence = seq)
        }
    }

    fun createSnapshot(
        identity: PhotoIdentity,
        rendition: EditSnapshotRendition,
        name: String,
        edits: EditSettings,
        clockMillis: Long? = null,
        snapshotId: String? = null,
    ): EditSnapshot = withStoreLock(createDirIfMissing = true) {
        val normalized = EditSnapshot.normalizedName(name)
        if (normalized.isEmpty()) {
            throw EditSnapshotException(EditSnapshotFailure.EMPTY_NAME, "Snapshot name cannot be empty")
        }
        val payloadJson = EditSnapshot.encodeSnapshotPayloadJson(edits, rendition)
        val req = JSONObject()
            .put("photo_key", identity.value)
            .put("rendition", rendition.wireValue)
            .put("name", normalized)
            .put("schema_version", EditSnapshot.CANONICAL_SCHEMA_VERSION)
            .put("payload", JSONObject(payloadJson))
        if (clockMillis != null) {
            req.put("created_at", clockMillis)
            req.put("updated_at", clockMillis)
        }
        if (snapshotId != null) {
            req.put("snapshot_id", snapshotId)
        }
        val dataDir = resolveDataDir()
        runNativeSnapshotOp(dataDir, runMigration = true) { handle ->
            val createdJson = StoreNative.nativeEditsSnapshotsCreate(handle, req.toString())
            syncNotifySequenceLocked(handle)
            EditSnapshot.fromJson(JSONObject(createdJson))
        }
    }

    fun getSnapshot(snapshotId: String): EditSnapshot? = withStoreLock(createDirIfMissing = false) {
        if (snapshotId.isEmpty()) {
            throw EditSnapshotException(EditSnapshotFailure.INVALID_PAYLOAD, "Snapshot ID cannot be empty")
        }
        if (!hasBackedStorage()) return@withStoreLock null
        val dataDir = resolveDataDir()
        runNativeSnapshotOp(dataDir, runMigration = true) { handle ->
            val rawJson = try {
                StoreNative.nativeEditsSnapshotsGet(handle, snapshotId)
            } finally {
                syncNotifySequenceLocked(handle)
            }
            rawJson?.let { EditSnapshot.fromJson(JSONObject(it)) }
        }
    }

    fun renameSnapshot(snapshotId: String, newName: String): EditSnapshot = withStoreLock(createDirIfMissing = false) {
        if (snapshotId.isEmpty()) {
            throw EditSnapshotException(EditSnapshotFailure.INVALID_PAYLOAD, "Snapshot ID cannot be empty")
        }
        val normalized = EditSnapshot.normalizedName(newName)
        if (normalized.isEmpty()) {
            throw EditSnapshotException(EditSnapshotFailure.EMPTY_NAME, "Snapshot name cannot be empty")
        }
        if (!hasBackedStorage()) {
            throw EditSnapshotException(EditSnapshotFailure.NOT_FOUND, "Snapshot not found: $snapshotId")
        }
        val dataDir = resolveDataDir()
        runNativeSnapshotOp(dataDir, runMigration = true) { handle ->
            val rawJson = try {
                StoreNative.nativeEditsSnapshotsRename(handle, snapshotId, normalized)
            } finally {
                syncNotifySequenceLocked(handle)
            }
            EditSnapshot.fromJson(JSONObject(rawJson))
        }
    }

    fun deleteSnapshot(snapshotId: String): Boolean = withStoreLock(createDirIfMissing = false) {
        if (snapshotId.isEmpty()) {
            throw EditSnapshotException(EditSnapshotFailure.INVALID_PAYLOAD, "Snapshot ID cannot be empty")
        }
        if (!hasBackedStorage()) return@withStoreLock false
        val dataDir = resolveDataDir()
        runNativeSnapshotOp(dataDir, runMigration = true) { handle ->
            val deleted = StoreNative.nativeEditsSnapshotsDelete(handle, snapshotId)
            syncNotifySequenceLocked(handle)
            deleted
        }
    }

    fun currentNotifySequence(): Long = withStoreLock(createDirIfMissing = false) {
        if (!hasBackedStorage()) return@withStoreLock 0L
        val dataDir = resolveDataDir()
        runNativeSnapshotOp(dataDir, runMigration = false) { handle ->
            syncNotifySequenceLocked(handle)
        }
    }

    private fun syncNotifySequenceLocked(handle: Long): Long {
        val seq = StoreNative.nativeNotifySequence(handle, StoreNative.DOMAIN_EDITS)
        val prev = cachedNotifySeq
        if (prev != null && prev != seq) {
            cachedSnapshot = null
            cachedNotifySeq = null
        }
        return seq
    }

    private inline fun <T> runNativeSnapshotOp(
        dataDir: File,
        runMigration: Boolean,
        noinline block: (Long) -> T,
    ): T {
        return try {
            runNativeStore(dataDir, runMigration = runMigration, block = block)
        } catch (err: EditSnapshotException) {
            throw err
        } catch (err: StoreNativeException) {
            throw mapSnapshotStoreException(err)
        }
    }

    private fun mapSnapshotStoreException(err: StoreNativeException): EditSnapshotException {
        val msg = err.message.orEmpty()
        val reason = when {
            msg.contains("already exists", ignoreCase = true) -> EditSnapshotFailure.DUPLICATE_NAME
            msg.contains("cannot be empty", ignoreCase = true) ||
                msg.contains("control characters", ignoreCase = true) -> EditSnapshotFailure.EMPTY_NAME
            msg.contains("not found", ignoreCase = true) -> EditSnapshotFailure.NOT_FOUND
            msg.contains("corrupt", ignoreCase = true) ||
                msg.contains("quarantined", ignoreCase = true) -> EditSnapshotFailure.CORRUPT_OR_QUARANTINED
            msg.contains("rendition", ignoreCase = true) -> EditSnapshotFailure.RENDITION_MISMATCH
            err.status == StoreNative.ABI_STATUS_UNSUPPORTED ||
                msg.contains("unsupported", ignoreCase = true) -> EditSnapshotFailure.UNSUPPORTED
            err.status == StoreNative.ABI_STATUS_INVALID_ARGUMENT ||
                msg.contains("payload", ignoreCase = true) ||
                msg.contains("schema_version", ignoreCase = true) ||
                msg.contains("uuidv4", ignoreCase = true) -> EditSnapshotFailure.INVALID_PAYLOAD
            else -> EditSnapshotFailure.STORE_IO
        }
        return EditSnapshotException(reason, msg.ifEmpty { reason.name }, err)
    }

    fun processingMigration(identity: PhotoIdentity): ProcessingMigrationReceipt? =
        withStoreLock(createDirIfMissing = false) {
            val raw = read().migrations[identity] ?: return@withStoreLock null
            runCatching { ProcessingMigrationReceipt.decode(raw) }.getOrNull()
        }

    fun commitProcessingMigration(
        expected: PhotoEditState,
        candidate: EditSettings?,
        quality: ProcessingMigrationQuality,
    ): PhotoEditState = withStoreLock(createDirIfMissing = true) {
        val current = read()
        if (!current.record(expected.identity).sameAs(expected)) throw AdjustmentOperationExpiredException()
        val before = requireNotNull(expected.settings)
        require(before.processing.version in 1..2 && quality.isValid)
        val previous = current.migrations[expected.identity]?.let { raw ->
            runCatching { ProcessingMigrationReceipt.decode(raw) }.getOrNull()
        }
        if (previous?.shouldAttempt(before, before.processing.version) == false) throw AdjustmentOperationExpiredException()
        if (candidate != null) require(candidate.processing == ProcessingIdentity.V3 && quality.passes)
        val nextSettings = (candidate ?: before).canonicalZeros()
        val receipt = ProcessingMigrationReceipt(
            if (candidate == null) ProcessingMigrationStatus.KEPT else ProcessingMigrationStatus.MIGRATED,
            before,
            quality,
        )
        persistEntry(current, expected.identity, nextSettings, receipt, clearProcessingMigration = false)
    }

    fun rollbackProcessingMigration(expected: PhotoEditState, isX3f: Boolean): PhotoEditState =
        withStoreLock(createDirIfMissing = true) {
            val current = read()
            if (!current.record(expected.identity).repairLegacyNormalX3f(isX3f).sameAs(expected)) {
                throw AdjustmentOperationExpiredException()
            }
            val receipt = current.migrations[expected.identity]?.let { raw ->
                runCatching { ProcessingMigrationReceipt.decode(raw) }.getOrNull()
            } ?: throw AdjustmentOperationExpiredException()
            if (receipt.status != ProcessingMigrationStatus.MIGRATED) throw AdjustmentOperationExpiredException()
            val restored = receipt.original.repairLegacyNormalX3f(isX3f)
            persistEntry(
                current,
                expected.identity,
                restored,
                receipt.copy(status = ProcessingMigrationStatus.ROLLED_BACK),
                clearProcessingMigration = false,
            )
        }

    private fun resolveDataDir(): File =
        StoreNativeLayout.resolveDataDir(
            directory = directory,
            canonicalSubdir = "Edits",
            legacySubdir = "edits",
            legacyFileName = "edits.properties",
            dbFileName = "edits.db",
        )

    private fun dataDirWithoutStaging(): File = when (directory.name) {
        "Edits", "edits" -> directory.parentFile ?: directory
        else -> directory
    }

    private fun hasBackedStorage(): Boolean {
        if (directory.exists() && !directory.isDirectory) return true
        val dataDir = dataDirWithoutStaging()
        return File(dataDir, "Edits/edits.db").exists() ||
            File(dataDir, "Edits/edits.properties").exists() ||
            File(directory, "edits.properties").exists() ||
            File(dataDir, "edits/edits.properties").exists()
    }

    private fun <T> withStoreLock(createDirIfMissing: Boolean, action: () -> T): T = processLock.withLock {
        if (directory.exists() && !directory.isDirectory) {
            throw IOException("Edit store path is not a directory")
        }
        if (createDirIfMissing && !directory.exists() && !directory.mkdirs() && !directory.isDirectory) {
            throw IOException("Cannot create edit store directory: ${directory.absolutePath}")
        }
        action()
    }

    private fun commit(
        current: Snapshot,
        identity: PhotoIdentity,
        requested: EditSettings?,
        clearProcessingMigration: Boolean = false,
    ): PhotoEditState {
        current.unusable[identity]?.let { throw it }
        val settings = requested?.canonicalZeros()
        val clearsMigration = clearProcessingMigration && identity in current.migrations
        if (current.records[identity] == settings && !clearsMigration) return current.record(identity)
        return persistEntry(current, identity, settings, migrationReceipt = null, clearProcessingMigration = clearsMigration)
    }

    private fun persistEntry(
        current: Snapshot,
        identity: PhotoIdentity,
        settings: EditSettings?,
        migrationReceipt: ProcessingMigrationReceipt?,
        clearProcessingMigration: Boolean,
    ): PhotoEditState {
        val legacyFile = File(directory, "edits.properties")
        if (legacyFile.isDirectory) {
            throw IOException("Edit store path is a directory: ${legacyFile.absolutePath}")
        }
        val dataDir = resolveDataDir()
        val gateDir = File(dataDir, "Edits").apply { mkdirs() }
        val gateTmp = File.createTempFile(".write-gate-", ".tmp", gateDir)
        val gateDst = File(gateDir, ".write-gate-${Thread.currentThread().id}")
        try {
            val gateProps = java.util.Properties().apply {
                setProperty("format.version", "1")
                if (settings != null) {
                    val encodedId = java.util.Base64.getUrlEncoder().withoutPadding()
                        .encodeToString(identity.value.toByteArray(Charsets.UTF_8))
                    setProperty("record.$encodedId.values", StructuredSettingsCodec.encode(settings, "photo_edit"))
                }
            }
            gateTmp.outputStream().use { gateProps.store(it, null) }
            replaceFile(gateTmp, gateDst)
        } finally {
            gateTmp.delete()
            gateDst.delete()
        }
        val existingUnknown = current.unknownSlices[identity]
        val newSeq = try {
            runNativeStore(dataDir, runMigration = true) { handle ->
                if (settings == null) {
                    StoreNative.nativeEditsDelete(
                        handle,
                        identity.value,
                        writeTombstone = false,
                        clearMigration = clearProcessingMigration,
                    )
                } else {
                    val recordJson = CanonicalStateCodec.encodeRecordJson(settings, existingUnknown)
                    StoreNative.nativeEditsUpsert(handle, identity.value, recordJson)
                    if (migrationReceipt != null) {
                        StoreNative.nativeEditsUpsertMigration(handle, identity.value, migrationReceipt.encode())
                    } else if (clearProcessingMigration) {
                        // Clearing migration alongside a non-null save: store updated migration clearance via delete/upsert.
                        StoreNative.nativeEditsDelete(handle, identity.value, writeTombstone = false, clearMigration = true)
                        StoreNative.nativeEditsUpsert(handle, identity.value, recordJson)
                    }
                }
                StoreNative.nativeNotifySequence(handle, StoreNative.DOMAIN_EDITS)
            }
        } catch (error: Throwable) {
            clearCaches()
            throw if (error is IOException || error is IllegalArgumentException) error else IOException("Cannot save edit store", error)
        }

        val records = current.records.toMutableMap()
        if (settings == null) records.remove(identity) else records[identity] = settings
        val migrations = current.migrations.toMutableMap()
        if (migrationReceipt != null) migrations[identity] = migrationReceipt.encode()
        else if (clearProcessingMigration || settings == null) migrations.remove(identity)

        val updated = current.copy(records = records, migrations = migrations)
        cachedSnapshot = updated
        cachedNotifySeq = newSeq
        lastReadableRecords = records.toMap()
        lastUnusableRecords = updated.unusable.toMap()
        val state = updated.record(identity)
        changed.tryEmit(EditStoreChange(directoryPath, state))
        return state
    }

    private fun clearCaches() {
        cachedSnapshot = null
        cachedNotifySeq = null
        lastReadableRecords = emptyMap()
        lastUnusableRecords = emptyMap()
    }

    private fun read(): Snapshot {
        if (directory.exists() && !directory.isDirectory) throw IOException("Edit store path is not a directory")
        if (!hasBackedStorage()) {
            clearCaches()
            return Snapshot(emptyMap())
        }
        val baseDir = dataDirWithoutStaging()
        val targetEditsDir = File(baseDir, "Edits")
        val dbExistedBefore = File(targetEditsDir, "edits.db").exists()
        val targetPropsExistedBefore = File(targetEditsDir, "edits.properties").exists()
        val dataDir = resolveDataDir()
        val invalidExposureKeys = if (!dbExistedBefore) {
            scanLegacyInvalidExposureModes(dataDir)
        } else {
            emptyMap()
        }
        var migratedOrQuarantined = false
        val summaryCallback: (JSONObject) -> Unit = { summary ->
            val qPath = summary.optString("quarantined_edits", "")
            if (qPath.isNotEmpty()) {
                lastQuarantinedPath = qPath
                migratedOrQuarantined = true
                clearCaches()
                onQuarantine(qPath, IOException("Quarantined corrupt SQLite edits store -> $qPath"))
            } else if (summary.optBoolean("edits_migrated", false)) {
                migratedOrQuarantined = true
            }
        }

        val snapshot = try {
            runNativeStore(dataDir, runMigration = true, onMigrated = summaryCallback) { handle ->
                if (invalidExposureKeys.isNotEmpty() && migratedOrQuarantined) {
                    for ((photoKey, rawMode) in invalidExposureKeys) {
                        val existing = StoreNative.nativeEditsGet(handle, photoKey, includeTombstone = false)
                        if (existing != null) {
                            val entry = JSONObject(existing)
                            val stateObj = entry.optJSONObject("state") ?: continue
                            val unkObj = (entry.optJSONObject("unknown_slices") ?: JSONObject()).apply {
                                put("__invalid_exposure_mode", rawMode)
                            }
                            val patched = JSONObject().put("state", stateObj).put("unknown_slices", unkObj)
                            StoreNative.nativeEditsUpsert(handle, photoKey, patched.toString())
                        }
                    }
                }
                val seq = StoreNative.nativeNotifySequence(handle, StoreNative.DOMAIN_EDITS)
                val cached = cachedSnapshot
                if (!migratedOrQuarantined && cached != null && cachedNotifySeq == seq) {
                    return@runNativeStore cached
                }
                fileReadCount += 1
                val snapshotJson = StoreNative.nativeEditsExportSnapshot(handle)
                val parsed = parseExportedSnapshot(snapshotJson)
                cachedSnapshot = parsed
                cachedNotifySeq = seq
                lastReadableRecords = parsed.records.toMap()
                lastUnusableRecords = parsed.unusable.toMap()
                parsed
            }
        } catch (err: UnsupportedFutureStoreException) {
            if (!dbExistedBefore) {
                if (!targetPropsExistedBefore) File(targetEditsDir, "edits.properties").delete()
                File(targetEditsDir, "edits.db").delete()
                File(targetEditsDir, "edits.db-wal").delete()
                File(targetEditsDir, "edits.db-shm").delete()
            }
            throw err
        } catch (err: StoreNativeException) {
            if (dbExistedBefore) throw err
            if (!targetPropsExistedBefore) File(targetEditsDir, "edits.properties").delete()
            File(targetEditsDir, "edits.db").delete()
            File(targetEditsDir, "edits.db-wal").delete()
            File(targetEditsDir, "edits.db-shm").delete()
            val corruptSource = listOf(
                File(directory, "edits.properties"),
                File(baseDir, "edits/edits.properties"),
                File(targetEditsDir, "edits.properties"),
            ).firstOrNull { it.isFile } ?: throw err
            val archived = File(
                corruptSource.parentFile ?: directory,
                "edits.properties.corrupt-${System.currentTimeMillis()}",
            )
            try {
                java.nio.file.Files.move(
                    corruptSource.toPath(),
                    archived.toPath(),
                    java.nio.file.StandardCopyOption.REPLACE_EXISTING,
                )
            } catch (_: Throwable) {
                throw err
            }
            lastQuarantinedPath = archived.absolutePath
            clearCaches()
            onQuarantine(archived.name, err)
            return Snapshot(emptyMap())
        }
        return snapshot
    }

    private fun parseExportedSnapshot(snapshotJson: String): Snapshot {
        val root = JSONObject(snapshotJson)
        val recordsObj = root.optJSONObject("records")
        val unusableObj = root.optJSONObject("unusable")
        val migObj = root.optJSONObject("processing_migrations")

        val records = linkedMapOf<PhotoIdentity, EditSettings>()
        val unusable = linkedMapOf<PhotoIdentity, UnusableEditRecordException>()
        val unknownSlices = linkedMapOf<PhotoIdentity, JSONObject>()
        val migrations = linkedMapOf<PhotoIdentity, String>()

        if (unusableObj != null) {
            for (photoKey in unusableObj.keys()) {
                val identity = PhotoIdentity(photoKey)
                val rawBlob = unusableObj.optString(photoKey, "")
                val message = if (rawBlob.isNotEmpty()) {
                    "Unusable edit record for $photoKey: $rawBlob"
                } else {
                    "Unusable edit record for $photoKey"
                }
                unusable[identity] = UnusableEditRecordException(message)
            }
        }

        if (recordsObj != null) {
            for (photoKey in recordsObj.keys()) {
                val entry = recordsObj.getJSONObject(photoKey)
                val identity = PhotoIdentity(photoKey)
                val stateObj = entry.optJSONObject("state")
                if (stateObj == null) {
                    unusable[identity] = UnusableEditRecordException("Missing state for $photoKey")
                    continue
                }
                val unkObj = entry.optJSONObject("unknown_slices")
                if (unkObj != null && unkObj.has("__invalid_exposure_mode")) {
                    unusable[identity] = UnusableEditRecordException(
                        "Unsupported exposureMode in $photoKey: ${unkObj.opt("__invalid_exposure_mode")}"
                    )
                    continue
                }
                if (unkObj != null && unkObj.length() > 0) {
                    unknownSlices[identity] = unkObj
                }
                try {
                    records[identity] = CanonicalStateCodec.decodeStateJson(stateObj, tolerateTier1Unknowns = true)
                } catch (error: UnusableEditRecordException) {
                    unusable[identity] = error
                } catch (error: Exception) {
                    unusable[identity] = UnusableEditRecordException(error.message ?: "Unusable edit record", error)
                }
            }
        }

        if (migObj != null) {
            for (key in migObj.keys()) {
                val identity = runCatching { PhotoIdentity(key) }.getOrNull() ?: continue
                val value = migObj.get(key)
                migrations[identity] = when (value) {
                    is JSONObject -> value.toString()
                    else -> value.toString()
                }
            }
        }
        return Snapshot(records, unusable, unknownSlices, migrations)
    }

    private fun <T> runNativeStore(
        dataDir: File,
        runMigration: Boolean,
        onMigrated: ((JSONObject) -> Unit)? = null,
        block: (Long) -> T,
    ): T {
        try {
            return StoreNativeLayout.withStore(dataDir, runMigration, onMigrated, block)
        } catch (err: StoreNativeException) {
            val msg = err.message ?: ""
            if (msg.contains("format.version", ignoreCase = true) ||
                msg.contains("Unsupported", ignoreCase = true)) {
                throw UnsupportedFutureStoreException(msg)
            }
            val propsFile = File(dataDir, "Edits/edits.properties")
            if (propsFile.isFile) {
                val rawText = runCatching { propsFile.readText(Charsets.ISO_8859_1) }.getOrNull().orEmpty()
                if (rawText.lineSequence().any { line ->
                        val t = line.trim()
                        t.startsWith("format.version=") && t != "format.version=1"
                    }) {
                    throw UnsupportedFutureStoreException("Unsupported Android edits.properties format.version")
                }
            }
            throw err
        }
    }

    private fun scanLegacyInvalidExposureModes(dataDir: File): Map<String, Any> {
        val propsFile = File(dataDir, "Edits/edits.properties")
        if (!propsFile.isFile) return emptyMap()
        val props = java.util.Properties()
        try {
            propsFile.inputStream().use { props.load(it) }
        } catch (_: Exception) {
            return emptyMap()
        }
        val invalid = linkedMapOf<String, Any>()
        for (name in props.stringPropertyNames()) {
            if (!name.startsWith("record.") || !name.endsWith(".values")) continue
            val encodedId = name.removePrefix("record.").removeSuffix(".values")
            if (encodedId.isEmpty() || '.' in encodedId) continue
            val value = props.getProperty(name) ?: continue
            val jsonBody = when {
                value.startsWith("v3:") -> value.removePrefix("v3:")
                value.startsWith("v2:") -> value.removePrefix("v2:")
                else -> continue
            }
            val photoKey = runCatching {
                String(java.util.Base64.getUrlDecoder().decode(encodedId), Charsets.UTF_8)
            }.getOrNull()?.takeIf { it.isNotEmpty() } ?: continue
            val rawMode = runCatching {
                JSONObject(jsonBody).optJSONObject("settings")?.opt("exposureMode")
            }.getOrNull() ?: continue
            val valid = when (rawMode) {
                is Number -> rawMode.toDouble() == rawMode.toInt().toDouble() && rawMode.toInt() in 0..2
                is String -> rawMode in setOf("scene", "preview", "sensor", "标准显影", "匹配内嵌预览", "传感器基准")
                else -> false
            }
            if (!valid) {
                invalid[photoKey] = rawMode
            }
        }
        return invalid
    }

    companion object {
        private const val LOG_TAG = "RawLabEdits"
        private val defaultOnQuarantine: (String, Throwable) -> Unit = { name, err ->
            Log.w(LOG_TAG, "Quarantined corrupt edit store -> $name (${err.message ?: err.javaClass.simpleName})")
        }
        private val changed = MutableSharedFlow<EditStoreChange>(extraBufferCapacity = 64, onBufferOverflow = BufferOverflow.DROP_OLDEST)
        val changes = changed.asSharedFlow()
        private val locks = ConcurrentHashMap<String, ReentrantLock>()
    }
}
