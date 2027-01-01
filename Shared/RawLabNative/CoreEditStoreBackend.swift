import CSony2Fuji
import Foundation
import RawLabKit

private func takeBlobData(_ blob: inout sony2fuji_blob) -> Data {
    guard let bytes = blob.data, blob.size_bytes > 0 else { return Data() }
    return Data(bytes: bytes, count: blob.size_bytes)
}

private func storeError(status: sony2fuji_status, store: OpaquePointer?) -> CoreBackendError {
    let msg: String
    if let store, let cStr = sony2fuji_store_last_error(store) {
        let s = String(cString: cStr)
        msg = s.isEmpty ? String(cString: sony2fuji_status_message(status)) : s
    } else {
        msg = String(cString: sony2fuji_status_message(status))
    }
    return CoreBackendError(status: Int32(status.rawValue), reason: "store", message: msg)
}

private final class NativeBackfillCancelBox {
    let predicate: () -> Bool
    init(_ predicate: @escaping () -> Bool) { self.predicate = predicate }
}

private func nativeBackfillCancelTrampoline(_ ctx: UnsafeMutableRawPointer?) -> Int32 {
    guard let ctx else { return 0 }
    let box = Unmanaged<NativeBackfillCancelBox>.fromOpaque(ctx).takeUnretainedValue()
    return box.predicate() ? 1 : 0
}

private func withOptionalCString<R>(_ value: String?, _ body: (UnsafePointer<CChar>?) throws -> R) rethrows -> R {
    if let value {
        return try value.withCString { try body($0) }
    }
    return try body(nil)
}

private final class NativeEditStoreInstance: CoreEditStoreInstance {
    private let store: OpaquePointer
    private let lock = NSLock()

    init(dataDir: URL, isMac: Bool) throws {
        var handle: OpaquePointer?
        let platform = isMac ? SONY2FUJI_STORE_PLATFORM_MACOS : SONY2FUJI_STORE_PLATFORM_IOS
        let status = dataDir.path.withCString { sony2fuji_store_open($0, platform, &handle) }
        guard status == SONY2FUJI_STATUS_OK, let handle else {
            throw CoreBackendError(
                status: Int32(status.rawValue),
                reason: "store_open",
                message: String(cString: sony2fuji_status_message(status))
            )
        }
        self.store = handle
        _ = try listEdits()
    }

    deinit {
        sony2fuji_store_close(store)
    }

    func notifySequence() throws -> UInt64 {
        lock.lock(); defer { lock.unlock() }
        var seq: UInt64 = 0
        let status = sony2fuji_store_notify_sequence(store, 0, &seq)
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        return seq
    }

    private func parseEditEntry(from obj: [String: Any], fallbackPhotoKey: String) throws -> CoreEditStoreEntry {
        let identityObj = obj["identity"] ?? [String: Any]()
        let stateObj = obj["state"] ?? [String: Any]()
        let unknownObj = obj["unknown_slices"] ?? [String: Any]()
        let identityData = try JSONSerialization.data(withJSONObject: identityObj, options: [.sortedKeys])
        let stateData = try JSONSerialization.data(withJSONObject: stateObj, options: [.sortedKeys])
        let unknownData = try JSONSerialization.data(withJSONObject: unknownObj, options: [.sortedKeys])
        let sourceKind = (obj["source_kind"] as? String).flatMap(EditSourceKind.init(rawValue:)) ?? .user
        let sourceNote = obj["source_note"] as? String ?? ""
        let sourceTimestampMs = (obj["source_timestamp_ms"] as? NSNumber)?.int64Value ?? 0
        return CoreEditStoreEntry(
            photoKey: obj["photo_key"] as? String ?? fallbackPhotoKey,
            platformKind: obj["platform_kind"] as? String ?? "",
            identityJSON: identityData,
            stateJSON: stateData,
            unknownSlicesJSON: unknownData,
            rawUnusableBlob: obj["raw_unusable_blob"] as? String ?? "",
            isUnusable: obj["is_unusable"] as? Bool ?? false,
            deletedTombstone: obj["deleted_tombstone"] as? Bool ?? false,
            updatedAtMs: (obj["updated_at_ms"] as? NSNumber)?.int64Value ?? 0,
            provenance: EditProvenance(
                sourceKind: sourceKind,
                sourceNote: sourceNote,
                sourceTimestampMs: sourceTimestampMs
            )
        )
    }

