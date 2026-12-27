import AppKit
import Combine
import Foundation
import Observation
import RawLabKit

/// 松鸦图库主状态控制器（@MainActor @Observable）：
/// - 管理连接、凭据、设置项与缓存容量；
/// - 管理文件夹（逐层按需加载）、相册、旅行、星标导航与照片按需分页；
/// - 管理原图下载进度、取消、连点去重、预下载无缝接力、前后预取与左右翻页；
/// - 统一订阅 `MacEditPersistence.didChangeRecordsNotification`，驱动 `PinejaySyncCoordinator` 双向写回与冲突处理。
@MainActor
@Observable
final class PinejayLibraryController {
    let connection: PinejayConnectionStore
    let syncStore: PinejaySyncStore
    let originalCache: PinejayOriginalCache
    let thumbnailCache: PinejayThumbnailCache
    let client: PinejayClient
    let syncCoordinator: PinejaySyncCoordinator
    let renderUploader: PinejayRenderUploader
    let albumExport: PinejayAlbumExportController
    let redoOld: PinejayRedoOldController

    /// 侧栏顶部切换：本地文件 | 松鸦图库（默认本地文件，不改变既有体验）。
    var source: WorkspaceSource = .local

    // 连接 UI 状态
    var connecting = false
    var connectionError: String?

    // 浏览分类与导航状态
    var category: PinejayBrowseCategory = .folders
    var folders: [PinejayFolder] = []
    var activeFolder: PinejayFolder?
    var activeDir: String = ""
    var folderChildren: [PinejayFolderChild] = []
    var folderStatusOffline = false

    var albums: [PinejayAlbum] = []
    var activeAlbum: PinejayAlbum?

    var trips: [PinejayTrip] = []
    var activeTrip: PinejayTrip?

    var loadingNav = false
    var navError: String?

    // 照片列表与分页状态
    var photos: [PinejayPhotoItem] = []
    var totalPhotos: Int?
    var nextCursor: String?
    var loadingPhotos = false
    var loadingMorePhotos = false
    var photosError: String?

    // 点开原图下载状态；三处提示看 visibleDownload（等过 0.4 秒才出现）
    var downloading: PinejayDownloadProgress? { didSet { downloadingDidChange(from: oldValue) } }
    var downloadRevealed = false
    @ObservationIgnored var downloadRevealedPhotoID: Int?
    @ObservationIgnored var downloadRevealTask: Task<Void, Never>?
    @ObservationIgnored var downloadRevealDelayNanoseconds: UInt64 = 400_000_000
    var openError: String?

    // 同步状态、画布横幅与冲突快照 UI 状态
    var syncFooterState: PinejaySyncFooterState = .empty
    var syncRevision: Int = 0
    var pendingPreviousPrompt: PinejayPendingPreviousPrompt?
    var noticeBanner: PinejaySyncNoticeBanner?
    var remoteSnapshots: [PinejayRemoteSnapshotMeta] = []
    var loadingRemoteSnapshots = false
    var restoringRemoteSnapshot = false
    var remoteSnapshotsError: String?

    let localImport = PinejayImportState()
    var linkedPhotos: [PinejayPhotoItem] = []
    var todo = PinejayTodoState()
    let burstZoom = PinejayBurstZoomState()
    let referenceFinder = PinejayReferenceController()
    var autoRecipePrompt: PinejayAutoRecipePrompt?
    @ObservationIgnored var declinedAutoRecipes: Set<String> = []

    // 缓存统计（供设置页显示）
    var cacheStats = PinejayCacheStats(totalBytes: 0, fileCount: 0, protectedBytes: 0, protectedCount: 0)
    private(set) var unrecognizedEditNotificationCount = 0

    var pendingSyncCount: Int {
        syncStore.pendingCount(for: connection.libraryID)
    }

    final class RemotePathRegistry: @unchecked Sendable {
        struct Entry: Sendable {
            let libraryID: String
            let fingerprint: String
            let photoID: Int?
        }

