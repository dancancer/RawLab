import AppKit
import Foundation
import Observation
import RawLabKit

/// “从松鸦找修过的参考”面板与参考对照下载控制器。
/// - 管理三种来源（画面相似 / 同一个人 / 同一次旅行）的可用性、查询、分页与多人物合并排序；
/// - 换照片或关闭面板时立即取消所有未完成请求；
/// - 下载修好的参考成片并放进松鸦原图同一套缓存目录与容量上限。
@MainActor
@Observable
final class PinejayReferenceController {
    enum TabAvailability: Equatable, Sendable {
        case available
        case unavailable(String)

        var isAvailable: Bool {
            if case .available = self { return true }
            return false
        }

        var disabledReason: String? {
            if case .unavailable(let reason) = self { return reason }
            return nil
        }
    }

    var isOpen = false
    var sourcePhotoID: Int?
    var sourceLibraryID: String?
    var selectedTab: PinejayReferenceTab = .similar
    var tabAvailability: [PinejayReferenceTab: TabAvailability] = [
        .similar: .available,
        .samePerson: .available,
        .sameTrip: .available
    ]
    var items: [PinejayPhotoItem] = []
    var loadingContext = false
    var loadingList = false
    var loadingMore = false
    var listError: String?
    var hasMore = false
    var activeTripTitle: String?
    var activePeopleCount = 0

    var downloadingReferencePhotoID: Int?
    var referenceDownloadError: String?
    var noRenderPhotoIDs: Set<Int> = []

    @ObservationIgnored weak var library: PinejayLibraryController?
    @ObservationIgnored var pageSize = 30
    @ObservationIgnored private var activePeopleIDs: [Int] = []
    @ObservationIgnored private var activeTrip: PinejayTrip?
    @ObservationIgnored private var nextCursor: String?
    @ObservationIgnored private var personCursors: [Int: String?] = [:]
    @ObservationIgnored private var personFetchedItems: [Int: [PinejayPhotoItem]] = [:]

    @ObservationIgnored private var contextGeneration = UUID()
    @ObservationIgnored private var listGeneration = UUID()
    @ObservationIgnored private var downloadGeneration = UUID()
    @ObservationIgnored private var contextTask: Task<Void, Never>?
    @ObservationIgnored private var listTask: Task<Void, Never>?
    @ObservationIgnored private var loadMoreTask: Task<Void, Never>?
    @ObservationIgnored private var downloadTask: Task<Void, Never>?

    func availability(for tab: PinejayReferenceTab) -> TabAvailability {
        tabAvailability[tab] ?? .available
    }

    var allTabsUnavailable: Bool {
        PinejayReferenceTab.allCases.allSatisfy { !availability(for: $0).isAvailable }
    }

    func canSelectItem(_ item: PinejayPhotoItem) -> Bool {
        item.hasUploadedEditedRender && !noRenderPhotoIDs.contains(item.id)
    }

    // MARK: - 生命周期与取消

    func open(for activePhoto: ActivePinejayPhoto) {
        guard let library, library.connection.isConnected else { return }
        isOpen = true
        sourcePhotoID = activePhoto.photoID
        sourceLibraryID = activePhoto.libraryID
        referenceDownloadError = nil
        noRenderPhotoIDs = []
        cancelAllInFlightRequests()

        let gen = UUID()
        contextGeneration = gen
        loadingContext = true
        listError = nil
        items = []
        hasMore = false

        contextTask = Task { @MainActor [weak self] in
            guard let self else { return }
            await self.prepareContextAndLoadInitialTab(activePhoto: activePhoto, generation: gen)
        }
    }

    /// 关闭面板时取消未做完的请求（不清除已经摆在画布旁边的参考图）。
    func close() {
        isOpen = false
        cancelAllInFlightRequests()
    }

