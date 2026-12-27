import AppKit
import Foundation
import Observation
import RawLabKit

/// 松鸦相册/旅行批量导出控制器（@MainActor @Observable）：
/// - 单实例挂载在 `PinejayLibraryController` 上，关闭面板后继续在后台跑；
/// - 同一时间只允许一个任务，第二个提示先等前一个；
/// - 分页取全并按 `photo.id` 去重，清点修过/未修/视频数量；
/// - 执行循环见 `PinejayAlbumExportController+Execution.swift`。
@MainActor
@Observable
final class PinejayAlbumExportController {
    typealias RenderOperation = @Sendable (PinejayRenderRequest, AIPreparation) throws -> PinejayRenderOutcome
    typealias TimeWriteOperation = @Sendable (String, URL) -> PinejayExifTimeWriter.Outcome
    typealias DiskSpaceProvider = @Sendable (URL) -> Int64?

    let client: PinejayClient
    let connection: PinejayConnectionStore
    let syncStore: PinejaySyncStore
    let originalCache: PinejayOriginalCache
    let defaults: UserDefaults
    let runner: PinejayBatchJobRunner
    var renderQueue: DispatchQueue { runner.renderQueue }

    weak var model: EditorModel? {
        didSet { runner.model = model }
    }
    @ObservationIgnored var onExportActivityChanged: (Bool) -> Void = { _ in } {
        didSet { runner.onActivityChanged = onExportActivityChanged }
    }
    @ObservationIgnored var onRequestLogin: () -> Void = {}
    @ObservationIgnored var conflictingTaskTitleProvider: () -> String? = { nil }
    @ObservationIgnored var onOpenConflictingTask: () -> Void = {}
    @ObservationIgnored var renderOperation: RenderOperation = { try PinejayRenderJob.renderDetailed($0, cancellation: $1) }
    @ObservationIgnored var timeWriteOperation: TimeWriteOperation = { PinejayExifTimeWriter.applyCorrectedTakenTime($0, to: $1) }
    var diskSpaceProvider: DiskSpaceProvider {
        get { runner.diskSpaceProvider }
        set { runner.diskSpaceProvider = newValue }
    }
    /// 磁盘空间不足判断阈值（默认 32 MB；测试中可按需调小/调大）。
    var minimumFreeDiskBytes: Int64 {
        get { runner.minimumFreeDiskBytes }
        set { runner.minimumFreeDiskBytes = newValue }
    }
    /// 断网后自动重试一次的等待时长（默认 1.5 秒；测试中可缩短）。
    var networkRetryDelayNanoseconds: UInt64 {
        get { runner.networkRetryDelayNanoseconds }
        set { runner.networkRetryDelayNanoseconds = newValue }
    }
    /// 用户拖滑块或前台操作后，等待静下来的时长（默认 0.8 秒）。
    var foregroundQuietDelay: TimeInterval {
        get { runner.foregroundQuietDelay }
        set { runner.foregroundQuietDelay = newValue }
    }
    @ObservationIgnored var pageSize: Int = 100

    // MARK: - 界面绑定状态

    var isSheetPresented: Bool = false
    var busyAlertMessage: String?
    var busyAlertIsExternalTask: Bool = false

    var target: PinejayAlbumExportTarget?
    var jobLibraryID: String = ""
    var phase: PinejayAlbumExportPhase = .configuring

    var options: PinejayAlbumExportOptions {
        didSet { options.save(to: defaults) }
    }

    var loadingCatalog: Bool = false
    var catalogError: String?
    /// 分页拉回来的整本相册原始条目（已按 `photo.id` 去重）。
    var catalogItems: [PinejayAlbumExportItem] = []
    /// 本次任务展示与执行的条目列表。
    var items: [PinejayAlbumExportItem] = []

    // MARK: - 内部运行控制

    @ObservationIgnored var catalogTask: Task<Void, Never>?
    @ObservationIgnored var currentJobID = UUID()
    static let maxYieldsPerPhoto = PinejayBatchJobRunner.maxYieldsPerPhoto
    @ObservationIgnored var reservedOutputs: Set<URL> = []