        private let lock = NSLock()
        private var byPath: [String: Entry] = [:]
        private var active: Entry?
        private var suppressedPaths: Set<String> = []
        private var nextSeq: UInt64 = 0

        func nextNotificationSequence() -> UInt64 {
            lock.withLock {
                nextSeq &+= 1
                return nextSeq
            }
        }

        func register(url: URL, libraryID: String, fingerprint: String, photoID: Int?) {
            let entry = Entry(libraryID: libraryID, fingerprint: fingerprint.lowercased(), photoID: photoID)
            let canonical = url.resolvingSymlinksInPath().standardizedFileURL.path
            let standardized = url.standardizedFileURL.path
            lock.withLock {
                byPath[canonical] = entry
                byPath[standardized] = entry
            }
        }

        func setActive(libraryID: String?, fingerprint: String?, photoID: Int? = nil) {
            lock.withLock {
                if let libraryID, let fingerprint, !libraryID.isEmpty, !fingerprint.isEmpty {
                    active = Entry(libraryID: libraryID, fingerprint: fingerprint.lowercased(), photoID: photoID)
                } else {
                    active = nil
                }
            }
        }

        func lookup(path: String) -> Entry? {
            let resolved = URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL.path
            return lock.withLock { byPath[path] ?? byPath[resolved] }
        }

        func currentActive() -> Entry? {
            lock.withLock { active }
        }

        func withSuppressedNotifications(for url: URL, _ body: () -> Void) {
            let canonical = url.resolvingSymlinksInPath().standardizedFileURL.path
            let standardized = url.standardizedFileURL.path
            lock.withLock {
                suppressedPaths.insert(canonical)
                suppressedPaths.insert(standardized)
            }
            defer {
                lock.withLock {
                    suppressedPaths.remove(canonical)
                    suppressedPaths.remove(standardized)
                }
            }
            body()
        }

        func isSuppressed(path: String) -> Bool {
            let resolved = URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL.path
            return lock.withLock { suppressedPaths.contains(path) || suppressedPaths.contains(resolved) }
        }
    }

    let pathRegistry = RemotePathRegistry()
    weak var attachedModel: EditorModel?
    private var currentFeedQuery: [URLQueryItem] = []
    private var feedGeneration = UUID()
    private var navGeneration = UUID()
    var activeOpenToken = UUID()
    var activeOpenTask: Task<Void, Never>?
    var prefetchTask: Task<Void, Never>?
    var prefetchingPhotoID: Int?
    var detailCache: [Int: PinejayPhotoDetail] = [:]
    private var observedEditDirectoryPath: String?
    private var editPersistenceSubscription: AnyCancellable?
    private var startupSyncTriggered = false
    private let pageSize = 100

