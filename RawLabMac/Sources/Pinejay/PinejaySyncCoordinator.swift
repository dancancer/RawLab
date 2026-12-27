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
    var onSyncPassFinished: () -> Void = {}
    var onNoticeBanner: (PinejaySyncNoticeBanner) -> Void = { _ in }
    var onRemoteEditAppliedToOpenPhoto: (
        _ libraryID: String,
        _ fingerprint: String,
        _ record: PinejayRemoteEditRecord
    ) -> Void = { _, _, _ in }
    var activeOpenFingerprintProvider: () -> String? = { nil }

    private var debounceTasks: [String: Task<Void, Never>] = [:]
    private var inFlightFingerprints: Set<String> = []
    private var pullingChanges = false
    private var pendingRepullLibraries: Set<String> = []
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
        guard connection.isConnected, !lib.isEmpty else {
            let count = lib.isEmpty ? syncStore.totalPendingCount() : syncStore.pendingCount(for: lib)
            return count > 0 ? .pending(count) : .empty
        }
        let count = syncStore.pendingCount(for: lib)
        if let persistErr = syncStore.persistenceErrorMessage(for: lib) {
            return .failed(max(1, count), persistErr)
        }
        if count == 0 { return .synced }
        if let err = syncStore.lastErrorMessage(for: lib) {
            return .failed(count, err)
        }
        return .pending(count)
    }

    /// 本地编辑落盘后立刻写入持久化队列，再按 1.5 秒防抖触发发送（切图/关窗/退出时队列已在盘上不会丢）。
    /// 只读照片直接拒绝写回；乱序旧 `notificationSeq` 直接忽略。
    func enqueueLocalChange(
        libraryID: String,
        fingerprint: String,
        state: PhotoEditState?,
        isEdited: Bool,
        lookDisplayName: String?,
        photoID: Int?,
        updatedAtMs: Int64 = Int64(Date().timeIntervalSince1970 * 1000),
        notificationSeq: UInt64? = nil
    ) {
        let fp = fingerprint.lowercased()
        guard !syncStore.isReadOnly(libraryID: libraryID, fingerprint: fp) else { return }
        let op: PinejayOutboxOp = (state != nil && isEdited) ? .put : .delete
        let existingBase = syncStore.appliedBase(libraryID: libraryID, fingerprint: fp)
        let existingOutbox = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp)
        let stateJSON: String?
        let summary: PinejayEditSummary?
        if op == .put, let state {
            let preserveSource = existingOutbox?.stateJSON ?? existingBase?.stateJSON
            guard let encoded = try? PinejayEditCodec.encodeStateJSON(state, preservingUnknownFrom: preserveSource) else {
                return
            }
            stateJSON = encoded
            summary = PinejayEditCodec.extractSummary(from: state, lookDisplayName: lookDisplayName)
        } else {
            stateJSON = nil
            summary = nil
        }

        guard syncStore.enqueueOutbox(
            libraryID: libraryID,
            fingerprint: fp,
            op: op,
            stateJSON: stateJSON,
            unknownSlicesJSON: existingOutbox?.unknownSlicesJSON ?? existingBase?.unknownSlicesJSON,
            summary: summary,
            photoID: photoID,
            updatedAtMs: updatedAtMs,
            notificationSeq: notificationSeq
        ) != nil else {
            return
        }
        onSyncStateChanged()
        scheduleDebouncedUpload(libraryID: libraryID, fingerprint: fp)
    }

    /// 原则一统一写回通道：用于「沿用」「从原图开始」「恢复旧版本」等显式动作，入队后立即经由单指纹发送循环送出。
    func enqueueAndUploadImmediate(
        libraryID: String,
        fingerprint: String,
        op: PinejayOutboxOp,
        stateJSON: String?,
        unknownSlicesJSON: String?,
        summary: PinejayEditSummary?,
        photoID: Int?,
        overrideBaseVersion: Int? = nil,
        overrideBaseEpoch: String? = nil
    ) async {
        let fp = fingerprint.lowercased()
        guard !syncStore.isReadOnly(libraryID: libraryID, fingerprint: fp) else { return }
        let key = "\(libraryID)|\(fp)"
        debounceTasks[key]?.cancel()
        debounceTasks.removeValue(forKey: key)
        guard syncStore.enqueueOutbox(
            libraryID: libraryID,
            fingerprint: fp,
            op: op,
            stateJSON: stateJSON,
            unknownSlicesJSON: unknownSlicesJSON,
            summary: summary,
            photoID: photoID,
            overrideBaseVersion: overrideBaseVersion,
            overrideBaseEpoch: overrideBaseEpoch
        ) != nil else {
            return
        }
        onSyncStateChanged()
        await uploadOutboxEntry(libraryID: libraryID, fingerprint: fp)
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
        syncStore.retryPersistOutboxIfNeeded(for: lib)
        await pullChanges(libraryID: lib)
        await flushPendingOutbox(libraryID: lib)
        onSyncPassFinished()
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
        guard connection.isConnected, connection.libraryID == libraryID else { return }
        if pullingChanges {
            pendingRepullLibraries.insert(libraryID)
            return
        }
        pullingChanges = true
        defer { pullingChanges = false }

        var runAgain = true
        while runAgain && connection.isConnected && connection.libraryID == libraryID {
            runAgain = false
            await pullChangesSinglePass(libraryID: libraryID)
            if pendingRepullLibraries.remove(libraryID) != nil {
                runAgain = true
            }
        }
    }

    private func pullChangesSinglePass(libraryID: String) async {
        var (knownEpoch, cursor) = syncStore.syncCursor(for: libraryID)
        var didResetForEpoch = false
        var touchedAnyPage = false

        while connection.isConnected && connection.libraryID == libraryID {
            do {
                let page = try await client.fetchEditChanges(after: cursor, limit: 200, expectedLibraryID: libraryID)
                if let prevEpoch = knownEpoch, prevEpoch != page.epoch {
                    // 只有 pullChanges 能切换 epoch，并与游标归零在同一处原子完成
                    syncStore.resetForEpochChange(libraryID: libraryID, newEpoch: page.epoch)
                    knownEpoch = page.epoch
                    cursor = 0
                    didResetForEpoch = true
                    touchedAnyPage = true
                    continue
                }
                knownEpoch = page.epoch
                let inFlightForLib = activeInFlightFingerprints(for: libraryID)
                let actions = syncStore.applyPulledPage(
                    libraryID: libraryID,
                    epoch: page.epoch,
                    nextAfter: page.nextAfter,
                    changes: page.changes,
                    selfWriteKeys: recentSelfWrites,
                    inFlightFingerprints: inFlightForLib,
                    activeOpenFingerprint: activeOpenFingerprintProvider()
                )
                for key in actions.consumedSelfWriteKeys {
                    recentSelfWrites.remove(key)
                }
                cursor = page.nextAfter
                touchedAnyPage = true

                for (_, remote) in actions.conflicts {
                    let fp = remote.fingerprint.lowercased()
                    let flightKey = "\(libraryID)|\(fp)"
                    guard !inFlightFingerprints.contains(flightKey) else { continue }
                    inFlightFingerprints.insert(flightKey)
                    if let currentOutbox = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp) {
                        await resolveConflict(libraryID: libraryID, outbox: currentOutbox, serverEpoch: remote.epoch, serverCurrent: remote)
                    }
                    inFlightFingerprints.remove(flightKey)
                }
                if let openRecord = actions.openPhotoUpdate {
                    let openFP = openRecord.fingerprint.lowercased()
                    if !inFlightFingerprints.contains("\(libraryID)|\(openFP)") {
                        onRemoteEditAppliedToOpenPhoto(libraryID, openFP, openRecord)
                    }
                }

                if !page.hasMore { break }
            } catch {
                break
            }
        }

        if didResetForEpoch, let newEpoch = knownEpoch {
            await resolveOutboxAfterEpochChange(libraryID: libraryID, newEpoch: newEpoch)
        }
        if touchedAnyPage {
            onSyncStateChanged()
            await syncStore.waitForBackgroundWrites()
        }
    }

    private func activeInFlightFingerprints(for libraryID: String) -> Set<String> {
        let prefix = "\(libraryID)|"
        var fps: Set<String> = []
        for key in inFlightFingerprints where key.hasPrefix(prefix) {
            fps.insert(String(key.dropFirst(prefix.count)))
        }
        return fps
    }

    private func resolveOutboxAfterEpochChange(libraryID: String, newEpoch: String) async {
        let pending = syncStore.pendingEntries(for: libraryID)
        for entry in pending {
            guard connection.isConnected, connection.libraryID == libraryID else { break }
            let fp = entry.fingerprint.lowercased()
            let flightKey = "\(libraryID)|\(fp)"
            guard !inFlightFingerprints.contains(flightKey) else { continue }
            inFlightFingerprints.insert(flightKey)
            if let currentOutbox = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp) {
                let serverCurrent = syncStore.remoteEdit(libraryID: libraryID, fingerprint: fp)
                    ?? PinejayRemoteEditRecord(
                        epoch: newEpoch,
                        fingerprint: fp,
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
                await resolveConflict(libraryID: libraryID, outbox: currentOutbox, serverEpoch: newEpoch, serverCurrent: serverCurrent)
            }
            inFlightFingerprints.remove(flightKey)
        }
    }

    // MARK: - 单条队列发送（PUT / DELETE）与发送中再改续发

    func uploadOutboxEntry(libraryID: String, fingerprint: String) async {
        let fp = fingerprint.lowercased()
        guard connection.isConnected, connection.libraryID == libraryID else { return }
        guard !syncStore.isReadOnly(libraryID: libraryID, fingerprint: fp) else { return }
        let flightKey = "\(libraryID)|\(fp)"
        guard !inFlightFingerprints.contains(flightKey) else { return }
        inFlightFingerprints.insert(flightKey)

        var needsEpochPull = false
        while connection.isConnected && connection.libraryID == libraryID {
            guard !syncStore.isReadOnly(libraryID: libraryID, fingerprint: fp) else { break }
            guard let entry = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fp) else { break }
            let sentGen = entry.generation
            let (knownEpochBefore, _) = syncStore.syncCursor(for: libraryID)
            do {
                let serverRecord = try await sendMutation(libraryID: libraryID, entry: entry, saveSnapshot: false)
                recordSelfWrite(libraryID: libraryID, record: serverRecord)
                if let prevEpoch = knownEpochBefore, prevEpoch != serverRecord.epoch {
                    needsEpochPull = true
                }
                let finishedAll = syncStore.completeOutboxIfUnchanged(
                    libraryID: libraryID,
                    fingerprint: fp,
                    expectedGeneration: sentGen,
                    serverRecord: serverRecord
                )
                onSyncStateChanged()
                if finishedAll { break }
                // 发送过程中用户又改了（generation 变大），继续循环立即发最新那份
            } catch let conflict as PinejayEditConflict {
                if conflict.reason == .epochChanged || (knownEpochBefore != nil && knownEpochBefore != conflict.epoch) {
                    needsEpochPull = true
                }
                let resolved = await resolveConflict(
                    libraryID: libraryID,
                    outbox: entry,
                    serverEpoch: conflict.epoch,
                    serverCurrent: conflict.current
                )
                if !resolved { break }
                // 若冲突解决过程中用户又改了，循环会继续发送新 generation
            } catch PinejayAPIError.libraryChanged {
                break
            } catch is CancellationError {
                break
            } catch {
                syncStore.markOutboxError(
                    libraryID: libraryID,
                    fingerprint: fp,
                    generation: sentGen,
                    message: error.localizedDescription
                )
                onSyncStateChanged()
                break
            }
        }
        inFlightFingerprints.remove(flightKey)

        if needsEpochPull && connection.isConnected && connection.libraryID == libraryID {
            await pullChanges(libraryID: libraryID)
        }
    }

    private func sendMutation(
        libraryID: String,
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
                saveSnapshot: saveSnapshot,
                expectedLibraryID: libraryID
            )
        case .delete:
            return try await client.deleteEdit(
                fingerprint: entry.fingerprint,
                expectedVersion: expVer,
                expectedEpoch: expEpoch,
                saveSnapshot: saveSnapshot,
                expectedLibraryID: libraryID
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
        // 先按解析后的内容比对：回包丢失导致重发 409 或增量拉到自己已提交内容时，直接当作已写成功，不存重复快照也不弹冲突提示
        if PinejayEditCodec.areSemanticallyEqual(outbox: outbox, remote: serverCurrent) {
            recordSelfWrite(libraryID: libraryID, record: serverCurrent)
            _ = syncStore.completeOutboxIfUnchanged(
                libraryID: libraryID,
                fingerprint: outbox.fingerprint,
                expectedGeneration: outbox.generation,
                serverRecord: serverCurrent
            )
            onSyncStateChanged()
            return true
        }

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
                    summary: outbox.summary,
                    expectedLibraryID: libraryID
                )
            } catch PinejayAPIError.libraryChanged {
                return false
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
            if activeOpenFingerprintProvider()?.lowercased() == fp {
                onRemoteEditAppliedToOpenPhoto(libraryID, fp, serverCurrent)
            } else {
                syncStore.recordAppliedBase(
                    libraryID: libraryID,
                    fingerprint: fp,
                    version: serverCurrent.version,
                    epoch: serverCurrent.epoch,
                    stateJSON: serverCurrent.cleared ? nil : serverCurrent.stateJSON,
                    unknownSlicesJSON: serverCurrent.cleared ? nil : serverCurrent.unknownSlicesJSON
                )
            }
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
                libraryID: libraryID,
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
        } catch PinejayAPIError.libraryChanged {
            return false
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

    // MARK: - 冲突快照查询（写回动作已统一归入 enqueueAndUploadImmediate 单通道）

    func listRemoteSnapshots(libraryID: String, fingerprint: String) async throws -> [PinejayRemoteSnapshotMeta] {
        try await client.listEditSnapshots(fingerprint: fingerprint, expectedLibraryID: libraryID)
    }

    func fetchRemoteSnapshot(libraryID: String, fingerprint: String, snapshotID: Int) async throws -> PinejayRemoteSnapshotDetail {
        try await client.fetchEditSnapshot(fingerprint: fingerprint, snapshotID: snapshotID, expectedLibraryID: libraryID)
    }

    func recordExternalSelfWrite(libraryID: String, record: PinejayRemoteEditRecord) {
        recordSelfWrite(libraryID: libraryID, record: record)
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