    private func parseResolveResult(from data: Data, fallbackPhotoKey: String) throws -> CoreEditResolveResult {
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue),
                reason: "corrupt",
                message: "Invalid edit resolve JSON"
            )
        }
        let resolutionRaw = obj["resolution"] as? String ?? "none"
        let resolution = CoreEditResolutionKind(rawValue: resolutionRaw) ?? .none
        let found = obj["found"] as? Bool ?? false
        let matchedFromKey = obj["matched_from_key"] as? String ?? ""
        let copiedSnapshotCount = (obj["copied_snapshot_count"] as? NSNumber)?.intValue ?? 0
        let currentFingerprint = obj["current_fingerprint"] as? String ?? ""
        let record: CoreEditStoreEntry?
        if let recObj = obj["record"] as? [String: Any] {
            record = try parseEditEntry(from: recObj, fallbackPhotoKey: fallbackPhotoKey)
        } else {
            record = nil
        }
        let previousRecord: CoreEditStoreEntry?
        if let prevObj = obj["previous_record"] as? [String: Any] {
            previousRecord = try parseEditEntry(from: prevObj, fallbackPhotoKey: fallbackPhotoKey)
        } else {
            previousRecord = nil
        }
        return CoreEditResolveResult(
            resolution: resolution,
            found: found,
            matchedFromKey: matchedFromKey,
            copiedSnapshotCount: copiedSnapshotCount,
            record: record,
            previousRecord: previousRecord,
            currentFingerprint: currentFingerprint
        )
    }

    func getEdit(photoKey: String, includeTombstone: Bool) throws -> CoreEditStoreEntry? {
        lock.lock(); defer { lock.unlock() }
        var found: Int32 = 0
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = photoKey.withCString { keyPtr in
            sony2fuji_edits_get(store, keyPtr, includeTombstone ? 1 : 0, &found, &blob)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        guard found != 0 else { return nil }
        let data = takeBlobData(&blob)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue), reason: "corrupt", message: "Invalid edit entry JSON")
        }
        return try parseEditEntry(from: obj, fallbackPhotoKey: photoKey)
    }

    func upsertEdit(photoKey: String, recordJSON: String) throws {
        lock.lock(); defer { lock.unlock() }
        let status = photoKey.withCString { keyPtr in
            recordJSON.withCString { jsonPtr in
                sony2fuji_edits_upsert(store, keyPtr, jsonPtr)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
    }

    func deleteEdit(photoKey: String, writeTombstone: Bool, clearMigration: Bool) throws {
        lock.lock(); defer { lock.unlock() }
        let status = photoKey.withCString { keyPtr in
            sony2fuji_edits_delete(store, keyPtr, writeTombstone ? 1 : 0, clearMigration ? 1 : 0)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
    }

    func listEdits() throws -> CoreEditStoreList {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = sony2fuji_edits_list(store, &blob)
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue), reason: "corrupt", message: "Invalid edit list JSON")
        }
        return CoreEditStoreList(
            keys: obj["keys"] as? [String] ?? [],
            deleted: obj["deleted"] as? [String] ?? [],
            unusable: obj["unusable"] as? [String] ?? []
        )
    }

    func exportSnapshot() throws -> Data {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = sony2fuji_edits_export_snapshot(store, &blob)
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        return takeBlobData(&blob)
    }

    func getMigration(photoKey: String) throws -> Data? {
        lock.lock(); defer { lock.unlock() }
        var found: Int32 = 0
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = photoKey.withCString { keyPtr in
            sony2fuji_edits_get_migration(store, keyPtr, &found, &blob)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        guard found != 0 else { return nil }
        return takeBlobData(&blob)
    }

    func upsertMigration(photoKey: String, migrationJSON: String) throws {
        lock.lock(); defer { lock.unlock() }
        let status = photoKey.withCString { keyPtr in
            migrationJSON.withCString { migPtr in
                sony2fuji_edits_upsert_migration(store, keyPtr, migPtr)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
    }

    private func parseSnapshotRecord(from obj: [String: Any]) throws -> CoreEditSnapshotRecord {
        guard let snapshotID = obj["snapshot_id"] as? String,
              let photoKey = obj["photo_key"] as? String,
              let rendition = obj["rendition"] as? String,
              let name = obj["name"] as? String,
              let payloadObj = obj["payload"] as? [String: Any] else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue),
                reason: "corrupt",
                message: "Invalid edit snapshot JSON"
            )
        }
        let schemaVersion = (obj["schema_version"] as? NSNumber)?.intValue ?? 23
        let createdAtMs = (obj["created_at"] as? NSNumber)?.int64Value ?? 0
        let updatedAtMs = (obj["updated_at"] as? NSNumber)?.int64Value ?? createdAtMs
        let payloadData = try JSONSerialization.data(withJSONObject: payloadObj, options: [.sortedKeys])
        return CoreEditSnapshotRecord(
            snapshotID: snapshotID,
            photoKey: photoKey,
            rendition: rendition,
            name: name,
            schemaVersion: schemaVersion,
            payloadJSON: payloadData,
            createdAtMs: createdAtMs,
            updatedAtMs: updatedAtMs
        )
    }

    func listSnapshots(photoKey: String, rendition: String) throws -> CoreEditSnapshotList {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = photoKey.withCString { keyPtr in
            rendition.withCString { rendPtr in
                sony2fuji_edits_snapshots_list(store, keyPtr, rendPtr, &blob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue),
                reason: "corrupt",
                message: "Invalid edit snapshot list JSON"
            )
        }
        let rawSnapshots = obj["snapshots"] as? [[String: Any]] ?? []
        let snapshots = try rawSnapshots.map { try parseSnapshotRecord(from: $0) }
        let rawQuarantined = obj["quarantined"] as? [[String: Any]] ?? []
        let quarantined = rawQuarantined.map { item in
            CoreQuarantinedSnapshot(
                snapshotID: item["snapshot_id"] as? String ?? "",
                photoKey: item["photo_key"] as? String ?? photoKey,
                rendition: item["rendition"] as? String ?? "",
                name: item["name"] as? String ?? "",
                reason: item["reason"] as? String ?? "",
                rawUnusableBlob: item["raw_unusable_blob"] as? String ?? ""
            )
        }
        return CoreEditSnapshotList(
            schemaVersion: (obj["schema_version"] as? NSNumber)?.intValue ?? 2,
            photoKey: obj["photo_key"] as? String ?? photoKey,
            rendition: obj["rendition"] as? String,
            snapshots: snapshots,
            quarantined: quarantined
        )
    }

    func createSnapshot(requestJSON: String) throws -> CoreEditSnapshotRecord {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = requestJSON.withCString { reqPtr in
            sony2fuji_edits_snapshots_create(store, reqPtr, &blob)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue),
                reason: "corrupt",
                message: "Invalid created edit snapshot JSON"
            )
        }
        return try parseSnapshotRecord(from: obj)
    }

    func getSnapshot(snapshotID: String) throws -> CoreEditSnapshotRecord? {
        lock.lock(); defer { lock.unlock() }
        var found: Int32 = 0
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = snapshotID.withCString { idPtr in
            sony2fuji_edits_snapshots_get(store, idPtr, &found, &blob)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        guard found != 0 else { return nil }
        let data = takeBlobData(&blob)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue),
                reason: "corrupt",
                message: "Invalid edit snapshot JSON"
            )
        }
        return try parseSnapshotRecord(from: obj)
    }

    func renameSnapshot(snapshotID: String, newName: String) throws -> CoreEditSnapshotRecord {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = snapshotID.withCString { idPtr in
            newName.withCString { namePtr in
                sony2fuji_edits_snapshots_rename(store, idPtr, namePtr, &blob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue),
                reason: "corrupt",
                message: "Invalid renamed edit snapshot JSON"
            )
        }
        return try parseSnapshotRecord(from: obj)
    }

    func deleteSnapshot(snapshotID: String) throws -> Bool {
        lock.lock(); defer { lock.unlock() }
        var deleted: Int32 = 0
        let status = snapshotID.withCString { idPtr in
            sony2fuji_edits_snapshots_delete(store, idPtr, &deleted)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        return deleted != 0
    }

    func backupIfDue() throws -> CoreEditStoreBackupResult? {
        // 备份由核心另开只读连接完成，不拿 self.lock，避免阻塞正常保存。
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = sony2fuji_store_backup_if_due(store, &blob)
        guard status == SONY2FUJI_STATUS_OK else {
            throw CoreBackendError(
                status: Int32(status.rawValue),
                reason: "store_backup",
                message: String(cString: sony2fuji_status_message(status))
            )
        }
        let data = takeBlobData(&blob)
        guard !data.isEmpty,
              let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return nil
        }
        func parseDomain(_ raw: Any?) -> CoreEditStoreBackupDomainResult {
            let dict = raw as? [String: Any] ?? [:]
            return CoreEditStoreBackupDomainResult(
                status: dict["status"] as? String ?? "failed",
                date: dict["date"] as? String ?? "",
                path: dict["path"] as? String ?? "",
                error: dict["error"] as? String ?? ""
            )
        }
        return CoreEditStoreBackupResult(
            edits: parseDomain(obj["edits"]),
            presets: parseDomain(obj["presets"])
        )
    }

    func takeRecoveryNotice() throws -> CoreEditStoreRecoveryNotice? {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = sony2fuji_store_take_recovery_notice(store, &blob)
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        guard !data.isEmpty,
              let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return nil
        }
        return CoreEditStoreRecoveryNotice(
            recoveredFromBackup: obj["recovered_from_backup"] as? Bool ?? false,
            backupDate: obj["backup_date"] as? String ?? "",
            quarantinedFile: obj["quarantined_file"] as? String ?? ""
        )
    }

    func resolveEdit(
        photoKey: String,
        currentIdentityJSON: String?,
        allowCloudDownload: Bool
    ) throws -> CoreEditResolveResult? {
        // 核心内部自带互斥与锁外读盘，此处不拿 self.lock，避免慢盘读图阻塞正常保存。
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = photoKey.withCString { keyPtr in
            withOptionalCString(currentIdentityJSON) { idPtr in
                sony2fuji_edits_resolve(store, keyPtr, idPtr, allowCloudDownload ? 1 : 0, &blob)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        return try parseResolveResult(from: data, fallbackPhotoKey: photoKey)
    }

    func resolveEditDecision(
        photoKey: String,
        currentIdentityJSON: String?,
        currentFingerprint: String?,
        adoptPrevious: Bool
    ) throws -> CoreEditResolveResult? {
        // 核心内部自带锁，不拿 self.lock。
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = photoKey.withCString { keyPtr in
            withOptionalCString(currentIdentityJSON) { idPtr in
                withOptionalCString(currentFingerprint) { fpPtr in
                    sony2fuji_edits_resolve_decision(store, keyPtr, idPtr, fpPtr, adoptPrevious ? 1 : 0, &blob)
                }
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        return try parseResolveResult(from: data, fallbackPhotoKey: photoKey)
    }

    func listEditIndex() throws -> CoreEditIndexList? {
        // 核心内部自带锁，不拿 self.lock。
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = sony2fuji_edits_list_index(store, &blob)
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue),
                reason: "corrupt",
                message: "Invalid edit index JSON"
            )
        }
        let rawEntries = obj["entries"] as? [[String: Any]] ?? []
        let entries = rawEntries.map { item in
            CoreEditIndexEntry(
                photoKey: item["photo_key"] as? String ?? "",
                lookupKey: item["lookup_key"] as? String ?? "",
                fileSize: (item["file_size"] as? NSNumber)?.uint64Value ?? 0,
                mtimeNs: (item["mtime_ns"] as? NSNumber)?.int64Value ?? 0,
                hasEdit: item["has_edit"] as? Bool ?? false,
                hasSnapshots: item["has_snapshots"] as? Bool ?? false
            )
        }
        let rawSizes = obj["candidate_sizes"] as? [NSNumber] ?? []
        let candidateSizes = rawSizes.map(\.uint64Value)
        return CoreEditIndexList(entries: entries, candidateSizes: candidateSizes)
    }

    func backfillStep(
        maxItems: UInt32,
        shouldCancel: (() -> Bool)?
    ) throws -> CoreEditBackfillStepResult? {
        // 后台补算在核心锁外读照片，此处不拿 self.lock，避免阻塞前台保存。
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status: sony2fuji_status
        if let shouldCancel {
            let box = NativeBackfillCancelBox(shouldCancel)
            status = withExtendedLifetime(box) {
                let rawCtx = Unmanaged.passUnretained(box).toOpaque()
                return sony2fuji_edits_backfill_step(store, maxItems, nativeBackfillCancelTrampoline, rawCtx, &blob)
            }
        } else {
            status = sony2fuji_edits_backfill_step(store, maxItems, nil, nil, &blob)
        }
        if status == SONY2FUJI_STATUS_CANCELLED {
            throw CoreBackendError(
                status: Int32(status.rawValue),
                reason: "cancelled",
                message: String(cString: sony2fuji_status_message(status))
            )
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        let data = takeBlobData(&blob)
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw CoreBackendError(
                status: Int32(SONY2FUJI_STATUS_IO_ERROR.rawValue),
                reason: "corrupt",
                message: "Invalid backfill step JSON"
            )
        }
        return CoreEditBackfillStepResult(
            processed: (obj["processed"] as? NSNumber)?.intValue ?? 0,
            updated: (obj["updated"] as? NSNumber)?.intValue ?? 0,
            skippedMissing: (obj["skipped_missing"] as? NSNumber)?.intValue ?? 0,
            skippedCloudOnly: (obj["skipped_cloud_only"] as? NSNumber)?.intValue ?? 0,
            remainingEstimate: (obj["remaining_estimate"] as? NSNumber)?.intValue ?? 0,
            doneForSession: obj["done_for_session"] as? Bool ?? true
        )
    }
}

