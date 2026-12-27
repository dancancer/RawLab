import AppKit
import CoreGraphics
import Foundation
import Observation
import RawLabKit

/// 老照片 AI 降噪批量重修控制器（@MainActor @Observable）：
/// - 复用 `PinejayBatchJobRunner` 与按相册导出共用逐张下载/保护/预取/让路/停止/断网重试/会话暂停/磁盘检查逻辑；
/// - 第一步按条件分页筛选松鸦高 ISO 老 RAW，支持单独排除；
/// - 第二步默认选最高 ISO 试修一张，展示整张小图 + 可拖动 100% 局部卷帘对比，改强度/拖位置不重算 AI，绝不写编辑；
/// - 第三步先渲染成片、成功后再带版本号写编辑并传成片，支持本机跨重启整批撤销与当前打开照片延后且防覆盖。
@MainActor
@Observable
final class PinejayRedoOldController {
    struct TrialRenderOutput: Sendable {
        let overviewImage: CGImage?
        let beforeCrop: CGImage?
        let afterCrop: CGImage?
        let nativeSize: CGSize
        let actualNormalizedRect: CGRect
    }

    enum TrialRenderKind: Sendable {
        case fullPrepare
        case strengthOnly
        case cropMoveOnly
    }

    struct TrialRenderInput: @unchecked Sendable {
        let kind: TrialRenderKind
        let photoID: Int
        let fingerprint: String
        let originalURL: URL
        let beforeState: PhotoEditState
        let afterState: PhotoEditState
        let usesDefaultBefore: Bool
        let cropCenter: CGPoint
        let cropPixelSize: CGSize
        let knownNativeSize: CGSize
        let previousNormalizedRect: CGRect?
    }

    typealias TrialOperation = @Sendable (TrialRenderInput, AIPreparation) throws -> TrialRenderOutput
    typealias BatchRenderOperation = @Sendable (PinejayRenderRequest, AIPreparation) throws -> PinejayRenderOutcome

    let client: PinejayClient
    let connection: PinejayConnectionStore
    let syncStore: PinejaySyncStore
    let syncCoordinator: PinejaySyncCoordinator
    let originalCache: PinejayOriginalCache
    let batchStore: PinejayRedoOldBatchStore
    let defaults: UserDefaults
    let runner: PinejayBatchJobRunner
    let temporaryDirectory: URL

    weak var model: EditorModel? {
        didSet { runner.model = model }
    }
    @ObservationIgnored var onActivityChanged: (Bool) -> Void = { _ in } {
        didSet { runner.onActivityChanged = onActivityChanged }
    }
    @ObservationIgnored var onRequestLogin: () -> Void = {}
    @ObservationIgnored var onPhotoUpdated: (_ photoID: Int, _ fingerprint: String, _ record: PinejayRemoteEditRecord) -> Void = { _, _, _ in }
    @ObservationIgnored var conflictingTaskTitleProvider: () -> String? = { nil }
    @ObservationIgnored var onOpenConflictingTask: () -> Void = {}
    @ObservationIgnored var pathRegistry: PinejayLibraryController.RemotePathRegistry?

    /// 可注入的渲染实现（默认走真 `RenderEngine` 与 `PinejayRenderJob`；测试中可替换以验证流程/次数）。
    @ObservationIgnored var trialOperation: TrialOperation?
    @ObservationIgnored var batchRenderOperation: BatchRenderOperation = { try PinejayRenderJob.renderDetailed($0, cancellation: $1) }
    /// 自定义 AI 模型/硬件就绪校验；为 `nil` 时走默认 `EditorModel.hasAIModel` + `RenderEngine.aiAvailable/aiHardwareAvailable`。
    @ObservationIgnored var customAIReadinessBlocker: (() -> String?)? = nil
    /// 在构建编辑时可选覆盖 AI 支持性校验（默认使用 `PinejayRedoOldEditBuilder.validateAISupport`）。
    @ObservationIgnored var customAISupportValidator: ((URL, Adjustments) throws -> Void)? = nil

