import Foundation

public final class EditPersistence: @unchecked Sendable {
    public static var willSaveRecord: ((PhotoIdentity, PhotoEditState?) throws -> Void)?
    public static var onSaveRecord: ((PhotoIdentity, PhotoEditState?) -> Void)?
    typealias StoredMigration = EditRecordCodec.StoredMigration<PhotoIdentity>

    public static var registryDiskReadCount: Int { EditRegistryStore<IOSEditSchema>.registryDiskReadCount }
    public static func registryDiskReadCount(forDirectory directory: URL) -> Int {
        EditRegistryStore<IOSEditSchema>.registryDiskReadCount(forDirectory: directory)
    }

    public let directory: URL
    let core: EditRegistryStore<IOSEditSchema>
    let sqlStore: CoreEditStoreInstance?
    let customWriteHook: ((Data, URL) throws -> Void)?
    let writeLock = NSLock()
    var autoSnapshotSessionBaselines: [String: String] = [:]
    internal static var onQuarantine: ((URL, Error) -> Void)?

    public static var defaultDirectory: URL { EditRecordCodec.defaultDirectory }
    public var lastQuarantinedURL: URL? { core.lastQuarantinedURL }
    public func consumeQuarantinedError() -> Error? { core.consumeQuarantinedError() }
    @discardableResult public static func removeStaleAtomicTempFiles(in directory: URL = defaultDirectory) -> Int {
        EditRegistryStore<IOSEditSchema>.removeStaleAtomicTempFiles(in: directory)
    }

    public init(directory: URL, writeData: ((Data, URL) throws -> Void)? = nil) throws {
        self.directory = directory
        self.customWriteHook = writeData
        let openedSQL = try RawLabCoreBackends.editStore?.open(directory: directory, isMac: false)
        self.sqlStore = openedSQL
        let writer = writeData ?? { try $0.write(to: $1, options: .atomic) }
        self.core = EditRegistryStore<IOSEditSchema>(directory: directory, useOSFileLock: openedSQL == nil, writeData: writer)
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        if openedSQL == nil {
            _ = try core.readEnvelope()
        }
    }

    public static func appStore() throws -> EditPersistence {
        let root = try FileManager.default.url(for: .applicationSupportDirectory, in: .userDomainMask, appropriateFor: nil, create: true)
        return try EditPersistence(directory: root.appendingPathComponent("RawLab/Edits", isDirectory: true))
    }

    public func state(for identity: PhotoIdentity) throws -> PhotoEditState? {
        if sqlStore != nil {
            return try readState(for: identity, isX3f: false).state
        }
        do { return try readState(for: identity, isX3f: false).state }
        catch let error as UnusableEditRecordError { throw error }
        catch { return try record(identity, from: core.lastReadableEnvelope).state }
    }

    public func state(for url: URL) throws -> PhotoEditState? {
        guard let identity = try? PhotoIdentity.fallback(for: url) else { return nil }
        return try state(for: identity)
    }