    init(
        connection: PinejayConnectionStore? = nil,
        originalCacheDirectory: URL = PinejayOriginalCache.defaultDirectory,
        thumbnailCacheDirectory: URL = PinejayThumbnailCache.defaultDirectory,
        syncStoreDirectory: URL = PinejaySyncStore.defaultDirectory,
        legacyMirrorDirectory: URL? = PinejaySyncStore.defaultLegacyMirrorDirectory,
        urlSessionConfiguration: URLSessionConfiguration = PinejayClient.makeDefaultConfiguration(),
        syncDebounceNanoseconds: UInt64 = PinejaySyncCoordinator.defaultDebounceNanoseconds,
        enableNetworkMonitor: Bool = true,
        chunkWriter: @escaping PinejayClient.ChunkWriter = { handle, data in try handle.write(contentsOf: data) }
    ) {
        let resolvedConnection = connection ?? PinejayConnectionStore()
        self.connection = resolvedConnection
        let resolvedSyncStore = PinejaySyncStore(
            directory: syncStoreDirectory,
            legacyMirrorDirectory: legacyMirrorDirectory
        )
        self.syncStore = resolvedSyncStore
        let resolvedOriginalCache = PinejayOriginalCache(
            directory: originalCacheDirectory,
            syncStore: resolvedSyncStore,
            limitBytes: resolvedConnection.cacheLimitGB.bytes
        )
        self.originalCache = resolvedOriginalCache
        resolvedSyncStore.setHasCachedOriginalChecker { lib, fp in
            resolvedOriginalCache.hasCachedOriginal(libraryID: lib, fingerprint: fp)
        }
        // 启动时用原图缓存目录预先填好路径登记表，重启后未点开过的缓存原图改动也能立即识别入队
        for item in resolvedOriginalCache.allCachedPathMappings() {
            pathRegistry.register(url: item.url, libraryID: item.libraryID, fingerprint: item.fingerprint, photoID: nil)
        }
        self.thumbnailCache = PinejayThumbnailCache(directory: thumbnailCacheDirectory)

        let resolvedClient = PinejayClient(
            configuration: urlSessionConfiguration,
            sessionCredentials: { [weak resolvedConnection] in
                resolvedConnection?.snapshotSessionCredentials()
            },
            onUnauthorized: { [weak resolvedConnection] in
                Task { @MainActor [weak resolvedConnection] in
                    resolvedConnection?.markSessionExpired()
                }
            },
            chunkWriter: chunkWriter
        )
        self.client = resolvedClient
        self.syncCoordinator = PinejaySyncCoordinator(
            client: resolvedClient,
            connection: resolvedConnection,
            syncStore: resolvedSyncStore,
            debounceNanoseconds: syncDebounceNanoseconds,
            enableNetworkMonitor: enableNetworkMonitor
        )
        self.renderUploader = PinejayRenderUploader(
            client: resolvedClient,
            connection: resolvedConnection,
            syncStore: resolvedSyncStore,
            originalCache: resolvedOriginalCache,
            temporaryDirectory: originalCacheDirectory.deletingLastPathComponent()
                .appendingPathComponent("PinejayRenders", isDirectory: true)
        )
        self.albumExport = PinejayAlbumExportController(
            client: resolvedClient, connection: resolvedConnection, syncStore: resolvedSyncStore,
            originalCache: resolvedOriginalCache, defaults: resolvedConnection.defaults
        )
        self.redoOld = PinejayRedoOldController(
            client: resolvedClient, connection: resolvedConnection, syncStore: resolvedSyncStore,
            syncCoordinator: syncCoordinator, originalCache: resolvedOriginalCache,
            batchStore: PinejayRedoOldBatchStore(directory: syncStoreDirectory),
            temporaryDirectory: originalCacheDirectory.deletingLastPathComponent().appendingPathComponent("PinejayRedoOld", isDirectory: true),
            defaults: resolvedConnection.defaults
        )
        self.syncFooterState = syncCoordinator.footerState()
        resolvedConnection.onSessionExpired = { [weak self] in
            self?.handleBatchJobsSessionLost()
            self?.refreshSyncFooter()
        }
        wireCoordinatorCallbacks()
        wireRenderUploader()
        wireReferenceFinder()
        wireAlbumExport()
        wireRedoOld()
    }

    private func wireCoordinatorCallbacks() {
        syncCoordinator.onSyncStateChanged = { [weak self] in
            guard let self else { return }
            self.refreshSyncFooter()
            self.syncRevision &+= 1
            self.renderUploader.syncStateChanged()
            Task { await self.refreshCacheStats() }
        }
        syncCoordinator.onNoticeBanner = { [weak self] banner in
            guard let self else { return }
            if self.attachedModel?.activeRemotePhoto?.fingerprint == banner.fingerprint
                || self.attachedModel?.activeRemotePhoto == nil {
                self.noticeBanner = banner
            }
        }
        syncCoordinator.onRemoteEditAppliedToOpenPhoto = { [weak self] libraryID, fingerprint, record in
            self?.applyIncomingRemoteEditIfOpen(libraryID: libraryID, fingerprint: fingerprint, record: record)
        }
        syncCoordinator.activeOpenFingerprintProvider = { [weak self] in
            self?.pathRegistry.currentActive()?.fingerprint
        }
    }

