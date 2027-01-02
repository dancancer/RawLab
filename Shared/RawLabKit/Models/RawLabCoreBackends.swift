import Foundation

public struct CoreBackendError: Error, Sendable {
    public let status: Int32
    public let reason: String
    public let message: String

    public var isCancelled: Bool { reason == "cancelled" }

    public init(status: Int32, reason: String = "", message: String) {
        self.status = status
        self.reason = reason
        self.message = message
    }
}


public enum EditSourceKind: String, Codable, Equatable, Sendable, CaseIterable {
    case user
    case agentMCP = "agent_mcp"
    case agentCLI = "agent_cli"
    case agentAssistant = "agent_assistant"
}

public struct EditProvenance: Codable, Equatable, Sendable {
    public static let maxSourceNoteScalarCount = 512

    public let sourceKind: EditSourceKind
    public let sourceNote: String
    public let sourceTimestampMs: Int64

    public init(
        sourceKind: EditSourceKind = .user,
        sourceNote: String = "",
        sourceTimestampMs: Int64 = 0
    ) {
        self.sourceKind = sourceKind
        self.sourceNote = Self.normalizedNote(sourceNote)
        self.sourceTimestampMs = max(0, sourceTimestampMs)
    }

    public static func normalizedNote(_ raw: String) -> String {
        let cleaned = raw.replacingOccurrences(of: "\0", with: "")
        if cleaned.unicodeScalars.count <= maxSourceNoteScalarCount {
            return cleaned
        }
        return String(String.UnicodeScalarView(cleaned.unicodeScalars.prefix(maxSourceNoteScalarCount)))
    }

    public static func validated(
        sourceKind: EditSourceKind,
        sourceNote: String,
        sourceTimestampMs: Int64
    ) throws -> EditProvenance {
        guard !sourceNote.unicodeScalars.contains("\0") else {
            throw CoreBackendError(status: 2, reason: "invalid_argument", message: "source_note must not contain NUL bytes")
        }
        guard sourceNote.unicodeScalars.count <= maxSourceNoteScalarCount else {
            throw CoreBackendError(status: 2, reason: "invalid_argument", message: "source_note must not exceed 512 characters")
        }
        guard sourceTimestampMs >= 0 else {
            throw CoreBackendError(status: 2, reason: "invalid_argument", message: "source_timestamp_ms must be non-negative")
        }
        return EditProvenance(sourceKind: sourceKind, sourceNote: sourceNote, sourceTimestampMs: sourceTimestampMs)
    }
}

public struct PreAgentAutoSnapshotOptions: Equatable, Sendable {
    public let sessionID: String?
    public let snapshotName: String?
    public let rendition: EditSnapshotRendition?

    public init(
        sessionID: String? = nil,
        snapshotName: String? = nil,
        rendition: EditSnapshotRendition? = nil
    ) {
        self.sessionID = sessionID
        self.snapshotName = snapshotName
        self.rendition = rendition
    }
}

public struct CoreEditStoreEntry: Sendable {
    public let photoKey: String
    public let platformKind: String
    public let identityJSON: Data
    public let stateJSON: Data
    public let unknownSlicesJSON: Data
    public let rawUnusableBlob: String
    public let isUnusable: Bool
    public let deletedTombstone: Bool
    public let updatedAtMs: Int64
    public let provenance: EditProvenance

    public init(
        photoKey: String,
        platformKind: String,
        identityJSON: Data,
        stateJSON: Data,
        unknownSlicesJSON: Data,
        rawUnusableBlob: String,
        isUnusable: Bool,
        deletedTombstone: Bool,
        updatedAtMs: Int64,
        provenance: EditProvenance = EditProvenance()
    ) {
        self.photoKey = photoKey
        self.platformKind = platformKind
        self.identityJSON = identityJSON
        self.stateJSON = stateJSON
        self.unknownSlicesJSON = unknownSlicesJSON
        self.rawUnusableBlob = rawUnusableBlob
        self.isUnusable = isUnusable
        self.deletedTombstone = deletedTombstone
        self.updatedAtMs = updatedAtMs
        self.provenance = provenance
    }
}

public struct CoreEditStoreList: Sendable {
    public let keys: [String]
    public let deleted: [String]
    public let unusable: [String]

    public init(keys: [String], deleted: [String], unusable: [String]) {
        self.keys = keys
        self.deleted = deleted
        self.unusable = unusable
    }
}

public struct CoreEditSnapshotRecord: Codable, Equatable, Sendable {
    public let snapshotID: String
    public let photoKey: String
    public let rendition: String
    public let name: String
    public let schemaVersion: Int
    public let payloadJSON: Data
    public let createdAtMs: Int64
    public let updatedAtMs: Int64

