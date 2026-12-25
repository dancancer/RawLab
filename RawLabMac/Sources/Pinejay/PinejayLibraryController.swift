import AppKit
import Foundation
import Observation
import RawLabKit

enum WorkspaceLibrarySource: String, CaseIterable, Identifiable, Sendable {
    case localFiles
    case pinejay

    var id: String { rawValue }
}

enum PinejayBrowseCategory: String, CaseIterable, Identifiable, Sendable {
    case folders
    case albums
    case trips
    case starred

    var id: String { rawValue }

    var title: String {
        switch self {
        case .folders: return "文件夹"
        case .albums: return "相册"
        case .trips: return "旅行"
        case .starred: return "星标"
        }
    }

    var systemImage: String {
        switch self {
        case .folders: return "folder"
        case .albums: return "rectangle.stack"
        case .trips: return "airplane"
        case .starred: return "star"
        }
    }
}

/// 松鸦图库主控制器：管理连接、按需目录/相册/旅行/星标浏览、分页照片流、
/// 原图下载与取消、快速连点去重、低优先级前后预取与本机编辑保护镜像。
@MainActor
@Observable
final class PinejayLibraryController {
    let connection: PinejayConnectionStore
    let originalCache: PinejayOriginalCache
    let thumbnailCache: PinejayThumbnailCache
    let localEditMirror: PinejayLocalEditMirror
    @ObservationIgnored private(set) var client: PinejayClient!

    // 侧栏来源与分类
    var source: WorkspaceLibrarySource = .localFiles
    var category: PinejayBrowseCategory = .folders

    // 连接状态
    var connecting = false
    var connectionError: String?

    // 文件夹 / 相册 / 旅行目录数据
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

    // 分页照片列表
    var photos: [PinejayPhotoItem] = []
    var totalPhotos: Int?
    var nextCursor: String?
    var loadingPhotos = false
    var loadingMorePhotos = false
    var photosError: String?

    // 原图下载状态
    var downloading: PinejayDownloadProgress?
    var openError: String?
    var cacheStats = PinejayCacheStats(totalBytes: 0, fileCount: 0, protectedBytes: 0, protectedCount: 0)

    @ObservationIgnored var pageSize: Int = 100
    @ObservationIgnored private var currentFeedQuery: [URLQueryItem] = []
    @ObservationIgnored private var feedGeneration = UUID()
    @ObservationIgnored private var navGeneration = UUID()
    @ObservationIgnored private var activeOpenToken = UUID()
    @ObservationIgnored private var activeOpenTask: Task<Void, Never>?
    @ObservationIgnored private var prefetchTask: Task<Void, Never>?
    @ObservationIgnored private var detailCache: [Int: PinejayPhotoDetail] = [:]