    // MARK: - 绑定 EditorModel 与编辑库变更通知

    func attach(to model: EditorModel) {
        attachedModel = model
        renderUploader.model = model
        albumExport.model = model
        redoOld.model = model
        model.isAlbumExportActive = { [weak self] in (self?.albumExport.isRunning ?? false) || (self?.redoOld.isRunning ?? false) }
        model.onForegroundWork = { [weak self] in self?.yieldRenderToForeground() }
        let canonicalDir = model.editDirectory.resolvingSymlinksInPath().standardizedFileURL.path
        if observedEditDirectoryPath != canonicalDir || editPersistenceSubscription == nil {
            observedEditDirectoryPath = canonicalDir
            let cache = originalCache
            let registry = pathRegistry
            editPersistenceSubscription = NotificationCenter.default
                .publisher(for: MacEditPersistence.didChangeRecordsNotification)
                .sink { [weak self] notification in
                    guard notification.userInfo?[MacEditPersistence.directoryPathUserInfoKey] as? String == canonicalDir,
                          let changes = notification.userInfo?[MacEditPersistence.changedRecordsUserInfoKey] as? [String: MacPhotoEditRecord] else {
                        return
                    }
                    let revisions = notification.userInfo?[MacEditPersistence.editedRevisionsUserInfoKey] as? [String: String]
                    let seq = registry.nextNotificationSequence()
                    let arrivalMs = Int64(Date().timeIntervalSince1970 * 1000)
                    for (path, record) in changes {
                        if registry.isSuppressed(path: path) { continue }
                        let isEdited = record.state != nil && (revisions?[path] != nil)
                        if let entry = registry.lookup(path: path) {
                            self?.enqueuePersistedEdit(
                                entry: entry,
                                state: record.state,
                                isEdited: isEdited,
                                updatedAtMs: arrivalMs,
                                notificationSeq: seq
                            )
                        } else if cache.isInsideCacheDirectory(path: path) {
                            // 只有位于松鸦原图缓存目录下却未登记的路径才算异常：只记诊断并兜底保护，绝不写回任何松鸦照片
                            self?.handleUnrecognizedCacheEdit(active: registry.currentActive(), cache: cache)
                        }
                        // 普通本地照片（不在松鸦原图缓存目录内）属于正常改动，既不写回也不记诊断
                    }
                }
        }
        model.onRemotePhotoCleared = { [weak self] in
            guard let self else { return }
            if let prev = self.pathRegistry.currentActive() {
                self.syncCoordinator.flushDebounce(for: prev.libraryID, fingerprint: prev.fingerprint)
            }
            self.pathRegistry.setActive(libraryID: nil, fingerprint: nil)
            self.pendingPreviousPrompt = nil
            self.autoRecipePrompt = nil
            self.noticeBanner = nil
            self.remoteSnapshots = []
            self.burstZoom.resetAll()
            self.referenceFinder.handleSourcePhotoChanged()
            Task {
                await self.originalCache.setActive(libraryID: nil, fingerprint: nil)
                await self.originalCache.setActiveReference(libraryID: nil, cacheKey: nil)
            }
        }
        model.onPinejayReferenceCleared = { [weak self] in
            self?.clearActiveReferenceProtection()
        }
        triggerStartupSyncIfConnected()
    }

    /// 启动后若已有登录信息，立即在后台自动补发/拉增量，不要求用户先切到“松鸦图库”页签。
    func triggerStartupSyncIfConnected() {
        guard !startupSyncTriggered, connection.isConnected else { return }
        startupSyncTriggered = true
        Task { @MainActor [weak self] in
            await self?.syncCoordinator.syncNow()
        }
    }