    public init(
        snapshotID: String,
        photoKey: String,
        rendition: String,
        name: String,
        schemaVersion: Int,
        payloadJSON: Data,
        createdAtMs: Int64,
        updatedAtMs: Int64
    ) {
        self.snapshotID = snapshotID
        self.photoKey = photoKey
        self.rendition = rendition
        self.name = name
        self.schemaVersion = schemaVersion
        self.payloadJSON = payloadJSON
        self.createdAtMs = createdAtMs
        self.updatedAtMs = updatedAtMs
    }
}

public struct CoreQuarantinedSnapshot: Codable, Equatable, Sendable {
    public let snapshotID: String
    public let photoKey: String
    public let rendition: String
    public let name: String
    public let reason: String
    public let rawUnusableBlob: String

    public init(
        snapshotID: String,
        photoKey: String,
        rendition: String,
        name: String,
        reason: String,
        rawUnusableBlob: String
    ) {
        self.snapshotID = snapshotID
        self.photoKey = photoKey
        self.rendition = rendition
        self.name = name
        self.reason = reason
        self.rawUnusableBlob = rawUnusableBlob
    }
}

public struct CoreEditSnapshotList: Codable, Equatable, Sendable {
    public let schemaVersion: Int
    public let photoKey: String
    public let rendition: String?
    public let snapshots: [CoreEditSnapshotRecord]
    public let quarantined: [CoreQuarantinedSnapshot]

    public init(
        schemaVersion: Int = 2,
        photoKey: String,
        rendition: String?,
        snapshots: [CoreEditSnapshotRecord],
        quarantined: [CoreQuarantinedSnapshot]
    ) {
        self.schemaVersion = schemaVersion
        self.photoKey = photoKey
        self.rendition = rendition
        self.snapshots = snapshots
        self.quarantined = quarantined
    }
}

public struct CoreEditStoreBackupDomainResult: Equatable, Sendable {
    public let status: String
    public let date: String
    public let path: String
    public let error: String

    public init(status: String, date: String, path: String = "", error: String = "") {
        self.status = status
        self.date = date
        self.path = path
        self.error = error
    }
}

public struct CoreEditStoreBackupResult: Equatable, Sendable {
    public let edits: CoreEditStoreBackupDomainResult
    public let presets: CoreEditStoreBackupDomainResult

    public init(edits: CoreEditStoreBackupDomainResult, presets: CoreEditStoreBackupDomainResult) {
        self.edits = edits
        self.presets = presets
    }
}

public struct CoreEditStoreRecoveryNotice: Equatable, Sendable {
    public let recoveredFromBackup: Bool
    public let backupDate: String
    public let quarantinedFile: String

    public init(recoveredFromBackup: Bool, backupDate: String, quarantinedFile: String) {
        self.recoveredFromBackup = recoveredFromBackup
        self.backupDate = backupDate
        self.quarantinedFile = quarantinedFile
    }
}

public enum CoreEditResolutionKind: String, Equatable, Sendable {
    case exact
    case relinked
    case copied
    case needsDecision = "needs_decision"
    case none
}

public struct CoreEditResolveResult: Sendable {
    public let resolution: CoreEditResolutionKind
    public let found: Bool
    public let matchedFromKey: String
    public let copiedSnapshotCount: Int
    public let record: CoreEditStoreEntry?
    public let previousRecord: CoreEditStoreEntry?
    public let currentFingerprint: String

    public init(
        resolution: CoreEditResolutionKind,
        found: Bool,
        matchedFromKey: String = "",
        copiedSnapshotCount: Int = 0,
        record: CoreEditStoreEntry? = nil,
        previousRecord: CoreEditStoreEntry? = nil,
        currentFingerprint: String = ""
    ) {
        self.resolution = resolution
        self.found = found
        self.matchedFromKey = matchedFromKey
        self.copiedSnapshotCount = copiedSnapshotCount
        self.record = record
        self.previousRecord = previousRecord
        self.currentFingerprint = currentFingerprint
    }
}

public struct CoreEditIndexEntry: Equatable, Sendable {
    public let photoKey: String
    public let lookupKey: String
    public let fileSize: UInt64
    public let mtimeNs: Int64
    public let hasEdit: Bool
    public let hasSnapshots: Bool

    public init(
        photoKey: String,
        lookupKey: String,
        fileSize: UInt64,
        mtimeNs: Int64,
        hasEdit: Bool,
        hasSnapshots: Bool
    ) {
        self.photoKey = photoKey
        self.lookupKey = lookupKey
        self.fileSize = fileSize
        self.mtimeNs = mtimeNs
        self.hasEdit = hasEdit
        self.hasSnapshots = hasSnapshots
    }
}