    var diskSpaceProvider: PinejayBatchJobRunner.DiskSpaceProvider {
        get { runner.diskSpaceProvider }
        set { runner.diskSpaceProvider = newValue }
    }
    var minimumFreeDiskBytes: Int64 {
        get { runner.minimumFreeDiskBytes }
        set { runner.minimumFreeDiskBytes = newValue }
    }
    var networkRetryDelayNanoseconds: UInt64 {
        get { runner.networkRetryDelayNanoseconds }
        set { runner.networkRetryDelayNanoseconds = newValue }
    }
    var foregroundQuietDelay: TimeInterval {
        get { runner.foregroundQuietDelay }
        set { runner.foregroundQuietDelay = newValue }
    }
    @ObservationIgnored var pageSize: Int = 500

    // MARK: - 界面绑定状态

    var isSheetPresented: Bool = false
    var busyAlertMessage: String?
    var busyAlertIsExternalTask: Bool = false

    var step: PinejayRedoOldStep = .pick
    var phase: PinejayBatchJobPhase = .configuring
    var jobLibraryID: String = ""

    var filter: PinejayRedoOldFilter
    var strength: Double = 100.0

    var loadingCatalog: Bool = false
    var catalogError: String?
    var catalogItems: [PinejayRedoOldItem] = []
    var excludedPhotoIDs: Set<Int> = []

    // 试一张 UI 状态
    var selectingDefaultTrialPhoto: Bool = false
    var trialPhotoID: Int?
    var trialFileName: String = ""
    var trialISO: Int?
    var trialCameraName: String?
    var trialState: PinejayRedoOldTrialState = .idle
    var trialOverviewImage: CGImage?
    var trialBeforeCrop: CGImage?
    var trialAfterCrop: CGImage?
    var trialNativeSize: CGSize = .zero
    var trialActualNormalizedRect: CGRect = CGRect(x: 0.35, y: 0.35, width: 0.3, height: 0.3)
    var trialCropCenter: CGPoint = CGPoint(x: 0.5, y: 0.5)
    var trialWipeSplit: CGFloat = 0.5
    var trialCropPixelSize: CGSize = CGSize(width: 440, height: 300)

    // 整批重修与撤销 UI 状态
    var items: [PinejayRedoOldItem] = []
    var lastBatchRecord: PinejayRedoOldBatchRecord?
    var undoRunning: Bool = false
    var undoCompletedCount: Int = 0
    var undoTotalCount: Int = 0
    var undoOutcome: PinejayRedoOldUndoOutcome?

    // MARK: - 内部运行句柄

    @ObservationIgnored var catalogTask: Task<Void, Never>?
    @ObservationIgnored var defaultPickTask: Task<Void, Never>?
    @ObservationIgnored var trialTask: Task<Void, Never>?
    @ObservationIgnored var trialToken: AIPreparation?
    @ObservationIgnored var trialGeneration = UUID()
    @ObservationIgnored var trialPreparedContext: TrialPreparedContext?
    @ObservationIgnored var trialProtectedFingerprint: (libraryID: String, fingerprint: String)?
    @ObservationIgnored var undoTask: Task<Void, Never>?
    @ObservationIgnored let trialEngineBox = TrialEngineHolder()

    struct TrialPreparedContext {
        let libraryID: String
        let photoID: Int
        let fingerprint: String
        let originalURL: URL
        let beforeState: PhotoEditState
        let usesDefaultBefore: Bool
        let aiPrepared: Bool
        var nativeSize: CGSize
        var lastNormalizedRect: CGRect
        /// 眼前这张对比图是按什么强度、位置和取景大小算的。
        var rendered: TrialViewRequest
    }

    struct TrialViewRequest: Equatable {
        let strength: Double
        let cropCenter: CGPoint
        let cropPixels: CGSize
    }

