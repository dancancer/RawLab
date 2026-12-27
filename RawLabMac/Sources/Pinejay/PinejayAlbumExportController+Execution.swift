import Foundation
import RawLabKit

extension PinejayAlbumExportController {

    // MARK: - 逐张导出执行循环

    func launchWorker(outputDirectory: URL, indicesToRun: [Int]) -> Bool {
        guard connection.isConnected, !jobLibraryID.isEmpty else {
            phase = .pausedAuthRequired(
                reason: L10n.text("松鸦登录已过期，请重新登录后继续。"),
                canResume: false
            )
            return false
        }
        if let dirError = verifyDestinationWritable(outputDirectory) {
            if PinejayAlbumExportError.isDiskFull(dirError) {
                markRemainingNotDone(indicesToRun)
                phase = .stoppedDiskFull(reason: PinejayAlbumExportError.diskFull.localizedDescription)
            } else {
                for idx in indicesToRun {
                    items[idx].status = .failed(reason: PinejayAlbumExportError.humanReadableReason(for: dirError))
                }
                phase = .completed
            }
            return false
        }

        removeLeftoverTemporaryFiles(in: outputDirectory)
        stopRequested = false
        authLostRequested = false
        yieldRequested = false
        currentJobID = UUID()
        phase = .running
        onExportActivityChanged(true)

        let frozenOptions = options
        let lib = jobLibraryID
        let jobID = currentJobID

        workerTask = Task { @MainActor [weak self] in
            guard let self else { return }
            await self.runLoop(
                indices: indicesToRun,
                outputDirectory: outputDirectory,
                options: frozenOptions,
                libraryID: lib,
                jobID: jobID
            )
        }
        return true
    }

    private func runLoop(
        indices: [Int],
        outputDirectory: URL,
        options: PinejayAlbumExportOptions,
        libraryID: String,
        jobID: UUID
    ) async {
        defer {
            prefetchTask?.cancel()
            prefetchTask = nil
            currentRenderToken = nil
            Task { await originalCache.clearExportProtection() }
            onExportActivityChanged(false)
        }

        for pos in indices.indices {
            let idx = indices[pos]
            if authLostRequested || !connection.isConnected || connection.libraryID != libraryID {
                markPausedAuth(libraryID: libraryID)
                return
            }
            if stopRequested {
                markRemainingNotDone(Array(indices[pos...]))
                phase = .stopped
                return
            }

            if !hasSufficientDiskSpace(at: outputDirectory) || !hasSufficientDiskSpace(at: originalCache.rootDirectory) {
                markRemainingNotDone(Array(indices[pos...]))
                phase = .stoppedDiskFull(reason: PinejayAlbumExportError.diskFull.localizedDescription)
                return
            }

            let outcome = await processOneItem(
                at: idx,
                nextPhotoID: pos + 1 < indices.count ? items[indices[pos + 1]].id : nil,
                outputDirectory: outputDirectory,
                options: options,
                libraryID: libraryID,
                jobID: jobID
            )

            switch outcome {
            case .continued:
                continue
            case .stoppedByUser:
                if authLostRequested || !connection.isConnected || connection.libraryID != libraryID {
                    if !items[idx].status.isCompletedWork { items[idx].status = .waiting }
                    markPausedAuth(libraryID: libraryID)
                    return
                }
                markRemainingNotDone(Array(indices[pos...]))
                phase = .stopped
                return
            case .pausedAuth(let reason):
                if !items[idx].status.isCompletedWork {
                    items[idx].status = .waiting
                }
                let canResume = connection.isConnected && connection.libraryID == libraryID
                phase = .pausedAuthRequired(reason: reason, canResume: canResume)
                return
            case .diskFull:
                markRemainingNotDone(Array(indices[pos...]))
                phase = .stoppedDiskFull(reason: PinejayAlbumExportError.diskFull.localizedDescription)
                return
            }
        }

        phase = .completed
    }

    private enum SingleItemFlow {
        case continued
        case stoppedByUser
        case pausedAuth(String)
        case diskFull
    }

