import Foundation
import RawLabKit

/// 松鸦后台批量任务（按相册导出、老照片重修）共用的总体阶段。
enum PinejayBatchJobPhase: Equatable, Sendable {
    case configuring
    case running
    case stopping
    case pausedAuthRequired(reason: String, canResume: Bool)
    case stoppedDiskFull(reason: String)
    case stopped
    case completed

    var isActiveWork: Bool {
        self == .running || self == .stopping
    }

    var isPausedOrActive: Bool {
        if isActiveWork { return true }
        if case .pausedAuthRequired = self { return true }
        return false
    }
}

/// 松鸦后台批量任务共用的领域错误与人话映射。
enum PinejayBatchJobError: Error, LocalizedError, Equatable, Sendable {
    case unsupportedNewerEdit
    case destinationNotWritable
    case diskFull
    case editChangedElsewhere
    case notRawForAI
    case unsupportedCameraFormatForAI

    var errorDescription: String? {
        switch self {
        case .unsupportedNewerEdit:
            return L10n.text("这份编辑来自更新版本的 RawLab，当前版本无法处理。")
        case .destinationNotWritable:
            return L10n.text("写不进目标文件夹，请检查文件夹权限或重新选择。")
        case .diskFull:
            return L10n.text("磁盘空间不够，已停止任务。请清理空间后再试。")
        case .editChangedElsewhere:
            return L10n.text("这张刚在别处改过")
        case .notRawForAI:
            return L10n.text("这张照片不是 RAW 格式，不支持 AI 降噪。")
        case .unsupportedCameraFormatForAI:
            return L10n.text("此相机格式不支持 AI 降噪。")
        }
    }

    /// 把底层 API / 渲染 / I/O 错误翻译成用户看得懂的原因。
    static func humanReadableReason(for error: Error) -> String {
        if let jobErr = error as? PinejayBatchJobError {
            return jobErr.localizedDescription
        }
        if let exportErr = error as? PinejayAlbumExportError {
            return exportErr.localizedDescription
        }
        if let renderErr = error as? PinejayRenderJobError {
            return renderErr.localizedDescription
        }
        if let transferErr = error as? AdjustmentTransferError, case .missingLook(let name) = transferErr {
            return L10n.format("本机没有外观文件“%@”。", name)
        }
        if error is PinejayEditConflict {
            return PinejayBatchJobError.editChangedElsewhere.localizedDescription
        }
        if let apiErr = error as? PinejayAPIError {
            switch apiErr {
            case .folderOffline:
                return L10n.text("原图所在的硬盘没有接上。")
            case .fileMissing:
                return L10n.text("松鸦里找不到这张照片的原图。")
            case .noSupportedFile:
                return L10n.text("这张照片没有可处理的原图。")
            case .fileChanged:
                return L10n.text("原图刚被改动，松鸦还没重新索引，稍后再试。")
            case .forbidden:
                return L10n.text("没有权限访问这张照片。")
            case .diskFull:
                return PinejayBatchJobError.diskFull.localizedDescription
            case .unauthorized:
                return L10n.text("松鸦登录已过期，请重新登录后继续。")
            case .libraryChanged:
                return L10n.text("松鸦图库已切换，请重新登录原来的图库后继续。")
            case .network:
                return L10n.text("网络断开了，没能连上松鸦。")
            case .serverError(let status, let code, let message):
                if status == 403 || code == "forbidden" {
                    return L10n.text("没有权限访问这张照片。")
                }
                return message
            default:
                return apiErr.localizedDescription
            }
        }
        if let urlErr = error as? URLError, urlErr.code != .cancelled {
            return L10n.text("网络断开了，没能连上松鸦。")
        }
        if PinejayClient.isDiskFullError(error) {
            return PinejayBatchJobError.diskFull.localizedDescription
        }
        let ns = error as NSError
        if ns.domain == NSCocoaErrorDomain && (ns.code == NSFileWriteNoPermissionError || ns.code == NSFileNoSuchFileError) {
            return PinejayBatchJobError.destinationNotWritable.localizedDescription
        }
        if ns.domain == NSPOSIXErrorDomain && (ns.code == Int(EACCES) || ns.code == Int(EPERM) || ns.code == Int(EROFS)) {
            return PinejayBatchJobError.destinationNotWritable.localizedDescription
        }
        return error.localizedDescription
    }

