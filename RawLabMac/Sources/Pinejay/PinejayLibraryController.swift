import AppKit
import Combine
import Foundation
import Observation
import RawLabKit

/// 松鸦图库主状态控制器（@MainActor @Observable）：
/// - 管理连接、局域网/公网凭据、设置项与缓存容量；
/// - 管理文件夹（逐层按需加载）、相册、旅行、星标导航与照片按需分页；
/// - 管理原图下载进度、取消、连点去重、预下载无缝接力、低优先级前后预取与左右翻页；
/// - 统一订阅 `MacEditPersistence.didChangeRecordsNotification`，将所有路径的本机编辑变化同步到镜像。
@MainActor
@Observable
final class PinejayLibraryController {
    let connection: PinejayConnectionStore
    let localEditMirror: PinejayLocalEditMirror
    let originalCache: PinejayOriginalCache
    let thumbnailCache: PinejayThumbnailCache
    let client: PinejayClient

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

    // 点开原图下载状态
    var downloading: PinejayDownloadProgress?
    var openError: String?

    private final class RemotePathRegistry: @unchecked Sendable {
        private let lock = NSLock()
        private var byPath: [String: (libraryID: String, fingerprint: String)] = [:]
        private var active: (libraryID: String, fingerprint: String)?

        func register(url: URL, libraryID: String, fingerprint: String) {
            let entry = (libraryID, fingerprint.lowercased())
            let canonical = url.resolvingSymlinksInPath().standardizedFileURL.path
            let standardized = url.standardizedFileURL.path
            lock.withLock {
                byPath[canonical] = entry
                byPath[standardized] = entry
            }
        }

        func setActive(libraryID: String?, fingerprint: String?) {
            lock.withLock {
                if let libraryID, let fingerprint, !libraryID.isEmpty, !fingerprint.isEmpty {
                    active = (libraryID, fingerprint.lowercased())
                } else {
                    active = nil
                }
            }
        }

        func lookup(path: String) -> (libraryID: String, fingerprint: String)? {
            let resolved = URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL.path
            return lock.withLock { byPath[path] ?? byPath[resolved] }
        }

        func currentActive() -> (libraryID: String, fingerprint: String)? {
            lock.withLock { active }
        }
    }

    // 缓存统计（供设置页显示）
    var cacheStats = PinejayCacheStats(totalBytes: 0, fileCount: 0, protectedBytes: 0, protectedCount: 0)
    private(set) var unrecognizedEditNotificationCount = 0

    private let pathRegistry = RemotePathRegistry()
    private var currentFeedQuery: [URLQueryItem] = []
    private var feedGeneration = UUID()
    private var navGeneration = UUID()
    private var activeOpenToken = UUID()
    private var activeOpenTask: Task<Void, Never>?
    private var prefetchTask: Task<Void, Never>?
    private var prefetchingPhotoID: Int?
    private var detailCache: [Int: PinejayPhotoDetail] = [:]
    private var observedEditDirectoryPath: String?
    private var editPersistenceSubscription: AnyCancellable?
    private let pageSize = 100

    init(
        connection: PinejayConnectionStore? = nil,
        originalCacheDirectory: URL = PinejayOriginalCache.defaultDirectory,
        thumbnailCacheDirectory: URL = PinejayThumbnailCache.defaultDirectory,
        localEditMirrorDirectory: URL = PinejayLocalEditMirror.defaultDirectory,
        urlSessionConfiguration: URLSessionConfiguration = PinejayClient.makeDefaultConfiguration(),
        chunkWriter: @escaping PinejayClient.ChunkWriter = { handle, data in try handle.write(contentsOf: data) }
    ) {
        let resolvedConnection = connection ?? PinejayConnectionStore()
        self.connection = resolvedConnection
        self.localEditMirror = PinejayLocalEditMirror(directory: localEditMirrorDirectory)
        self.originalCache = PinejayOriginalCache(
            directory: originalCacheDirectory,
            editMirror: localEditMirror,
            limitBytes: resolvedConnection.cacheLimitGB.bytes
        )
        self.thumbnailCache = PinejayThumbnailCache(directory: thumbnailCacheDirectory)

        self.client = PinejayClient(
            configuration: urlSessionConfiguration,
            credentials: { [weak resolvedConnection] in
                resolvedConnection?.snapshotCredentials()
            },
            onUnauthorized: { [weak resolvedConnection] in
                Task { @MainActor [weak resolvedConnection] in
                    resolvedConnection?.markSessionExpired()
                }
            },
            chunkWriter: chunkWriter
        )
    }

