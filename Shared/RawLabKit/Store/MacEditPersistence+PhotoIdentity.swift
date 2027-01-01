import Foundation
import os

public struct MacPhotoIdentityResolution: @unchecked Sendable {
    public let record: MacPhotoEditRecord
    public let resolution: CoreEditResolutionKind
    public let matchedFromKey: String
    public let copiedSnapshotCount: Int
    public let currentFingerprint: String

    public var needsDecision: Bool { resolution == .needsDecision }

    public init(
        record: MacPhotoEditRecord,
        resolution: CoreEditResolutionKind,
        matchedFromKey: String = "",
        copiedSnapshotCount: Int = 0,
        currentFingerprint: String = ""
    ) {
        self.record = record
        self.resolution = resolution
        self.matchedFromKey = matchedFromKey
        self.copiedSnapshotCount = copiedSnapshotCount
        self.currentFingerprint = currentFingerprint
    }
}

// 协调 Mac 端空闲后台补算旧编辑记录的内容指纹：全进程同一时刻只跑一条循环，导出时暂停，出错记诊断即停。
final class EditStoreBackfillCoordinator: @unchecked Sendable {
    static let shared = EditStoreBackfillCoordinator()

    private struct Session {
        let id: UUID
        let ownerID: ObjectIdentifier
        weak var owner: MacEditPersistence?
        let stepInterval: TimeInterval
        let maxItemsPerStep: UInt32
        let onStep: (@Sendable (CoreEditBackfillStepResult, Bool) -> Void)?
        let onFinished: (@Sendable (Bool) -> Void)?
    }

    private let queue = DispatchQueue(label: "com.rawlab.mac.edit-store-backfill", qos: .background)
    private let lock = NSLock()
    private var activeSession: Session?
    private var scheduledWork: DispatchWorkItem?
    private var pausedOwners = Set<ObjectIdentifier>()
    private var waitingForResume = false

    func start(
        owner: MacEditPersistence,
        initialDelay: TimeInterval = 5.0,
        stepInterval: TimeInterval = 0.2,
        maxItemsPerStep: UInt32 = 16,
        onStep: (@Sendable (CoreEditBackfillStepResult, Bool) -> Void)? = nil,
        onFinished: (@Sendable (Bool) -> Void)? = nil
    ) {
        guard owner.sqlStore != nil else { return }
        let session = Session(
            id: UUID(),
            ownerID: ObjectIdentifier(owner),
            owner: owner,
            stepInterval: max(0, stepInterval),
            maxItemsPerStep: max(1, maxItemsPerStep),
            onStep: onStep,
            onFinished: onFinished
        )
        lock.lock()
        scheduledWork?.cancel()
        scheduledWork = nil
        activeSession = session
        waitingForResume = false
        let delay = max(0, initialDelay)
        scheduleLocked(sessionID: session.id, after: delay)
        lock.unlock()
    }

    func setPaused(_ paused: Bool, ownerID: ObjectIdentifier) {
        lock.lock()
        if paused {
            pausedOwners.insert(ownerID)
            scheduledWork?.cancel()
            scheduledWork = nil
            if activeSession != nil {
                waitingForResume = true
            }
        } else {
            pausedOwners.remove(ownerID)
            if pausedOwners.isEmpty, waitingForResume, let session = activeSession {
                waitingForResume = false
                scheduleLocked(sessionID: session.id, after: session.stepInterval)
            }
        }
        lock.unlock()
    }

    func stop(ownerID: ObjectIdentifier? = nil) {
        lock.lock()
        if let ownerID {
            pausedOwners.remove(ownerID)
            if activeSession?.ownerID == ownerID {
                scheduledWork?.cancel()
                scheduledWork = nil
                activeSession = nil
                waitingForResume = false
            } else if pausedOwners.isEmpty, waitingForResume, let session = activeSession {
                waitingForResume = false
                scheduleLocked(sessionID: session.id, after: session.stepInterval)
            }
        } else {
            scheduledWork?.cancel()
            scheduledWork = nil
            activeSession = nil
            waitingForResume = false
            pausedOwners.removeAll()
        }
        lock.unlock()
    }

