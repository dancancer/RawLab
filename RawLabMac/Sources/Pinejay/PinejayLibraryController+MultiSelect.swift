import Foundation
import RawLabKit

extension PinejayLibraryController {

    // MARK: - 选片模式多选状态

    var selectedPhotoItems: [PinejayPhotoItem] {
        photoSelection.selection.compactMap { selectedPhotoItemsByID[$0] }
    }

    var selectedPhotoCount: Int {
        photoSelection.count
    }

    func isPhotoSelected(_ photoID: Int) -> Bool {
        photoSelection.includes(photoID)
    }

    /// 选片网格单击/Shift 区间/双击处理：返回 `true` 表示双击打开，`false` 表示仅更新多选。
    @discardableResult
    func activatePhotoSelection(_ item: PinejayPhotoItem, extending: Bool, mouseClickCount: Int?) -> Bool {
        let ordered = photos.map(\.id)
        for candidate in photos {
            if selectedPhotoItemsByID[candidate.id] != nil || candidate.id == item.id {
                selectedPhotoItemsByID[candidate.id] = candidate
            }
        }
        let opened = photoSelection.activate(item.id, in: ordered, extending: extending, mouseClickCount: mouseClickCount)
        if !opened {
            for candidate in photos where photoSelection.includes(candidate.id) {
                selectedPhotoItemsByID[candidate.id] = candidate
            }
            let alive = Set(photoSelection.selection)
            selectedPhotoItemsByID = selectedPhotoItemsByID.filter { alive.contains($0.key) }
        }
        return opened
    }

    func removePhotoSelection(_ ids: [Int]) {
        guard !ids.isEmpty else { return }
        photoSelection.remove(ids)
        for id in ids { selectedPhotoItemsByID.removeValue(forKey: id) }
    }

    func clearPhotoSelection() {
        photoSelection.clear()
        selectedPhotoItemsByID.removeAll()
    }

    /// 切换文件夹/相册/旅行/分类时清除区间锚点与双击快照，保留跨位置已选照片。
    func resetPhotoSelectionAnchors() {
        photoSelection.resetNavigationAnchors()
    }

    /// 计算右键菜单作用目标：在选片模式大网格中点在已选中照片上且多选 > 1 张时作用于全部选中的，否则只作用于当前这一张。
    func batchTargets(for clicked: PinejayPhotoItem, inGrid: Bool) -> [PinejayPhotoItem] {
        if inGrid && isPhotoSelected(clicked.id) && selectedPhotoCount > 1 {
            let selected = selectedPhotoItems
            if !selected.isEmpty { return selected }
        }
        return [clicked]
    }

    // MARK: - 缓存保护同步、只读查询与从集合打开松鸦照片

    func readOnlyReason(forPath path: String) -> String? {
        let resolved = URL(fileURLWithPath: path).resolvingSymlinksInPath().standardizedFileURL.path
        if let active = attachedModel?.activeRemotePhoto {
            let activeCanon = active.cacheURL.resolvingSymlinksInPath().standardizedFileURL.path
            let activeStd = active.cacheURL.standardizedFileURL.path
            if (activeCanon == resolved || activeStd == path),
               let reason = attachedModel?.remoteReadOnlyReason {
                return reason
            }
        }
        guard let entry = pathRegistry.lookup(path: path) else { return nil }
        return syncStore.readOnlyReason(libraryID: entry.libraryID, fingerprint: entry.fingerprint)
    }

    func displayFileNameForCachedURL(_ url: URL) -> String? {
        let canonical = url.resolvingSymlinksInPath().standardizedFileURL.path
        let standardized = url.standardizedFileURL.path
        return cachedFileNamesByPath[canonical] ?? cachedFileNamesByPath[standardized]
    }

    func recordCachedDisplayName(_ fileName: String, for url: URL) {
        let canonical = url.resolvingSymlinksInPath().standardizedFileURL.path
        let standardized = url.standardizedFileURL.path
        cachedFileNamesByPath[canonical] = fileName
        cachedFileNamesByPath[standardized] = fileName
    }