    /// 切换照片或断开连接时取消全部未完成请求并重置面板上下文。
    func handleSourcePhotoChanged() {
        isOpen = false
        cancelAllInFlightRequests()
        sourcePhotoID = nil
        sourceLibraryID = nil
        activePeopleIDs = []
        activePeopleCount = 0
        activeTrip = nil
        activeTripTitle = nil
        items = []
        hasMore = false
        nextCursor = nil
        personCursors = [:]
        personFetchedItems = [:]
        listError = nil
        referenceDownloadError = nil
        noRenderPhotoIDs = []
    }

    func cancelAllInFlightRequests() {
        contextGeneration = UUID()
        listGeneration = UUID()
        downloadGeneration = UUID()
        contextTask?.cancel()
        contextTask = nil
        listTask?.cancel()
        listTask = nil
        loadMoreTask?.cancel()
        loadMoreTask = nil
        downloadTask?.cancel()
        downloadTask = nil
        loadingContext = false
        loadingList = false
        loadingMore = false
        downloadingReferencePhotoID = nil
    }

    // MARK: - 准备三个来源的上下文

    private func prepareContextAndLoadInitialTab(activePhoto: ActivePinejayPhoto, generation: UUID) async {
        guard let library else { return }
        let client = library.client
        let libID = activePhoto.libraryID

        async let detailTask: PinejayPhotoDetail? = try? await client.fetchPhotoDetail(
            id: activePhoto.photoID,
            expectedLibraryID: libID
        )
        async let libraryInfoTask: PinejayLibraryInfo? = try? await client.fetchCurrentLibrary(
            expectedLibraryID: libID
        )
        async let tripsTask: [PinejayTrip]? = try? await client.fetchTrips()

        let detail = await detailTask
        let libInfo = await libraryInfoTask
        let trips = await tripsTask

        guard contextGeneration == generation, !Task.isCancelled else { return }
        loadingContext = false

        // 1. 画面相似：看 library.features.semantic_search
        let semanticState = libInfo?.features?.semanticSearch
        if let semanticState, semanticState != "ready" {
            let reason = semanticState == "preparing"
                ? L10n.text("松鸦正在准备“用一句话找图”，请稍后再试。")
                : L10n.text("请在松鸦设置里开启“用一句话找图”。")
            tabAvailability[.similar] = .unavailable(reason)
        } else {
            tabAvailability[.similar] = .available
        }

        // 2. 同一个人：看 detail.people
        var seenPerson = Set<Int>()
        let peopleIDs = (detail?.people ?? []).compactMap { person -> Int? in
            seenPerson.insert(person.id).inserted ? person.id : nil
        }
        activePeopleIDs = peopleIDs
        activePeopleCount = peopleIDs.count
        if peopleIDs.isEmpty {
            tabAvailability[.samePerson] = .unavailable(L10n.text("这张照片里没有识别到人物。"))
        } else {
            tabAvailability[.samePerson] = .available
        }

        // 3. 同一次旅行：用当前照片拍摄日期匹配 GET /trips
        let matchedTrip = Self.matchTrip(takenAt: detail?.taken?.at, in: trips ?? [])
        activeTrip = matchedTrip
        activeTripTitle = matchedTrip?.title
        if matchedTrip == nil {
            tabAvailability[.sameTrip] = .unavailable(L10n.text("这张照片不在任何旅行里。"))
        } else {
            tabAvailability[.sameTrip] = .available
        }

        // 若当前选中项不可用，自动切到第一个可用项
        if !availability(for: selectedTab).isAvailable,
           let firstAvailable = PinejayReferenceTab.allCases.first(where: { availability(for: $0).isAvailable }) {
            selectedTab = firstAvailable
        }

        if availability(for: selectedTab).isAvailable {
            startLoadingSelectedTab()
        } else {
            items = []
            hasMore = false
            listError = nil
        }
    }

