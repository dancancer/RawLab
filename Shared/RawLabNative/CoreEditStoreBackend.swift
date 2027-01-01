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
            photoKey: obj["photo_key"] as? String ?? photoKey,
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