    init(
        client: PinejayClient,
        connection: PinejayConnectionStore,
        syncStore: PinejaySyncStore,
        originalCache: PinejayOriginalCache,
        defaults: UserDefaults = .standard
    ) {
        self.client = client
        self.connection = connection
        self.syncStore = syncStore
        self.originalCache = originalCache
        self.defaults = defaults
        self.runner = PinejayBatchJobRunner(
            client: client,
            connection: connection,
            syncStore: syncStore,
            originalCache: originalCache,
            queueLabel: "rawlab.pinejay.albumExport"
        )
        self.options = PinejayAlbumExportOptions.load(from: defaults)
        self.runner.onPhaseChanged = { [weak self] next in
            self?.phase = next
        }
    }

    // MARK: - 统计属性

    var isRunning: Bool { phase.isActiveWork }
    var isBlockingRenderUploader: Bool { phase.isActiveWork }

    var catalogTotalCount: Int { catalogItems.count }
    var catalogVideoCount: Int { catalogItems.filter(\.isVideo).count }
    var catalogPhotoCount: Int { catalogItems.filter { !$0.isVideo }.count }
    var catalogEditedPhotoCount: Int { catalogItems.filter { !$0.isVideo && $0.isEdited }.count }
    var catalogUneditedPhotoCount: Int { catalogItems.filter { !$0.isVideo && !$0.isEdited }.count }

    /// 当前配置下将实际导出的照片数（不含视频）。
    var plannedExportPhotoCount: Int {
        options.editedOnly ? catalogEditedPhotoCount : catalogPhotoCount
    }

    var activeItemsForDisplay: [PinejayAlbumExportItem] {
        phase == .configuring ? previewItemsForCurrentOptions() : items
    }

    /// 总数和进度只数照片，跳过的视频另外写明。
    var totalWorkCount: Int { items.count - skippedVideoCount }

    var finishedCount: Int {
        items.filter { $0.status.isFinished && $0.status != .skippedVideo }.count
    }

    var succeededCount: Int {
        items.filter { if case .succeeded = $0.status { return true }; return false }.count
    }

    var failedCount: Int {
        items.filter { if case .failed = $0.status { return true }; return false }.count
    }

    var skippedVideoCount: Int {
        items.filter { $0.status == .skippedVideo }.count
    }

    var notDoneCount: Int {
        items.filter {
            switch $0.status {
            case .notDone, .waiting: return true
            default: return false
            }
        }.count
    }

    var progressFraction: Double {
        guard totalWorkCount > 0 else { return 0 }
        return Double(finishedCount) / Double(totalWorkCount)
    }

    var canStart: Bool {
        phase == .configuring
            && !loadingCatalog
            && catalogError == nil
            && connection.isConnected
            && options.outputDirectory != nil
            && plannedExportPhotoCount > 0
    }

    var hasSucceededOutputs: Bool { succeededCount > 0 }

    func isTrackingTarget(_ targetID: String) -> Bool {
        guard let target, target.id == targetID else { return false }
        return phase.isPausedOrActive
    }

    func sidebarProgressText(for targetID: String) -> String? {
        guard isTrackingTarget(targetID), !items.isEmpty else { return nil }
        return "\(finishedCount)/\(totalWorkCount)"
    }

    // MARK: - 入口与面板控制

    /// 打开导出面板；若已有其他相册或老照片重修正在运行中，不覆盖而是弹出提示。
    func open(for newTarget: PinejayAlbumExportTarget) {
        if let conflictTitle = conflictingTaskTitleProvider() {
            busyAlertIsExternalTask = true
            busyAlertMessage = L10n.format("正在进行“%@”，请等它完成或停止后再导出相册。", conflictTitle)
            return
        }
        if let current = target, phase.isPausedOrActive {
            if current.id == newTarget.id {
                isSheetPresented = true
                return
            }
            busyAlertIsExternalTask = false
            busyAlertMessage = L10n.format("正在导出“%@”，请等它完成或停止后再导出其他相册。", current.title)
            return
        }
        beginConfiguring(target: newTarget)
        isSheetPresented = true
    }

    /// 点侧栏进度回到当前导出面板。
    func reopenSheet() {
        guard target != nil else { return }
        busyAlertMessage = nil
        isSheetPresented = true
    }

