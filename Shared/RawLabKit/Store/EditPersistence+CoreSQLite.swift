import Foundation

extension EditPersistence {

    func runCustomWriteHook() throws {
        guard let customWriteHook else { return }
        let probeURL = directory.appendingPathComponent(".sqlite-write-hook.tmp")
        defer { try? FileManager.default.removeItem(at: probeURL) }
        try customWriteHook(Data(), probeURL)
    }

    func resolveCoreEntry(_ identity: PhotoIdentity, sqlStore: CoreEditStoreInstance) throws -> (resolvedKey: String, entry: CoreEditStoreEntry?, isDeleted: Bool) {
        if let direct = try sqlStore.getEdit(photoKey: identity.editKey, includeTombstone: true) {
            return direct.deletedTombstone
                ? (identity.editKey, nil, true)
                : (identity.editKey, direct, false)
        }
        if identity.resourceIdentifier != nil {
            if let keyTomb = try sqlStore.getEdit(photoKey: identity.key, includeTombstone: true), keyTomb.deletedTombstone {
                return (identity.key, nil, true)
            }
            for content in [identity.contentIdentifier, identity.legacyContentIdentifier].compactMap({ $0 }) {
                let ck = PhotoIdentity(contentIdentifier: content).key
                if let contentEntry = try sqlStore.getEdit(photoKey: ck, includeTombstone: true) {
                    return contentEntry.deletedTombstone ? (ck, nil, true) : (ck, contentEntry, false)
                }
            }
        }
        return (identity.editKey, nil, false)
    }

    func decodeCoreState(_ entry: CoreEditStoreEntry?) throws -> PhotoEditState? {
        guard let entry else { return nil }
        if entry.isUnusable {
            return try Self.parseState(Data(entry.rawUnusableBlob.utf8))
        }
        return try Self.parseState(entry.stateJSON)
    }

    func coreRecord(_ identity: PhotoIdentity, sqlStore: CoreEditStoreInstance) throws -> PhotoEditRecord {
        let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
        return PhotoEditRecord(identity: identity, state: try decodeCoreState(resolved.entry))
    }

    func unverifiedAssetEditCore(for identity: PhotoIdentity, sqlStore: CoreEditStoreInstance) throws -> PhotoEditState? {
        guard identity.editKey != identity.key else { return nil }
        let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
        guard resolved.entry == nil, !resolved.isDeleted else { return nil }
        guard let unverified = try sqlStore.getEdit(photoKey: identity.key, includeTombstone: true),
              !unverified.deletedTombstone else { return nil }
        return try decodeCoreState(unverified)
    }

    func storedMigrationCore(_ identity: PhotoIdentity, sqlStore: CoreEditStoreInstance) throws -> StoredMigration? {
        if let data = try sqlStore.getMigration(photoKey: identity.editKey),
           let primary = Self.tryParseMigration(data),
           matchesMigrationIdentity(primary.identity, identity) {
            return primary
        }
        if let data = try sqlStore.getMigration(photoKey: identity.key),
           let primary = Self.tryParseMigration(data),
           matchesMigrationIdentity(primary.identity, identity) {
            return primary
        }
        let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
        if resolved.resolvedKey != identity.editKey, resolved.resolvedKey != identity.key,
           let data = try sqlStore.getMigration(photoKey: resolved.resolvedKey),
           let stored = Self.tryParseMigration(data),
           stored.identity.resourceIdentifier == nil, stored.identity.key == resolved.resolvedKey {
            return stored
        }
        return nil
    }