    func isActive(for ownerID: ObjectIdentifier) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return activeSession?.ownerID == ownerID
    }

    func drainCurrentStep() {
        queue.sync {}
    }

    private func shouldCancelStep(for sessionID: UUID) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard activeSession?.id == sessionID else { return true }
        return !pausedOwners.isEmpty
    }

    private func scheduleLocked(sessionID: UUID, after delay: TimeInterval) {
        scheduledWork?.cancel()
        let work = DispatchWorkItem { [weak self] in
            self?.runStep(sessionID: sessionID)
        }
        scheduledWork = work
        if delay <= 0 {
            queue.async(execute: work)
        } else {
            queue.asyncAfter(deadline: .now() + delay, execute: work)
        }
    }

    private func runStep(sessionID: UUID) {
        lock.lock()
        scheduledWork = nil
        guard let session = activeSession, session.id == sessionID else {
            lock.unlock()
            return
        }
        if !pausedOwners.isEmpty {
            waitingForResume = true
            lock.unlock()
            return
        }
        let owner = session.owner
        guard let owner, let sqlStore = owner.sqlStore else {
            activeSession = nil
            waitingForResume = false
            lock.unlock()
            session.onFinished?(false)
            return
        }
        lock.unlock()

        let ranOnMain = Thread.isMainThread
        do {
            guard let step = try sqlStore.backfillStep(
                maxItems: session.maxItemsPerStep,
                shouldCancel: { [weak self] in self?.shouldCancelStep(for: sessionID) ?? true }
            ) else {
                finishSession(sessionID: sessionID, stoppedByError: false, callback: session.onFinished)
                return
            }
            session.onStep?(step, ranOnMain)
            if step.doneForSession {
                finishSession(sessionID: sessionID, stoppedByError: false, callback: session.onFinished)
                return
            }
            lock.lock()
            if activeSession?.id == sessionID {
                if !pausedOwners.isEmpty {
                    waitingForResume = true
                } else {
                    scheduleLocked(sessionID: sessionID, after: session.stepInterval)
                }
            }
            lock.unlock()
        } catch {
            if let backendErr = error as? CoreBackendError, backendErr.isCancelled {
                lock.lock()
                if activeSession?.id == sessionID && !pausedOwners.isEmpty {
                    waitingForResume = true
                }
                lock.unlock()
                return
            }
            let message = "Photo identity backfill failed: \(error.localizedDescription)"
            MacEditPersistence.logger.warning("\(message, privacy: .public)")
            owner.diagnostics?.record(error as NSError, operation: .editPersistence, stage: "photoIdentityBackfill")
            owner.onDiagnostic?(message)
            finishSession(sessionID: sessionID, stoppedByError: true, callback: session.onFinished)
        }
    }

    private func finishSession(
        sessionID: UUID,
        stoppedByError: Bool,
        callback: (@Sendable (Bool) -> Void)?
    ) {
        var didFinish = false
        lock.lock()
        if activeSession?.id == sessionID {
            scheduledWork?.cancel()
            scheduledWork = nil
            activeSession = nil
            waitingForResume = false
            didFinish = true
        }
        lock.unlock()
        if didFinish {
            callback?(stoppedByError)
        }
    }
}

public extension MacEditPersistence {
    private static let sessionDecisionLock = NSLock()
    // 勾选“其余照片也这样处理”后的本会话决定，按编辑库目录隔离，缩略图、导出、同步共用。
    private static var sessionContentChangedDecisions: [String: Bool] = [:]

    static func sessionContentChangedDecision(forDirectory directory: URL) -> Bool? {
        let key = directory.standardizedFileURL.resolvingSymlinksInPath().path
        return sessionContentChangedDecision(forCanonicalPath: key)
    }

    static func setSessionContentChangedDecision(_ adoptPrevious: Bool?, forDirectory directory: URL) {
        let key = directory.standardizedFileURL.resolvingSymlinksInPath().path
        setSessionContentChangedDecision(adoptPrevious, forCanonicalPath: key)
    }

    private static func sessionContentChangedDecision(forCanonicalPath path: String) -> Bool? {
        sessionDecisionLock.lock()
        defer { sessionDecisionLock.unlock() }
        return sessionContentChangedDecisions[path]
    }