    /// 将当前选片集合与未完成批量任务中的松鸦原图同步到 `PinejayOriginalCache` 的独立保护集合。
    func syncBatchCacheProtection() {
        guard let model = attachedModel else { return }
        let collectionItems = remoteCacheKeys(for: model.batchSelectionPhotos.values.map(\.url), in: model)
        let jobItems: [(libraryID: String, fingerprint: String)]
        if let batch = model.batch, model.collectionExportBlockedByTask {
            jobItems = remoteCacheKeys(for: batch.job.items.map(\.input), in: model)
        } else {
            jobItems = []
        }
        let shouldClearTransfer = batchPreparation == nil && model.adjustmentSheet == nil
        if shouldClearTransfer {
            pendingBatchTransferProtectedItems = []
        }
        let cache = originalCache
        Task {
            await cache.setCollectionProtection(collectionItems)
            await cache.setBatchJobProtection(jobItems)
            if shouldClearTransfer {
                await cache.clearBatchTransferProtection()
            }
            await self.refreshCacheStats()
        }
    }

    private func remoteCacheKeys(for urls: [URL], in model: EditorModel) -> [(libraryID: String, fingerprint: String)] {
        var result: [(libraryID: String, fingerprint: String)] = []
        var seen = Set<String>()
        for url in urls {
            if let remote = model.remotePhoto(for: url) {
                let key = "\(remote.libraryID)|\(remote.fingerprint.lowercased())"
                if seen.insert(key).inserted {
                    result.append((remote.libraryID, remote.fingerprint))
                }
            } else if let entry = pathRegistry.lookup(path: url.path) {
                let key = "\(entry.libraryID)|\(entry.fingerprint.lowercased())"
                if seen.insert(key).inserted {
                    result.append((entry.libraryID, entry.fingerprint))
                }
            }
        }
        return result
    }

    /// 从选片集合打开一张松鸦照片：保留松鸦上下文、同步提示、只读锁定与左右翻页能力。
    func openCollectionRemotePhoto(_ remote: ActivePinejayPhoto, in model: EditorModel) {
        attach(to: model)
        if let prev = model.activeRemotePhoto,
           prev.libraryID != remote.libraryID || prev.fingerprint != remote.fingerprint {
            syncCoordinator.flushDebounce(for: prev.libraryID, fingerprint: prev.fingerprint)
        }
        cancelActiveDownload()
        cancelPrefetch(exceptPhotoID: remote.photoID)
        cancelBatchPreparation()
        renderUploader.yieldToForeground()
        openError = nil

        let readOnly = syncStore.readOnlyReason(libraryID: remote.libraryID, fingerprint: remote.fingerprint)
        model.remoteReadOnlyReason = readOnly
        pendingPreviousPrompt = nil
        autoRecipePrompt = nil
        remoteSnapshots = []
        if let readOnly {
            noticeBanner = PinejaySyncNoticeBanner(
                fingerprint: remote.fingerprint,
                kind: .readOnlyUnsupported,
                message: readOnly
            )
        } else if noticeBanner?.fingerprint != remote.fingerprint {
            noticeBanner = nil
        }

        recordCachedDisplayName(remote.fileName, for: remote.cacheURL)
        pathRegistry.register(
            url: remote.cacheURL,
            libraryID: remote.libraryID,
            fingerprint: remote.fingerprint,
            photoID: remote.photoID
        )
        pathRegistry.setActive(
            libraryID: remote.libraryID,
            fingerprint: remote.fingerprint,
            photoID: remote.photoID
        )
        Task { await originalCache.setActive(libraryID: remote.libraryID, fingerprint: remote.fingerprint) }
        model.openPinejayPhoto(remote)
        if connection.isConnected && connection.libraryID == remote.libraryID {
            scheduleAdjacentPrefetch(aroundPhotoID: remote.photoID)
            refreshSyncFooter()
        }
    }

    // MARK: - 统一“备好这几张”管线

    func cancelBatchPreparation() {
        batchPreparationToken = UUID()
        batchPreparationCancelHandler?()
        batchPreparationCancelHandler = nil
        batchPreparationTask?.cancel()
        batchPreparationTask = nil
        batchPreparation = nil
        if attachedModel?.adjustmentSheet == nil {
            pendingBatchTransferProtectedItems = []
            let cache = originalCache
            Task {
                await cache.clearBatchTransferProtection()
                await self.refreshCacheStats()
            }
        }
    }