    init(
        client: PinejayClient,
        connection: PinejayConnectionStore,
        syncStore: PinejaySyncStore,
        syncCoordinator: PinejaySyncCoordinator,
        originalCache: PinejayOriginalCache,
        batchStore: PinejayRedoOldBatchStore,
        temporaryDirectory: URL,
        defaults: UserDefaults = .standard,
        now: Date = Date()
    ) {
        self.client = client
        self.connection = connection
        self.syncStore = syncStore
        self.syncCoordinator = syncCoordinator
        self.originalCache = originalCache
        self.batchStore = batchStore
        self.temporaryDirectory = temporaryDirectory
        self.defaults = defaults
        self.filter = PinejayRedoOldFilter(maxYear: PinejayRedoOldFilter.defaultMaxYear(now: now))
        self.runner = PinejayBatchJobRunner(
            client: client,
            connection: connection,
            syncStore: syncStore,
            originalCache: originalCache,
            queueLabel: "rawlab.pinejay.redoOld"
        )
        self.runner.onPhaseChanged = { [weak self] next in
            self?.phase = next
        }
        reloadLastBatchRecord()
    }

    // MARK: - 计算统计属性

    var isRunning: Bool { phase.isActiveWork || undoRunning }
    var isBlockingRenderUploader: Bool { phase.isActiveWork || undoRunning }

    var selectedCatalogItems: [PinejayRedoOldItem] {
        catalogItems.filter { !excludedPhotoIDs.contains($0.id) }
    }

    var selectedPhotoCount: Int { selectedCatalogItems.count }
    var excludedPhotoCount: Int { catalogItems.filter { excludedPhotoIDs.contains($0.id) }.count }

    var totalWorkCount: Int { items.count }

    var finishedCount: Int {
        items.filter { $0.status.isFinished }.count
    }

    var succeededCount: Int {
        items.filter { if case .succeeded = $0.status { return true }; return false }.count
    }

    var failedCount: Int {
        items.filter { if case .failed = $0.status { return true }; return false }.count
    }

    var notDoneCount: Int {
        items.filter {
            switch $0.status {
            case .waiting, .notDone: return true
            default: return false
            }
        }.count
    }

    var progressFraction: Double {
        guard totalWorkCount > 0 else { return 0 }
        return Double(finishedCount) / Double(totalWorkCount)
    }

    var hasSidebarProgress: Bool {
        phase.isPausedOrActive && !items.isEmpty
    }

    var sidebarProgressText: String? {
        guard hasSidebarProgress else { return nil }
        return "\(finishedCount)/\(totalWorkCount)"
    }

    var aiReadinessBlocker: String? {
        if let custom = customAIReadinessBlocker {
            return custom()
        }
        guard let model else { return L10n.text("编辑环境尚未就绪。") }
        if !RenderEngine.aiAvailable {
            return L10n.text("当前版本未启用 AI 降噪。")
        }
        if !RenderEngine.aiHardwareAvailable {
            return L10n.text("AI 降噪需要 Apple Silicon GPU 和 macOS 14.4 或更新版本。")
        }
        if !model.hasAIModel {
            return L10n.text("尚未下载 AI 降噪模型。")
        }
        return nil
    }

    var needsAIModelDownload: Bool {
        guard customAIReadinessBlocker == nil, let model else { return false }
        return RenderEngine.aiAvailable && RenderEngine.aiHardwareAvailable && !model.hasAIModel && model.aiModelDownloadVisible
    }

    var canAdvanceToTrial: Bool {
        connection.isConnected && !loadingCatalog && catalogError == nil && selectedPhotoCount > 0
    }

    var canStartBatch: Bool {
        phase == .configuring
            && !undoRunning
            && connection.isConnected
            && !loadingCatalog
            && catalogError == nil
            && selectedPhotoCount > 0
            && aiReadinessBlocker == nil
    }

    var canUndoLastBatch: Bool {
        guard !isRunning, connection.isConnected, let record = lastBatchRecord else { return false }
        return record.libraryID == connection.libraryID && record.hasUndoableEntries
    }

    // MARK: - 面板开关与筛选条件管理