    private func enqueuePersistedEdit(
        entry: RemotePathRegistry.Entry,
        state: PhotoEditState?,
        isEdited: Bool,
        updatedAtMs: Int64,
        notificationSeq: UInt64
    ) {
        let deliver = { [weak self] in
            guard let self else { return }
            // 用户已经自己动手了，不再问要不要接着自动修图
            if isEdited, self.autoRecipePrompt?.fingerprint == entry.fingerprint { self.autoRecipePrompt = nil }
            if self.syncStore.isReadOnly(libraryID: entry.libraryID, fingerprint: entry.fingerprint) {
                return
            }
            if self.attachedModel?.activeRemotePhoto?.fingerprint == entry.fingerprint,
               self.attachedModel?.remoteReadOnlyReason != nil {
                return
            }
            let lookName: String? = (self.attachedModel?.activeRemotePhoto?.fingerprint == entry.fingerprint)
                ? self.resolveLookDisplayName(for: state)
                : nil
            self.syncCoordinator.enqueueLocalChange(
                libraryID: entry.libraryID,
                fingerprint: entry.fingerprint,
                state: state,
                isEdited: isEdited,
                lookDisplayName: lookName,
                photoID: entry.photoID,
                updatedAtMs: updatedAtMs,
                notificationSeq: notificationSeq
            )
        }
        if Thread.isMainThread {
            MainActor.assumeIsolated { deliver() }
        } else {
            Task { @MainActor in deliver() }
        }
    }

    func recordUnrecognizedEditNotification() {
        unrecognizedEditNotificationCount += 1
    }

    func resolveLookDisplayName(for state: PhotoEditState?) -> String? {
        guard let state else { return nil }
        if let recipeID = state.settings.masterRecipeID, !recipeID.isEmpty {
            return MasterRecipe.recipe(for: recipeID)?.title
        }
        if let filmID = state.filmID, !filmID.isEmpty, let model = attachedModel {
            return model.films.first(where: { $0.id == filmID || "builtin:\($0.url.lastPathComponent)" == filmID })?.name
        }
        return nil
    }

    // MARK: - 连接 / 断开 / 缓存设置 / 同步触发

    @discardableResult
    func connect(serverURL rawURL: String, password: String) async -> Bool {
        connectionError = nil
        guard let baseURL = PinejayConnectionStore.normalizeServerURL(rawURL) else {
            connectionError = PinejayAPIError.invalidServerURL.localizedDescription
            return false
        }
        connecting = true
        defer { connecting = false }
        do {
            let sessionInfo = try await client.fetchSession(baseURL: baseURL)
            if sessionInfo.mode == "token" {
                throw PinejayAPIError.desktopTokenModeUnsupported
            }
            if password.isEmpty {
                connectionError = L10n.text("请输入松鸦密码。")
                return false
            }
            let deviceName = "RawLab Mac" + (Host.current().localizedName.map { " · " + $0 } ?? "")
            let token = try await client.loginDevice(baseURL: baseURL, password: password, deviceName: deviceName)
            let library = try await client.fetchLibrary(baseURL: baseURL, token: token)
            let previousLibraryID = connection.libraryID
            if let model = attachedModel, model.activeRemotePhoto != nil {
                _ = ParameterValueField.resolvePendingInputs()
                _ = model.saveEdits()
            }
            syncCoordinator.cancelDebounceTimers()
            renderUploader.stop()
            try connection.saveConnectedSession(baseURL: baseURL, library: library, token: token)
            handleBatchJobsReconnected(libraryID: library.libraryID)
            if let model = attachedModel,
               let activeRemote = model.activeRemotePhoto,
               activeRemote.libraryID != library.libraryID {
                model.closeCurrentRemotePhoto()
            } else if !previousLibraryID.isEmpty && previousLibraryID != library.libraryID {
                pathRegistry.setActive(libraryID: nil, fingerprint: nil)
                Task { await originalCache.setActive(libraryID: nil, fingerprint: nil) }
            }
            await originalCache.setLimitBytes(connection.cacheLimitGB.bytes)
            detailCache.removeAll()
            resetBrowseState()
            localImport.showHint = connection.takeImportHint()
            refreshSyncFooter()
            startupSyncTriggered = true
            await syncCoordinator.syncNow()
            await loadCategory(category)
            await refreshCacheStats()
            return true
        } catch let err as PinejayAPIError {
            connectionError = err.localizedDescription
            return false
        } catch {
            connectionError = error.localizedDescription
            return false
        }
    }