    private func processOneItem(
        at idx: Int,
        nextPhotoID: Int?,
        outputDirectory: URL,
        options: PinejayAlbumExportOptions,
        libraryID: String,
        jobID: UUID
    ) async -> SingleItemFlow {
        let photo = items[idx].photo
        if photo.isVideo {
            items[idx].status = .skippedVideo
            return .continued
        }

        items[idx].status = .downloading(received: 0, total: 0)
        yieldCount = 0
        var protectedFingerprint: String?
        defer {
            if let fp = protectedFingerprint {
                let cache = originalCache
                Task {
                    await cache.removeExportProtection(libraryID: libraryID, fingerprint: fp)
                    await cache.evictIfNeeded(reserveBytes: 0)
                }
            }
        }

        do {
            // 1. 拉详情（带一次断网重试）
            let detail: PinejayPhotoDetail = try await withSingleNetworkRetry {
                if let cached = self.detailCache[photo.id] { return cached }
                let fetched = try await self.client.fetchPhotoDetail(id: photo.id, expectedLibraryID: libraryID)
                self.detailCache[photo.id] = fetched
                return fetched
            }
            if stopRequested { return .stoppedByUser }
            if detail.isVideo {
                items[idx].isVideo = true
                items[idx].status = .skippedVideo
                return .continued
            }
            guard detail.available else { throw PinejayAPIError.folderOffline }
            guard let targetFile = detail.preferredFile() else { throw PinejayAPIError.noSupportedFile }
            items[idx].fileName = targetFile.name

            // 2. 下载原图（带一次断网重试）并加导出保护
            let cached: PinejayCachedOriginal = try await withSingleNetworkRetry {
                try await self.originalCache.ensureCached(
                    libraryID: libraryID,
                    file: targetFile,
                    client: self.client,
                    isPrefetch: false,
                    onProgress: { [weak self] received, total in
                        Task { @MainActor [weak self] in
                            guard let self, idx < self.items.count, self.items[idx].id == photo.id else { return }
                            if case .downloading = self.items[idx].status {
                                self.items[idx].status = .downloading(received: received, total: total)
                            }
                        }
                    }
                )
            }
            protectedFingerprint = cached.fingerprint
            await originalCache.addExportProtection(libraryID: libraryID, fingerprint: cached.fingerprint)
            if stopRequested { return .stoppedByUser }
            // 这张下完、开始渲染时才提前下载下一张：缓存在前台下载期间不接受预下载
            scheduleNextPrefetch(nextPhotoID: nextPhotoID, libraryID: libraryID)

            // 3. 取最新编辑：本机未传上去的编辑优先
            let resolvedState = try await resolveEditState(
                libraryID: libraryID,
                file: targetFile,
                fingerprint: cached.fingerprint
            )
            if stopRequested { return .stoppedByUser }

            // 4. 渲染 + 临时文件写入 + 无损时间校正 + 原子改名（支持拖滑块让路后自动续渲）
            let (finalURL, notice) = try await renderAndPublish(
                photo: photo,
                detail: detail,
                file: targetFile,
                originalURL: cached.url,
                state: resolvedState,
                options: options,
                outputDirectory: outputDirectory,
                jobID: jobID,
                itemIndex: idx
            )
            items[idx].status = .succeeded(outputURL: finalURL, notice: notice)
            return .continued
        } catch is CancellationError {
            if authLostRequested || !connection.isConnected || connection.libraryID != libraryID {
                return .pausedAuth(L10n.text("松鸦登录已过期，请重新登录后继续。"))
            }
            if stopRequested { return .stoppedByUser }
            items[idx].status = .notDone
            return .continued
        } catch {
            if PinejayAlbumExportError.isAuthOrLibraryError(error) || !connection.isConnected || connection.libraryID != libraryID {
                return .pausedAuth(PinejayAlbumExportError.humanReadableReason(for: error))
            }
            if PinejayAlbumExportError.isDiskFull(error) {
                return .diskFull
            }
            if stopRequested {
                return .stoppedByUser
            }
            items[idx].status = .failed(reason: PinejayAlbumExportError.humanReadableReason(for: error))
            return .continued
        }
    }

    private func resolveEditState(
        libraryID: String,
        file: PinejayPhotoFile,
        fingerprint: String
    ) async throws -> PhotoEditState? {
        if let model {
            if model.activeRemotePhoto?.libraryID == libraryID,
               model.activeRemotePhoto?.fingerprint == fingerprint,
               !model.scheduler.interacting,
               model.hasUnsavedManualDraft {
                _ = model.saveEdits()
            }
            _ = model.editStore?.flushPendingCommits()
        }

        // 本机有未同步到松鸦的编辑时，必须优先使用本机这一版
        if let outbox = syncStore.outboxEntry(libraryID: libraryID, fingerprint: fingerprint) {
            if outbox.op == .delete { return nil }
            guard let stateJSON = outbox.stateJSON else { return nil }
            switch PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: outbox.unknownSlicesJSON) {
            case .decoded(let state): return state
            case .unsupportedReadOnly: throw PinejayAlbumExportError.unsupportedNewerEdit
            }
        }