    public func save(_ identity: PhotoIdentity, state: PhotoEditState) throws {
        try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            _ = try writeCore(state, identity: identity, clearsProcessingMigration: false, sqlStore: sqlStore)
            return
        }
        try core.withWriteLock { var s = try core.readEnvelope(holdingWriteLock: true); _ = try write(state, identity: identity, store: &s) }
    }

    public func save(_ url: URL, state: PhotoEditState) throws { try save(try PhotoIdentity.fallback(for: url), state: state) }

    public func reset(_ identity: PhotoIdentity) throws {
        try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            _ = try writeCore(nil, identity: identity, clearsProcessingMigration: true, sqlStore: sqlStore)
            return
        }
        try core.withWriteLock { var s = try core.readEnvelope(holdingWriteLock: true); _ = try write(nil, identity: identity, clearsProcessingMigration: true, store: &s) }
    }

    public func reset(_ url: URL) throws { try reset(try PhotoIdentity.fallback(for: url)) }

    @discardableResult
    public func resetToUnmodified(_ identity: PhotoIdentity) throws -> PhotoEditRecord {
        try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
            let hadFallback = resolved.entry != nil
            let ownEntry = try sqlStore.getEdit(photoKey: identity.editKey, includeTombstone: true)
            let hadOwn = ownEntry != nil && ownEntry?.deletedTombstone == false
            let unverifiedEntry = (identity.editKey != identity.key && ownEntry?.deletedTombstone != true)
                ? try sqlStore.getEdit(photoKey: identity.key, includeTombstone: false) : nil
            let hadUnverified = unverifiedEntry != nil
            let hasMigration = (try storedMigrationCore(identity, sqlStore: sqlStore)) != nil
            if hadOwn || hadFallback || hadUnverified || hasMigration {
                try runCustomWriteHook()
                try sqlStore.deleteEdit(photoKey: identity.editKey, writeTombstone: true, clearMigration: true)
                if identity.editKey != identity.key,
                   let migData = try sqlStore.getMigration(photoKey: identity.key),
                   let stored = Self.tryParseMigration(migData),
                   matchesMigrationIdentity(stored.identity, identity) {
                    try sqlStore.deleteEdit(photoKey: identity.key, writeTombstone: false, clearMigration: true)
                }
            }
            return PhotoEditRecord(identity: identity, state: nil)
        }
        return try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            let resolvedKey = recordKey(identity, from: store)
            let hadFallback = store.records[resolvedKey] != nil
            let hadOwn = store.records.removeValue(forKey: identity.editKey) != nil
            let hadUnverified = identity.editKey != identity.key && store.deleted?.contains(identity.editKey) != true && store.records[identity.key] != nil
            let cleared = clearProcessingMigration(for: identity, in: &store)
            if hadOwn || hadFallback || hadUnverified || cleared {
                store.deleted = (store.deleted ?? []).union([identity.editKey])
                try core.writeEnvelope(&store)
            }
            return PhotoEditRecord(identity: identity, state: nil)
        }
    }

    public func readState(for identity: PhotoIdentity, requiringLegacyDecision: Bool = false, isX3f: Bool) throws -> PhotoEditRecord {
        try validate(identity)
        if let sqlStore {
            if requiringLegacyDecision, try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) != nil {
                throw EditPersistenceError.legacyAssetEditNeedsDecision
            }
            return try coreRecord(identity, sqlStore: sqlStore).repairingLegacyNormalX3f(isX3f: isX3f).record
        }
        let store = try core.readEnvelope()
        if requiringLegacyDecision, try unverifiedAssetEdit(for: identity, from: store) != nil {
            throw EditPersistenceError.legacyAssetEditNeedsDecision
        }
        return try record(identity, from: store).repairingLegacyNormalX3f(isX3f: isX3f).record
    }

    @discardableResult
    public func repairLegacyNormalX3fOnOpen(for identity: PhotoIdentity, isX3f: Bool) throws -> OpenX3fRepairResult<PhotoEditRecord> {
        try validate(identity)
        if let sqlStore {
            let initial = try coreRecord(identity, sqlStore: sqlStore)
            let checked = initial.repairingLegacyNormalX3f(isX3f: isX3f)
            guard checked.changed else { return OpenX3fRepairResult(record: initial, repaired: false) }
            do {
                let outcome: (record: PhotoEditRecord, repaired: Bool) = try {
                    writeLock.lock(); defer { writeLock.unlock() }
                    let rawCurrent = try coreRecord(identity, sqlStore: sqlStore)
                    let repaired = rawCurrent.repairingLegacyNormalX3f(isX3f: true)
                    guard repaired.changed, let repairedState = repaired.record.state else { return (repaired.record, false) }
                    return (try writeCore(repairedState, identity: identity, clearsProcessingMigration: false, sqlStore: sqlStore), true)
                }()
                return OpenX3fRepairResult(record: outcome.record, repaired: outcome.repaired)
            } catch let error as UnusableEditRecordError {
                throw error
            } catch {
                return OpenX3fRepairResult(record: checked.record, repaired: true, writeError: error)
            }
        }
        let initial = try record(identity, from: core.readEnvelope())
        let checked = initial.repairingLegacyNormalX3f(isX3f: isX3f)
        guard checked.changed else { return OpenX3fRepairResult(record: initial, repaired: false) }
        do {
            let outcome = try core.withWriteLock { () -> (record: PhotoEditRecord, repaired: Bool) in
                var store = try core.readEnvelope(holdingWriteLock: true)
                let rawCurrent = try record(identity, from: store)
                let repaired = rawCurrent.repairingLegacyNormalX3f(isX3f: true)
                guard repaired.changed, let repairedState = repaired.record.state else { return (repaired.record, false) }
                return (try write(repairedState, identity: identity, store: &store), true)
            }
            return OpenX3fRepairResult(record: outcome.record, repaired: outcome.repaired)
        } catch let error as UnusableEditRecordError {
            throw error
        } catch {
            return OpenX3fRepairResult(record: checked.record, repaired: true, writeError: error)
        }
    }

    public func readStates(for identities: [PhotoIdentity], requiringLegacyDecision: Bool = false) throws -> [PhotoIdentity: Result<PhotoEditRecord, Error>] {
        if let sqlStore {
            var results = [PhotoIdentity: Result<PhotoEditRecord, Error>](minimumCapacity: identities.count)
            for identity in identities where results[identity] == nil {
                do {
                    try validate(identity)
                    if requiringLegacyDecision, try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) != nil {
                        results[identity] = .failure(EditPersistenceError.legacyAssetEditNeedsDecision)
                    } else {
                        results[identity] = .success(try coreRecord(identity, sqlStore: sqlStore))
                    }
                } catch { results[identity] = .failure(error) }
            }
            return results
        }
        let store = try core.readEnvelope()
        var results = [PhotoIdentity: Result<PhotoEditRecord, Error>](minimumCapacity: identities.count)
        for identity in identities where results[identity] == nil {
            do {
                try validate(identity)
                if requiringLegacyDecision, try unverifiedAssetEdit(for: identity, from: store) != nil {
                    results[identity] = .failure(EditPersistenceError.legacyAssetEditNeedsDecision)
                } else {
                    results[identity] = .success(try record(identity, from: store))
                }
            } catch { results[identity] = .failure(error) }
        }
        return results
    }

    public func unverifiedAssetEdit(for identity: PhotoIdentity) throws -> PhotoEditState? {
        if let sqlStore { return try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) }
        return try unverifiedAssetEdit(for: identity, from: core.readEnvelope())
    }

    public func resolveUnverifiedAssetEdit(for identity: PhotoIdentity, expected: PhotoEditState, restore: Bool) throws {
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            guard try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) == expected else { throw AdjustmentCommitError.expired }
            if restore {
                _ = try writeCore(expected, identity: identity, clearsProcessingMigration: false, sqlStore: sqlStore)
            } else {
                try runCustomWriteHook()
                try sqlStore.deleteEdit(photoKey: identity.editKey, writeTombstone: true, clearMigration: false)
            }
            return
        }
        try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            guard try unverifiedAssetEdit(for: identity, from: store) == expected else { throw AdjustmentCommitError.expired }
            if restore { _ = try write(expected, identity: identity, store: &store) }
            else { store.deleted = (store.deleted ?? []).union([identity.editKey]); try core.writeEnvelope(&store) }
        }
    }

    private func unverifiedAssetEdit(for identity: PhotoIdentity, from store: EditRegistryEnvelope) throws -> PhotoEditState? {
        guard identity.editKey != identity.key else { return nil }
        let existing = recordKey(identity, from: store)
        guard store.records[existing] == nil, store.deleted?.contains(existing) != true else { return nil }
        return try store.records[identity.key].map(Self.parseState)
    }

    public func processingMigration(for identity: PhotoIdentity) throws -> ProcessingMigrationReceipt<PhotoEditState>? {
        try validate(identity)
        if let sqlStore { return try storedMigrationCore(identity, sqlStore: sqlStore)?.receipt }
        return storedMigration(identity, from: try core.readEnvelope())?.receipt
    }

    public func commitProcessingMigration(expected: PhotoEditRecord, candidate: PhotoEditState?, quality: ProcessingMigrationQuality) throws -> PhotoEditRecord {
        try validate(expected.identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            guard try coreRecord(expected.identity, sqlStore: sqlStore) == expected, let original = expected.state else {
                throw AdjustmentCommitError.expired
            }
            guard original.settings.processing.version <= 2, quality.isValid else { throw AdjustmentCommitError.expired }
            if let existing = try storedMigrationCore(expected.identity, sqlStore: sqlStore),
               !existing.receipt.shouldAttempt(current: original, sourceVersion: original.settings.processing.version) {
                throw AdjustmentCommitError.expired
            }
            if let candidate {
                guard candidate.settings.processing == .v3, quality.passes else { throw AdjustmentCommitError.expired }
            }
            let receipt = ProcessingMigrationReceipt(status: candidate == nil ? .kept : .migrated, original: original, quality: quality)
            let stored = StoredMigration(identity: expected.identity, receipt: receipt)
            let migData = try EditRecordCodec.encoder(legacyV1: false).encode(stored)
            try runCustomWriteHook()
            if let candidate {
                try upsertCoreState(candidate, identity: expected.identity, sqlStore: sqlStore)
            }
            try sqlStore.upsertMigration(photoKey: expected.identity.editKey, migrationJSON: String(decoding: migData, as: UTF8.self))
            return try coreRecord(expected.identity, sqlStore: sqlStore)
        }
        return try core.withWriteLock {
            let store = try core.readEnvelope(holdingWriteLock: true)
            guard try record(expected.identity, from: store) == expected, let original = expected.state else { throw AdjustmentCommitError.expired }
            try EditRecordCodec.commitMigration(
                core: core, key: expected.identity.editKey, identity: expected.identity, original: original, candidate: candidate,
                quality: quality, maxSourceVersion: 2, isMac: false,
                existingMigration: { storedMigration(expected.identity, from: $0) },
                encodeRecord: Self.encodeState, encodeMigration: { try EditRecordCodec.encoder(legacyV1: false).encode($0) }
            )
            return try record(expected.identity, from: core.readEnvelope(holdingWriteLock: true))
        }
    }

    public func rollbackProcessingMigration(expected: PhotoEditRecord, isX3f: Bool) throws -> PhotoEditRecord {
        try validate(expected.identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            guard try coreRecord(expected.identity, sqlStore: sqlStore).repairingLegacyNormalX3f(isX3f: isX3f).record == expected,
                  let stored = try storedMigrationCore(expected.identity, sqlStore: sqlStore) else {
                throw AdjustmentCommitError.expired
            }
            var receipt = stored.receipt
            guard receipt.status == .migrated else { throw AdjustmentCommitError.expired }
            let restored = receipt.original.repairingLegacyNormalX3f(isX3f: isX3f).state
            try EditRecordCodec.validateState(restored, isMac: false)
            receipt.status = .rolledBack
            let updatedMig = StoredMigration(identity: expected.identity, receipt: receipt)
            let migData = try EditRecordCodec.encoder(legacyV1: false).encode(updatedMig)
            try runCustomWriteHook()
            try upsertCoreState(restored, identity: expected.identity, sqlStore: sqlStore)
            try sqlStore.upsertMigration(photoKey: expected.identity.editKey, migrationJSON: String(decoding: migData, as: UTF8.self))
            return try coreRecord(expected.identity, sqlStore: sqlStore)
        }
        return try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            guard try record(expected.identity, from: store).repairingLegacyNormalX3f(isX3f: isX3f).record == expected,
                  let stored = storedMigration(expected.identity, from: store) else { throw AdjustmentCommitError.expired }
            try EditRecordCodec.rollbackMigration(
                core: core, key: expected.identity.editKey, isMac: false, isX3f: isX3f, envelope: &store,
                stored: StoredMigration(identity: expected.identity, receipt: stored.receipt),
                encodeRecord: Self.encodeState, encodeMigration: { try EditRecordCodec.encoder(legacyV1: false).encode($0) }
            )
            return try record(expected.identity, from: store)
        }
    }

    public func resolvingLegacyContent(for identity: PhotoIdentity, load: () async -> String?) async -> PhotoIdentity {
        guard identity.resourceIdentifier != nil, identity.legacyContentIdentifier == nil else { return identity }
        if let sqlStore {
            guard let resolved = try? resolveCoreEntry(identity, sqlStore: sqlStore),
                  resolved.entry == nil, !resolved.isDeleted,
                  let list = try? sqlStore.listEdits(),
                  list.keys.contains(where: { $0.hasPrefix("content:") }),
                  let legacy = await load() else { return identity }
            return PhotoIdentity(resourceIdentifier: identity.resourceIdentifier, contentIdentifier: identity.contentIdentifier, legacyContentIdentifier: legacy)
        }
        guard let store = try? core.readEnvelope() else { return identity }
        let key = recordKey(identity, from: store)
        guard store.records[key] == nil, store.deleted?.contains(key) != true,
              store.records.keys.contains(where: { $0.hasPrefix("content:") }),
              let legacy = await load() else { return identity }
        return PhotoIdentity(resourceIdentifier: identity.resourceIdentifier, contentIdentifier: identity.contentIdentifier, legacyContentIdentifier: legacy)
    }

    @discardableResult
    public func saveState(
        identity: PhotoIdentity,
        state: PhotoEditState?,
        clearsProcessingMigration: Bool = false,
        provenance: EditProvenance? = nil,
        autoSnapshot: PreAgentAutoSnapshotOptions? = nil
    ) throws -> PhotoEditRecord {
        try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            return try writeCore(
                state,
                identity: identity,
                clearsProcessingMigration: clearsProcessingMigration,
                sqlStore: sqlStore,
                provenance: provenance,
                autoSnapshot: autoSnapshot
            )
        }
        return try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            return try write(state, identity: identity, clearsProcessingMigration: clearsProcessingMigration, store: &store)
        }
    }

    public func provenance(for identity: PhotoIdentity) throws -> EditProvenance? {
        try validate(identity)
        guard let sqlStore else { return nil }
        return try resolveCoreEntry(identity, sqlStore: sqlStore).entry?.provenance
    }

    @discardableResult
    public func ensurePreAgentBaselineSnapshot(
        for identity: PhotoIdentity,
        options: PreAgentAutoSnapshotOptions
    ) throws -> EditSnapshotEntry {
        try validate(identity)
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        writeLock.lock(); defer { writeLock.unlock() }
        let resolved = try resolveCoreEntry(identity, sqlStore: sqlStore)
        let preState = try coreRecord(identity, sqlStore: sqlStore).state
        return try createOrReusePreAgentSnapshotLocked(
            photoKey: resolved.resolvedKey,
            preEditState: preState,
            options: options,
            sqlStore: sqlStore
        )
    }

    public func saveTransferredState(_ state: PhotoEditState, expected: PhotoEditRecord, isX3f: Bool) throws -> PhotoEditRecord {
        let identity = expected.identity; try validate(identity)
        if let sqlStore {
            writeLock.lock(); defer { writeLock.unlock() }
            guard try unverifiedAssetEditCore(for: identity, sqlStore: sqlStore) == nil else {
                throw EditPersistenceError.legacyAssetEditNeedsDecision
            }
            guard try coreRecord(identity, sqlStore: sqlStore).repairingLegacyNormalX3f(isX3f: isX3f).record.hasSameAdjustments(as: expected) else {
                throw AdjustmentCommitError.expired
            }
            return try writeCore(state, identity: identity, clearsProcessingMigration: false, sqlStore: sqlStore)
        }
        return try core.withWriteLock {
            var store = try core.readEnvelope(holdingWriteLock: true)
            guard try unverifiedAssetEdit(for: identity, from: store) == nil else { throw EditPersistenceError.legacyAssetEditNeedsDecision }
            guard try record(identity, from: store).repairingLegacyNormalX3f(isX3f: isX3f).record.hasSameAdjustments(as: expected) else {
                throw AdjustmentCommitError.expired
            }
            return try write(state, identity: identity, store: &store)
        }
    }

    func validate(_ identity: PhotoIdentity) throws {
        guard identity.resourceIdentifier != nil || identity.contentIdentifier != nil else { throw EditPersistenceError.invalidIdentity }
    }

    private func record(_ identity: PhotoIdentity, from store: EditRegistryEnvelope) throws -> PhotoEditRecord {
        .init(identity: identity, state: try store.records[recordKey(identity, from: store)].map(Self.parseState))
    }

    private func recordKey(_ identity: PhotoIdentity, from store: EditRegistryEnvelope) -> String {
        var key = identity.editKey
        if identity.resourceIdentifier != nil {
            if store.records[key] == nil, store.deleted?.contains(key) != true, store.deleted?.contains(identity.key) == true { return identity.key }
            for content in [identity.contentIdentifier, identity.legacyContentIdentifier].compactMap({ $0 }) {
                guard store.records[key] == nil, store.deleted?.contains(key) != true else { break }
                key = PhotoIdentity(contentIdentifier: content).key
            }
        }
        return key
    }

    private func storedMigration(_ identity: PhotoIdentity, from store: EditRegistryEnvelope) -> StoredMigration? {
        let receipts = store.processingMigrations ?? [:]
        if let primary = Self.tryParseMigration(receipts[identity.editKey]) ?? Self.tryParseMigration(receipts[identity.key]),
           matchesMigrationIdentity(primary.identity, identity) { return primary }
        let key = recordKey(identity, from: store)
        guard let stored = Self.tryParseMigration(receipts[key]), stored.identity.resourceIdentifier == nil, stored.identity.key == key else { return nil }
        return stored
    }

    static func parseState(_ data: Data) throws -> PhotoEditState {
        do {
            let state = try EditRecordCodec.decoder(flavor: .ios).decode(PhotoEditState.self, from: data)
            try EditRecordCodec.validateState(state, isMac: false, rawData: data); return state
        } catch let error as UnusableEditRecordError { throw error }
        catch { throw UnusableEditRecordError(underlying: error) }
    }

    static func tryParseMigration(_ data: Data?) -> StoredMigration? {
        EditRecordCodec.parseMigration(data, flavor: .ios, isMac: false)
    }

    static func encodeState(_ state: PhotoEditState) throws -> Data {
        let encoded = try EditRecordCodec.encoder(legacyV1: false).encode(state)
        try EditRecordCodec.validateState(state, isMac: false); return encoded
    }

    func matchesMigrationIdentity(_ stored: PhotoIdentity, _ identity: PhotoIdentity) -> Bool {
        stored.resourceIdentifier == identity.resourceIdentifier && stored.contentIdentifier == identity.contentIdentifier
    }

    private func hasClearableProcessingMigration(_ identity: PhotoIdentity, in store: EditRegistryEnvelope) -> Bool {
        let receipts = store.processingMigrations ?? [:]
        if receipts[identity.editKey] != nil { return true }
        return identity.editKey != identity.key &&
            Self.tryParseMigration(receipts[identity.key]).map { matchesMigrationIdentity($0.identity, identity) } == true
    }

    @discardableResult
    private func clearProcessingMigration(for identity: PhotoIdentity, in store: inout EditRegistryEnvelope) -> Bool {
        guard var receipts = store.processingMigrations else { return false }
        var removed = receipts.removeValue(forKey: identity.editKey) != nil
        if identity.editKey != identity.key, let stored = Self.tryParseMigration(receipts[identity.key]),
           matchesMigrationIdentity(stored.identity, identity) {
            removed = receipts.removeValue(forKey: identity.key) != nil || removed
        }
        store.processingMigrations = receipts.isEmpty ? nil : receipts; return removed
    }

    private func write(_ state: PhotoEditState?, identity: PhotoIdentity, clearsProcessingMigration: Bool = false,
                       store: inout EditRegistryEnvelope) throws -> PhotoEditRecord {
        let current = try record(identity, from: store)
        let clearsMigration = clearsProcessingMigration && hasClearableProcessingMigration(identity, in: store)
        if !clearsMigration {
            if let previous = current.state, let state, previous.hasSameAdjustments(as: state) { return current }
            if current.state == nil && state == nil { return current }
        }
        try Self.willSaveRecord?(identity, state)
        let encodedState = try state.map(Self.encodeState)
        store.version = 1
        if clearsProcessingMigration { clearProcessingMigration(for: identity, in: &store) }
        else if state != nil, store.processingMigrations?[identity.editKey] == nil, let previous = storedMigration(identity, from: store) {
            var receipts = store.processingMigrations ?? [:]
            receipts[identity.editKey] = try EditRecordCodec.encoder(legacyV1: false).encode(StoredMigration(identity: identity, receipt: previous.receipt))
            store.processingMigrations = receipts
        }
        if let encodedState {
            store.records[identity.editKey] = EditRecordCodec.mergingUnknownFields(
                from: store.records[identity.editKey],
                into: encodedState,
                hasIdentityWrapper: false
            )
            Self.onSaveRecord?(identity, state); store.deleted?.remove(identity.editKey)
        } else {
            store.records.removeValue(forKey: identity.editKey); store.deleted = (store.deleted ?? []).union([identity.editKey])
        }
        try core.writeEnvelope(&store)
        return try record(identity, from: store)
    }

}