    func runBatchAction(
        _ action: PinejayBatchAction,
        on items: [PinejayPhotoItem],
        in model: EditorModel,
        onCollectionReady: @escaping ([URL], [Int]) -> Void = { _, _ in }
    ) {
        guard !items.isEmpty, !model.exporting, !model.isAgentTakeoverLocked else { return }
        attach(to: model)
        cancelBatchPreparation()
        let token = UUID()
        batchPreparationToken = token
        batchPreparationTask = Task { @MainActor [weak self, weak model] in
            guard let self, let model else { return }
            let result = await self.performBatchPreparation(items, action: action, token: token, in: model)
            guard self.batchPreparationToken == token else { return }
            self.batchPreparationTask = nil
            if result.cancelled { return }
            if let abortReason = result.abortReason {
                self.openError = abortReason
                return
            }
            self.openError = result.skipped.isEmpty
                ? nil
                : Self.formatSkippedSummary(skipped: result.skipped, allSkipped: result.prepared.isEmpty)
            guard !result.prepared.isEmpty else {
                self.pendingBatchTransferProtectedItems = []
                await self.originalCache.clearBatchTransferProtection()
                return
            }
            let urls = result.prepared.map(\.activePhoto.cacheURL)
            let photoIDs = result.prepared.map(\.item.id)
            switch action {
            case .paste:
                model.requestPasteAdjustments(to: urls)
                if model.adjustmentSheet == nil { self.syncBatchCacheProtection() }
            case .applyCurrentSettings:
                model.confirmApplySettings(to: urls)
                if model.adjustmentSheet == nil { self.syncBatchCacheProtection() }
            case .addToCollection:
                onCollectionReady(urls, photoIDs)
                self.syncBatchCacheProtection()
            }
        }
    }

    /// 供测试直接 `await` 的同步入口：完整执行预估、下载、编辑对齐和缓存保护，并支持通过 `cancelBatchPreparation()` 立即中止在途下载。
    func prepareBatchPhotos(
        _ items: [PinejayPhotoItem],
        action: PinejayBatchAction,
        in model: EditorModel
    ) async -> PinejayBatchPreparationResult {
        attach(to: model)
        cancelBatchPreparation()
        let token = UUID()
        batchPreparationToken = token
        let task = Task<PinejayBatchPreparationResult, Never> { @MainActor [weak self, weak model] in
            guard let self, let model else {
                return PinejayBatchPreparationResult(prepared: [], skipped: [], cancelled: true, abortReason: nil)
            }
            return await self.performBatchPreparation(items, action: action, token: token, in: model)
        }
        batchPreparationCancelHandler = { task.cancel() }
        let result = await withTaskCancellationHandler {
            await task.value
        } onCancel: {
            task.cancel()
        }
        if batchPreparationToken == token {
            batchPreparationCancelHandler = nil
        }
        return result
    }

    private enum BatchPlanCandidate {
        case alreadyOpen(PinejayPhotoItem, ActivePinejayPhoto)
        case remote(PinejayPhotoItem, PinejayPhotoFile, PinejayCachedOriginal?)

        var displayName: String {
            switch self {
            case .alreadyOpen(_, let active): return active.fileName
            case .remote(_, let file, _): return file.name
            }
        }

        var expectedSize: Int64 {
            switch self {
            case .alreadyOpen: return 0
            case .remote(_, let file, let cached): return cached == nil ? max(0, file.size) : 0
            }
        }
    }

    private enum AcquiredBatchCandidate {
        case alreadyOpen(PinejayPhotoItem, ActivePinejayPhoto)
        case remote(PinejayPhotoItem, PinejayPhotoFile, PinejayCachedOriginal)
    }

    private func isBatchTokenValid(_ token: UUID, libraryID: String) -> Bool {
        !Task.isCancelled
            && batchPreparationToken == token
            && connection.isConnected
            && connection.libraryID == libraryID
    }

    private func abandonBatchPreparation(token: UUID) async -> PinejayBatchPreparationResult {
        if batchPreparationToken == token { batchPreparation = nil }
        pendingBatchTransferProtectedItems = []
        await originalCache.clearBatchTransferProtection()
        await refreshCacheStats()
        return PinejayBatchPreparationResult(prepared: [], skipped: [], cancelled: true, abortReason: nil)
    }

