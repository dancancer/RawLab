import Foundation
import RawLabKit

private struct PinejayOutboxFile: Codable {
    var outbox: [String: PinejayOutboxEntry] = [:]
    /// 编辑已经同步、修好的图还没传的照片：指纹 → 编辑版本。旧文件里没有这一项。
    var renders: [String: Int]?
}

private struct PinejayKnownEditsFile: Codable {
    var epoch: String?
    var cursorSeq: Int = 0
    var lastSyncAt: TimeInterval?
    var remoteMeta: [String: PinejayRemoteEditMeta] = [:]
    var cachedPayloads: [String: PinejayCachedEditPayload] = [:]
    var appliedBases: [String: PinejayAppliedBase] = [:]
    var readOnlyReasons: [String: String]?
}

/// 兼容升级旧版单文件 `sync-state.json` 的结构。
private struct LegacyPinejayLibrarySyncState: Codable {
    var epoch: String?
    var cursorSeq: Int = 0
    var lastSyncAt: TimeInterval?
    var remoteEdits: [String: PinejayRemoteEditRecord] = [:]
    var outbox: [String: PinejayOutboxEntry] = [:]
}

/// 按 `library_id` 隔离持久化的松鸦同步存储：
/// - `outbox.json`：仅保存待发队列和待传成品图的指纹与版本（极小），每次改动同步原子落盘，落盘失败立即报错并记诊断；
/// - `known-edits.json`：保存游标、`remoteMeta`（精简元数据）、有原图缓存照片的完整编辑体与 `appliedBases`（已应用基线），按页在后台串行队列合并落盘；
/// - 损坏文件先改名保留（`*.corrupt.<ts>.bak`）再从头开始，绝不静默覆盖；
/// - 按 `photoID` 维护 O(1) 角标索引，支持 2000+ 张已修照片流畅同步与渲染；
/// - 只有 `pullChanges`（`resetForEpochChange` / `applyPulledPage`）能更改 `epoch`，并与 `cursorSeq` 原子联动。
final class PinejaySyncStore: @unchecked Sendable {
    static var defaultDirectory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/Pinejay/sync", isDirectory: true)
    }

    static var defaultLegacyMirrorDirectory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/Pinejay/local-edits", isDirectory: true)
    }

    private static let recentPayloadMemoryLimit = 64

    private struct LibraryRuntimeState {
        var epoch: String?
        var cursorSeq: Int = 0
        var lastSyncAt: TimeInterval?
        var remoteMeta: [String: PinejayRemoteEditMeta] = [:]
        var cachedPayloads: [String: PinejayCachedEditPayload] = [:]
        var appliedBases: [String: PinejayAppliedBase] = [:]
        var readOnlyReasons: [String: String] = [:]
        var outbox: [String: PinejayOutboxEntry] = [:]
        var pendingRenders: [String: Int] = [:]
        var lastNotificationSeq: [String: UInt64] = [:]
        // O(1) 内存索引
        var outboxByPhotoID: [Int: Set<String>] = [:]
        var remoteByPhotoID: [Int: Set<String>] = [:]
        // 有界内存缓存（最多 64 条最近拉取的完整编辑，不写入磁盘，避免大库爆内存和磁盘）
        var recentPayloads: [String: PinejayCachedEditPayload] = [:]
        var recentOrder: [String] = []
        var knownPersistGeneration: UInt64 = 0

        mutating func rebuildIndexes() {
            outboxByPhotoID.removeAll(keepingCapacity: true)
            for (fp, entry) in outbox {
                if let pid = entry.photoID { outboxByPhotoID[pid, default: []].insert(fp) }
            }
            remoteByPhotoID.removeAll(keepingCapacity: true)
            for (fp, meta) in remoteMeta {
                for pid in meta.photoIDs { remoteByPhotoID[pid, default: []].insert(fp) }
            }
        }

        mutating func setOutbox(_ entry: PinejayOutboxEntry, for fp: String) {
            if let oldPID = outbox[fp]?.photoID, oldPID != entry.photoID {
                outboxByPhotoID[oldPID]?.remove(fp)
                if outboxByPhotoID[oldPID]?.isEmpty == true { outboxByPhotoID.removeValue(forKey: oldPID) }
            }
            outbox[fp] = entry
            if let pid = entry.photoID { outboxByPhotoID[pid, default: []].insert(fp) }
        }

        mutating func removeOutbox(for fp: String) {
            if let old = outbox.removeValue(forKey: fp), let oldPID = old.photoID {
                outboxByPhotoID[oldPID]?.remove(fp)
                if outboxByPhotoID[oldPID]?.isEmpty == true { outboxByPhotoID.removeValue(forKey: oldPID) }
            }
        }

        mutating func setRemoteMeta(_ meta: PinejayRemoteEditMeta, for fp: String) {
            if let old = remoteMeta[fp] {
                for pid in old.photoIDs {
                    remoteByPhotoID[pid]?.remove(fp)
                    if remoteByPhotoID[pid]?.isEmpty == true { remoteByPhotoID.removeValue(forKey: pid) }
                }
            }
            remoteMeta[fp] = meta
            for pid in meta.photoIDs { remoteByPhotoID[pid, default: []].insert(fp) }
        }

        mutating func storeRecentPayload(_ payload: PinejayCachedEditPayload?, for fp: String) {
            guard let payload, payload.stateJSON != nil || payload.unknownSlicesJSON != nil else {
                recentPayloads.removeValue(forKey: fp)
                return
            }
            recentPayloads[fp] = payload
            if let idx = recentOrder.firstIndex(of: fp) { recentOrder.remove(at: idx) }
            recentOrder.append(fp)
            while recentOrder.count > PinejaySyncStore.recentPayloadMemoryLimit {
                let evicted = recentOrder.removeFirst()
                recentPayloads.removeValue(forKey: evicted)
            }
        }

        func makeKnownEditsSnapshot() -> PinejayKnownEditsFile {
            PinejayKnownEditsFile(
                epoch: epoch, cursorSeq: cursorSeq, lastSyncAt: lastSyncAt,
                remoteMeta: remoteMeta, cachedPayloads: cachedPayloads,
                appliedBases: appliedBases,
                readOnlyReasons: readOnlyReasons.isEmpty ? nil : readOnlyReasons
            )
        }
    }

    private let rootDirectory: URL
    private let lock = NSLock()
    private let ioQueue = DispatchQueue(label: "com.rawlab.mac.pinejay.syncstore.io", qos: .utility)
    private var states: [String: LibraryRuntimeState] = [:]
    private var outboxPersistErrors: [String: String] = [:]
    private var hasCachedOriginalHandler: @Sendable (String, String) -> Bool = { _, _ in false }

    init(
        directory: URL = PinejaySyncStore.defaultDirectory,
        legacyMirrorDirectory: URL? = PinejaySyncStore.defaultLegacyMirrorDirectory
    ) {
        self.rootDirectory = directory
        loadAllFromDisk()
        if let legacyMirrorDirectory {
            migrateLegacyMirrorIfNeeded(from: legacyMirrorDirectory)
        }
    }

    func setHasCachedOriginalChecker(_ checker: @escaping @Sendable (String, String) -> Bool) {
        lock.withLock { hasCachedOriginalHandler = checker }
    }

    func waitForBackgroundWrites() async {
        await withCheckedContinuation { continuation in
            ioQueue.async { continuation.resume() }
        }
    }

    // MARK: - 读取与保护查询

    func hasPendingUpload(libraryID: String, fingerprint: String) -> Bool {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        return lock.withLock { states[lib]?.outbox[fp] != nil }
    }

    func pendingEntries(for libraryID: String) -> [PinejayOutboxEntry] {
        let lib = Self.sanitize(libraryID)
        return lock.withLock {
            Array((states[lib]?.outbox.values ?? [:].values))
                .sorted { $0.updatedAtMs < $1.updatedAtMs }
        }
    }

    func pendingCount(for libraryID: String) -> Int {
        let lib = Self.sanitize(libraryID)
        return lock.withLock { states[lib]?.outbox.count ?? 0 }
    }

    func totalPendingCount() -> Int { lock.withLock { states.values.reduce(0) { $0 + $1.outbox.count } } }

    func lastErrorMessage(for libraryID: String) -> String? {
        let lib = Self.sanitize(libraryID)
        return lock.withLock {
            outboxPersistErrors[lib] ?? states[lib]?.outbox.values.compactMap(\.lastError).first
        }
    }

    func persistenceErrorMessage(for libraryID: String) -> String? {
        let lib = Self.sanitize(libraryID)
        return lock.withLock { outboxPersistErrors[lib] }
    }

    func retryPersistOutboxIfNeeded(for libraryID: String) {
        let lib = Self.sanitize(libraryID)
        lock.withLock {
            guard outboxPersistErrors[lib] != nil, let s = states[lib] else { return }
            persistOutboxLocked(libraryID: lib, state: s)
        }
    }

    func outboxEntry(libraryID: String, fingerprint: String) -> PinejayOutboxEntry? {
        let lib = Self.sanitize(libraryID)
        return lock.withLock { states[lib]?.outbox[fingerprint.lowercased()] }
    }

    func appliedBase(libraryID: String, fingerprint: String) -> PinejayAppliedBase? {
        let lib = Self.sanitize(libraryID)
        return lock.withLock { states[lib]?.appliedBases[fingerprint.lowercased()] }
    }

    func readOnlyReason(libraryID: String, fingerprint: String) -> String? {
        let lib = Self.sanitize(libraryID)
        return lock.withLock { states[lib]?.readOnlyReasons[fingerprint.lowercased()] }
    }

    func isReadOnly(libraryID: String, fingerprint: String) -> Bool {
        readOnlyReason(libraryID: libraryID, fingerprint: fingerprint) != nil
    }

    func setReadOnly(libraryID: String, fingerprint: String, reason: String?) {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        lock.withLock {
            var s = states[lib] ?? LibraryRuntimeState()
            let prev = s.readOnlyReasons[fp]
            if prev == reason { return }
            if let reason, !reason.isEmpty {
                s.readOnlyReasons[fp] = reason
            } else {
                s.readOnlyReasons.removeValue(forKey: fp)
            }
            s.knownPersistGeneration &+= 1
            let snap = s.makeKnownEditsSnapshot()
            let gen = s.knownPersistGeneration
            states[lib] = s
            scheduleKnownEditsPersist(libraryID: lib, snapshot: snap, generation: gen)
        }
    }

    func remoteEdit(libraryID: String, fingerprint: String) -> PinejayRemoteEditRecord? {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        return lock.withLock {
            guard let s = states[lib], let meta = s.remoteMeta[fp] else { return nil }
            let payload = s.cachedPayloads[fp] ?? s.recentPayloads[fp]
            return meta.toRecord(payload: payload)
        }
    }

    func syncCursor(for libraryID: String) -> (epoch: String?, cursorSeq: Int) {
        let lib = Self.sanitize(libraryID)
        return lock.withLock {
            let s = states[lib]
            return (s?.epoch, s?.cursorSeq ?? 0)
        }
    }

    /// O(1) 按 `photoID` 索引查询格子“已修”铅笔角标（结合本机队列、远端增量和列表初始 `edited`）。
    func effectiveEditedState(libraryID: String, photoID: Int, serverItemEdited: Bool) -> Bool {
        let lib = Self.sanitize(libraryID)
        return lock.withLock {
            guard let s = states[lib] else { return serverItemEdited }
            if let outboxFPs = s.outboxByPhotoID[photoID], !outboxFPs.isEmpty {
                return outboxFPs.contains { s.outbox[$0]?.op == .put }
            }
            if let remoteFPs = s.remoteByPhotoID[photoID], !remoteFPs.isEmpty {
                return remoteFPs.contains { fp in
                    guard let meta = s.remoteMeta[fp] else { return false }
                    return !meta.cleared && meta.version > 0
                }
            }
            return serverItemEdited
        }
    }

    /// 缓存被清后重下或离线打开时取本机保存的最新可恢复编辑（优先 outbox，其次 cachedPayloads/recentPayloads，再其次 appliedBases）。
    func localSnapshotForReopen(libraryID: String, fingerprint: String) -> (stateJSON: String?, unknownSlicesJSON: String?, cleared: Bool)? {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        return lock.withLock {
            guard let s = states[lib] else { return nil }
            if let entry = s.outbox[fp] {
                return (entry.op == .put ? entry.stateJSON : nil, entry.unknownSlicesJSON, entry.op == .delete)
            }
            if let meta = s.remoteMeta[fp] {
                if meta.cleared { return (nil, nil, true) }
                if let payload = s.cachedPayloads[fp] ?? s.recentPayloads[fp], payload.stateJSON != nil {
                    return (payload.stateJSON, payload.unknownSlicesJSON, false)
                }
            }
            if let base = s.appliedBases[fp], base.stateJSON != nil {
                return (base.stateJSON, base.unknownSlicesJSON, false)
            }
            return nil
        }
    }

    @discardableResult
    func reconnectLocalEditIfNeeded(
        libraryID: String,
        fingerprint: String,
        cacheURL: URL,
        editStore: MacEditPersistence
    ) -> Bool {
        guard let snap = localSnapshotForReopen(libraryID: libraryID, fingerprint: fingerprint),
              !snap.cleared,
              let stateJSON = snap.stateJSON,
              case .decoded(let state) = PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: snap.unknownSlicesJSON) else {
            return false
        }
        if (try? editStore.state(for: cacheURL)) != nil {
            return false
        }
        do {
            try editStore.save(cacheURL, state: state)
            return true
        } catch {
            return false
        }
    }

    // MARK: - 基线记录、待发队列写入与增量批处理

    /// 仅在打开照片、把远端编辑真正应用到界面、或自己写回成功时更新本机编辑所依据的版本基线。
    func recordAppliedBase(
        libraryID: String,
        fingerprint: String,
        version: Int,
        epoch: String?,
        stateJSON: String?,
        unknownSlicesJSON: String?
    ) {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        lock.withLock {
            var s = states[lib] ?? LibraryRuntimeState()
            s.appliedBases[fp] = PinejayAppliedBase(
                version: version,
                epoch: epoch,
                stateJSON: stateJSON,
                unknownSlicesJSON: unknownSlicesJSON
            )
            if stateJSON != nil || unknownSlicesJSON != nil {
                s.cachedPayloads[fp] = PinejayCachedEditPayload(stateJSON: stateJSON, unknownSlicesJSON: unknownSlicesJSON)
            } else {
                s.cachedPayloads.removeValue(forKey: fp)
            }
            s.knownPersistGeneration &+= 1
            let snap = s.makeKnownEditsSnapshot()
            let gen = s.knownPersistGeneration
            states[lib] = s
            scheduleKnownEditsPersist(libraryID: lib, snapshot: snap, generation: gen)
        }
    }

    /// 本地编辑落盘后立刻写入 `outbox.json`（只写极小的待发队列文件，主线程 < 1ms）。
    /// - 只读照片直接拒绝入队；乱序旧 `notificationSeq` 直接丢弃；
    /// - `baseVersion`/`baseEpoch` 严格取自既有队列、显式指定基线或已应用的 `appliedBases`。
    @discardableResult
    func enqueueOutbox(
        libraryID: String,
        fingerprint: String,
        op: PinejayOutboxOp,
        stateJSON: String?,
        unknownSlicesJSON: String?,
        summary: PinejayEditSummary?,
        photoID: Int?,
        updatedAtMs: Int64 = Int64(Date().timeIntervalSince1970 * 1000),
        overrideBaseVersion: Int? = nil,
        overrideBaseEpoch: String? = nil,
        notificationSeq: UInt64? = nil
    ) -> PinejayOutboxEntry? {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        return lock.withLock {
            var s = states[lib] ?? LibraryRuntimeState()
            if s.readOnlyReasons[fp] != nil { return nil }
            if let seq = notificationSeq {
                if let prevSeq = s.lastNotificationSeq[fp], seq < prevSeq { return nil }
                s.lastNotificationSeq[fp] = seq
            }
            let existingOutbox = s.outbox[fp]
            let existingBase = s.appliedBases[fp]
            let nextGen = (existingOutbox?.generation ?? 0) &+ 1
            let baseVersion = overrideBaseVersion ?? existingOutbox?.baseVersion ?? existingBase?.version ?? 0
            let baseEpoch = overrideBaseEpoch ?? existingOutbox?.baseEpoch ?? existingBase?.epoch
            let keptUnknown = unknownSlicesJSON ?? existingOutbox?.unknownSlicesJSON ?? existingBase?.unknownSlicesJSON
            let entry = PinejayOutboxEntry(
                fingerprint: fp, op: op,
                stateJSON: op == .put ? stateJSON : nil,
                unknownSlicesJSON: op == .put ? keptUnknown : nil,
                summary: op == .put ? summary : nil,
                baseVersion: baseVersion, baseEpoch: baseEpoch,
                updatedAtMs: updatedAtMs, generation: nextGen, lastError: nil,
                photoID: photoID ?? existingOutbox?.photoID ?? s.remoteMeta[fp]?.photoIDs.first
            )
            s.setOutbox(entry, for: fp)
            states[lib] = s
            persistOutboxLocked(libraryID: lib, state: s)
            return entry
        }
    }

    func markOutboxError(libraryID: String, fingerprint: String, generation: UInt64, message: String) {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        lock.withLock {
            guard var s = states[lib], var entry = s.outbox[fp], entry.generation == generation else { return }
            entry.lastError = message
            s.setOutbox(entry, for: fp)
            states[lib] = s
            persistOutboxLocked(libraryID: lib, state: s)
        }
    }

    func pendingRenders(for libraryID: String) -> [String: Int] {
        let lib = Self.sanitize(libraryID)
        return lock.withLock { states[lib]?.pendingRenders ?? [:] }
    }

    func updatePendingRenders(for libraryID: String, _ change: (inout [String: Int]) -> Void) {
        let lib = Self.sanitize(libraryID)
        lock.withLock {
            var s = states[lib] ?? LibraryRuntimeState()
            let before = s.pendingRenders
            change(&s.pendingRenders)
            guard s.pendingRenders != before else { return }
            states[lib] = s
            persistOutboxLocked(libraryID: lib, state: s)
        }
    }

    func updateOutboxBase(libraryID: String, fingerprint: String, baseVersion: Int, baseEpoch: String?) {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        lock.withLock {
            guard var s = states[lib], var entry = s.outbox[fp] else { return }
            entry.baseVersion = baseVersion
            entry.baseEpoch = baseEpoch
            s.setOutbox(entry, for: fp)
            states[lib] = s
            persistOutboxLocked(libraryID: lib, state: s)
        }
    }

    /// 写回成功后按 `generation` 原子收尾：更新 `appliedBases` 与 `outbox`，**绝不修改 `s.epoch`**（只有 `pullChanges` 能切换 epoch 并归零游标）。
    @discardableResult
    func completeOutboxIfUnchanged(
        libraryID: String,
        fingerprint: String,
        expectedGeneration: UInt64,
        serverRecord: PinejayRemoteEditRecord
    ) -> Bool {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        return lock.withLock {
            var s = states[lib] ?? LibraryRuntimeState()
            let sameEpoch = (s.epoch == nil || s.epoch == serverRecord.epoch)
            if sameEpoch {
                s.setRemoteMeta(serverRecord.metadataOnly, for: fp)
            }
            let payload = PinejayCachedEditPayload(
                stateJSON: serverRecord.cleared ? nil : serverRecord.stateJSON,
                unknownSlicesJSON: serverRecord.cleared ? nil : serverRecord.unknownSlicesJSON
            )
            s.appliedBases[fp] = PinejayAppliedBase(
                version: serverRecord.version,
                epoch: serverRecord.epoch,
                stateJSON: payload.stateJSON,
                unknownSlicesJSON: payload.unknownSlicesJSON
            )
            if serverRecord.cleared {
                s.cachedPayloads.removeValue(forKey: fp)
                s.recentPayloads.removeValue(forKey: fp)
            } else {
                s.cachedPayloads[fp] = payload
                s.storeRecentPayload(payload, for: fp)
            }
            s.lastSyncAt = Date().timeIntervalSince1970

            let removed: Bool
            if var current = s.outbox[fp] {
                if current.generation == expectedGeneration {
                    s.removeOutbox(for: fp)
                    removed = true
                } else {
                    current.baseVersion = serverRecord.version
                    current.baseEpoch = serverRecord.epoch
                    current.lastError = nil
                    s.setOutbox(current, for: fp)
                    removed = false
                }
            } else {
                removed = true
            }
            // 和删掉队列项写在同一次落盘里：中途退出也不会出现编辑传了、成品图却忘了传
            if removed { s.pendingRenders[fp] = serverRecord.cleared ? nil : serverRecord.version }
            s.knownPersistGeneration &+= 1
            let snap = s.makeKnownEditsSnapshot()
            let gen = s.knownPersistGeneration
            states[lib] = s
            persistOutboxLocked(libraryID: lib, state: s)
            scheduleKnownEditsPersist(libraryID: lib, snapshot: snap, generation: gen)
            return removed
        }
    }

    func removeOutboxIfUnchanged(libraryID: String, fingerprint: String, expectedGeneration: UInt64) {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        lock.withLock {
            guard var s = states[lib], s.outbox[fp]?.generation == expectedGeneration else { return }
            s.removeOutbox(for: fp)
            states[lib] = s
            persistOutboxLocked(libraryID: lib, state: s)
        }
    }

    /// 记录单条远端已知编辑（如打开照片拉 `GET /files/{id}/edit`、冲突采用远端版本），**绝不修改 `s.epoch`**。
    func recordRemoteEdit(libraryID: String, record: PinejayRemoteEditRecord, persistPayload: Bool? = nil) {
        let lib = Self.sanitize(libraryID)
        let fp = record.fingerprint.lowercased()
        lock.withLock {
            var s = states[lib] ?? LibraryRuntimeState()
            if let existingEpoch = s.epoch, existingEpoch != record.epoch {
                return
            }
            s.setRemoteMeta(record.metadataOnly, for: fp)
            let payload = PinejayCachedEditPayload(
                stateJSON: record.cleared ? nil : record.stateJSON,
                unknownSlicesJSON: record.cleared ? nil : record.unknownSlicesJSON
            )
            let shouldKeepOnDisk = persistPayload ?? (hasCachedOriginalHandler(libraryID, fp) || s.appliedBases[fp] != nil)
            if record.cleared {
                s.cachedPayloads.removeValue(forKey: fp)
                s.recentPayloads.removeValue(forKey: fp)
            } else {
                if shouldKeepOnDisk { s.cachedPayloads[fp] = payload }
                s.storeRecentPayload(payload, for: fp)
            }
            s.knownPersistGeneration &+= 1
            let snap = s.makeKnownEditsSnapshot()
            let gen = s.knownPersistGeneration
            states[lib] = s
            scheduleKnownEditsPersist(libraryID: lib, snapshot: snap, generation: gen)
        }
    }

    /// 唯一允许切换 `epoch` 并同步将 `cursorSeq` 归零的入口，仅由 `pullChanges` 调用。
    func resetForEpochChange(libraryID: String, newEpoch: String) {
        let lib = Self.sanitize(libraryID)
        lock.withLock {
            var s = states[lib] ?? LibraryRuntimeState()
            s.epoch = newEpoch
            s.cursorSeq = 0
            s.remoteMeta.removeAll(keepingCapacity: true)
            s.remoteByPhotoID.removeAll(keepingCapacity: true)
            s.recentPayloads.removeAll(keepingCapacity: true)
            s.recentOrder.removeAll(keepingCapacity: true)
            s.knownPersistGeneration &+= 1
            let snap = s.makeKnownEditsSnapshot()
            let gen = s.knownPersistGeneration
            states[lib] = s
            scheduleKnownEditsPersist(libraryID: lib, snapshot: snap, generation: gen)
        }
    }

    /// 整页批量应用 `GET /edits/changes`（单次加锁、O(1) 更新索引、按页后台落盘，跳过正在发送中的指纹）。
    func applyPulledPage(
        libraryID: String,
        epoch: String,
        nextAfter: Int,
        changes: [PinejayRemoteEditRecord],
        selfWriteKeys: Set<String>,
        inFlightFingerprints: Set<String>,
        activeOpenFingerprint: String?
    ) -> PinejayPulledPageActions {
        let lib = Self.sanitize(libraryID)
        let activeFP = activeOpenFingerprint?.lowercased()
        return lock.withLock {
            var s = states[lib] ?? LibraryRuntimeState()
            if s.epoch == nil { s.epoch = epoch }
            var conflicts: [(PinejayOutboxEntry, PinejayRemoteEditRecord)] = []
            var openUpdate: PinejayRemoteEditRecord?
            var consumedEchoes: [String] = []

            for change in changes {
                let fp = change.fingerprint.lowercased()
                let echoKey = "\(libraryID)|\(fp)|\(change.version)|\(change.seq)"
                let isSelfEcho = selfWriteKeys.contains(echoKey)
                if isSelfEcho { consumedEchoes.append(echoKey) }

                let existing = s.remoteMeta[fp]
                let alreadyKnownSameOrNewer = (existing != nil && existing!.epoch == change.epoch && existing!.version >= change.version)
                let payload = PinejayCachedEditPayload(
                    stateJSON: change.cleared ? nil : change.stateJSON,
                    unknownSlicesJSON: change.cleared ? nil : change.unknownSlicesJSON
                )
                let keepPayloadOnDisk = hasCachedOriginalHandler(libraryID, fp) || s.appliedBases[fp] != nil
                if !alreadyKnownSameOrNewer || isSelfEcho {
                    s.setRemoteMeta(change.metadataOnly, for: fp)
                    if change.cleared {
                        s.cachedPayloads.removeValue(forKey: fp)
                        s.recentPayloads.removeValue(forKey: fp)
                    } else {
                        if keepPayloadOnDisk { s.cachedPayloads[fp] = payload }
                        s.storeRecentPayload(payload, for: fp)
                    }
                }

                if isSelfEcho || alreadyKnownSameOrNewer { continue }
                if inFlightFingerprints.contains(fp) { continue }
                if let pending = s.outbox[fp] {
                    conflicts.append((pending, change))
                } else if fp == activeFP {
                    openUpdate = change
                }
            }

            s.cursorSeq = max(s.cursorSeq, nextAfter)
            s.lastSyncAt = Date().timeIntervalSince1970
            s.knownPersistGeneration &+= 1
            let snap = s.makeKnownEditsSnapshot()
            let gen = s.knownPersistGeneration
            states[lib] = s
            scheduleKnownEditsPersist(libraryID: lib, snapshot: snap, generation: gen)

            return PinejayPulledPageActions(conflicts: conflicts, openPhotoUpdate: openUpdate, consumedSelfWriteKeys: consumedEchoes)
        }
    }

    // MARK: - 磁盘持久化、损坏文件改名隔离与旧镜像迁移

    private func libraryDir(for sanitizedLib: String) -> URL {
        rootDirectory.appendingPathComponent(sanitizedLib, isDirectory: true)
    }

    private func outboxFileURL(for sanitizedLib: String) -> URL {
        libraryDir(for: sanitizedLib).appendingPathComponent("outbox.json")
    }

    private func knownEditsFileURL(for sanitizedLib: String) -> URL {
        libraryDir(for: sanitizedLib).appendingPathComponent("known-edits.json")
    }

    private func loadAllFromDisk() {
        let fm = FileManager.default
        guard let dirs = try? fm.contentsOfDirectory(
            at: rootDirectory,
            includingPropertiesForKeys: [.isDirectoryKey],
            options: [.skipsHiddenFiles]
        ) else { return }

        var loaded: [String: LibraryRuntimeState] = [:]
        for dir in dirs {
            guard (try? dir.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true else { continue }
            let lib = dir.lastPathComponent
            loaded[lib] = loadLibraryDirectory(dir, libraryID: lib)
        }
        lock.withLock { states = loaded }
    }

    private func loadLibraryDirectory(_ dir: URL, libraryID sanitizedLib: String) -> LibraryRuntimeState {
        let fm = FileManager.default
        let outboxURL = dir.appendingPathComponent("outbox.json")
        let knownURL = dir.appendingPathComponent("known-edits.json")
        let legacyURL = dir.appendingPathComponent("sync-state.json")

        var runtime = LibraryRuntimeState()
        let hasSplit = fm.fileExists(atPath: outboxURL.path) || fm.fileExists(atPath: knownURL.path)

        if !hasSplit && fm.fileExists(atPath: legacyURL.path) {
            if let legacy: LegacyPinejayLibrarySyncState = decodeOrQuarantine(at: legacyURL, stage: "pinejay.loadLegacySyncState") {
                runtime.epoch = legacy.epoch
                runtime.cursorSeq = legacy.cursorSeq
                runtime.lastSyncAt = legacy.lastSyncAt
                runtime.outbox = legacy.outbox
                for (fp, rec) in legacy.remoteEdits {
                    runtime.remoteMeta[fp] = rec.metadataOnly
                    if !rec.cleared, rec.stateJSON != nil {
                        runtime.cachedPayloads[fp] = PinejayCachedEditPayload(stateJSON: rec.stateJSON, unknownSlicesJSON: rec.unknownSlicesJSON)
                    }
                }
                runtime.rebuildIndexes()
                persistOutboxLocked(libraryID: sanitizedLib, state: runtime)
                runtime.knownPersistGeneration &+= 1
                scheduleKnownEditsPersist(libraryID: sanitizedLib, snapshot: runtime.makeKnownEditsSnapshot(), generation: runtime.knownPersistGeneration)
                try? fm.removeItem(at: legacyURL)
                return runtime
            }
        }

        if fm.fileExists(atPath: outboxURL.path),
           let decoded: PinejayOutboxFile = decodeOrQuarantine(at: outboxURL, stage: "pinejay.loadOutbox") {
            runtime.outbox = decoded.outbox
            runtime.pendingRenders = decoded.renders ?? [:]
        }
        if fm.fileExists(atPath: knownURL.path),
           let decoded: PinejayKnownEditsFile = decodeOrQuarantine(at: knownURL, stage: "pinejay.loadKnownEdits") {
            runtime.epoch = decoded.epoch
            runtime.cursorSeq = decoded.cursorSeq
            runtime.lastSyncAt = decoded.lastSyncAt
            runtime.remoteMeta = decoded.remoteMeta
            runtime.cachedPayloads = decoded.cachedPayloads
            runtime.appliedBases = decoded.appliedBases
            runtime.readOnlyReasons = decoded.readOnlyReasons ?? [:]
        }
        runtime.rebuildIndexes()
        return runtime
    }

    /// 读或解析同步文件失败时，先把坏文件改名留着，记诊断，再返回 nil 让调用方从头开始。
    private func decodeOrQuarantine<T: Decodable>(at url: URL, stage: String) -> T? {
        do {
            let data = try Data(contentsOf: url)
            return try JSONDecoder().decode(T.self, from: data)
        } catch {
            quarantineCorruptFile(at: url, error: error, stage: stage)
            return nil
        }
    }

    private func quarantineCorruptFile(at url: URL, error: Error, stage: String) {
        let fm = FileManager.default
        let ts = Int64(Date().timeIntervalSince1970)
        let suffix = String(UUID().uuidString.prefix(8)).lowercased()
        let backupURL = url.deletingLastPathComponent()
            .appendingPathComponent("\(url.lastPathComponent).corrupt.\(ts)-\(suffix).bak")
        try? fm.moveItem(at: url, to: backupURL)
        DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .editPersistence, stage: stage)
        DiagnosticCenter.recordBreadcrumb(level: .error, category: "pinejay", stage: stage,
                                          message: "Quarantined corrupt sync file to \(backupURL.lastPathComponent)")
    }

    private func persistOutboxLocked(libraryID sanitizedLib: String, state: LibraryRuntimeState) {
        let url = outboxFileURL(for: sanitizedLib)
        do {
            try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.sortedKeys]
            let file = PinejayOutboxFile(outbox: state.outbox, renders: state.pendingRenders.isEmpty ? nil : state.pendingRenders)
            try encoder.encode(file).write(to: url, options: .atomic)
            outboxPersistErrors.removeValue(forKey: sanitizedLib)
        } catch {
            outboxPersistErrors[sanitizedLib] = error.localizedDescription
            DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .editPersistence, stage: "pinejay.outboxPersist")
            DiagnosticCenter.recordBreadcrumb(level: .error, category: "pinejay", stage: "outboxPersistFailed",
                                              message: "Failed to persist Pinejay outbox for \(sanitizedLib): \(error.localizedDescription)")
        }
    }

    private func scheduleKnownEditsPersist(libraryID sanitizedLib: String, snapshot: PinejayKnownEditsFile, generation: UInt64) {
        let url = knownEditsFileURL(for: sanitizedLib)
        ioQueue.async { [weak self] in
            guard let self else { return }
            let currentGen = self.lock.withLock { self.states[sanitizedLib]?.knownPersistGeneration ?? 0 }
            guard currentGen == generation else { return }
            do {
                try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
                try JSONEncoder().encode(snapshot).write(to: url, options: .atomic)
            } catch {
                DiagnosticCenter.appErrorDiagnostics.record(error as NSError, operation: .editPersistence, stage: "pinejay.knownEditsPersist")
            }
        }
    }

    /// 自动迁移第一步遗留的 `local-edits/<library_id>/<fp>.json` 到新队列并清理旧镜像目录。
    private func migrateLegacyMirrorIfNeeded(from legacyRoot: URL) {
        let fm = FileManager.default
        guard let libDirs = try? fm.contentsOfDirectory(at: legacyRoot, includingPropertiesForKeys: [.isDirectoryKey], options: [.skipsHiddenFiles]) else { return }
        let decoder = JSONDecoder()
        decoder.userInfo[Adjustments.legacyFormatHintKey] = Adjustments.LegacyWireFlavor.mac
        for libDir in libDirs {
            guard (try? libDir.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true,
                  let files = try? fm.contentsOfDirectory(at: libDir, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles]) else { continue }
            let libID = libDir.lastPathComponent
            for file in files where file.pathExtension == "json" {
                let fp = file.deletingPathExtension().lastPathComponent.lowercased()
                guard let data = try? Data(contentsOf: file),
                      let state = try? decoder.decode(PhotoEditState.self, from: data),
                      let stateJSON = try? PinejayEditCodec.encodeStateJSON(state) else { continue }
                let updatedMs = Int64((state.updatedAt.timeIntervalSince1970 > 0 ? state.updatedAt.timeIntervalSince1970 : Date().timeIntervalSince1970) * 1000)
                if outboxEntry(libraryID: libID, fingerprint: fp) == nil {
                    _ = enqueueOutbox(libraryID: libID, fingerprint: fp, op: .put, stateJSON: stateJSON,
                                      unknownSlicesJSON: nil, summary: PinejayEditCodec.extractSummary(from: state),
                                      photoID: nil, updatedAtMs: updatedMs)
                }
                try? fm.removeItem(at: file)
            }
            try? fm.removeItem(at: libDir)
        }
        if (try? fm.contentsOfDirectory(atPath: legacyRoot.path).isEmpty) == true { try? fm.removeItem(at: legacyRoot) }
    }

    static func sanitize(_ raw: String) -> String {
        let allowed = CharacterSet.alphanumerics.union(CharacterSet(charactersIn: "-_"))
        let cleaned = raw.unicodeScalars.map { allowed.contains($0) ? Character($0) : "_" }
        let out = String(cleaned)
        return out.isEmpty ? "default" : out
    }
}