        // 否则向松鸦拉取最新编辑
        let remoteEdit: PinejayFileEditResponse = try await withSingleNetworkRetry {
            try await self.client.fetchFileEdit(fileID: file.id, expectedLibraryID: libraryID)
        }
        guard remoteEdit.version > 0, !remoteEdit.cleared, let stateJSON = remoteEdit.stateJSON else {
            return nil
        }
        switch PinejayEditCodec.decodeStateJSON(stateJSON, unknownSlicesJSON: remoteEdit.unknownSlicesJSON) {
        case .decoded(let state): return state
        case .unsupportedReadOnly: throw PinejayAlbumExportError.unsupportedNewerEdit
        }
    }

    private func renderAndPublish(
        photo: PinejayPhotoItem,
        detail: PinejayPhotoDetail,
        file: PinejayPhotoFile,
        originalURL: URL,
        state: PhotoEditState?,
        options: PinejayAlbumExportOptions,
        outputDirectory: URL,
        jobID: UUID,
        itemIndex: Int
    ) async throws -> (URL, String?) {
        guard let model, let store = model.editStore else {
            throw RenderError.failed(L10n.text("编辑环境尚未就绪。"))
        }

        while true {
            await waitUntilEditorQuiet()
            if stopRequested || authLostRequested { throw CancellationError() }

            if !hasSufficientDiskSpace(at: outputDirectory) {
                throw PinejayAlbumExportError.diskFull
            }

            items[itemIndex].status = .exporting
            yieldRequested = false

            let tempSuffix = options.adaptiveJPEG ? ExportFormat.jpeg.suffix : options.format.suffix
            let tempURL = outputDirectory.appendingPathComponent(".rawlab-album-\(jobID.uuidString)-\(photo.id).\(tempSuffix)")
            try? FileManager.default.removeItem(at: tempURL)

            let request = PinejayRenderRequest(
                original: originalURL,
                state: state ?? PhotoEditState(settings: Adjustments(), filmID: ""),
                store: store,
                films: model.films,
                gpuMode: model.desiredEngineGPUMode,
                longEdge: options.longEdge,
                output: tempURL,
                usesDefaultSettings: state == nil,
                exportFormat: options.format,
                jpegQuality: options.jpegQuality,
                exportColorSpace: options.exportColorSpace,
                outputSharpening: options.outputSharpening,
                tiffCompression: options.tiffCompression,
                includeLocation: options.includeLocation,
                includeSerialNumbers: options.includeSerialNumbers,
                adaptiveJPEG: options.adaptiveJPEG,
                stageOutput: false
            )

            let token = AIPreparation { _, _, _ in }
            currentRenderToken = token
            let lease = model.aiModelAccessTracker.beginReader()
            let op = renderOperation
            let result: Result<PinejayRenderOutcome, Error> = await withCheckedContinuation { continuation in
                renderQueue.async {
                    let res = Result { try autoreleasepool { try op(request, token) } }
                    continuation.resume(returning: res)
                }
            }
            lease.end()
            currentRenderToken = nil

            switch result {
            case .failure(let error):
                try? FileManager.default.removeItem(at: tempURL)
                if stopRequested || authLostRequested { throw CancellationError() }
                if yieldRequested || (token.isCancelled && !stopRequested && !authLostRequested) {
                    yieldRequested = false
                    continue
                }
                throw error

            case .success(let renderOutcome):
                if stopRequested {
                    try? FileManager.default.removeItem(at: tempURL)
                    throw CancellationError()
                }
                yieldRequested = false

                // 无损写入校正后的拍摄时间（仅在临时文件上操作，失败不硬写）
                var notice: String? = nil
                let effectiveTaken = detail.taken ?? photo.taken
                if let correctedTime = PinejayExifTimeWriter.correctedExifDateTime(from: effectiveTaken) {
                    let timeOp = timeWriteOperation
                    let timeResult: PinejayExifTimeWriter.Outcome = await withCheckedContinuation { continuation in
                        renderQueue.async {
                            continuation.resume(returning: timeOp(correctedTime, tempURL))
                        }
                    }
                    if timeResult == .unsupportedFormat {
                        notice = L10n.text("拍摄时间没有校正")
                    }
                }

                // 按本地批量导出现有命名与重名规则生成最终路径并原子改名
                let finalURL = allocateOutputURL(
                    directory: outputDirectory,
                    originalFileName: file.name,
                    lookName: renderOutcome.lookName,
                    suffix: renderOutcome.actualFormat.suffix
                )
                do {
                    try FileManager.default.moveItem(at: tempURL, to: finalURL)
                } catch {
                    try? FileManager.default.removeItem(at: tempURL)
                    if PinejayAlbumExportError.isDiskFull(error) {
                        throw PinejayAlbumExportError.diskFull
                    }
                    throw PinejayAlbumExportError.destinationNotWritable
                }
                return (finalURL, notice)
            }
        }
    }

    // MARK: - 预取、让路、重试与命名辅助

    private func scheduleNextPrefetch(nextPhotoID: Int?, libraryID: String) {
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
                      let file = detail.preferredFile() else { return }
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

    private func waitUntilEditorQuiet() async {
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

    private func withSingleNetworkRetry<T>(_ work: () async throws -> T) async throws -> T {
        do {
            return try await work()
        } catch {
            guard !stopRequested, !authLostRequested, PinejayAlbumExportError.isTransientNetworkError(error) else {
                throw error
            }
            try? await Task.sleep(nanoseconds: networkRetryDelayNanoseconds)
            if stopRequested || authLostRequested { throw CancellationError() }
            return try await work()
        }
    }

    private func markRemainingNotDone(_ indices: [Int]) {
        for idx in indices where idx < items.count {
            if !items[idx].status.isCompletedWork {
                if case .failed = items[idx].status { continue }
                items[idx].status = .notDone
            }
        }
    }

    private func markPausedAuth(libraryID: String) {
        let reason: String
        if !connection.libraryID.isEmpty && connection.libraryID != libraryID {
            reason = L10n.text("松鸦图库已切换，请重新登录原来的图库后继续。")
        } else {
            reason = L10n.text("松鸦登录已过期，请重新登录后继续。")
        }
        phase = .pausedAuthRequired(reason: reason, canResume: false)
    }

    private func verifyDestinationWritable(_ directory: URL) -> Error? {
        if !hasSufficientDiskSpace(at: directory) {
            return PinejayAlbumExportError.diskFull
        }
        let probe = directory.appendingPathComponent(".rawlab-album-write-\(UUID().uuidString)")
        do {
            try Data([0]).write(to: probe, options: .withoutOverwriting)
            try? FileManager.default.removeItem(at: probe)
            return nil
        } catch {
            if PinejayAlbumExportError.isDiskFull(error) {
                return PinejayAlbumExportError.diskFull
            }
            return PinejayAlbumExportError.destinationNotWritable
        }
    }

    /// 上次导出到一半就退出软件时，会在目标文件夹留下隐藏的临时文件。只清一小时以前的，别碰另一个正在导出的 RawLab。
    private func removeLeftoverTemporaryFiles(in directory: URL) {
        let fm = FileManager.default
        let files = (try? fm.contentsOfDirectory(at: directory, includingPropertiesForKeys: [.contentModificationDateKey])) ?? []
        for file in files where file.lastPathComponent.hasPrefix(".rawlab-album-") {
            let modified = (try? file.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate ?? Date()
            if Date().timeIntervalSince(modified) > 3600 { try? fm.removeItem(at: file) }
        }
    }

    private func hasSufficientDiskSpace(at directory: URL) -> Bool {
        guard let available = diskSpaceProvider(directory) else { return true }
        return available >= minimumFreeDiskBytes
    }

    /// 复用本地批量导出的命名与重名规则（`stem-lookName[-N].ext`，不覆盖既有文件）。
    func allocateOutputURL(
        directory: URL,
        originalFileName: String,
        lookName: String,
        suffix: String
    ) -> URL {
        let stem = URL(fileURLWithPath: originalFileName).deletingPathExtension().lastPathComponent
        let cleanStem = Self.safeName(stem.isEmpty ? "photo" : stem)
        let cleanLook = Self.safeName(lookName)
        let base = cleanLook.isEmpty ? cleanStem : "\(cleanStem)-\(cleanLook)"
        var number = 0
        while true {
            let candidateName = base + (number == 0 ? "" : "-\(number)")
            let url = directory.appendingPathComponent(candidateName + "." + suffix)
            let canonical = url.standardizedFileURL
            if !reservedOutputs.contains(canonical) && !FileManager.default.fileExists(atPath: url.path) {
                reservedOutputs.insert(canonical)
                return url
            }
            number += 1
        }
    }

    private static func safeName(_ name: String) -> String {
        String(name.components(separatedBy: CharacterSet(charactersIn: "/\\:\n\r")).joined(separator: "-").prefix(80))
    }
}