    func upsertCoreState(
        _ state: PhotoEditState,
        identity: PhotoIdentity,
        sqlStore: CoreEditStoreInstance,
        provenance: EditProvenance? = nil
    ) throws {
        let encodedState = try Self.encodeState(state)
        let stateObj = try JSONSerialization.jsonObject(with: encodedState)
        var payload: [String: Any] = ["state": stateObj]
        let existing = try sqlStore.getEdit(photoKey: identity.editKey, includeTombstone: false)
        if let existing,
           let unk = try? JSONSerialization.jsonObject(with: existing.unknownSlicesJSON) as? [String: Any],
           !unk.isEmpty {
            payload["unknown_slices"] = unk
        }
        let fallbackTs = Int64(state.updatedAt.timeIntervalSince1970 * 1000.0)
        for (k, v) in try EditRecordCodec.provenanceDictionary(provenance, preserving: existing, fallbackTimestampMs: max(0, fallbackTs)) {
            payload[k] = v
        }
        let jsonData = try JSONSerialization.data(withJSONObject: payload, options: [.sortedKeys])
        try sqlStore.upsertEdit(photoKey: identity.editKey, recordJSON: String(decoding: jsonData, as: UTF8.self))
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

    func createAutoSnapshotRecordLocked(
        photoKey: String,
        rendition: EditSnapshotRendition,
        preEditState: PhotoEditState?,
        requestedName: String?,
        sqlStore: CoreEditStoreInstance
    ) throws -> EditSnapshotEntry {
        let baselineState = preEditState ?? PhotoEditState(settings: Adjustments(), filmID: "")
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

    func writeCore(
        _ state: PhotoEditState?,
        identity: PhotoIdentity,
        clearsProcessingMigration: Bool,
        sqlStore: CoreEditStoreInstance,
        provenance: EditProvenance? = nil,
        autoSnapshot: PreAgentAutoSnapshotOptions? = nil
    ) throws -> PhotoEditRecord {
        let current = try coreRecord(identity, sqlStore: sqlStore)
        let existingMig = try storedMigrationCore(identity, sqlStore: sqlStore)
        let clearsMigration = clearsProcessingMigration && existingMig != nil
        if !clearsMigration && provenance == nil {
            if let previous = current.state, let state, previous.hasSameAdjustments(as: state) { return current }
            if current.state == nil && state == nil { return current }
        }
        try Self.willSaveRecord?(identity, state)
        if let state {
            _ = try Self.encodeState(state)
        }
        try runCustomWriteHook()
        if let autoSnapshot {
            let resolvedKey = (try? resolveCoreEntry(identity, sqlStore: sqlStore).resolvedKey) ?? identity.editKey
            _ = try createOrReusePreAgentSnapshotLocked(
                photoKey: resolvedKey,
                preEditState: current.state,
                options: autoSnapshot,
                sqlStore: sqlStore
            )
        }
        if state != nil, !clearsProcessingMigration,
           (try sqlStore.getMigration(photoKey: identity.editKey)) == nil,
           let previous = existingMig {
            let copied = StoredMigration(identity: identity, receipt: previous.receipt)
            let migData = try EditRecordCodec.encoder(legacyV1: false).encode(copied)
            try sqlStore.upsertMigration(photoKey: identity.editKey, migrationJSON: String(decoding: migData, as: UTF8.self))
        }
        if let state {
            try upsertCoreState(state, identity: identity, sqlStore: sqlStore, provenance: provenance)
            Self.onSaveRecord?(identity, state)
        } else {
            try sqlStore.deleteEdit(photoKey: identity.editKey, writeTombstone: true, clearMigration: clearsProcessingMigration)
        }
        return try coreRecord(identity, sqlStore: sqlStore)
    }


    public func listSnapshots(for photoKey: String, rendition: EditSnapshotRendition) throws -> EditSnapshotListResult {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        do {
            return EditSnapshotListResult(coreList: try sqlStore.listSnapshots(photoKey: photoKey, rendition: rendition.rawValue))
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    public func listSnapshots(for identity: PhotoIdentity, rendition: EditSnapshotRendition) throws -> EditSnapshotListResult {
        try validate(identity)
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        let resolvedKey = (try? resolveCoreEntry(identity, sqlStore: sqlStore).resolvedKey) ?? identity.editKey
        let primary = try listSnapshots(for: resolvedKey, rendition: rendition)
        if !primary.snapshots.isEmpty || !primary.quarantined.isEmpty || identity.resourceIdentifier == nil {
            return primary
        }
        var fallbackKeys = [identity.key]
        for content in [identity.contentIdentifier, identity.legacyContentIdentifier].compactMap({ $0 }) {
            fallbackKeys.append(PhotoIdentity(contentIdentifier: content).key)
        }
        for key in fallbackKeys where key != resolvedKey {
            let candidate = try listSnapshots(for: key, rendition: rendition)
            if !candidate.snapshots.isEmpty || !candidate.quarantined.isEmpty {
                return candidate
            }
        }
        return primary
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
        writeLock.lock(); defer { writeLock.unlock() }
        do {
            try runCustomWriteHook()
            let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
            guard let entry = EditSnapshotEntry(coreRecord: created) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func createSnapshot(
        for identity: PhotoIdentity,
        rendition: EditSnapshotRendition,
        name: String,
        schemaVersion: Int = 23,
        payloadData: Data
    ) throws -> EditSnapshotEntry {
        try validate(identity)
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        writeLock.lock(); defer { writeLock.unlock() }
        let resolvedKey = try resolveCoreEntry(identity, sqlStore: sqlStore).resolvedKey
        let requestJSON = try EditRecordCodec.encodeSnapshotCreateRequest(
            photoKey: resolvedKey,
            rendition: rendition,
            name: name,
            schemaVersion: schemaVersion,
            payloadData: payloadData
        )
        do {
            try runCustomWriteHook()
            let created = try sqlStore.createSnapshot(requestJSON: requestJSON)
            guard let entry = EditSnapshotEntry(coreRecord: created) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    public func getSnapshot(id: String) throws -> EditSnapshotEntry? {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        do {
            guard let record = try sqlStore.getSnapshot(snapshotID: id) else { return nil }
            guard let entry = EditSnapshotEntry(coreRecord: record) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func renameSnapshot(id: String, newName: String) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        guard !newName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            throw EditSnapshotError.emptyName
        }
        writeLock.lock(); defer { writeLock.unlock() }
        do {
            try runCustomWriteHook()
            let updated = try sqlStore.renameSnapshot(snapshotID: id, newName: newName)
            guard let entry = EditSnapshotEntry(coreRecord: updated) else {
                throw EditSnapshotError.invalidPayload("")
            }
            return entry
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }

    @discardableResult
    public func deleteSnapshot(id: String) throws -> Bool {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        writeLock.lock(); defer { writeLock.unlock() }
        do {
            try runCustomWriteHook()
            return try sqlStore.deleteSnapshot(snapshotID: id)
        } catch {
            throw EditRecordCodec.mapSnapshotError(error)
        }
    }
}
