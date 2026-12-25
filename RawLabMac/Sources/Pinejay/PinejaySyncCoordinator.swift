import Foundation
import Network
import RawLabKit

/// 松鸦编辑双向同步引擎：
/// - 1.5 秒防抖写回 `PUT`/`DELETE`，发送中用户再次修改按 `generation` 续发不丢；
/// - 增量拉取 `GET /edits/changes`（含 `epoch` 变化重置 `after=0` 全拉与自身写回回声抑制）；
/// - 409 与 `epoch` 冲突自动采用较新版本（2 分钟内以本机为准，先存快照成功才替换）；
/// - `previous` 沿用/忽略与松鸦冲突快照查询/恢复；
/// - `NWPathMonitor` 监听网络恢复自动补发队列。
@MainActor
final class PinejaySyncCoordinator {
    nonisolated static let defaultDebounceNanoseconds: UInt64 = 1_500_000_000
    nonisolated static let localBiasSeconds: TimeInterval = 120.0

    private let client: PinejayClient
    private let connection: PinejayConnectionStore
    let syncStore: PinejaySyncStore
    private let debounceNanoseconds: UInt64

    var onSyncStateChanged: () -> Void = {}
    var onNoticeBanner: (PinejaySyncNoticeBanner) -> Void = { _ in }
    var onRemoteEditAppliedToOpenPhoto: (
        _ libraryID: String,
        _ fingerprint: String,
        _ record: PinejayRemoteEditRecord
    ) -> Void = { _, _, _ in }

    private var debounceTasks: [String: Task<Void, Never>] = [:]
    private var inFlightFingerprints: Set<String> = []
    private var pullingChanges = false
    private var recentSelfWrites: Set<String> = [] // "\(lib)|\(fp)|\(ver)|\(seq)"
    private var pathMonitor: NWPathMonitor?
    private let monitorQueue = DispatchQueue(label: "com.rawlab.mac.pinejay.netmonitor")
    private var lastPathSatisfied = true

    init(
        client: PinejayClient,
        connection: PinejayConnectionStore,
        syncStore: PinejaySyncStore,
        debounceNanoseconds: UInt64 = PinejaySyncCoordinator.defaultDebounceNanoseconds,
        enableNetworkMonitor: Bool = true
    ) {
        self.client = client
        self.connection = connection
        self.syncStore = syncStore
        self.debounceNanoseconds = debounceNanoseconds
        if enableNetworkMonitor {
            startNetworkMonitor()
        }
    }

    deinit {
        pathMonitor?.cancel()
    }

    // MARK: - 网络监听与触发入口

    private func startNetworkMonitor() {
        let monitor = NWPathMonitor()
        monitor.pathUpdateHandler = { [weak self] path in
            let satisfied = path.status == .satisfied
            Task { @MainActor [weak self] in
                guard let self else { return }
                let recovered = satisfied && !self.lastPathSatisfied
                self.lastPathSatisfied = satisfied
                if recovered && self.connection.isConnected {
                    await self.syncNow()
                }
            }
        }
        monitor.start(queue: monitorQueue)
        pathMonitor = monitor
    }

    func footerState() -> PinejaySyncFooterState {
        let lib = connection.libraryID
        guard !lib.isEmpty else { return .synced }
        let count = syncStore.pendingCount(for: lib)
        if count == 0 { return .synced }
        if let err = syncStore.lastErrorMessage(for: lib) {
            return .failed(count, err)
        }
        return .pending(count)
    }

    /// 本地编辑落盘后立刻写入持久化队列，再按 1.5 秒防抖触发发送（切图/关窗/退出时队列已在盘上不会丢）。
    func enqueueLocalChange(
        libraryID: String,
        fingerprint: String,
        state: PhotoEditState?,
        isEdited: Bool,
        lookDisplayName: String?,
        photoID: Int?,
        updatedAtMs: Int64 = Int64(Date().timeIntervalSince1970 * 1000)
    ) {
        let fp = fingerprint.lowercased()
        let op: PinejayOutboxOp = (state != nil && isEdited) ? .put : .delete
        let existingRemote = syncStore.remoteEdit(libraryID: libraryID, fingerprint: fp)
        let existingOutbox = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp)
        let stateJSON: String?
        let summary: PinejayEditSummary?
        if op == .put, let state {
            let preserveSource = existingOutbox?.stateJSON ?? existingRemote?.stateJSON
            guard let encoded = try? PinejayEditCodec.encodeStateJSON(state, preservingUnknownFrom: preserveSource) else {
                return
            }
            stateJSON = encoded
            summary = PinejayEditCodec.extractSummary(from: state, lookDisplayName: lookDisplayName)
        } else {
            stateJSON = nil
            summary = nil
        }