public struct CoreEditIndexList: Equatable, Sendable {
    public let entries: [CoreEditIndexEntry]
    public let candidateSizes: [UInt64]

    public init(entries: [CoreEditIndexEntry], candidateSizes: [UInt64]) {
        self.entries = entries
        self.candidateSizes = candidateSizes
    }
}

public struct CoreEditBackfillStepResult: Equatable, Sendable {
    public let processed: Int
    public let updated: Int
    public let skippedMissing: Int
    public let skippedCloudOnly: Int
    public let remainingEstimate: Int
    public let doneForSession: Bool

    public init(
        processed: Int,
        updated: Int,
        skippedMissing: Int,
        skippedCloudOnly: Int,
        remainingEstimate: Int,
        doneForSession: Bool
    ) {
        self.processed = processed
        self.updated = updated
        self.skippedMissing = skippedMissing
        self.skippedCloudOnly = skippedCloudOnly
        self.remainingEstimate = remainingEstimate
        self.doneForSession = doneForSession
    }
}

public protocol CoreEditStoreInstance: AnyObject {
    func notifySequence() throws -> UInt64
    func getEdit(photoKey: String, includeTombstone: Bool) throws -> CoreEditStoreEntry?
    func upsertEdit(photoKey: String, recordJSON: String) throws
    func deleteEdit(photoKey: String, writeTombstone: Bool, clearMigration: Bool) throws
    func listEdits() throws -> CoreEditStoreList
    func exportSnapshot() throws -> Data
    func getMigration(photoKey: String) throws -> Data?
    func upsertMigration(photoKey: String, migrationJSON: String) throws
    func listSnapshots(photoKey: String, rendition: String) throws -> CoreEditSnapshotList
    func createSnapshot(requestJSON: String) throws -> CoreEditSnapshotRecord
    func getSnapshot(snapshotID: String) throws -> CoreEditSnapshotRecord?
    func renameSnapshot(snapshotID: String, newName: String) throws -> CoreEditSnapshotRecord
    func deleteSnapshot(snapshotID: String) throws -> Bool
    func backupIfDue() throws -> CoreEditStoreBackupResult?
    func takeRecoveryNotice() throws -> CoreEditStoreRecoveryNotice?
    func resolveEdit(photoKey: String, currentIdentityJSON: String?, allowCloudDownload: Bool) throws -> CoreEditResolveResult?
    func resolveEditDecision(photoKey: String, currentIdentityJSON: String?, currentFingerprint: String?, adoptPrevious: Bool) throws -> CoreEditResolveResult?
    func listEditIndex() throws -> CoreEditIndexList?
    func backfillStep(maxItems: UInt32, shouldCancel: (() -> Bool)?) throws -> CoreEditBackfillStepResult?
}

public extension CoreEditStoreInstance {
    func backupIfDue() throws -> CoreEditStoreBackupResult? { nil }
    func takeRecoveryNotice() throws -> CoreEditStoreRecoveryNotice? { nil }
    func resolveEdit(photoKey: String, currentIdentityJSON: String?, allowCloudDownload: Bool) throws -> CoreEditResolveResult? { nil }
    func resolveEditDecision(photoKey: String, currentIdentityJSON: String?, currentFingerprint: String?, adoptPrevious: Bool) throws -> CoreEditResolveResult? { nil }
    func listEditIndex() throws -> CoreEditIndexList? { nil }
    func backfillStep(maxItems: UInt32, shouldCancel: (() -> Bool)?) throws -> CoreEditBackfillStepResult? { nil }
}

public protocol CoreEditStoreFactory: AnyObject {
    func open(directory: URL, isMac: Bool) throws -> CoreEditStoreInstance?
}

public protocol CorePresetStoreInstance: AnyObject {
    func notifySequence() throws -> UInt64
    func upsertPreset(requestJSON: String) throws -> Data
    func getPreset(id: String) throws -> Data?
    func listPresets() throws -> Data
    func deletePreset(id: String, retireID: Bool) throws -> Bool
    func retirePresetID(_ id: String) throws
}

public protocol CorePresetStoreFactory: AnyObject {
    func open(directory: URL) throws -> CorePresetStoreInstance?
}


