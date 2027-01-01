import CryptoKit
import Foundation
import os

public final class MacEditPersistence: @unchecked Sendable {
    public static let didChangeRecordsNotification = Notification.Name("RawLab.EditPersistence.didChangeRecords")
    public static let didInvalidateEditedNotification = Notification.Name("RawLab.EditPersistence.didInvalidateEdited")
    public static let directoryPathUserInfoKey = "directoryPath", changedRecordsUserInfoKey = "changedRecords"
    public static let invalidatedPathsUserInfoKey = "invalidatedPaths", editedRevisionsUserInfoKey = "editedRevisions", fileIdentitiesUserInfoKey = "fileIdentities"
    struct Record: Codable { let identity: OriginalFileIdentity; let state: PhotoEditState }
    typealias StoredMigration = EditRecordCodec.StoredMigration<OriginalFileIdentity>
    public static var defaultDirectory: URL { EditRecordCodec.defaultDirectory }
    public static let registryCacheCapacity = EditStoreRegistryCache<EditRegistryEnvelope>.maximumEntriesDefault
    public struct FilmReferenceScanResult: Equatable, Sendable {
        public let matchedPaths: Set<String>, corruptPaths: Set<String>; public let registryUnreadable: Bool; public let diagnostics: [String]
        public init(matchedPaths: Set<String>, corruptPaths: Set<String>, registryUnreadable: Bool, diagnostics: [String]) {
            self.matchedPaths = matchedPaths; self.corruptPaths = corruptPaths; self.registryUnreadable = registryUnreadable; self.diagnostics = diagnostics
        }
        public var pathsToInvalidate: Set<String> { matchedPaths.union(corruptPaths) }
    }
    struct PreparedRecordsChange { let changes: [String: MacPhotoEditRecord]; let editedRevisions: [String: String]; let fileIdentities: [String: (UInt64, Date, UInt64)] }
    let directory: URL; let core: EditRegistryStore<MacEditSchema>; let diagnostics: ErrorDiagnostics?; let onDiagnostic: ((String) -> Void)?
    let sqlStore: CoreEditStoreInstance?
    let backupCoordinator = EditStoreBackupCoordinator()
    let customWriteHook: ((Data, URL) throws -> Void)?
    let writeFingerprintLock = NSLock()
    var _lastCoreWriteNotifySequence: UInt64?
    var _lastCoreWriteFingerprint: FileStatFingerprint?
    var autoSnapshotSessionBaselines: [String: String] = [:]
    internal static var onQuarantine: ((URL, Error) -> Void)?
    static let logger = Logger(subsystem: "com.rawlab.mac", category: "MacEditPersistence")
    public var lastWriteFingerprint: FileStatFingerprint? {
        if sqlStore != nil {
            writeFingerprintLock.lock()
            let fp = _lastCoreWriteFingerprint
            writeFingerprintLock.unlock()
            return fp
        }
        return core.lastWriteFingerprint
    }
    public func isSelfWrite(changedPath: String) -> Bool {
        let notifyURL = directory.appendingPathComponent(".edits.notify")
        let notifyPath = ExternalStoreFileWatcher.canonicalTargetPath(for: notifyURL)
        if changedPath == notifyPath, let sqlStore {
            writeFingerprintLock.lock()
            let recordedSeq = _lastCoreWriteNotifySequence
            writeFingerprintLock.unlock()
            if let recordedSeq, let currentSeq = try? sqlStore.notifySequence(), currentSeq == recordedSeq {
                return true
            }
            return false
        }
        let currentFP = FileStatFingerprint(resolvedPath: changedPath)
        if let lastWrite = lastWriteFingerprint, let currentFP, lastWrite == currentFP {
            return true
        }
        return false
    }
    public var lastQuarantinedURL: URL? { core.lastQuarantinedURL }
    public func consumeQuarantinedError() -> Error? { core.consumeQuarantinedError() }
    public static var registryDiskReadCount: Int { EditRegistryStore<MacEditSchema>.registryDiskReadCount }
    public static func registryDiskReadCount(forDirectory directory: URL) -> Int { EditRegistryStore<MacEditSchema>.registryDiskReadCount(forDirectory: directory) }