    func open() {
        guard connection.isConnected else { return }
        if let conflictTitle = conflictingTaskTitleProvider() {
            busyAlertIsExternalTask = true
            busyAlertMessage = L10n.format("正在导出“%@”，请等它完成或停止后再使用老照片重修。", conflictTitle)
            return
        }
        if phase.isPausedOrActive {
            step = .batch
            isSheetPresented = true
            return
        }
        reloadLastBatchRecord()
        undoOutcome = nil
        if jobLibraryID != connection.libraryID || catalogItems.isEmpty || phase != .configuring {
            resetForNewSession()
            reloadCatalog()
        }
        isSheetPresented = true
    }

    func reopenSheet() {
        busyAlertMessage = nil
        if phase.isPausedOrActive {
            step = .batch
        }
        isSheetPresented = true
    }

    func dismissSheet() {
        isSheetPresented = false
        if !phase.isActiveWork && !undoRunning {
            clearTrialState()
            if phase == .configuring {
                step = .pick
            }
        } else {
            trialEngineBox.reset()
            releaseTrialProtection()
        }
    }

    func reloadLastBatchRecord() {
        let lib = connection.libraryID
        guard !lib.isEmpty else {
            lastBatchRecord = nil
            return
        }
        let loaded = batchStore.load(libraryID: lib)
        lastBatchRecord = (loaded?.hasUndoableEntries == true) ? loaded : nil
    }

    func updateFilter(_ mutate: (inout PinejayRedoOldFilter) -> Void) {
        guard phase == .configuring else { return }
        var next = filter
        mutate(&next)
        guard next != filter else { return }
        filter = next
        excludedPhotoIDs.removeAll()
        clearTrialState()
        reloadCatalog()
    }

    func excludePhoto(_ photoID: Int) {
        guard phase == .configuring else { return }
        excludedPhotoIDs.insert(photoID)
        if trialPhotoID == photoID {
            clearTrialState()
        }
    }

    func restorePhoto(_ photoID: Int) {
        guard phase == .configuring else { return }
        excludedPhotoIDs.remove(photoID)
    }

    func restoreAllExcluded() {
        guard phase == .configuring else { return }
        excludedPhotoIDs.removeAll()
    }

    func goToStep(_ next: PinejayRedoOldStep) {
        guard phase == .configuring else { return }
        if next == .pick {
            cancelTrial()
            step = .pick
        } else if next == .trial {
            guard canAdvanceToTrial else { return }
            step = .trial
            prepareDefaultTrialSelectionIfNeeded()
        } else if next == .batch {
            guard selectedPhotoCount > 0 else { return }
            cancelTrial()
            step = .batch
        }
    }

    func resetForNewSession() {
        catalogTask?.cancel()
        defaultPickTask?.cancel()
        cancelTrial()
        releaseTrialProtection()
        runner.cancelAllTasksForReset()
        runner.setPhase(.configuring)
        phase = .configuring
        step = .pick
        jobLibraryID = connection.libraryID
        catalogItems = []
        excludedPhotoIDs.removeAll()
        items = []
        catalogError = nil
        undoOutcome = nil
        reloadLastBatchRecord()
    }

    func reloadCatalog() {
        catalogTask?.cancel()
        defaultPickTask?.cancel()
        jobLibraryID = connection.libraryID
        catalogItems = []
        catalogError = nil
        loadingCatalog = true

        guard connection.isConnected, !jobLibraryID.isEmpty else {
            loadingCatalog = false
            catalogError = PinejayAPIError.unauthorized.localizedDescription
            return
        }
        let expectedLib = jobLibraryID
        let currentFilter = filter
        catalogTask = Task { @MainActor [weak self] in
            guard let self else { return }
            await self.loadAllMatchingPages(filter: currentFilter, expectedLibraryID: expectedLib)
        }
    }