    static func matchTrip(takenAt: String?, in trips: [PinejayTrip]) -> PinejayTrip? {
        guard let takenAt, takenAt.count >= 10 else { return nil }
        let day = String(takenAt.prefix(10))
        return trips.first { $0.from <= day && day <= $0.to }
    }

    // MARK: - 切换来源与分页加载

    func selectTab(_ tab: PinejayReferenceTab) {
        guard availability(for: tab).isAvailable else { return }
        if selectedTab == tab && (!items.isEmpty || loadingList) { return }
        selectedTab = tab
        startLoadingSelectedTab()
    }

    func reloadCurrentTab() {
        guard availability(for: selectedTab).isAvailable else { return }
        startLoadingSelectedTab()
    }

    private func startLoadingSelectedTab() {
        listTask?.cancel()
        loadMoreTask?.cancel()
        listTask = nil
        loadMoreTask = nil
        let gen = UUID()
        listGeneration = gen
        loadingList = true
        loadingMore = false
        listError = nil
        items = []
        hasMore = false
        nextCursor = nil
        personCursors = [:]
        personFetchedItems = [:]

        let tab = selectedTab
        listTask = Task { @MainActor [weak self] in
            guard let self else { return }
            await self.fetchFirstPage(tab: tab, generation: gen)
        }
    }

    private func fetchFirstPage(tab: PinejayReferenceTab, generation: UUID) async {
        guard let library, let currentPhotoID = sourcePhotoID else {
            loadingList = false
            return
        }
        do {
            switch tab {
            case .similar:
                let page = try await library.client.fetchPhotos(
                    queryItems: [
                        URLQueryItem(name: "edited", value: "true"),
                        URLQueryItem(name: "similar_to", value: String(currentPhotoID))
                    ],
                    cursor: nil,
                    limit: pageSize
                )
                guard listGeneration == generation, !Task.isCancelled else { return }
                items = page.photos.filter { $0.id != currentPhotoID }
                nextCursor = page.nextCursor
                hasMore = page.nextCursor != nil
                loadingList = false

            case .samePerson:
                try await fetchPeoplePages(
                    personIDs: activePeopleIDs,
                    currentPhotoID: currentPhotoID,
                    isFirstPage: true,
                    generation: generation
                )
                guard listGeneration == generation, !Task.isCancelled else { return }
                loadingList = false

            case .sameTrip:
                guard let trip = activeTrip else {
                    loadingList = false
                    return
                }
                let page = try await library.client.fetchPhotos(
                    queryItems: [
                        URLQueryItem(name: "edited", value: "true"),
                        URLQueryItem(name: "date_from", value: trip.from),
                        URLQueryItem(name: "date_to", value: trip.to)
                    ],
                    cursor: nil,
                    limit: pageSize
                )
                guard listGeneration == generation, !Task.isCancelled else { return }
                items = page.photos.filter { $0.id != currentPhotoID }
                nextCursor = page.nextCursor
                hasMore = page.nextCursor != nil
                loadingList = false
            }
        } catch is CancellationError {
            if listGeneration == generation { loadingList = false }
        } catch PinejayAPIError.semanticUnavailable(let reason) where tab == .similar {
            guard listGeneration == generation else { return }
            loadingList = false
            let text = reason == "preparing"
                ? L10n.text("松鸦正在准备“用一句话找图”，请稍后再试。")
                : L10n.text("请在松鸦设置里开启“用一句话找图”。")
            tabAvailability[.similar] = .unavailable(text)
            if let fallback = PinejayReferenceTab.allCases.first(where: { $0 != .similar && availability(for: $0).isAvailable }) {
                selectedTab = fallback
                startLoadingSelectedTab()
            } else {
                items = []
                hasMore = false
            }
        } catch PinejayAPIError.photoNotReady where tab == .similar {
            guard listGeneration == generation else { return }
            loadingList = false
            tabAvailability[.similar] = .unavailable(L10n.text("松鸦还没有分析完这张照片，请稍后再试。"))
            if let fallback = PinejayReferenceTab.allCases.first(where: { $0 != .similar && availability(for: $0).isAvailable }) {
                selectedTab = fallback
                startLoadingSelectedTab()
            } else {
                items = []
                hasMore = false
            }
        } catch {
            guard listGeneration == generation else { return }
            loadingList = false
            listError = error.localizedDescription
        }
    }