    init(
        connection: PinejayConnectionStore? = nil,
        originalCacheDirectory: URL = PinejayOriginalCache.defaultDirectory,
        thumbnailCacheDirectory: URL = PinejayThumbnailCache.defaultDirectory,
        localEditMirrorDirectory: URL = PinejayLocalEditMirror.defaultDirectory,
        urlSession: URLSession = PinejayClient.makeDefaultSession()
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

        let credStore = resolvedConnection
        self.client = PinejayClient(
            session: urlSession,
            credentials: { [weak credStore] in
                // 读取凭据在主隔离区快照，避免跨线程直接读 Observable 状态
                var pair: (URL, String)?
                let semaphore = DispatchSemaphore(value: 0)
                if Thread.isMainThread {
                    MainActor.assumeIsolated {
                        if let store = credStore,
                           let url = store.baseURL,
                           let token = try? store.loadToken(),
                           !token.isEmpty {
                            pair = (url, token)
                        }
                    }
                    return pair
                }
                DispatchQueue.main.async {
                    if let store = credStore,
                       let url = store.baseURL,
                       let token = try? store.loadToken(),
                       !token.isEmpty {
                        pair = (url, token)
                    }
                    semaphore.signal()
                }
                semaphore.wait()
                return pair
            },
            onUnauthorized: { [weak self] in
                Task { @MainActor [weak self] in
                    self?.connection.markSessionExpired()
                }
            }
        )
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
                connectionError = "请输入松鸦密码。"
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

    func disconnect(clearingRemoteSelectionIn model: EditorModel? = nil) {
        cancelActiveDownload()
        cancelPrefetch()
        connection.disconnect()
        connectionError = nil
        detailCache.removeAll()
        resetBrowseState()
        if model?.activeRemotePhoto != nil {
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
        guard category != next || (photos.isEmpty && folders.isEmpty && albums.isEmpty && trips.isEmpty) else { return }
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
        }
    }

    func loadCategory(_ target: PinejayBrowseCategory) async {
        guard connection.isConnected else { return }
        navGeneration = UUID()
        let gen = navGeneration
        navError = nil
        openError = nil
        loadingNav = true

        switch target {
        case .folders:
            activeFolder = nil
            activeDir = ""
            folderChildren = []
            folderStatusOffline = false
            clearPhotosFeed()
            do {
                let list = try await client.fetchFolders()
                guard navGeneration == gen else { return }
                folders = list
                loadingNav = false
                if list.count == 1, let only = list.first {
                    await openFolder(only, dir: "")
                }
            } catch {
                guard navGeneration == gen else { return }
                loadingNav = false
                navError = error.localizedDescription
            }

        case .albums:
            activeAlbum = nil
            clearPhotosFeed()
            do {
                let list = try await client.fetchAlbums()
                guard navGeneration == gen else { return }
                albums = list
                loadingNav = false
            } catch {
                guard navGeneration == gen else { return }
                loadingNav = false
                navError = error.localizedDescription
            }

        case .trips:
            activeTrip = nil
            clearPhotosFeed()
            do {
                let list = try await client.fetchTrips()
                guard navGeneration == gen else { return }
                trips = list
                loadingNav = false
            } catch {
                guard navGeneration == gen else { return }
                loadingNav = false
                navError = error.localizedDescription
            }

        case .starred:
            loadingNav = false
            await startPhotosFeed(queryItems: [URLQueryItem(name: "starred", value: "true")])
        }
    }

    func openFolder(_ folder: PinejayFolder, dir: String) async {
        navGeneration = UUID()
        let gen = navGeneration
        activeFolder = folder
        activeDir = dir
        folderChildren = []
        folderStatusOffline = folder.isOffline
        navError = nil
        openError = nil
        loadingNav = true
        clearPhotosFeed()

        do {
            let childrenResp = try await client.fetchFolderChildren(folderID: folder.id, dir: dir)
            guard navGeneration == gen else { return }
            folderChildren = childrenResp.children
            folderStatusOffline = childrenResp.isOffline || folder.isOffline
            loadingNav = false
            if childrenResp.directPhotos > 0 {
                await startPhotosFeed(queryItems: [
                    URLQueryItem(name: "folder_id", value: String(folder.id)),
                    URLQueryItem(name: "dir", value: dir),
                    URLQueryItem(name: "include_subfolders", value: "false"),
                    URLQueryItem(name: "sort", value: "name")
                ])
            } else {
                totalPhotos = 0
            }
        } catch {
            guard navGeneration == gen else { return }
            loadingNav = false
            navError = error.localizedDescription
        }
    }

    func goUpFolder() async {
        guard let folder = activeFolder else { return }
        if !activeDir.isEmpty {
            let parts = activeDir.split(separator: "/")
            let parent = parts.dropLast().joined(separator: "/")
            await openFolder(folder, dir: parent)
        } else if folders.count > 1 {
            activeFolder = nil
            activeDir = ""
            folderChildren = []
            folderStatusOffline = false
            clearPhotosFeed()
        }
    }

    var canGoUpFolder: Bool {
        guard activeFolder != nil else { return false }
        return !activeDir.isEmpty || folders.count > 1
    }

    func openAlbum(_ album: PinejayAlbum) async {
        activeAlbum = album
        openError = nil
        await startPhotosFeed(queryItems: [
            URLQueryItem(name: "album_id", value: String(album.id)),
            URLQueryItem(name: "sort", value: "album")
        ])
    }

    func openTrip(_ trip: PinejayTrip) async {
        activeTrip = trip
        openError = nil
        await startPhotosFeed(queryItems: [
            URLQueryItem(name: "date_from", value: trip.from),
            URLQueryItem(name: "date_to", value: trip.to),
            URLQueryItem(name: "sort", value: "oldest")
        ])
    }

    // MARK: - 分页加载（只拉可见页，滚到底部再取下一页）

    func startPhotosFeed(queryItems: [URLQueryItem]) async {
        feedGeneration = UUID()
        let gen = feedGeneration
        currentFeedQuery = queryItems
        photos = []
        totalPhotos = nil
        nextCursor = nil
        photosError = nil
        loadingPhotos = true
        loadingMorePhotos = false

        do {
            let page = try await client.fetchPhotos(queryItems: queryItems, cursor: nil, limit: pageSize)
            guard feedGeneration == gen else { return }
            photos = page.photos
            totalPhotos = page.total ?? page.photos.count
            nextCursor = page.nextCursor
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

    // MARK: - 点开照片、连点取消旧下载、前后预取、左右翻页

    func openPhoto(_ item: PinejayPhotoItem, in model: EditorModel) {
        guard !model.exporting, !model.isAgentTakeoverLocked else { return }
        cancelActiveDownload()
        cancelPrefetch()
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
            do {
                let detail: PinejayPhotoDetail
                if let cached = self.detailCache[item.id] {
                    detail = cached
                } else {
                    detail = try await self.client.fetchPhotoDetail(id: item.id)
                    self.detailCache[item.id] = detail
                }
                guard self.activeOpenToken == token, !Task.isCancelled else { return }
                guard detail.available else { throw PinejayAPIError.folderOffline }
                guard let targetFile = detail.preferredFile() else { throw PinejayAPIError.noSupportedFile }

                let fp = (targetFile.fingerprint?.isEmpty == false ? targetFile.fingerprint! : "file_\(targetFile.id)").lowercased()
                let isAlreadyCached = await self.originalCache.cachedURLIfPresent(
                    libraryID: libraryID,
                    fingerprint: fp,
                    fileName: targetFile.name
                ) != nil

                if !isAlreadyCached {
                    self.downloading = PinejayDownloadProgress(
                        photoID: item.id,
                        fileName: targetFile.name,
                        receivedBytes: 0,
                        totalBytes: targetFile.size
                    )
                }

                let cacheURL = try await self.originalCache.ensureCached(
                    libraryID: libraryID,
                    file: targetFile,
                    client: self.client,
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

                guard self.activeOpenToken == token, !Task.isCancelled else { return }
                self.downloading = nil

                // 若系统清理了缓存导致重新下载，按指纹接回本机已保存的编辑参数
                if let editStore = model.editStore {
                    self.localEditMirror.reconnectLocalEditIfNeeded(
                        libraryID: libraryID,
                        fingerprint: fp,
                        cacheURL: cacheURL,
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
                    fingerprint: fp,
                    downloadURL: targetFile.downloadURL,
                    cacheURL: cacheURL
                )
                await self.originalCache.setActive(libraryID: libraryID, fingerprint: fp)
                model.openPinejayPhoto(activePhoto)
                await self.refreshCacheStats()
                self.scheduleAdjacentPrefetch(aroundPhotoID: item.id)
            } catch is CancellationError {
                if self.activeOpenToken == token {
                    self.downloading = nil
                }
            } catch {
                if self.activeOpenToken == token {
                    self.downloading = nil
                    self.openError = error.localizedDescription
                }
            }
        }
    }

    func cancelActiveDownload() {
        activeOpenToken = UUID()
        activeOpenTask?.cancel()
        activeOpenTask = nil
        downloading = nil
    }

    func cancelPrefetch() {
        prefetchTask?.cancel()
        prefetchTask = nil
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
            await self.refreshCacheStats()
        }
    }

    /// 供 `EditorModel` 在本机编辑落盘成功后回调：把该指纹的编辑镜像保存到 Application Support，
    /// 保证缓存淘汰保护与系统清缓存后的自动接回。
    func handleLocalEditCommitted(_ record: MacPhotoEditRecord, activePhoto: ActivePinejayPhoto) {
        let modified = MacPhotoPreviewPlan.isEdited(record)
        localEditMirror.save(modified ? record.state : nil, libraryID: activePhoto.libraryID, fingerprint: activePhoto.fingerprint)
        Task { await refreshCacheStats() }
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