    func loadAllMatchingPages(filter: PinejayRedoOldFilter, expectedLibraryID: String) async {
        var collected: [PinejayRedoOldItem] = []
        var seen = Set<Int>()
        var cursor: String? = nil
        let query = filter.queryItems()

        do {
            while true {
                try Task.checkCancellation()
                guard connection.isConnected, connection.libraryID == expectedLibraryID else {
                    throw PinejayAPIError.libraryChanged
                }
                let page = try await client.fetchPhotos(queryItems: query, cursor: cursor, limit: pageSize)
                for photo in page.photos {
                    guard seen.insert(photo.id).inserted else { continue }
                    guard !photo.isVideo, photo.hasRaw else { continue }
                    collected.append(PinejayRedoOldItem(
                        id: photo.id,
                        photo: photo,
                        fileName: "",
                        iso: nil,
                        cameraName: nil,
                        status: .waiting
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
            catalogError = PinejayBatchJobError.humanReadableReason(for: error)
        }
    }

    // MARK: - 生命周期与测试同步点

    func yieldToForeground() {
        runner.yieldToForeground()
    }

    func handleSessionLost() {
        cancelTrial()
        runner.handleSessionLost()
    }

    func handleReconnected(libraryID: String) {
        // 做到一半暂停的，内存里就是这一批的记录；这时重读会把上一批捡回来
        if phase == .configuring { reloadLastBatchRecord() }
        runner.handleReconnected(
            libraryID: libraryID,
            expectedLibraryID: jobLibraryID,
            resumeMessage: L10n.text("已重新连接松鸦，点“继续重修”接着完成剩下的照片。")
        )
    }

    func waitForCatalogLoad() async {
        await catalogTask?.value
    }

    func waitForDefaultTrialSelection() async {
        await defaultPickTask?.value
    }

    func waitForTrialCompletion() async {
        await trialTask?.value
    }

    func waitForBatchCompletion() async {
        await runner.waitForCompletion()
    }

    func waitForUndoCompletion() async {
        await undoTask?.value
    }

    /// 供离线 UI 截图直接注入展示态（不触发网络与磁盘写入）。
    func seedPreviewState(
        step: PinejayRedoOldStep,
        phase: PinejayBatchJobPhase,
        catalogItems: [PinejayRedoOldItem],
        excludedPhotoIDs: Set<Int> = [],
        items: [PinejayRedoOldItem] = [],
        trialPhotoID: Int? = nil,
        trialFileName: String = "",
        trialISO: Int? = nil,
        trialCameraName: String? = nil,
        trialState: PinejayRedoOldTrialState = .idle,
        trialOverviewImage: CGImage? = nil,
        trialBeforeCrop: CGImage? = nil,
        trialAfterCrop: CGImage? = nil,
        trialWipeSplit: CGFloat = 0.5,
        strength: Double = 85,
        lastBatchRecord: PinejayRedoOldBatchRecord? = nil,
        undoOutcome: PinejayRedoOldUndoOutcome? = nil
    ) {
        catalogTask?.cancel()
        defaultPickTask?.cancel()
        trialTask?.cancel()
        runner.cancelAllTasksForReset()
        self.step = step
        runner.setPhase(phase)
        self.phase = phase
        self.loadingCatalog = false
        self.catalogError = nil
        self.catalogItems = catalogItems
        self.excludedPhotoIDs = excludedPhotoIDs
        self.items = items
        self.trialPhotoID = trialPhotoID
        self.trialFileName = trialFileName
        self.trialISO = trialISO
        self.trialCameraName = trialCameraName
        self.trialState = trialState
        self.trialOverviewImage = trialOverviewImage
        self.trialBeforeCrop = trialBeforeCrop
        self.trialAfterCrop = trialAfterCrop
        self.trialWipeSplit = trialWipeSplit
        self.strength = strength
        self.lastBatchRecord = lastBatchRecord
        self.undoOutcome = undoOutcome
    }
}

/// 在试修渲染后台队列上持有可复用的 `RenderEngine` 实例（避免改降噪强度或拖 100% 局部时重算 AI）。
final class TrialEngineHolder: @unchecked Sendable {
    private let lock = NSLock()
    private var engine: RenderEngine?
    private var preparedFingerprint: String?
    private var preparedMode: AIDenoiseMode?
    private var preparedURL: URL?

    func render(
        input: PinejayRedoOldController.TrialRenderInput,
        store: MacEditPersistence,
        films: [Film],
        gpuMode: sony2fuji_gpu_mode,
        token: AIPreparation
    ) throws -> PinejayRedoOldController.TrialRenderOutput {
        let beforeSnap = try resolveSnapshot(
            original: input.originalURL,
            state: input.usesDefaultBefore ? nil : input.beforeState,
            store: store,
            films: films
        )
        let afterSnap = try resolveSnapshot(
            original: input.originalURL,
            state: input.afterState,
            store: store,
            films: films
        )
        let beforeLook = beforeSnap.look
        let afterLook = afterSnap.look
        let beforeSettings = beforeSnap.settings
        let afterSettings = afterSnap.settings

        let eng: RenderEngine = try lock.withLock {
            if let existing = engine { return existing }
            let forcedHDR = afterSettings.isHDREditing && gpuMode == SONY2FUJI_GPU_FORCE
            let created = try RenderEngine(gpuMode: forcedHDR ? SONY2FUJI_GPU_AUTO : gpuMode)
            created.hdrSources = HDRSourceCache()
            engine = created
            return created
        }

        let needsAI: Bool = lock.withLock {
            if input.kind != .fullPrepare,
               preparedFingerprint == input.fingerprint,
               preparedURL == input.originalURL,
               preparedMode == afterSettings.aiDenoiseMode {
                return false
            }
            return true
        }

        if needsAI {
            if token.isCancelled { throw RenderError.aiCancelled }
            try eng.prepareAI(input.originalURL, settings: afterSettings, progress: token)
            if token.isCancelled { throw RenderError.aiCancelled }
            lock.withLock {
                preparedFingerprint = input.fingerprint
                preparedURL = input.originalURL
                preparedMode = afterSettings.aiDenoiseMode
            }
        }

        var overview: CGImage? = nil
        var nativeSize = input.knownNativeSize
        if input.kind == .fullPrepare {
            let rendered = try eng.render(
                input.originalURL,
                settings: beforeSettings,
                lut: beforeLook,
                edge: 640,
                output: nil,
                includeStatistics: false,
                includeClipping: false,
                shouldCancel: { token.isCancelled }
            )
            overview = rendered?.image
            if let nw = rendered?.nativeWidth, let nh = rendered?.nativeHeight, nw > 0, nh > 0 {
                nativeSize = CGSize(width: nw, height: nh)
            } else if let overview {
                nativeSize = CGSize(width: overview.width, height: overview.height)
            }
        }

        let normRect = Self.resolveCropRect(
            kind: input.kind,
            cropCenter: input.cropCenter,
            cropPixels: input.cropPixelSize,
            nativeSize: nativeSize,
            previousNormalizedRect: input.previousNormalizedRect
        )
        let maxEdge = max(64, Int(max(input.cropPixelSize.width, input.cropPixelSize.height).rounded(.up)))

        var beforeCrop: CGImage? = nil
        var actualRect = normRect
        var fullNative = nativeSize

        if input.kind != .strengthOnly {
            if token.isCancelled { throw RenderError.cancelled }
            let beforeTile = try eng.renderViewportTile(
                input.originalURL,
                settings: beforeSettings,
                lut: beforeLook,
                normalizedRect: Self.insideWholePixels(normRect, nativeSize: nativeSize),
                maxOutputLongEdge: maxEdge
            )
            beforeCrop = beforeTile.image
            actualRect = beforeTile.normalizedRect
            fullNative = beforeTile.fullNativeSize
        }

        if token.isCancelled { throw RenderError.cancelled }
        let afterTile = try eng.renderViewportTile(
            input.originalURL,
            settings: afterSettings,
            lut: afterLook,
            normalizedRect: Self.insideWholePixels(actualRect, nativeSize: fullNative),
            maxOutputLongEdge: maxEdge
        )
        actualRect = afterTile.normalizedRect
        if afterTile.fullNativeSize.width > 0, afterTile.fullNativeSize.height > 0 {
            fullNative = afterTile.fullNativeSize
        }

        return PinejayRedoOldController.TrialRenderOutput(
            overviewImage: overview,
            beforeCrop: beforeCrop,
            afterCrop: afterTile.image,
            nativeSize: fullNative,
            actualNormalizedRect: actualRect
        )
    }

    func reset() {
        lock.withLock {
            engine = nil
            preparedFingerprint = nil
            preparedMode = nil
            preparedURL = nil
        }
    }

    /// 计算试一张 100% 局部的归一化取景范围：
    /// - 仅改降噪强度时严格沿用上一次实际范围，保证前后两张完全对齐、同一块像素；
    /// - 拖动局部或首次试修时按已知原图原生尺寸与舞台像素尺寸算出精确 1:1 比例。
    static func resolveCropRect(
        kind: PinejayRedoOldController.TrialRenderKind,
        cropCenter: CGPoint,
        cropPixels: CGSize,
        nativeSize: CGSize,
        previousNormalizedRect: CGRect?
    ) -> CGRect {
        if kind == .strengthOnly, let prev = previousNormalizedRect, prev.width > 0, prev.height > 0 {
            return prev
        }
        return normalizedCropRect(center: cropCenter, cropPixels: cropPixels, nativeSize: nativeSize)
    }

    static func normalizedCropRect(center: CGPoint, cropPixels: CGSize, nativeSize: CGSize) -> CGRect {
        guard nativeSize.width > 0, nativeSize.height > 0 else {
            let side: CGFloat = 0.28
            let cx = min(1.0 - side / 2, max(side / 2, center.x))
            let cy = min(1.0 - side / 2, max(side / 2, center.y))
            return CGRect(x: cx - side / 2, y: cy - side / 2, width: side, height: side)
        }
        // 边界落在整像素上：差半个像素，引擎就会多取一列再缩回来，噪点会被抹平一层
        let w = min(nativeSize.width, max(1, cropPixels.width.rounded()))
        let h = min(nativeSize.height, max(1, cropPixels.height.rounded()))
        let x = min(nativeSize.width - w, max(0, (center.x * nativeSize.width - w / 2).rounded()))
        let y = min(nativeSize.height - h, max(0, (center.y * nativeSize.height - h / 2).rounded()))
        return CGRect(x: x / nativeSize.width, y: y / nativeSize.height,
                      width: w / nativeSize.width, height: h / nativeSize.height)
    }

    /// 引擎对左上取下整、右下取上整。往里收四分之一像素，浮点误差就不会让它多取一列。
    static func insideWholePixels(_ rect: CGRect, nativeSize: CGSize) -> CGRect {
        guard nativeSize.width > 0, nativeSize.height > 0,
              rect.width * nativeSize.width >= 1, rect.height * nativeSize.height >= 1 else { return rect }
        return rect.insetBy(dx: 0.25 / nativeSize.width, dy: 0.25 / nativeSize.height)
    }

    private func resolveSnapshot(
        original: URL,
        state: PhotoEditState?,
        store: MacEditPersistence,
        films: [Film]
    ) throws -> MacCollectionExportReview.Snapshot {
        let photo = try MacCollectionPhoto(original)
        do {
            return try MacCollectionExportPreparation(
                selection: [photo.id], photos: [photo.id: photo], drafts: [],
                activeFile: photo.url, activeRecord: MacPhotoEditRecord(identity: photo.original, state: state),
                activeRevision: UUID(), activeAIBusy: false, store: store, films: films,
                skipped: [], format: .jpeg, longEdge: nil,
                outputSharpening: .off,
                tiffCompression: .deflate,
                exportColorSpace: .sRGB,
                jpegQuality: PinejayRenderJob.jpegQuality,
                includeLocation: false,
                includeSerialNumbers: false,
                directory: original.deletingLastPathComponent(),
                adaptiveJPEG: false
            ).snapshot(photo)
        } catch BatchExportFailure.missingLook {
            throw PinejayRenderJobError.missingLook(name: PinejayRenderJob.missingLookDisplayName(from: state))
        } catch AdjustmentTransferError.missingLook(let name) {
            throw PinejayRenderJobError.missingLook(name: name)
        }
    }
}