    func loadMoreIfNeeded(currentIndex: Int) {
        guard !loadingContext, !loadingList, !loadingMore, hasMore else { return }
        guard currentIndex >= max(0, items.count - 6) else { return }
        loadNextPage()
    }

    func loadNextPage() {
        guard !loadingContext, !loadingList, !loadingMore, hasMore else { return }
        let gen = listGeneration
        let tab = selectedTab
        loadingMore = true
        loadMoreTask = Task { @MainActor [weak self] in
            guard let self else { return }
            await self.fetchNextPage(tab: tab, generation: gen)
        }
    }

    private func fetchNextPage(tab: PinejayReferenceTab, generation: UUID) async {
        guard let library, let currentPhotoID = sourcePhotoID else {
            loadingMore = false
            return
        }
        do {
            switch tab {
            case .similar:
                guard let cursor = nextCursor else {
                    loadingMore = false
                    hasMore = false
                    return
                }
                let page = try await library.client.fetchPhotos(
                    queryItems: [
                        URLQueryItem(name: "edited", value: "true"),
                        URLQueryItem(name: "similar_to", value: String(currentPhotoID))
                    ],
                    cursor: cursor,
                    limit: pageSize
                )
                guard listGeneration == generation, !Task.isCancelled else { return }
                let existing = Set(items.map(\.id))
                items.append(contentsOf: page.photos.filter { $0.id != currentPhotoID && !existing.contains($0.id) })
                nextCursor = page.nextCursor
                hasMore = page.nextCursor != nil
                loadingMore = false

            case .samePerson:
                let remaining = activePeopleIDs.filter { personCursors[$0] ?? nil != nil }
                guard !remaining.isEmpty else {
                    loadingMore = false
                    hasMore = false
                    return
                }
                try await fetchPeoplePages(
                    personIDs: remaining,
                    currentPhotoID: currentPhotoID,
                    isFirstPage: false,
                    generation: generation
                )
                guard listGeneration == generation, !Task.isCancelled else { return }
                loadingMore = false

            case .sameTrip:
                guard let trip = activeTrip, let cursor = nextCursor else {
                    loadingMore = false
                    hasMore = false
                    return
                }
                let page = try await library.client.fetchPhotos(
                    queryItems: [
                        URLQueryItem(name: "edited", value: "true"),
                        URLQueryItem(name: "date_from", value: trip.from),
                        URLQueryItem(name: "date_to", value: trip.to)
                    ],
                    cursor: cursor,
                    limit: pageSize
                )
                guard listGeneration == generation, !Task.isCancelled else { return }
                let existing = Set(items.map(\.id))
                items.append(contentsOf: page.photos.filter { $0.id != currentPhotoID && !existing.contains($0.id) })
                nextCursor = page.nextCursor
                hasMore = page.nextCursor != nil
                loadingMore = false
            }
        } catch is CancellationError {
            if listGeneration == generation { loadingMore = false }
        } catch {
            guard listGeneration == generation else { return }
            loadingMore = false
            listError = error.localizedDescription
        }
    }