    static func isTransientNetworkError(_ error: Error) -> Bool {
        if case PinejayAPIError.network = error { return true }
        if let urlErr = error as? URLError {
            switch urlErr.code {
            case .timedOut, .cannotFindHost, .cannotConnectToHost, .networkConnectionLost,
                 .dnsLookupFailed, .notConnectedToInternet, .internationalRoamingOff,
                 .callIsActive, .dataNotAllowed, .secureConnectionFailed:
                return true
            default:
                return false
            }
        }
        return false
    }

    static func isAuthOrLibraryError(_ error: Error) -> Bool {
        if case PinejayAPIError.unauthorized = error { return true }
        if case PinejayAPIError.libraryChanged = error { return true }
        return false
    }

    static func isDiskFull(_ error: Error) -> Bool {
        if case PinejayBatchJobError.diskFull = error { return true }
        if case PinejayAlbumExportError.diskFull = error { return true }
        if case PinejayAPIError.diskFull = error { return true }
        return PinejayClient.isDiskFullError(error)
    }
}

/// 逐张批量任务解析出的当前最新编辑（含 outbox 优先与版本号/epoch 信息）。
struct PinejayResolvedEdit {
    let state: PhotoEditState?
    let rawStateJSON: String?
    let unknownSlicesJSON: String?
    let summary: PinejayEditSummary?
    let baseVersion: Int
    let baseEpoch: String?
    let fromOutbox: Bool
    let outboxGeneration: UInt64?
    let wasUnedited: Bool
}

/// 逐张批量任务单步执行后的流转指令。
enum PinejayBatchItemFlow {
    case continued
    case stoppedByUser
    case pausedAuth(String)
    case diskFull
}

/// 松鸦批量任务的共用逐张执行引擎（按相册导出、老照片重修共用）：
/// 统一负责停止、下载原图与导出保护、当前张落盘后再预取下一张、拖滑块让路（每张最多 3 次）、
/// 断网自动重试一次、会话过期/换库暂停与续跑、磁盘空间不足整批停，以及本机未传编辑优先读取。
@MainActor
final class PinejayBatchJobRunner {
    typealias DiskSpaceProvider = @Sendable (URL) -> Int64?
    typealias FileSelector = @MainActor (PinejayPhotoDetail) -> PinejayPhotoFile?

    static let maxYieldsPerPhoto = 3

    let client: PinejayClient
    let connection: PinejayConnectionStore
    let syncStore: PinejaySyncStore
    let originalCache: PinejayOriginalCache
    let renderQueue: DispatchQueue

    weak var model: EditorModel?