    /// 关掉面板不停止后台任务。
    func dismissSheet() {
        isSheetPresented = false
    }

    func chooseOutputDirectory() {
        guard !isRunning else { return }
        let panel = NSOpenPanel()
        panel.title = L10n.text("选择输出文件夹")
        panel.canChooseFiles = false
        panel.canChooseDirectories = true
        panel.canCreateDirectories = true
        panel.directoryURL = options.outputDirectory
        if panel.runModal() == .OK, let url = panel.url {
            options.outputDirectory = url
        }
    }

    func revealOutputDirectory() {
        let firstOutput = items.compactMap { item -> URL? in
            if case .succeeded(let url, _) = item.status { return url }
            return nil
        }.first
        if let firstOutput {
            NSWorkspace.shared.activateFileViewerSelecting([firstOutput])
        } else if let dir = options.outputDirectory {
            NSWorkspace.shared.open(dir)
        }
    }

    func revealOutputFile(_ url: URL) {
        NSWorkspace.shared.activateFileViewerSelecting([url])
    }

    func reloadCatalog() {
        guard let target, phase == .configuring else { return }
        beginConfiguring(target: target)
    }

    private func beginConfiguring(target newTarget: PinejayAlbumExportTarget) {
        catalogTask?.cancel()
        target = newTarget
        jobLibraryID = connection.libraryID
        runner.setPhase(.configuring)
        phase = .configuring
        catalogItems = []
        items = []
        catalogError = nil
        runner.detailCache.removeAll()
        reservedOutputs.removeAll()
        loadingCatalog = true

        guard connection.isConnected, !jobLibraryID.isEmpty else {
            loadingCatalog = false
            catalogError = PinejayAPIError.unauthorized.localizedDescription
            return
        }
        let expectedLib = jobLibraryID
        catalogTask = Task { @MainActor [weak self] in
            guard let self else { return }
            await self.loadAllPages(for: newTarget, expectedLibraryID: expectedLib)
        }
    }

    func loadAllPages(for target: PinejayAlbumExportTarget, expectedLibraryID: String) async {
        var collected: [PinejayAlbumExportItem] = []
        var seenIDs = Set<Int>()
        var cursor: String? = nil

        do {
            while true {
                try Task.checkCancellation()
                guard connection.isConnected, connection.libraryID == expectedLibraryID else {
                    throw PinejayAPIError.libraryChanged
                }
                let page = try await client.fetchPhotos(queryItems: target.queryItems, cursor: cursor, limit: pageSize)
                for photo in page.photos {
                    guard seenIDs.insert(photo.id).inserted else { continue }
                    let edited = syncStore.effectiveEditedState(
                        libraryID: expectedLibraryID,
                        photoID: photo.id,
                        serverItemEdited: photo.edited
                    )
                    collected.append(PinejayAlbumExportItem(
                        id: photo.id,
                        photo: photo,
                        fileName: "",
                        isVideo: photo.isVideo,
                        isEdited: edited,
                        status: photo.isVideo ? .skippedVideo : .waiting
                    ))
                }
                if let next = page.nextCursor, !next.isEmpty {
                    cursor = next
                } else {
                    break
                }
            }
            guard !Task.isCancelled else { return }
            catalogItems = collected
            loadingCatalog = false
        } catch is CancellationError {
            loadingCatalog = false
        } catch {
            guard !Task.isCancelled else { return }
            loadingCatalog = false
            catalogError = PinejayAlbumExportError.humanReadableReason(for: error)
        }
    }

    func previewItemsForCurrentOptions() -> [PinejayAlbumExportItem] {
        catalogItems.filter { item in
            if item.isVideo { return true }
            return !options.editedOnly || item.isEdited
        }
    }

    // MARK: - 启动、停止、只重试失败、重登继续与让路

    /// 用户拖滑块或前台执行操作时调用：让正在渲染的这一张让路，等停手后自动重做。
    func yieldToForeground() {
        runner.yieldToForeground()
    }

    /// 重新连接松鸦后通知：若之前因过期或换库暂停，回到原图库后允许继续做剩下的。
    func handleReconnected(libraryID: String) {
        runner.handleReconnected(
            libraryID: libraryID,
            expectedLibraryID: jobLibraryID,
            resumeMessage: L10n.text("已重新连接松鸦，点“继续导出”接着完成剩下的照片。")
        )
    }

