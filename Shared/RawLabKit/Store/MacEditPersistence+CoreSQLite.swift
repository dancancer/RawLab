import Foundation

extension MacEditPersistence {

    func runCustomWriteHook() throws {
        guard let customWriteHook else { return }
        let probeURL = directory.appendingPathComponent(".sqlite-write-hook.tmp")
        defer { try? FileManager.default.removeItem(at: probeURL) }
        try customWriteHook(Data(), probeURL)
    }

    func recordCoreWriteFingerprint(_ sqlStore: CoreEditStoreInstance, triggerDailyBackup: Bool = true) {
        let seq = try? sqlStore.notifySequence()
        let notifyURL = directory.appendingPathComponent(".edits.notify")
        let resolvedNotify = notifyURL.resolvingSymlinksInPath().standardizedFileURL.path
        let notifyFP = FileStatFingerprint(resolvedPath: resolvedNotify)
        let editsFP = FileStatFingerprint(resolvedPath: directory.appendingPathComponent("edits.json").resolvingSymlinksInPath().standardizedFileURL.path)
        writeFingerprintLock.lock()
        let prevSeq = _lastCoreWriteNotifySequence
        if let prevSeq, let seq {
            _lastCoreWriteNotifySequence = max(prevSeq, seq)
        } else {
            _lastCoreWriteNotifySequence = seq
        }
        _lastCoreWriteFingerprint = notifyFP ?? editsFP
        writeFingerprintLock.unlock()
        if triggerDailyBackup {
            if let prevSeq, let seq, seq > prevSeq + 1 {
                notifyPossibleRecovery()
            }
            notifySuccessfulSaveForDailyBackup(sqlStore)
            notifySuccessfulWriteForPhotoIdentityBackfill()
        }
    }

    func rawCoreSnapshot(identity: OriginalFileIdentity, sqlStore: CoreEditStoreInstance) throws -> MacPhotoEditRecord {
        guard let entry = try sqlStore.getEdit(photoKey: identity.path, includeTombstone: false) else {
            return MacPhotoEditRecord(identity: identity, state: nil)
        }
        if entry.isUnusable {
            let record = try Self.parseRecord(Data(entry.rawUnusableBlob.utf8))
            return MacPhotoEditRecord(identity: identity, state: record.identity.matchesSameFile(as: identity) ? record.state : nil)
        }
        let idObj = try JSONSerialization.jsonObject(with: entry.identityJSON)
        let stateObj = try JSONSerialization.jsonObject(with: entry.stateJSON)
        let combined = try JSONSerialization.data(withJSONObject: ["identity": idObj, "state": stateObj], options: [])
        let record = try Self.parseRecord(combined)
        return MacPhotoEditRecord(identity: identity, state: record.identity.matchesSameFile(as: identity) ? record.state : nil)
    }

    func coreSnapshot(identity: OriginalFileIdentity, sqlStore: CoreEditStoreInstance) throws -> MacPhotoEditRecord {
        try rawCoreSnapshot(identity: identity, sqlStore: sqlStore).repairingLegacyNormalX3f().record
    }