public protocol CoreTransferBackend: AnyObject {
    func validatePayloadJSON(_ json: String) throws -> String
    func captureTransferJSON(requestJSON: String) throws -> String
    func prepareTransferJSON(payloadJSON: String, targetJSON: String) throws -> String
    func prepareHDRTransferJSON(payloadJSON: String, targetJSON: String, cameraRaw: Bool) throws -> String
    func captureHDRBatchPayloadJSON(requestJSON: String) throws -> String
    func hdrToLegacyPayloadJSON(_ payloadJSON: String) throws -> String
    func summarizePayloadJSON(_ payloadJSON: String) throws -> String
    func scaleRefinementValueJSON(fieldID: String, valueJSON: String, strength: Double) throws -> String
}

public protocol CoreEditRecipeBackend: AnyObject {
    func validateJSON(_ json: String) throws
    func canonicalizeJSON(_ json: String) throws -> String
    func toTransferPayloadJSON(_ recipeJSON: String) throws -> String
}

public protocol CoreBatchJournalInstance: AnyObject {
    func saveJobJSON(_ jobJSON: String) throws -> String
    func recordRowJSON(_ jobJSON: String, rowIndex: Int) throws
    func loadJobJSON(id: String) throws -> String?
    func pendingJobIDs() throws -> [String]
    func quarantine(id: String) throws -> [String]
    func discard(id: String) throws
}

public protocol CoreBatchJournalBackend: AnyObject {
    func open(directory: URL) throws -> CoreBatchJournalInstance
    func validateJobJSON(_ jobJSON: String) throws
    func isFutureBytes(_ data: Data, maxJobVersion: Int32) -> Bool
}

public protocol CoreDiagnosticsStoreInstance: AnyObject {
    func setSessionMeta(sessionID: String, startedAtISO: String, recordingActive: Bool) throws
    func setExtraPathsJSON(_ json: String) throws
    func addBreadcrumb(level: String, category: String, stage: String, message: String, contextJSON: String?, timestampISO: String?) throws
    func recordErrorJSON(_ errorJSON: String) throws
    func clear() throws
    func buildBundleJSON(userNote: String?, reportIDOverride: String?, createdAtISO: String?) throws -> String
    func buildSLSPayloadJSON(userNote: String?, reportIDOverride: String?, createdAtISO: String?) throws -> String
}

public protocol CoreDiagnosticsBackend: AnyObject {
    func generateReportID(epochSeconds: Int64) throws -> String
    func isValidReportID(_ id: String) -> Bool
    func redactText(_ input: String, maxLength: Int, extraPathsJSON: String?) throws -> String
    func validateSLSEndpoint(_ endpoint: String, allowLoopback: Bool) throws -> String
    func createStore(envJSON: String?, maxBreadcrumbs: Int, maxBreadcrumbBytes: Int, errorCapacity: Int) throws -> CoreDiagnosticsStoreInstance
}

public protocol CoreAIModelPackageBackend: AnyObject {
    func validateCatalogJSON(_ json: String, platform: String?, allowLoopback: Bool) throws -> String
    func verifyArchive(path: URL, descriptorJSON: String) throws
    func verifyInstalledPackage(dir: URL, descriptorJSON: String, verifyHashes: Bool) throws
    func checkDiskSpace(storageRoot: URL, descriptorJSON: String, marginBytes: UInt64) throws -> (sufficient: Bool, required: UInt64, available: UInt64)
    func cleanupStaleTemp(storageRoot: URL) throws
}

public enum CoreFileKind: Int32, Equatable, Sendable {
    case unknown = 0
    case raw = 1
    case raster = 2
}

public enum CoreFileContainer: Int32, Equatable, Sendable {
    case unknown = 0
    case jpeg = 1
    case png = 2
    case heif = 3
    case tiff = 4
    case dng = 5
    case x3f = 6
    case raf = 7
    case crw = 8
    case cr3 = 9
    case rawTiff = 10
    case specialRaw = 11
}

public struct CoreFileDetection: Equatable, Sendable {
    public let kind: CoreFileKind
    public let container: CoreFileContainer

    public init(kind: CoreFileKind, container: CoreFileContainer) {
        self.kind = kind
        self.container = container
    }
}

public protocol CoreFileDetectBackend: AnyObject {
    func detectFile(at url: URL, hintName: String?, hintMime: String?) -> CoreFileDetection?
}

public protocol CoreXmpImportBackend: AnyObject {
    func inspectFile(at url: URL) throws -> XmpInspectionResult
    func inspectBytes(_ data: Data, sourceName: String) throws -> XmpInspectionResult
    func convertEnhancedProfileFile(at url: URL) throws -> XmpEnhancedProfileConversion
    func convertEnhancedProfileBytes(_ data: Data, sourceName: String) throws -> XmpEnhancedProfileConversion
}