    private func fetchPeoplePages(
        personIDs: [Int],
        currentPhotoID: Int,
        isFirstPage: Bool,
        generation: UUID
    ) async throws {
        guard let library else { return }
        let client = library.client
        let limit = pageSize
        let cursorsSnapshot = personCursors

        let fetched = try await withThrowingTaskGroup(of: (Int, PinejayPhotosPage).self) { group in
            for pid in personIDs {
                let cursor: String? = isFirstPage ? nil : (cursorsSnapshot[pid] ?? nil)
                group.addTask {
                    let page = try await client.fetchPhotos(
                        queryItems: [
                            URLQueryItem(name: "edited", value: "true"),
                            URLQueryItem(name: "person_id", value: String(pid))
                        ],
                        cursor: cursor,
                        limit: limit
                    )
                    return (pid, page)
                }
            }
            var out: [(Int, PinejayPhotosPage)] = []
            for try await pair in group {
                out.append(pair)
            }
            return out
        }

        guard listGeneration == generation, !Task.isCancelled else { return }
        for (pid, page) in fetched {
            personCursors[pid] = page.nextCursor
            if isFirstPage {
                personFetchedItems[pid] = page.photos
            } else {
                var list = personFetchedItems[pid] ?? []
                list.append(contentsOf: page.photos)
                personFetchedItems[pid] = list
            }
        }

        items = Self.mergePersonPhotos(personFetchedItems.values.flatMap { $0 }, excludingPhotoID: currentPhotoID)
        hasMore = activePeopleIDs.contains { (personCursors[$0] ?? nil) != nil }
    }

    static func mergePersonPhotos(_ all: [PinejayPhotoItem], excludingPhotoID: Int) -> [PinejayPhotoItem] {
        var uniqueByID: [Int: PinejayPhotoItem] = [:]
        for item in all where item.id != excludingPhotoID {
            if let existing = uniqueByID[item.id] {
                if !existing.hasUploadedEditedRender && item.hasUploadedEditedRender {
                    uniqueByID[item.id] = item
                }
            } else {
                uniqueByID[item.id] = item
            }
        }
        return uniqueByID.values.sorted { lhs, rhs in
            let lDate = lhs.taken?.at ?? ""
            let rDate = rhs.taken?.at ?? ""
            if lDate != rDate { return lDate > rDate }
            return lhs.id > rhs.id
        }
    }

    // MARK: - 下载修好的参考图并进入现有参考对照

    func selectReferenceItem(
        _ item: PinejayPhotoItem,
        in model: EditorModel,
        onPinned: @escaping @MainActor (ReferenceSourceKind) -> Void
    ) {
        guard canSelectItem(item) else { return }
        guard let library,
              library.connection.isConnected,
              model.activeRemotePhoto != nil,
              model.geometryDraft == nil else { return }

        downloadTask?.cancel()
        let gen = UUID()
        downloadGeneration = gen
        downloadingReferencePhotoID = item.id
        referenceDownloadError = nil
        let libraryID = library.connection.libraryID
        let expectedSourceRevision = model.sourceRevision

        downloadTask = Task { @MainActor [weak self, weak model] in
            guard let self, let model else { return }
            await self.performDownloadAndPinReference(
                item: item,
                libraryID: libraryID,
                expectedSourceRevision: expectedSourceRevision,
                generation: gen,
                in: model,
                onPinned: onPinned
            )
        }
    }

