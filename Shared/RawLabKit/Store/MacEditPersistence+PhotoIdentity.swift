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

// 协调 Mac 端空闲后台补算旧编辑记录的内容指纹：全进程同一时刻只跑一条循环；
// 启动与真实写库后防抖唤醒同一句柄，导出时暂停，出错记一次诊断即永久停机。
final class EditStoreBackfillCoordinator: @unchecked Sendable {
    static let shared = EditStoreBackfillCoordinator()

    private struct Registration {
        let id: UUID
        let ownerID: ObjectIdentifier
        weak var owner: MacEditPersistence?
        let stepInterval: TimeInterval
        let writeDebounceDelay: TimeInterval
        let maxItemsPerStep: UInt32
        let onStep: (@Sendable (CoreEditBackfillStepResult, Bool) -> Void)?
        let onFinished: (@Sendable (Bool) -> Void)?
        var running: Bool
        var hasPendingWork: Bool
        var stoppedByError: Bool
    }

    private let queue = DispatchQueue(label: "com.rawlab.mac.edit-store-backfill", qos: .background)
    private let lock = NSLock()
    private var registration: Registration?
    private var scheduledWork: DispatchWorkItem?
    private var isDebouncingWrite = false
    private var pausedOwners = Set<ObjectIdentifier>()
    private var waitingForResume = false

    func start(
        owner: MacEditPersistence,
        initialDelay: TimeInterval = 5.0,
        stepInterval: TimeInterval = 0.2,
        writeDebounceDelay: TimeInterval = 2.0,
        maxItemsPerStep: UInt32 = 16,
        onStep: (@Sendable (CoreEditBackfillStepResult, Bool) -> Void)? = nil,
        onFinished: (@Sendable (Bool) -> Void)? = nil
    ) {
        guard owner.sqlStore != nil else { return }
        let reg = Registration(
            id: UUID(),
            ownerID: ObjectIdentifier(owner),
            owner: owner,
            stepInterval: max(0, stepInterval),
            writeDebounceDelay: max(0, writeDebounceDelay),
            maxItemsPerStep: max(1, maxItemsPerStep),
            onStep: onStep,
            onFinished: onFinished,
            running: true,
            hasPendingWork: false,
            stoppedByError: false
        )
        lock.lock()
        scheduledWork?.cancel()
        scheduledWork = nil
        isDebouncingWrite = false
        registration = reg
        waitingForResume = false
        let delay = max(0, initialDelay)
        scheduleLocked(sessionID: reg.id, after: delay)
        lock.unlock()
    }

    func notifyStoreDidWrite(ownerID: ObjectIdentifier) {
        lock.lock()
        guard var reg = registration, reg.ownerID == ownerID, !reg.stoppedByError else {
            lock.unlock()
            return
        }
        if !pausedOwners.isEmpty {
            reg.hasPendingWork = true
            if !reg.running {
                reg.running = true
                waitingForResume = true
            }
            registration = reg
            lock.unlock()
            return
        }
        if reg.running {
            if isDebouncingWrite {
                // 连续写库在最后一次保存后再防抖等待。
                scheduleLocked(sessionID: reg.id, after: reg.writeDebounceDelay)
            } else {
                // 正在跑时不重复排，只记下有新东西待本轮结束复查。
                reg.hasPendingWork = true
            }
            registration = reg
            lock.unlock()
            return
        }
        reg.running = true
        reg.hasPendingWork = false
        registration = reg
        isDebouncingWrite = true
        scheduleLocked(sessionID: reg.id, after: reg.writeDebounceDelay)
        lock.unlock()
    }

    func setPaused(_ paused: Bool, ownerID: ObjectIdentifier) {
        lock.lock()
        if paused {
            pausedOwners.insert(ownerID)
            scheduledWork?.cancel()
            scheduledWork = nil
            isDebouncingWrite = false
            if registration?.running == true {
                waitingForResume = true
            }
        } else {
            pausedOwners.remove(ownerID)
            if pausedOwners.isEmpty, waitingForResume, let reg = registration, !reg.stoppedByError, reg.running {
                waitingForResume = false
                let delay = reg.hasPendingWork ? reg.writeDebounceDelay : reg.stepInterval
                isDebouncingWrite = reg.hasPendingWork
                scheduleLocked(sessionID: reg.id, after: delay)
            }
        }
        lock.unlock()
    }