    func upsertCoreRecord(
        identity: OriginalFileIdentity,
        state: PhotoEditState,
        sqlStore: CoreEditStoreInstance,
        provenance: EditProvenance? = nil
    ) throws {
        let encoded = try Self.encodeCanonicalRecord(identity, state: state)
        var payload = (try JSONSerialization.jsonObject(with: encoded) as? [String: Any]) ?? [:]
        let existing = try sqlStore.getEdit(photoKey: identity.path, includeTombstone: false)
        if let existing,
           let unk = try? JSONSerialization.jsonObject(with: existing.unknownSlicesJSON) as? [String: Any],
           !unk.isEmpty {
            payload["unknown_slices"] = unk
        }
        let nowMs = Int64(Date().timeIntervalSince1970 * 1000.0)
        for (k, v) in try EditRecordCodec.provenanceDictionary(provenance, preserving: existing, fallbackTimestampMs: nowMs) {
            payload[k] = v
        }
        let jsonData = try JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys])
        try sqlStore.upsertEdit(photoKey: identity.path, recordJSON: String(decoding: jsonData, as: UTF8.self))
    }

    func createOrReusePreAgentSnapshotLocked(
        photoKey: String,
        preEditState: PhotoEditState?,
        options: PreAgentAutoSnapshotOptions,
        sqlStore: CoreEditStoreInstance
    ) throws -> EditSnapshotEntry {
        let rendition = options.rendition ?? ((preEditState?.settings.hdr?.mode == .hdr) ? .hdr : .sdr)
        if let sessionID = options.sessionID {
            let trimmed = sessionID.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty else {
                throw EditSnapshotError.storeError("snapshot_session_id must not be empty")
            }
            let sessionKey = "\(trimmed)|\(rendition.rawValue)|\(photoKey)"
            if let existingID = autoSnapshotSessionBaselines[sessionKey],
               let existingRec = try? sqlStore.getSnapshot(snapshotID: existingID),
               let entry = EditSnapshotEntry(coreRecord: existingRec) {
                return entry
            }
            let created = try createAutoSnapshotRecordLocked(
                photoKey: photoKey,
                rendition: rendition,
                preEditState: preEditState,
                requestedName: options.snapshotName,
                sqlStore: sqlStore
            )
            autoSnapshotSessionBaselines[sessionKey] = created.snapshotID
            return created
        }
        return try createAutoSnapshotRecordLocked(
            photoKey: photoKey,
            rendition: rendition,
            preEditState: preEditState,
            requestedName: options.snapshotName,
            sqlStore: sqlStore
        )
    }

    /// 没有编辑记录的照片在编辑器里的起点，供“改动前”快照使用。
    private static func neverEditedState(photoKey: String) throws -> PhotoEditState {
        let url = URL(fileURLWithPath: photoKey)
        let settings = try Adjustments.sourceDefaults(for: url, isRaw: !PhotoInputClassification.isRasterInput(url),
                                                      sourceIsHDR: false, x3fDefaultMode: { _ in .normal })
        return PhotoEditState(settings: settings, filmID: "")
    }

    func createAutoSnapshotRecordLocked(
        photoKey: String,
        rendition: EditSnapshotRendition,
        preEditState: PhotoEditState?,
        requestedName: String?,
        sqlStore: CoreEditStoreInstance
    ) throws -> EditSnapshotEntry {
        let baselineState = try preEditState ?? Self.neverEditedState(photoKey: photoKey)
        let payloadData = try EditSnapshotEntry.encodeCanonicalPayload(baselineState, rendition: rendition)
        let chosenName: String
        if let requestedName {
            chosenName = requestedName
        } else {
            let existingNames = Set((try sqlStore.listSnapshots(photoKey: photoKey, rendition: rendition.rawValue)).snapshots.map(\.name))
            var candidate = "Before agent edit"
            var suffix = 2
            while existingNames.contains(candidate) {
                candidate = "Before agent edit (\(suffix))"
                suffix += 1
            }
            chosenName = candidate
        }
        let requestJSON = try EditRecordCodec.encodeSnapshotCreateRequest(
            photoKey: photoKey,
            rendition: rendition,
            name: chosenName,
            schemaVersion: EditSnapshotEntry.recommendedSchemaVersion(for: baselineState, rendition: rendition, defaultVersion: 25),
            payloadData: payloadData
        )
        do {
            let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
            guard let entry = EditSnapshotEntry(coreRecord: created) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }


    public func listSnapshots(for photoKey: String, rendition: EditSnapshotRendition) throws -> EditSnapshotListResult {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let seqBefore = try? sqlStore.notifySequence()
        do {
            let list = try sqlStore.listSnapshots(photoKey: photoKey, rendition: rendition.rawValue)
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore)
            }
            return EditSnapshotListResult(coreList: list)
        } catch {
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore)
            }
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func createSnapshot(
        for photoKey: String,
        rendition: EditSnapshotRendition,
        name: String,
        schemaVersion: Int = 23,
        payloadData: Data
    ) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let requestJSON = try EditRecordCodec.encodeSnapshotCreateRequest(
            photoKey: photoKey,
            rendition: rendition,
            name: name,
            schemaVersion: schemaVersion,
            payloadData: payloadData
        )
        return try core.performSync {
            try core.withWriteLock {
                do {
                    try runCustomWriteHook()
                    let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
                    recordCoreWriteFingerprint(sqlStore)
                    guard let entry = EditSnapshotEntry(coreRecord: created) else {
                        throw EditSnapshotError.invalidPayload("")
                    }
                    return entry
                } catch {
                    throw EditRecordCodec.mapSnapshotError(error)
                }
            }
        }
    }

    public func getSnapshot(id: String) throws -> EditSnapshotEntry? {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let seqBefore = try? sqlStore.notifySequence()
        do {
            let record = try sqlStore.getSnapshot(snapshotID: id)
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore)
            }
            guard let record else { return nil }
            guard let entry = EditSnapshotEntry(coreRecord: record) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore)
            }
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func renameSnapshot(id: String, newName: String) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        guard !newName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            throw EditSnapshotError.emptyName
        }
        return try core.performSync {
            try core.withWriteLock {
                let seqBefore = try? sqlStore.notifySequence()
                do {
                    try runCustomWriteHook()
                    let updated = try sqlStore.renameSnapshot(snapshotID: id, newName: newName)
                    recordCoreWriteFingerprint(sqlStore)
                    guard let entry = EditSnapshotEntry(coreRecord: updated) else {
                        throw EditSnapshotError.invalidPayload("")
                    }
                    return entry
                } catch {
                    let seqAfter = try? sqlStore.notifySequence()
                    if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                        recordCoreWriteFingerprint(sqlStore)
                    }
                    throw EditRecordCodec.mapSnapshotError(error)
                }
            }
        }
    }

    @discardableResult
    public func deleteSnapshot(id: String) throws -> Bool {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        return try core.performSync {
            try core.withWriteLock {
                let seqBefore = try? sqlStore.notifySequence()
                do {
                    try runCustomWriteHook()
                    let deleted = try sqlStore.deleteSnapshot(snapshotID: id)
                    let seqAfter = try? sqlStore.notifySequence()
                    if deleted || (seqAfter != nil && (seqBefore == nil || seqAfter! > seqBefore!)) {
                        recordCoreWriteFingerprint(sqlStore)
                    }
                    return deleted
                } catch {
                    throw EditRecordCodec.mapSnapshotError(error)
                }
            }
        }
    }
}