    private func performDownloadAndPinReference(
        item: PinejayPhotoItem,
        libraryID: String,
        expectedSourceRevision: UUID,
        generation: UUID,
        in model: EditorModel,
        onPinned: @escaping @MainActor (ReferenceSourceKind) -> Void
    ) async {
        guard let library else { return }
        do {
            let detail = try await library.client.fetchPhotoDetail(id: item.id, expectedLibraryID: libraryID)
            guard downloadGeneration == generation,
                  !Task.isCancelled,
                  model.sourceRevision == expectedSourceRevision else { return }

            guard let render = detail.render else {
                noRenderPhotoIDs.insert(item.id)
                downloadingReferencePhotoID = nil
                referenceDownloadError = L10n.text("这张参考照片修好的图还没传上来。")
                return
            }
            guard let preferred = detail.preferredFile() else {
                throw PinejayAPIError.noSupportedFile
            }

            let downloadPath: String
            let acceptHeader: String?
            if render.full, let fullURL = render.downloadURL, !fullURL.isEmpty {
                downloadPath = fullURL
                acceptHeader = nil
            } else if render.full {
                downloadPath = "/api/v1/files/\(preferred.id)/edited"
                acceptHeader = nil
            } else if let previewURL = detail.previewURL, previewURL.contains("view=edited") {
                downloadPath = previewURL
                acceptHeader = "image/jpeg"
            } else {
                downloadPath = "/api/v1/photos/\(item.id)/preview?view=edited"
                acceptHeader = "image/jpeg"
            }

            let cacheKey = Self.referenceCacheKey(
                photoID: item.id,
                fileID: preferred.id,
                fingerprint: preferred.fingerprint,
                render: render,
                downloadPath: downloadPath
            )

            let cachedURL = try await library.originalCache.ensureReferenceRenderCached(
                libraryID: libraryID,
                cacheKey: cacheKey,
                downloadPath: downloadPath,
                acceptHeader: acceptHeader,
                expectedSize: render.size ?? 0,
                client: library.client
            )

            guard downloadGeneration == generation,
                  !Task.isCancelled,
                  model.sourceRevision == expectedSourceRevision else { return }

            await library.originalCache.setActiveReference(libraryID: libraryID, cacheKey: cacheKey)
            await library.refreshCacheStats()

            let context = PinejayReferenceContext(
                libraryID: libraryID,
                photoID: item.id,
                fileID: preferred.id,
                fileName: preferred.name,
                isRaw: preferred.kind.lowercased() == "raw",
                takenDate: detail.taken?.at.flatMap { $0.count >= 10 ? String($0.prefix(10)) : $0 } ?? item.takenDateString,
                cachedURL: cachedURL,
                cacheKey: cacheKey,
                fingerprint: preferred.fingerprint?.lowercased(),
                renderVersion: render.version,
                isFullRender: render.full
            )

            downloadingReferencePhotoID = nil
            model.pinPinejayReference(context)
            onPinned(.externalImage(cachedURL))
        } catch is CancellationError {
            if downloadGeneration == generation {
                downloadingReferencePhotoID = nil
            }
        } catch {
            if downloadGeneration == generation {
                downloadingReferencePhotoID = nil
                referenceDownloadError = error.localizedDescription
            }
        }
    }

    static func referenceCacheKey(
        photoID: Int,
        fileID: Int,
        fingerprint: String?,
        render: PinejayPhotoRender,
        downloadPath: String
    ) -> String {
        let base = (fingerprint?.isEmpty == false ? fingerprint!.lowercased() : "p\(photoID)_f\(fileID)")
        let tier = render.full ? "full" : "prev"
        let versionTag = "v\(render.version)"
        if let queryStart = downloadPath.range(of: "v=") {
            let tail = downloadPath[queryStart.upperBound...]
            let token = tail.split(separator: "&").first.map(String.init) ?? ""
            if !token.isEmpty {
                return "\(base)_\(versionTag)_\(tier)_\(token)"
            }
        }
        return "\(base)_\(versionTag)_\(tier)"
    }

    // MARK: - 拉取参考照片编辑参数以供借用

    func loadBorrowPlan(
        for reference: PinejayReferenceContext,
        in model: EditorModel
    ) async throws -> PinejayReferenceBorrowPlan {
        guard let library, library.connection.isConnected else {
            throw PinejayAPIError.unauthorized
        }
        let editResp = try await library.client.fetchFileEdit(
            fileID: reference.fileID,
            expectedLibraryID: reference.libraryID
        )
        return try PinejayReferenceBorrow.buildPlan(
            reference: reference,
            editResponse: editResp,
            availableLooks: model.availableAdjustmentLooks,
            analogAvailable: model.adjustmentAnalogAvailable,
            defaultCaptureSharpening: model.configuredCaptureSharpeningDefault
        )
    }
}