    public init(directory: URL = MacEditPersistence.defaultDirectory,
                writeData: ((Data, URL) throws -> Void)? = nil,
                diagnostics: ErrorDiagnostics? = nil, onDiagnostic: ((String) -> Void)? = nil) throws {
        self.directory = directory
        self.customWriteHook = writeData
        let openedSQL = try RawLabCoreBackends.editStore?.open(directory: directory, isMac: true)
        self.sqlStore = openedSQL
        let writer = writeData ?? { try $0.write(to: $1, options: .atomic) }
        self.core = EditRegistryStore<MacEditSchema>(directory: directory, useOSFileLock: openedSQL == nil, writeData: writer)
        self.diagnostics = diagnostics; self.onDiagnostic = onDiagnostic
        if openedSQL == nil {
            _ = try core.readEnvelope()
        }
    }

    deinit {
        EditStoreBackfillCoordinator.shared.stop(ownerID: ObjectIdentifier(self))
    }

    private static func makeLegacyV1Encoder() -> JSONEncoder { EditRecordCodec.encoder(legacyV1: true) }

    private static func encodeRecord(_ identity: OriginalFileIdentity, state: PhotoEditState) throws -> Data {
        try makeLegacyV1Encoder().encode(Record(identity: identity, state: state))
    }

    static func encodeCanonicalRecord(_ identity: OriginalFileIdentity, state: PhotoEditState) throws -> Data {
        try EditRecordCodec.encoder(legacyV1: false).encode(Record(identity: identity, state: state))
    }

    static func parseRecord(_ data: Data) throws -> Record {
        do {
            let record = try EditRecordCodec.decoder(flavor: .mac).decode(Record.self, from: data)
            try EditRecordCodec.validateState(record.state, isMac: true); return record
        } catch let error as UnusableEditRecordError { throw error }
        catch {
            let message = String(describing: error).localizedCaseInsensitiveContains("processing identity")
                ? L10n.text("不支持此处理版本，原有记录未被覆盖。") : L10n.format("无法读取调整记录：%@", error.localizedDescription)
            throw UnusableEditRecordError(message, underlying: error)
        }
    }

    private static func tryParseMigration(_ data: Data?, identity: OriginalFileIdentity) -> StoredMigration? {
        EditRecordCodec.parseMigration(data, flavor: .mac, isMac: true) { $0.matchesSameFile(as: identity) }
    }

    public func state(for url: URL, allowCloudDownload: Bool = false) throws -> PhotoEditState? {
        try readState(for: url, allowCloudDownload: allowCloudDownload).state
    }
    public func readState(for url: URL, allowCloudDownload: Bool = false) throws -> MacPhotoEditRecord {
        let identity = try OriginalFileIdentity(url)
        if let sqlStore {
            return try resolveCoreSnapshot(identity: identity, sqlStore: sqlStore, allowCloudDownload: allowCloudDownload)
                .record.repairingLegacyNormalX3f().record
        }
        return try snapshot(identity: identity, registry: try core.readEnvelope())
    }
    @discardableResult
    public func repairLegacyNormalX3fOnOpen(for url: URL, allowCloudDownload: Bool = false) throws -> OpenX3fRepairResult<MacPhotoEditRecord> {
        let identity = try OriginalFileIdentity(url)
        if let sqlStore {
            let initial = try resolveCoreSnapshot(identity: identity, sqlStore: sqlStore, allowCloudDownload: allowCloudDownload).record
            let checked = initial.repairingLegacyNormalX3f()
            guard checked.changed else { return OpenX3fRepairResult(record: initial, repaired: false) }
            do {
                let pair = try core.performSync(clearingFailedKeys: { _ in [identity.path] }) {
                    try core.withWriteLock { () -> (record: MacPhotoEditRecord, repaired: Bool, notification: PreparedRecordsChange?) in
                        let currentIdentity = try OriginalFileIdentity(url)
                        let rawCurrent = try rawCoreSnapshot(identity: currentIdentity, sqlStore: sqlStore)
                        let repaired = rawCurrent.repairingLegacyNormalX3f()
                        guard repaired.changed, let repairedState = repaired.record.state else {
                            return (repaired.record, false, nil)
                        }
                        try EditRecordCodec.validateState(repairedState, isMac: true)
                        try runCustomWriteHook()
                        try upsertCoreRecord(identity: currentIdentity, state: repairedState, sqlStore: sqlStore)
                        recordCoreWriteFingerprint(sqlStore)
                        return (repaired.record, true, Self.prepareRecordsChanged([currentIdentity.path: repaired.record]))
                    }
                }
                postPreparedRecordsChanged(pair.notification)
                return OpenX3fRepairResult(record: pair.record, repaired: pair.repaired)
            } catch let error as UnusableEditRecordError {
                throw error
            } catch {
                return OpenX3fRepairResult(record: checked.record, repaired: true, writeError: error)
            }
        }
        let initial = try rawSnapshot(identity: identity, registry: try core.readEnvelope())
        let checked = initial.repairingLegacyNormalX3f()
        guard checked.changed else { return OpenX3fRepairResult(record: initial, repaired: false) }
        do {
            let pair = try core.performSync(clearingFailedKeys: { _ in [identity.path] }) {
                try core.withWriteLock { () -> (record: MacPhotoEditRecord, repaired: Bool, notification: PreparedRecordsChange?) in
                    var updated = try core.readEnvelope(allowCache: false, holdingWriteLock: true)
                    let currentIdentity = try OriginalFileIdentity(url)
                    let rawCurrent = try rawSnapshot(identity: currentIdentity, registry: updated)
                    let repaired = rawCurrent.repairingLegacyNormalX3f()
                    guard repaired.changed, let repairedState = repaired.record.state else {
                        return (repaired.record, false, nil)
                    }
                    try EditRecordCodec.validateState(repairedState, isMac: true)
                    updated.records[currentIdentity.path] = try Self.encodeRecord(currentIdentity, state: repairedState)
                    try core.writeEnvelope(&updated)
                    return (repaired.record, true, Self.prepareRecordsChanged([currentIdentity.path: repaired.record]))
                }
            }
            postPreparedRecordsChanged(pair.notification)
            return OpenX3fRepairResult(record: pair.record, repaired: pair.repaired)
        } catch let error as UnusableEditRecordError {
            throw error
        } catch {
            return OpenX3fRepairResult(record: checked.record, repaired: true, writeError: error)
        }
    }
    public func processingMigration(for url: URL) throws -> ProcessingMigrationReceipt<PhotoEditState>? {
        let identity = try OriginalFileIdentity(url)
        if let sqlStore { return Self.tryParseMigration(try sqlStore.getMigration(photoKey: identity.path), identity: identity)?.receipt }
        return Self.tryParseMigration((try core.readEnvelope()).processingMigrations?[identity.path], identity: identity)?.receipt
    }
    public var canonicalDirectoryPath: String { core.canonicalDirectoryPath }