public final class MacResourceDigestCache: @unchecked Sendable {
    public static let defaultMaximumEntries = 128
    public static let shared = MacResourceDigestCache()
    public struct Result { public let identity: OriginalFileIdentity; public let digest: Data; public init(identity: OriginalFileIdentity, digest: Data) { self.identity = identity; self.digest = digest } }
    private let backingCache: FileDigestCache
    public var rawDigestCache: FileDigestCache { backingCache }
    public var maximumEntries: Int { backingCache.maximumEntries }
    public init(maximumEntries: Int = MacResourceDigestCache.defaultMaximumEntries) { self.backingCache = FileDigestCache(maximumEntries: max(1, maximumEntries)) }
    public var entryCount: Int { backingCache.entryCount }
    public var sha256Count: Int { backingCache.digestComputeCount }
    public func invalidate(url: URL) { backingCache.invalidate(for: url) }
    public func fingerprintDigest(for url: URL, maxBytes: Int? = nil, onHash: (() -> Void)? = nil, readData: ((URL) throws -> Data)? = nil) throws -> Result {
        let r = try backingCache.digestAndFingerprint(for: url, maximumBytes: maxBytes, returnOnUnstableThirdAttempt: true, onHash: onHash, readData: readData)
        return Result(identity: r.identity, digest: r.digest)
    }
}