    private func performBatchPreparation(
        _ rawItems: [PinejayPhotoItem],
        action: PinejayBatchAction,
        token: UUID,
        in model: EditorModel
    ) async -> PinejayBatchPreparationResult {
        let libraryID = connection.libraryID
        guard connection.isConnected, !libraryID.isEmpty else {
            return PinejayBatchPreparationResult(
                prepared: [], skipped: [], cancelled: false,
                abortReason: PinejayAPIError.unauthorized.localizedDescription
            )
        }

        var uniqueItems: [PinejayPhotoItem] = []
        var seenIDs = Set<Int>()
        let excludedActiveID = action == .applyCurrentSettings ? model.activeRemotePhoto?.photoID : nil
        for item in rawItems where item.id != excludedActiveID {
            if seenIDs.insert(item.id).inserted { uniqueItems.append(item) }
        }
        guard !uniqueItems.isEmpty else {
            return PinejayBatchPreparationResult(prepared: [], skipped: [], cancelled: false, abortReason: nil)
        }

        renderUploader.yieldToForeground()
        let plan = await planBatchCandidates(uniqueItems, action: action, libraryID: libraryID, token: token, in: model)
        guard !plan.cancelled, isBatchTokenValid(token, libraryID: libraryID) else {
            return await abandonBatchPreparation(token: token)
        }

        if plan.estimatedDownloadBytes > 0,
           let availableBytes = batchDiskSpaceProvider(originalCache.rootDirectory),
           availableBytes < plan.estimatedDownloadBytes + batchMinimumFreeDiskBytes {
            _ = await abandonBatchPreparation(token: token)
            let message = L10n.format(
                "磁盘空间不足，需要约 %@，当前可用 %@，请先清理空间。",
                PinejaySidebarView.formatBytes(plan.estimatedDownloadBytes),
                PinejaySidebarView.formatBytes(max(0, availableBytes))
            )
            return PinejayBatchPreparationResult(prepared: [], skipped: plan.skipped, cancelled: false, abortReason: message)
        }

        var skipped = plan.skipped
        let download = await downloadBatchCandidates(
            plan.candidates, action: action, libraryID: libraryID, token: token, skipped: &skipped
        )
        guard !download.cancelled, isBatchTokenValid(token, libraryID: libraryID) else {
            return await abandonBatchPreparation(token: token)
        }
        if let abortReason = download.abortReason {
            _ = await abandonBatchPreparation(token: token)
            return PinejayBatchPreparationResult(prepared: [], skipped: skipped, cancelled: false, abortReason: abortReason)
        }

        let aligned = await alignBatchRemoteEdits(
            download.acquired, libraryID: libraryID, token: token, in: model, skipped: &skipped
        )
        guard !aligned.cancelled, isBatchTokenValid(token, libraryID: libraryID) else {
            return await abandonBatchPreparation(token: token)
        }

        batchPreparation = nil
        pendingBatchTransferProtectedItems = aligned.protectedItems
        await originalCache.setBatchTransferProtection(aligned.protectedItems)
        await refreshCacheStats()
        return PinejayBatchPreparationResult(
            prepared: aligned.prepared, skipped: skipped, cancelled: false, abortReason: nil
        )
    }