    // MARK: - 绑定 EditorModel 与编辑库变更通知

    /// 绑定目标 `EditorModel`：监听其 `MacEditPersistence.didChangeRecordsNotification` 统一同步所有路径的本机编辑
    /// （滑块、预设、粘贴、快照、暗房助手、撤销/重做、重置、处理版本迁移等），并在切换回本地文件时解除原图保护。
    func attach(to model: EditorModel) {
        let canonicalDir = model.editDirectory.resolvingSymlinksInPath().standardizedFileURL.path
        if observedEditDirectoryPath != canonicalDir || editPersistenceSubscription == nil {
            observedEditDirectoryPath = canonicalDir
            let cache = originalCache
            let mirror = localEditMirror
            let registry = pathRegistry
            editPersistenceSubscription = NotificationCenter.default
                .publisher(for: MacEditPersistence.didChangeRecordsNotification)
                .sink { [weak self] notification in
                    guard notification.userInfo?[MacEditPersistence.directoryPathUserInfoKey] as? String == canonicalDir,
                          let changes = notification.userInfo?[MacEditPersistence.changedRecordsUserInfoKey] as? [String: MacPhotoEditRecord] else {
                        return
                    }
                    let revisions = notification.userInfo?[MacEditPersistence.editedRevisionsUserInfoKey] as? [String: String]
                    var mirroredAny = false
                    for (path, record) in changes {
                        let isEdited = record.state != nil && (revisions?[path] != nil)
                        if let identity = registry.lookup(path: path) {
                            mirror.save(isEdited ? record.state : nil, libraryID: identity.libraryID, fingerprint: identity.fingerprint)
                            mirroredAny = true
                        } else if let active = registry.currentActive() {
                            // 正在开着松鸦照片却认不出通知路径时，绝不悄悄放过：当成有编辑保护并记诊断
                            if let state = record.state, isEdited {
                                mirror.save(state, libraryID: active.libraryID, fingerprint: active.fingerprint)
                            }
                            Task {
                                await cache.markFallbackProtected(libraryID: active.libraryID, fingerprint: active.fingerprint)
                            }
                            let diagErr = NSError(
                                domain: "com.rawlab.mac.pinejay",
                                code: 1001,
                                userInfo: [NSLocalizedDescriptionKey: "Unrecognized edit notification path while Pinejay photo is active"]
                            )
                            DiagnosticCenter.appErrorDiagnostics.record(
                                diagErr,
                                operation: .editPersistence,
                                stage: "pinejay.unrecognizedEditPath"
                            )
                            DiagnosticCenter.recordBreadcrumb(
                                level: .error,
                                category: "pinejay",
                                stage: "unrecognizedEditNotification",
                                message: "Protected active Pinejay photo after unrecognized edit path"
                            )
                            Task { @MainActor [weak self] in
                                self?.unrecognizedEditNotificationCount += 1
                            }
                            mirroredAny = true
                        }
                    }
                    if mirroredAny {
                        Task { @MainActor [weak self] in
                            await self?.refreshCacheStats()
                        }
                    }
                }
        }
        model.onRemotePhotoCleared = { [weak self] in
            guard let self else { return }
            self.pathRegistry.setActive(libraryID: nil, fingerprint: nil)
            Task { await self.originalCache.setActive(libraryID: nil, fingerprint: nil) }
        }
    }