    /// 断开连接或令牌失效时通知：停止预取并标记待暂停，不打断已完成下载正在本地落盘的那一张。
    func handleSessionLost() {
        runner.handleSessionLost()
    }

    @discardableResult
    func startExport() -> Bool {
        if let conflictTitle = conflictingTaskTitleProvider() {
            busyAlertIsExternalTask = true
            busyAlertMessage = L10n.format("正在进行“%@”，请等它完成或停止后再导出相册。", conflictTitle)
            return false
        }
        guard canStart, let outputDir = options.outputDirectory else { return false }
        refreshCatalogEditedFlags()
        let selected = previewItemsForCurrentOptions().map { item -> PinejayAlbumExportItem in
            var copy = item
            copy.status = item.isVideo ? .skippedVideo : .waiting
            return copy
        }
        items = selected
        reservedOutputs.removeAll()
        return launchWorker(outputDirectory: outputDir, indicesToRun: items.indices.filter { !items[$0].isVideo })
    }

    private func refreshCatalogEditedFlags() {
        guard !jobLibraryID.isEmpty else { return }
        for idx in catalogItems.indices where !catalogItems[idx].isVideo {
            catalogItems[idx].isEdited = syncStore.effectiveEditedState(
                libraryID: jobLibraryID,
                photoID: catalogItems[idx].id,
                serverItemEdited: catalogItems[idx].photo.edited
            )
        }
    }

    @discardableResult
    func retryFailed() -> Bool {
        if let conflictTitle = conflictingTaskTitleProvider() {
            busyAlertIsExternalTask = true
            busyAlertMessage = L10n.format("正在进行“%@”，请等它完成或停止后再导出相册。", conflictTitle)
            return false
        }
        guard !isRunning, let outputDir = options.outputDirectory else { return false }
        let failedIndices = items.indices.filter {
            if case .failed = items[$0].status { return true }
            return false
        }
        guard !failedIndices.isEmpty else { return false }
        for idx in failedIndices {
            items[idx].status = .waiting
        }
        return launchWorker(outputDirectory: outputDir, indicesToRun: failedIndices)
    }

    @discardableResult
    func resumeRemaining() -> Bool {
        if let conflictTitle = conflictingTaskTitleProvider() {
            busyAlertIsExternalTask = true
            busyAlertMessage = L10n.format("正在进行“%@”，请等它完成或停止后再导出相册。", conflictTitle)
            return false
        }
        guard !isRunning, let outputDir = options.outputDirectory else { return false }
        guard connection.isConnected, connection.libraryID == jobLibraryID else {
            runner.setPhase(.pausedAuthRequired(
                reason: L10n.text("请先重新登录原来的松鸦图库后再继续。"),
                canResume: false
            ))
            return false
        }
        let remaining = items.indices.filter { idx in
            switch items[idx].status {
            case .waiting, .notDone: return !items[idx].isVideo
            default: return false
            }
        }
        guard !remaining.isEmpty else {
            runner.setPhase(.completed)
            return false
        }
        for idx in remaining {
            items[idx].status = .waiting
        }
        return launchWorker(outputDirectory: outputDir, indicesToRun: remaining)
    }

    func stopExport() {
        runner.stop()
    }

    /// 供测试等待导出结束。
    func waitForCompletion() async {
        await runner.waitForCompletion()
    }

    /// 供测试等待分页清点结束。
    func waitForCatalogLoad() async {
        await catalogTask?.value
    }

    /// 供离线 UI 截图直接注入展示态（不触发网络与磁盘写入）。
    func seedPreviewState(
        target: PinejayAlbumExportTarget,
        phase: PinejayAlbumExportPhase,
        catalogItems: [PinejayAlbumExportItem],
        items: [PinejayAlbumExportItem],
        options: PinejayAlbumExportOptions? = nil
    ) {
        catalogTask?.cancel()
        runner.cancelAllTasksForReset()
        self.target = target
        runner.setPhase(phase)
        self.phase = phase
        self.loadingCatalog = false
        self.catalogError = nil
        self.catalogItems = catalogItems
        self.items = items
        if let options { self.options = options }
    }
}