    func disconnect(clearingRemoteSelectionIn model: EditorModel? = nil) {
        let targetModel = model ?? attachedModel
        if let targetModel, targetModel.activeRemotePhoto != nil {
            _ = ParameterValueField.resolvePendingInputs()
            _ = targetModel.saveEdits()
        }
        cancelActiveDownload()
        cancelPrefetch()
        syncCoordinator.cancelDebounceTimers()
        renderUploader.stop()
        handleBatchJobsSessionLost()
        connection.disconnect()
        connectionError = nil
        detailCache.removeAll()
        resetBrowseState()
        refreshSyncFooter()
        if let targetModel, targetModel.activeRemotePhoto != nil {
            targetModel.closeCurrentRemotePhoto()
        } else {
            pathRegistry.setActive(libraryID: nil, fingerprint: nil)
            Task { await originalCache.setActive(libraryID: nil, fingerprint: nil) }
        }
    }

    func handleAppDidBecomeActive() {
        guard connection.isConnected else { return }
        Task { await syncCoordinator.syncNow() }
    }

    func retrySyncNow() {
        if connection.sessionExpired || !connection.isConnected {
            source = .pinejay
            return
        }
        Task { await syncCoordinator.syncNow() }
    }

    func updateCacheLimit(_ limit: PinejayCacheLimitGB) {
        connection.cacheLimitGB = limit
        Task {
            await originalCache.setLimitBytes(limit.bytes)
            await refreshCacheStats()
        }
    }

    func refreshCacheStats() async {
        cacheStats = await originalCache.stats()
    }

    @discardableResult
    func clearEvictableCache() async -> Int {
        let removed = await originalCache.clearEvictable()
        await refreshCacheStats()
        return removed
    }

    // MARK: - 浏览：文件夹 / 相册 / 旅行 / 星标

    func ensureLoadedIfConnected() {
        guard connection.isConnected else { return }
        if folders.isEmpty && albums.isEmpty && trips.isEmpty && photos.isEmpty && !loadingNav && !loadingPhotos {
            Task {
                await syncCoordinator.syncNow()
                await loadCategory(category)
            }
        }
    }

    func selectCategory(_ next: PinejayBrowseCategory) {
        category = next
        Task { await loadCategory(next) }
    }

    func refreshCurrentView() {
        guard connection.isConnected else { return }
        detailCache.removeAll()
        Task {
            await syncCoordinator.syncNow()
            switch category {
            case .folders:
                if let folder = activeFolder { await openFolder(folder, dir: activeDir) }
                else { await loadCategory(.folders) }
            case .albums:
                if let album = activeAlbum { await openAlbum(album) }
                else { await loadCategory(.albums) }
            case .trips:
                if let trip = activeTrip { await openTrip(trip) }
                else { await loadCategory(.trips) }
            case .starred, .todo, .linked:
                await loadCategory(category)
            }
            await refreshCacheStats()
        }
    }