    private static func setSessionContentChangedDecision(_ adoptPrevious: Bool?, forCanonicalPath path: String) {
        sessionDecisionLock.lock()
        if let adoptPrevious {
            sessionContentChangedDecisions[path] = adoptPrevious
        } else {
            sessionContentChangedDecisions.removeValue(forKey: path)
        }
        sessionDecisionLock.unlock()
    }

    var sessionContentChangedDecision: Bool? {
        Self.sessionContentChangedDecision(forCanonicalPath: canonicalDirectoryPath)
    }

    func setSessionContentChangedDecision(_ adoptPrevious: Bool?) {
        Self.setSessionContentChangedDecision(adoptPrevious, forCanonicalPath: canonicalDirectoryPath)
    }

    /// 唯一一处按内容认照片入口：`readState(for:)`、`repairLegacyNormalX3fOnOpen(for:)` 与打开/批处理决断预检均经此进入。
    internal func resolveCoreSnapshot(
        identity: OriginalFileIdentity,
        sqlStore: CoreEditStoreInstance,
        allowCloudDownload: Bool
    ) throws -> MacPhotoIdentityResolution {
        let idJSON = try Self.encodeIdentityJSONString(identity)
        let seqBefore = try? sqlStore.notifySequence()
        let resolvedOpt: CoreEditResolveResult?
        do {
            resolvedOpt = try sqlStore.resolveEdit(
                photoKey: identity.path,
                currentIdentityJSON: idJSON,
                allowCloudDownload: allowCloudDownload
            )
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore, triggerDailyBackup: false)
            }
        } catch {
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore, triggerDailyBackup: false)
            }
            throw error
        }

        guard let resolved = resolvedOpt else {
            // 测试里的假对象未实现 resolveEdit 时，退回按位置读取。
            let fallback = try rawCoreSnapshot(identity: identity, sqlStore: sqlStore)
            return MacPhotoIdentityResolution(
                record: fallback,
                resolution: fallback.state == nil ? .none : .exact
            )
        }

        if resolved.resolution == .needsDecision,
           let rememberedAdopt = Self.sessionContentChangedDecision(forCanonicalPath: canonicalDirectoryPath) {
            return try applyCoreContentChangedDecision(
                identity: identity,
                sqlStore: sqlStore,
                currentFingerprint: resolved.currentFingerprint.isEmpty ? nil : resolved.currentFingerprint,
                adoptPrevious: rememberedAdopt
            )
        }

        return try Self.makeIdentityResolution(from: resolved, currentIdentity: identity)
    }

    internal func applyCoreContentChangedDecision(
        identity: OriginalFileIdentity,
        sqlStore: CoreEditStoreInstance,
        currentFingerprint: String?,
        adoptPrevious: Bool
    ) throws -> MacPhotoIdentityResolution {
        let idJSON = try Self.encodeIdentityJSONString(identity)
        let seqBefore = try? sqlStore.notifySequence()
        let resolvedOpt: CoreEditResolveResult?
        do {
            resolvedOpt = try sqlStore.resolveEditDecision(
                photoKey: identity.path,
                currentIdentityJSON: idJSON,
                currentFingerprint: currentFingerprint,
                adoptPrevious: adoptPrevious
            )
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore, triggerDailyBackup: false)
            }
        } catch {
            let seqAfter = try? sqlStore.notifySequence()
            if let seqAfter, seqBefore == nil || seqAfter > seqBefore! {
                recordCoreWriteFingerprint(sqlStore, triggerDailyBackup: false)
            }
            throw error
        }

        guard let resolved = resolvedOpt else {
            return MacPhotoIdentityResolution(
                record: MacPhotoEditRecord(identity: identity, state: nil),
                resolution: .none
            )
        }
        return try Self.makeIdentityResolution(from: resolved, currentIdentity: identity)
    }

    func inspectPhotoIdentity(
        for url: URL,
        allowCloudDownload: Bool = false
    ) throws -> MacPhotoIdentityResolution {
        let identity = try OriginalFileIdentity(url)
        if let sqlStore {
            return try resolveCoreSnapshot(
                identity: identity,
                sqlStore: sqlStore,
                allowCloudDownload: allowCloudDownload
            )
        }
        let record = try rawSnapshot(identity: identity, registry: try core.readEnvelope())
        return MacPhotoIdentityResolution(
            record: record,
            resolution: record.state == nil ? .none : .exact
        )
    }

    @discardableResult
    func applyContentChangedDecision(
        for url: URL,
        currentFingerprint: String? = nil,
        adoptPrevious: Bool
    ) throws -> MacPhotoEditRecord {
        let identity = try OriginalFileIdentity(url)
        guard let sqlStore else {
            return MacPhotoEditRecord(identity: identity, state: nil)
        }
        let resolution = try applyCoreContentChangedDecision(
            identity: identity,
            sqlStore: sqlStore,
            currentFingerprint: currentFingerprint,
            adoptPrevious: adoptPrevious
        )
        let repaired = resolution.record.repairingLegacyNormalX3f().record
        postPreparedRecordsChanged(Self.prepareRecordsChanged([identity.path: repaired]))
        return repaired
    }

    func listPhotoIdentityIndex() throws -> CoreEditIndexList? {
        try sqlStore?.listEditIndex()
    }

    func startPhotoIdentityBackfill(
        initialDelay: TimeInterval = 5.0,
        stepInterval: TimeInterval = 0.2,
        maxItemsPerStep: UInt32 = 16,
        onStep: (@Sendable (CoreEditBackfillStepResult, Bool) -> Void)? = nil,
        onFinished: (@Sendable (Bool) -> Void)? = nil
    ) {
        EditStoreBackfillCoordinator.shared.start(
            owner: self,
            initialDelay: initialDelay,
            stepInterval: stepInterval,
            maxItemsPerStep: maxItemsPerStep,
            onStep: onStep,
            onFinished: onFinished
        )
    }

    func setPhotoIdentityBackfillPaused(_ paused: Bool) {
        EditStoreBackfillCoordinator.shared.setPaused(paused, ownerID: ObjectIdentifier(self))
    }

    func stopPhotoIdentityBackfill() {
        EditStoreBackfillCoordinator.shared.stop(ownerID: ObjectIdentifier(self))
    }

    var isPhotoIdentityBackfillActive: Bool {
        EditStoreBackfillCoordinator.shared.isActive(for: ObjectIdentifier(self))
    }

    static func drainPhotoIdentityBackfillCurrentStep() {
        EditStoreBackfillCoordinator.shared.drainCurrentStep()
    }

    private static func encodeIdentityJSONString(_ identity: OriginalFileIdentity) throws -> String {
        let data = try EditRecordCodec.encoder(legacyV1: false).encode(identity)
        return String(decoding: data, as: UTF8.self)
    }

    private static func makeIdentityResolution(
        from resolved: CoreEditResolveResult,
        currentIdentity: OriginalFileIdentity
    ) throws -> MacPhotoIdentityResolution {
        // 核心返回 found == true 时直接采信，不做第二次严格身份比对。
        let record: MacPhotoEditRecord
        if resolved.found, let entry = resolved.record {
            let parsedState = try parseCoreEntryState(entry)
            record = MacPhotoEditRecord(identity: currentIdentity, state: parsedState)
        } else {
            record = MacPhotoEditRecord(identity: currentIdentity, state: nil)
        }
        return MacPhotoIdentityResolution(
            record: record,
            resolution: resolved.resolution,
            matchedFromKey: resolved.matchedFromKey,
            copiedSnapshotCount: resolved.copiedSnapshotCount,
            currentFingerprint: resolved.currentFingerprint
        )
    }

    private static func parseCoreEntryState(_ entry: CoreEditStoreEntry) throws -> PhotoEditState {
        if entry.isUnusable {
            return try Self.parseRecord(Data(entry.rawUnusableBlob.utf8)).state
        }
        let idObj = try JSONSerialization.jsonObject(with: entry.identityJSON)
        let stateObj = try JSONSerialization.jsonObject(with: entry.stateJSON)
        let combined = try JSONSerialization.data(withJSONObject: ["identity": idObj, "state": stateObj], options: [])
        return try Self.parseRecord(combined).state
    }
}