public enum RawLabCoreBackends {
    private static let lock = NSLock()
    private static var _editStore: CoreEditStoreFactory?
    private static var _presetStore: CorePresetStoreFactory?
    private static var _transfer: CoreTransferBackend?
    private static var _editRecipe: CoreEditRecipeBackend?
    private static var _batchJournal: CoreBatchJournalBackend?
    private static var _diagnostics: CoreDiagnosticsBackend?
    private static var _aiModelPackage: CoreAIModelPackageBackend?
    private static var _xmpImport: CoreXmpImportBackend?
    private static var _fileDetect: CoreFileDetectBackend?
    private static var _waveletDenoiseAvailableProvider: (() -> Bool)?
    private static var _defaultNewToneCurveAlgorithmProvider: (() -> ToneCurveAlgorithm)?

    public static var waveletDenoiseAvailableProvider: (() -> Bool)? {
        get { lock.lock(); defer { lock.unlock() }; return _waveletDenoiseAvailableProvider }
        set { lock.lock(); defer { lock.unlock() }; _waveletDenoiseAvailableProvider = newValue }
    }

    public static var waveletDenoiseAvailable: Bool {
        let provider: (() -> Bool)? = { lock.lock(); defer { lock.unlock() }; return _waveletDenoiseAvailableProvider }()
        return provider?() ?? true
    }

    public static var defaultNewToneCurveAlgorithmProvider: (() -> ToneCurveAlgorithm)? {
        get { lock.lock(); defer { lock.unlock() }; return _defaultNewToneCurveAlgorithmProvider }
        set { lock.lock(); defer { lock.unlock() }; _defaultNewToneCurveAlgorithmProvider = newValue }
    }

    public static var defaultNewToneCurveAlgorithm: ToneCurveAlgorithm {
        let provider: (() -> ToneCurveAlgorithm)? = {
            lock.lock(); defer { lock.unlock() }
            return _defaultNewToneCurveAlgorithmProvider
        }()
        return provider?() ?? .perChannel
    }

    /// 供测试或离屏预览在作用域内临时覆盖新建曲线默认算法开关，退出后自动还原。
    public static func withDefaultNewToneCurveAlgorithm<T>(
        _ algorithm: ToneCurveAlgorithm,
        _ body: () throws -> T
    ) rethrows -> T {
        let previous = defaultNewToneCurveAlgorithmProvider
        defaultNewToneCurveAlgorithmProvider = { algorithm }
        defer { defaultNewToneCurveAlgorithmProvider = previous }
        return try body()
    }

    public static var editStore: CoreEditStoreFactory? {
        get { lock.lock(); defer { lock.unlock() }; return _editStore }
        set { lock.lock(); defer { lock.unlock() }; _editStore = newValue }
    }

    public static var presetStore: CorePresetStoreFactory? {
        get { lock.lock(); defer { lock.unlock() }; return _presetStore }
        set { lock.lock(); defer { lock.unlock() }; _presetStore = newValue }
    }

    public static var transfer: CoreTransferBackend? {
        get { lock.lock(); defer { lock.unlock() }; return _transfer }
        set { lock.lock(); defer { lock.unlock() }; _transfer = newValue }
    }

    public static var editRecipe: CoreEditRecipeBackend? {
        get { lock.lock(); defer { lock.unlock() }; return _editRecipe }
        set { lock.lock(); defer { lock.unlock() }; _editRecipe = newValue }
    }

    public static var batchJournal: CoreBatchJournalBackend? {
        get { lock.lock(); defer { lock.unlock() }; return _batchJournal }
        set { lock.lock(); defer { lock.unlock() }; _batchJournal = newValue }
    }

    public static var diagnostics: CoreDiagnosticsBackend? {
        get { lock.lock(); defer { lock.unlock() }; return _diagnostics }
        set { lock.lock(); defer { lock.unlock() }; _diagnostics = newValue }
    }

    public static var aiModelPackage: CoreAIModelPackageBackend? {
        get { lock.lock(); defer { lock.unlock() }; return _aiModelPackage }
        set { lock.lock(); defer { lock.unlock() }; _aiModelPackage = newValue }
    }

    public static var xmpImport: CoreXmpImportBackend? {
        get { lock.lock(); defer { lock.unlock() }; return _xmpImport }
        set { lock.lock(); defer { lock.unlock() }; _xmpImport = newValue }
    }

    public static var fileDetect: CoreFileDetectBackend? {
        get { lock.lock(); defer { lock.unlock() }; return _fileDetect }
        set { lock.lock(); defer { lock.unlock() }; _fileDetect = newValue }
    }
}