    func stop(ownerID: ObjectIdentifier? = nil) {
        lock.lock()
        if let ownerID {
            pausedOwners.remove(ownerID)
            if registration?.ownerID == ownerID {
                scheduledWork?.cancel()
                scheduledWork = nil
                isDebouncingWrite = false
                registration = nil
                waitingForResume = false
            } else if pausedOwners.isEmpty, waitingForResume, let reg = registration, !reg.stoppedByError, reg.running {
                waitingForResume = false
                scheduleLocked(sessionID: reg.id, after: reg.stepInterval)
            }
        } else {
            scheduledWork?.cancel()
            scheduledWork = nil
            isDebouncingWrite = false
            registration = nil
            waitingForResume = false
            pausedOwners.removeAll()
        }
        lock.unlock()
    }

    func isActive(for ownerID: ObjectIdentifier) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return registration?.ownerID == ownerID && registration?.running == true
    }

    func drainCurrentStep() {
        queue.sync {}
    }

    private func shouldCancelStep(for sessionID: UUID) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        guard let reg = registration, reg.id == sessionID, !reg.stoppedByError else { return true }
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
        isDebouncingWrite = false
        guard var reg = registration, reg.id == sessionID, !reg.stoppedByError else {
            lock.unlock()
            return
        }
        if !pausedOwners.isEmpty {
            waitingForResume = true
            lock.unlock()
            return
        }
        let owner = reg.owner
        guard let owner, let sqlStore = owner.sqlStore else {
            registration = nil
            waitingForResume = false
            lock.unlock()
            reg.onFinished?(false)
            return
        }
        reg.hasPendingWork = false
        registration = reg
        lock.unlock()

        let ranOnMain = Thread.isMainThread
        do {
            guard let step = try sqlStore.backfillStep(
                maxItems: reg.maxItemsPerStep,
                shouldCancel: { [weak self] in self?.shouldCancelStep(for: sessionID) ?? true }
            ) else {
                finishPass(sessionID: sessionID, stoppedByError: false, callback: reg.onFinished)
                return
            }
            reg.onStep?(step, ranOnMain)
            if step.doneForSession {
                lock.lock()
                if var current = registration, current.id == sessionID, !current.stoppedByError, current.hasPendingWork {
                    current.hasPendingWork = false
                    registration = current
                    if !pausedOwners.isEmpty {
                        waitingForResume = true
                    } else {
                        isDebouncingWrite = true
                        scheduleLocked(sessionID: sessionID, after: current.writeDebounceDelay)
                    }
                    lock.unlock()
                    return
                }
                lock.unlock()
                finishPass(sessionID: sessionID, stoppedByError: false, callback: reg.onFinished)
                return
            }
            lock.lock()
            if let current = registration, current.id == sessionID, !current.stoppedByError {
                if !pausedOwners.isEmpty {
                    waitingForResume = true
                } else {
                    scheduleLocked(sessionID: sessionID, after: current.stepInterval)
                }
            }
            lock.unlock()
        } catch {
            if let backendErr = error as? CoreBackendError, backendErr.isCancelled {
                lock.lock()
                if let current = registration, current.id == sessionID, !current.stoppedByError, !pausedOwners.isEmpty {
                    waitingForResume = true
                }
                lock.unlock()
                return
            }
            let message = "Photo identity backfill failed: \(error.localizedDescription)"
            MacEditPersistence.logger.warning("\(message, privacy: .public)")
            owner.diagnostics?.record(error as NSError, operation: .editPersistence, stage: "photoIdentityBackfill")
            owner.onDiagnostic?(message)
            finishPass(sessionID: sessionID, stoppedByError: true, callback: reg.onFinished)
        }
    }

    private func finishPass(
        sessionID: UUID,
        stoppedByError: Bool,
        callback: (@Sendable (Bool) -> Void)?
    ) {
        var didFinish = false
        lock.lock()
        if var reg = registration, reg.id == sessionID {
            scheduledWork?.cancel()
            scheduledWork = nil
            isDebouncingWrite = false
            waitingForResume = false
            reg.running = false
            if stoppedByError {
                reg.stoppedByError = true
                reg.hasPendingWork = false
            }
            registration = reg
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
        writeDebounceDelay: TimeInterval = 2.0,
        maxItemsPerStep: UInt32 = 16,
        onStep: (@Sendable (CoreEditBackfillStepResult, Bool) -> Void)? = nil,
        onFinished: (@Sendable (Bool) -> Void)? = nil
    ) {
        EditStoreBackfillCoordinator.shared.start(
            owner: self,
            initialDelay: initialDelay,
            stepInterval: stepInterval,
            writeDebounceDelay: writeDebounceDelay,
            maxItemsPerStep: maxItemsPerStep,
            onStep: onStep,
            onFinished: onFinished
        )
    }

    internal func notifySuccessfulWriteForPhotoIdentityBackfill() {
        EditStoreBackfillCoordinator.shared.notifyStoreDidWrite(ownerID: ObjectIdentifier(self))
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
