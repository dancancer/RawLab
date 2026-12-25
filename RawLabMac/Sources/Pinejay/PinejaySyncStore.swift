import Foundation
import RawLabKit

enum PinejayOutboxOp: String, Codable, Equatable, Sendable {
    case put
    case delete
}

struct PinejayOutboxEntry: Codable, Equatable, Sendable {
    let fingerprint: String
    var op: PinejayOutboxOp
    var stateJSON: String?
    var unknownSlicesJSON: String?
    var summary: PinejayEditSummary?
    var baseVersion: Int
    var baseEpoch: String?
    var updatedAtMs: Int64
    var generation: UInt64
    var lastError: String?
    var photoID: Int?
}

struct PinejayLibrarySyncState: Codable, Equatable, Sendable {
    var epoch: String?
    var cursorSeq: Int = 0
    var lastSyncAt: TimeInterval?
    var remoteEdits: [String: PinejayRemoteEditRecord] = [:]
    var outbox: [String: PinejayOutboxEntry] = [:]
}

/// 按 `library_id` 隔离持久化的松鸦同步状态与离线待发队列（取代第一步的 `PinejayLocalEditMirror`）。
///
/// 存放位置：`~/Library/Application Support/RawLab/Pinejay/sync/<library_id>/sync-state.json`
/// - 每个图库独立文件、独立队列，绝不串库；
/// - 同一指纹在队列里只保留最新一份（按递增 `generation` 防止发送途中用户再次编辑被误清）；
/// - 缓存淘汰保护直接查询本存储的 `outbox`；
/// - 首次初始化自动迁移旧版 `local-edits/<library_id>/<fp>.json` 到对应图库的 `outbox`。
final class PinejaySyncStore: @unchecked Sendable {
    static var defaultDirectory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/Pinejay/sync", isDirectory: true)
    }

    static var defaultLegacyMirrorDirectory: URL {
        FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/Pinejay/local-edits", isDirectory: true)
    }

    private let rootDirectory: URL
    private let lock = NSLock()
    private var states: [String: PinejayLibrarySyncState] = [:] // sanitized libraryID -> state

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

    func lastErrorMessage(for libraryID: String) -> String? {
        let lib = Self.sanitize(libraryID)
        return lock.withLock {
            states[lib]?.outbox.values.compactMap(\.lastError).first
        }
    }

    func outboxEntry(libraryID: String, fingerprint: String) -> PinejayOutboxEntry? {
        let lib = Self.sanitize(libraryID)
        return lock.withLock { states[lib]?.outbox[fingerprint.lowercased()] }
    }

    func remoteEdit(libraryID: String, fingerprint: String) -> PinejayRemoteEditRecord? {
        let lib = Self.sanitize(libraryID)
        return lock.withLock { states[lib]?.remoteEdits[fingerprint.lowercased()] }
    }

    func syncCursor(for libraryID: String) -> (epoch: String?, cursorSeq: Int) {
        let lib = Self.sanitize(libraryID)
        return lock.withLock {
            let s = states[lib]
            return (s?.epoch, s?.cursorSeq ?? 0)
        }
    }

    /// 判断某张照片在列表格子上是否应显示“已修”铅笔角标（结合松鸦 `edited`、最新增量和本机队列）。
    func effectiveEditedState(libraryID: String, photoID: Int, serverItemEdited: Bool) -> Bool {
        let lib = Self.sanitize(libraryID)
        return lock.withLock {
            guard let s = states[lib] else { return serverItemEdited }
            if let outboxMatch = s.outbox.values.first(where: { $0.photoID == photoID }) {
                return outboxMatch.op == .put
            }
            let matchedRemote = s.remoteEdits.values.filter { $0.photoIDs.contains(photoID) }
            if !matchedRemote.isEmpty {
                return matchedRemote.contains { !$0.cleared && $0.version > 0 }
            }
            return serverItemEdited
        }
    }

    /// 当缓存被清空后重下或离线打开时，取本机保存的最新可恢复编辑（优先 outbox，其次 remoteEdits）。
    func localSnapshotForReopen(libraryID: String, fingerprint: String) -> (stateJSON: String?, unknownSlicesJSON: String?, cleared: Bool)? {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        return lock.withLock {
            guard let s = states[lib] else { return nil }
            if let entry = s.outbox[fp] {
                return (entry.op == .put ? entry.stateJSON : nil, entry.unknownSlicesJSON, entry.op == .delete)
            }
            if let remote = s.remoteEdits[fp] {
                return (remote.cleared ? nil : remote.stateJSON, remote.unknownSlicesJSON, remote.cleared)
            }
            return nil
        }
    }

    /// 供 `PinejayOriginalCache` 或打开流程调用：若系统清理了 Caches，把队列/镜像里的最新编辑接回 `edits.db`。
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

    // MARK: - 写入队列与更新服务端状态

    @discardableResult
    func enqueueOutbox(
        libraryID: String,
        fingerprint: String,
        op: PinejayOutboxOp,
        stateJSON: String?,
        unknownSlicesJSON: String?,
        summary: PinejayEditSummary?,
        photoID: Int?,
        updatedAtMs: Int64 = Int64(Date().timeIntervalSince1970 * 1000)
    ) -> PinejayOutboxEntry {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        return lock.withLock {
            var s = states[lib] ?? PinejayLibrarySyncState()
            let existingOutbox = s.outbox[fp]
            let existingRemote = s.remoteEdits[fp]
            let nextGen = (existingOutbox?.generation ?? 0) &+ 1
            let baseVersion = existingOutbox?.baseVersion ?? existingRemote?.version ?? 0
            let baseEpoch = existingOutbox?.baseEpoch ?? existingRemote?.epoch ?? s.epoch
            let keptUnknown = unknownSlicesJSON ?? existingOutbox?.unknownSlicesJSON ?? existingRemote?.unknownSlicesJSON
            let entry = PinejayOutboxEntry(
                fingerprint: fp,
                op: op,
                stateJSON: op == .put ? stateJSON : nil,
                unknownSlicesJSON: op == .put ? keptUnknown : nil,
                summary: op == .put ? summary : nil,
                baseVersion: baseVersion,
                baseEpoch: baseEpoch,
                updatedAtMs: updatedAtMs,
                generation: nextGen,
                lastError: nil,
                photoID: photoID ?? existingOutbox?.photoID ?? existingRemote?.photoIDs.first
            )
            s.outbox[fp] = entry
            states[lib] = s
            persistLocked(libraryID: lib, state: s)
            return entry
        }
    }

    func markOutboxError(libraryID: String, fingerprint: String, generation: UInt64, message: String) {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        lock.withLock {
            guard var s = states[lib], var entry = s.outbox[fp], entry.generation == generation else { return }
            entry.lastError = message
            s.outbox[fp] = entry
            states[lib] = s
            persistLocked(libraryID: lib, state: s)
        }
    }

    func updateOutboxBase(libraryID: String, fingerprint: String, baseVersion: Int, baseEpoch: String?) {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        lock.withLock {
            guard var s = states[lib], var entry = s.outbox[fp] else { return }
            entry.baseVersion = baseVersion
            entry.baseEpoch = baseEpoch
            s.outbox[fp] = entry
            states[lib] = s
            persistLocked(libraryID: lib, state: s)
        }
    }

    /// 发送成功后按 `generation` 原子收尾：若发送途中用户又改了（generation 增大），绝不删队列，只推进 baseVersion 等待续发。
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
            var s = states[lib] ?? PinejayLibrarySyncState()
            s.epoch = serverRecord.epoch
            s.remoteEdits[fp] = serverRecord
            s.lastSyncAt = Date().timeIntervalSince1970
            let removed: Bool
            if var current = s.outbox[fp] {
                if current.generation == expectedGeneration {
                    s.outbox.removeValue(forKey: fp)
                    removed = true
                } else {
                    current.baseVersion = serverRecord.version
                    current.baseEpoch = serverRecord.epoch
                    current.lastError = nil
                    s.outbox[fp] = current
                    removed = false
                }
            } else {
                removed = true
            }
            states[lib] = s
            persistLocked(libraryID: lib, state: s)
            return removed
        }
    }

    func removeOutboxIfUnchanged(libraryID: String, fingerprint: String, expectedGeneration: UInt64) {
        let lib = Self.sanitize(libraryID)
        let fp = fingerprint.lowercased()
        lock.withLock {
            guard var s = states[lib], s.outbox[fp]?.generation == expectedGeneration else { return }
            s.outbox.removeValue(forKey: fp)
            states[lib] = s
            persistLocked(libraryID: lib, state: s)
        }
    }

    func recordRemoteEdit(libraryID: String, record: PinejayRemoteEditRecord) {
        let lib = Self.sanitize(libraryID)
        let fp = record.fingerprint.lowercased()
        lock.withLock {
            var s = states[lib] ?? PinejayLibrarySyncState()
            if s.epoch == nil { s.epoch = record.epoch }
            s.remoteEdits[fp] = record
            states[lib] = s
            persistLocked(libraryID: lib, state: s)
        }
    }

    func resetForEpochChange(libraryID: String, newEpoch: String) {
        let lib = Self.sanitize(libraryID)
        lock.withLock {
            var s = states[lib] ?? PinejayLibrarySyncState()
            s.epoch = newEpoch
            s.cursorSeq = 0
            s.remoteEdits.removeAll()
            states[lib] = s
            persistLocked(libraryID: lib, state: s)
        }
    }

    func updateCursor(libraryID: String, epoch: String, nextAfter: Int) {
        let lib = Self.sanitize(libraryID)
        lock.withLock {
            var s = states[lib] ?? PinejayLibrarySyncState()
            s.epoch = epoch
            s.cursorSeq = max(s.cursorSeq, nextAfter)
            s.lastSyncAt = Date().timeIntervalSince1970
            states[lib] = s
            persistLocked(libraryID: lib, state: s)
        }
    }

    // MARK: - 磁盘持久化与旧镜像迁移

    private func stateFileURL(for sanitizedLib: String) -> URL {
        rootDirectory
            .appendingPathComponent(sanitizedLib, isDirectory: true)
            .appendingPathComponent("sync-state.json")
    }

    private func loadAllFromDisk() {
        let fm = FileManager.default
        guard let dirs = try? fm.contentsOfDirectory(
            at: rootDirectory,
            includingPropertiesForKeys: [.isDirectoryKey],
            options: [.skipsHiddenFiles]
        ) else { return }
        var loaded: [String: PinejayLibrarySyncState] = [:]
        for dir in dirs {
            guard (try? dir.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true else { continue }
            let file = dir.appendingPathComponent("sync-state.json")
            guard let data = try? Data(contentsOf: file),
                  let decoded = try? JSONDecoder().decode(PinejayLibrarySyncState.self, from: data) else { continue }
            loaded[dir.lastPathComponent] = decoded
        }
        lock.withLock { states = loaded }
    }

    private func persistLocked(libraryID sanitizedLib: String, state: PinejayLibrarySyncState) {
        let url = stateFileURL(for: sanitizedLib)
        let fm = FileManager.default
        do {
            try fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
            let encoder = JSONEncoder()
            encoder.outputFormatting = [.sortedKeys]
            let data = try encoder.encode(state)
            try data.write(to: url, options: .atomic)
        } catch {
            // 持久化失败不影响当前内存队列
        }
    }

    /// 自动迁移第一步遗留的 `local-edits/<library_id>/<fp>.json` 到新队列并清理旧镜像目录。
    private func migrateLegacyMirrorIfNeeded(from legacyRoot: URL) {
        let fm = FileManager.default
        guard let libDirs = try? fm.contentsOfDirectory(
            at: legacyRoot,
            includingPropertiesForKeys: [.isDirectoryKey],
            options: [.skipsHiddenFiles]
        ) else { return }

        let decoder = JSONDecoder()
        decoder.userInfo[Adjustments.legacyFormatHintKey] = Adjustments.LegacyWireFlavor.mac

        for libDir in libDirs {
            guard (try? libDir.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true,
                  let files = try? fm.contentsOfDirectory(at: libDir, includingPropertiesForKeys: nil, options: [.skipsHiddenFiles]) else {
                continue
            }
            let libID = libDir.lastPathComponent
            for file in files where file.pathExtension == "json" {
                let fp = file.deletingPathExtension().lastPathComponent.lowercased()
                guard let data = try? Data(contentsOf: file),
                      let state = try? decoder.decode(PhotoEditState.self, from: data),
                      let stateJSON = try? PinejayEditCodec.encodeStateJSON(state) else {
                    continue
                }
                let summary = PinejayEditCodec.extractSummary(from: state)
                let updatedMs = Int64((state.updatedAt.timeIntervalSince1970 > 0
                    ? state.updatedAt.timeIntervalSince1970
                    : Date().timeIntervalSince1970) * 1000)
                if outboxEntry(libraryID: libID, fingerprint: fp) == nil {
                    _ = enqueueOutbox(
                        libraryID: libID,
                        fingerprint: fp,
                        op: .put,
                        stateJSON: stateJSON,
                        unknownSlicesJSON: nil,
                        summary: summary,
                        photoID: nil,
                        updatedAtMs: updatedMs
                    )
                }
                try? fm.removeItem(at: file)
            }
            try? fm.removeItem(at: libDir)
        }
        if (try? fm.contentsOfDirectory(atPath: legacyRoot.path).isEmpty) == true {
            try? fm.removeItem(at: legacyRoot)
        }
    }

    static func sanitize(_ raw: String) -> String {
        let allowed = CharacterSet.alphanumerics.union(CharacterSet(charactersIn: "-_"))
        let cleaned = raw.unicodeScalars.map { allowed.contains($0) ? Character($0) : "_" }
        let out = String(cleaned)
        return out.isEmpty ? "default" : out
    }
}