private final class NativePresetStoreInstance: CorePresetStoreInstance {
    private let store: OpaquePointer
    private let lock = NSLock()

    init(dataDir: URL) throws {
        var handle: OpaquePointer?
        #if os(macOS)
        let platform = SONY2FUJI_STORE_PLATFORM_MACOS
        #elseif os(iOS)
        let platform = SONY2FUJI_STORE_PLATFORM_IOS
        #else
        let platform = SONY2FUJI_STORE_PLATFORM_MACOS
        #endif
        let status = dataDir.path.withCString { sony2fuji_store_open($0, platform, &handle) }
        guard status == SONY2FUJI_STATUS_OK, let handle else {
            throw CoreBackendError(
                status: Int32(status.rawValue),
                reason: "store_open",
                message: String(cString: sony2fuji_status_message(status))
            )
        }
        self.store = handle
        _ = try listPresets()
    }

    deinit {
        sony2fuji_store_close(store)
    }

    func notifySequence() throws -> UInt64 {
        lock.lock(); defer { lock.unlock() }
        var seq: UInt64 = 0
        let status = sony2fuji_store_notify_sequence(store, 1, &seq)
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        return seq
    }

    func upsertPreset(requestJSON: String) throws -> Data {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = requestJSON.withCString { reqPtr in
            sony2fuji_presets_upsert(store, reqPtr, &blob)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        return takeBlobData(&blob)
    }

    func getPreset(id: String) throws -> Data? {
        lock.lock(); defer { lock.unlock() }
        var found: Int32 = 0
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = id.withCString { idPtr in
            sony2fuji_presets_get(store, idPtr, 0, &found, &blob)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        guard found != 0 else { return nil }
        return takeBlobData(&blob)
    }

    func listPresets() throws -> Data {
        lock.lock(); defer { lock.unlock() }
        var blob = sony2fuji_blob()
        defer { sony2fuji_release_blob(&blob) }
        let status = sony2fuji_presets_list(store, &blob)
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        return takeBlobData(&blob)
    }

    func deletePreset(id: String, retireID: Bool) throws -> Bool {
        lock.lock(); defer { lock.unlock() }
        var deleted: Int32 = 0
        let status = id.withCString { idPtr in
            sony2fuji_presets_delete(store, idPtr, retireID ? 1 : 0, &deleted)
        }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
        return deleted != 0
    }

    func retirePresetID(_ id: String) throws {
        lock.lock(); defer { lock.unlock() }
        let status = id.withCString { sony2fuji_presets_retire(store, $0) }
        guard status == SONY2FUJI_STATUS_OK else { throw storeError(status: status, store: store) }
    }
}

final class CoreEditStoreFactoryImpl: CoreEditStoreFactory {
    func open(directory: URL, isMac: Bool) throws -> CoreEditStoreInstance? {
        let resolved = directory.standardizedFileURL.resolvingSymlinksInPath()
        guard resolved.lastPathComponent == "Edits" else { return nil }
        return try NativeEditStoreInstance(dataDir: resolved.deletingLastPathComponent(), isMac: isMac)
    }
}

final class CorePresetStoreFactoryImpl: CorePresetStoreFactory {
    func open(directory: URL) throws -> CorePresetStoreInstance? {
        let resolved = directory.standardizedFileURL.resolvingSymlinksInPath()
        guard resolved.lastPathComponent == "Presets" else { return nil }
        return try NativePresetStoreInstance(dataDir: resolved.deletingLastPathComponent())
    }
}