    func loadCategory(_ cat: PinejayBrowseCategory) async {
        guard connection.isConnected else { return }
        category = cat
        let gen = UUID()
        navGeneration = gen
        loadingNav = true
        navError = nil
        openError = nil

        do {
            switch cat {
            case .folders:
                let list = try await client.fetchFolders()
                guard navGeneration == gen else { return }
                folders = list
                loadingNav = false
                if let active = activeFolder, let updated = list.first(where: { $0.id == active.id }) {
                    await openFolder(updated, dir: activeDir)
                } else if let first = list.first {
                    await openFolder(first, dir: "")
                } else {
                    activeFolder = nil; activeDir = ""; folderChildren = []; clearPhotosFeed()
                }
            case .albums:
                let list = try await client.fetchAlbums()
                guard navGeneration == gen else { return }
                albums = list
                loadingNav = false
                if let active = activeAlbum, let updated = list.first(where: { $0.id == active.id }) {
                    await openAlbum(updated)
                } else if let first = list.first {
                    await openAlbum(first)
                } else {
                    activeAlbum = nil; clearPhotosFeed()
                }
            case .trips:
                let list = try await client.fetchTrips()
                guard navGeneration == gen else { return }
                trips = list
                loadingNav = false
                if let active = activeTrip, let updated = list.first(where: { $0.id == active.id }) {
                    await openTrip(updated)
                } else if let first = list.first {
                    await openTrip(first)
                } else {
                    activeTrip = nil; clearPhotosFeed()
                }
            case .linked:
                showLinkedPhotos()
            case .starred:
                loadingNav = false
                await loadPhotosFeed(query: [URLQueryItem(name: "starred", value: "true")])
            case .todo:
                loadingNav = false
                if let album = todo.album { await loadPhotosFeed(query: Self.albumQuery(album)) } else { clearPhotosFeed() }
            }
        } catch is CancellationError {
            loadingNav = false
        } catch {
            guard navGeneration == gen else { return }
            loadingNav = false
            navError = error.localizedDescription
        }
    }

    func openFolder(_ folder: PinejayFolder, dir: String) async {
        activeFolder = folder
        activeDir = dir
        folderStatusOffline = folder.isOffline
        openError = nil
        let gen = UUID()
        navGeneration = gen
        loadingNav = true
        navError = nil

        do {
            let childrenResp = try await client.fetchFolderChildren(folderID: folder.id, dir: dir)
            guard navGeneration == gen else { return }
            folderChildren = childrenResp.children
            folderStatusOffline = folder.isOffline || childrenResp.isOffline
            loadingNav = false

            var query: [URLQueryItem] = [
                URLQueryItem(name: "folder_id", value: String(folder.id)),
                URLQueryItem(name: "include_subfolders", value: "false"),
                URLQueryItem(name: "sort", value: "name")
            ]
            if !dir.isEmpty { query.append(URLQueryItem(name: "dir", value: dir)) }
            if childrenResp.directPhotos > 0 {
                await loadPhotosFeed(query: query)
            } else {
                clearPhotosFeed()
                totalPhotos = 0
            }
        } catch is CancellationError {
            loadingNav = false
        } catch {
            guard navGeneration == gen else { return }
            loadingNav = false
            navError = error.localizedDescription
        }
    }

    var canGoUpFolder: Bool { activeFolder != nil }

    func goUpFolder() async {
        guard let folder = activeFolder else { return }
        if activeDir.isEmpty {
            activeFolder = nil; folderChildren = []; folderStatusOffline = false; clearPhotosFeed()
            return
        }
        let parent = activeDir.split(separator: "/").dropLast().joined(separator: "/")
        await openFolder(folder, dir: parent)
    }

    func openAlbum(_ album: PinejayAlbum) async {
        activeAlbum = album; openError = nil
        await loadPhotosFeed(query: Self.albumQuery(album))
    }

    private static func albumQuery(_ album: PinejayAlbum) -> [URLQueryItem] {
        [URLQueryItem(name: "album_id", value: String(album.id)), URLQueryItem(name: "sort", value: "album")]
    }