        _ = syncStore.enqueueOutbox(
            libraryID: libraryID,
            fingerprint: fp,
            op: op,
            stateJSON: stateJSON,
            unknownSlicesJSON: existingOutbox?.unknownSlicesJSON ?? existingRemote?.unknownSlicesJSON,
            summary: summary,
            photoID: photoID,
            updatedAtMs: updatedAtMs
        )
        onSyncStateChanged()
        scheduleDebouncedUpload(libraryID: libraryID, fingerprint: fp)
    }

    func scheduleDebouncedUpload(libraryID: String, fingerprint: String) {
        let key = "\(libraryID)|\(fingerprint.lowercased())"
        debounceTasks[key]?.cancel()
        let delay = debounceNanoseconds
        debounceTasks[key] = Task { @MainActor [weak self] in
            if delay > 0 {
                try? await Task.sleep(nanoseconds: delay)
            }
            guard !Task.isCancelled, let self else { return }
            self.debounceTasks.removeValue(forKey: key)
            await self.uploadOutboxEntry(libraryID: libraryID, fingerprint: fingerprint.lowercased())
        }
    }

    /// 切到别的照片、点重试、回到前台、网络恢复、重连后：立即拉增量并排空当前图库队列。
    func syncNow() async {
        guard connection.isConnected else { return }
        let lib = connection.libraryID
        guard !lib.isEmpty else { return }
        await pullChanges(libraryID: lib)
        await flushPendingOutbox(libraryID: lib)
    }

    /// 切换照片时把刚才那张还没到 1.5 秒防抖的修改立即送出（若连着网）。
    func flushDebounce(for libraryID: String, fingerprint: String) {
        let fp = fingerprint.lowercased()
        let key = "\(libraryID)|\(fp)"
        guard debounceTasks[key] != nil else { return }
        debounceTasks[key]?.cancel()
        debounceTasks.removeValue(forKey: key)
        guard connection.isConnected, connection.libraryID == libraryID else { return }
        Task { @MainActor [weak self] in
            await self?.uploadOutboxEntry(libraryID: libraryID, fingerprint: fp)
        }
    }

    func cancelDebounceTimers() {
        for task in debounceTasks.values { task.cancel() }
        debounceTasks.removeAll()
    }

    func flushPendingOutbox(libraryID: String) async {
        guard connection.isConnected, connection.libraryID == libraryID else { return }
        let entries = syncStore.pendingEntries(for: libraryID)
        for entry in entries {
            guard connection.isConnected, connection.libraryID == libraryID else { break }
            await uploadOutboxEntry(libraryID: libraryID, fingerprint: entry.fingerprint)
        }
    }

    // MARK: - 拉取增量（GET /edits/changes）与 epoch 变更处理

    func pullChanges(libraryID: String) async {
        guard connection.isConnected, connection.libraryID == libraryID, !pullingChanges else { return }
        pullingChanges = true
        defer { pullingChanges = false }

        var (knownEpoch, cursor) = syncStore.syncCursor(for: libraryID)
        var didResetForEpoch = false

        while connection.isConnected && connection.libraryID == libraryID {
            do {
                let page = try await client.fetchEditChanges(after: cursor, limit: 200)
                if let prevEpoch = knownEpoch, prevEpoch != page.epoch {
                    // 服务端 epoch 变化（备份恢复/重建）：游标归零重新全拉，本机未发队列走冲突处理
                    syncStore.resetForEpochChange(libraryID: libraryID, newEpoch: page.epoch)
                    knownEpoch = page.epoch
                    cursor = 0
                    didResetForEpoch = true
                    onSyncStateChanged()
                    continue
                }
                knownEpoch = page.epoch
                for change in page.changes {
                    await handleIncomingChange(change, libraryID: libraryID)
                }
                cursor = page.nextAfter
                syncStore.updateCursor(libraryID: libraryID, epoch: page.epoch, nextAfter: cursor)
                onSyncStateChanged()
                if !page.hasMore { break }
            } catch {
                break
            }
        }

        if didResetForEpoch, let newEpoch = knownEpoch {
            await resolveOutboxAfterEpochChange(libraryID: libraryID, newEpoch: newEpoch)
        }
    }

    private func handleIncomingChange(_ change: PinejayRemoteEditRecord, libraryID: String) async {
        let fp = change.fingerprint.lowercased()
        let echoKey = "\(libraryID)|\(fp)|\(change.version)|\(change.seq)"
        if recentSelfWrites.remove(echoKey) != nil {
            syncStore.recordRemoteEdit(libraryID: libraryID, record: change)
            return
        }
        if let existing = syncStore.remoteEdit(libraryID: libraryID, fingerprint: fp),
           existing.epoch == change.epoch,
           existing.version >= change.version {
            // 已经本地已知或刚自己写回的同/旧版本，绝不当成外部修改盖回来
            return
        }

        syncStore.recordRemoteEdit(libraryID: libraryID, record: change)
        if let pending = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp) {
            await resolveConflict(libraryID: libraryID, outbox: pending, serverEpoch: change.epoch, serverCurrent: change)
        } else {
            onRemoteEditAppliedToOpenPhoto(libraryID, fp, change)
        }
    }

    private func resolveOutboxAfterEpochChange(libraryID: String, newEpoch: String) async {
        let pending = syncStore.pendingEntries(for: libraryID)
        for entry in pending {
            guard connection.isConnected, connection.libraryID == libraryID else { break }
            let serverCurrent = syncStore.remoteEdit(libraryID: libraryID, fingerprint: entry.fingerprint)
                ?? PinejayRemoteEditRecord(
                    epoch: newEpoch,
                    fingerprint: entry.fingerprint,
                    files: [],
                    version: 0,
                    seq: 0,
                    cleared: false,
                    stateJSON: nil,
                    unknownSlicesJSON: nil,
                    summary: nil,
                    updatedAt: nil,
                    snapshotsCount: 0
                )
            await resolveConflict(libraryID: libraryID, outbox: entry, serverEpoch: newEpoch, serverCurrent: serverCurrent)
        }
    }

    // MARK: - 单条队列发送（PUT / DELETE）与发送中再改续发

    func uploadOutboxEntry(libraryID: String, fingerprint: String) async {
        let fp = fingerprint.lowercased()
        guard connection.isConnected, connection.libraryID == libraryID else { return }
        let flightKey = "\(libraryID)|\(fp)"
        guard !inFlightFingerprints.contains(flightKey) else { return }
        inFlightFingerprints.insert(flightKey)
        defer { inFlightFingerprints.remove(flightKey) }

        while connection.isConnected && connection.libraryID == libraryID {
            guard let entry = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp) else { return }
            let sentGen = entry.generation
            do {
                let serverRecord = try await sendMutation(entry: entry, saveSnapshot: false)
                recordSelfWrite(libraryID: libraryID, record: serverRecord)
                let finishedAll = syncStore.completeOutboxIfUnchanged(
                    libraryID: libraryID,
                    fingerprint: fp,
                    expectedGeneration: sentGen,
                    serverRecord: serverRecord
                )
                onSyncStateChanged()
                if finishedAll { return }
                // 发送过程中用户又改了（generation 变大），继续循环立即发最新那份
            } catch let conflict as PinejayEditConflict {
                let resolved = await resolveConflict(
                    libraryID: libraryID,
                    outbox: entry,
                    serverEpoch: conflict.epoch,
                    serverCurrent: conflict.current
                )
                if !resolved { return }
                // 若冲突解决过程中用户又改了，循环会继续发送新 generation
            } catch is CancellationError {
                return
            } catch {
                syncStore.markOutboxError(
                    libraryID: libraryID,
                    fingerprint: fp,
                    generation: sentGen,
                    message: error.localizedDescription
                )
                onSyncStateChanged()
                return
            }
        }
    }

    private func sendMutation(
        entry: PinejayOutboxEntry,
        saveSnapshot: Bool,
        overrideVersion: Int? = nil,
        overrideEpoch: String? = nil
    ) async throws -> PinejayRemoteEditRecord {
        let expVer = overrideVersion ?? entry.baseVersion
        let expEpoch = overrideEpoch ?? entry.baseEpoch
        switch entry.op {
        case .put:
            guard let stateJSON = entry.stateJSON else { throw PinejayAPIError.invalidResponse }
            return try await client.putEdit(
                fingerprint: entry.fingerprint,
                expectedVersion: expVer,
                expectedEpoch: expEpoch,
                stateJSON: stateJSON,
                unknownSlicesJSON: entry.unknownSlicesJSON,
                summary: entry.summary,
                saveSnapshot: saveSnapshot
            )
        case .delete:
            return try await client.deleteEdit(
                fingerprint: entry.fingerprint,
                expectedVersion: expVer,
                expectedEpoch: expEpoch,
                saveSnapshot: saveSnapshot
            )
        }
    }

    // MARK: - 冲突自动解决（2 分钟内以本机为准，快照存成功前绝不丢任何一份）

    @discardableResult
    private func resolveConflict(
        libraryID: String,
        outbox: PinejayOutboxEntry,
        serverEpoch: String,
        serverCurrent: PinejayRemoteEditRecord
    ) async -> Bool {
        let serverDate = PinejayEditCodec.parseISO8601Date(serverCurrent.updatedAt)
        let localDate = Date(timeIntervalSince1970: Double(outbox.updatedAtMs) / 1000.0)

        // 服务端严格比本机新超过 2 分钟才用松鸦版本；差在 2 分钟以内（含本机更新）以本机为准
        let serverIsNewer: Bool = {
            guard let serverDate, serverCurrent.version > 0 else { return false }
            return serverDate.timeIntervalSince(localDate) > Self.localBiasSeconds
        }()

        if serverIsNewer {
            return await adoptRemoteVersionSavingLocalSnapshot(
                libraryID: libraryID,
                outbox: outbox,
                serverEpoch: serverEpoch,
                serverCurrent: serverCurrent
            )
        } else {
            return await keepLocalVersionSavingRemoteSnapshot(
                libraryID: libraryID,
                outbox: outbox,
                serverEpoch: serverEpoch,
                serverCurrent: serverCurrent
            )
        }
    }

    private func adoptRemoteVersionSavingLocalSnapshot(
        libraryID: String,
        outbox: PinejayOutboxEntry,
        serverEpoch: String,
        serverCurrent: PinejayRemoteEditRecord
    ) async -> Bool {
        let fp = outbox.fingerprint
        // 快照存成功之前绝不能丢掉本机这份修改
        if outbox.op == .put, let localStateJSON = outbox.stateJSON {
            do {
                _ = try await client.createEditSnapshot(
                    fingerprint: fp,
                    version: max(0, outbox.baseVersion),
                    stateJSON: localStateJSON,
                    unknownSlicesJSON: outbox.unknownSlicesJSON,
                    summary: outbox.summary
                )
            } catch {
                syncStore.markOutboxError(
                    libraryID: libraryID,
                    fingerprint: fp,
                    generation: outbox.generation,
                    message: error.localizedDescription
                )
                onSyncStateChanged()
                return false
            }
        }

        // 快照已安全落盘到松鸦，现在才替换本机
        syncStore.recordRemoteEdit(libraryID: libraryID, record: serverCurrent)
        let stillLatest = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp)?.generation == outbox.generation
        if stillLatest {
            syncStore.removeOutboxIfUnchanged(libraryID: libraryID, fingerprint: fp, expectedGeneration: outbox.generation)
            onRemoteEditAppliedToOpenPhoto(libraryID, fp, serverCurrent)
        } else {
            syncStore.updateOutboxBase(libraryID: libraryID, fingerprint: fp, baseVersion: serverCurrent.version, baseEpoch: serverEpoch)
        }
        onSyncStateChanged()
        onNoticeBanner(PinejaySyncNoticeBanner(
            fingerprint: fp,
            kind: .conflictAdoptedRemote,
            message: L10n.text("松鸦上有更新的修改，已换成松鸦版本，你刚才的修改已存进快照。")
        ))
        return true
    }

    private func keepLocalVersionSavingRemoteSnapshot(
        libraryID: String,
        outbox: PinejayOutboxEntry,
        serverEpoch: String,
        serverCurrent: PinejayRemoteEditRecord
    ) async -> Bool {
        let fp = outbox.fingerprint
        let shouldSaveRemoteSnapshot = serverCurrent.version > 0 && !serverCurrent.cleared
        do {
            let saved = try await sendMutation(
                entry: outbox,
                saveSnapshot: shouldSaveRemoteSnapshot,
                overrideVersion: serverCurrent.version,
                overrideEpoch: serverEpoch
            )
            recordSelfWrite(libraryID: libraryID, record: saved)
            _ = syncStore.completeOutboxIfUnchanged(
                libraryID: libraryID,
                fingerprint: fp,
                expectedGeneration: outbox.generation,
                serverRecord: saved
            )
            onSyncStateChanged()
            if shouldSaveRemoteSnapshot {
                onNoticeBanner(PinejaySyncNoticeBanner(
                    fingerprint: fp,
                    kind: .conflictKeptLocal,
                    message: L10n.text("松鸦上也有改动，已保留你的修改，旧版本已存进快照。")
                ))
            }
            return true
        } catch {
            syncStore.markOutboxError(
                libraryID: libraryID,
                fingerprint: fp,
                generation: outbox.generation,
                message: error.localizedDescription
            )
            onSyncStateChanged()
            return false
        }
    }

    // MARK: - previous 沿用 / 忽略 与 冲突快照读写

    func acceptPreviousEdit(_ prompt: PinejayPendingPreviousPrompt) async throws -> PinejayRemoteEditRecord {
        let saved = try await client.putEdit(
            fingerprint: prompt.fingerprint,
            expectedVersion: 0,
            expectedEpoch: prompt.epoch,
            stateJSON: prompt.previous.stateJSON,
            unknownSlicesJSON: prompt.previous.unknownSlicesJSON,
            summary: prompt.previous.summary,
            saveSnapshot: false
        )
        recordSelfWrite(libraryID: prompt.libraryID, record: saved)
        syncStore.recordRemoteEdit(libraryID: prompt.libraryID, record: saved)
        onSyncStateChanged()
        return saved
    }

    func dismissPreviousEdit(_ prompt: PinejayPendingPreviousPrompt) async throws -> PinejayRemoteEditRecord {
        let cleared = try await client.deleteEdit(
            fingerprint: prompt.fingerprint,
            expectedVersion: 0,
            expectedEpoch: prompt.epoch,
            saveSnapshot: false
        )
        recordSelfWrite(libraryID: prompt.libraryID, record: cleared)
        syncStore.recordRemoteEdit(libraryID: prompt.libraryID, record: cleared)
        onSyncStateChanged()
        return cleared
    }

    func listRemoteSnapshots(fingerprint: String) async throws -> [PinejayRemoteSnapshotMeta] {
        try await client.listEditSnapshots(fingerprint: fingerprint)
    }

    func fetchRemoteSnapshot(fingerprint: String, snapshotID: Int) async throws -> PinejayRemoteSnapshotDetail {
        try await client.fetchEditSnapshot(fingerprint: fingerprint, snapshotID: snapshotID)
    }

    private func recordSelfWrite(libraryID: String, record: PinejayRemoteEditRecord) {
        let key = "\(libraryID)|\(record.fingerprint.lowercased())|\(record.version)|\(record.seq)"
        recentSelfWrites.insert(key)
        if recentSelfWrites.count > 512 {
            recentSelfWrites.removeAll()
            recentSelfWrites.insert(key)
        }
    }
}