    private func planBatchCandidates(
        _ items: [PinejayPhotoItem],
        action: PinejayBatchAction,
        libraryID: String,
        token: UUID,
        in model: EditorModel
    ) async -> (candidates: [BatchPlanCandidate], skipped: [PinejaySkippedBatchPhoto], estimatedDownloadBytes: Int64, cancelled: Bool) {
        var candidates: [BatchPlanCandidate] = []
        var skipped: [PinejaySkippedBatchPhoto] = []
        var estimatedBytes: Int64 = 0

        for (offset, item) in items.enumerated() {
            guard isBatchTokenValid(token, libraryID: libraryID) else { return ([], [], 0, true) }
            batchPreparation = PinejayBatchPreparationProgress(
                action: action, currentIndex: offset + 1, total: items.count,
                fileName: Self.fallbackDisplayName(for: item), receivedBytes: 0, totalBytes: 0
            )
            if let active = model.activeRemotePhoto, active.libraryID == libraryID, active.photoID == item.id {
                if let ro = model.remoteReadOnlyReason ?? syncStore.readOnlyReason(libraryID: libraryID, fingerprint: active.fingerprint) {
                    skipped.append(PinejaySkippedBatchPhoto(photoID: item.id, displayName: active.fileName, reason: ro))
                } else {
                    candidates.append(.alreadyOpen(item, active))
                }
                continue
            }
            if item.isVideo {
                skipped.append(.init(photoID: item.id, displayName: Self.fallbackDisplayName(for: item), reason: L10n.text("视频不支持编辑")))
                continue
            }
            if !item.available {
                skipped.append(.init(photoID: item.id, displayName: Self.fallbackDisplayName(for: item), reason: PinejayAPIError.folderOffline.localizedDescription))
                continue
            }
            do {
                let detail = try await fetchDetailCached(photoID: item.id)
                guard isBatchTokenValid(token, libraryID: libraryID) else { return ([], [], 0, true) }
                if detail.isVideo {
                    skipped.append(.init(photoID: item.id, displayName: Self.fallbackDisplayName(for: item), reason: L10n.text("视频不支持编辑")))
                    continue
                }
                guard detail.available else {
                    skipped.append(.init(photoID: item.id, displayName: Self.fallbackDisplayName(for: item), reason: PinejayAPIError.folderOffline.localizedDescription))
                    continue
                }
                guard let targetFile = detail.preferredFile() else {
                    skipped.append(.init(photoID: item.id, displayName: Self.fallbackDisplayName(for: item), reason: PinejayAPIError.noSupportedFile.localizedDescription))
                    continue
                }
                guard DirectoryContents.isSupportedPhotoURL(URL(fileURLWithPath: targetFile.name)) else {
                    skipped.append(.init(photoID: item.id, displayName: targetFile.name, reason: L10n.text("不是支持的图像文件")))
                    continue
                }
                let knownFP = targetFile.fingerprint?.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
                let existingCached: PinejayCachedOriginal?
                if let knownFP, !knownFP.isEmpty,
                   let cachedURL = await originalCache.cachedURLIfPresent(libraryID: libraryID, fingerprint: knownFP, fileName: targetFile.name) {
                    existingCached = PinejayCachedOriginal(url: cachedURL, fingerprint: knownFP)
                } else {
                    existingCached = nil
                    estimatedBytes += max(0, targetFile.size)
                }
                candidates.append(.remote(item, targetFile, existingCached))
            } catch is CancellationError {
                return ([], [], 0, true)
            } catch PinejayAPIError.libraryChanged {
                return ([], [], 0, true)
            } catch {
                guard isBatchTokenValid(token, libraryID: libraryID) else { return ([], [], 0, true) }
                detailCache.removeValue(forKey: item.id)
                skipped.append(.init(photoID: item.id, displayName: Self.fallbackDisplayName(for: item), reason: error.localizedDescription))
            }
        }
        return (candidates, skipped, estimatedBytes, false)
    }

    private func downloadBatchCandidates(
        _ candidates: [BatchPlanCandidate],
        action: PinejayBatchAction,
        libraryID: String,
        token: UUID,
        skipped: inout [PinejaySkippedBatchPhoto]
    ) async -> (acquired: [AcquiredBatchCandidate], cancelled: Bool, abortReason: String?) {
        var acquired: [AcquiredBatchCandidate] = []
        let totalCount = candidates.count

        for (index, candidate) in candidates.enumerated() {
            guard isBatchTokenValid(token, libraryID: libraryID) else { return ([], true, nil) }
            batchPreparation = PinejayBatchPreparationProgress(
                action: action, currentIndex: index + 1, total: totalCount,
                fileName: candidate.displayName, receivedBytes: 0, totalBytes: candidate.expectedSize
            )
            switch candidate {
            case .alreadyOpen(let item, let active):
                acquired.append(.alreadyOpen(item, active))
            case .remote(let item, let file, let existingCached):
                do {
                    let cached: PinejayCachedOriginal
                    if let existingCached {
                        cached = existingCached
                    } else {
                        cached = try await originalCache.ensureCached(
                            libraryID: libraryID, file: file, client: client, isPrefetch: false,
                            onProgress: { [weak self] received, total in
                                Task { @MainActor [weak self] in
                                    guard let self, self.batchPreparationToken == token else { return }
                                    self.batchPreparation = PinejayBatchPreparationProgress(
                                        action: action, currentIndex: index + 1, total: totalCount,
                                        fileName: file.name, receivedBytes: received, totalBytes: total
                                    )
                                }
                            }
                        )
                    }
                    guard isBatchTokenValid(token, libraryID: libraryID) else { return ([], true, nil) }
                    await originalCache.addBatchTransferProtection(libraryID: libraryID, fingerprint: cached.fingerprint)
                    acquired.append(.remote(item, file, cached))
                } catch is CancellationError {
                    return ([], true, nil)
                } catch PinejayAPIError.libraryChanged {
                    return ([], true, nil)
                } catch PinejayAPIError.diskFull {
                    return ([], false, PinejayAPIError.diskFull.localizedDescription)
                } catch {
                    guard isBatchTokenValid(token, libraryID: libraryID) else { return ([], true, nil) }
                    detailCache.removeValue(forKey: item.id)
                    skipped.append(.init(photoID: item.id, displayName: file.name, reason: error.localizedDescription))
                }
            }
        }
        return (acquired, false, nil)
    }