    func openTrip(_ trip: PinejayTrip) async {
        activeTrip = trip; openError = nil
        await loadPhotosFeed(query: [
            URLQueryItem(name: "date_from", value: trip.from),
            URLQueryItem(name: "date_to", value: trip.to)
        ])
    }

    private func loadPhotosFeed(query: [URLQueryItem]) async {
        let gen = UUID()
        feedGeneration = gen
        currentFeedQuery = query
        loadingPhotos = true
        loadingMorePhotos = false
        photosError = nil
        photos = []; totalPhotos = nil; nextCursor = nil

        do {
            let page = try await client.fetchPhotos(queryItems: query, cursor: nil, limit: pageSize)
            guard feedGeneration == gen else { return }
            photos = page.photos
            totalPhotos = page.total ?? page.photos.count
            nextCursor = page.nextCursor
            loadingPhotos = false
        } catch is CancellationError {
            loadingPhotos = false
        } catch {
            guard feedGeneration == gen else { return }
            loadingPhotos = false
            photosError = error.localizedDescription
        }
    }

    func loadMorePhotosIfNeeded(currentIndex: Int) {
        guard !loadingPhotos, !loadingMorePhotos, nextCursor != nil else { return }
        guard currentIndex >= max(0, photos.count - 16) else { return }
        Task { await loadNextPage() }
    }

    func loadNextPage() async {
        guard !loadingPhotos, !loadingMorePhotos, let cursor = nextCursor else { return }
        let gen = feedGeneration
        let query = currentFeedQuery
        loadingMorePhotos = true
        do {
            let page = try await client.fetchPhotos(queryItems: query, cursor: cursor, limit: pageSize)
            guard feedGeneration == gen else { return }
            let seen = Set(photos.map(\.id))
            photos.append(contentsOf: page.photos.filter { !seen.contains($0.id) })
            nextCursor = page.nextCursor
            loadingMorePhotos = false
        } catch {
            guard feedGeneration == gen else { return }
            loadingMorePhotos = false
            photosError = error.localizedDescription
        }
    }

    func isPhotoEdited(_ item: PinejayPhotoItem) -> Bool {
        _ = syncRevision
        return syncStore.effectiveEditedState(
            libraryID: connection.libraryID,
            photoID: item.id,
            serverItemEdited: item.edited
        )
    }

    func thumbnailImage(for thumbURL: String) async -> NSImage? {
        guard connection.isConnected else { return nil }
        return await thumbnailCache.image(libraryID: connection.libraryID, thumbURL: thumbURL, client: client)
    }

    func fetchDetailCached(photoID: Int) async throws -> PinejayPhotoDetail {
        if let cached = detailCache[photoID] { return cached }
        let fetched = try await client.fetchPhotoDetail(id: photoID)
        detailCache[photoID] = fetched
        return fetched
    }

    func showLinkedPhotos() {
        navGeneration = UUID()
        loadingNav = false
        navError = nil
        category = .linked
        clearPhotosFeed()
        photos = linkedPhotos
        totalPhotos = photos.count
    }

    private func clearPhotosFeed() {
        feedGeneration = UUID(); currentFeedQuery = []
        photos = []; totalPhotos = nil; nextCursor = nil
        photosError = nil; loadingPhotos = false; loadingMorePhotos = false
    }

    private func resetBrowseState() {
        navGeneration = UUID()
        folders = []; activeFolder = nil; activeDir = ""; folderChildren = []; folderStatusOffline = false
        albums = []; activeAlbum = nil; trips = []; activeTrip = nil
        loadingNav = false; navError = nil; openError = nil
        pendingPreviousPrompt = nil; autoRecipePrompt = nil; noticeBanner = nil; remoteSnapshots = []
        todo = PinejayTodoState()
        burstZoom.resetAll()
        referenceFinder.handleSourcePhotoChanged()
        localImport.cancel()
        linkedPhotos = []
        if category == .todo || category == .linked { category = .folders }
        clearPhotosFeed()
    }
}