    // MARK: - 连接 / 断开 / 缓存设置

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
            let deviceName = Host.current().localizedName ?? "RawLab Mac"
            let token = try await client.loginDevice(baseURL: baseURL, password: password, deviceName: deviceName)
            let library = try await client.fetchLibrary(baseURL: baseURL, token: token)
            try connection.saveConnectedSession(baseURL: baseURL, library: library, token: token)
            await originalCache.setLimitBytes(connection.cacheLimitGB.bytes)
            detailCache.removeAll()
            resetBrowseState()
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

    /// 断开当前松鸦连接。注意：若画布上仍打开着之前的松鸦原图，继续保留其在缓存中的 active 保护，
    /// 直到 `EditorModel` 真正切换到其他照片（触发 `onRemotePhotoCleared`）才解除。
    func disconnect(clearingRemoteSelectionIn model: EditorModel? = nil) {
        cancelActiveDownload()
        cancelPrefetch()
        connection.disconnect()
        connectionError = nil
        detailCache.removeAll()
        resetBrowseState()
        if let model, model.activeRemotePhoto == nil {
            Task { await originalCache.setActive(libraryID: nil, fingerprint: nil) }
        }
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
            Task { await loadCategory(category) }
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
            switch category {
            case .folders:
                if let folder = activeFolder {
                    await openFolder(folder, dir: activeDir)
                } else {
                    await loadCategory(.folders)
                }
            case .albums:
                if let album = activeAlbum {
                    await openAlbum(album)
                } else {
                    await loadCategory(.albums)
                }
            case .trips:
                if let trip = activeTrip {
                    await openTrip(trip)
                } else {
                    await loadCategory(.trips)
                }
            case .starred:
                await loadCategory(.starred)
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
                    activeFolder = nil
                    activeDir = ""
                    folderChildren = []
                    clearPhotosFeed()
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
                    activeAlbum = nil
                    clearPhotosFeed()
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
                    activeTrip = nil
                    clearPhotosFeed()
                }

            case .starred:
                loadingNav = false
                await loadPhotosFeed(query: [URLQueryItem(name: "starred", value: "true")])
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
            if !dir.isEmpty {
                query.append(URLQueryItem(name: "dir", value: dir))
            }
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
            activeFolder = nil
            folderChildren = []
            folderStatusOffline = false
            clearPhotosFeed()
            return
        }
        let parts = activeDir.split(separator: "/").dropLast()
        let parent = parts.joined(separator: "/")
        await openFolder(folder, dir: parent)
    }

    func openAlbum(_ album: PinejayAlbum) async {
        activeAlbum = album
        openError = nil
        await loadPhotosFeed(query: [
            URLQueryItem(name: "album_id", value: String(album.id)),
            URLQueryItem(name: "sort", value: "album")
        ])
    }

    func openTrip(_ trip: PinejayTrip) async {
        activeTrip = trip
        openError = nil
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
        photos = []
        totalPhotos = nil
        nextCursor = nil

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
        let threshold = max(0, photos.count - 16)
        guard currentIndex >= threshold else { return }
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
            let appended = page.photos.filter { !seen.contains($0.id) }
            photos.append(contentsOf: appended)
            nextCursor = page.nextCursor
            loadingMorePhotos = false
        } catch {
            guard feedGeneration == gen else { return }
            loadingMorePhotos = false
            photosError = error.localizedDescription
        }
    }

    // MARK: - 点开照片、连点取消旧下载、预下载接力、前后预取、左右翻页

    func openPhoto(_ item: PinejayPhotoItem, in model: EditorModel) {
        guard !model.exporting, !model.isAgentTakeoverLocked else { return }
        attach(to: model)
        cancelActiveDownload()
        cancelPrefetch(exceptPhotoID: item.id)
        openError = nil

        if !item.available {
            openError = PinejayAPIError.folderOffline.localizedDescription
            return
        }

        let token = UUID()
        activeOpenToken = token
        let libraryID = connection.libraryID
        guard !libraryID.isEmpty else {
            openError = PinejayAPIError.unauthorized.localizedDescription
            return
        }

        activeOpenTask = Task { @MainActor [weak self, weak model] in
            guard let self, let model else { return }
            await self.performOpenPhoto(item, token: token, libraryID: libraryID, in: model)
        }
    }

    private func performOpenPhoto(
        _ item: PinejayPhotoItem,
        token: UUID,
        libraryID: String,
        in model: EditorModel
    ) async {
        do {
            let detail = try await fetchDetailCached(photoID: item.id)
            guard activeOpenToken == token, !Task.isCancelled else { return }
            guard detail.available else { throw PinejayAPIError.folderOffline }
            guard let targetFile = detail.preferredFile() else { throw PinejayAPIError.noSupportedFile }

            let knownFP = (targetFile.fingerprint?.trimmingCharacters(in: .whitespacesAndNewlines)).flatMap {
                $0.isEmpty ? nil : $0.lowercased()
            }
            let isAlreadyCached: Bool
            if let knownFP {
                isAlreadyCached = await originalCache.cachedURLIfPresent(
                    libraryID: libraryID,
                    fingerprint: knownFP,
                    fileName: targetFile.name
                ) != nil
            } else {
                isAlreadyCached = false
            }

            if !isAlreadyCached {
                downloading = PinejayDownloadProgress(
                    photoID: item.id,
                    fileName: targetFile.name,
                    receivedBytes: 0,
                    totalBytes: targetFile.size
                )
            }

            let cached = try await originalCache.ensureCached(
                libraryID: libraryID,
                file: targetFile,
                client: client,
                isPrefetch: false,
                onProgress: { [weak self] received, total in
                    Task { @MainActor [weak self] in
                        guard let self, self.activeOpenToken == token else { return }
                        self.downloading = PinejayDownloadProgress(
                            photoID: item.id,
                            fileName: targetFile.name,
                            receivedBytes: received,
                            totalBytes: total
                        )
                    }
                }
            )

            guard activeOpenToken == token, !Task.isCancelled else { return }
            downloading = nil

            // 若系统清理了缓存导致重新下载，按真实内容指纹接回本机已保存的编辑参数
            if let editStore = model.editStore {
                localEditMirror.reconnectLocalEditIfNeeded(
                    libraryID: libraryID,
                    fingerprint: cached.fingerprint,
                    cacheURL: cached.url,
                    editStore: editStore
                )
            }

            let activePhoto = ActivePinejayPhoto(
                libraryID: libraryID,
                photoID: item.id,
                fileID: targetFile.id,
                fileName: targetFile.name,
                fileKind: targetFile.kind,
                fileSize: targetFile.size,
                fingerprint: cached.fingerprint,
                downloadURL: targetFile.downloadURL,
                cacheURL: cached.url
            )
            pathRegistry.register(url: cached.url, libraryID: libraryID, fingerprint: cached.fingerprint)
            pathRegistry.setActive(libraryID: libraryID, fingerprint: cached.fingerprint)
            await originalCache.setActive(libraryID: libraryID, fingerprint: cached.fingerprint)
            model.openPinejayPhoto(activePhoto)
            await refreshCacheStats()
            scheduleAdjacentPrefetch(aroundPhotoID: item.id)
        } catch is CancellationError {
            if activeOpenToken == token {
                downloading = nil
            }
        } catch {
            // 打开失败后清掉详情缓存，避免服务端文件更新或指纹变动后重试死循环
            detailCache.removeValue(forKey: item.id)
            if activeOpenToken == token {
                downloading = nil
                openError = error.localizedDescription
            }
        }
    }

    func cancelActiveDownload() {
        activeOpenToken = UUID()
        activeOpenTask?.cancel()
        activeOpenTask = nil
        downloading = nil
    }

    func cancelPrefetch(exceptPhotoID keepPhotoID: Int? = nil) {
        if let keepPhotoID, prefetchingPhotoID == keepPhotoID {
            return
        }
        prefetchTask?.cancel()
        prefetchTask = nil
        prefetchingPhotoID = nil
    }

    /// 在当前松鸦列表里按左右方向键翻前/后一张。
    @discardableResult
    func stepPhoto(delta: Int, in model: EditorModel) -> Bool {
        guard let currentID = model.activeRemotePhoto?.photoID else { return false }
        guard let idx = photos.firstIndex(where: { $0.id == currentID }) else { return false }
        let targetIdx = idx + delta
        guard photos.indices.contains(targetIdx) else { return false }
        loadMorePhotosIfNeeded(currentIndex: targetIdx)
        openPhoto(photos[targetIdx], in: model)
        return true
    }

    /// 低优先级预取当前照片前后各一张原图；若前台正在下载则自动退让不抢带宽。
    func scheduleAdjacentPrefetch(aroundPhotoID photoID: Int) {
        cancelPrefetch()
        let libraryID = connection.libraryID
        guard !libraryID.isEmpty,
              let idx = photos.firstIndex(where: { $0.id == photoID }) else { return }
        var neighbors: [PinejayPhotoItem] = []
        if idx + 1 < photos.count, photos[idx + 1].available { neighbors.append(photos[idx + 1]) }
        if idx - 1 >= 0, photos[idx - 1].available { neighbors.append(photos[idx - 1]) }
        guard !neighbors.isEmpty else { return }

        prefetchTask = Task(priority: .background) { [weak self] in
            // 稍等当前照片开始显影，不和前台抢 CPU/网络
            try? await Task.sleep(nanoseconds: 350_000_000)
            guard !Task.isCancelled, let self else { return }
            for neighbor in neighbors {
                guard !Task.isCancelled else { return }
                if await self.originalCache.isForegroundBusy() { return }
                await MainActor.run { self.prefetchingPhotoID = neighbor.id }
                do {
                    let detail = try await self.fetchDetailCached(photoID: neighbor.id)
                    guard !Task.isCancelled, detail.available, let file = detail.preferredFile() else { continue }
                    _ = try await self.originalCache.ensureCached(
                        libraryID: libraryID,
                        file: file,
                        client: self.client,
                        isPrefetch: true
                    )
                } catch {
                    // 预取失败静默忽略，不影响当前操作
                }
            }
            await MainActor.run { self.prefetchingPhotoID = nil }
            await self.refreshCacheStats()
        }
    }

    func hasLocalEdit(for photoID: Int) -> Bool {
        guard let detail = detailCache[photoID], let file = detail.preferredFile(),
              let fp = file.fingerprint, !fp.isEmpty else { return false }
        return localEditMirror.hasEdit(libraryID: connection.libraryID, fingerprint: fp)
    }

    func thumbnailImage(for thumbURL: String) async -> NSImage? {
        guard connection.isConnected else { return nil }
        return await thumbnailCache.image(libraryID: connection.libraryID, thumbURL: thumbURL, client: client)
    }

    private func fetchDetailCached(photoID: Int) async throws -> PinejayPhotoDetail {
        if let cached = detailCache[photoID] { return cached }
        let fetched = try await client.fetchPhotoDetail(id: photoID)
        detailCache[photoID] = fetched
        return fetched
    }

    private func clearPhotosFeed() {
        feedGeneration = UUID()
        currentFeedQuery = []
        photos = []
        totalPhotos = nil
        nextCursor = nil
        photosError = nil
        loadingPhotos = false
        loadingMorePhotos = false
    }

    private func resetBrowseState() {
        navGeneration = UUID()
        folders = []
        activeFolder = nil
        activeDir = ""
        folderChildren = []
        folderStatusOffline = false
        albums = []
        activeAlbum = nil
        trips = []
        activeTrip = nil
        loadingNav = false
        navError = nil
        openError = nil
        clearPhotosFeed()
    }
}