    private func alignBatchRemoteEdits(
        _ acquired: [AcquiredBatchCandidate],
        libraryID: String,
        token: UUID,
        in model: EditorModel,
        skipped: inout [PinejaySkippedBatchPhoto]
    ) async -> (prepared: [PinejayPreparedBatchPhoto], protectedItems: [(libraryID: String, fingerprint: String)], cancelled: Bool) {
        var prepared: [PinejayPreparedBatchPhoto] = []
        var protectedItems: [(libraryID: String, fingerprint: String)] = []

        for entry in acquired {
            guard isBatchTokenValid(token, libraryID: libraryID) else { return ([], [], true) }
            switch entry {
            case .alreadyOpen(let item, let active):
                recordCachedDisplayName(active.fileName, for: active.cacheURL)
                model.registerRemotePhoto(active)
                prepared.append(.init(item: item, activePhoto: active, wasAlreadyOpen: true, shouldFlushOutbox: false))
            case .remote(let item, let file, let cached):
                let (readOnlyReason, _, shouldFlushOutbox) = await syncLocalEditsWithRemote(
                    libraryID: libraryID, item: item, file: file, cached: cached,
                    in: model, offerInteractivePrompts: false
                )
                guard isBatchTokenValid(token, libraryID: libraryID) else { return ([], [], true) }
                if let readOnlyReason {
                    skipped.append(.init(photoID: item.id, displayName: file.name, reason: readOnlyReason))
                    continue
                }
                let activePhoto = ActivePinejayPhoto(
                    libraryID: libraryID, photoID: item.id, fileID: file.id, fileName: file.name,
                    fileKind: file.kind, fileSize: file.size, fingerprint: cached.fingerprint,
                    downloadURL: file.downloadURL, cacheURL: cached.url
                )
                recordCachedDisplayName(file.name, for: cached.url)
                pathRegistry.register(url: cached.url, libraryID: libraryID, fingerprint: cached.fingerprint, photoID: item.id)
                model.registerRemotePhoto(activePhoto)
                protectedItems.append((libraryID, cached.fingerprint))
                prepared.append(.init(item: item, activePhoto: activePhoto, wasAlreadyOpen: false, shouldFlushOutbox: shouldFlushOutbox))
            }
        }
        return (prepared, protectedItems, false)
    }

    static func formatSkippedSummary(skipped: [PinejaySkippedBatchPhoto], allSkipped: Bool) -> String {
        let details = skipped.map { "\($0.displayName)（\($0.reason)）" }.joined(separator: "；")
        if allSkipped {
            return L10n.format("以下照片无法准备：%@", details)
        }
        return L10n.format("已跳过 %@ 张：%@", String(skipped.count), details)
    }

    private static func fallbackDisplayName(for item: PinejayPhotoItem) -> String {
        if let taken = item.takenDateString { return "\(taken) (#\(item.id))" }
        return "#\(item.id)"
    }

    static func defaultAvailableDiskSpace(at directory: URL) -> Int64? {
        var probe = directory
        let fm = FileManager.default
        while !fm.fileExists(atPath: probe.path) {
            let parent = probe.deletingLastPathComponent()
            if parent.path == probe.path { break }
            probe = parent
        }
        guard let values = try? probe.resourceValues(forKeys: [
            .volumeAvailableCapacityForImportantUsageKey,
            .volumeAvailableCapacityKey
        ]) else {
            return nil
        }
        if let important = values.volumeAvailableCapacityForImportantUsage, important > 0 {
            return important
        }
        if let regular = values.volumeAvailableCapacity {
            return Int64(regular)
        }
        return nil
    }
}