    var diskSpaceProvider: DiskSpaceProvider = { url in
        let vals = try? url.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey, .volumeAvailableCapacityKey])
        if let important = vals?.volumeAvailableCapacityForImportantUsage { return important }
        if let avail = vals?.volumeAvailableCapacity { return Int64(avail) }
        return nil
    }
    var minimumFreeDiskBytes: Int64 = 32 * 1024 * 1024
    var networkRetryDelayNanoseconds: UInt64 = 1_500_000_000
    var foregroundQuietDelay: TimeInterval = 0.8

    var onPhaseChanged: (PinejayBatchJobPhase) -> Void = { _ in }
    var onActivityChanged: (Bool) -> Void = { _ in }

    private(set) var phase: PinejayBatchJobPhase = .configuring {
        didSet {
            if phase != oldValue {
                onPhaseChanged(phase)
            }
        }
    }

    var workerTask: Task<Void, Never>?
    var prefetchTask: Task<Void, Never>?
    var stopRequested = false
    var authLostRequested = false
    var yieldRequested = false
    /// 这一张已经让过几次路。一直拖滑块时不能让它没完没了地重来。
    var yieldCount = 0
    var currentRenderToken: AIPreparation?
    var lastForegroundActivity = Date.distantPast
    var detailCache: [Int: PinejayPhotoDetail] = [:]

    init(
        client: PinejayClient,
        connection: PinejayConnectionStore,
        syncStore: PinejaySyncStore,
        originalCache: PinejayOriginalCache,
        queueLabel: String
    ) {
        self.client = client
        self.connection = connection
        self.syncStore = syncStore
        self.originalCache = originalCache
        self.renderQueue = DispatchQueue(label: queueLabel, qos: .utility)
    }

    func setPhase(_ next: PinejayBatchJobPhase) {
        phase = next
    }

    /// 用户拖滑块或前台执行操作时调用：让正在渲染的这一张让路，等停手后自动重做。
    func yieldToForeground() {
        lastForegroundActivity = Date()
        guard phase == .running, let token = currentRenderToken, !yieldRequested,
              yieldCount < Self.maxYieldsPerPhoto else { return }
        yieldCount += 1
        yieldRequested = true
        token.cancel()
    }

    /// 断开连接或令牌失效时通知：停止预取并标记待暂停，不打断已完成下载正在本地收尾的那一张。
    func handleSessionLost() {
        guard phase.isActiveWork else { return }
        authLostRequested = true
        prefetchTask?.cancel()
        prefetchTask = nil
    }

    /// 重新连接松鸦后通知：若之前因过期或换库暂停，回到原图库后允许继续做剩下的。
    func handleReconnected(libraryID: String, expectedLibraryID: String, resumeMessage: String) {
        guard case .pausedAuthRequired = phase else { return }
        if libraryID == expectedLibraryID {
            phase = .pausedAuthRequired(reason: resumeMessage, canResume: true)
        } else {
            phase = .pausedAuthRequired(
                reason: L10n.text("当前连接的是另一个松鸦图库，请重新连接原来的图库后再继续。"),
                canResume: false
            )
        }
    }

    func stop() {
        guard phase == .running else { return }
        stopRequested = true
        phase = .stopping
        currentRenderToken?.cancel()
        // 正在下载大原图时也马上停；已下的半截留在缓存里，下次续传
        workerTask?.cancel()
        prefetchTask?.cancel()
        prefetchTask = nil
    }

    func cancelAllTasksForReset() {
        workerTask?.cancel()
        workerTask = nil
        prefetchTask?.cancel()
        prefetchTask = nil
        currentRenderToken?.cancel()
        currentRenderToken = nil
        detailCache.removeAll()
    }

    func waitForCompletion() async {
        await workerTask?.value
    }

    func hasSufficientDiskSpace(at directory: URL) -> Bool {
        guard let available = diskSpaceProvider(directory) else { return true }
        return available >= minimumFreeDiskBytes
    }

    func markPausedAuth(expectedLibraryID: String) {
        let reason: String
        if !connection.libraryID.isEmpty && connection.libraryID != expectedLibraryID {
            reason = L10n.text("松鸦图库已切换，请重新登录原来的图库后继续。")
        } else {
            reason = L10n.text("松鸦登录已过期，请重新登录后继续。")
        }
        phase = .pausedAuthRequired(reason: reason, canResume: false)
    }

    // MARK: - 启动统一执行循环

    @discardableResult
    func launchLoop(
        libraryID: String,
        indices: [Int],
        extraDiskCheckDirectories: [URL],
        diskFullReason: String,
        isItemCompletedWork: @escaping @MainActor (Int) -> Bool,
        markWaiting: @escaping @MainActor (Int) -> Void,
        markRemainingNotDone: @escaping @MainActor ([Int]) -> Void,
        processItem: @escaping @MainActor (_ itemIndex: Int, _ nextPhotoID: Int?) async -> PinejayBatchItemFlow,
        photoIDForIndex: @escaping @MainActor (Int) -> Int,
        shouldDefer: (@MainActor (Int) -> Bool)? = nil
    ) -> Bool {
        guard connection.isConnected, !libraryID.isEmpty else {
            phase = .pausedAuthRequired(
                reason: L10n.text("松鸦登录已过期，请重新登录后继续。"),
                canResume: false
            )
            return false
        }
        stopRequested = false
        authLostRequested = false
        yieldRequested = false
        phase = .running
        onActivityChanged(true)

        workerTask = Task { @MainActor [weak self] in
            guard let self else { return }
            defer {
                self.prefetchTask?.cancel()
                self.prefetchTask = nil
                self.currentRenderToken = nil
                Task { await self.originalCache.clearExportProtection() }
                self.onActivityChanged(false)
            }

            var queue = indices
            var deferredOnce = Set<Int>()
            var pos = 0
            while pos < queue.count {
                let idx = queue[pos]
                if let shouldDefer, shouldDefer(idx), pos + 1 < queue.count, deferredOnce.insert(idx).inserted {
                    queue.remove(at: pos)
                    queue.append(idx)
                    continue
                }
                if self.authLostRequested || !self.connection.isConnected || self.connection.libraryID != libraryID {
                    self.markPausedAuth(expectedLibraryID: libraryID)
                    return
                }
                if self.stopRequested {
                    markRemainingNotDone(Array(queue[pos...]))
                    self.phase = .stopped
                    return
                }
                let diskDirs = extraDiskCheckDirectories + [self.originalCache.rootDirectory]
                if diskDirs.contains(where: { !self.hasSufficientDiskSpace(at: $0) }) {
                    markRemainingNotDone(Array(queue[pos...]))
                    self.phase = .stoppedDiskFull(reason: diskFullReason)
                    return
                }

                let nextPhotoID = pos + 1 < queue.count ? photoIDForIndex(queue[pos + 1]) : nil
                self.yieldCount = 0
                let outcome = await processItem(idx, nextPhotoID)

                switch outcome {
                case .continued:
                    pos += 1
                    continue
                case .stoppedByUser:
                    if self.authLostRequested || !self.connection.isConnected || self.connection.libraryID != libraryID {
                        if !isItemCompletedWork(idx) { markWaiting(idx) }
                        self.markPausedAuth(expectedLibraryID: libraryID)
                        return
                    }
                    markRemainingNotDone(Array(queue[pos...]))
                    self.phase = .stopped
                    return
                case .pausedAuth(let reason):
                    if !isItemCompletedWork(idx) { markWaiting(idx) }
                    let canResume = self.connection.isConnected && self.connection.libraryID == libraryID
                    self.phase = .pausedAuthRequired(reason: reason, canResume: canResume)
                    return
                case .diskFull:
                    markRemainingNotDone(Array(queue[pos...]))
                    self.phase = .stoppedDiskFull(reason: diskFullReason)
                    return
                }
            }

            self.phase = .completed
        }
        return true
    }

    // MARK: - 共用步骤：详情、下载+保护+落盘后预取、解析编辑、带让路渲染

    func fetchDetailCached(photoID: Int, libraryID: String) async throws -> PinejayPhotoDetail {
        try await withSingleNetworkRetry {
            if let cached = self.detailCache[photoID] { return cached }
            let fetched = try await self.client.fetchPhotoDetail(id: photoID, expectedLibraryID: libraryID)
            self.detailCache[photoID] = fetched
            return fetched
        }
    }

    func downloadProtectedOriginal(
        file: PinejayPhotoFile,
        libraryID: String,
        nextPhotoID: Int?,
        nextFileSelector: @escaping FileSelector = { $0.preferredFile() },
        onProgress: @escaping @Sendable (Int64, Int64) -> Void
    ) async throws -> PinejayCachedOriginal {
        let cached: PinejayCachedOriginal = try await withSingleNetworkRetry {
            try await self.originalCache.ensureCached(
                libraryID: libraryID,
                file: file,
                client: self.client,
                isPrefetch: false,
                onProgress: onProgress
            )
        }
        await originalCache.addExportProtection(libraryID: libraryID, fingerprint: cached.fingerprint)
        if !stopRequested && !authLostRequested {
            // 这张下完、开始渲染时才提前下载下一张：缓存在前台下载期间不接受预下载
            scheduleNextPrefetch(nextPhotoID: nextPhotoID, libraryID: libraryID, fileSelector: nextFileSelector)
        }
        return cached
    }

    func releaseOriginalProtection(libraryID: String, fingerprint: String) {
        let cache = originalCache
        Task {
            await cache.removeExportProtection(libraryID: libraryID, fingerprint: fingerprint)
            await cache.evictIfNeeded(reserveBytes: 0)
        }
    }

    func scheduleNextPrefetch(
        nextPhotoID: Int?,
        libraryID: String,
        fileSelector: @escaping FileSelector = { $0.preferredFile() }
    ) {
        prefetchTask?.cancel()
        prefetchTask = nil
        guard let nextPhotoID else { return }
        prefetchTask = Task(priority: .utility) { @MainActor [weak self] in
            guard let self, !Task.isCancelled, !self.stopRequested else { return }
            do {
                let detail: PinejayPhotoDetail
                if let cached = self.detailCache[nextPhotoID] {
                    detail = cached
                } else {
                    detail = try await self.client.fetchPhotoDetail(id: nextPhotoID, expectedLibraryID: libraryID)
                    self.detailCache[nextPhotoID] = detail
                }
                guard !Task.isCancelled, !self.stopRequested, !detail.isVideo, detail.available,
                      let file = fileSelector(detail) else { return }
                _ = try await self.originalCache.ensureCached(
                    libraryID: libraryID,
                    file: file,
                    client: self.client,
                    isPrefetch: true
                )
            } catch {
                // 预下载失败或因缓存上限放弃时不报错，留给正式轮到这张时再下
            }
        }
    }

    func resolveLatestEdit(
        libraryID: String,
        file: PinejayPhotoFile,
        fingerprint: String
    ) async throws -> PinejayResolvedEdit {
        if let model {
            if model.activeRemotePhoto?.libraryID == libraryID,
               model.activeRemotePhoto?.fingerprint == fingerprint,
               !model.scheduler.interacting,
               model.hasUnsavedManualDraft {
                _ = ParameterValueField.resolvePendingInputs()
                _ = model.saveEdits()
            }
            _ = model.editStore?.flushPendingCommits()
        }

        // 本机有未同步到松鸦的编辑时，必须优先使用本机这一版
        if let outbox = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fingerprint) {
            if outbox.op == .delete {
                return PinejayResolvedEdit(
                    state: nil,
                    rawStateJSON: nil,
                    unknownSlicesJSON: nil,
                    summary: nil,
                    baseVersion: outbox.baseVersion,
                    baseEpoch: outbox.baseEpoch,
                    fromOutbox: true,
                    outboxGeneration: outbox.generation,
                    wasUnedited: true
                )
            }
            guard let stateJSON = outbox.stateJSON else {
                return PinejayResolvedEdit(
                    state: nil,
                    rawStateJSON: nil,
                    unknownSlicesJSON: nil,
                    summary: nil,
                    baseVersion: outbox.baseVersion,
                    baseEpoch: outbox.baseEpoch,
                    fromOutbox: true,
                    outboxGeneration: outbox.generation,
                    wasUnedited: true
                )
            }
            switch PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: outbox.unknownSlicesJSON) {
            case .decoded(let state):
                return PinejayResolvedEdit(
                    state: state,
                    rawStateJSON: stateJSON,
                    unknownSlicesJSON: outbox.unknownSlicesJSON,
                    summary: outbox.summary,
                    baseVersion: outbox.baseVersion,
                    baseEpoch: outbox.baseEpoch,
                    fromOutbox: true,
                    outboxGeneration: outbox.generation,
                    wasUnedited: false
                )
            case .unsupportedReadOnly:
                throw PinejayBatchJobError.unsupportedNewerEdit
            }
        }

        // 否则向松鸦拉取最新编辑
        let remoteEdit: PinejayFileEditResponse = try await withSingleNetworkRetry {
            try await self.client.fetchFileEdit(fileID: file.id, expectedLibraryID: libraryID)
        }
        guard remoteEdit.version > 0, !remoteEdit.cleared, let stateJSON = remoteEdit.stateJSON else {
            return PinejayResolvedEdit(
                state: nil,
                rawStateJSON: nil,
                unknownSlicesJSON: nil,
                summary: nil,
                baseVersion: remoteEdit.version,
                baseEpoch: remoteEdit.epoch,
                fromOutbox: false,
                outboxGeneration: nil,
                wasUnedited: true
            )
        }
        switch PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: remoteEdit.unknownSlicesJSON) {
        case .decoded(let state):
            return PinejayResolvedEdit(
                state: state,
                rawStateJSON: stateJSON,
                unknownSlicesJSON: remoteEdit.unknownSlicesJSON,
                summary: remoteEdit.summary,
                baseVersion: remoteEdit.version,
                baseEpoch: remoteEdit.epoch,
                fromOutbox: false,
                outboxGeneration: nil,
                wasUnedited: false
            )
        case .unsupportedReadOnly:
            throw PinejayBatchJobError.unsupportedNewerEdit
        }
    }

    func runRenderWithYield<T: Sendable>(
        checkDiskDirectory: URL? = nil,
        beforeAttempt: @MainActor () -> Void,
        execute: @escaping @Sendable (AIPreparation) throws -> T,
        cleanupOnFailure: @MainActor () -> Void = {}
    ) async throws -> T {
        guard let model else {
            throw RenderError.failed(L10n.text("编辑环境尚未就绪。"))
        }
        while true {
            await waitUntilEditorQuiet()
            if stopRequested || authLostRequested { throw CancellationError() }
            if let checkDiskDirectory, !hasSufficientDiskSpace(at: checkDiskDirectory) {
                throw PinejayBatchJobError.diskFull
            }

            beforeAttempt()
            yieldRequested = false

            let token = AIPreparation { _, _, _ in }
            currentRenderToken = token
            let lease = model.aiModelAccessTracker.beginReader()
            let queue = renderQueue
            let result: Result<T, Error> = await withCheckedContinuation { continuation in
                queue.async {
                    let res = Result { try autoreleasepool { try execute(token) } }
                    continuation.resume(returning: res)
                }
            }
            lease.end()
            currentRenderToken = nil

            switch result {
            case .failure(let error):
                cleanupOnFailure()
                if stopRequested || authLostRequested { throw CancellationError() }
                if yieldRequested || (token.isCancelled && !stopRequested && !authLostRequested) {
                    yieldRequested = false
                    continue
                }
                throw error
            case .success(let value):
                if stopRequested {
                    cleanupOnFailure()
                    throw CancellationError()
                }
                yieldRequested = false
                return value
            }
        }
    }

    func waitUntilEditorQuiet() async {
        while !stopRequested && !authLostRequested {
            let busy = model.map { $0.scheduler.interacting || $0.exporting || $0.importing || $0.autoExposing } ?? false
            let still = Date().timeIntervalSince(lastForegroundActivity)
            if !busy && still >= foregroundQuietDelay {
                return
            }
            let sleepSeconds = min(0.15, max(0.02, foregroundQuietDelay - still))
            try? await Task.sleep(nanoseconds: UInt64(sleepSeconds * 1_000_000_000))
        }
    }

    func withSingleNetworkRetry<T>(_ work: () async throws -> T) async throws -> T {
        do {
            return try await work()
        } catch {
            guard !stopRequested, !authLostRequested, PinejayBatchJobError.isTransientNetworkError(error) else {
                throw error
            }
            try? await Task.sleep(nanoseconds: networkRetryDelayNanoseconds)
            if stopRequested || authLostRequested { throw CancellationError() }
            return try await work()
        }
    }

    /// 把单张执行抛出的错误转为统一流转结果（鉴权暂停、磁盘满、停止或记录单张失败）。
    func classifyItemError(
        _ error: Error,
        libraryID: String,
        onItemFailed: @MainActor (String) -> Void,
        onItemNotDone: @MainActor () -> Void
    ) -> PinejayBatchItemFlow {
        if error is CancellationError {
            if authLostRequested || !connection.isConnected || connection.libraryID != libraryID {
                return .pausedAuth(L10n.text("松鸦登录已过期，请重新登录后继续。"))
            }
            if stopRequested { return .stoppedByUser }
            onItemNotDone()
            return .continued
        }
        if PinejayBatchJobError.isAuthOrLibraryError(error) || !connection.isConnected || connection.libraryID != libraryID {
            return .pausedAuth(PinejayBatchJobError.humanReadableReason(for: error))
        }
        if PinejayBatchJobError.isDiskFull(error) {
            return .diskFull
        }
        if stopRequested {
            return .stoppedByUser
        }
        onItemFailed(PinejayBatchJobError.humanReadableReason(for: error))
        return .continued
    }
}