    public func scanPathsReferencingFilms(_ identifiers: Set<String>) -> FilmReferenceScanResult {
        guard !identifiers.isEmpty else { return .init(matchedPaths: [], corruptPaths: [], registryUnreadable: false, diagnostics: []) }
        func fail(_ error: Error, _ message: String, _ stage: String) -> String {
            Self.logger.error("\(message, privacy: .public)"); diagnostics?.record(error as NSError, operation: .editPersistence, stage: stage)
            onDiagnostic?(message); return message
        }
        if let sqlStore {
            let snapData: Data
            let snapObj: [String: Any]
            do {
                snapData = try sqlStore.exportSnapshot()
                guard let parsed = try JSONSerialization.jsonObject(with: snapData) as? [String: Any] else {
                    throw CocoaError(.fileReadCorruptFile)
                }
                snapObj = parsed
            } catch {
                return .init(matchedPaths: [], corruptPaths: [], registryUnreadable: true,
                             diagnostics: [fail(error, "Failed to read edit registry during film invalidation: \(error.localizedDescription)", "scanPathsReferencingFilms.readRegistry")])
            }
            var matched = Set<String>(), corrupt = Set<String>(), recorded = [String]()
            if let records = snapObj["records"] as? [String: Any] {
                for (path, rawObj) in records {
                    do {
                        guard let recDict = rawObj as? [String: Any],
                              let idObj = recDict["identity"],
                              let stateObj = recDict["state"] else {
                            throw CocoaError(.fileReadCorruptFile)
                        }
                        let combined = try JSONSerialization.data(withJSONObject: ["identity": idObj, "state": stateObj], options: [])
                        let record = try Self.parseRecord(combined)
                        guard record.identity.path == path else {
                            recorded.append(fail(CocoaError(.fileReadCorruptFile), "Mismatched record path during film invalidation for \(path)", "scanPathsReferencingFilms.pathMismatch"))
                            corrupt.insert(path); continue
                        }
                        if let filmID = record.state.filmID, identifiers.contains(filmID) { matched.insert(path) }
                    } catch {
                        recorded.append(fail(error, "Corrupt or unreadable edit record during film invalidation for \(path): \(error.localizedDescription)", "scanPathsReferencingFilms.parseRecord"))
                        corrupt.insert(path)
                    }
                }
            }
            if let unusable = snapObj["unusable"] as? [String: String] {
                for (path, rawBlob) in unusable {
                    do {
                        _ = try Self.parseRecord(Data(rawBlob.utf8))
                        corrupt.insert(path)
                    } catch {
                        recorded.append(fail(error, "Corrupt or unreadable edit record during film invalidation for \(path): \(error.localizedDescription)", "scanPathsReferencingFilms.parseRecord"))
                        corrupt.insert(path)
                    }
                }
            }
            return .init(matchedPaths: matched, corruptPaths: corrupt, registryUnreadable: false, diagnostics: recorded)
        }
        let registry: EditRegistryEnvelope
        do { registry = try core.readEnvelope() } catch {
            return .init(matchedPaths: [], corruptPaths: [], registryUnreadable: true,
                         diagnostics: [fail(error, "Failed to read edit registry during film invalidation: \(error.localizedDescription)", "scanPathsReferencingFilms.readRegistry")])
        }
        var matched = Set<String>(), corrupt = Set<String>(), recorded = [String]()
        for (path, raw) in registry.records {
            do {
                let record = try Self.parseRecord(raw)
                guard record.identity.path == path else {
                    recorded.append(fail(CocoaError(.fileReadCorruptFile), "Mismatched record path during film invalidation for \(path)", "scanPathsReferencingFilms.pathMismatch"))
                    corrupt.insert(path); continue
                }
                if let filmID = record.state.filmID, identifiers.contains(filmID) { matched.insert(path) }
            } catch {
                recorded.append(fail(error, "Corrupt or unreadable edit record during film invalidation for \(path): \(error.localizedDescription)", "scanPathsReferencingFilms.parseRecord"))
                corrupt.insert(path)
            }
        }
        return .init(matchedPaths: matched, corruptPaths: corrupt, registryUnreadable: false, diagnostics: recorded)
    }

    public func pathsReferencingFilms(_ identifiers: Set<String>) -> Set<String> { scanPathsReferencingFilms(identifiers).pathsToInvalidate }
    public func notifyEditedInvalidation(forPaths paths: Set<String>) {
        guard !paths.isEmpty else { return }
        NotificationCenter.default.post(name: Self.didInvalidateEditedNotification, object: nil,
                                        userInfo: [Self.directoryPathUserInfoKey: canonicalDirectoryPath, Self.invalidatedPathsUserInfoKey: paths])
    }

    public static func stateRevisionDigest(for state: PhotoEditState) -> String {
        let data = (try? EditRecordCodec.encoder(legacyV1: false).encode(state)) ?? Data(String(describing: state).utf8)
        return SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    /// 由 App 启动时按 Analog 引擎是否注册写入；存储层广播的已编辑版本号要与界面判定一致。
    public static var analogAvailable = true

    public static func editedRevision(for state: PhotoEditState?, atPath path: String, analogAvailable: Bool) -> String? {
        guard let state else { return nil }
        let url = URL(fileURLWithPath: path)
        let isX3f = url.pathExtension.lowercased() == "x3f"
        let repaired = state.repairingLegacyNormalX3f(isX3f: isX3f).state
        let raw = !PhotoInputClassification.isRasterInput(url)
        let ctx = EditorAdjustmentContext(isRaw: raw, defaultExposureMode: raw ? Adjustments().exposureMode : .sensor, neutralFilmID: "",
                                       analogAvailable: analogAvailable, isX3f: isX3f)
        return EditorAdjustmentRules.isModified(scope: .all, snapshot: repaired, context: ctx) ? stateRevisionDigest(for: repaired) : nil
    }

    static func prepareRecordsChanged(_ changes: [String: MacPhotoEditRecord]) -> PreparedRecordsChange? {
        guard !changes.isEmpty else { return nil }
        var revisions = [String: String](), identities = [String: (UInt64, Date, UInt64)]()
        for (path, record) in changes {
            identities[path] = (record.identity.size, record.identity.modified, record.identity.fileNumber)
            if let revision = Self.editedRevision(for: record.state, atPath: path, analogAvailable: Self.analogAvailable) { revisions[path] = revision }
        }
        return PreparedRecordsChange(changes: changes, editedRevisions: revisions, fileIdentities: identities)
    }

    func postPreparedRecordsChanged(_ prepared: PreparedRecordsChange?) {
        guard let prepared else { return }
        NotificationCenter.default.post(name: Self.didChangeRecordsNotification, object: nil, userInfo: [
            Self.directoryPathUserInfoKey: canonicalDirectoryPath, Self.changedRecordsUserInfoKey: prepared.changes,
            Self.invalidatedPathsUserInfoKey: Set(prepared.changes.keys), Self.editedRevisionsUserInfoKey: prepared.editedRevisions,
            Self.fileIdentitiesUserInfoKey: prepared.fileIdentities
        ])
    }

    public var hasPendingCommits: Bool { core.hasPendingCommits }
    public var pendingCommitCount: Int { core.pendingCommitCount }
    public func waitForPendingIO() { core.waitForPendingIO() }
    @discardableResult public func deliverReadyCompletedCommits() -> Bool { core.deliverReadyCompletedCommits() }
    @discardableResult public func flushPendingCommits() -> Bool { core.flushPendingCommits() }

    public func enqueueSaveState(identity: OriginalFileIdentity, state: PhotoEditState?, clearsProcessingMigration: Bool = false,
                               postNotification: Bool = true, chainIfUndeliveredFailure: Bool = false,
                               completion: ((Result<MacPhotoEditRecord, Error>) -> Void)? = nil) throws {
        if let state { try EditRecordCodec.validateState(state, isMac: true) }
        core.enqueueCommit(key: identity.path, postDelivery: postNotification, chainIfUndeliveredFailure: chainIfUndeliveredFailure, operation: { [weak self] in
            guard let self else { throw AdjustmentCommitError.expired }
            let pair = try self.performSaveStateCore(identity: identity, state: state, clearsProcessingMigration: clearsProcessingMigration)
            return (pair.record, pair.notification.map { n in { [weak self] in self?.postPreparedRecordsChanged(n) } })
        }, completion: completion)
    }

    private func withSyncLockedEnvelope<T>(clearingKeys: @escaping (T) -> [String] = { _ in [] }, _ body: (inout EditRegistryEnvelope) throws -> T) throws -> T {
        try core.performSync(clearingFailedKeys: clearingKeys) {
            try core.withWriteLock {
                var envelope = try core.readEnvelope(allowCache: false, holdingWriteLock: true)
                return try body(&envelope)
            }
        }
    }

    public func commitProcessingMigration(expected: MacPhotoEditRecord, candidate: PhotoEditState?, quality: ProcessingMigrationQuality) throws -> MacPhotoEditRecord {
        if let sqlStore {
            let result = try core.performSync {
                try core.withWriteLock {
                    try expected.identity.requireCurrent()
                    guard try coreSnapshot(identity: expected.identity, sqlStore: sqlStore) == expected,
                          let original = expected.state else { throw AdjustmentCommitError.expired }
                    guard original.settings.processing.version <= 2, quality.isValid else { throw AdjustmentCommitError.expired }
                    if let existing = Self.tryParseMigration(try sqlStore.getMigration(photoKey: expected.identity.path), identity: expected.identity),
                       !existing.receipt.shouldAttempt(current: original, sourceVersion: original.settings.processing.version) {
                        throw AdjustmentCommitError.expired
                    }
                    if let candidate {
                        try EditRecordCodec.validateState(candidate, isMac: true)
                        guard candidate.settings.processing == .v3, quality.passes else { throw AdjustmentCommitError.expired }
                    }
                    let receipt = ProcessingMigrationReceipt(status: candidate == nil ? .kept : .migrated, original: original, quality: quality)
                    let stored = StoredMigration(identity: expected.identity, receipt: receipt)
                    let migData = try Self.makeLegacyV1Encoder().encode(stored)
                    try runCustomWriteHook()
                    if let candidate {
                        try upsertCoreRecord(identity: expected.identity, state: candidate, sqlStore: sqlStore)
                    }
                    try sqlStore.upsertMigration(photoKey: expected.identity.path, migrationJSON: String(decoding: migData, as: UTF8.self))
                    recordCoreWriteFingerprint(sqlStore)
                    return try coreSnapshot(identity: expected.identity, sqlStore: sqlStore)
                }
            }
            if let candidate, expected.state != candidate { postPreparedRecordsChanged(Self.prepareRecordsChanged([expected.identity.path: result])) }
            return result
        }
        let result = try withSyncLockedEnvelope { updated in
            try expected.identity.requireCurrent()
            guard try snapshot(identity: expected.identity, registry: updated) == expected, let original = expected.state else { throw AdjustmentCommitError.expired }
            let enc = Self.makeLegacyV1Encoder()
            try EditRecordCodec.commitMigration(
                core: core, key: expected.identity.path, identity: expected.identity, original: original, candidate: candidate, quality: quality,
                maxSourceVersion: 2, isMac: true, existingMigration: { Self.tryParseMigration($0.processingMigrations?[expected.identity.path], identity: expected.identity) },
                encodeRecord: { try Self.encodeRecord(expected.identity, state: $0) }, encodeMigration: { try enc.encode($0) }
            )
            return try snapshot(identity: expected.identity, registry: try core.readEnvelope(allowCache: false, holdingWriteLock: true))
        }
        if let candidate, expected.state != candidate { postPreparedRecordsChanged(Self.prepareRecordsChanged([expected.identity.path: result])) }
        return result
    }

    public func rollbackProcessingMigration(expected: MacPhotoEditRecord) throws -> MacPhotoEditRecord {
        let isX3f = URL(fileURLWithPath: expected.identity.path).pathExtension.lowercased() == "x3f"
        if let sqlStore {
            let result = try core.performSync {
                try core.withWriteLock {
                    try expected.identity.requireCurrent()
                    guard try coreSnapshot(identity: expected.identity, sqlStore: sqlStore) == expected,
                          let stored = Self.tryParseMigration(try sqlStore.getMigration(photoKey: expected.identity.path), identity: expected.identity) else {
                        throw AdjustmentCommitError.expired
                    }
                    var receipt = stored.receipt
                    guard receipt.status == .migrated else { throw AdjustmentCommitError.expired }
                    let restored = receipt.original.repairingLegacyNormalX3f(isX3f: isX3f).state
                    try EditRecordCodec.validateState(restored, isMac: true)
                    receipt.status = .rolledBack
                    let updatedMig = StoredMigration(identity: expected.identity, receipt: receipt)
                    let migData = try Self.makeLegacyV1Encoder().encode(updatedMig)
                    try runCustomWriteHook()
                    try upsertCoreRecord(identity: expected.identity, state: restored, sqlStore: sqlStore)
                    try sqlStore.upsertMigration(photoKey: expected.identity.path, migrationJSON: String(decoding: migData, as: UTF8.self))
                    recordCoreWriteFingerprint(sqlStore)
                    return try coreSnapshot(identity: expected.identity, sqlStore: sqlStore)
                }
            }
            if expected.state != result.state { postPreparedRecordsChanged(Self.prepareRecordsChanged([expected.identity.path: result])) }
            return result
        }
        let result = try withSyncLockedEnvelope { updated in
            try expected.identity.requireCurrent()
            guard try snapshot(identity: expected.identity, registry: updated) == expected,
                  let stored = Self.tryParseMigration(updated.processingMigrations?[expected.identity.path], identity: expected.identity) else { throw AdjustmentCommitError.expired }
            let enc = Self.makeLegacyV1Encoder()
            try EditRecordCodec.rollbackMigration(
                core: core, key: expected.identity.path, isMac: true, isX3f: isX3f, envelope: &updated, stored: stored,
                encodeRecord: { try Self.encodeRecord(expected.identity, state: $0) }, encodeMigration: { try enc.encode($0) }
            )
            return try snapshot(identity: expected.identity, registry: updated)
        }
        if expected.state != result.state { postPreparedRecordsChanged(Self.prepareRecordsChanged([expected.identity.path: result])) }
        return result
    }

    func rawSnapshot(identity: OriginalFileIdentity, registry: EditRegistryEnvelope) throws -> MacPhotoEditRecord {
        guard let raw = registry.records[identity.path] else { return MacPhotoEditRecord(identity: identity, state: nil) }
        let record = try Self.parseRecord(raw)
        return MacPhotoEditRecord(identity: identity, state: record.identity.matchesSameFile(as: identity) ? record.state : nil)
    }

    private func snapshot(identity: OriginalFileIdentity, registry: EditRegistryEnvelope) throws -> MacPhotoEditRecord {
        try rawSnapshot(identity: identity, registry: registry).repairingLegacyNormalX3f().record
    }

    public func save(_ url: URL, state: PhotoEditState) throws { try save([url], state: state) }
    public func save(_ urls: [URL], state: PhotoEditState) throws {
        if let sqlStore {
            let prepared = try core.performSync(clearingFailedKeys: { Array($0?.changes.keys ?? [:].keys) }) {
                try core.withWriteLock { () -> PreparedRecordsChange? in
                    try EditRecordCodec.validateState(state, isMac: true)
                    var changed = [String: MacPhotoEditRecord]()
                    for url in urls {
                        let identity = try OriginalFileIdentity(url)
                        if try rawCoreSnapshot(identity: identity, sqlStore: sqlStore).state == state { continue }
                        changed[identity.path] = MacPhotoEditRecord(identity: identity, state: state)
                    }
                    if !changed.isEmpty {
                        try runCustomWriteHook()
                        for (_, rec) in changed {
                            try upsertCoreRecord(identity: rec.identity, state: state, sqlStore: sqlStore)
                        }
                        recordCoreWriteFingerprint(sqlStore)
                    }
                    return Self.prepareRecordsChanged(changed)
                }
            }
            postPreparedRecordsChanged(prepared)
            return
        }
        let prepared = try withSyncLockedEnvelope(clearingKeys: { Array($0?.changes.keys ?? [:].keys) }) { updated -> PreparedRecordsChange? in
            try EditRecordCodec.validateState(state, isMac: true)
            var changed = [String: MacPhotoEditRecord]()
            for url in urls {
                let identity = try OriginalFileIdentity(url)
                if try rawSnapshot(identity: identity, registry: updated).state == state { continue }
                updated.records[identity.path] = try Self.encodeRecord(identity, state: state)
                changed[identity.path] = MacPhotoEditRecord(identity: identity, state: state)
            }
            if !changed.isEmpty { try core.writeEnvelope(&updated) }
            return Self.prepareRecordsChanged(changed)
        }
        postPreparedRecordsChanged(prepared)
    }

    private func performSaveStateCore(
        identity: OriginalFileIdentity,
        state: PhotoEditState?,
        clearsProcessingMigration: Bool,
        expected: MacPhotoEditRecord? = nil,
        provenance: EditProvenance? = nil,
        autoSnapshot: PreAgentAutoSnapshotOptions? = nil
    ) throws -> (record: MacPhotoEditRecord, notification: PreparedRecordsChange?) {
        if let sqlStore {
            var stateChanged = false
            let result = try core.withWriteLock { () -> MacPhotoEditRecord in
                if let state { try EditRecordCodec.validateState(state, isMac: true) }
                try identity.requireCurrent()
                let rawCurrent = try rawCoreSnapshot(identity: identity, sqlStore: sqlStore)
                let current = rawCurrent.repairingLegacyNormalX3f().record
                if let expected { guard current == expected else { throw AdjustmentCommitError.expired } }
                stateChanged = rawCurrent.state != state
                let hasMigration = (try sqlStore.getMigration(photoKey: identity.path)) != nil
                let clearsMigration = clearsProcessingMigration && hasMigration
                guard stateChanged || clearsMigration || provenance != nil else { return current }
                try runCustomWriteHook()
                if let autoSnapshot {
                    _ = try createOrReusePreAgentSnapshotLocked(
                        photoKey: identity.path,
                        preEditState: rawCurrent.state,
                        options: autoSnapshot,
                        sqlStore: sqlStore
                    )
                }
                if let state {
                    if clearsMigration {
                        try sqlStore.deleteEdit(photoKey: identity.path, writeTombstone: false, clearMigration: true)
                    }
                    try upsertCoreRecord(identity: identity, state: state, sqlStore: sqlStore, provenance: provenance)
                } else {
                    try sqlStore.deleteEdit(photoKey: identity.path, writeTombstone: false, clearMigration: clearsMigration)
                }
                recordCoreWriteFingerprint(sqlStore)
                return MacPhotoEditRecord(identity: identity, state: state)
            }
            return (result, stateChanged ? Self.prepareRecordsChanged([identity.path: result]) : nil)
        }
        var stateChanged = false
        let result = try core.withWriteLock {
            if let state { try EditRecordCodec.validateState(state, isMac: true) }
            var updated = try core.readEnvelope(allowCache: false, holdingWriteLock: true)
            try identity.requireCurrent()
            let rawCurrent = try rawSnapshot(identity: identity, registry: updated)
            let current = rawCurrent.repairingLegacyNormalX3f().record
            if let expected { guard current == expected else { throw AdjustmentCommitError.expired } }
            stateChanged = rawCurrent.state != state
            let clearsMigration = clearsProcessingMigration && updated.processingMigrations?[identity.path] != nil
            guard stateChanged || clearsMigration else { return current }
            if let state {
                let encoded = try Self.encodeRecord(identity, state: state)
                updated.records[identity.path] = EditRecordCodec.mergingUnknownFields(
                    from: updated.records[identity.path],
                    into: encoded,
                    hasIdentityWrapper: true
                )
            }
            else { updated.records.removeValue(forKey: identity.path) }
            if clearsMigration {
                updated.processingMigrations?.removeValue(forKey: identity.path)
                if updated.processingMigrations?.isEmpty == true { updated.processingMigrations = nil }
            }
            try core.writeEnvelope(&updated)
            return MacPhotoEditRecord(identity: identity, state: state)
        }
        return (result, stateChanged ? Self.prepareRecordsChanged([identity.path: result]) : nil)
    }

    @discardableResult
    public func saveState(
        identity: OriginalFileIdentity,
        state: PhotoEditState?,
        clearsProcessingMigration: Bool = false,
        provenance: EditProvenance? = nil,
        autoSnapshot: PreAgentAutoSnapshotOptions? = nil
    ) throws -> MacPhotoEditRecord {
        let pair = try core.performSync(clearingFailedKeys: { _ in [identity.path] }) {
            try performSaveStateCore(
                identity: identity,
                state: state,
                clearsProcessingMigration: clearsProcessingMigration,
                provenance: provenance,
                autoSnapshot: autoSnapshot
            )
        }
        postPreparedRecordsChanged(pair.notification); return pair.record
    }

    public func provenance(for url: URL) throws -> EditProvenance? {
        guard let sqlStore else { return nil }
        let identity = try OriginalFileIdentity(url)
        return try sqlStore.getEdit(photoKey: identity.path, includeTombstone: false)?.provenance
    }

    @discardableResult
    public func ensurePreAgentBaselineSnapshot(
        for identity: OriginalFileIdentity,
        options: PreAgentAutoSnapshotOptions,
        unsavedState: PhotoEditState? = nil
    ) throws -> EditSnapshotEntry {
        guard let sqlStore else { throw EditSnapshotError.storeUnavailable }
        return try core.performSync {
            try core.withWriteLock {
                let preState = try? rawCoreSnapshot(identity: identity, sqlStore: sqlStore).state
                let entry = try createOrReusePreAgentSnapshotLocked(
                    photoKey: identity.path,
                    preEditState: preState ?? unsavedState,
                    options: options,
                    sqlStore: sqlStore
                )
                recordCoreWriteFingerprint(sqlStore)
                return entry
            }
        }
    }

    @discardableResult public func saveTransferredState(_ state: PhotoEditState, expected: MacPhotoEditRecord) throws -> MacPhotoEditRecord {
        let pair = try core.performSync(clearingFailedKeys: { _ in [expected.identity.path] }) {
            try performSaveStateCore(identity: expected.identity, state: state, clearsProcessingMigration: false, expected: expected)
        }
        postPreparedRecordsChanged(pair.notification); return pair.record
    }

    @discardableResult public func resetToUnmodified(_ url: URL) throws -> MacPhotoEditRecord {
        if let sqlStore {
            let (result, prepared) = try core.performSync(clearingFailedKeys: { [$0.0.identity.path] }) {
                try core.withWriteLock { () -> (MacPhotoEditRecord, PreparedRecordsChange?) in
                    let identity = try OriginalFileIdentity(url)
                    let hadRecord = (try sqlStore.getEdit(photoKey: identity.path, includeTombstone: false)) != nil
                    let hadMigration = (try sqlStore.getMigration(photoKey: identity.path)) != nil
                    if hadRecord || hadMigration {
                        try runCustomWriteHook()
                        try sqlStore.deleteEdit(photoKey: identity.path, writeTombstone: false, clearMigration: true)
                        recordCoreWriteFingerprint(sqlStore)
                    }
                    let record = MacPhotoEditRecord(identity: identity, state: nil)
                    return (record, hadRecord ? Self.prepareRecordsChanged([identity.path: record]) : nil)
                }
            }
            postPreparedRecordsChanged(prepared); return result
        }
        let (result, prepared) = try withSyncLockedEnvelope(clearingKeys: { [$0.0.identity.path] }) { updated in
            let identity = try OriginalFileIdentity(url)
            let hadRecord = updated.records.removeValue(forKey: identity.path) != nil
            let hadMigration = updated.processingMigrations?.removeValue(forKey: identity.path) != nil
            if updated.processingMigrations?.isEmpty == true { updated.processingMigrations = nil }
            if hadRecord || hadMigration { try core.writeEnvelope(&updated) }
            let record = MacPhotoEditRecord(identity: identity, state: nil)
            return (record, hadRecord ? Self.prepareRecordsChanged([identity.path: record]) : nil)
        }
        postPreparedRecordsChanged(prepared); return result
    }

}
